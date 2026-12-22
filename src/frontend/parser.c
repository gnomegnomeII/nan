/* parser.c - turns number soup into a checked instruction list, and
 * yells like a bastard the moment the shit doesnt add up. bad opcode?
 * register out of range? jump into nowhere? it will find you.
 *
 * also lives the opcode metadata tables here (arity, reg masks, jump
 * slots, cycle costs) since basicly everuything needs them.
 */
#include "parser.h"
#include "util.h"
#include <string.h>

#include <stdio.h>

/* ------------------------------------------------------------------ */
/* opcode metadata                                                     */
/* ------------------------------------------------------------------ */

/* operand count per opcode, indexed by opcode number (the fused
 * virtual ops 42..45 are internal, but get metadata for traces) */
/* the opcode metadata table - ONE designated-initialized struct keyed
 * by the enum names, so a gap or a swap is a compile error instead of
 * a silent shift that haunted this file for a whole release */
struct NanOpMeta { u8 arity, regmask, cycles; i8 jump; const char *name; };

static const struct NanOpMeta k_meta[256] = {
    [NAN_OP_HALT]  = { 0, 0, 1, -1, "HALT"  },
    [NAN_OP_LI]    = { 2, 1, 1, -1, "LI"    },
    [NAN_OP_MOV]   = { 2, 3, 1, -1, "MOV"   },
    [NAN_OP_ADD]   = { 3, 7, 1, -1, "ADD"   },
    [NAN_OP_SUB]   = { 3, 7, 1, -1, "SUB"   },
    [NAN_OP_MUL]   = { 3, 7, 1, -1, "MUL"   },
    [NAN_OP_DIV]   = { 3, 7, 4, -1, "DIV"   },
    [NAN_OP_MOD]   = { 3, 7, 4, -1, "MOD"   },
    [NAN_OP_LD]    = { 2, 3, 2, -1, "LD"    },
    [NAN_OP_ST]    = { 2, 3, 2, -1, "ST"    },
    [NAN_OP_JMP]   = { 1, 0, 1,  0, "JMP"   },
    [NAN_OP_JZ]    = { 2, 1, 1,  2, "JZ"    },
    [NAN_OP_JNZ]   = { 2, 1, 1,  2, "JNZ"   },
    [NAN_OP_JGT]   = { 2, 1, 1,  2, "JGT"   },
    [NAN_OP_JLT]   = { 2, 1, 1,  2, "JLT"   },
    [NAN_OP_CMP]   = { 3, 7, 1, -1, "CMP"   },
    [NAN_OP_PRINT] = { 1, 1, 8, -1, "PRINT" },
    [NAN_OP_PRTC]  = { 1, 1, 4, -1, "PRTC"  },
    [NAN_OP_READ]  = { 1, 1, 6, -1, "READ"  },
    [NAN_OP_PUSH]  = { 1, 1, 2, -1, "PUSH"  },
    [NAN_OP_POP]   = { 1, 1, 2, -1, "POP"   },
    [NAN_OP_CALL]  = { 1, 0, 2,  0, "CALL"  },
    [NAN_OP_RET]   = { 0, 0, 1, -1, "RET"   },
    [NAN_OP_AND]   = { 3, 7, 1, -1, "AND"   },
    [NAN_OP_OR]    = { 3, 7, 1, -1, "OR"    },
    [NAN_OP_XOR]   = { 3, 7, 1, -1, "XOR"   },
    [NAN_OP_SHL]   = { 3, 7, 1, -1, "SHL"   },
    [NAN_OP_SHR]   = { 3, 7, 1, -1, "SHR"   },
    [NAN_OP_NOT]   = { 2, 3, 1, -1, "NOT"   },
    [NAN_OP_INC]   = { 1, 1, 1, -1, "INC"   },
    [NAN_OP_DEC]   = { 1, 1, 1, -1, "DEC"   },
    [NAN_OP_NOP]   = { 0, 0, 1, -1, "NOP"   },
    [NAN_OP_READC] = { 1, 1, 6, -1, "READC" },
    [NAN_OP_PUTS]  = { 1, 1, 4, -1, "PUTS"  },
    [NAN_OP_GETS]  = { 3, 7, 16, -1, "GETS" },
    [NAN_OP_OPEN]  = { 3, 7, 16, -1, "OPEN" },
    [NAN_OP_FREAD] = { 3, 7, 16, -1, "FREAD" },
    [NAN_OP_FWRITE]= { 3, 7, 16, -1, "FWRITE" },
    [NAN_OP_FCLOSE]= { 1, 1, 8, -1, "FCLOSE" },
    [NAN_OP_FLSH]  = { 1, 1, 4, -1, "FLSH"  },
    [NAN_OP_ARGC]  = { 1, 1, 1, -1, "ARGC"  },
    [NAN_OP_ARGS]  = { 2, 3, 4, -1, "ARGS"  },
    [NAN_OP_DATA]  = { 3, 0, 1, -1, "DATA"  },
    [NAN_OP_DECJNZ]      = { 1, 1, 1, -1, "DEC+JNZ" },
    [NAN_OP_INCJNZ]      = { 1, 1, 1, -1, "INC+JNZ" },
    [NAN_OP_ADDJNZ]      = { 1, 1, 1, -1, "ADD+JNZ" },
    [NAN_OP_SUBJNZ]      = { 1, 1, 1, -1, "SUB+JNZ" },
    [NAN_OP_ADD_SUBJNZ]  = { 1, 7, 1, -1, "ADD+SUB+JNZ" },
    [NAN_OP_SUB_SUBJNZ]  = { 1, 7, 1, -1, "SUB+SUB+JNZ" },
    [NAN_OP_CMPJLT]      = { 1, 7, 1, -1, "CMP+JLT" },
    [NAN_OP_CMPJGT]      = { 1, 7, 1, -1, "CMP+JGT" },
    [NAN_OP_CMPJZ]       = { 1, 7, 1, -1, "CMP+JZ" },
    [NAN_OP_CMPJNZ]      = { 1, 7, 1, -1, "CMP+JNZ" },
    [NAN_OP_JITRUN]      = { 1, 0, 1, -1, "JITRUN" },
};

