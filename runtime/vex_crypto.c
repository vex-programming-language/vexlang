#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "vex_crypto_internal.h"
#include "vex_vexc_format.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

static const u32 s_sha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static const u64 s_sha512K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

static const u64 s_edL[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
};

static const VexGf s_gf0 = { 0 };
static const VexGf s_gf1 = { 1 };
static const VexGf s_edD2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406
};
static const VexGf s_edD = {
    0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203
};
static const VexGf s_edI = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83
};
static const VexGf s_edX = {
    0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169
};
static const VexGf s_edY = {
    0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666
};

static u32 vex_rotr32(u32 x, u32 n)
{
    return (x >> n) | (x << (32u - n));
}

static u64 vex_rotr64(u64 x, u32 n)
{
    return (x >> n) | (x << (64u - n));
}

static i64 vex_asr64(i64 v, u32 sh)
{
    u64 uv = (u64) v;
    if (v < 0) {
        return (i64) (~((~uv) >> sh));
    }
    return (i64) (uv >> sh);
}

static fn vex_sha256_block(VexSha256Ctx *ctx, const u8 blk[64])
{
    u32 w[64];
    for (u32 i = 0u; i < 16u; i++) {
        w[i] = ((u32) blk[i * 4u] << 24u) | ((u32) blk[i * 4u + 1u] << 16u) |
               ((u32) blk[i * 4u + 2u] << 8u) | (u32) blk[i * 4u + 3u];
    }
    for (u32 i = 16u; i < 64u; i++) {
        u32 s0 = vex_rotr32(w[i - 15u], 7u) ^ vex_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        u32 s1 = vex_rotr32(w[i - 2u], 17u) ^ vex_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    u32 a = (*ctx).state[0];
    u32 b = (*ctx).state[1];
    u32 c = (*ctx).state[2];
    u32 d = (*ctx).state[3];
    u32 e = (*ctx).state[4];
    u32 f = (*ctx).state[5];
    u32 g = (*ctx).state[6];
    u32 h = (*ctx).state[7];
    for (u32 i = 0u; i < 64u; i++) {
        u32 S1 = vex_rotr32(e, 6u) ^ vex_rotr32(e, 11u) ^ vex_rotr32(e, 25u);
        u32 ch = (e & f) ^ ((~e) & g);
        u32 t1 = h + S1 + ch + s_sha256K[i] + w[i];
        u32 S0 = vex_rotr32(a, 2u) ^ vex_rotr32(a, 13u) ^ vex_rotr32(a, 22u);
        u32 maj = (a & b) ^ (a & c) ^ (b & c);
        u32 t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    (*ctx).state[0] = (*ctx).state[0] + a;
    (*ctx).state[1] = (*ctx).state[1] + b;
    (*ctx).state[2] = (*ctx).state[2] + c;
    (*ctx).state[3] = (*ctx).state[3] + d;
    (*ctx).state[4] = (*ctx).state[4] + e;
    (*ctx).state[5] = (*ctx).state[5] + f;
    (*ctx).state[6] = (*ctx).state[6] + g;
    (*ctx).state[7] = (*ctx).state[7] + h;
}

fn vex_sha256(const u8 *data, bytes len, u8 out[32])
{
    VexSha256Ctx ctx;
    ctx.state[0] = 0x6a09e667u;
    ctx.state[1] = 0xbb67ae85u;
    ctx.state[2] = 0x3c6ef372u;
    ctx.state[3] = 0xa54ff53au;
    ctx.state[4] = 0x510e527fu;
    ctx.state[5] = 0x9b05688cu;
    ctx.state[6] = 0x1f83d9abu;
    ctx.state[7] = 0x5be0cd19u;
    ctx.bitCount = (u64) len * 8ULL;
    ctx.bufLen = 0u;
    bytes pos = 0u;
    while (pos + 64u <= len) {
        vex_sha256_block(&ctx, data + pos);
        pos = pos + 64u;
    }
    bytes rem = len - pos;
    memset(ctx.buf, 0, sizeof(ctx.buf));
    if (rem > 0u) {
        memcpy(ctx.buf, data + pos, rem);
    }
    ctx.buf[rem] = 0x80u;
    if (rem >= 56u) {
        vex_sha256_block(&ctx, ctx.buf);
        memset(ctx.buf, 0, sizeof(ctx.buf));
    }
    for (u32 i = 0u; i < 8u; i++) {
        ctx.buf[56u + i] = (u8) (ctx.bitCount >> (56u - i * 8u));
    }
    vex_sha256_block(&ctx, ctx.buf);
    for (u32 i = 0u; i < 8u; i++) {
        out[i * 4u] = (u8) (ctx.state[i] >> 24u);
        out[i * 4u + 1u] = (u8) (ctx.state[i] >> 16u);
        out[i * 4u + 2u] = (u8) (ctx.state[i] >> 8u);
        out[i * 4u + 3u] = (u8) ctx.state[i];
    }
}

static fn vex_sha512_block(VexSha512Ctx *ctx, const u8 blk[128])
{
    u64 w[80];
    for (u32 i = 0u; i < 16u; i++) {
        u64 v = 0u;
        for (u32 j = 0u; j < 8u; j++) {
            v = (v << 8u) | (u64) blk[i * 8u + j];
        }
        w[i] = v;
    }
    for (u32 i = 16u; i < 80u; i++) {
        u64 s0 = vex_rotr64(w[i - 15u], 1u) ^ vex_rotr64(w[i - 15u], 8u) ^ (w[i - 15u] >> 7u);
        u64 s1 = vex_rotr64(w[i - 2u], 19u) ^ vex_rotr64(w[i - 2u], 61u) ^ (w[i - 2u] >> 6u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    u64 a = (*ctx).state[0];
    u64 b = (*ctx).state[1];
    u64 c = (*ctx).state[2];
    u64 d = (*ctx).state[3];
    u64 e = (*ctx).state[4];
    u64 f = (*ctx).state[5];
    u64 g = (*ctx).state[6];
    u64 h = (*ctx).state[7];
    for (u32 i = 0u; i < 80u; i++) {
        u64 S1 = vex_rotr64(e, 14u) ^ vex_rotr64(e, 18u) ^ vex_rotr64(e, 41u);
        u64 ch = (e & f) ^ ((~e) & g);
        u64 t1 = h + S1 + ch + s_sha512K[i] + w[i];
        u64 S0 = vex_rotr64(a, 28u) ^ vex_rotr64(a, 34u) ^ vex_rotr64(a, 39u);
        u64 maj = (a & b) ^ (a & c) ^ (b & c);
        u64 t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    (*ctx).state[0] = (*ctx).state[0] + a;
    (*ctx).state[1] = (*ctx).state[1] + b;
    (*ctx).state[2] = (*ctx).state[2] + c;
    (*ctx).state[3] = (*ctx).state[3] + d;
    (*ctx).state[4] = (*ctx).state[4] + e;
    (*ctx).state[5] = (*ctx).state[5] + f;
    (*ctx).state[6] = (*ctx).state[6] + g;
    (*ctx).state[7] = (*ctx).state[7] + h;
}

static fn vex_sha512_init(VexSha512Ctx *ctx)
{
    (*ctx).state[0] = 0x6a09e667f3bcc908ULL;
    (*ctx).state[1] = 0xbb67ae8584caa73bULL;
    (*ctx).state[2] = 0x3c6ef372fe94f82bULL;
    (*ctx).state[3] = 0xa54ff53a5f1d36f1ULL;
    (*ctx).state[4] = 0x510e527fade682d1ULL;
    (*ctx).state[5] = 0x9b05688c2b3e6c1fULL;
    (*ctx).state[6] = 0x1f83d9abfb41bd6bULL;
    (*ctx).state[7] = 0x5be0cd19137e2179ULL;
    (*ctx).bitCountLo = 0u;
    (*ctx).bitCountHi = 0u;
    (*ctx).bufLen = 0u;
}

static fn vex_sha512_update(VexSha512Ctx *ctx, const u8 *data, bytes len)
{
    if (!data || len == 0u) {
        return;
    }
    u64 addLo = (u64) len << 3u;
    u64 addHi = (u64) len >> 61u;
    u64 nextLo = (*ctx).bitCountLo + addLo;
    if (nextLo < (*ctx).bitCountLo) {
        addHi = addHi + 1u;
    }
    (*ctx).bitCountLo = nextLo;
    (*ctx).bitCountHi = (*ctx).bitCountHi + addHi;

    bytes pos = 0u;
    if ((*ctx).bufLen > 0u) {
        bytes need = (bytes) (128u - (*ctx).bufLen);
        if (len < need) {
            memcpy((*ctx).buf + (*ctx).bufLen, data, len);
            (*ctx).bufLen = (*ctx).bufLen + (u32) len;
            return;
        }
        memcpy((*ctx).buf + (*ctx).bufLen, data, need);
        vex_sha512_block(ctx, (*ctx).buf);
        (*ctx).bufLen = 0u;
        pos = need;
    }
    while (pos + 128u <= len) {
        vex_sha512_block(ctx, data + pos);
        pos = pos + 128u;
    }
    bytes rem = len - pos;
    if (rem > 0u) {
        memcpy((*ctx).buf, data + pos, rem);
        (*ctx).bufLen = (u32) rem;
    }
}

static fn vex_sha512_final(VexSha512Ctx *ctx, u8 out[64])
{
    u32 rem = (*ctx).bufLen;
    (*ctx).buf[rem] = 0x80u;
    rem = rem + 1u;
    if (rem > 112u) {
        if (rem < 128u) {
            memset((*ctx).buf + rem, 0, (bytes) (128u - rem));
        }
        vex_sha512_block(ctx, (*ctx).buf);
        memset((*ctx).buf, 0, 112u);
    } else if (rem < 112u) {
        memset((*ctx).buf + rem, 0, (bytes) (112u - rem));
    }
    for (u32 i = 0u; i < 8u; i++) {
        (*ctx).buf[112u + i] = (u8) ((*ctx).bitCountHi >> (56u - i * 8u));
        (*ctx).buf[120u + i] = (u8) ((*ctx).bitCountLo >> (56u - i * 8u));
    }
    vex_sha512_block(ctx, (*ctx).buf);
    for (u32 i = 0u; i < 8u; i++) {
        for (u32 j = 0u; j < 8u; j++) {
            out[i * 8u + j] = (u8) ((*ctx).state[i] >> (56u - j * 8u));
        }
    }
}

fn vex_sha512(const u8 *data, bytes len, u8 out[64])
{
    VexSha512Ctx ctx;
    vex_sha512_init(&ctx);
    vex_sha512_update(&ctx, data, len);
    vex_sha512_final(&ctx, out);
}

fn vex_crypto_wipe(void *ptr, bytes len)
{
    vex_secure_wipe_mem(ptr, len);
}

bool vex_crypto_random_bytes(u8 *out, bytes len)
{
    if (!out || len == 0u) {
        return len == 0u;
    }
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    arc4random_buf(out, len);
    return true;
#elif !defined(_WIN32)
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) {
        return false;
    }
    bytes pos = 0u;
    while (pos < len) {
        ssize_t n = read(fd, out + pos, len - pos);
        if (n <= 0) {
            close(fd);
            return false;
        }
        pos = pos + (bytes) n;
    }
    close(fd);
    return true;
#else
    return false;
#endif
}

static bool vex_ct_eq(const u8 *a, const u8 *b, bytes n)
{
    u8 diff = 0u;
    for (bytes i = 0u; i < n; i++) {
        diff = (u8) (diff | (u8) (a[i] ^ b[i]));
    }
    return diff == 0u;
}

static fn vex_gf_set(VexGf o, const VexGf a)
{
    for (u32 i = 0u; i < 16u; i++) {
        o[i] = a[i];
    }
}

static fn vex_gf_cswap(VexGf p, VexGf q, i32 b)
{
    i64 mask = ~(i64) ((u64) b - 1ULL);
    for (u32 i = 0u; i < 16u; i++) {
        i64 t = mask & (p[i] ^ q[i]);
        p[i] = p[i] ^ t;
        q[i] = q[i] ^ t;
    }
}

static fn vex_gf_car(VexGf o)
{
    for (u32 i = 0u; i < 16u; i++) {
        o[i] = o[i] + (1LL << 16u);
        i64 c = vex_asr64(o[i], 16u);
        u32 nxt = (i + 1u) & 15u;
        o[nxt] = o[nxt] + c - 1LL + (i == 15u ? 37LL * (c - 1LL) : 0LL);
        o[i] = o[i] - (i64) ((u64) c << 16u);
    }
}

static fn vex_gf_add(VexGf o, const VexGf a, const VexGf b)
{
    for (u32 i = 0u; i < 16u; i++) {
        o[i] = a[i] + b[i];
    }
}

static fn vex_gf_sub(VexGf o, const VexGf a, const VexGf b)
{
    for (u32 i = 0u; i < 16u; i++) {
        o[i] = a[i] - b[i];
    }
}

static fn vex_gf_mul(VexGf o, const VexGf a, const VexGf b)
{
    i64 t[31];
    for (u32 i = 0u; i < 31u; i++) {
        t[i] = 0;
    }
    for (u32 i = 0u; i < 16u; i++) {
        for (u32 j = 0u; j < 16u; j++) {
            t[i + j] = t[i + j] + a[i] * b[j];
        }
    }
    for (u32 i = 0u; i < 15u; i++) {
        t[i] = t[i] + 38LL * t[i + 16u];
    }
    for (u32 i = 0u; i < 16u; i++) {
        o[i] = t[i];
    }
    vex_gf_car(o);
    vex_gf_car(o);
}

static fn vex_gf_sqr(VexGf o, const VexGf a)
{
    vex_gf_mul(o, a, a);
}

static fn vex_gf_inv(VexGf o, const VexGf i)
{
    VexGf c;
    vex_gf_set(c, i);
    for (i32 a = 253; a >= 0; a--) {
        vex_gf_sqr(c, c);
        if (a != 2 && a != 4) {
            vex_gf_mul(c, c, i);
        }
    }
    vex_gf_set(o, c);
}

static fn vex_gf_pow2523(VexGf o, const VexGf i)
{
    VexGf c;
    vex_gf_set(c, i);
    for (i32 a = 250; a >= 0; a--) {
        vex_gf_sqr(c, c);
        if (a != 1) {
            vex_gf_mul(c, c, i);
        }
    }
    vex_gf_set(o, c);
}

static fn vex_gf_unpack(VexGf o, const u8 n[32])
{
    for (u32 i = 0u; i < 16u; i++) {
        o[i] = (i64) n[2u * i] + ((i64) n[2u * i + 1u] << 8u);
    }
    o[15] = o[15] & 0x7fff;
}

static fn vex_gf_pack(u8 o[32], const VexGf n)
{
    VexGf t;
    VexGf m;
    vex_gf_set(t, n);
    vex_gf_car(t);
    vex_gf_car(t);
    vex_gf_car(t);
    for (u32 j = 0u; j < 2u; j++) {
        m[0] = t[0] - 0xffed;
        for (u32 i = 1u; i < 15u; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1u] >> 16u) & 1);
            m[i - 1u] = m[i - 1u] & 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16u) & 1);
        i32 b = (i32) ((m[15] >> 16u) & 1);
        m[14] = m[14] & 0xffff;
        vex_gf_cswap(t, m, 1 - b);
    }
    for (u32 i = 0u; i < 16u; i++) {
        o[2u * i] = (u8) (t[i] & 0xff);
        o[2u * i + 1u] = (u8) (t[i] >> 8u);
    }
}

