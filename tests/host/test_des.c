/*
 * Host unit tests for rfb_des.c (VNC Authentication, issue #14): DES
 * correctness and the encrypt/decrypt key-schedule inverse relationship.
 * No Amiga, no emulator -- pure data structure logic, run via `make test`.
 */
#include <stdio.h>
#include <string.h>

#include "../../src/rfb/rfb_des.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

/* D3DES's own published known-answer test (single-length key/plaintext):
 *   Key    : 0123 4567 89ab cdef
 *   Plain  : 0123 4567 89ab cde7
 *   Cipher : c957 4425 6a5e d31d
 * That vector assumes the *original*, MSB-first bytebit[] ordering --
 * rfb_des.c intentionally uses VNC's LSB-first patch instead (see its
 * header comment), so it can't be fed the vector's key directly. Bit-
 * reversing every byte of that key first makes rfb_des_setkey's
 * LSB-first bit selection land on the exact same pc1 input the
 * original MSB-first code would have selected from the unreversed key
 * -- so encrypting the *same*, unreversed plaintext with the
 * bit-reversed key must reproduce the *same* published cipher. This
 * validates the transcribed tables and desfunc bit manipulation (the
 * hard, error-prone part) against a real published vector, entirely
 * within this project's own code -- not by executing any third-party
 * source. */
static void test_known_answer_vector(void)
{
    static const uint8_t key_bit_reversed[8] = {
        0x80, 0xC4, 0xA2, 0xE6, 0x91, 0xD5, 0xB3, 0xF7,
    };
    static const uint8_t plain[8] = {
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xe7,
    };
    static const uint8_t expect_cipher[8] = {
        0xc9, 0x57, 0x44, 0x25, 0x6a, 0x5e, 0xd3, 0x1d,
    };
    rfb_des_ctx ctx;
    uint8_t cipher[8];

    rfb_des_setkey(&ctx, key_bit_reversed, RFB_DES_ENCRYPT);
    rfb_des_crypt(&ctx, plain, cipher);
    CHECK(memcmp(cipher, expect_cipher, 8) == 0);
}

static void test_encrypt_decrypt_roundtrip(void)
{
    static const uint8_t key[8] = {
        'p', 'a', 's', 's', 'w', 'o', 'r', 'd',
    };
    static const uint8_t plain[8] = {
        0xde, 0xad, 0xbe, 0xef, 0x01, 0x23, 0x45, 0x67,
    };
    rfb_des_ctx enc_ctx, dec_ctx;
    uint8_t cipher[8], recovered[8];

    rfb_des_setkey(&enc_ctx, key, RFB_DES_ENCRYPT);
    rfb_des_crypt(&enc_ctx, plain, cipher);
    CHECK(memcmp(cipher, plain, 8) != 0); /* sanity: it actually changed */

    rfb_des_setkey(&dec_ctx, key, RFB_DES_DECRYPT);
    rfb_des_crypt(&dec_ctx, cipher, recovered);
    CHECK(memcmp(recovered, plain, 8) == 0);
}

/* VNC Authentication only ever uses ENCRYPT mode on both ends (the
 * "response" is the client's encryption of the challenge, and the
 * server verifies by encrypting its own copy and comparing) -- same
 * key, same plaintext, must produce identical ciphertext regardless
 * of how many times a fresh ctx is keyed. */
static void test_same_key_deterministic(void)
{
    static const uint8_t key[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static const uint8_t block[8] = { 8, 7, 6, 5, 4, 3, 2, 1 };
    rfb_des_ctx ctx1, ctx2;
    uint8_t out1[8], out2[8];

    rfb_des_setkey(&ctx1, key, RFB_DES_ENCRYPT);
    rfb_des_crypt(&ctx1, block, out1);
    rfb_des_setkey(&ctx2, key, RFB_DES_ENCRYPT);
    rfb_des_crypt(&ctx2, block, out2);
    CHECK(memcmp(out1, out2, 8) == 0);
}

int main(void)
{
    test_known_answer_vector();
    test_encrypt_decrypt_roundtrip();
    test_same_key_deterministic();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all DES tests passed\n");
    return 0;
}
