/* vm.h - the NaN virtual machine. rev 3: fast AND smol.
 *
 *   - threaded dispatch on gcc/clang (labels as values), plain switch
 *     as the portable fallback
 *   - tracing / fuel / stats are runtime flags now, not #ifdef toys
 *   - faults tell you what blew up, where, and with what operands
 *   - a sentinel HALT means the fast path needs zero checks
 */
#ifndef NAN_VM_H
#define NAN_VM_H

#include "common.h"

typedef struct {
    int trace;        /* print every instruction to stderr        */
    int dump_regs;    /* dump all registers on a fault            */
    u64 max_steps;    /* fuel: 0 = unlimited                      */
    u64 mem_words;    /* memory size in 64-bit words              */
    int argc;         /* program arguments (after the program)    */
    char **argv;
    int jit;          /* JIT hot loops natively (default on)      */
} NanVmConfig;

typedef struct {
    u64    steps;     /* instructions executed                    */
    double secs;      /* wall/CPU seconds spent executing         */
    int    exit_code; /* r0 & 0xFF at HALT                        */
} NanVmStats;

void nan_vm_config_default(NanVmConfig *cfg);

#define NAN_MAX_FH 64   /* file handles: 0 stdin, 1 stdout, 2 stderr */

/* Run a program.  Returns the process exit code (r0 & 0xFF at HALT).
 * On any runtime fault the VM prints a decoded diagnostic and exits
 * with code 1. */
int nan_vm_run(const NanProgram *p, const NanVmConfig *cfg, NanVmStats *stats);

#endif /* NAN_VM_H */