static u8 vex_gf_par(const VexGf a)
{
    u8 d[32];
    vex_gf_pack(d, a);
    return (u8) (d[0] & 1u);
}

static bool vex_gf_neq(const VexGf a, const VexGf b)
{
    u8 c[32];
    u8 d[32];
    vex_gf_pack(c, a);
    vex_gf_pack(d, b);
    return !vex_ct_eq(c, d, 32u);
}

static fn vex_ed_add(VexGf p[4], VexGf q[4])
{
    VexGf a;
    VexGf b;
    VexGf c;
    VexGf d;
    VexGf t;
    VexGf e;
    VexGf f;
    VexGf g;
    VexGf h;

    vex_gf_sub(a, p[1], p[0]);
    vex_gf_sub(t, q[1], q[0]);
    vex_gf_mul(a, a, t);
    vex_gf_add(b, p[0], p[1]);
    vex_gf_add(t, q[0], q[1]);
    vex_gf_mul(b, b, t);
    vex_gf_mul(c, p[3], q[3]);
    vex_gf_mul(c, c, s_edD2);
    vex_gf_mul(d, p[2], q[2]);
    vex_gf_add(d, d, d);
    vex_gf_sub(e, b, a);
    vex_gf_sub(f, d, c);
    vex_gf_add(g, d, c);
    vex_gf_add(h, b, a);

    vex_gf_mul(p[0], e, f);
    vex_gf_mul(p[1], h, g);
    vex_gf_mul(p[2], g, f);
    vex_gf_mul(p[3], e, h);
}

