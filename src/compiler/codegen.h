/* codegen.h - compiler back end: the little peep hole optimizer and
 * the NaNAsm emitter */
#ifndef NAN_CODEGEN_H
#define NAN_CODEGEN_H

#include "common.h"

/* Machine-independent peephole optimizer:
 *   - removes NOP (31) and self-moves MOV r,r (2 r r)
 *   - collapses LI rd,x; LI rd,y into LI rd,y  (unless a jump targets
 *     the first LI)
 * Jump targets inside removed instructions are remapped to the next
 * kept instruction, so addresses always stay correct. */
NanProgram nan_codegen_optimize(const NanProgram *src, const char *filename);

/* Emit the program as NaNAsm text (one instruction per line, numeric
 * only, with an address/mnemonic comment per line). */
char *nan_codegen_asm_text(const NanProgram *p);

#endif /* NAN_CODEGEN_H */
