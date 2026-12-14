#ifndef VEX_CRYPTO_H
#define VEX_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Computes a FIPS 180-4 SHA-256 digest over data[0..len).
 * @param data input byte buffer
 * @param len  input length in bytes
 * @param out  receives 32-byte digest
 */
void vex_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

/**
 * Computes a FIPS 180-4 SHA-512 digest over data[0..len).
 * @param data input byte buffer
 * @param len  input length in bytes
 * @param out  receives 64-byte digest
 */
void vex_sha512(const uint8_t *data, size_t len, uint8_t out[64]);

/**
 * Overwrites len bytes of sensitive key material in a way that cannot be elided.
 * @param ptr buffer to wipe
 * @param len byte count to wipe
 */
void vex_crypto_wipe(void *ptr, size_t len);

/**
 * Fills out[0..len) with OS CSPRNG random bytes.
 * @param out destination buffer
 * @param len number of random bytes to generate
 * @return true on success
 */
bool vex_crypto_random_bytes(uint8_t *out, size_t len);

/**
 * Derives an RFC 8032 Ed25519 32-byte public key from a 32-byte secret seed.
 * @param seed   32-byte secret seed
 * @param outPub receives 32-byte encoded public key
 */
void vex_ed25519_pubkey_from_seed(const uint8_t seed[32], uint8_t outPub[32]);

/**
 * Generates a fresh Ed25519 keypair using OS CSPRNG entropy.
 * @param outSeed receives 32-byte secret seed
 * @param outPub  receives 32-byte public key
 * @return true on success
 */
bool vex_ed25519_keypair(uint8_t outSeed[32], uint8_t outPub[32]);

/**
 * Computes a deterministic RFC 8032 pure Ed25519 signature.
 * @param msg    message bytes
 * @param msgLen message length in bytes
 * @param seed   32-byte secret seed
 * @param pubKey 32-byte matching public key
 * @param outSig receives 64-byte signature
 */
void vex_ed25519_sign(const uint8_t *msg, size_t msgLen, const uint8_t seed[32],
                      const uint8_t pubKey[32], uint8_t outSig[64]);

/**
 * Verifies an RFC 8032 pure Ed25519 signature with canonical S < L checking.
 * @param msg    message bytes
 * @param msgLen message length in bytes
 * @param pubKey 32-byte signer public key
 * @param sig    64-byte signature
 * @return true if signature is valid
 */
bool vex_ed25519_verify(const uint8_t *msg, size_t msgLen, const uint8_t pubKey[32],
                        const uint8_t sig[64]);

/**
 * Runs official IETF RFC 8032 Section 7.1 test vectors 1, 2, and 3.
 * @return true when all vectors and negative bit-flip checks pass
 */
bool vex_ed25519_self_test(void);

/**
 * Encodes len bytes as lowercase hexadecimal plus a NUL terminator.
 * @param in     source bytes
 * @param len    number of source bytes
 * @param outHex destination buffer of at least (len * 2 + 1) bytes
 */
void vex_hex_encode(const uint8_t *in, size_t len, char *outHex);

/**
 * Decodes an exact-length hexadecimal string into out, ignoring surrounding whitespace.
 * @param hex           input hexadecimal string
 * @param out           destination byte buffer
 * @param expectedBytes expected decoded byte count
 * @return true on valid exact-length hex input
 */
bool vex_hex_decode(const char *hex, uint8_t *out, size_t expectedBytes);

/**
 * Loads a 32-byte key from either a 64-hex-char string or a key file path
 * (accepting either a raw 32-byte file or a 64-hex-char text file).
 * @param spec   hex literal or filesystem path
 * @param outKey receives 32 decoded key bytes
 * @return true on success
 */
bool vex_crypto_load_key32(const char *spec, uint8_t outKey[32]);

/**
 * Detects and parses a trailing 108-byte VXSG Ed25519 signature block.
 * @param data          raw .vexc file buffer
 * @param len           total buffer length in bytes
 * @param outPub        receives 32-byte signer public key (may be nullptr)
 * @param outSig        receives 64-byte signature (may be nullptr)
 * @param outPayloadLen receives payload length excluding trailer (may be nullptr)
 * @return true when a well-formed VXSG Ed25519 trailer is present
 */
bool vex_vexc_has_sig_trailer(const uint8_t *data, size_t len, uint8_t outPub[32],
                              uint8_t outSig[64], size_t *outPayloadLen);

/**
 * Signs a .vexc file with seed (idempotently replacing any existing VXSG trailer).
 * @param inPath  input .vexc path
 * @param outPath output .vexc path (may equal inPath)
 * @param seed    32-byte Ed25519 secret seed
 * @return true on success
 */
bool vex_vexc_sign_file(const char *inPath, const char *outPath, const uint8_t seed[32]);

/**
 * Verifies a .vexc file's VXSG Ed25519 trailer against an optional pinned public key.
 * @param path         input .vexc path
 * @param expectedPub  optional 32-byte pinned public key (nullptr accepts any valid sig)
 * @param outHasSig    receives true if a VXSG trailer was present (may be nullptr)
 * @param outSignerPub receives 32-byte signer public key if signed (may be nullptr)
 * @return true when signed, cryptographically valid, and matching expectedPub if provided
 */
bool vex_vexc_verify_file(const char *path, const uint8_t *expectedPub,
                          bool *outHasSig, uint8_t outSignerPub[32]);

#endif
