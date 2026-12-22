/* nanpkg.c — the NaN package manager + static linker.
 *
 * a package is a directory with two files:
 *   <name>.nan    the package code (pure numbers, ends in HALT)
 *   <name>.np     the manifest: name / version / export = fn:index
 *
 * the ABI between packages (the NaN calling convention, documented
 * in the manifests): args in r0, r1; result in r5; CALL in, RET out.
 *
 * linking: the main program goes first (pc 0), each package's code is
 * appended after, every jump/call inside a package is relocated by
 * its base, and the main program's placeholder call targets are
 * patched to the resolved package functions via a callmap file:
 *
 *   <insn index> = <package>.<export>
 *
 * the placeholders must be valid indices pre-link (CALL 0 works); the
 * linker overwrites them with the real addresses. no dynamic loading,
 * no PLTs, no GOT — just words moving into their final positions.
 */
#include "../common/common.h"
#include "../common/version.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"
#include "../assembler/emit.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── manifest (.np): name = value lines ─────────────────────────── */

typedef struct {
    char name[128];
    char path[512];        /* the sibling .nan */
    struct { char fn[128]; i64 idx; } exports[64];
    int nexport;
    char version[64];
} Pkg;

static void chomp(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ')) s[--n] = 0;
}

static void parse_manifest(const char *dir, Pkg *pkg)
{
    memset(pkg, 0, sizeof(*pkg));
    /* the manifest lives at <dir>/<basename>.np — the basename is the
     * last path component (chicken, egg, solved with strrchr) */
    const char *base = strrchr(dir, '/');
    base = base ? base + 1 : dir;
    char mpath[600];
    snprintf(mpath, sizeof(mpath), "%s/%s.np", dir, base);
    FILE *f = fopen(mpath, "r");
    if (!f) die("nanpkg: cannot open manifest '%s'", mpath);

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        chomp(line);
        char *h = line;
        while (*h == ' ' || *h == '\t') h++;
        if (*h == '#' || *h == 0) continue;
        char *eq = strchr(h, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = h, *v = eq + 1;
        while (*k && (k[strlen(k)-1] == ' ' || k[strlen(k)-1] == '\t')) k[strlen(k)-1] = 0;
        while (*v == ' ' || *v == '\t') v++;
        if (strcmp(k, "name") == 0) snprintf(pkg->name, sizeof(pkg->name), "%s", v);
        else if (strcmp(k, "version") == 0) snprintf(pkg->version, sizeof(pkg->version), "%s", v);
        else if (strcmp(k, "export") == 0) {
            char *colon = strchr(v, ':');
            if (!colon) die("nanpkg: %s: export needs name:index", mpath);
            *colon = 0;
            if (pkg->nexport >= 64) die("nanpkg: %s: too many exports", mpath);
            snprintf(pkg->exports[pkg->nexport].fn, 128, "%s", v);
            pkg->exports[pkg->nexport].idx = strtoll(colon + 1, NULL, 10);
            pkg->nexport++;
        }
    }
    fclose(f);
    if (!pkg->name[0]) die("nanpkg: %s: manifest has no name", mpath);

    /* the sibling code file: <dir>/<name>.nan */
    snprintf(pkg->path, sizeof(pkg->path), "%s/%s.nan", dir, pkg->name);
}

/* ── callmap: `insn_index = pkg.export` lines ────────────────────── */

typedef struct { size_t insn; char sym[192]; } CallmapEntry;
static CallmapEntry callmap[256];
static int ncallmap;

static void parse_callmap(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) die("nanpkg: cannot open callmap '%s'", path);
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        chomp(line);
        char *h = line;
        while (*h == ' ' || *h == '\t') h++;
        if (*h == '#' || *h == 0) continue;
        char *eq = strchr(h, '=');
        if (!eq) continue;
        *eq = 0;
        if (ncallmap >= 256) die("nanpkg: callmap full");
        callmap[ncallmap].insn = strtoull(h, NULL, 10);
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') v++;
        snprintf(callmap[ncallmap].sym, 192, "%s", v);
        ncallmap++;
    }
    fclose(f);
}

/* ── symbol table ────────────────────────────────────────────────── */

typedef struct { char sym[192]; size_t insn; } Sym;
static Sym syms[512];
static int nsym;

static i64 sym_find(const char *s)
{
    for (int i = 0; i < nsym; i++)
        if (strcmp(syms[i].sym, s) == 0) return (i64)syms[i].insn;
    return -1;
}

