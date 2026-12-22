/* lexer.h - the number tokenizer both frontends share. it turns a
 * giant wall of digits into tokens and doesnt give a shit about
 * anything else, wich is exactly why its fast */
#ifndef NAN_LEXER_H
#define NAN_LEXER_H

#include "common.h"

typedef enum {
    NAN_TOK_NUM,   /* a number: decimal, or 0x hex; may be negative */
    NAN_TOK_NL,    /* newline (only kept when keep_newlines is set) */
    NAN_TOK_STR,   /* "quoted string" — assembler data directive only */
    NAN_TOK_DIR,   /* $$name — assembler directive (str = name) */
    NAN_TOK_EOF
} NanTokKind;

typedef struct {
    NanTokKind kind;
    i64        num;
    char      *str;   /* NAN_TOK_STR/NAN_TOK_DIR payload, owned */
    u32        line;
} NanTok;

typedef struct {
    NanTok *items;
    size_t  count;
    size_t  cap;
} NanTokList;

/* Tokenize `src`.  Numbers only; '#' starts a comment to end of line.
 * When keep_newlines is non-zero (the line-oriented assembler), quoted
 * strings and $$directives are also recognized — the pure language
 * stream stays numbers-only, as god intended. */
NanTokList nan_lex(const char *src, int keep_newlines, const char *filename);
void       nan_lex_free(NanTokList *list);

#endif /* NAN_LEXER_H */
