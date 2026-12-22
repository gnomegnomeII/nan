/* codegen.c - back end. removes nop's and self-moves, folds overwritten
 * LI's, and remaps jump targets so all the addreses stay correct.
 * get the remap wrong and every jump in the program goes to shit —
 * ask us how we know. small, but it pulls its weight */
#include "codegen.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

NanProgram nan_codegen_optimize(const NanProgram *src, const char *filename)
{
    size_t n = src->count;
    u8 *kill = calloc(n, 1);        /* 1 = instruction removed      */
    u8 *targeted = calloc(n, 1);    /* 1 = some jump targets this   */
    i64 *newidx = malloc(n * sizeof(i64));
    if (!kill || !targeted || !newidx) die("out of memory");

    /* which instructions are jump targets? */
    for (size_t i = 0; i < n; i++) {
        i32 js = nan_jump_slot(src->items[i].op);
        if (js < 0) continue;
        i64 t = (js == 0) ? src->items[i].a : src->items[i].c;
        if (t >= 0 && (size_t)t < n) targeted[t] = 1;
    }

    /* decide what to remove */
    for (size_t i = 0; i < n; i++) {
        const NanInstr *in = &src->items[i];
        if (in->op == NAN_OP_NOP) { kill[i] = 1; continue; }
        if (in->op == NAN_OP_MOV && in->a == in->b) { kill[i] = 1; continue; }
        /* LI rd,x immediately followed by LI rd,y  ->  keep only the second */
        if (!targeted[i] && in->op == NAN_OP_LI && i + 1 < n &&
            !kill[i + 1] && src->items[i + 1].op == NAN_OP_LI &&
            src->items[i + 1].a == in->a)
            kill[i] = 1;
    }

    /* old index -> new index; removed instructions map to where the
     * next kept instruction lands, so jump targets stay valid */
    i64 k = 0;
    for (size_t i = 0; i < n; i++)
        newidx[i] = kill[i] ? -1 : k++;

    i64 nxt = (i64)n;   /* only possible if everything after is gone */
    for (i64 i = (i64)n - 1; i >= 0; i--) {
        if (newidx[i] >= 0) nxt = newidx[i];
        else newidx[i] = nxt;
    }

    /* rebuild the program */
    NanProgram out = {0};
    for (size_t i = 0; i < n; i++) {
        if (kill[i]) continue;
        NanInstr ins = src->items[i];
        i32 js = nan_jump_slot(ins.op);
        if (js >= 0) {
            i64 old_t = (js == 0) ? ins.a : ins.b;
            if (old_t >= 0 && (size_t)old_t < n) {
                i64 new_t = newidx[old_t];
                if (js == 0) ins.a = new_t;
                else         ins.b = new_t;
            }
        }
        nan_program_push(&out, ins);
    }

    free(kill);
    free(targeted);
    free(newidx);
    nan_program_validate(&out, filename);
    return out;
}

char *nan_codegen_asm_text(const NanProgram *p)
{
    SBuf b;
    sb_init(&b);
    sb_puts(&b, "# NaNAsm — emitted by nanac, the NaN compiler.\n");
    sb_puts(&b, "# Assemble with: nanasm <this file> -o <out.nanb>\n");
    sb_puts(&b, "# Run with:      nanvm <out.nanb>\n\n");

    for (size_t i = 0; i < p->count; i++) {
        const NanInstr *in = &p->items[i];
        u8 arity = nan_arity(in->op);

        sb_printf(&b, "%u", in->op);
        if (arity >= 1) sb_printf(&b, " %lld", (long long)in->a);
        if (arity >= 2) sb_printf(&b, " %lld", (long long)in->b);
        if (arity >= 3) sb_printf(&b, " %lld", (long long)in->c);
        sb_printf(&b, "  # [%zu] %s\n", i, nan_op_name(in->op));
    }

    return sb_take(&b);
}
