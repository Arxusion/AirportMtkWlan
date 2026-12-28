/*
 * WPA3-Personal SAE-PK station support. All inputs are length-delimited.
 * This handles only the public key and signature formats used by SAE-PK,
 * not general certificates, arbitrary DER, or private keys.
 */
#ifndef MTK_IEEE80211_SAE_PK_H
#define MTK_IEEE80211_SAE_PK_H

#include <crypto/aes.h>
#include <crypto/cmac.h>

namespace {
namespace sae_pk {
using namespace sae_crypto;

/* WPA3 SAE-PK PasswordBase and its dihedral-group check character. */
static int symbol(uint8_t c)
{
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '2' && c <= '7') return c - '2' + 26;
    return -1;
}

static bool password(const uint8_t *p, size_t n)
{
    static const uint8_t perm[] = {
        7, 2, 1, 30, 16, 20, 27, 11, 31, 6, 8, 13, 29, 5, 10, 21,
        22, 3, 24, 0, 23, 25, 12, 9, 28, 14, 4, 15, 17, 18, 19, 26
    };
    if (n < 14 || n % 5 != 4 || symbol(p[n - 1]) < 0)
        return false;
    unsigned check = 0, position = 1;
    for (size_t i = n - 1; i-- > 0;) {
        if (i % 5 == 4) {
            if (p[i] != '-') return false;
            continue;
        }
        int value = symbol(p[i]);
        if (value < 0 || (i % 5 == 0 && ((value ^ symbol(p[0])) & 16)))
            return false;
        for (unsigned j = 0; j < position; ++j) value = perm[value];
        ++position;
        check = ((check ^ value) & 16) | ((check + ((check & 16) ? -value : value)) & 15);
    }
    if (check < 16) check = (16 - check) & 15;
    return check == unsigned(symbol(p[n - 1]));
}

static bool fingerprint(const uint8_t *pw, size_t len, const uint8_t *hash, size_t hashLen)
{
    if (!password(pw, len)) return false;
    const unsigned zeros = (symbol(pw[0]) & 16) ? 3 : 5;
    const size_t bits = 8 * zeros + 19 * ((len + 1) / 5) - 5;
    if (bits > hashLen * 8) return false;
    unsigned mismatch = 0;
    for (unsigned i = 0; i < zeros; ++i) mismatch |= hash[i];
    size_t bit = 8 * zeros;
    for (size_t i = 0; i + 1 < len; ++i) {
        if (i % 5 == 4) continue;
        const int value = symbol(pw[i]);
        for (int j = i % 5 ? 4 : 3; j >= 0; --j, ++bit)
            mismatch |= ((value >> j) ^ (hash[bit / 8] >> (7 - (bit & 7)))) & 1;
    }
    return bit == bits && !mismatch;
}

/* RFC 5297 AES-SIV, specialized to a 16-byte Modifier and no associated data.
 * The S2V and CTR keys each occupy half of KEK. */
static __attribute__((noinline)) bool open_modifier(const uint8_t *key, size_t n,
    const uint8_t *sealed, uint8_t *m)
{
    if (n != 32 && n != 48 && n != 64) return false;
    struct {
        AES_CMAC_CTX mac;
        uint8_t tag[16], block[16];
    } tmp = {};
    n /= 2;
    memcpy(tmp.block, sealed, 16);
    tmp.block[8] &= 0x7f;
    tmp.block[12] &= 0x7f;
    bool ok = !AES_Setkey(&tmp.mac.aesctx, key + n, n);
    if (ok) {
        AES_Encrypt(&tmp.mac.aesctx, tmp.block, tmp.block);
        for (unsigned i = 0; i < 16; ++i) m[i] = sealed[16 + i] ^ tmp.block[i];
        ok = !AES_Setkey(&tmp.mac.aesctx, key, n);
    }
    if (ok) {
        AES_CMAC_Init(&tmp.mac);
        AES_CMAC_Update(&tmp.mac, tmp.tag, 16);
        AES_CMAC_Final(tmp.tag, &tmp.mac);
        /* S2V with a single complete final block uses xorend directly. */
        for (unsigned i = 0; i < 16; ++i) tmp.block[i] = m[i] ^ tmp.tag[i];
        AES_CMAC_Init(&tmp.mac);
        AES_CMAC_Update(&tmp.mac, tmp.block, 16);
        AES_CMAC_Final(tmp.tag, &tmp.mac);
        ok = !timingsafe_bcmp(tmp.tag, sealed, 16);
    }
    explicit_bzero(&tmp, sizeof(tmp));
    if (!ok) explicit_bzero(m, 16);
    return ok;
}

/* A FILS Public Key or Key Confirmation IE holds at most 254 octets.
 * DER long-form lengths thus need at most one length octet. */
struct Der {
    const uint8_t *p;
    size_t n;