u8 nan_arity(u32 op)      { return op < 256 ? k_meta[op].arity   : 0xFF; }
const char *nan_op_name(u32 op) { return op < 256 ? k_meta[op].name : "??"; }
u8 nan_regmask(u32 op)    { return op < 256 ? k_meta[op].regmask : 0; }
i32 nan_jump_slot(u32 op) { return op < 256 ? k_meta[op].jump   : -1; }
u32 nan_cycles(u32 op)    { return op < 256 ? k_meta[op].cycles : 16; }

/* ------------------------------------------------------------------ */
/* program building                                                    */
/* ------------------------------------------------------------------ */

void nan_program_push(NanProgram *p, NanInstr ins)
{
    if (p->count == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 64;
        p->items = xrealloc(p->items, p->cap * sizeof(NanInstr));
    }
    p->items[p->count++] = ins;
}

void nan_program_reserve(NanProgram *p, size_t n)
{
    if (n > p->cap) {
        p->cap = n;
        p->items = xrealloc(p->items, p->cap * sizeof(NanInstr));
    }
}

void nan_program_data_push(NanProgram *p, u64 word)
{
    if (p->data_count == p->data_cap) {
        p->data_cap = p->data_cap ? p->data_cap * 2 : 64;
        p->data = xrealloc(p->data, p->data_cap * sizeof(u64));
    }
    p->data[p->data_count++] = word;
}

void nan_program_free(NanProgram *p)
{
    free(p->items);
    free(p->data);
    p->items = NULL;
    p->data = NULL;
    p->count = p->cap = 0;
    p->data_count = p->data_cap = 0;
}

