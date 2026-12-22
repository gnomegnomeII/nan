/* parser.h - number soup -> validated instruction program. no mercy,
 * no refunds */
#ifndef NAN_PARSER_H
#define NAN_PARSER_H

#include "lexer.h"

/* NaN source mode: a pure stream of numbers; newlines are whitespace.
 * A missing trailing HALT (0) is appended with a note. */
NanProgram nan_parse_nan(const NanTokList *toks, const char *filename);

/* NaNAsm mode: one instruction per line; missing operands default to 0;
 * the last instruction must be HALT (0). */
NanProgram nan_parse_asm(const NanTokList *toks, const char *filename);

#endif /* NAN_PARSER_H */
