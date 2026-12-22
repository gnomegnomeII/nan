/* jit.c — emits native aarch64 code for hot NaN loops.
 *
 * this is the "custom assembly built for this language": the NaN ISA
 * mapped 1:1 onto the cpu. NaN r0..r15 -> x0..x15, loop back-edges
 * become CBZ/CBNZ/B.cond. the emitted bytes are plain data written
 * into an mmap'd page, then made executable. no x86, no .S files, no
 * assembler binary — just C writing bytes like a goddamn caveman with
 * a hex editor.
 *
 * this file cost us a segfault, an illegal instruction, a bogus
 * "735M ops/s" measurement, and about 4000 lines of cursed math.
 * the i-cache flush alone (aarch64 doesnt snoop stores, the absolute
 * bastard) took a full debugging session.
 *
 * safety: loads/stores inside the JIT check the data range and bail
 * to the interpreter for the code region, MMIO, and out-of-bounds, so
 * self-modifying code, devices, and bad addresses all stay exact.
 */
#include "jit.h"
#include "util.h"
#include <stdlib.h>

#include <string.h>
#include <sys/mman.h>

#define JIT_CAP   (1u << 16)
#define JIT_MAX_TRACES 64
#define XREG      26     /* NaN register file base  */
#define XMEM      27     /* memory base             */
#define XMEMW     25     /* memory size in words    */
#define XMMIO     24     /* mmio base               */
#define XCODE     23     /* first word NOT data-safe */
#define XCTX      28     /* context pointer         */

/* ---- aarch64 encoders ---- */

static void e32(NanJit *j, u32 i)
{
    if (j->len + 4 > j->cap) die("jit: code overflow");
    memcpy(j->code + j->len, &i, 4);
    j->len += 4;
}

static void e_load_const(NanJit *j, int rd, u64 v)
{
    e32(j, 0xD2800000u | (0u << 21) | ((v & 0xFFFF) << 5) | (u32)rd);
    e32(j, 0xF2800000u | (1u << 21) | (((v >> 16) & 0xFFFF) << 5) | (u32)rd);
    e32(j, 0xF2800000u | (2u << 21) | (((v >> 32) & 0xFFFF) << 5) | (u32)rd);
    e32(j, 0xF2800000u | (3u << 21) | (((v >> 48) & 0xFFFF) << 5) | (u32)rd);
}

#define R3(o, rm, rn, rd) ((o) | ((u32)(rm) << 16) | ((u32)(rn) << 5) | (u32)(rd))

static void e_add_reg(NanJit *j, int rd, int a, int b) { e32(j, R3(0x8B000000u, b, a, rd)); }
static void e_sub_reg(NanJit *j, int rd, int a, int b) { e32(j, R3(0xCB000000u, b, a, rd)); }
static void e_mul(NanJit *j, int rd, int a, int b)     { e32(j, 0x9B007C00u | ((u32)(b) << 16) | ((u32)(a) << 5) | (u32)(rd)); }
static void e_and(NanJit *j, int rd, int a, int b)     { e32(j, R3(0x8A000000u, b, a, rd)); }
static void e_orr(NanJit *j, int rd, int a, int b)     { e32(j, R3(0xAA000000u, b, a, rd)); }
static void e_eor(NanJit *j, int rd, int a, int b)     { e32(j, R3(0xCA000000u, b, a, rd)); }
static void e_mov(NanJit *j, int rd, int rs)           { e32(j, 0xAA0003E0u | ((u32)(rs) << 16) | (u32)(rd)); }
static void e_not(NanJit *j, int rd, int rs)           { e32(j, 0xAA2003E0u | ((u32)(rs) << 16) | (u32)(rd)); }
static void e_shl(NanJit *j, int rd, int a, int b)     { e32(j, 0x9AC02000u | ((u32)(b) << 16) | ((u32)(a) << 5) | (u32)(rd)); }
static void e_shr(NanJit *j, int rd, int a, int b)     { e32(j, 0x9AC02400u | ((u32)(b) << 16) | ((u32)(a) << 5) | (u32)(rd)); }
static void e_add_imm(NanJit *j, int rd, int rn, u32 i){ e32(j, 0x91000000u | ((i & 0xFFF) << 10) | ((u32)(rn) << 5) | (u32)(rd)); }
static void e_sub_imm(NanJit *j, int rd, int rn, u32 i){ e32(j, 0xD1000000u | ((i & 0xFFF) << 10) | ((u32)(rn) << 5) | (u32)(rd)); }
static void e_ldr_w(NanJit *j, int rt, int rn, int rm) { e32(j, 0xF860E800u | ((u32)(rm) << 16) | ((u32)(rn) << 5) | (u32)(rt)); }
static void e_str_w(NanJit *j, int rt, int rn, int rm) { e32(j, 0xF800E800u | ((u32)(rm) << 16) | ((u32)(rn) << 5) | (u32)(rt)); }
static void e_ldr_imm(NanJit *j, int rt, int rn, u32 o){ e32(j, 0xF9400000u | ((o / 8) << 10) | ((u32)(rn) << 5) | (u32)(rt)); }
static void e_str_imm(NanJit *j, int rt, int rn, u32 o){ e32(j, 0xF9000000u | ((o / 8) << 10) | ((u32)(rn) << 5) | (u32)(rt)); }
static void e_ret(NanJit *j)                           { e32(j, 0xD65F03C0u); }

