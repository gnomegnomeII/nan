/* emit.h - the .nanb bytecode format.
 *
 * NOT human readable, on purpose. every field incl the magic is xored
 * with a keystream derived from a per-file nonce and a secret key
 * constant baked into both nanasm (encrypts) and nanvm (decrypts).
 * hexdump it and you get pure noise. a checksum (also masked) catches
 * tampering, so dont even try that shit.
 *
 *   u64 hdr   = MAGIC2 ^ KEY              no plaintext magic
 *   u64 nonce = per-file random seed      (the only clear field)
 *   u64 cx    = count  ^ ks[0]
 *   n*4 words = op,a,b,c ^ ks[1+i]
 *   u64 sum   = fnv1a(plaintext words) ^ KEY ^ nonce
 *
 *   keystream: xorshift64* seeded with (nonce ^ KEY)
 *
 * its obfuscation, not crypto — the key ships with the toolchain, so
 * dont get any fucking ideas ;)
 */
#ifndef NAN_EMIT_H
#define NAN_EMIT_H

#include "common.h"

#define NANBC_VERSION 3u   /* v3: + $$write data segment after the code */
#define NANBC_MAGIC2 0x4E414E32ull   /* "NAN2" */
#define NANBC_KEY    0x4E614E424E614E42ull

void       nan_emit_binary(const NanProgram *p, const char *path);
NanProgram nan_load_binary(const char *path, const char *filename);

/* flat unencrypted RAM image: exactly the words the CPU fetches from
 * word 0 (plus a sentinel HALT). loadable with nanvm --raw */
void       nan_emit_raw(const NanProgram *p, const char *path);

#endif /* NAN_EMIT_H */
