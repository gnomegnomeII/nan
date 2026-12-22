/* vm.c - the NaN virtual machine, rev 3: fast as shit and smol.
 *
 * the machine (all 64-bit):
 *   - 16 regs r0..r15
 *   - flat memory, cfg->mem_words words (default 1 Mi), word addresed
 *   - data stack + call stack, 64K each
 *   - signed 64-bit math; JGT/JLT/CMP/PRINT/DIV/MOD treat values as
 *     signed, the bit ops dont give a fuck
 *   - HALT exits with r0 & 255
 *
 * speed: direct threaded dispatch (labels as values) with TWO dispatch
 * tables sharing the same opcode bodys - a checked table (fuel + trace
 * guards inline) and a fast table with no checks at all. picked once
 * at entry, so plain runs dont pay for shit they dont use.
 *
 * and its still safe with zero per instruction checks: the loader
 * demands a trailing HALT and we tack a sentinel HALT on the end, so
 * running off the end simply cant happen. we tried. the segfault
 * taught us the hard way.
 */
#include "vm.h"
#include "jit.h"
#include "uring.h"
#include "version.h"
#include <stdlib.h>
#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NAN_STACK_WORDS   (1u << 16)   /* per stack, in memory      */
#define NAN_MMIO_WORDS    16           /* devices at top of memory  */
#define NAN_TOTAL_STACK_WORDS (2 * NAN_STACK_WORDS + 8)
#define NAN_MAX_MEM_WORDS (1u << 27)   /* 128 Mi words hard cap   */

/* memory map (word addressed, von Neumann - code and data share it):
 *   word 0 ..                machine code, 4 words per instruction,
 *                            pc = instruction index, reset vector = 0
 *   ...                      free memory for the program
 *   M-131088 .. M-65553      data stack (grows down)
 *   M-65552  .. M-17         call stack (grows down)
 *   M-16     .. M-1          MMIO devices (see mmio_read/mmio_write)
 */

static i64 vm_read_i64(void);

/* file handle table: 0 = stdin, 1 = stdout, 2 = stderr, 3.. = open files */
static FILE *fh[NAN_MAX_FH];
static int fh_ready = 0;

static void fh_init(void)
{
    if (fh_ready) return;
    fh[0] = stdin; fh[1] = stdout; fh[2] = stderr;
    fh_ready = 1;
}

/* MMIO devices, decoded by address offset from mmio_base:
 *   0  console   ST = write low byte to stdout, LD = read char or -1
 *   1  clock     LD = cpu clock ticks, ST ignored
 *   2  rng       LD = random 64-bit, ST reseeds the generator
 *   3..15        reserved, read as 0, writes ignored */
static u64 rng_state = 0x123456789ABCDEFull;

static u64 vm_rand(void)
{
    u64 x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x * 2685821657736338717ull;
}

/* the io_uring device latches (+3 handle, +4 addr, +5 len) and the
 * last result (+7). cmd register (+6): 1 = submit async write, 2 =
 * wait for all completions, 0 = query availability */
static u64 uio_handle, uio_addr, uio_len, uio_res;
static int g_jit_on;   /* exposed to programs via the caps device */

static u64 mmio_read(u64 off, const u64 *mem)
{
    switch (off) {
    case 0: {
        int c = getchar();
        return (c == EOF) ? (u64)(i64)-1 : (u64)(unsigned char)c;
    }
    case 1:  return (u64)clock();
    case 2:  return vm_rand();
    case 6:  return (u64)uring_pending();
    case 7:  return uio_res;
    case 8:  return NAN_VERSION_WORD;   /* vm version: major<<16|minor<<8|patch */
    case 9:  return (u64)((g_jit_on ? 1 : 0) | (uring_available() ? 2 : 0));
    default: return 0;
    }
    (void)mem;
}

static void mmio_write(u64 off, u64 val, u64 *mem, u64 mem_words)
{
    switch (off) {
    case 0: fputc((int)(val & 0xFF), stdout); return;
    case 2: rng_state = val; return;
    case 3: uio_handle = val; return;
    case 4: uio_addr = val; return;
    case 5: uio_len = val; return;
    case 6:
        if (val == 1) {
            /* async write: handle -> raw fd, words -> staged bytes */
            int fd = -1;
            if (uio_handle == 1) fd = 1;
            else if (uio_handle == 2) fd = 2;
            else if (uio_handle < NAN_MAX_FH && uio_handle >= 3 && fh[uio_handle])
                fd = fileno(fh[uio_handle]);
            if (fd < 0 || uio_addr >= mem_words ||
                uio_len > mem_words - uio_addr) { uio_res = (u64)(i64)-1; return; }
            uio_res = (u64)uring_submit_write(fd, mem + uio_addr, (u32)uio_len);
            return;
        }
        if (val == 2) { uio_res = (u64)uring_wait_all(); return; }
        uio_res = (u64)uring_available();
        return;
    default: return;
    }
}

/* refresh one decoded-cache slot from memory (write-through
 * invalidation, keeps self modifying code exact). also fuses the two
 * hot patterns into virtual ops:
 *   "set reg, JNZ same reg"            -> DECJNZ/INCJNZ/ADDJNZ/SUBJNZ
 *   "ADD/SUB setter, SUBJNZ"           -> ADD_SUBJNZ/SUB_SUBJNZ
 *   "CMP rd,..,.., Jcc rd"             -> CMPJLT/CMPJGT/CMPJZ/CMPJNZ
 * and prebinds the dispatch target, so the fast path does ONE load
 * per dispatch instead of load-op + table-walk. semantically
 * invisible: jumping into the middle still runs the plain op, and a
 * patch re-decodes the slot. */