static void usage(void)
{
    fprintf(stderr,
        "usage: nanpkg build <main.nan> [-l <callmap>] [-o <out.nanb>] <pkgdir>...\n"
        "\n"
        "  links the main program with the given packages (dirs containing\n"
        "  <name>.nan + <name>.np) into one machine image. the main's\n"
        "  placeholder call targets are resolved through the callmap.\n"
        "\n"
        "  nanpkg list <pkgdir>            show a package's exports\n");
    exit(2);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            printf("nanpkg %s (%s)\n", NAN_VERSION, NAN_REPO);
            return 0;
        }

    if (argc >= 2 && strcmp(argv[1], "list") == 0) {
        if (argc != 3) usage();
        Pkg pkg;
        parse_manifest(argv[2], &pkg);
        printf("package %s v%s (%s)\n", pkg.name, pkg.version, pkg.path);
        for (int i = 0; i < pkg.nexport; i++)
            printf("  export %s.%s @ instruction %lld\n",
                   pkg.name, pkg.exports[i].fn, (long long)pkg.exports[i].idx);
        return 0;
    }

    if (argc < 3 || strcmp(argv[1], "build") != 0) usage();

    const char *main_path = NULL, *callmap_path = NULL, *out = "a.nanb";
    const char *pkgdirs[64];
    int npkg = 0;

    int main_seen = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0) {
            if (++i >= argc) usage();
            callmap_path = argv[i];
        } else if (strcmp(argv[i], "-o") == 0) {
            if (++i >= argc) usage();
            out = argv[i];
        } else if (argv[i][0] == '-') {
            usage();
        } else if (!main_seen) {
            main_path = argv[i];
            main_seen = 1;
        } else {
            pkgdirs[npkg++] = argv[i];
            if (npkg >= 64) die("nanpkg: too many packages");
        }
    }
    if (!main_path) usage();

    /* 1. the main program */
    char *mtext = read_file(main_path);
    NanTokList mt = nan_lex(mtext, 0, main_path);
    NanProgram mainp = nan_parse_nan(&mt, main_path);
    nan_lex_free(&mt);
    free(mtext);
    fprintf(stderr, "nanpkg: main %s: %zu instructions\n", main_path, mainp.count);

    /* 2. the callmap (placeholder insn index -> symbol) */
    if (callmap_path) parse_callmap(callmap_path);

    /* 3. link: main first, packages appended, relocating as we go */
    NanProgram outp = {0};
    nan_program_reserve(&outp, mainp.count + 64);
    for (size_t i = 0; i < mainp.count; i++)
        nan_program_push(&outp, mainp.items[i]);
    size_t main_end = mainp.count;

    for (int pi = 0; pi < npkg; pi++) {
        Pkg pkg;
        parse_manifest(pkgdirs[pi], &pkg);
        char *text = read_file(pkg.path);
        NanTokList t = nan_lex(text, 0, pkg.path);
        NanProgram pp = nan_parse_nan(&t, pkg.path);
        nan_lex_free(&t);
        free(text);

        size_t base = outp.count;
        fprintf(stderr, "nanpkg: package %s: %zu instructions at base %zu\n",
                pkg.name, pp.count, base);

        /* relocate every jump/call by the base */
        for (size_t i = 0; i < pp.count; i++) {
            NanInstr ins = pp.items[i];
            i32 js = nan_jump_slot(ins.op);
            if (js == 0) ins.a += (i64)base;
            else if (js == 2) ins.b += (i64)base;
            nan_program_push(&outp, ins);
        }

        /* the exports land at base + their index */
        for (int e = 0; e < pkg.nexport; e++) {
            i64 target = (i64)base + pkg.exports[e].idx;
            if (nsym >= 512) die("nanpkg: symbol table full");
            snprintf(syms[nsym].sym, 192, "%s.%s", pkg.name, pkg.exports[e].fn);
            syms[nsym].insn = (size_t)target;
            nsym++;
        }
        (void)pkg.version;
    }

    /* 4. patch the main's placeholder call targets */
    int patched = 0;
    for (int i = 0; i < ncallmap; i++) {
        i64 target = sym_find(callmap[i].sym);
        if (target < 0) die("nanpkg: unknown symbol '%s'", callmap[i].sym);
        size_t insn = callmap[i].insn;
        if (insn >= main_end) die("nanpkg: callmap insn %zu is not in the main program", insn);
        i32 js = nan_jump_slot(outp.items[insn].op);
        if (js < 0) die("nanpkg: callmap insn %zu is not a jump/call", insn);
        if (js == 0) outp.items[insn].a = target;
        else outp.items[insn].b = target;
        patched++;
    }
    fprintf(stderr, "nanpkg: patched %d call target(s), %d symbol(s) resolved\n", patched, nsym);

    /* 5. emit */
    nan_emit_binary(&outp, out);
    fprintf(stderr, "nanpkg: linked %zu instructions -> %s\n", outp.count, out);
    nan_program_free(&mainp);
    nan_program_free(&outp);
    return 0;
}
