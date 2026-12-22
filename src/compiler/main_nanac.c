/* main_nanac.c - the NaN compiler. numbers go in, NaNAsm comes out:
 *
 *     nanac program.nan -o program.nasm
 *
 * pipeline: lex -> parse/validate -> optimize -> emit NaNAsm.
 */
#include "codegen.h"
#include "lexer.h"
#include "parser.h"
#include "util.h"
#include "version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void)
{
    fprintf(stderr,
        "usage: nanac <program.nan> [-o <out.nasm>] [--no-opt]\n"
        "\n"
        "  nanac compiles a NaN program (numbers only) into NaNAsm,\n"
        "  the custom assembly language of the NaN toolchain.\n");
    exit(2);
}

/* default output: foo.nan -> foo.nasm, otherwise append .nasm */
static char *default_out(const char *in)
{
    size_t n = strlen(in);
    if (n >= 4 && strcmp(in + n - 4, ".nan") == 0) {
        char *o = xmalloc(n + 2);
        memcpy(o, in, n - 4);
        strcpy(o + n - 4, ".nasm");
        return o;
    }
    char *o = xmalloc(n + 6);
    memcpy(o, in, n);
    strcpy(o + n, ".nasm");
    return o;
}

static int version_flag(const char *s)
{
    return strcmp(s, "--version") == 0 || strcmp(s, "-V") == 0;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (version_flag(argv[i])) {
            printf("nanac %s (%s)\n", NAN_VERSION, NAN_REPO);
            return 0;
        }
    const char *in = NULL;
    const char *out = NULL;
    int optimize = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0) {
            if (++i >= argc) usage();
            out = argv[i];
        } else if (strcmp(argv[i], "--no-opt") == 0) {
            optimize = 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "nanac: unknown option '%s'\n", argv[i]);
            usage();
        } else {
            if (in) usage();
            in = argv[i];
        }
    }
    if (!in) usage();
    if (!out) out = default_out(in);

    char *text = read_file(in);

    NanTokList toks = nan_lex(text, 0, in);      /* pure stream of numbers */
    NanProgram p = nan_parse_nan(&toks, in);
    nan_lex_free(&toks);
    free(text);

    size_t before = p.count;
    if (optimize) {
        NanProgram q = nan_codegen_optimize(&p, in);
        nan_program_free(&p);
        p = q;
    }

    char *asmtext = nan_codegen_asm_text(&p);
    write_text(out, asmtext);
    free(asmtext);

    fprintf(stderr, "%s: %zu instructions -> %s (%zu after optimization)\n",
            in, before, out, p.count);
    nan_program_free(&p);
    return 0;
}
