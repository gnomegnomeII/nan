/* util.h - alloc, file io, a growable string buffer. the usual suspects */
#ifndef NAN_UTIL_H
#define NAN_UTIL_H

#include "common.h"

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);

/* Read a whole text file as a NUL-terminated malloc'd buffer. */
char *read_file(const char *path);
void  write_text(const char *path, const char *text);

/* Growable string buffer (used by the code generator). */
typedef struct { char *data; size_t len, cap; } SBuf;

void  sb_init(SBuf *b);
void  sb_puts(SBuf *b, const char *s);
void  sb_printf(SBuf *b, const char *fmt, ...);
char *sb_take(SBuf *b);     /* detach buffer as NUL-terminated string */
void  sb_free(SBuf *b);

#endif /* NAN_UTIL_H */