static fn vex_ed_cswap(VexGf p[4], VexGf q[4], i32 b)
{
    for (u32 i = 0u; i < 4u; i++) {
        vex_gf_cswap(p[i], q[i], b);
    }
}

static fn vex_ed_scalarmult(VexGf p[4], VexGf q[4], const u8 s[32])
{
    vex_gf_set(p[0], s_gf0);
    vex_gf_set(p[1], s_gf1);
    vex_gf_set(p[2], s_gf1);
    vex_gf_set(p[3], s_gf0);
    for (i32 i = 255; i >= 0; i--) {
        i32 b = (i32) ((s[(u32) i >> 3u] >> ((u32) i & 7u)) & 1u);
        vex_ed_cswap(p, q, b);
        vex_ed_add(q, p);
        vex_ed_add(p, p);
        vex_ed_cswap(p, q, b);
    }
}

static fn vex_ed_scalarbase(VexGf p[4], const u8 s[32])
{
    VexGf q[4];
    vex_gf_set(q[0], s_edX);
    vex_gf_set(q[1], s_edY);
    vex_gf_set(q[2], s_gf1);
    vex_gf_mul(q[3], s_edX, s_edY);
    vex_ed_scalarmult(p, q, s);
}

static fn vex_ed_pack(u8 r[32], VexGf p[4])
{
    VexGf tx;
    VexGf ty;
    VexGf zi;
    vex_gf_inv(zi, p[2]);
    vex_gf_mul(tx, p[0], zi);
    vex_gf_mul(ty, p[1], zi);
    vex_gf_pack(r, ty);
    r[31] = (u8) (r[31] ^ (u8) (vex_gf_par(tx) << 7u));
}

