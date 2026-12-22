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
static const u8 k_arity[NAN_MAX_FUSED_OP + 2] = {
    /*0 HALT */ 0, /*1 LI   */ 2, /*2 MOV */ 2, /*3 ADD */ 3,
    /*4 SUB  */ 3, /*5 MUL  */ 3, /*6 DIV */ 3, /*7 MOD */ 3,
    /*8 LD   */ 2, /*9 ST   */ 2, /*10 JMP*/ 1, /*11 JZ */ 2,
    /*12 JNZ */ 2, /*13 JGT */ 2, /*14 JLT*/ 2, /*15 CMP*/ 3,
    /*16 PRINT*/1, /*17 PRTC*/ 1, /*18 READ*/1, /*19 PUSH*/1,
    /*20 POP */ 1, /*21 CALL*/ 1, /*22 RET*/ 0, /*23 AND*/ 3,
    /*24 OR  */ 3, /*25 XOR */ 3, /*26 SHL*/ 3, /*27 SHR*/ 3,
    /*28 NOT */ 2, /*29 INC */ 1, /*30 DEC*/ 1, /*31 NOP*/ 0,
    /*32 READC*/ 1, /*33 PUTS*/ 1, /*34 GETS*/ 3, /*35 OPEN*/ 3,
    /*36 FREAD*/ 3, /*37 FWRITE*/ 3, /*38 FCLOSE*/ 1, /*39 FLSH*/ 1,
    /*40 ARGC*/ 1, /*41 ARGS*/ 2,
    /*42..45 fused virtual ops*/ 1, 1, 1, 1,
    /*46..47 triples*/ 1, 1,
    /*48..51 cmp+jcc*/ 1, 1, 1, 1,
    /*52 JITRUN*/ 1,
    /*53 DATA (numeric stream data slot)*/ 3
};

/* mnemonics exist only for tooling messages and listings — the language
 * itself is numbers all the way down */
static const char *const k_names[NAN_MAX_FUSED_OP + 2] = {
    "HALT", "LI",   "MOV",  "ADD",  "SUB",  "MUL",  "DIV",  "MOD",
    "LD",   "ST",   "JMP",  "JZ",   "JNZ",  "JGT",  "JLT",  "CMP",
    "PRINT","PRTC", "READ", "PUSH", "POP",  "CALL", "RET",  "AND",
    "OR",   "XOR",  "SHL",  "SHR",  "NOT",  "INC",  "DEC",  "NOP",
    "READC", "PUTS", "GETS", "OPEN", "FREAD", "FWRITE", "FCLOSE",
    "FLSH", "ARGC", "ARGS",
    "DEC+JNZ", "INC+JNZ", "ADD+JNZ", "SUB+JNZ",
    "ADD+SUB+JNZ", "SUB+SUB+JNZ",
    "CMP+JLT", "CMP+JGT", "CMP+JZ", "CMP+JNZ",
    "JITRUN", "DATA"
};

/* bit k set => operand k must be a register number (r0..r15) */
static const u8 k_regmask[NAN_MAX_FUSED_OP + 2] = {
    0, 1, 3, 7, 7, 7, 7, 7,    /* HALT LI MOV ADD SUB MUL DIV MOD  */
    3, 3, 0, 1, 1, 1, 1, 7,    /* LD ST JMP JZ JNZ JGT JLT CMP     */
    1, 1, 1, 1, 1, 0, 0, 7,    /* PRINT PRTC READ PUSH POP CALL RET*/
    7, 7, 7, 3, 1, 1, 0,       /* AND OR XOR NOT INC DEC NOP       */
    1,                         /* READC                            */
    1, 7, 7, 7, 7, 1, 1, 1, 3, /* PUTS GETS OPEN FREAD FWRITE
                                  FCLOSE FLSH ARGC ARGS            */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, /*52*/ 0 /*53 DATA*/
};

/* operand index that holds a code address, or -1.
 * JMP/CALL take only an address (operand 0); the conditional jumps
 * take (rs, addr), so their address is operand 1. */
static const signed char k_jump_slot[NAN_MAX_FUSED_OP + 2] = {
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,   /* 0..9  */
     0, 1, 1, 1, 1,-1,-1,-1,-1,-1,   /* 10..19: JMP JZ JNZ JGT JLT */
    -1, 0,-1,-1,-1,-1,-1,-1,-1,-1,   /* 20..29: CALL               */
    -1,-1,-1,                        /* 30..32                     */
    -1,-1,-1,-1,-1,-1,-1,-1,-1,      /* 33..41: I/O                */
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,/* 42..52: fused virtual ops  */
    -1                               /* 53: DATA                   */
};

u8 nan_arity(u32 op)      { return op <= NAN_MAX_OP ? k_arity[op]     : 0xFF; }
const char *nan_op_name(u32 op) { return op <= NAN_MAX_OP ? k_names[op] : "??"; }
u8 nan_regmask(u32 op)    { return op <= NAN_MAX_OP ? k_regmask[op]   : 0; }
i32 nan_jump_slot(u32 op) { return op <= NAN_MAX_OP ? k_jump_slot[op] : -1; }

/* measured dispatch costs on this VM (cycles, ballpark): plain ALU is
 * ~1, memory ops pay an address decode, io ops pay the world */
static const u32 k_cycles[NAN_MAX_FUSED_OP + 1] = {
    1, 1, 1, 1, 1, 1, 4, 4,            /* HALT LI MOV ADD SUB MUL DIV MOD */
    2, 2, 1, 1, 1, 1, 1, 1,            /* LD ST JMP JZ JNZ JGT JLT CMP    */
    8, 4, 6, 2, 2, 2, 1, 1,            /* PRINT PRTC READ PUSH POP CALL RET */
    1, 1, 1, 1, 1,                     /* AND OR XOR SHL SHR               */
    1, 1, 1, 1,                        /* NOT INC DEC NOP                  */
    6,                                 /* READC                            */
    4, 16, 16, 16, 16, 8, 4, 1, 4,     /* PUTS GETS OPEN FREAD FWRITE
                                          FCLOSE FLSH ARGC ARGS            */
    1, 1, 1, 1, 1                      /* fused virtual ops               */
};

u32 nan_cycles(u32 op)    { return op <= NAN_MAX_OP ? k_cycles[op] : 16; }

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
