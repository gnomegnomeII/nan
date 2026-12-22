/* emit.c - writes + reads .nanb bytecode. everything is masked with an
 * xorshift64* keystream (per-file nonce + secret key), so the bytes on
 * disk say nothing about the program. see emit.h for the layout */
#include "emit.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define MAX_INSTRS (1u << 26)   /* sanity cap: 64M instructions */
#define FNV_BASIS  0xCBF29CE484222325ull
#define FNV_PRIME  0x100000001B3ull

/* keystream: xorshift64* over (nonce ^ key) */
static u64 ks_state;

static void ks_init(u64 nonce)
{
    ks_state = nonce ^ NANBC_KEY;
    if (ks_state == 0) ks_state = NANBC_KEY;
    ks_state ^= ks_state >> 32;   /* decorrelate near-zero seeds */
}

static u64 ks_next(void)
{
    u64 x = ks_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    ks_state = x;
    return x * 2685821657736338717ull;
}

static u64 fnv1a(const u64 *words, size_t n)
{
    u64 h = FNV_BASIS;
    for (size_t i = 0; i < n; i++) {
        h ^= words[i];
        h *= FNV_PRIME;
    }
    return h;
}

static u64 get_u64(const u8 *b)
{
    u64 v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | (u64)b[i];
    return v;
}

void nan_emit_binary(const NanProgram *p, const char *path)
{
    /* per-file nonce: time, clock, address entropy; never zero */
    u64 nonce = (u64)time(NULL) ^ ((u64)clock() << 32)
              ^ (u64)(uintptr_t)p ^ 0x9E3779B97F4A7C15ull;
    if (nonce == 0) nonce = NANBC_KEY;

    /* build the whole image in memory, then one fwrite: fputc per
     * byte was ~60 syscalls buffered... anyway, this is faster.
     * v3: the $$write data segment rides after the code words */
    size_t nwords = p->count * 4;
    size_t img_size = 40 + nwords * 8 + p->data_count * 8;
    u8 *img = xmalloc(img_size);

    u64 *plain = xmalloc(nwords * sizeof(u64));
    for (size_t i = 0; i < p->count; i++) {
        const NanInstr *in = &p->items[i];
        plain[i * 4 + 0] = (u64)in->op;
        plain[i * 4 + 1] = (u64)in->a;
        plain[i * 4 + 2] = (u64)in->b;
        plain[i * 4 + 3] = (u64)in->c;
    }

    ks_init(nonce);
    u8 *w = img;
    for (int i = 0; i < 8; i++) *w++ = (u8)((NANBC_MAGIC2 ^ NANBC_KEY) >> (8 * i));
    for (int i = 0; i < 8; i++) *w++ = (u8)(nonce >> (8 * i));
    u64 cnt = (u64)p->count ^ ks_next();
    for (int i = 0; i < 8; i++) *w++ = (u8)(cnt >> (8 * i));
    u64 dcnt = (u64)p->data_count ^ ks_next();
    for (int i = 0; i < 8; i++) *w++ = (u8)(dcnt >> (8 * i));
    for (size_t i = 0; i < nwords; i++) {
        u64 v = plain[i] ^ ks_next();
        for (int b = 0; b < 8; b++) *w++ = (u8)(v >> (8 * b));
    }
    for (size_t i = 0; i < p->data_count; i++) {
        u64 v = p->data[i] ^ ks_next();
        for (int b = 0; b < 8; b++) *w++ = (u8)(v >> (8 * b));
    }
    u64 sum = fnv1a(plain, nwords) ^ NANBC_KEY ^ nonce;
    for (int i = 0; i < 8; i++) *w++ = (u8)(sum >> (8 * i));

    FILE *f = fopen(path, "wb");
    if (!f) die("cannot write '%s'", path);
    if (fwrite(img, 1, img_size, f) != img_size) die("write error on '%s'", path);
    if (fclose(f) != 0) die("error closing '%s'", path);
    free(plain);
    free(img);
}

