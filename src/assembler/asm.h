/* asm.h - NaNAsm, our custom numeric assembly. one instruction per
 * line of numbers, like:
 *
 *     1 4 10        # LI   r4, 10
 *     3 3 0 1       # ADD  r3, r0, r1
 *
 * the assembler is plain C that treats our own assembly as data.
 * no inline asm, no .S files, no assembly functions, no x86 bullshit
 * of any kind.
 */
#ifndef NAN_ASM_H
#define NAN_ASM_H

#include "common.h"
#include <stdio.h>

/* Assemble NaNAsm text into a validated program. */
NanProgram nan_assemble_text(const char *src, const char *filename);
NanProgram nan_parse_hard(const char *src, const char *filename);   /* NaNAsm-X */

/* Human-readable address listing (for debugging hand-written code). */
void nan_write_listing(const NanProgram *p, FILE *out);

#endif /* NAN_ASM_H */