/* ------------------------------------------------------------------ */
/* parsing                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    const NanTokList *t;
    size_t       i;
    const char  *file;
} Cursor;

static NanTok cur_peek(const Cursor *c)
{
    return c->t->items[c->i];
}

static NanTok cur_expect_num(Cursor *c, const char *what)
{
    NanTok t = cur_peek(c);
    if (t.kind != NAN_TOK_NUM)
        die("%s:%u: expected %s, found %s", c->file, t.line, what,
            t.kind == NAN_TOK_EOF ? "end of file" : "end of line");
    c->i++;
    return t;
}

static NanInstr parse_instr(Cursor *c)
{
    NanTok opt = cur_expect_num(c, "an operation number");
    if (opt.num < 0 || opt.num > NAN_MAX_OP)
        die("%s:%u: %lld is not a valid operation (0..%d)",
            c->file, opt.line, (long long)opt.num, NAN_MAX_OP);

    u32 op = (u32)opt.num;
    u8 arity = nan_arity(op);
    NanInstr ins = { op, 0, 0, 0, opt.line };

    static const char *slot[3] = { "operand 1", "operand 2", "operand 3" };
    for (int k = 0; k < arity; k++) {
        NanTok t = cur_expect_num(c, slot[k]);
        if (k == 0) ins.a = t.num;
        else if (k == 1) ins.b = t.num;
        else ins.c = t.num;
    }
    return ins;
}

NanProgram nan_parse_nan(const NanTokList *toks, const char *file)
{
    Cursor c = { toks, 0, file };
    NanProgram p = {0};

    /* ~3.5 numbers per instruction on real code */
    nan_program_reserve(&p, toks->count / 3 + 16);

    while (cur_peek(&c).kind != NAN_TOK_EOF)
        nan_program_push(&p, parse_instr(&c));

    if (p.count == 0)
        die("%s: empty program — not a single fucking number", file);

    if (p.items[p.count - 1].op != NAN_OP_HALT) {
        NanInstr halt = { NAN_OP_HALT, 0, 0, 0, 0 };
        nan_program_push(&p, halt);
        fprintf(stderr, "%s: note: appended HALT (0)\n", file);
    }

    nan_program_validate(&p, file);
    return p;
}

NanProgram nan_parse_asm(const NanTokList *toks, const char *file)
{
    Cursor c = { toks, 0, file };
    NanProgram p = {0};

    nan_program_reserve(&p, toks->count / 2 + 16);   /* 1-4 tokens each */

    for (;;) {
        NanTok t0 = cur_peek(&c);
        if (t0.kind == NAN_TOK_EOF) break;
        if (t0.kind == NAN_TOK_NL) { c.i++; continue; }

        /* $$write "text" — embed the string as char words in the data
         * segment at NAN_DATA_ORIGIN. a label on the line binds to the
         * data address, so LD/PUTS can find the shit later */
        if (t0.kind == NAN_TOK_DIR) {
            char *dn = t0.str;
            if (strcmp(dn, "$$write") != 0)
                die("%s:%u: unknown directive %s (only $$write exists)",
                    file, t0.line, dn);
            c.i++;
            NanTok sv = cur_peek(&c);
            if (sv.kind != NAN_TOK_STR)
                die("%s:%u: $$write needs a \"string\"", file, sv.line);
            c.i++;
            const char *t = sv.str;
            do {
                nan_program_data_push(&p, (u64)(unsigned char)*t);
            } while (*t++);
            /* the data address is NAN_DATA_ORIGIN + the chars pushed so
             * far (this string included its NUL). one $$write per
             * program keeps you sane; chains offset by their lengths */
            continue;
        }

        NanInstr ins = parse_instr(&c);

        NanTok t1 = cur_peek(&c);
        if (t1.kind == NAN_TOK_NUM)
            die("%s:%u: too many operands for %s (takes %d)",
                file, t1.line, nan_op_name(ins.op), (int)nan_arity(ins.op));

        nan_program_push(&p, ins);
    }

    if (p.count == 0)
        die("%s: empty program — not a single fucking number", file);

    if (p.items[p.count - 1].op != NAN_OP_HALT)
        die("%s: program does not end with HALT (0)", file);

    nan_program_validate(&p, file);
    return p;
}

void nan_program_validate(const NanProgram *p, const char *file)
{
    for (size_t i = 0; i < p->count; i++) {
        const NanInstr *ins = &p->items[i];
        u8 mask = nan_regmask(ins->op);
        i64 ops[3] = { ins->a, ins->b, ins->c };

        for (int k = 0; k < 3; k++)
            if ((mask & (u8)(1u << k)) &&
                (ops[k] < 0 || ops[k] >= NAN_NUM_REGS))
                die("%s:%u: r%lld out of range (%s takes r0..r%d)",
                    file, ins->line, (long long)ops[k],
                    nan_op_name(ins->op), NAN_NUM_REGS - 1);

        i32 js = nan_jump_slot(ins->op);
        if (js >= 0) {
            i64 target = (js == 0) ? ins->a : ins->b;
            if (target < 0 || (size_t)target >= p->count)
                die("%s:%u: jump target %lld out of range (program has %zu instructions)",
                    file, ins->line, (long long)target, p->count);
        }
    }
}