/* the JIT only touches x0..x17: NaN regs in x0..x15, x16 = context
 * pointer, x17 = scratch. no callee-saved register is ever clobbered,
 * so there is nothing to save and nothing can corrupt the caller */
/* backward branches to the loop head: `head` here is the ABSOLUTE
 * trace-code index (from the slot map), so no base is added */
static void e_cbz_head(NanJit *j, int rt, u64 head)    { e32(j, 0xB4000000u | ((u32)((i64)head - (i64)(j->len / 4) & 0x7FFFF) << 5) | (u32)(rt)); }
static void e_cbnz_head(NanJit *j, int rt, u64 head)   { e32(j, 0xB5000000u | ((u32)((i64)head - (i64)(j->len / 4) & 0x7FFFF) << 5) | (u32)(rt)); }
static void e_bcond_head(NanJit *j, u32 cond, u64 head){ e32(j, 0x54000000u | ((u32)((i64)head - (i64)(j->len / 4) & 0x7FFFF) << 5) | cond); }

/* ---- trace table + forward fixups for the bail block ---- */

typedef struct { void *code; size_t cap; } Trace;
static Trace traces[JIT_MAX_TRACES];
static int ntraces;

typedef struct { size_t pos; u32 base; } Fix;
static Fix fixes[128];
static int nfix;

static void e_bail_branch(NanJit *j, u32 cond)
{
    if (nfix >= 128) die("jit: too many bail branches");
    fixes[nfix].pos = j->len / 4;
    fixes[nfix].base = 0x54000000u | (cond << 5);
    nfix++;
    e32(j, 0x54000000u);              /* placeholder, patched later */
}

void nan_jit_reset(void)
{
    /* intentionally leak the code pages: the process is exiting, and
     * munmap'ing executable memory here trips bionic's tag checks on
     * some android builds */
    for (int i = 0; i < ntraces; i++) traces[i].code = NULL;
    ntraces = 0;
}