/* raw RAM image: the exact words the CPU fetches from word 0, no
 * encryption, plus a trailing sentinel HALT. this is "the RAM" */
void nan_emit_raw(const NanProgram *p, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) die("cannot write '%s'", path);
    for (size_t i = 0; i < p->count; i++) {
        const NanInstr *in = &p->items[i];
        u64 w[4] = { in->op, (u64)in->a, (u64)in->b, (u64)in->c };
        for (int j = 0; j < 4; j++)
            for (int b = 0; b < 8; b++)
                fputc((int)((w[j] >> (8 * b)) & 0xFFu), f);
    }
    u64 halt = NAN_OP_HALT;                       /* sentinel */
    for (int b = 0; b < 8; b++)
        fputc((int)((halt >> (8 * b)) & 0xFFu), f);
    if (ferror(f)) die("write error on '%s'", path);
    if (fclose(f) != 0) die("error closing '%s'", path);
}

NanProgram nan_load_binary(const char *path, const char *filename)
{
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open '%s'", path);
    if (fseek(f, 0, SEEK_END) != 0) die("cannot seek '%s'", path);
    long size = ftell(f);
    if (size < 0) die("cannot size '%s'", path);
    if (fseek(f, 0, SEEK_SET) != 0) die("cannot seek '%s'", path);

    if (size < 32) die("%s: not a NaN bytecode file (too small)", filename);
    u8 *buf = xmalloc((size_t)size);
    if (fread(buf, 1, (size_t)size, f) != (size_t)size)
        die("short read on '%s'", path);
    fclose(f);

    /* masked magic: the only format check possible before decryption */
    if (get_u64(buf) != (NANBC_MAGIC2 ^ NANBC_KEY))
        die("%s: not a NaN bytecode file (bad magic) — reassemble with nanasm",
            filename);

    u64 nonce = get_u64(buf + 8);
    ks_init(nonce);

    u64 count = get_u64(buf + 16) ^ ks_next();
    u64 dcount = get_u64(buf + 24) ^ ks_next();
    if (count > MAX_INSTRS || dcount > MAX_INSTRS ||
        (u64)size != 40 + count * 32 + dcount * 8)
        die("%s: corrupt bytecode (bad instruction count)", filename);

    size_t nwords = (size_t)count * 4;
    u64 *plain = xmalloc(nwords * sizeof(u64));
    for (size_t i = 0; i < nwords; i++)
        plain[i] = get_u64(buf + 32 + (size_t)i * 8) ^ ks_next();
    size_t dwords = (size_t)dcount;
    u64 *data = dwords ? xmalloc(dwords * sizeof(u64)) : NULL;
    for (size_t i = 0; i < dwords; i++)
        data[i] = get_u64(buf + 32 + nwords * 8 + (size_t)i * 8) ^ ks_next();

    u64 want = fnv1a(plain, nwords) ^ NANBC_KEY ^ nonce;
    if (get_u64(buf + 32 + nwords * 8 + dwords * 8) != want)
        die("%s: corrupt bytecode (checksum mismatch — tampered or truncated)",
            filename);

    NanProgram p = {0};
    p.data = data;
    p.data_count = dwords;
    for (u64 i = 0; i < count; i++) {
        NanInstr ins;
        ins.op = (u32)plain[i * 4 + 0];
        ins.a  = (i64)plain[i * 4 + 1];
        ins.b  = (i64)plain[i * 4 + 2];
        ins.c  = (i64)plain[i * 4 + 3];
        ins.line = 0;
        if (ins.op > NAN_MAX_OP)
            die("%s: corrupt bytecode (invalid opcode %u)", filename, ins.op);
        nan_program_push(&p, ins);
    }

    free(plain);
    free(buf);
    if (p.items[p.count - 1].op != NAN_OP_HALT)
        die("%s: bytecode does not end with HALT (0) — reassemble with nanasm",
            filename);
    nan_program_validate(&p, filename);
    return p;
}
