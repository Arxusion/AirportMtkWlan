// CommonCrypto adapter shared by the host-only SAE and EAPOL tests.
#pragma once

#include <cstddef>
#include <cstdint>
#include <CommonCrypto/CommonHMAC.h>

typedef struct {
    CCHmacContext ctx;
} HMAC_SHA256_CTX;

static void HMAC_SHA256_Init(HMAC_SHA256_CTX *c, const uint8_t *key, size_t len) {
    CCHmacInit(&c->ctx, kCCHmacAlgSHA256, key, len);
}

static void HMAC_SHA256_Update(HMAC_SHA256_CTX *c, const uint8_t *data, size_t len) {
    CCHmacUpdate(&c->ctx, data, len);
}

static void HMAC_SHA256_Final(uint8_t out[32], HMAC_SHA256_CTX *c) {
    CCHmacFinal(&c->ctx, out);
}
