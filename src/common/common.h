/* common.h - stuff everuything else includes. the types, the opcode
 * list, and some helpers.
 *
 * NaN is a general purpose lang with no text and no syntax: a program
 * is nothing but numbers. operations are numbers, operands are numbers,
 * addreses are numbers. no keywords, no names, no fucking syntax to
 * speak of — thats the whole idea tbh
 */
#ifndef NAN_COMMON_H
#define NAN_COMMON_H

#include <stdint.h>
#include <stddef.h>

typedef uint64_t u64;
typedef int64_t  i64;
typedef uint32_t u32;
typedef int32_t  i32;
typedef uint8_t  u8;
typedef int8_t   i8;
typedef uint16_t u16;

#define NAN_MAX_OP   53   /* highest user-encodable opcode (53 = $$write data) */
#define NAN_OP_DATA  53   /* internal marker op for a $$write data slot */
#define NAN_DATA_ORIGIN 500000   /* where the assembler puts $$write data */
#define NAN_MAX_FUSED_OP 52  /* internal fused ops, not user encodable */
#define NAN_NUM_REGS 16   /* registers r0 .. r15           */

/* the NaN numeric ISA. there are no mnemonics in the language itself,
 * these names are just for the C toolchains own bookkeeping */
typedef enum {
    NAN_OP_HALT  = 0,   /* stop; exit code is r0 & 0xFF              */
    NAN_OP_LI    = 1,   /* rd, imm          : rd = imm               */
    NAN_OP_MOV   = 2,   /* rd, rs           : rd = rs                */
    NAN_OP_ADD   = 3,   /* rd, ra, rb       : rd = ra + rb           */
    NAN_OP_SUB   = 4,   /* rd, ra, rb       : rd = ra - rb           */
    NAN_OP_MUL   = 5,   /* rd, ra, rb       : rd = ra * rb           */
    NAN_OP_DIV   = 6,   /* rd, ra, rb       : rd = ra / rb (signed)  */
    NAN_OP_MOD   = 7,   /* rd, ra, rb       : rd = ra % rb (signed)  */
    NAN_OP_LD    = 8,   /* rd, ra           : rd = mem[ra]           */
    NAN_OP_ST    = 9,   /* ra, rs           : mem[ra] = rs           */
    NAN_OP_JMP   = 10,  /* addr             : pc = addr              */
    NAN_OP_JZ    = 11,  /* rs, addr         : if rs == 0 pc = addr   */
    NAN_OP_JNZ   = 12,  /* rs, addr         : if rs != 0 pc = addr   */
    NAN_OP_JGT   = 13,  /* rs, addr         : if rs >  0 pc = addr   */
    NAN_OP_JLT   = 14,  /* rs, addr         : if rs <  0 pc = addr   */
                        /* (addr is the second operand)              */
    NAN_OP_CMP   = 15,  /* rd, ra, rb       : rd = -1/0/+1           */
    NAN_OP_PRINT = 16,  /* rs               : print signed decimal   */
    NAN_OP_PRTC  = 17,  /* rs               : print low byte as char */
    NAN_OP_READ  = 18,  /* rd               : rd = number from stdin */
    NAN_OP_PUSH  = 19,  /* rs               : data stack push        */
    NAN_OP_POP   = 20,  /* rd               : data stack pop         */
    NAN_OP_CALL  = 21,  /* addr             : call, push return pc   */
    NAN_OP_RET   = 22,  /*                  : return to caller       */
    NAN_OP_AND   = 23,  /* rd, ra, rb       : rd = ra & rb           */
    NAN_OP_OR    = 24,  /* rd, ra, rb       : rd = ra | rb           */
    NAN_OP_XOR   = 25,  /* rd, ra, rb       : rd = ra ^ rb           */
    NAN_OP_SHL   = 26,  /* rd, ra, rb       : rd = ra << rb          */
    NAN_OP_SHR   = 27,  /* rd, ra, rb       : rd = ra >> rb (logical)*/
    NAN_OP_NOT   = 28,  /* rd, rs           : rd = ~rs               */
    NAN_OP_INC   = 29,  /* rd               : rd = rd + 1            */
    NAN_OP_DEC   = 30,  /* rd               : rd = rd - 1            */
    NAN_OP_NOP   = 31,  /*                  : do nothing             */
    NAN_OP_READC = 32,  /* rd               : rd = char or -1 at EOF */
    /* ---- I/O extension (v1.2): strings live in memory as
     * NUL-terminated char-per-word; file handles are small numbers
     * where 0 = stdin, 1 = stdout, 2 = stderr ----                */
    NAN_OP_PUTS  = 33,  /* ra               : print string at mem[ra]*/
    NAN_OP_GETS  = 34,  /* rd, ra, rb       : read line (max rb chars)
                                   into mem[ra]; rd = length       */
    NAN_OP_OPEN  = 35,  /* rd, ra, rb       : open path at mem[ra],
                                   mode rb (0=r 1=w 2=a); rd = handle
                                   or -1                           */
    NAN_OP_FREAD = 36,  /* rd, ra, rb       : read up to rd chars from
                                   handle rb into mem[ra]; rd = count
                                   (NUL-terminated, 0 at EOF)      */
    NAN_OP_FWRITE= 37,  /* rd, ra, rb       : write up to rd chars from
                                   mem[ra] to handle rb (stops at
                                   NUL); rd = count written        */
    NAN_OP_FCLOSE= 38,  /* rd               : close handle rd; rd = 0
                                   or -1 (handles 0..2 protected)  */
    NAN_OP_FLSH  = 39,  /* rd               : flush handle rd; rd = 0
                                   or -1                           */
    NAN_OP_ARGC  = 40,  /* rd               : rd = argument count    */
    NAN_OP_ARGS  = 41,  /* rd, ra           : copy argument rd into
                                   mem[ra]; rd = length or -1      */
    /* virtual fused ops (42..45): never user encodable, the decoded
     * cache fuses "set reg, JNZ same reg" pairs to halve dispatch
     * cost in tight loops. not part of the ISA proper */
    NAN_OP_DECJNZ = 42,
    NAN_OP_INCJNZ = 43,
    NAN_OP_ADDJNZ = 44,
    NAN_OP_SUBJNZ = 45,
    /* triple fusion: setter + fused pair in ONE dispatch */
    NAN_OP_ADD_SUBJNZ = 46,
    NAN_OP_SUB_SUBJNZ = 47,
    /* compare + conditional jump fusion: CMP rd,ra,rb + Jcc rd */
    NAN_OP_CMPJLT = 48,
    NAN_OP_CMPJGT = 49,
    NAN_OP_CMPJZ  = 50,
    NAN_OP_CMPJNZ = 51,
    /* JITRUN (52): dispatch into natively compiled hot-loop code */
    NAN_OP_JITRUN = 52
} NanOp;

