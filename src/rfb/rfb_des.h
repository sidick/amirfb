/*
 * rfb_des.h -- single-key DES ECB, for VNC Authentication (RFC 6143
 * SS7.2.2) only. Not a general-purpose crypto library: no chaining
 * modes, no double/triple-length keys (VNC never uses them).
 *
 * Adapted from D3DES (V5.09) by Richard Outerbridge, placed in the
 * public domain by the author 1992-08-25 -- the reference
 * implementation essentially every VNC server/client has used for
 * this exact purpose since the protocol's inception, including the
 * VNC-specific bytebit[] change (Patrik Karlsson, 2003) that gives
 * the classic "bit-reversed password" key schedule. Tables and the
 * core bit-manipulation algorithm (desfunc) are unchanged from that
 * source; this file re-expresses the API as an explicit context
 * struct instead of hidden static globals, and modern fixed-width
 * types instead of unsigned long/short, for this project's style.
 */
#ifndef AMIRFB_RFB_DES_H
#define AMIRFB_RFB_DES_H

#include "rfb_types.h"

#define RFB_DES_ENCRYPT 0
#define RFB_DES_DECRYPT 1

typedef struct rfb_des_ctx {
    uint32_t schedule[32];
} rfb_des_ctx;

/* Expands an 8-byte key into ctx's key schedule for the given
 * direction (RFB_DES_ENCRYPT/RFB_DES_DECRYPT). VNC Authentication
 * only ever uses RFB_DES_ENCRYPT, on both client and server. */
void rfb_des_setkey(rfb_des_ctx *ctx, const uint8_t key[8], int direction);

/* Encrypts/decrypts (per the direction ctx was keyed for) one 8-byte
 * block. in and out may be the same buffer. */
void rfb_des_crypt(const rfb_des_ctx *ctx, const uint8_t in[8], uint8_t out[8]);

#endif /* AMIRFB_RFB_DES_H */
