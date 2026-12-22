/* lexer.c - number tokenizer, shared by the compiler and the assembler.
 * numbers in, tokens out. '#' starts a comment. it doesnt care about
 * your feelings, your naming conventions, or basicly anything else —
 * thats the whole fucking point of this language */
#include "lexer.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void push_tok(NanTokList *l, NanTok t)
{
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->items = xrealloc(l->items, l->cap * sizeof(NanTok));
    }
    l->items[l->count++] = t;
}

void nan_lex_free(NanTokList *l)
{
    for (size_t i = 0; i < l->count; i++)
        free(l->items[i].str);          /* only STR/DIR own heap memory */
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}

NanTokList nan_lex(const char *src, int keep_newlines, const char *filename)
{
    NanTokList l = {0};
    u32 line = 1;
    const char *s = src;

    /* pre-reserve from the input size: ~1 token per 4 input bytes is
     * plenty for real code, and it kills the early realloc copies */
    {
        size_t est = strlen(src) / 4 + 64;
        l.cap = est;
        l.items = xmalloc(est * sizeof(NanTok));
    }

    while (*s) {
        char ch = *s;

        /* $$directives and "quoted strings" exist only in the line
         * oriented assembler. the pure language stream rejects them:
         * NaN programs are numbers, full stop */
        if (keep_newlines && ch == '$') {
            const char *d0 = s;
            while (*s && *s != ' ' && *s != '\t' && *s != '\n' && *s != '#') s++;
            size_t dl = (size_t)(s - d0);
            if (dl < 3) die("%s:%u: bare '$' is not a thing", filename, line);
            char *name = xmalloc(dl + 1);
            memcpy(name, d0, dl);
            name[dl] = 0;
            NanTok t = { NAN_TOK_DIR, 0, name, line };
            push_tok(&l, t);
            continue;
        }
        if (keep_newlines && ch == '"') {
            s++;
            char *buf = xmalloc(strlen(s) + 1);
            size_t bl = 0;
            while (*s && *s != '"') {
                char c = *s++;
                if (c == '\\' && *s) {
                    c = *s++;
                    if (c == 'n') c = '\n';
                    else if (c == 't') c = '\t';
                    else if (c == '\\') c = '\\';
                    else if (c == '"') c = '"';
                }
                buf[bl++] = c;
            }
            if (*s != '"') die("%s:%u: unterminated string — close your damn quotes", filename, line);
            s++;
            buf[bl] = 0;
            NanTok t = { NAN_TOK_STR, (i64)bl, buf, line };
            push_tok(&l, t);
            continue;
        }

        if (ch == '\n') {
            if (keep_newlines) {
                NanTok t = { NAN_TOK_NL, 0, NULL, line };
                push_tok(&l, t);
            }
            line++;
            s++;
            continue;
        }

        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\f' || ch == '\v') {
            s++;
            continue;
        }

        if (ch == '#') {                       /* comment to end of line */
            while (*s && *s != '\n') s++;
            continue;
        }

        if (ch == '-' || ch == '+' || isdigit((unsigned char)ch)) {
            u32 tline = line;
            char buf[48];
            size_t bl = 0;
            int base = 10;

            if (ch == '-') buf[bl++] = *s++;   /* keep the sign for strtoll */
            else if (ch == '+') s++;

            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
                isxdigit((unsigned char)s[2])) {
                base = 16;
                s += 2;                        /* strtoll gets base 16, no prefix */
            }

            const char *d0 = s;
            while (*s && bl < sizeof(buf) - 1 &&
                   (base == 16 ? isxdigit((unsigned char)*s)
                               : isdigit((unsigned char)*s)))
                buf[bl++] = *s++;

            if (s == d0)
                die("%s:%u: expected digits after sign", filename, tline);
            if (*s && (base == 16 ? isxdigit((unsigned char)*s)
                                  : isdigit((unsigned char)*s)))
                die("%s:%u: number literal too long", filename, tline);

            buf[bl] = '\0';
            errno = 0;
            i64 v = strtoll(buf, NULL, base);
            if (errno == ERANGE)
                die("%s:%u: number out of 64-bit range", filename, tline);

            NanTok t = { NAN_TOK_NUM, v, NULL, tline };
            push_tok(&l, t);
            continue;
        }

        die("%s:%u: NaN programs contain numbers only — found character '%c' (0x%02x). "
            "this aint x86, we dont do mnemonics here",
            filename, line, isprint((unsigned char)ch) ? ch : '?',
            (unsigned char)ch);
    }

    NanTok eof = { NAN_TOK_EOF, 0, NULL, line };
    push_tok(&l, eof);
    return l;
}