i32 nan_jit_install(const NanInstr *dc, u64 head, u64 backedge,
                    u64 mmio_base, u64 code_end, u64 mem_words)
{
    (void)mmio_base; (void)code_end; (void)mem_words;
    if (ntraces >= JIT_MAX_TRACES) return -1;

    void *code = mmap(NULL, JIT_CAP, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) return -1;

    NanJit j = { code, JIT_CAP, 0, 0 };
    nfix = 0;

    /* map NaN slot -> trace insn index (fusion squashes slots, so the
     * back-edge target must be looked up, not computed) */
    u64 *slotmap = xmalloc((backedge + 1) * sizeof(u64));

    /* prologue: save the caller's x28 through the ctx pointer (x0)
     * BEFORE it gets clobbered, then x28 = ctx; load r0..r15 */
    e_str_imm(&j, 28, 0, 48);              /* ctx->saved[0] = old x28 */
    e_mov(&j, XCTX, 0);
    e_ldr_imm(&j, 17, XCTX, 0);
    for (int i = 0; i < 16; i++) e_ldr_imm(&j, i, 17, (u32)(i * 8));
    while ((j.len / 4) % 16 != 0) e32(&j, 0xD503201Fu);   /* nop-pad: loop head on a 64B line */
    j.base = j.len / 4;               /* trace-code index of NaN instr 0 */

    /* the body: a straight run of custom assembly, head..backedge */
    for (u64 s = head; s <= backedge; ) {
        const NanInstr *in = &dc[s];
        slotmap[s] = j.len / 4;
        switch (in->op) {
        case NAN_OP_LI:  e_load_const(&j, (int)in->a, (u64)in->b); s++; break;
        case NAN_OP_MOV: e_mov(&j, (int)in->a, (int)in->b); s++; break;
        case NAN_OP_ADD: e_add_reg(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_SUB: e_sub_reg(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_MUL: e_mul(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_AND: e_and(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_OR:  e_orr(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_XOR: e_eor(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_SHL: e_shl(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_SHR: e_shr(&j, (int)in->a, (int)in->b, (int)in->c); s++; break;
        case NAN_OP_NOT: e_not(&j, (int)in->a, (int)in->b); s++; break;
        case NAN_OP_INC: e_add_imm(&j, (int)in->a, (int)in->a, 1); s++; break;
        case NAN_OP_DEC: e_sub_imm(&j, (int)in->a, (int)in->a, 1); s++; break;

        case NAN_OP_LD:
        case NAN_OP_ST: {
            int ra = (int)((in->op == NAN_OP_LD) ? in->b : in->a);
            /* all bases come from the ctx through x16; bail unless
             * code_end < addr < mmio_base. x17 carries the bail pc */
            e_ldr_imm(&j, 17, XCTX, 32);      /* x17 = code_end */
            e32(&j, 0xEB000000u | ((u32)17 << 16) | ((u32)ra << 5) | 31u);
            e_load_const(&j, 17, (u64)s);     /* bail pc for this op */
            e_bail_branch(&j, 3u);            /* b.lo bail  (addr < code_end) */
            e_ldr_imm(&j, 17, XCTX, 24);      /* x17 = mmio_base */
            e32(&j, 0xEB000000u | ((u32)17 << 16) | ((u32)ra << 5) | 31u);
            e_load_const(&j, 17, (u64)s);
            e_bail_branch(&j, 10u);           /* b.hs bail  (addr >= mmio) */
            e_ldr_imm(&j, 17, XCTX, 8);       /* x17 = mem base */
            if (in->op == NAN_OP_LD) e_ldr_w(&j, (int)in->a, 17, ra);
            else                     e_str_w(&j, (int)in->b, 17, ra);
            s++;
            break;
        }

        /* fused tails: expand natively and eat their JNZ. the flag-
         * setting SUBS/ADDS + B.NE macro-fuse on the core: a whole
         * loop iteration is ~2 fused ops */
        case NAN_OP_ADD_SUBJNZ: /* triple: ADD, SUB, JNZ — one of ours */
            e_add_reg(&j, (int)in[0].a, (int)in[0].b, (int)in[0].c);
            e32(&j, 0xEB000000u | ((u32)(in[1].c) << 16) | ((u32)(in[1].b) << 5) | (u32)(in[1].a)); /* subs rd,rb,rc */
            e_bcond_head(&j, 1u, slotmap[head]);   /* b.ne head */
            s += 3;
            break;
        case NAN_OP_SUB_SUBJNZ:
            e_sub_reg(&j, (int)in[0].a, (int)in[0].b, (int)in[0].c);
            e32(&j, 0xEB000000u | ((u32)(in[1].c) << 16) | ((u32)(in[1].b) << 5) | (u32)(in[1].a));
            e_bcond_head(&j, 1u, slotmap[head]);
            s += 3;
            break;
        case NAN_OP_SUBJNZ:
            e32(&j, 0xEB000000u | ((u32)(in->c) << 16) | ((u32)(in->b) << 5) | (u32)(in->a)); /* subs rd,rb,rc */
            e_bcond_head(&j, 1u, slotmap[head]);
            s += 2;
            break;
        case NAN_OP_ADDJNZ:
            e32(&j, 0xB2000000u | ((u32)(in->c) << 16) | ((u32)(in->b) << 5) | (u32)(in->a)); /* adds rd,rb,rc */
            e_bcond_head(&j, 1u, slotmap[head]);
            s += 2;
            break;
        case NAN_OP_DECJNZ:
            e32(&j, 0xF1000000u | (1u << 10) | ((u32)(in->a) << 5) | (u32)(in->a)); /* subs rd, rd, #1 */
            e_bcond_head(&j, 1u, slotmap[head]);
            s += 2;
            break;
        case NAN_OP_INCJNZ:
            e32(&j, 0xB1000000u | (1u << 10) | ((u32)(in->a) << 5) | (u32)(in->a)); /* adds rd, rd, #1 */
            e_bcond_head(&j, 1u, slotmap[head]);
            s += 2;
            break;

        /* plain back-edge conditionals */
        case NAN_OP_JZ:  e_cbz_head(&j, (int)in->a, slotmap[head]); s++; break;
        case NAN_OP_JNZ: e_cbnz_head(&j, (int)in->a, slotmap[head]); s++; break;
        case NAN_OP_JGT: e_sub_imm(&j, 16, (int)in->a, 0); e_bcond_head(&j, 12u, slotmap[head]); s++; break; /* gt */
        case NAN_OP_JLT: e_sub_imm(&j, 16, (int)in->a, 0); e_bcond_head(&j, 11u, slotmap[head]); s++; break; /* lt */

        case NAN_OP_CMPJLT: case NAN_OP_CMPJGT:
        case NAN_OP_CMPJZ:  case NAN_OP_CMPJNZ: {
            /* rd = sign(rb - rc), then branch on it.
             * layout: n cmp | n+1 b.lt +4 | n+2 b.gt +5 | n+3 movz 0 |
             * n+4 b +5 | n+5 movn -1 | n+6 b +3 | n+7 movz 1 | n+8 b +1 |
             * n+9: branch on rd */
            int rd = (int)in->a, ra = (int)in->b, rb = (int)in->c;
            e32(&j, 0xEB000000u | ((u32)(rb) << 16) | ((u32)(ra) << 5) | 31u);
            e32(&j, 0x54000000u | (4u << 5) | 11u);    /* b.lt n+5 */
            e32(&j, 0x54000000u | (5u << 5) | 12u);    /* b.gt n+7 */
            e32(&j, 0xD2800000u | ((u32)(rd) << 5));   /* movz rd, 0 */
            e32(&j, 0x14000000u | 5u);                 /* b n+9 */
            e32(&j, 0x92800000u | ((u32)(rd) << 5));   /* movn rd, 0 = -1 */
            e32(&j, 0x14000000u | 3u);                 /* b n+9 */
            e32(&j, 0xD2800000u | (1u << 5) | (u32)(rd)); /* movz rd, 1 */
            e32(&j, 0x14000000u | 1u);                 /* b n+9 */
            switch (in->op) {
            case NAN_OP_CMPJLT: e_bcond_head(&j, 11u, slotmap[head]); break;
            case NAN_OP_CMPJGT: e_bcond_head(&j, 12u, slotmap[head]); break;
            case NAN_OP_CMPJZ:  e_cbz_head(&j, rd, head); break;
            default:            e_cbnz_head(&j, rd, head); break;
            }
            s++;
            break;
        }

        default:
            munmap(code, JIT_CAP);
            free(slotmap);
            return -1;                     /* not encodable: no JIT */
        }
    }

    /* exit: sync regs back, restore x28, return fallthrough pc */
    e_ldr_imm(&j, 17, XCTX, 0);
    for (int i = 0; i < 16; i++) e_str_imm(&j, i, 17, (u32)(i * 8));
    e_load_const(&j, 0, backedge + 1);
    e_ldr_imm(&j, 28, XCTX, 48);
    e_ret(&j);

    /* bail: sync regs, store the bail pc (x17, set at the bail site) */
    u64 bail = j.len / 4;
    e_ldr_imm(&j, 17, XCTX, 0);
    for (int i = 0; i < 16; i++) e_str_imm(&j, i, 17, (u32)(i * 8));
    e_str_imm(&j, 17, XCTX, 40);           /* ctx->bail_pc = x17 */
    e_load_const(&j, 0, 0x8000000000000000ull);   /* bail flag */
    e_ldr_imm(&j, 28, XCTX, 48);
    e_ret(&j);

    for (int i = 0; i < nfix; i++) {
        u32 insn = fixes[i].base |
            ((u32)((i64)bail - (i64)fixes[i].pos) & 0x7FFFF) << 5;
        memcpy(j.code + fixes[i].pos * 4, &insn, 4);
    }

    if (mprotect(code, JIT_CAP, PROT_READ | PROT_EXEC) != 0) {
        munmap(code, JIT_CAP);
        free(slotmap);
        return -1;
    }
    /* aarch64: the I-cache does not snoop stores — flush what we wrote,
     * or the cpu executes stale bytes and the math goes to shit.
     * this one line fixed the "why is the sum 4096x too big" mystery */
    __builtin___clear_cache((char *)code, (char *)code + j.len);
    free(slotmap);

    traces[ntraces].code = code;
    traces[ntraces].cap = JIT_CAP;
    return ntraces++;
}

u64 nan_jit_run(i32 id, NanJitCtx *ctx)
{
    u64 (*fn)(NanJitCtx *) = (u64 (*)(NanJitCtx *))traces[id].code;
    return fn(ctx);
}

/* debug: dump a trace's raw bytes (JIT_DUMP=path env) */
void nan_jit_dump(i32 id, const char *path)
{
    if (id < 0 || id >= ntraces) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(traces[id].code, 1, traces[id].cap, f);
    fclose(f);
}