static void dc_refresh(NanInstr *dc, const void **dcfn, const u64 *mem,
                       const void *const *disp, u64 slot)
{
    dc[slot].op = (u32)mem[slot * 4];
    dc[slot].a = (i64)mem[slot * 4 + 1];
    dc[slot].b = (i64)mem[slot * 4 + 2];
    dc[slot].c = (i64)mem[slot * 4 + 3];

    u32 op2 = dc[slot + 1].op;
    if (dc[slot].a == dc[slot + 1].a && op2 == NAN_OP_JNZ) {
        switch (dc[slot].op) {
        case NAN_OP_DEC: dc[slot].op = NAN_OP_DECJNZ; break;
        case NAN_OP_INC: dc[slot].op = NAN_OP_INCJNZ; break;
        case NAN_OP_ADD: dc[slot].op = NAN_OP_ADDJNZ; break;
        case NAN_OP_SUB: dc[slot].op = NAN_OP_SUBJNZ; break;
        default: break;
        }
    }

    /* triple fusion: one more setter in front of a fused pair, the
     * classic "acc += x; n -= 1; if (n) loop" shape -> one dispatch
     * per whole loop iteration */
    if (dc[slot + 1].op == NAN_OP_SUBJNZ) {
        if (dc[slot].op == NAN_OP_ADD) dc[slot].op = NAN_OP_ADD_SUBJNZ;
        else if (dc[slot].op == NAN_OP_SUB) dc[slot].op = NAN_OP_SUB_SUBJNZ;
    }

    /* compare + conditional jump fusion */
    if (dc[slot].op == NAN_OP_CMP && dc[slot].a == dc[slot + 1].a) {
        switch (op2) {
        case NAN_OP_JLT: dc[slot].op = NAN_OP_CMPJLT; break;
        case NAN_OP_JGT: dc[slot].op = NAN_OP_CMPJGT; break;
        case NAN_OP_JZ:  dc[slot].op = NAN_OP_CMPJZ;  break;
        case NAN_OP_JNZ: dc[slot].op = NAN_OP_CMPJNZ; break;
        default: break;
        }
    }

    dcfn[slot] = disp ? disp[dc[slot].op] : NULL;
}

void nan_vm_config_default(NanVmConfig *cfg)
{
    cfg->trace = 0;
    cfg->dump_regs = 0;
    cfg->max_steps = 0;          /* 0 = unlimited fuel */
    cfg->mem_words = 1u << 20;   /* 8 MiB              */
    cfg->jit = 1;                /* JIT hot loops (default); --no-jit disables */
}

static void trace_line(u64 steps, size_t pc, const NanInstr *in, const u64 *r)
{
    fprintf(stderr, "[%10llu] %5zu  %s %lld %lld %lld  | r0=%lld\n",
            (unsigned long long)steps, pc, nan_op_name(in->op),
            (long long)in->a, (long long)in->b, (long long)in->c,
            (long long)r[0]);
}

/* Fatal runtime fault: decoded instruction (straight from memory, since
 * the program may have rewritten itself — the little shit), optional
 * register dump so you can see exactly what you broke. */
static void fault(const NanProgram *p, const u64 *mem, const u64 *r, size_t pc,
                  const NanVmConfig *cfg, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    fflush(stdout);   /* show whatever the program printed so far */

    if (pc < p->count) {
        const u64 k = pc * 4;
        fprintf(stderr, "nan: vm: %s at instruction %zu: %s %lld %lld %lld\n",
                msg, pc, nan_op_name((u32)mem[k]),
                (long long)mem[k + 1], (long long)mem[k + 2],
                (long long)mem[k + 3]);
    } else {
        fprintf(stderr, "nan: vm: %s at pc %zu\n", msg, pc);
    }

    if (cfg->dump_regs) {
        for (int i = 0; i < NAN_NUM_REGS; i++)
            fprintf(stderr, "  r%-2d = %20lld%s", i, (long long)r[i],
                    (i % 4 == 3) ? "\n" : "  ");
    }
    exit(1);
}

/* install a native trace for the loop [head..backedge]; called from
 * the branch handlers once a backward jump gets hot */
static void jit_hot(NanInstr *dc, const void **dcfn, const void *const *disp,
                    u32 *hot, u64 head, u64 backedge,
                    u64 mmio_base, u64 code_end, u64 mem_words)
{
    i32 id = nan_jit_install(dc, head, backedge, mmio_base, code_end, mem_words);
    if (getenv("JIT_DUMP")) nan_jit_dump(id, getenv("JIT_DUMP"));
    hot[head] = 0x7FFFFFFF;               /* never retrigger this head */
    if (id < 0) return;                   /* not encodable: stay interpreted */
    dc[head].op = NAN_OP_JITRUN;
    dc[head].a = id;
    dcfn[head] = disp[NAN_OP_JITRUN];
}