/* One instruction: opcode number + up to three numeric operands. */
typedef struct {
    u32 op;
    i64 a, b, c;
    u32 line;              /* source line (0 for generated) */
} NanInstr;

typedef struct {
    NanInstr *items;
    size_t    count;
    size_t    cap;
    u64      *data;        /* $$write data segment (char words)   */
    size_t    data_count;
    size_t    data_cap;
} NanProgram;

/* Opcode metadata (implemented in parser.c). */
u8          nan_arity(u32 op);      /* operand count 0..3, 0xFF if invalid  */
const char *nan_op_name(u32 op);    /* mnemonic, for tooling messages only  */
u8          nan_regmask(u32 op);    /* bit k set => operand k is a register */
i32         nan_jump_slot(u32 op);  /* operand index holding a code address */
u32         nan_cycles(u32 op);     /* estimated dispatch cycles            */

void nan_program_push(NanProgram *p, NanInstr ins);
void nan_program_reserve(NanProgram *p, size_t n);
void nan_program_data_push(NanProgram *p, u64 word);
void nan_program_free(NanProgram *p);

/* Range-check registers and jump targets against the whole program. */
void nan_program_validate(const NanProgram *p, const char *filename);

void die(const char *fmt, ...);

#endif /* NAN_COMMON_H */
