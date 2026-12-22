/* util.c - alloc, file io, string buffer. nothing exciting in here */
#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "nan: error: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory (%zu bytes)", n);
    return p;
}

void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) die("out of memory (%zu bytes)", n);
    return q;
}

char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open '%s'", path);
    if (fseek(f, 0, SEEK_END) != 0) die("cannot seek '%s'", path);
    long n = ftell(f);
    if (n < 0) die("cannot size '%s'", path);
    if (fseek(f, 0, SEEK_SET) != 0) die("cannot seek '%s'", path);
    char *buf = xmalloc((size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) die("short read on '%s'", path);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) die("cannot write '%s'", path);
    size_t n = strlen(text);
    if (fwrite(text, 1, n, f) != n) die("short write on '%s'", path);
    if (fclose(f) != 0) die("error closing '%s'", path);
}

/* --- string buffer ---------------------------------------------------- */

void sb_init(SBuf *b)
{
    b->cap = 256;
    b->len = 0;
    b->data = xmalloc(b->cap);
    b->data[0] = '\0';
}

static void sb_reserve(SBuf *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap) return;
    while (b->cap < b->len + extra + 1) b->cap *= 2;
    b->data = xrealloc(b->data, b->cap);
}

void sb_puts(SBuf *b, const char *s)
{
    size_t n = strlen(s);
    sb_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void sb_printf(SBuf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    sb_puts(b, tmp);
}

char *sb_take(SBuf *b)
{
    char *out = b->data;
    b->data = NULL;
    b->len = b->cap = 0;
    return out;
}

void sb_free(SBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}