static bool vex_ed_unpackneg(VexGf r[4], const u8 p[32])
{
    VexGf t;
    VexGf chk;
    VexGf num;
    VexGf den;
    VexGf den2;
    VexGf den4;
    VexGf den6;

    vex_gf_set(r[2], s_gf1);
    vex_gf_unpack(r[1], p);
    vex_gf_sqr(num, r[1]);
    vex_gf_mul(den, num, s_edD);
    vex_gf_sub(num, num, r[2]);
    vex_gf_add(den, r[2], den);

    vex_gf_sqr(den2, den);
    vex_gf_sqr(den4, den2);
    vex_gf_mul(den6, den4, den2);
    vex_gf_mul(t, den6, num);
    vex_gf_mul(t, t, den);

    vex_gf_pow2523(t, t);
    vex_gf_mul(t, t, num);
    vex_gf_mul(t, t, den);
    vex_gf_mul(t, t, den);
    vex_gf_mul(r[0], t, den);

    vex_gf_sqr(chk, r[0]);
    vex_gf_mul(chk, chk, den);
    if (vex_gf_neq(chk, num)) {
        vex_gf_mul(r[0], r[0], s_edI);
    }
    vex_gf_sqr(chk, r[0]);
    vex_gf_mul(chk, chk, den);
    if (vex_gf_neq(chk, num)) {
        return false;
    }
    if (vex_gf_par(r[0]) == (u8) (p[31] >> 7u)) {
        vex_gf_sub(r[0], s_gf0, r[0]);
    }
    vex_gf_mul(r[3], r[0], r[1]);
    return true;
}