    bool read(unsigned tag, Der &item) {
        if (n < 2 || *p != tag) return false;
        size_t size = p[1], h = 2;
        if (size >= 128) {
            if (size != 129 || n < 3 || p[2] < 128) return false;
            size = p[2];
            h = 3;
        }
        if (size > n - h) return false;
        item = {p + h, size};
        n -= h + size;
        p += h + size;
        return true;
    }
    template <size_t N> bool equals(const uint8_t (&v)[N]) const {
        return n == N && !memcmp(p, v, N);
    }
    bool scalar(const Curve &c, Integer &s) {
        Der x;
        if (!read(2, x) || !x.n || (x.p[0] & 128)) return false;
        if (!x.p[0]) {
            if (x.n == 1 || !(x.p[1] & 128)) return false;
            ++x.p;
            --x.n;
        }
        return x.n <= c.n && br_i31_decode_mod(s.v, x.p, x.n, c.order.v) &&
            !br_i31_iszero(s.v);
    }
};

static bool public_key(Der spki, Curve &c, uint8_t out[133])
{
    static const uint8_t ec[] = {42, 134, 72, 206, 61, 2, 1};
    static const uint8_t p256[] = {42, 134, 72, 206, 61, 3, 1, 7};
    static const uint8_t p384[] = {43, 129, 4, 0, 34};
    static const uint8_t p521[] = {43, 129, 4, 0, 35};
    Der seq, alg, type, curve, bits;
    if (!spki.read(48, seq) || spki.n || !seq.read(48, alg) ||
        !alg.read(6, type) || !type.equals(ec) || !alg.read(6, curve) || alg.n ||
        !seq.read(3, bits) || seq.n || bits.n < 2 || bits.p[0] ||
        !c.init(curve.equals(p256) ? 19 : curve.equals(p384) ? 20 : curve.equals(p521) ? 21 : 0))
        return false;
    if (bits.p[1] == 4 && bits.n == 2 + 2 * c.n) {
        /* api_muladd also checks uncompressed points for range and curve membership. */
        memcpy(out, bits.p + 1, 1 + 2 * c.n);
        return true;
    }
    Integer x = {}, y = {};
    if ((bits.p[1] & 0xfe) != 2 || bits.n != 2 + c.n ||
        !br_i31_decode_mod(x.v, bits.p + 2, c.n, c.params->p) || !c.root(c.rhs(x), y))
        return false;
    c.encode(x, y, bits.p[1] & 1, out);
    return true;
}

struct VerifyWork {
    Curve curve;
    Hash hash;
    uint8_t point[133], modifier[16], digest[64], x[66], y[66];
    Integer r, s, a, b, t;
};

/* ECDSA verification adapted from BearSSL 0.6 ecdsa_i31_vrfy_raw.c
 * (Thomas Pornin, MIT, see crypto/sae_i31.h). The mandated hashes are
 * SHA-256, SHA-384 and SHA-512 respectively, never wider than the order. */
static bool verify_signature(VerifyWork &work, Der signature)
{
    Der seq;
    const Curve &c = work.curve;
    uint8_t *point = work.point, *x = work.x, *y = work.y;
    const size_t digestLen = work.hash.size;
    Integer &r = work.r, &s = work.s, &a = work.a, &b = work.b, &t = work.t;
    if (digestLen * 8 > c.bits || !signature.read(48, seq) || signature.n ||
        !seq.scalar(c, r) || !seq.scalar(c, s) || seq.n)
        return false;
    const auto *q = c.order.v;
    const uint32_t q0i = br_i31_ninv31(q[1]);
    br_i31_encode(x, c.n, q);
    x[c.n - 1] -= 2;
    br_i31_from_monty(s.v, q, q0i);
    br_i31_modpow(s.v, x, c.n, q, q0i, a.v, b.v);
    br_i31_decode_reduce(t.v, work.digest, digestLen, q);
    br_i31_montymul(a.v, r.v, s.v, q, q0i);
    br_i31_montymul(b.v, t.v, s.v, q, q0i);
    br_i31_encode(x, c.n, a.v);
    br_i31_encode(y, c.n, b.v);
    if (br_i31_iszero(b.v)) {
        if (!api_mul(point, 1 + 2 * c.n, x, c.n, c.id)) return false;
    } else if (!api_muladd(point, nullptr, 1 + 2 * c.n, x, c.n, y, c.n, c.id)) {
        return false;
    }
    br_i31_decode_reduce(t.v, point + 1, c.n, q);
    return br_i31_iszero(sub(t, r, q).v);
}

/* The AP signing curve may differ from the group used for SAE. */
static bool verify(const ieee80211com *ic, const ieee80211_node *ni, const uint8_t *p, size_t n)
{
    const auto *s = ni->ni_sae;
    Der spki = {}, signature = {};
    const uint8_t *sealed = nullptr;
    while (n) {
        if (n < 2 || 2u + p[1] > n) return false;
        const size_t size = 2 + p[1];
        if (p[0] == 255) {
            if (size < 3) return false;
            if (p[2] == 12) { /* FILS Public Key */
                if (spki.p || size < 5 || p[3] != 2) return false;
                spki = {p + 4, size - 4};
            } else if (p[2] == 3) { /* FILS Key Confirmation */
                if (signature.p || size < 4) return false;
                signature = {p + 3, size - 3};
            }
        } else if (p[0] == 221 && size >= 6 && !memcmp(p + 2, "\x50\x6f\x9a\x1f", 4)) {
            if (sealed || size != 38) return false;
            sealed = p + 6;
        }
        p += size;
        n -= size;
    }
    if (!spki.p || !signature.p || !sealed) return false;
    Scratch<VerifyWork> work;
    if (!work.p) return false;
    Curve &c = work.p->curve;
    auto &modifier = work.p->modifier;
    auto &digest = work.p->digest;
    if (!public_key(spki, c, work.p->point) || !open_modifier(s->kek, s->hash_len, sealed, modifier))
        return false;
    Hash &hash = work.p->hash;
    hash.size = c.bits == 256 ? 32u : c.bits == 384 ? 48u : 64u;
    hash.start();
    hash.update(ni->ni_essid, ni->ni_esslen);
    hash.update(modifier, sizeof(modifier));
    hash.update(spki.p, spki.n);
    hash.finish(digest);
    bool ok = fingerprint((const uint8_t *)ic->ic_sae_password,
        ic->ic_sae_password_len, digest, hash.size);
    if (ok) {
        const size_t len = s->prime_len;
        hash.start();
        hash.update(s->peer + len, 2 * len);
        hash.update(s->own + len, 2 * len);
        hash.update(s->peer, len);
        hash.update(s->own, len);
        hash.update(modifier, sizeof(modifier));
        hash.update(spki.p, spki.n);
        hash.update(ni->ni_bssid, 6);
        hash.update(ic->ic_myaddr, 6);
        hash.finish(digest);
        ok = verify_signature(*work.p, signature);
    }
    return ok;
}

} // namespace sae_pk
} // namespace
#endif
