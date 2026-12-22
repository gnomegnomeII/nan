/* jit_x86.c — the x86-64 backend of the NaN hot-loop JIT.
 *
 * emits native x86-64 for the same custom assembly the aarch64
 * backend covers, following **the NaN ABI** (docs/ABI.md) — our own
 * calling convention, not the C ABIs: the register mapping, the
 * reserved registers and the return protocol are all NaN's. the one
 * courtesy we extend to the host is restoring what the HOST abi
 * calls callee-saved, because we live in its process.
 *
 * layout of the emitted trace:
 *   prologue (save host regs, rbp = mem, load NaN regs from ctx)
 *   body     (the straight-line custom assembly, 64B-aligned head)
 *   exit     (sync regs to ctx, restore, return exit pc)
 *   bail     (sync, return pc | 1<<63 — the interpreter finishes
 *             that one instruction itself)
 *
 * compiled on x86-64 hosts; on other arches this file is empty.
 *
 * STATUS: draft — the encoder needs instruction-by-instruction
 * verification on real silicon before it ships, so the build only
 * includes it with -DNAN_JIT_X86_READY. until then x86-64 hosts run
 * the pure interpreter (the aarch64 backend is the verified one).
 */
#if defined(__x86_64__) && defined(NAN_JIT_X86_READY)

#include "jit.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define JIT_CAP (1u << 16)
#define JIT_MAX_TRACES 64

typedef struct { void *code; size_t cap; size_t len; } NanJitX;
typedef struct { size_t at; u32 base; } Fix;
static Fix fixes[128];
static int nfix;

typedef struct { void *code; size_t cap; } Trace;
static Trace traces[JIT_MAX_TRACES];
static int ntraces;

/* NaN ABI (x86-64) register assignment — ours, not the C ABI's:
 *   rdi = context pointer (whole trace)     rbp = memory base
 *   rcx = address scratch                   rsp = machine stack
 *   NaN r0..r11 -> the remaining 12 GPRs; NaN r12..r15 live in the
 *   context (traces using them refuse to compile, for now) */
