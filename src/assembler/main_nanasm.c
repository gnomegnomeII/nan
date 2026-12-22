/* main_nanasm.c - the assembler. NaNAsm text -> .nanb bytecode:
 *
 *     nanasm program.nasm -o program.nanb
 *     nanasm program.nasm -l        # address listing if you like
 *
 * plain C. parses numbers, emits bytes. the "assembly" here is our own
 * ISA, treated as data.
 */
#include "asm.h"
#include "emit.h"
#include "lexer.h"
#include "parser.h"
#include "util.h"
#include "version.h"
#include <stdio.h>
#include <string.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void)
{
    fprintf(stderr,
        "usage: nanasm <program.nasm | program.nan> [-o <out.nanb>] [-l]\n"
        "\n"
        "  .nasm  line-oriented NaNAsm (one instruction per line)\n"
        "  .nan   pure-number NaN stream (as produced by nma or nanac)\n"
        "  -l     print an address listing to stdout\n");
    exit(2);
}

static int ends_with(const char *s, const char *suf)
{
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && strcmp(s + n - m, suf) == 0;
}

static int version_flag(const char *s)
{
    return strcmp(s, "--version") == 0 || strcmp(s, "-V") == 0;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (version_flag(argv[i])) {
            printf("nanasm %s (%s)\n", NAN_VERSION, NAN_REPO);
            return 0;
        }
    const char *in = NULL;
    const char *out = NULL;
    int listing = 0, raw = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0) {
            if (++i >= argc) usage();
            out = argv[i];
        } else if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--list") == 0) {
            listing = 1;
        } else if (strcmp(argv[i], "--raw") == 0) {
            raw = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "nanasm: unknown option '%s'\n", argv[i]);
            usage();
        } else {
            if (in) usage();
            in = argv[i];
        }
    }
    if (!in) usage();

    char *text = read_file(in);
    NanProgram p;
    if (ends_with(in, ".nan")) {
        /* pure-number NaN stream (nma / nanac output) */
        NanTokList toks = nan_lex(text, 0, in);
        p = nan_parse_nan(&toks, in);
        nan_lex_free(&toks);
    } else {
        p = nan_assemble_text(text, in);
    }
    free(text);

    if (listing)
        nan_write_listing(&p, stdout);

    if (out) {
        if (raw) {
            nan_emit_raw(&p, out);
            fprintf(stderr, "%s: %zu instructions -> %s (raw RAM image)\n",
                    in, p.count, out);
        } else {
            nan_emit_binary(&p, out);
            fprintf(stderr, "%s: %zu instructions -> %s\n", in, p.count, out);
        }
    }

    nan_program_free(&p);
    return 0;
}