static fn vex_ed_modL(u8 r[32], u64 x[64])
{
    for (i32 i = 63; i >= 32; i--) {
        i64 carry = 0;
        u32 iu = (u32) i;
        u32 j;
        for (j = iu - 32u; j < iu - 12u; j++) {
            i64 cur = (i64) x[j] + carry - 16LL * (i64) x[iu] * (i64) s_edL[j - (iu - 32u)];
            carry = vex_asr64(cur + 128LL, 8u);
            x[j] = (u64) (cur - (i64) ((u64) carry << 8u));
        }
        x[j] = (u64) ((i64) x[j] + carry);
        x[iu] = 0u;
    }
    i64 carry = 0;
    for (u32 j = 0u; j < 32u; j++) {
        i64 cur = (i64) x[j] + carry - (vex_asr64((i64) x[31], 4u) * (i64) s_edL[j]);
        carry = vex_asr64(cur, 8u);
        x[j] = (u64) (cur & 255LL);
    }
    for (u32 j = 0u; j < 32u; j++) {
        x[j] = (u64) ((i64) x[j] - carry * (i64) s_edL[j]);
    }
    for (u32 i = 0u; i < 32u; i++) {
        x[i + 1u] = x[i + 1u] + (u64) vex_asr64((i64) x[i], 8u);
        r[i] = (u8) (x[i] & 255u);
    }
}

static fn vex_ed_reduce(u8 r[64])
{
    u64 x[64];
    for (u32 i = 0u; i < 64u; i++) {
        x[i] = (u64) r[i];
    }
    for (u32 i = 0u; i < 64u; i++) {
        r[i] = 0u;
    }
    vex_ed_modL(r, x);
}

