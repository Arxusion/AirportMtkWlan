/*
 * 802.11 GCMP and BIP-GMAC use a 96 bit IV. Keep GHASH state per frame
 * and only pad at AAD/ciphertext boundaries, never at mbuf boundaries.
 */
#ifndef _NET80211_IEEE80211_GCM_H_
#define _NET80211_IEEE80211_GCM_H_

#include <crypto/gmac.h>

struct ieee80211_gcm {
    GHASH_CTX hash;
    uint8_t block[16];
    uint8_t mask[16];
    size_t used;
};

static inline void
ieee80211_gcm_init(struct ieee80211_gcm *g, AES_CTX *aes, const uint8_t iv[12])
{
    uint8_t j0[16] = {};
    memset(g, 0, sizeof(*g));
    AES_Encrypt(aes, j0, g->hash.H);
    memcpy(j0, iv, 12);
    j0[15] = 1;
    AES_Encrypt(aes, j0, g->mask);
}

static inline void
ieee80211_gcm_pad(struct ieee80211_gcm *g)
{
    if (!g->used)
        return;
    memset(g->block + g->used, 0, 16 - g->used);
    ghash_update(&g->hash, g->block, 16);
    g->used = 0;
}

static inline void
ieee80211_gcm_update(struct ieee80211_gcm *g, const uint8_t *p, size_t len)
{
    while (len) {
        size_t n = len < 16 - g->used ? len : 16 - g->used;
        memcpy(g->block + g->used, p, n);
        g->used += n;
        p += n;
        len -= n;
        if (g->used == 16)
            ieee80211_gcm_pad(g);
    }
}

static inline void
ieee80211_gcm_final(struct ieee80211_gcm *g, uint64_t aad, uint64_t data,
    uint8_t tag[16])
{
    ieee80211_gcm_pad(g);
    for (unsigned i = 0; i < 8; ++i) {
        g->block[7 - i] = (aad * 8) >> (8 * i);
        g->block[15 - i] = (data * 8) >> (8 * i);
    }
    ghash_update(&g->hash, g->block, 16);
    for (unsigned i = 0; i < 16; ++i)
        tag[i] = g->hash.S[i] ^ g->mask[i];
    explicit_bzero(g, sizeof(*g));
}

#endif
