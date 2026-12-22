/* jit.h — the NaN hot-loop JIT.
 *
 * When a backward jump gets hot, the VM hands the loop body (a
 * straight run of the custom NaN assembly) to the JIT, which emits
 * NATIVE aarch64 machine code into an executable page: NaN registers
 * r0..r15 live in x0..x15, memory base and limits in reserved regs,
 * the loop branch becomes a native CBZ/CBNZ/B.cond. One dispatch per
 * LOOP, not per instruction. Falls back silently to the interpreter
 * for anything it cannot encode (and bails per-access for MMIO, the
 * code region, and out-of-bounds addresses).
 *
 * no x86, no .S files: the emitter is ordinary C writing bytes.
 */
#ifndef NAN_JIT_H
#define NAN_JIT_H

#include "common.h"

#define JIT_HOT 64   /* back-edge hits before a loop gets compiled */

typedef struct { void *code; size_t cap; size_t len; size_t base; } NanJit;

typedef struct {
    u64 *regs;        /* the VM register file (synced in/out) */
    u64 *mem;         /* flat memory                          */
    u64 mem_words;
    u64 mmio_base;
    u64 code_end;     /* first word NOT safe to touch natively */
    u64 bail_pc;      /* filled by native code on bail         */
    u64 saved[6];     /* caller's x23..x28 stashed here       */
} NanJitCtx;

/* try to JIT the block dc[head..backedge] (inclusive, backedge jump
 * targets head). returns a trace id >= 0, or -1 if not encodable */
i32 nan_jit_install(const NanInstr *dc, u64 head, u64 backedge,
                    u64 mmio_base, u64 code_end, u64 mem_words);

/* run trace `id`; returns exit pc, or (u64)-1 with ctx->bail_pc set */
u64 nan_jit_run(i32 id, NanJitCtx *ctx);
void nan_jit_dump(i32 id, const char *path);   /* debug */

void nan_jit_reset(void);   /* drop all traces (mem freed by caller) */

#endif /* NAN_JIT_H */
