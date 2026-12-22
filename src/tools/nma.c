/* nma.c - the NaN macro assembler.
 *
 * a dev tool so humans dont have to count instructions by hand.
 * counting 800 fucking numbers manually almost killed us. never
 * again. takes labeled numeric assembly - constants, labels, a
 * .load data directive - and spits out a PURE NaN program: nothing
 * but numbers, one per line. nanasm assembles it like any other
 * NaN source.
 *
 * input looks like:
 *
 *   NAME = 12345          constant
 *   label:                binds to the instruction index
 *   op a b c              instruction (numbers/constants/labels)
 *   .load ADDR, w1 w2 ..  expands to LI r0,w / LI r1,addr+k / ST r1,r0
 *   ; comment
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/version.h"

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "nma: error: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

/* --- symbol table ----------------------------------------------------- */

typedef struct {
    char *name;
    long  value;
    int   line;
} Sym;

static Sym *syms;
static int  nsym, capsym;

static Sym *sym_find(const char *name)
{
    for (int i = 0; i < nsym; i++)
        if (strcmp(syms[i].name, name) == 0) return &syms[i];
    return NULL;
}

static Sym *sym_add(const char *name, long value, int line)
{
    if (sym_find(name)) die("line %d: '%s' defined twice", line, name);
    if (nsym == capsym) {
        capsym = capsym ? capsym * 2 : 64;
        syms = realloc(syms, (size_t)capsym * sizeof(Sym));
        if (!syms) die("out of memory");
    }
    Sym *s = &syms[nsym++];
    s->name = xmalloc(strlen(name) + 1);
    strcpy(s->name, name);
    s->value = value;
    s->line = line;
    return s;
}

/* --- lines ------------------------------------------------------------ */

#define MAXTOK 80

typedef struct {
    int  kind;      /* 0 = empty, 1 = instruction, 2 = .load */
    int  lineno;
    int  ntok;
    char *tok[MAXTOK];
    long size;      /* instruction-index footprint */
} Line;

static Line *lines;
static int   nline, capline;

static char *xstrdup_(const char *s)
{
    char *p = xmalloc(strlen(s) + 1);
    strcpy(p, s);
    return p;
}

/* tokenize one source line; ';' starts a comment; ',' is a separator */
static int tokenize(char *s, char **tok, int max, int lineno)
{
    int n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',' || *s == '\r') s++;
        if (*s == ';' || *s == '\n' || *s == '\0') break;
        if (*s == '#') { while (*s && *s != '\n') s++; break; }
        char *start = s;
        while (*s && *s != ' ' && *s != '\t' && *s != ',' &&
               *s != ';' && *s != '\n' && *s != '\r') s++;
        if (*s) {
            char c = *s;
            *s = '\0';
            s++;
            if (c == ';') break;   /* comment terminator */
        }
        if (n >= max) die("line %d: too many tokens", lineno);
        tok[n++] = xstrdup_(start);
    }
    return n;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open '%s'", path);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = xmalloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) die("short read");
    b[n] = '\0';
    fclose(f);
    return b;
}

static long resolve(const char *tok, int lineno)
{
    char *end;
    long v = strtol(tok, &end, 0);
    if (end != tok && *end == '\0') return v;
    Sym *s = sym_find(tok);
    if (!s) die("line %d: undefined symbol '%s'", lineno, tok);
    return s->value;
}

/* NaN stream format is arity-driven: an instruction is op + arity(op)
 * numbers.  Padding with zeros would inject spurious HALT (0) ops. */
