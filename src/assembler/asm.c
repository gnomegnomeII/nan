/* asm.c - the NaNAsm assembler. reads numbers, writes bytecode, and
 * does it fast enough to assemble a 2 million instruction file before
 * your coffee cools. no real cpu is involved anywhere, and frankly
 * the cpu would just get in the fucking way */
#include "asm.h"
#include "lexer.h"
#include "parser.h"
#include "util.h"

#include <stdio.h>

NanProgram nan_assemble_text(const char *src, const char *filename)
{
    NanTokList toks = nan_lex(src, 1, filename);   /* keep line structure */
    NanProgram p = nan_parse_asm(&toks, filename);
    nan_lex_free(&toks);
    return p;
}

void nan_write_listing(const NanProgram *p, FILE *out)
{
    /* machine cycle level: word address in RAM + est. cycles per op.
     * yes we count the goddamn cycles for you, ur welcome */
    fprintf(out, "#  word  cyc  op              a            b            c  name\n");
    u64 total = 0;
    for (size_t i = 0; i < p->count; i++) {
        const NanInstr *in = &p->items[i];
        u32 cyc = nan_cycles(in->op);
        total += cyc;
        fprintf(out, "  %5zu  %3u  %2u  %11lld  %11lld  %11lld  # %s\n",
                i * 4, cyc, in->op,
                (long long)in->a, (long long)in->b, (long long)in->c,
                nan_op_name(in->op));
    }
    fprintf(out, "#  total est cycles: %llu  (%zu instructions, %zu words)\n",
            (unsigned long long)total, p->count, p->count * 4);
}