int nan_vm_run(const NanProgram *p, const NanVmConfig *cfg, NanVmStats *stats)
{
    if (p->count == 0) die("vm: empty program");
    if (cfg->mem_words == 0 || cfg->mem_words > NAN_MAX_MEM_WORDS)
        die("vm: --mem must be between 1 and %u words", NAN_MAX_MEM_WORDS);

    /* von Neumann, bitch: the code IS the memory. load it at word 0
     * (the reset vector) and fetch every instruction straight from
     * memory. programs can read their own code, or fucking rewrite it.
     * with great power comes great "why is my sum 4096x too big" */
    const size_t n = p->count;
    const u64 code_words = n * 4;
    if (cfg->mem_words < code_words + 4 + NAN_TOTAL_STACK_WORDS + NAN_MMIO_WORDS)
        die("vm: --mem too small: code + stacks + devices need %llu words",
            (unsigned long long)(code_words + 4 + NAN_TOTAL_STACK_WORDS + NAN_MMIO_WORDS));
    u64 *mem = calloc(cfg->mem_words, sizeof(u64));
    if (!mem) die("vm: out of memory");

    for (size_t i = 0; i < n; i++) {
        const NanInstr *si = &p->items[i];
        mem[i * 4 + 0] = si->op;
        mem[i * 4 + 1] = (u64)si->a;
        mem[i * 4 + 2] = (u64)si->b;
        mem[i * 4 + 3] = (u64)si->c;
    }
    mem[code_words] = NAN_OP_HALT;    /* sentinel: falling off the end halts */

    /* the $$write data segment lands at its fixed home, word-aligned
     * above the code. LD/PUTS find it there; that is the whole trick */
    if (p->data_count) {
        if (NAN_DATA_ORIGIN + p->data_count > cfg->mem_words)
            die("vm: --mem too small for the data segment (%llu words at %u)",
                (unsigned long long)p->data_count, NAN_DATA_ORIGIN);
        for (size_t i = 0; i < p->data_count; i++)
            mem[NAN_DATA_ORIGIN + i] = p->data[i];
    }

    const u64 fuel = cfg->max_steps;      /* hoisted: hot-path locals   */
    const int trace = cfg->trace;
    const u64 mem_words = cfg->mem_words;
    const u64 mmio_base = mem_words - NAN_MMIO_WORDS;
    const u64 ds_base = mem_words - NAN_MMIO_WORDS - 8 - 2 * NAN_STACK_WORDS;
    const u64 cs_base = ds_base + NAN_STACK_WORDS;
    size_t dsp = 0, csp = 0;              /* stack fill levels */
    const i64 prog_argc = cfg->argc;
    char **const prog_argv = cfg->argv;
    fh_init();
    uring_init();
    const int jit_on = cfg->jit && !fuel && !trace;
    g_jit_on = jit_on;                    /* visible to the caps device */
    u32 *hot = jit_on ? calloc(n + 1, sizeof(u32)) : NULL;

    /* decoded-instruction cache + prebound dispatch targets: the fast
     * path does ONE load per dispatch. ST/GETS/FREAD/ARGS into the
     * code region write-through-invalidate the touched slot, so self
     * modifying code stays exact (see examples/selfmod.nan — yes it
     * actually fucking works) */
    const u64 code_end = code_words + 4;
    NanInstr *const dc = xmalloc((n + 1) * sizeof(NanInstr));
    const void **const dcfn = xmalloc((n + 1) * sizeof(void *));

#if defined(__GNUC__) && !defined(NAN_VM_NO_THREADED)
#define NAN_VM_THREADED 1
    /* the dispatch tables: 256 entries so garbage opcodes (writable
     * code!) land in the fault trampoline with no per step branching */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winitializer-overrides"
    static const void *disp_fast[256] = {
        [0 ... 255] = &&L_BAD,
        [NAN_OP_HALT]  = &&L_NAN_OP_HALT,  [NAN_OP_LI]  = &&L_NAN_OP_LI,
        [NAN_OP_MOV]   = &&L_NAN_OP_MOV,   [NAN_OP_ADD] = &&L_NAN_OP_ADD,
        [NAN_OP_SUB]   = &&L_NAN_OP_SUB,   [NAN_OP_MUL] = &&L_NAN_OP_MUL,
        [NAN_OP_DIV]   = &&L_NAN_OP_DIV,   [NAN_OP_MOD] = &&L_NAN_OP_MOD,
        [NAN_OP_LD]    = &&L_NAN_OP_LD,    [NAN_OP_ST]  = &&L_NAN_OP_ST,
        [NAN_OP_JMP]   = &&L_NAN_OP_JMP,   [NAN_OP_JZ]  = &&L_NAN_OP_JZ,
        [NAN_OP_JNZ]   = &&L_NAN_OP_JNZ,   [NAN_OP_JGT] = &&L_NAN_OP_JGT,
        [NAN_OP_JLT]   = &&L_NAN_OP_JLT,   [NAN_OP_CMP] = &&L_NAN_OP_CMP,
        [NAN_OP_PRINT] = &&L_NAN_OP_PRINT, [NAN_OP_PRTC] = &&L_NAN_OP_PRTC,
        [NAN_OP_READ]  = &&L_NAN_OP_READ,  [NAN_OP_PUSH] = &&L_NAN_OP_PUSH,
        [NAN_OP_POP]   = &&L_NAN_OP_POP,   [NAN_OP_CALL] = &&L_NAN_OP_CALL,
        [NAN_OP_RET]   = &&L_NAN_OP_RET,   [NAN_OP_AND] = &&L_NAN_OP_AND,
        [NAN_OP_OR]    = &&L_NAN_OP_OR,    [NAN_OP_XOR] = &&L_NAN_OP_XOR,
        [NAN_OP_SHL]   = &&L_NAN_OP_SHL,   [NAN_OP_SHR] = &&L_NAN_OP_SHR,
        [NAN_OP_NOT]   = &&L_NAN_OP_NOT,   [NAN_OP_INC] = &&L_NAN_OP_INC,
        [NAN_OP_DEC]   = &&L_NAN_OP_DEC,   [NAN_OP_NOP] = &&L_NAN_OP_NOP,
        [NAN_OP_READC] = &&L_NAN_OP_READC, [NAN_OP_PUTS] = &&L_NAN_OP_PUTS,
        [NAN_OP_GETS]  = &&L_NAN_OP_GETS,  [NAN_OP_OPEN] = &&L_NAN_OP_OPEN,
        [NAN_OP_FREAD] = &&L_NAN_OP_FREAD, [NAN_OP_FWRITE] = &&L_NAN_OP_FWRITE,
        [NAN_OP_FCLOSE]= &&L_NAN_OP_FCLOSE,[NAN_OP_FLSH] = &&L_NAN_OP_FLSH,
        [NAN_OP_ARGC]  = &&L_NAN_OP_ARGC,  [NAN_OP_ARGS] = &&L_NAN_OP_ARGS,
        [NAN_OP_DECJNZ] = &&L_NAN_OP_DECJNZ, [NAN_OP_INCJNZ] = &&L_NAN_OP_INCJNZ,
        [NAN_OP_ADDJNZ] = &&L_NAN_OP_ADDJNZ, [NAN_OP_SUBJNZ] = &&L_NAN_OP_SUBJNZ,
        [NAN_OP_ADD_SUBJNZ] = &&L_NAN_OP_ADD_SUBJNZ,
        [NAN_OP_SUB_SUBJNZ] = &&L_NAN_OP_SUB_SUBJNZ,
        [NAN_OP_CMPJLT] = &&L_NAN_OP_CMPJLT, [NAN_OP_CMPJGT] = &&L_NAN_OP_CMPJGT,
        [NAN_OP_CMPJZ]  = &&L_NAN_OP_CMPJZ,  [NAN_OP_CMPJNZ] = &&L_NAN_OP_CMPJNZ,
        [NAN_OP_JITRUN] = &&L_NAN_OP_JITRUN,
        [NAN_OP_DATA]   = &&L_NAN_OP_DATA
    };
    static const void *disp_checked[256] = {
        [0 ... 255] = &&C_BAD,
        [NAN_OP_HALT]  = &&C_NAN_OP_HALT,  [NAN_OP_LI]  = &&C_NAN_OP_LI,
        [NAN_OP_MOV]   = &&C_NAN_OP_MOV,   [NAN_OP_ADD] = &&C_NAN_OP_ADD,
        [NAN_OP_SUB]   = &&C_NAN_OP_SUB,   [NAN_OP_MUL] = &&C_NAN_OP_MUL,
        [NAN_OP_DIV]   = &&C_NAN_OP_DIV,   [NAN_OP_MOD] = &&C_NAN_OP_MOD,
        [NAN_OP_LD]    = &&C_NAN_OP_LD,    [NAN_OP_ST]  = &&C_NAN_OP_ST,
        [NAN_OP_JMP]   = &&C_NAN_OP_JMP,   [NAN_OP_JZ]  = &&C_NAN_OP_JZ,
        [NAN_OP_JNZ]   = &&C_NAN_OP_JNZ,   [NAN_OP_JGT] = &&C_NAN_OP_JGT,
        [NAN_OP_JLT]   = &&C_NAN_OP_JLT,   [NAN_OP_CMP] = &&C_NAN_OP_CMP,
        [NAN_OP_PRINT] = &&C_NAN_OP_PRINT, [NAN_OP_PRTC] = &&C_NAN_OP_PRTC,
        [NAN_OP_READ]  = &&C_NAN_OP_READ,  [NAN_OP_PUSH] = &&C_NAN_OP_PUSH,
        [NAN_OP_POP]   = &&C_NAN_OP_POP,   [NAN_OP_CALL] = &&C_NAN_OP_CALL,
        [NAN_OP_RET]   = &&C_NAN_OP_RET,   [NAN_OP_AND] = &&C_NAN_OP_AND,
        [NAN_OP_OR]    = &&C_NAN_OP_OR,    [NAN_OP_XOR] = &&C_NAN_OP_XOR,
        [NAN_OP_SHL]   = &&C_NAN_OP_SHL,   [NAN_OP_SHR] = &&C_NAN_OP_SHR,
        [NAN_OP_NOT]   = &&C_NAN_OP_NOT,   [NAN_OP_INC] = &&C_NAN_OP_INC,
        [NAN_OP_DEC]   = &&C_NAN_OP_DEC,   [NAN_OP_NOP] = &&C_NAN_OP_NOP,
        [NAN_OP_READC] = &&C_NAN_OP_READC, [NAN_OP_PUTS] = &&C_NAN_OP_PUTS,
        [NAN_OP_GETS]  = &&C_NAN_OP_GETS,  [NAN_OP_OPEN] = &&C_NAN_OP_OPEN,
        [NAN_OP_FREAD] = &&C_NAN_OP_FREAD, [NAN_OP_FWRITE] = &&C_NAN_OP_FWRITE,
        [NAN_OP_FCLOSE]= &&C_NAN_OP_FCLOSE,[NAN_OP_FLSH] = &&C_NAN_OP_FLSH,
        [NAN_OP_ARGC]  = &&C_NAN_OP_ARGC,  [NAN_OP_ARGS] = &&C_NAN_OP_ARGS,
        [NAN_OP_DECJNZ] = &&C_NAN_OP_DECJNZ, [NAN_OP_INCJNZ] = &&C_NAN_OP_INCJNZ,
        [NAN_OP_ADDJNZ] = &&C_NAN_OP_ADDJNZ, [NAN_OP_SUBJNZ] = &&C_NAN_OP_SUBJNZ,
        [NAN_OP_ADD_SUBJNZ] = &&C_NAN_OP_ADD_SUBJNZ,
        [NAN_OP_SUB_SUBJNZ] = &&C_NAN_OP_SUB_SUBJNZ,
        [NAN_OP_CMPJLT] = &&C_NAN_OP_CMPJLT, [NAN_OP_CMPJGT] = &&C_NAN_OP_CMPJGT,
        [NAN_OP_CMPJZ]  = &&C_NAN_OP_CMPJZ,  [NAN_OP_CMPJNZ] = &&C_NAN_OP_CMPJNZ,
        [NAN_OP_JITRUN] = &&C_NAN_OP_JITRUN,
        [NAN_OP_DATA]   = &&C_NAN_OP_DATA
    };
#pragma GCC diagnostic pop
    /* one selection at entry: plain runs never touch the guards */
    const void *const *disp = (fuel || trace) ? disp_checked : disp_fast;
#else
    const void *const *disp = NULL;       /* portable switch path */
#endif

    /* decode + fuse + prebind, tail first (chains build backwards) */
    for (size_t i = n + 1; i-- > 0;)
        dc_refresh(dc, dcfn, mem, disp, i);

    size_t pc = 0;                        /* program counter, in instructions */
    u64 r[NAN_NUM_REGS] = {0};
    u64 steps = 0;
    clock_t t0 = clock();
    NanInstr cur;                 /* the instruction being executed */
    const NanInstr *in = &cur;
    NanJitCtx jctx;               /* reused for every JIT entry */
    jctx.regs = r;
    jctx.mem = mem;
    jctx.mem_words = mem_words;
    jctx.mmio_base = mmio_base;
    jctx.code_end = code_end;

#define RS(i, slot) r[(size_t)(i)->slot]

/* fetch = one decoded-cache read; the handler pointer is prebound in
 * the cache: one load, one jump */
#define NEXT do { in = &dc[pc]; steps++; goto *dcfn[pc++]; } while (0)

/* hot-loop detection: a backward jump gets 64 hits -> JIT the block.
 * disabled while tracing or under fuel (the native loop would hide
 * both from the interpreter, the sneaky bastard) */
#define HOTCHK(tgt, be) do { \
    if (hot && (size_t)(tgt) < (size_t)(be) && ++hot[tgt] == JIT_HOT) \
        jit_hot(dc, dcfn, disp, hot, (size_t)(tgt), (size_t)(be), \
                mmio_base, code_end, mem_words); \
} while (0)
#define FAULT(...) fault(p, mem, r, pc - 1, cfg, __VA_ARGS__)
/* checked trampoline: fuel + trace guards, then the shared body */
#define CASE(op) \
    C_##op: \
        if (fuel && steps > fuel) \
            FAULT("fuel exhausted (%llu steps)", (unsigned long long)fuel); \
        if (trace) trace_line(steps, pc - 1, in, r); \
    L_##op:

    NEXT;