static const int RMAP[12] = { 3, 0, 2, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
#define RCTX 7    /* rdi */
#define RMEM 5    /* rbp */
#define RSCR 1    /* rcx */
#define RSP  4

static void e8(NanJit *j, u8 b) { j->code[j->len++] = b; }
static void e32(NanJit *j, u32 w) { memcpy(j->code + j->len, &w, 4); j->len += 4; }

static void rex(int w, int r, int b)
{
    int v = 0x40 | (w ? 8 : 0) | (r >= 8 ? 4 : 0) | (b >= 8 ? 1 : 0);
    if (v != 0x40) e8(j, (u8)v);
}

/* op r/m64, r64 with mod = 11 */
static void e_mr(int op, int reg, int rm)
{
    rex(1, reg, rm);
    e8(j, (u8)op);
    e8(j, (u8)(0xC0 | ((reg & 7) << 3) | (rm & 7)));
}

static void e_load_const(NanJit *j, int rd, u64 v)
{
    rex(1, 0, rd);
    e8(j, (u8)(0xB8 | (rd & 7)));
    e32(j, (u32)(v & 0xFFFFFFFFu));
    e32(j, (u32)((v >> 32) & 0xFFFFFFFFu));
}

static void e_mov(NanJit *j, int rd, int rs) { e_mr(0x89, rs, rd); }
static void e_add(NanJit *j, int rd, int rs) { e_mr(0x01, rs, rd); }
static void e_sub(NanJit *j, int rd, int rs) { e_mr(0x29, rs, rd); }
static void e_and(NanJit *j, int rd, int rs) { e_mr(0x21, rs, rd); }
static void e_or(NanJit *j, int rd, int rs)  { e_mr(0x09, rs, rd); }
static void e_xor(NanJit *j, int rd, int rs) { e_mr(0x31, rs, rd); }
static void e_not(NanJit *j, int rd)         { e_mr(0xF7, 2, rd); }
static void e_mul(NanJit *j, int rd, int rs) { rex(1, rd, rs); e8(j, 0x0F); e8(j, 0xAF); e8(j, (u8)(0xC0 | ((rd & 7) << 3) | (rs & 7))); }
static void e_shl_cl(NanJit *j, int rd)      { e_mr(0xD3, 4, rd); }
static void e_shr_cl(NanJit *j, int rd)      { e_mr(0xD3, 5, rd); }
static void e_add_imm8(NanJit *j, int rd, u8 i)  { rex(1, 0, rd); e8(j, 0x83); e8(j, (u8)(0xC0 | (0u << 3) | (rd & 7))); e8(j, i); }
static void e_sub_imm8(NanJit *j, int rd, u8 i)  { rex(1, 5, rd); e8(j, 0x83); e8(j, (u8)(0xC0 | (5u << 3) | (rd & 7))); e8(j, i); }
static void e_mov_rmsp(NanJit *j, int rd, u32 disp)  /* mov rd, [rsp+disp] */
{
    rex(1, rd, 0);
    e8(j, 0x8B);
    e8(j, (u8)(0x84 | ((rd & 7) << 3)));   /* mod=10, rm=100 (SIB) */
    e8(j, 0x24);                            /* sib: base = rsp */
    e32(j, disp);
}
static void e_st_ctx(NanJit *j, int rs, u32 disp)    /* mov [rcx+disp], rs */
{
    rex(1, rs, RSCR);
    e8(j, 0x89);
    e8(j, (u8)(0x40 | ((rs & 7) << 3) | (RSCR & 7)));
    e8(j, (u8)disp);
}
static void e_ret(NanJit *j) { e8(j, 0xC3); }

/* forward bail branches (patched once the bail block exists) */
static void e_jcc_fixup(NanJit *j, u32 cond)
{
    if (nfix >= 128) die("jit: too many bail branches");
    fixes[nfix].pos = j->len / 4;          /* insn index of the jcc */
    fixes[nfix].base = 0x0F80u | cond;     /* 0F 8x */
    nfix++;
    e8(j, 0x0F);
    e8(j, (u8)(0x80 | cond));
    e32(j, 0);
}

/* backward branch to the loop head (absolute trace insn index) */
static void e_jcc_head(NanJit *j, u32 cond, u64 head)
{
    i64 rel = ((i64)(j->base + head) - (i64)(j->len / 4)) * 4;
    e8(j, 0x0F);
    e8(j, (u8)(0x80 | cond));
    e32(j, (u32)rel);
}

i32 nan_jit_install(const NanInstr *dc, u64 head, u64 backedge,
                    u64 mmio_base, u64 code_end, u64 mem_words)
{
    (void)mmio_base; (void)mem_words;
    if (ntraces >= JIT_MAX_TRACES) return -1;

    void *code = mmap(NULL, JIT_CAP, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) return -1;

    NanJitX j = { code, JIT_CAP, 0, 0 };
    nfix = 0;

    /* entry: save what the HOST abi calls callee-saved + the ctx ptr.
     * 8 pushes, 64 bytes, stack stays 16-aligned */
    e8(&j, 0x57);                                   /* push rdi (ctx)  */
    e8(&j, 0x53);                                   /* push rbx (r0)   */
    e8(&j, 0x55);                                   /* push rbp (base) */
    e8(&j, 0x41); e8(&j, 0x54);                     /* push r12 (r8)   */
    e8(&j, 0x41); e8(&j, 0x55);                     /* push r13 (r9)   */
    e8(&j, 0x41); e8(&j, 0x56);                     /* push r14 (r10)  */
    e8(&j, 0x41); e8(&j, 0x57);                     /* push r15 (r11)  */
    e8(&j, 0x50);                                   /* push rax (pad)  */

    /* rcx = ctx; rbp = mem base; NaN regs off the ctx */
    e_mov_rmsp(&j, RSCR, 56);
    e_mr(0x8B, RMEM, RSCR);                         /* mov rbp, [rcx+8] */
    for (int i = 0; i < 12; i++) {
        e_mr(0x8B, RMAP[i], RSCR);                  /* mov r, [rcx] -- needs disp */
        j.len -= 4;                                 /* redo with disp8 form below */
        rex(1, RMAP[i], RCTX);
        e8(&j, 0x8B);
        e8(&j, (u8)(0x40 | ((RMAP[i] & 7) << 3) | (RCTX & 7)));
        e8(&j, (u8)(i * 8));
    }

    while ((j.len / 4) % 16 != 0) e32(&j, 0x90CC0F90u >> 8);  /* nops, aligned head */
    j.base = j.len / 4;

    /* the body */
    for (u64 s = head; s <= backedge; ) {
        const NanInstr *in = &dc[s];
        int rd = (in->a >= 0 && in->a < 12) ? RMAP[in->a] : -1;
        int ra = (in->b >= 0 && in->b < 12) ? RMAP[in->b] : -1;
        int rb = (in->c >= 0 && in->c < 12) ? RMAP[in->c] : -1;
        switch (in->op) {
        case NAN_OP_LI:  e_load_const(&j, rd, (u64)in->b); s++; break;
        case NAN_OP_MOV: e_mov(&j, rd, ra); s++; break;
        case NAN_OP_ADD: if (rd != ra) e_mov(&j, rd, ra); e_add(&j, rd, rb); s++; break;
        case NAN_OP_SUB: if (rd != ra) e_mov(&j, rd, ra); e_sub(&j, rd, rb); s++; break;
        case NAN_OP_MUL: e_mul(&j, rd, ra); e_mul(&j, rd, rb); s++; break;
        case NAN_OP_AND: if (rd != ra) e_mov(&j, rd, ra); e_and(&j, rd, rb); s++; break;
        case NAN_OP_OR:  if (rd != ra) e_mov(&j, rd, ra); e_or(&j, rd, rb); s++; break;
        case NAN_OP_XOR: if (rd != ra) e_mov(&j, rd, ra); e_xor(&j, rd, rb); s++; break;
        case NAN_OP_SHL: e_mov(&j, RSCR, rb); if (rd != ra) e_mov(&j, rd, ra); e_shl_cl(&j, rd); s++; break;
        case NAN_OP_SHR: e_mov(&j, RSCR, rb); if (rd != ra) e_mov(&j, rd, ra); e_shr_cl(&j, rd); s++; break;
        case NAN_OP_NOT: e_mov(&j, rd, ra); e_not(&j, rd); s++; break;
        case NAN_OP_INC: e_add_imm8(&j, rd, 1); s++; break;
        case NAN_OP_DEC: e_sub_imm8(&j, rd, 1); s++; break;

        case NAN_OP_LD:
        case NAN_OP_ST: {
            int ra_ = (int)((in->op == NAN_OP_LD) ? in->b : in->a);
            int rr = (in->op == NAN_OP_LD) ? rd : (in->b >= 0 && in->b < 12 ? RMAP[in->b] : -1);
            if (ra_ < 0 || rr < 0) { munmap(code, JIT_CAP); return -1; }
            /* guards: addr > code_end and addr < mmio_base, else bail */
            e_mov_rmsp(&j, RSCR, 56);                          /* rcx = ctx */
            e_mr(0x3B, ra_, RSCR);                             /* cmp ra, rcx?? no: cmp ra, [rcx+32] below */
            j.len -= 5;                                        /* redo properly */
            rex(1, ra_, RCTX); e8(&j, 0x3B);                   /* cmp ra, [rdi+disp32] */
            e8(&j, (u8)(0x40 | ((ra_ & 7) << 3) | (RCTX & 7)));
            e32(&j, 32);
            e_jcc_fixup(&j, 6u);                               /* jbe bail */
            e_mov_rmsp(&j, RSCR, 56);
            rex(1, RSCR, RCTX); e8(&j, 0x8B);                  /* mov rcx, [rdi+24] */
            e8(&j, (u8)(0x40 | ((RSCR & 7) << 3) | (RCTX & 7)));
            e8(&j, 24);
            e_mr(0x39, RSCR, ra_);                             /* cmp ra, rcx */
            e_jcc_fixup(&j, 3u);                               /* jae bail */
            /* rcx = mem + 8*addr: mov rcx, ra; shl rcx,3; add rcx, rbp */
            e_mov(&j, RSCR, RMAP[ra_]);
            rex(1, 4, 1); e8(&j, 0xC1); e8(&j, (u8)(0xE0 | 1)); e8(&j, 3);   /* shl rcx, 3 */
            e_add(&j, RSCR, RMEM);
            if (in->op == NAN_OP_LD) e_mr(0x8B, rr, RSCR);     /* mov rr, [rcx] */
            else                     e_mr(0x89, rr, RSCR);     /* mov [rcx], rr */
            s++;
            break;
        }

        /* fused tails: x86 sub/add set flags for free -> jne head */
        case NAN_OP_SUBJNZ: e_sub(&j, RMAP[in->a], RMAP[in->b]); e_jcc_head(&j, 5u, head); s += 2; break;
        case NAN_OP_ADDJNZ: e_add(&j, RMAP[in->a], RMAP[in->b]); e_jcc_head(&j, 5u, head); s += 2; break;
        case NAN_OP_DECJNZ: e_sub_imm8(&j, RMAP[in->a], 1); e_jcc_head(&j, 5u, head); s += 2; break;
        case NAN_OP_INCJNZ: e_add_imm8(&j, RMAP[in->a], 1); e_jcc_head(&j, 5u, head); s += 2; break;
        case NAN_OP_ADD_SUBJNZ:
            e_add(&j, RMAP[in[0].a], RMAP[in[0].c]);
            e_sub(&j, RMAP[in[1].a], RMAP[in[1].c]);
            e_jcc_head(&j, 5u, head); s += 3; break;
        case NAN_OP_SUB_SUBJNZ:
            e_sub(&j, RMAP[in[0].a], RMAP[in[0].c]);
            e_sub(&j, RMAP[in[1].a], RMAP[in[1].c]);
            e_jcc_head(&j, 5u, head); s += 3; break;
        case NAN_OP_JZ:  e_cmp_zero(&j, RMAP[in->a]); e_jcc_head(&j, 4u, head); s++; break;
        case NAN_OP_JNZ: e_cmp_zero(&j, RMAP[in->a]); e_jcc_head(&j, 5u, head); s++; break;
        case NAN_OP_JGT: e_cmp_zero(&j, RMAP[in->a]); e_jcc_head(&j, 15u, head); s++; break;
        case NAN_OP_JLT: e_cmp_zero(&j, RMAP[in->a]); e_jcc_head(&j, 12u, head); s++; break;
        default:
            munmap(code, JIT_CAP);
            return -1;                        /* not encodable: no JIT */
        }
    }

    /* exit: sync the 12 mapped regs back, restore, return exit pc */
    e_mov_rmsp(&j, RSCR, 56);                 /* rcx = ctx */
    for (int i = 0; i < 12; i++)
        e_st_ctx(&j, RMAP[i], (u32)(i * 8));
    e8(&j, 0x59);                             /* pop rcx (the pad) */
    e8(&j, 0x41); e8(&j, 0x5F);               /* pop r15 */
    e8(&j, 0x41); e8(&j, 0x5E);               /* pop r14 */
    e8(&j, 0x41); e8(&j, 0x5D);               /* pop r13 */
    e8(&j, 0x41); e8(&j, 0x5C);               /* pop r12 */
    e8(&j, 0x5D);                             /* pop rbp */
    e8(&j, 0x5B);                             /* pop rbx */
    e8(&j, 0x5F);                             /* pop rdi */
    e_load_const(&j, 0, backedge + 1);
    e_ret(&j);

    /* bail: sync regs, store the bail pc (pushed at the site), flag on */
    u64 bail = j.len / 4;
    e_mov_rmsp(&j, RSCR, 64);                 /* ctx: one extra push below */
    for (int i = 0; i < 12; i++)
        e_st_ctx(&j, RMAP[i], (u32)(i * 8));
    e8(&j, 0x58);                             /* pop rax = bail pc | flag */
    e8(&j, 0x59);                             /* pop rcx (the dup) */
    e8(&j, 0x41); e8(&j, 0x5F);
    e8(&j, 0x41); e8(&j, 0x5E);
    e8(&j, 0x41); e8(&j, 0x5D);
    e8(&j, 0x41); e8(&j, 0x5C);
    e8(&j, 0x5D);
    e8(&j, 0x5B);
    e8(&j, 0x5F);
    e_ret(&j);

    for (int i = 0; i < nfix; i++) {
        i64 rel = ((i64)bail - (i64)fixes[i].pos) * 4 - 6;
        memcpy(j.code + fixes[i].pos * 4 + 2, &rel, 4);
    }

    if (mprotect(code, JIT_CAP, PROT_READ | PROT_EXEC) != 0) {
        munmap(code, JIT_CAP);
        return -1;
    }
    __builtin___clear_cache((char *)code, (char *)code + j.len);

    traces[ntraces].code = code;
    traces[ntraces].cap = JIT_CAP;
    return ntraces++;
}

u64 nan_jit_run(i32 id, NanJitCtx *ctx)
{
    u64 (*fn)(NanJitCtx *) = (u64 (*)(NanJitCtx *))traces[id].code;
    return fn(ctx);
}

#endif /* __x86_64__ */
