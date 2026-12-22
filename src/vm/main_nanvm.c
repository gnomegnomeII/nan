/* main_nanvm.c - the VM runner. runs .nanb, or .nasm/.nan directly:
 *
 *     nanvm program.nanb
 *     nanvm --trace --stats program.nanb
 *     nanvm --max-steps 1000000 --dump-regs program.nanb
 *
 * exit code is r0 & 255 at HALT.
 */
#include "asm.h"
#include "emit.h"
#include "lexer.h"
#include "parser.h"
#include "vm.h"
#include "util.h"
#include "version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void)
{
    fprintf(stderr,
        "usage: nanvm [options] <program> [args...]\n"
        "\n"
        "  program          .nanb | .nasm | .nan\n"
        "  args...          passed to the program (ARGC 40 / ARGS 41)\n"
        "\n"
        "  --trace         trace every instruction to stderr\n"
        "  --dump-regs     dump registers when a fault kills the program\n"
        "  --max-steps N   fuel: stop after N instructions (0 = unlimited)\n"
        "  --mem N         memory size in 64-bit words (default 1048576)\n"
        "  --stats         print steps / seconds / ops-per-second\n"
        "  --no-jit        disable the native hot-loop JIT\n"
        "\n"
        "  exit code is r0 & 0xFF at HALT. hot loops get JIT'd to native\n"
        "  code automatically, because waiting for an interpreter is for\n"
        "  fucking chumps\n");
    exit(2);
}

static int ends_with(const char *s, const char *suf)
{
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && strcmp(s + n - m, suf) == 0;
}

static u64 parse_num(const char *s)
{
    char *end;
    unsigned long long v = strtoull(s, &end, 0);
    if (end == s || *end != '\0') usage();
    return (u64)v;
}

static int version_flag(const char *s)
{
    return strcmp(s, "--version") == 0 || strcmp(s, "-V") == 0;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (version_flag(argv[i])) {
            printf("nanvm %s (%s)\n", NAN_VERSION, NAN_REPO);
            return 0;
        }
    const char *path = NULL;
    int path_idx = 0;
    NanVmConfig cfg;
    NanVmStats stats;
    int stats_flag = 0, raw_flag = 0, no_jit = 0, want_jit = 0;

    nan_vm_config_default(&cfg);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--trace") == 0 || strcmp(argv[i], "-t") == 0) {
            cfg.trace = 1;
        } else if (strcmp(argv[i], "--dump-regs") == 0) {
            cfg.dump_regs = 1;
        } else if (strcmp(argv[i], "--stats") == 0) {
            stats_flag = 1;
        } else if (strcmp(argv[i], "--raw") == 0) {
            raw_flag = 1;
        } else if (strcmp(argv[i], "--no-jit") == 0) {
            no_jit = 1;
        } else if (strcmp(argv[i], "--jit") == 0) {
            want_jit = 1;
        } else if (strcmp(argv[i], "--max-steps") == 0 || strcmp(argv[i], "--fuel") == 0) {
            if (++i >= argc) usage();
            cfg.max_steps = parse_num(argv[i]);
        } else if (strcmp(argv[i], "--mem") == 0) {
            if (++i >= argc) usage();
            cfg.mem_words = parse_num(argv[i]);
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "nanvm: unknown option '%s'\n", argv[i]);
            usage();
        } else {
            if (path) break;      /* everything after = program args */
            path = argv[i];
            path_idx = i;
        }
    }
    if (!path) usage();
    if (no_jit) cfg.jit = 0;
    if (want_jit) cfg.jit = 1;
    cfg.argc = argc - path_idx - 1;
    cfg.argv = argv + path_idx + 1;

    /* env fallback kept from the debugging days */
    if (!cfg.trace && getenv("NANVM_TRACE"))
        cfg.trace = 1;

    NanProgram p;
    if (ends_with(path, ".nasm")) {
        char *text = read_file(path);
        p = nan_assemble_text(text, path);
        free(text);
    } else if (ends_with(path, ".nan")) {
        char *text = read_file(path);
        NanTokList toks = nan_lex(text, 0, path);
        p = nan_parse_nan(&toks, path);
        nan_lex_free(&toks);
        free(text);
    } else if (raw_flag) {
        /* flat RAM image: the words are the machine's memory at word 0 */
        FILE *f = fopen(path, "rb");
        if (!f) die("cannot open '%s'", path);
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size < 8 || size % 8 != 0)
            die("%s: raw image must be a multiple of 8 bytes", path);
        NanProgram rp = {0};
        for (long off = 0; off + 8 <= size; off += 8) {
            u64 v = 0;
            for (int b = 7; b >= 0; b--) {
                int ch = fgetc(f);
                v = (v << 8) | (u64)ch;
            }
            if (off % 32 == 0) {
                NanInstr ins = { (u32)v, 0, 0, 0, 0 };
                if (ins.op > NAN_MAX_OP && off + 8 < size)
                    die("%s: raw image has garbage opcode %u at word %ld",
                        path, ins.op, off / 8);
                nan_program_push(&rp, ins);
            } else {
                switch ((off % 32) / 8) {
                case 1: rp.items[rp.count - 1].a = (i64)v; break;
                case 2: rp.items[rp.count - 1].b = (i64)v; break;
                default: rp.items[rp.count - 1].c = (i64)v; break;
                }
            }
        }
        fclose(f);
        p = rp;
    } else {
        p = nan_load_binary(path, path);
    }

    int code = nan_vm_run(&p, &cfg, &stats);

    if (stats_flag)
        fprintf(stderr,
                "vm: %llu steps in %.3fs (%.1fM ops/s), exit %d\n",
                (unsigned long long)stats.steps, stats.secs,
                stats.secs > 0 ? (double)stats.steps / stats.secs / 1e6 : 0.0,
                code);

    nan_program_free(&p);
    return code;
}