#if !defined(NAN_VM_THREADED)

    /* ---- portable switch dispatch (checked on every instruction) ----
     * decodes from the cache too; no prebinding on this path */
#define NEXT break
#define FAULT(...) fault(p, mem, r, pc - 1, cfg, __VA_ARGS__)
#define CASE(op) case op:

    for (;;) {
        const u64 k = pc * 4;
        cur.op = (u32)mem[k];
        if (cur.op > NAN_MAX_OP)
            fault(p, mem, r, pc, cfg, "unknown opcode %llu", (unsigned long long)cur.op);
        cur.a = (i64)mem[k + 1];
        cur.b = (i64)mem[k + 2];
        cur.c = (i64)mem[k + 3];
        pc++;
        steps++;
        if (fuel && steps > fuel)
            FAULT("fuel exhausted (%llu steps)", (unsigned long long)fuel);
        if (trace)
            trace_line(steps, pc - 1, in, r);
        switch (in->op) {

#endif

/* ---- shared opcode bodies ---- */

/* bad-opcode trampolines: everything >= 42 lands here (the dispatch
 * tables are 256 entries wide, so there is no per step check) */
L_BAD:  FAULT("unknown opcode %u", in->op);
C_BAD:
    if (fuel && steps > fuel)
        FAULT("fuel exhausted (%llu steps)", (unsigned long long)fuel);
    if (trace) trace_line(steps, pc - 1, in, r);
    FAULT("unknown opcode %u", in->op);

CASE(NAN_OP_LI)   { RS(in, a) = (u64)in->b; NEXT; }
CASE(NAN_OP_MOV)  { RS(in, a) = RS(in, b); NEXT; }
CASE(NAN_OP_ADD)  { RS(in, a) = RS(in, b) + RS(in, c); NEXT; }
CASE(NAN_OP_SUB)  { RS(in, a) = RS(in, b) - RS(in, c); NEXT; }
CASE(NAN_OP_MUL)  { RS(in, a) = RS(in, b) * RS(in, c); NEXT; }

CASE(NAN_OP_DIV)  {
    if (RS(in, c) == 0) FAULT("division by zero");
    i64 x = (i64)RS(in, b), y = (i64)RS(in, c);
    RS(in, a) = (u64)((x == INT64_MIN && y == -1) ? INT64_MIN : x / y);
    NEXT;
}
CASE(NAN_OP_MOD)  {
    if (RS(in, c) == 0) FAULT("modulo by zero");
    i64 x = (i64)RS(in, b), y = (i64)RS(in, c);
    RS(in, a) = (u64)(y == -1 ? 0 : x % y);
    NEXT;
}

CASE(NAN_OP_LD)   {
    u64 addr = RS(in, b);
    if (addr >= mem_words)
        FAULT("memory read out of bounds (addr %llu, mem has %llu words)",
              (unsigned long long)addr, (unsigned long long)mem_words);
    if (addr >= mmio_base) { RS(in, a) = mmio_read(addr - mmio_base, mem); NEXT; }
    RS(in, a) = mem[addr];
    NEXT;
}
CASE(NAN_OP_ST)   {
    u64 addr = RS(in, a);
    if (addr >= mem_words)
        FAULT("memory write out of bounds (addr %llu, mem has %llu words)",
              (unsigned long long)addr, (unsigned long long)mem_words);
    if (addr >= mmio_base) { mmio_write(addr - mmio_base, RS(in, b), mem, mem_words); NEXT; }
    mem[addr] = RS(in, b);
    if (addr < code_end) {                       /* self-mod: refresh this
                                                    slot AND the one before
                                                    (it may prefix into us) */
        u64 s = addr / 4;
        dc_refresh(dc, dcfn, mem, disp, s);
        if (s) dc_refresh(dc, dcfn, mem, disp, s - 1);
    }
    NEXT;
}

CASE(NAN_OP_JMP)  { pc = (size_t)in->a; NEXT; }
CASE(NAN_OP_JZ)   { HOTCHK(in->b, pc - 1); if (RS(in, a) == 0)      pc = (size_t)in->b; NEXT; }
CASE(NAN_OP_JNZ)  { HOTCHK(in->b, pc - 1); if (RS(in, a) != 0)      pc = (size_t)in->b; NEXT; }
CASE(NAN_OP_JGT)  { HOTCHK(in->b, pc - 1); if ((i64)RS(in, a) >  0) pc = (size_t)in->b; NEXT; }
CASE(NAN_OP_JLT)  { HOTCHK(in->b, pc - 1); if ((i64)RS(in, a) <  0) pc = (size_t)in->b; NEXT; }

CASE(NAN_OP_CMP)  {
    i64 x = (i64)RS(in, b), y = (i64)RS(in, c);
    RS(in, a) = (u64)(x < y ? -1 : (x > y ? 1 : 0));
    NEXT;
}

CASE(NAN_OP_PRINT) {
    /* hand rolled itoa: same output as printf("%lld\n"), way cheaper */
    char buf[24];
    int pos = 24;
    u64 v = RS(in, a);
    i64 sv = (i64)v;
    buf[--pos] = '\n';
    if (sv < 0) {
        u64 mag = 0 - v;                 /* exact, incl INT64_MIN */
        do { buf[--pos] = (char)('0' + (mag % 10)); mag /= 10; } while (mag);
        buf[--pos] = '-';
    } else {
        do { buf[--pos] = (char)('0' + (v % 10)); v /= 10; } while (v);
    }
    fwrite(buf + pos, 1, (size_t)(24 - pos), stdout);
    NEXT;
}
CASE(NAN_OP_PRTC)  { fputc((int)(RS(in, a) & 0xFF), stdout); NEXT; }
CASE(NAN_OP_READ)  { RS(in, a) = (u64)vm_read_i64(); NEXT; }

CASE(NAN_OP_PUSH)  {
    if (dsp >= NAN_STACK_WORDS) FAULT("data stack overflow");
    mem[ds_base + dsp++] = RS(in, a);   /* the stack lives in memory too */
    NEXT;
}
CASE(NAN_OP_POP)   {
    if (dsp == 0) FAULT("data stack underflow");
    RS(in, a) = mem[ds_base + --dsp];
    NEXT;
}

CASE(NAN_OP_CALL)  {
    if (csp >= NAN_STACK_WORDS) FAULT("call stack overflow");
    mem[cs_base + csp++] = pc;       /* return address */
    pc = (size_t)in->a;
    NEXT;
}
CASE(NAN_OP_RET)   {
    if (csp == 0) FAULT("RET with empty call stack");
    pc = (size_t)mem[cs_base + --csp];
    NEXT;
}

CASE(NAN_OP_AND)  { RS(in, a) = RS(in, b) & RS(in, c); NEXT; }
CASE(NAN_OP_OR)   { RS(in, a) = RS(in, b) | RS(in, c); NEXT; }
CASE(NAN_OP_XOR)  { RS(in, a) = RS(in, b) ^ RS(in, c); NEXT; }
CASE(NAN_OP_SHL)  { RS(in, a) = RS(in, b) << (RS(in, c) & 63); NEXT; }
CASE(NAN_OP_SHR)  { RS(in, a) = RS(in, b) >> (RS(in, c) & 63); NEXT; }
CASE(NAN_OP_NOT)  { RS(in, a) = ~RS(in, b); NEXT; }
CASE(NAN_OP_INC)  { RS(in, a) = RS(in, a) + 1; NEXT; }
CASE(NAN_OP_DEC)  { RS(in, a) = RS(in, a) - 1; NEXT; }
CASE(NAN_OP_NOP)  { NEXT; }

CASE(NAN_OP_READC) {
    int c = getchar();
    RS(in, a) = (c == EOF) ? (u64)(i64)-1 : (u64)(unsigned char)c;
    NEXT;
}

/* ---- I/O extension (33..41) ---- */

CASE(NAN_OP_PUTS)  {
    u64 addr = RS(in, a);
    while (addr < mem_words && mem[addr] != 0) {
        fputc((int)(mem[addr] & 0xFF), stdout);
        addr++;
    }
    NEXT;
}

CASE(NAN_OP_GETS)  {
    u64 addr = RS(in, b);
    u64 max = RS(in, c);
    if (max > mem_words || addr > mem_words - max)
        FAULT("GETS destination out of bounds");
    u64 cnt = 0;
    int c;
    while (cnt < max && (c = getchar()) != EOF && c != '\n') {
        mem[addr + cnt] = (u64)(unsigned char)c;
        cnt++;
    }
    mem[addr + cnt] = 0;
    for (u64 w = (addr + cnt) / 4 + 1; w-- > addr / 4;)
        if (w * 4 < code_end) dc_refresh(dc, dcfn, mem, disp, w);
    RS(in, a) = (u64)cnt;
    NEXT;
}

CASE(NAN_OP_OPEN)  {
    u64 paddr = RS(in, b);
    u64 mode = RS(in, c);
    char path[512];
    size_t plen = 0;
    while (paddr + plen < mem_words && mem[paddr + plen] != 0) {
        if (plen >= sizeof(path) - 1) FAULT("OPEN path too long");
        path[plen] = (char)(mem[paddr + plen] & 0xFF);
        plen++;
    }
    if (paddr + plen >= mem_words) FAULT("OPEN unterminated path string");
    path[plen] = '\0';
    const char *m = (mode == 0) ? "r" : (mode == 1) ? "w" : (mode == 2) ? "a" : NULL;
    if (!m) FAULT("OPEN bad mode (%llu; use 0=r, 1=w, 2=a)", (unsigned long long)mode);
    i64 h = -1;
    for (int s = 3; s < NAN_MAX_FH; s++)
        if (!fh[s]) { h = s; break; }
    if (h >= 0) {
        FILE *fp = fopen(path, m);
        if (fp) fh[h] = fp; else h = -1;
    }
    RS(in, a) = (u64)h;
    NEXT;
}

CASE(NAN_OP_FREAD) {
    u64 h = RS(in, c);
    u64 addr = RS(in, b);
    u64 max = RS(in, a);
    if (h >= NAN_MAX_FH || !fh[h]) { RS(in, a) = (u64)(i64)-1; NEXT; }
    if (max > mem_words || addr > mem_words - max)
        FAULT("FREAD destination out of bounds");
    u64 got = 0;
    int c;
    while (got < max && (c = fgetc(fh[h])) != EOF) {
        mem[addr + got] = (u64)(unsigned char)c;   /* byte -> word */
        got++;
    }
    if (ferror(fh[h])) { RS(in, a) = (u64)(i64)-1; NEXT; }
    if (addr + got < mem_words) mem[addr + got] = 0;   /* NUL-terminate */
    for (u64 w = (addr + got) / 4 + 1; w-- > addr / 4;)
        if (w * 4 < code_end) dc_refresh(dc, dcfn, mem, disp, w);
    RS(in, a) = got;
    NEXT;
}

CASE(NAN_OP_FWRITE) {
    u64 h = RS(in, c);
    u64 addr = RS(in, b);
    u64 max = RS(in, a);
    if (h >= NAN_MAX_FH || !fh[h]) { RS(in, a) = (u64)(i64)-1; NEXT; }
    if (addr >= mem_words) FAULT("FWRITE source out of bounds");
    u64 avail = mem_words - addr;
    u64 len = 0;
    while (len < max && len < avail && mem[addr + len] != 0) len++;
    u64 put = 0;
    for (; put < len; put++)
        fputc((int)(mem[addr + put] & 0xFF), fh[h]);  /* word -> byte */
    RS(in, a) = ferror(fh[h]) ? (u64)(i64)-1 : put;
    NEXT;
}

CASE(NAN_OP_FCLOSE) {
    u64 h = RS(in, a);
    if (h < 3 || h >= NAN_MAX_FH || !fh[h]) { RS(in, a) = (u64)(i64)-1; NEXT; }
    fclose(fh[h]);
    fh[h] = NULL;
    RS(in, a) = 0;
    NEXT;
}

CASE(NAN_OP_FLSH)  {
    u64 h = RS(in, a);
    if (h < 1 || h >= NAN_MAX_FH || !fh[h]) { RS(in, a) = (u64)(i64)-1; NEXT; }
    fflush(fh[h]);
    RS(in, a) = 0;
    NEXT;
}

/* fused loop ops: do the op, then take the JNZ's target from the
 * NEXT slot (in[1].b) when the result is nonzero. when zero we skip
 * over the JNZ slot. one dispatch instead of two */
CASE(NAN_OP_DECJNZ) {
    /* snapshot operands: a hot install overwrites our own cache slot */
    size_t rd = (size_t)in->a, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    r[rd] = r[rd] - 1;
    pc += (r[rd] == 0);
    if (r[rd]) pc = tg;
    NEXT;
}
CASE(NAN_OP_INCJNZ) {
    size_t rd = (size_t)in->a, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    r[rd] = r[rd] + 1;
    pc += (r[rd] == 0);
    if (r[rd]) pc = tg;
    NEXT;
}
CASE(NAN_OP_ADDJNZ) {
    size_t rd = (size_t)in->a, ra = (size_t)in->b, rb = (size_t)in->c, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    r[rd] = r[ra] + r[rb];
    pc += (r[rd] == 0);
    if (r[rd]) pc = tg;
    NEXT;
}
CASE(NAN_OP_SUBJNZ) {
    size_t rd = (size_t)in->a, ra = (size_t)in->b, rb = (size_t)in->c, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    r[rd] = r[ra] - r[rb];
    pc += (r[rd] == 0);
    if (r[rd]) pc = tg;
    NEXT;
}

/* triple fusion: ADD/SUB + SUBJNZ in one dispatch. slot layout:
 * in[0] = the leading setter, in[1] = the SUB (tested reg), in[2] =
 * the JNZ (its b is the target). taken -> jump, else skip both slots */
CASE(NAN_OP_ADD_SUBJNZ) {
    size_t a0 = (size_t)in[0].a, b0 = (size_t)in[0].b, c0 = (size_t)in[0].c;
    size_t a1 = (size_t)in[1].a, b1 = (size_t)in[1].b, c1 = (size_t)in[1].c;
    size_t tg = (size_t)in[2].b;
    HOTCHK(tg, pc + 1);
    r[a0] = r[b0] + r[c0];
    r[a1] = r[b1] - r[c1];
    pc = r[a1] ? tg : pc + 2;
    NEXT;
}
CASE(NAN_OP_SUB_SUBJNZ) {
    size_t a0 = (size_t)in[0].a, b0 = (size_t)in[0].b, c0 = (size_t)in[0].c;
    size_t a1 = (size_t)in[1].a, b1 = (size_t)in[1].b, c1 = (size_t)in[1].c;
    size_t tg = (size_t)in[2].b;
    HOTCHK(tg, pc + 1);
    r[a0] = r[b0] - r[c0];
    r[a1] = r[b1] - r[c1];
    pc = r[a1] ? tg : pc + 2;
    NEXT;
}

/* the hot loop became native code: run it, adopt the exit pc. bails
 * (MMIO, code region, OOB) come back flagged and the interpreter
 * finishes that one instruction itself */
/* $$write data slot (53): executing one means you jumped into your
 * own data. the machine halts politely instead of shitting itself */
CASE(NAN_OP_DATA) {
    int code = (int)(r[0] & 0xFF);
    free(mem); free(dc); free(dcfn); free(hot);
    nan_jit_reset();
    fflush(stdout);
    return code;
}

CASE(NAN_OP_JITRUN) {
#ifdef NAN_JIT_STUB
    pc = pc;                        /* debug: skip the native call */
#else
    jctx.bail_pc = pc - 1;
    u64 ret = nan_jit_run((i32)in->a, &jctx);
    pc = (ret >> 63) ? (size_t)jctx.bail_pc : (size_t)ret;
#endif
    NEXT;
}

/* compare + conditional jump fusion: CMP rd,ra,rb then Jcc rd,addr.
 * one dispatch does the compare and the branch. slot layout:
 * in[0] = the CMP, in[1] = the Jcc (its b is the target) */
CASE(NAN_OP_CMPJLT) {
    size_t a = (size_t)in->a, b = (size_t)in->b, c = (size_t)in->c, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    i64 x = (i64)r[b], y = (i64)r[c];
    r[a] = (u64)(x < y ? -1 : (x > y ? 1 : 0));
    pc = (x < y) ? tg : pc + 1;
    NEXT;
}
CASE(NAN_OP_CMPJGT) {
    size_t a = (size_t)in->a, b = (size_t)in->b, c = (size_t)in->c, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    i64 x = (i64)r[b], y = (i64)r[c];
    r[a] = (u64)(x < y ? -1 : (x > y ? 1 : 0));
    pc = (x > y) ? tg : pc + 1;
    NEXT;
}
CASE(NAN_OP_CMPJZ) {
    size_t a = (size_t)in->a, b = (size_t)in->b, c = (size_t)in->c, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    i64 x = (i64)r[b], y = (i64)r[c];
    r[a] = (u64)(x < y ? -1 : (x > y ? 1 : 0));
    pc = (x == y) ? tg : pc + 1;
    NEXT;
}
CASE(NAN_OP_CMPJNZ) {
    size_t a = (size_t)in->a, b = (size_t)in->b, c = (size_t)in->c, tg = (size_t)in[1].b;
    HOTCHK(tg, pc);
    i64 x = (i64)r[b], y = (i64)r[c];
    r[a] = (u64)(x < y ? -1 : (x > y ? 1 : 0));
    pc = (x != y) ? tg : pc + 1;
    NEXT;
}

CASE(NAN_OP_ARGC)  { RS(in, a) = (u64)prog_argc; NEXT; }

CASE(NAN_OP_ARGS)  {
    u64 idx = RS(in, a);
    u64 addr = RS(in, b);
    if (prog_argv == NULL || idx >= (u64)prog_argc) { RS(in, a) = (u64)(i64)-1; NEXT; }
    const char *s = prog_argv[idx];
    u64 len = 0;
    while (s[len]) len++;
    if (len + 1 > mem_words || addr > mem_words - (len + 1))
        FAULT("ARGS destination out of bounds");
    for (u64 k = 0; k < len; k++)
        mem[addr + k] = (u64)(unsigned char)s[k];
    mem[addr + len] = 0;
    for (u64 w = (addr + len) / 4 + 1; w-- > addr / 4;)
        if (w * 4 < code_end) dc_refresh(dc, dcfn, mem, disp, w);
    RS(in, a) = (u64)len;
    NEXT;
}

CASE(NAN_OP_HALT)  {
    int code = (int)(r[0] & 0xFF);
    if (stats) {
        stats->steps = steps;
        stats->secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        stats->exit_code = code;
    }
    free(mem); free(dc); free(dcfn); free(hot);
    nan_jit_reset();
    fflush(stdout);
    return code;
}

#if defined(NAN_VM_THREADED)
    /* the dispatch table covers every validated opcode; unreachable */
    die("vm: unknown opcode %u at instruction %zu", in->op, pc - 1);
#else
    default:
        die("vm: unknown opcode %u at instruction %zu", in->op, pc - 1);
        }
    }
#endif
}

/* READ (18): grab one whitespace-delimited signed decimal number off
 * stdin. returns 0 at end of input (good enough for everyone) */
static i64 vm_read_i64(void)
{
    int c;
    do {
        c = getchar();
    } while (c == ' ' || c == '\t' || c == '\n' || c == '\r');

    if (c == EOF) return 0;

    i64 sign = 1;
    if (c == '-') { sign = -1; c = getchar(); }
    else if (c == '+') { c = getchar(); }

    i64 v = 0;
    int any = 0;
    while (c >= '0' && c <= '9') {
        any = 1;
        v = v * 10 + (c - '0');
        c = getchar();
    }
    if (c != EOF && c != ' ' && c != '\t' && c != '\n' && c != '\r')
        ungetc(c, stdin);
    if (!any) return 0;
    return sign * v;
}
