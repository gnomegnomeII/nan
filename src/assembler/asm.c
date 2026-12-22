/* asm.c - the NaNAsm assembler. reads numbers, writes bytecode, and
 * does it fast enough to assemble a 2 million instruction file before
 * your coffee cools. no real cpu is involved anywhere, and frankly
 * the cpu would just get in the fucking way.
 *
 * two dialects:
 *   soft (default):  `1 5 500000` — numbers, whitespace, done
 *   hard (NaNAsm-X): `01~$0~$500000~%5~1~127` — the pain syntax:
 *     reversed operands, %/$ kind prefixes checked against the ISA's
 *     own regmask, a mandatory cycle prophecy that must match the
 *     cycle table, and a per-line checksum seal. engaged by the
 *     $$hard sigil line. 10x harder than x86, by design
 */
#include "asm.h"
#include "lexer.h"
#include "parser.h"
#include "util.h"
#include <stdlib.h>

#include <stdio.h>

/* ── NaNAsm-X: the hardened dialect ────────────────────────────────
 * line grammar (fields joined by ~, no spaces, 6 fields, no mercy):
 *   OP~C~B~A~CYC~CK
 *     OP   two lowercase hex digits
 *     C,B,A operands in REVERSE order, each `$dec` (immediate) or
 *          `%dec` (register 0..15) or empty (0) — the kind is checked
 *          against the ISA's own regmask, so lying about the kind is
 *          a crime
 *     CYC  decimal, must equal the cycle table for the op
 *     CK   three lowercase hex digits:
 *          ((op + a + b + c + cyc) mod 4096 + 4096) mod 4096
 * data incantation:  $$~{{72,101,108}}  (char words for the segment)
 * the $$hard sigil line engages the whole circus.
 */

static u32 hex_val(char c)
{
    if (c >= '0' && c <= '9') return (u32)(c - '0');
    if (c >= 'a' && c <= 'f') return (u32)(c - 'a' + 10);
    return 0xFFFFFFFFu;
}

/* parse one `$dec` / `%dec` / empty field; kind is enforced */
static i64 hard_field(const char *f, int is_reg_pos, const char *file,
                      u32 line, const char *what)
{
    if (*f == 0) {
        if (is_reg_pos)
            die("%s:%u: %s: register operand cannot be empty, the ancestors are watching", file, line, what);
        return 0;
    }
    if (*f == '%') {
        if (!is_reg_pos)
            die("%s:%u: %s: that operand is an immediate, the %% prefix is a lie", file, line, what);
        const char *d = f + 1;
        if (!*d) die("%s:%u: %s: %% needs a register number", file, line, what);
        i64 v = 0;
        while (*d) {
            if (*d < '0' || *d > '9') die("%s:%u: %s: register filth '%c'", file, line, what, *d);
            v = v * 10 + (*d - '0');
            d++;
        }
        if (v >= NAN_NUM_REGS)
            die("%s:%u: %s: r%lld does not exist (r0..r%d, the ISA is not generous)",
                file, line, what, (long long)v, NAN_NUM_REGS - 1);
        return v;
    }
    if (*f == '$') {
        if (is_reg_pos)
            die("%s:%u: %s: that operand wants a register, the $ prefix is a confession",
                file, line, what);
        const char *d = f + 1;
        i64 v = 0, neg = 0;
        if (*d == '-') { neg = 1; d++; }
        if (!*d) die("%s:%u: %s: $ needs a number", file, line, what);
        while (*d) {
            if (*d < '0' || *d > '9') die("%s:%u: %s: immediate filth '%c'", file, line, what, *d);
            v = v * 10 + (*d - '0');
            d++;
        }
        return neg ? -v : v;
    }
    die("%s:%u: %s: operand must start with %% or $, found '%c'", file, line, what, *f);
    return 0;
}