static bool vex_ed_scalar_is_canonical(const u8 s[32])
{
    for (i32 i = 31; i >= 0; i--) {
        if (s[i] < (u8) s_edL[i]) {
            return true;
        }
        if (s[i] > (u8) s_edL[i]) {
            return false;
        }
    }
    return false;
}

fn vex_ed25519_pubkey_from_seed(const u8 seed[32], u8 outPub[32])
{
    u8 d[64];
    VexGf p[4];
    vex_sha512(seed, 32u, d);
    d[0] = (u8) (d[0] & 248u);
    d[31] = (u8) (d[31] & 127u);
    d[31] = (u8) (d[31] | 64u);
    vex_ed_scalarbase(p, d);
    vex_ed_pack(outPub, p);
    vex_secure_wipe_mem(d, sizeof(d));
}

bool vex_ed25519_keypair(u8 outSeed[32], u8 outPub[32])
{
    if (!vex_crypto_random_bytes(outSeed, 32u)) {
        return false;
    }
    vex_ed25519_pubkey_from_seed(outSeed, outPub);
    return true;
}

fn vex_ed25519_sign(const u8 *msg, bytes msgLen, const u8 seed[32],
                    const u8 pubKey[32], u8 outSig[64])
{
    u8 d[64];
    u8 r[64];
    u8 h[64];
    u64 x[64];
    VexGf p[4];
    VexSha512Ctx sc;

    vex_sha512(seed, 32u, d);
    d[0] = (u8) (d[0] & 248u);
    d[31] = (u8) (d[31] & 127u);
    d[31] = (u8) (d[31] | 64u);

    vex_sha512_init(&sc);
    vex_sha512_update(&sc, d + 32u, 32u);
    vex_sha512_update(&sc, msg, msgLen);
    vex_sha512_final(&sc, r);
    vex_ed_reduce(r);

    vex_ed_scalarbase(p, r);
    vex_ed_pack(outSig, p);

    vex_sha512_init(&sc);
    vex_sha512_update(&sc, outSig, 32u);
    vex_sha512_update(&sc, pubKey, 32u);
    vex_sha512_update(&sc, msg, msgLen);
    vex_sha512_final(&sc, h);
    vex_ed_reduce(h);

    for (u32 i = 0u; i < 64u; i++) {
        x[i] = 0u;
    }
    for (u32 i = 0u; i < 32u; i++) {
        x[i] = (u64) r[i];
    }
    for (u32 i = 0u; i < 32u; i++) {
        for (u32 j = 0u; j < 32u; j++) {
            x[i + j] = x[i + j] + (u64) h[i] * (u64) d[j];
        }
    }
    vex_ed_modL(outSig + 32u, x);

    vex_secure_wipe_mem(d, sizeof(d));
    vex_secure_wipe_mem(r, sizeof(r));
    vex_secure_wipe_mem(x, sizeof(x));
}

bool vex_ed25519_verify(const u8 *msg, bytes msgLen, const u8 pubKey[32],
                        const u8 sig[64])
{
    u8 h[64];
    u8 t[32];
    VexGf p[4];
    VexGf q[4];
    VexSha512Ctx sc;

    if (!pubKey || !sig || (msgLen > 0u && !msg)) {
        return false;
    }
    if (!vex_ed_scalar_is_canonical(sig + 32u)) {
        return false;
    }
    if (!vex_ed_unpackneg(q, pubKey)) {
        return false;
    }

    vex_sha512_init(&sc);
    vex_sha512_update(&sc, sig, 32u);
    vex_sha512_update(&sc, pubKey, 32u);
    vex_sha512_update(&sc, msg, msgLen);
    vex_sha512_final(&sc, h);
    vex_ed_reduce(h);

    vex_ed_scalarmult(p, q, h);
    vex_ed_scalarbase(q, sig + 32u);
    vex_ed_add(p, q);
    vex_ed_pack(t, p);

    return vex_ct_eq(sig, t, 32u);
}

static i32 vex_hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return (i32) (c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (i32) (10 + (c - 'a'));
    }
    if (c >= 'A' && c <= 'F') {
        return (i32) (10 + (c - 'A'));
    }
    return -1;
}

fn vex_hex_encode(const u8 *in, bytes len, char *outHex)
{
    static const char kHex[17] = "0123456789abcdef";
    for (bytes i = 0u; i < len; i++) {
        outHex[i * 2u] = kHex[(in[i] >> 4u) & 0x0fu];
        outHex[i * 2u + 1u] = kHex[in[i] & 0x0fu];
    }
    outHex[len * 2u] = '\0';
}

