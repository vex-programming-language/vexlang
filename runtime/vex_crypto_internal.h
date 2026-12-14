#ifndef VEX_CRYPTO_INTERNAL_H
#define VEX_CRYPTO_INTERNAL_H

#include "vex_runtime.h"
#include "vex_crypto.h"

/**
 * Streaming FIPS 180-4 SHA-256 context.
 */
typedef struct VexSha256Ctx {
    u32 state[8];
    u64 bitCount;
    u8  buf[64];
    u32 bufLen;
} VexSha256Ctx;

/**
 * Streaming FIPS 180-4 SHA-512 context.
 */
typedef struct VexSha512Ctx {
    u64 state[8];
    u64 bitCountLo;
    u64 bitCountHi;
    u8  buf[128];
    u32 bufLen;
} VexSha512Ctx;

/**
 * Radix-2^16 field element modulo 2^255 - 19 for pure-C23 Ed25519.
 */
typedef i64 VexGf[16];

#endif