static const int k_arity[42] = {
    /*0*/ 0, /*1*/ 2, /*2*/ 2, /*3*/ 3, /*4*/ 3, /*5*/ 3, /*6*/ 3, /*7*/ 3,
    /*8*/ 2, /*9*/ 2, /*10*/ 1, /*11*/ 2, /*12*/ 2, /*13*/ 2, /*14*/ 2,
    /*15*/ 3, /*16*/ 1, /*17*/ 1, /*18*/ 1, /*19*/ 1, /*20*/ 1, /*21*/ 1,
    /*22*/ 0, /*23*/ 3, /*24*/ 3, /*25*/ 3, /*26*/ 3, /*27*/ 3, /*28*/ 2,
    /*29*/ 1, /*30*/ 1, /*31*/ 0, /*32*/ 1,
    /*33*/ 1, /*34*/ 3, /*35*/ 3, /*36*/ 3, /*37*/ 3, /*38*/ 1, /*39*/ 1,
    /*40*/ 1, /*41*/ 2
};

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            printf("nma %s (%s)\n", NAN_VERSION, NAN_REPO);
            return 0;
        }
    const char *in = NULL, *out = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0) {
            if (++i >= argc) die("missing argument to -o");
            out = argv[i];
        } else if (in) {
            die("unexpected argument '%s'", argv[i]);
        } else {
            in = argv[i];
        }
    }
    if (!in) {
        fprintf(stderr, "usage: nma <input.nma> [-o <out.nan>]\n");
        return 2;
    }

    char *text = slurp(in);

    /* ---- pass 1: parse, bind labels and constants, size lines ---- */
    long idx = 0;
    char *p = text;
    int lineno = 0;
    while (*p) {
        lineno++;
        char *linebuf = xmalloc(strlen(p) + 1);
        char *q = linebuf;
        while (*p && *p != '\n') *q++ = *p++;
        if (*p) p++;
        *q = '\0';

        char *tok[MAXTOK];
        int ntok = tokenize(linebuf, tok, MAXTOK, lineno);
        free(linebuf);
        if (ntok == 0) continue;

        if (ntok >= 3 && strcmp(tok[1], "=") == 0) {
            long v = resolve(tok[2], lineno);
            sym_add(tok[0], v, lineno);
            continue;
        }

        int base = 0;
        if (strchr(tok[0], ':') && tok[0][strlen(tok[0]) - 1] == ':') {
            tok[0][strlen(tok[0]) - 1] = '\0';
            sym_add(tok[0], idx, lineno);
            base = 1;
            if (ntok == base) continue;
        }

        if (ntok - base >= 1 && strcmp(tok[base], ".load") == 0) {
            if (ntok - base < 2) die("line %d: .load needs an address", lineno);
            long nwords = ntok - base - 2;
            if (nwords <= 0) die("line %d: .load needs at least one word", lineno);
            Line *L = NULL;
            if (nline == capline) {
                capline = capline ? capline * 2 : 128;
                lines = realloc(lines, (size_t)capline * sizeof(Line));
                if (!lines) die("out of memory");
            }
            L = &lines[nline++];
            L->kind = 2;
            L->lineno = lineno;
            L->ntok = ntok - base;
            for (int i = 0; i < ntok - base; i++) L->tok[i] = tok[base + i];
            L->size = 3 * nwords;
            idx += L->size;
            continue;
        }

        if (ntok - base > 4) die("line %d: too many operands", lineno);
        if (nline == capline) {
            capline = capline ? capline * 2 : 128;
            lines = realloc(lines, (size_t)capline * sizeof(Line));
            if (!lines) die("out of memory");
        }
        Line *L = &lines[nline++];
        L->kind = 1;
        L->lineno = lineno;
        L->ntok = ntok - base;
        for (int i = 0; i < ntok - base; i++) L->tok[i] = tok[base + i];
        L->size = 1;
        idx += 1;
    }

    /* ---- pass 2: emit pure numbers ---- */
    FILE *o = stdout;
    if (out) {
        o = fopen(out, "wb");
        if (!o) die("cannot write '%s'", out);
    }

    for (int i = 0; i < nline; i++) {
        Line *L = &lines[i];
        if (L->kind == 1) {
            long op = resolve(L->tok[0], L->lineno);
            if (op < 0 || op > 41) die("line %d: bad opcode %ld", L->lineno, op);
            int need = k_arity[op];
            if (L->ntok - 1 != need)
                die("line %d: opcode %ld takes %d operands, got %d",
                    L->lineno, op, need, L->ntok - 1);
            fprintf(o, "%ld\n", op);
            for (int k = 0; k < need; k++)
                fprintf(o, "%ld\n", resolve(L->tok[1 + k], L->lineno));
        } else if (L->kind == 2) {
            long base = resolve(L->tok[1], L->lineno);
            int nwords = L->ntok - 2;
            for (int k = 0; k < nwords; k++) {
                long w = resolve(L->tok[2 + k], L->lineno);
                /* LI r0, w ; LI r1, base+k ; ST r1, r0 */
                fprintf(o, "1\n0\n%ld\n", w);
                fprintf(o, "1\n1\n%ld\n", base + k);
                fprintf(o, "9\n1\n0\n");
            }
        }
    }

    if (out) fclose(o);
    return 0;
}