bool vex_hex_decode(const char *hex, u8 *out, bytes expectedBytes)
{
    if (!hex || !out) {
        return false;
    }
    bytes len = strlen(hex);
    bytes start = 0u;
    while (start < len && (hex[start] == ' ' || hex[start] == '\t' ||
                           hex[start] == '\r' || hex[start] == '\n')) {
        start = start + 1u;
    }
    while (len > start && (hex[len - 1u] == ' ' || hex[len - 1u] == '\t' ||
                           hex[len - 1u] == '\r' || hex[len - 1u] == '\n')) {
        len = len - 1u;
    }
    if ((len - start) != expectedBytes * 2u) {
        return false;
    }
    for (bytes i = 0u; i < expectedBytes; i++) {
        i32 hi = vex_hex_nibble(hex[start + i * 2u]);
        i32 lo = vex_hex_nibble(hex[start + i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (u8) ((hi << 4) | lo);
    }
    return true;
}

bool vex_ed25519_self_test(void)
{
    static const char * kSeeds[3] = {
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
        "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
        "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7"
    };
    static const char * kPubs[3] = {
        "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
        "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
        "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025"
    };
    static const char * kSigs[3] = {
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
        "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
        "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
        "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"
    };
    static const u8 kMsg1[1] = { 0x72u };
    static const u8 kMsg2[2] = { 0xafu, 0x82u };
    const u8 *msgs[3] = { nullptr, kMsg1, kMsg2 };
    bytes msgLens[3] = { 0u, 1u, 2u };

    for (u32 i = 0u; i < 3u; i++) {
        u8 seed[32];
        u8 expPub[32];
        u8 expSig[64];
        u8 gotPub[32];
        u8 gotSig[64];
        if (!vex_hex_decode(kSeeds[i], seed, 32u) ||
            !vex_hex_decode(kPubs[i], expPub, 32u) ||
            !vex_hex_decode(kSigs[i], expSig, 64u)) {
            return false;
        }
        vex_ed25519_pubkey_from_seed(seed, gotPub);
        if (!vex_ct_eq(gotPub, expPub, 32u)) {
            return false;
        }
        vex_ed25519_sign(msgs[i], msgLens[i], seed, gotPub, gotSig);
        if (!vex_ct_eq(gotSig, expSig, 64u)) {
            return false;
        }
        if (!vex_ed25519_verify(msgs[i], msgLens[i], gotPub, gotSig)) {
            return false;
        }
        gotSig[0] = (u8) (gotSig[0] ^ 1u);
        if (vex_ed25519_verify(msgs[i], msgLens[i], gotPub, gotSig)) {
            return false;
        }
    }
    return true;
}

bool vex_crypto_load_key32(const char * spec, u8 outKey[32])
{
    if (!spec || spec[0] == '\0' || !outKey) {
        return false;
    }
    if (vex_hex_decode(spec, outKey, 32u)) {
        return true;
    }
    FILE *fp = fopen(spec, "rb");
    if (!fp) {
        return false;
    }
    u8 buf[256];
    bytes n = fread(buf, 1u, sizeof(buf) - 1u, fp);
    fclose(fp);
    buf[n] = '\0';
    if (n == 32u) {
        memcpy(outKey, buf, 32u);
        vex_secure_wipe_mem(buf, sizeof(buf));
        return true;
    }
    bool ok = vex_hex_decode((const char *) buf, outKey, 32u);
    vex_secure_wipe_mem(buf, sizeof(buf));
    return ok;
}

bool vex_vexc_has_sig_trailer(const u8 *data, bytes len, u8 outPub[32],
                              u8 outSig[64], bytes *outPayloadLen)
{
    if (!data || len < VEX_SIG_TRAILER_BYTES) {
        return false;
    }
    const u8 *tr = data + (len - VEX_SIG_TRAILER_BYTES);
    if (tr[0] != (u8) VEX_SIG_MAGIC_0 || tr[1] != (u8) VEX_SIG_MAGIC_1 ||
        tr[2] != (u8) VEX_SIG_MAGIC_2 || tr[3] != (u8) VEX_SIG_MAGIC_3) {
        return false;
    }
    if (tr[104] != (u8) VEX_SIG_MAGIC_0 || tr[105] != (u8) VEX_SIG_MAGIC_1 ||
        tr[106] != (u8) VEX_SIG_MAGIC_2 || tr[107] != (u8) VEX_SIG_MAGIC_3) {
        return false;
    }
    if (tr[4] != (u8) VEX_SIG_ALG_ED25519) {
        return false;
    }
    if (outPub) {
        memcpy(outPub, tr + 8u, 32u);
    }
    if (outSig) {
        memcpy(outSig, tr + 40u, 64u);
    }
    if (outPayloadLen) {
        *outPayloadLen = len - VEX_SIG_TRAILER_BYTES;
    }
    return true;
}

static u8 *vex_crypto_read_file(const char * path, bytes *outLen)
{
    *outLen = 0u;
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return nullptr;
    }
    (discard) fseek(fp, 0, SEEK_END);
    long szRaw = ftell(fp);
    (discard) fseek(fp, 0, SEEK_SET);
    if (szRaw <= 0) {
        fclose(fp);
        return nullptr;
    }
    bytes sz = (bytes) szRaw;
    u8 *buf = (u8 *) malloc(sz);
    if (!buf) {
        fclose(fp);
        return nullptr;
    }
    bytes got = fread(buf, 1u, sz, fp);
    fclose(fp);
    if (got != sz) {
        free(buf);
        return nullptr;
    }
    *outLen = sz;
    return buf;
}

bool vex_vexc_sign_file(const char * inPath, const char * outPath, const u8 seed[32])
{
    if (!inPath || !outPath || !seed) {
        return false;
    }
    bytes totalLen = 0u;
    u8 *buf = vex_crypto_read_file(inPath, &totalLen);
    if (!buf) {
        return false;
    }
    bytes payloadLen = totalLen;
    bytes stripped = 0u;
    if (vex_vexc_has_sig_trailer(buf, totalLen, nullptr, nullptr, &stripped)) {
        payloadLen = stripped;
    }
    if (payloadLen < 36u ||
        buf[0] != (u8) VEX_COMP_MAGIC_0 || buf[1] != (u8) VEX_COMP_MAGIC_1 ||
        buf[2] != (u8) VEX_COMP_MAGIC_2 || buf[3] != (u8) VEX_COMP_MAGIC_3) {
        free(buf);
        return false;
    }

    u8 trailer[VEX_SIG_TRAILER_BYTES];
    memset(trailer, 0, sizeof(trailer));
    trailer[0] = (u8) VEX_SIG_MAGIC_0;
    trailer[1] = (u8) VEX_SIG_MAGIC_1;
    trailer[2] = (u8) VEX_SIG_MAGIC_2;
    trailer[3] = (u8) VEX_SIG_MAGIC_3;
    trailer[4] = (u8) VEX_SIG_ALG_ED25519;
    vex_ed25519_pubkey_from_seed(seed, trailer + 8u);
    vex_ed25519_sign(buf, payloadLen, seed, trailer + 8u, trailer + 40u);
    trailer[104] = (u8) VEX_SIG_MAGIC_0;
    trailer[105] = (u8) VEX_SIG_MAGIC_1;
    trailer[106] = (u8) VEX_SIG_MAGIC_2;
    trailer[107] = (u8) VEX_SIG_MAGIC_3;

    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        free(buf);
        return false;
    }
    bool ok = (fwrite(buf, 1u, payloadLen, fp) == payloadLen) &&
              (fwrite(trailer, 1u, sizeof(trailer), fp) == sizeof(trailer));
    fclose(fp);
    free(buf);
    return ok;
}

bool vex_vexc_verify_file(const char * path, const u8 *expectedPub,
                          bool *outHasSig, u8 outSignerPub[32])
{
    if (outHasSig) {
        *outHasSig = false;
    }
    if (outSignerPub) {
        memset(outSignerPub, 0, 32u);
    }
    if (!path) {
        return false;
    }
    bytes totalLen = 0u;
    u8 *buf = vex_crypto_read_file(path, &totalLen);
    if (!buf) {
        return false;
    }
    u8 pub[32];
    u8 sig[64];
    bytes payloadLen = 0u;
    if (!vex_vexc_has_sig_trailer(buf, totalLen, pub, sig, &payloadLen)) {
        free(buf);
        return false;
    }
    if (outHasSig) {
        *outHasSig = true;
    }
    if (outSignerPub) {
        memcpy(outSignerPub, pub, 32u);
    }
    bool ok = vex_ed25519_verify(buf, payloadLen, pub, sig);
    free(buf);
    if (!ok) {
        return false;
    }
    if (expectedPub && !vex_ct_eq(pub, expectedPub, 32u)) {
        return false;
    }
    return true;
}