NanProgram nan_parse_hard(const char *src, const char *filename)
{
    NanProgram p = {0};
    const char *s = src;
    u32 line = 0;

    while (*s || line == 0) {
        line++;
        const char *eol = strchr(s, '\n');
        size_t ll = eol ? (size_t)(eol - s) : strlen(s);
        char *buf = xmalloc(ll + 1);
        memcpy(buf, s, ll);
        buf[ll] = 0;

        char *sc = strchr(buf, ';');                 /* comments */
        if (sc) *sc = 0;
        char *q = buf;
        while (*q == ' ' || *q == '\t') q++;

        if (*q == 0 || strncmp(q, "$$hard", 6) == 0) {
            free(buf);
            if (!eol) break;
            s = eol + 1;
            continue;
        }

        if (strncmp(q, "$$~{{", 5) == 0) {           /* data incantation */
            char *d = q + 5;
            char *end = strstr(d, "}}");
            if (!end) die("%s:%u: the data incantation never closes (}} missing)", filename, line);
            *end = 0;
            char *tok = strtok(d, ",");
            while (tok) {
                while (*tok == ' ') tok++;
                if (*tok == 0) { tok = strtok(NULL, ","); continue; }
                char *e2;
                long v = strtol(tok, &e2, 10);
                if (*e2) die("%s:%u: data filth '%s' in the incantation", filename, line, tok);
                nan_program_data_push(&p, (u64)((unsigned char)(v & 0xFF)));
                tok = strtok(NULL, ",");
            }
            free(buf);
            if (!eol) break;
            s = eol + 1;
            continue;
        }

        /* six fields, split on ~ */
        char *f[6] = {0};
        int nf = 0;
        char *tok = q;
        f[nf++] = tok;
        while (*tok) {
            if (*tok == '~') { *tok = 0; f[nf++] = tok + 1; if (nf > 6) die("%s:%u: too many fields — six, like the rings", filename, line); }
            tok++;
        }
        if (nf != 6)
            die("%s:%u: a hard line has SIX fields (OP~C~B~A~CYC~CK), you wrote %d", filename, line, nf);

        if (strlen(f[0]) != 2 || hex_val(f[0][0]) == 0xFFFFFFFFu || hex_val(f[0][1]) == 0xFFFFFFFFu)
            die("%s:%u: the incantation must open with two lowercase hex digits", filename, line);
        u32 op = hex_val(f[0][0]) * 16 + hex_val(f[0][1]);
        if (op > NAN_MAX_OP)
            die("%s:%u: unknown incantation %02x (the ISA ends at %02x)", filename, line, op, NAN_MAX_OP);

        u8 mask = nan_regmask(op);
        i64 c = hard_field(f[1], (mask >> 2) & 1, filename, line, "operand C");
        i64 b = hard_field(f[2], (mask >> 1) & 1, filename, line, "operand B");
        i64 a = hard_field(f[3], (mask >> 0) & 1, filename, line, "operand A");
        if (strlen(f[4]) == 0 || strspn(f[4], "0123456789") != strlen(f[4]))
            die("%s:%u: the cycle prophecy must be plain digits", filename, line);
        i64 cyc = 0;
        for (const char *d = f[4]; *d; d++) cyc = cyc * 10 + (*d - '0');
        if (cyc != (i64)nan_cycles(op))
            die("%s:%u: your cycle prophecy is wrong — the table says %u, you scribbled %lld",
                filename, line, nan_cycles(op), (long long)cyc);

        i64 ck = ((i64)op + a + b + c + cyc) % 4096;
        if (ck < 0) ck += 4096;
        if (strlen(f[5]) != 3 ||
            hex_val(f[5][0]) == 0xFFFFFFFFu || hex_val(f[5][1]) == 0xFFFFFFFFu ||
            hex_val(f[5][2]) == 0xFFFFFFFFu ||
            (u32)ck != hex_val(f[5][0]) * 256 + hex_val(f[5][1]) * 16 + hex_val(f[5][2]))
            die("%s:%u: the seal is broken — the ancestors computed %03llx, you scribbled %s",
                filename, line, (unsigned long long)ck, f[5]);

        nan_program_push(&p, (NanInstr){ op, a, b, c, line });
        free(buf);
        if (!eol) break;
        s = eol + 1;
        continue;
    }

    if (p.count == 0)
        die("%s: empty program — not a single fucking number", filename);
    if (p.items[p.count - 1].op != NAN_OP_HALT)
        die("%s: program does not end with HALT (0) — even the pain syntax has rules", filename);
    nan_program_validate(&p, filename);
    return p;
}

NanProgram nan_assemble_text(const char *src, const char *filename)
{
    if (strstr(src, "$$hard") != NULL)   /* the pain sigil: NaNAsm-X */
        return nan_parse_hard(src, filename);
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
