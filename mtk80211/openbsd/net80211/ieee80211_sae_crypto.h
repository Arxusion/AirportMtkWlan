/*
 * IEEE 802.11 SAE for ECC groups 19, 20 and 21.
 * The wire representation is big-endian scalar || x || y. BearSSL takes
 * SEC1 points (04 || x || y) and validates them during scalar operations.
 */
#ifndef MTK_IEEE80211_SAE_CRYPTO_H
#define MTK_IEEE80211_SAE_CRYPTO_H

#include <crypto/sae_i31.h>

namespace {
namespace sae_crypto {
using namespace sae_i31;

/* The i31 backend also needs stack for its point operations. Keep the larger
 * per-message temporaries off the kernel stack. T is a plain data record,
 * allocated only during an authentication step and cleared on every exit. */
template<class T> struct Scratch {
    T *const p;
    Scratch() : p((T *)malloc(sizeof(T), 0, 0)) {
        if (p) memset(p, 0, sizeof(T));
    }
    ~Scratch() {
        if (p) {
            explicit_bzero(p, sizeof(T));
            free(p);
        }
    }
    Scratch(const Scratch &) = delete;
    Scratch &operator=(const Scratch &) = delete;
};

struct Hash {
    size_t size;
    SHA2_CTX ctx;
    void start() {
        if (size == 32) SHA256Init(&ctx);
        else if (size == 48) SHA384Init(&ctx);
        else SHA512Init(&ctx);
    }
    void update(const void *p, size_t n) {
        if (!n) return;
        if (size == 32) SHA256Update(&ctx, p, n);
        else if (size == 48) SHA384Update(&ctx, p, n);
        else SHA512Update(&ctx, p, n);
    }
    void finish(uint8_t *digest) {
        if (size == 32) SHA256Final(digest, &ctx);
        else if (size == 48) SHA384Final(digest, &ctx);
        else SHA512Final(digest, &ctx);
    }
};

struct Hmac {
    Hash hash;
    uint8_t pad[128];
    size_t block;

    Hmac(size_t n, const void *key, size_t len) : hash{n, {}}, pad{}, block(n == 32 ? 64 : 128) {
        if (len > block) {
            hash.start();
            hash.update(key, len);
            hash.finish(pad);
        } else if (len)
            memcpy(pad, key, len);
        for (size_t i = 0; i < block; ++i) pad[i] ^= 0x36;
        hash.start();
        hash.update(pad, block);
    }
    void update(const void *p, size_t len) { hash.update(p, len); }
    void finish(uint8_t *out) {
        uint8_t inner[64];
        hash.finish(inner);
        for (size_t i = 0; i < block; ++i) pad[i] ^= 0x36 ^ 0x5c;
        hash.start();
        hash.update(pad, block);
        hash.update(inner, hash.size);
        hash.finish(out);
        explicit_bzero(inner, sizeof(inner));
        explicit_bzero(this, sizeof(*this));
    }
};

/* 802.11 KDF-Hash-Length, with a bit count (521 is not a byte multiple). */
static void kdf(size_t hash, const uint8_t *seed, const char *label,
    const uint8_t *context, size_t n, uint8_t *out, size_t bits)
{
    uint8_t t[64], count[2] = {1, 0}, length[2];
    LE_WRITE_2(length, bits);
    size_t left = (bits + 7) / 8;
    while (left) {
        Hmac mac(hash, seed, hash);
        mac.update(count, 2);
        mac.update(label, strlen(label));
        mac.update(context, n);
        mac.update(length, 2);
        mac.finish(t);
        const size_t take = left < hash ? left : hash;
        memcpy(out, t, take);
        out += take;
        left -= take;
        ++count[0];
    }
    if (bits & 7) out[-1] &= 0xff << (8 - (bits & 7));
    explicit_bzero(t, sizeof(t));
}

/* HKDF-Expand per RFC 5869, with a one-octet counter. */
static void expand(size_t hash, const uint8_t *seed, const char *label,
    uint8_t *out, size_t left)
{
    uint8_t t[64];
    for (uint8_t count = 1; left; ++count) {
        Hmac mac(hash, seed, hash);
        if (count != 1) mac.update(t, hash);
        mac.update(label, strlen(label));
        mac.update(&count, 1);
        mac.finish(t);
        const size_t take = left < hash ? left : hash;
        memcpy(out, t, take);
        out += take;
        left -= take;
    }
    explicit_bzero(t, sizeof(t));
}

struct Integer {
    uint32_t v[19]; /* i31 length word and up to ceil(521/31) limbs */
};

static Integer small(const uint32_t *mod, uint32_t value)
{
    Integer x = {};
    x.v[0] = mod[0];
    x.v[1] = value;
    return x;
}

static Integer add(Integer x, const Integer &y, const uint32_t *mod)
{
    uint32_t carry = br_i31_add(x.v, y.v, 1);
    carry |= 1 ^ br_i31_sub(x.v, mod, 0);
    br_i31_sub(x.v, mod, carry);
    return x;
}

static Integer sub(Integer x, const Integer &y, const uint32_t *mod)
{
    const uint32_t borrow = br_i31_sub(x.v, y.v, 1);
    br_i31_add(x.v, mod, borrow);
    return x;
}

static uint32_t valid_scalar(const uint8_t *raw, size_t n, const uint32_t *order, Integer &s)
{
    const uint32_t valid = br_i31_decode_mod(s.v, raw, n, order);
    Integer two = small(order, 2);
    return valid & (br_i31_sub(s.v, two.v, 0) ^ 1);
}

static void shift_right(uint8_t *x, size_t n, unsigned bits)
{
    for (size_t i = n; i-- > 0;)
        x[i] = (x[i] >> bits) | (i ? x[i - 1] << (8 - bits) : 0);
}

struct Curve {
    int id;
    size_t n;
    unsigned bits, z;
    const curve_params *params;
    Integer order, b;
    uint8_t prime[66], sqrtExp[66], invExp[66];

    bool init(unsigned group) {
        if (group < 19 || group > 21) return false;
        id = BR_EC_secp256r1 + (group - 19);
        bits = group == 19 ? 256 : (group == 20 ? 384 : 521);
        z = group == 19 ? 10 : (group == 20 ? 12 : 4);
        params = id_to_curve(id);
        const uint8_t *q = api_order(id, &n);
        if (n != (bits + 7) / 8) return false;
        br_i31_decode(order.v, q, n);
        const uint32_t *p = params->p;
        memcpy(b.v, params->b, ((p[0] + 63) >> 5) * sizeof(uint32_t));
        br_i31_from_monty(b.v, p, params->p0i);
        br_i31_encode(prime, n, p);
        memcpy(invExp, prime, n);
        invExp[n - 1] -= 2;
        /* All three primes are 3 mod 4, so (p+1)/4 is a square-root exponent. */
        memcpy(sqrtExp, prime, n);
        shift_right(sqrtExp, n, 2);
        for (size_t i = n; i-- > 0 && !++sqrtExp[i]; ) {}
        return true;
    }
    Integer multiply(const Integer &x, const Integer &y) const {
        Integer tmp = {}, result = {};
        br_i31_montymul(tmp.v, x.v, params->R2, params->p, params->p0i);
        br_i31_montymul(result.v, tmp.v, y.v, params->p, params->p0i);
        return result;
    }
    Integer power(Integer x, const uint8_t *exp) const {
        Integer a, b;
        br_i31_modpow(x.v, exp, n, params->p, params->p0i, a.v, b.v);
        return x;
    }
    Integer rhs(const Integer &x) const {
        const auto *p = params->p;
        return add(multiply(sub(multiply(x, x), small(p, 3), p), x), b, p);
    }
    uint32_t root(const Integer &square, Integer &y) const {
        y = power(square, sqrtExp);
        const Integer test = sub(multiply(y, y), square, params->p);
        return br_i31_iszero(test.v);
    }
    void encode(const Integer &x, Integer y, unsigned parity, uint8_t *out) const {
        Integer neg = sub(small(params->p, 0), y, params->p);
        br_ccopy((parity ^ y.v[1]) & 1, &y, &neg, sizeof(y));
        out[0] = 4;
        br_i31_encode(out + 1, n, x.v);
        br_i31_encode(out + 1 + n, n, y.v);
    }

    /* Simplified SWU for y^2 = x^3 - 3x + b, Z = -z. Always evaluate
     * both candidates, including the exceptional denominator case. */
    void map(const uint8_t *uniform, size_t length, uint8_t *out) const {
        const auto *p = params->p;
        const Integer zero = small(p, 0), one = small(p, 1);
        Integer u = {};
        br_i31_decode_reduce(u.v, uniform, length, p);
        const Integer zu2 = sub(zero, multiply(small(p, z), multiply(u, u)), p);
        const Integer m = add(multiply(zu2, zu2), zu2, p);
        Integer x1 = multiply(multiply(b, power(small(p, 3), invExp)),
            add(one, power(m, invExp), p));
        const Integer special = multiply(b, power(small(p, 3 * z), invExp));
        br_ccopy(br_i31_iszero(m.v), &x1, &special, sizeof(x1));
        Integer x2 = multiply(zu2, x1);
        Integer y1, y2;
        const uint32_t first = root(rhs(x1), y1);
        root(rhs(x2), y2);
        br_ccopy(first, &x2, &x1, sizeof(x1));
        br_ccopy(first, &y2, &y1, sizeof(y1));
        encode(x2, y2, u.v[1], out);
    }
};

static void ordered_addresses(const uint8_t *a, const uint8_t *b, uint8_t out[12])
{
    const bool higher = memcmp(a, b, 6) > 0;
    memcpy(out, higher ? a : b, 6);
    memcpy(out + 6, higher ? b : a, 6);
}

static __attribute__((noinline)) bool hunt(const Curve &c, const uint8_t *password, size_t passwordLen,
    const uint8_t addresses[12], uint8_t *point)
{
    uint32_t found = 0;
    uint8_t seed[32], value[66], candidate[133];
    memset(point, 0, 1 + 2 * c.n);
    for (uint8_t counter = 1; counter <= 40; ++counter) {
        Hmac h(32, addresses, 12);
        h.update(password, passwordLen);
        h.update(&counter, 1);
        h.finish(seed);
        kdf(32, seed, "SAE Hunting and Pecking", c.prime, c.n, value, c.bits);
        if (c.bits % 8) shift_right(value, c.n, 8 - c.bits % 8);
        Integer x = {}, y;
        const uint32_t inRange = br_i31_decode_mod(x.v, value, c.n, c.params->p);
        const uint32_t valid = inRange & c.root(c.rhs(x), y);
        c.encode(x, y, seed[31], candidate);
        br_ccopy(valid & (found ^ 1), point, candidate, 1 + 2 * c.n);
        found |= valid;
    }
    explicit_bzero(seed, sizeof(seed));
    explicit_bzero(value, sizeof(value));
    explicit_bzero(candidate, sizeof(candidate));
    return found != 0;
}

struct CommitWork {
    Curve curve;
    uint8_t seed[64], uniform[99], second[133], val[66];
    Integer reduced, divisor;
};

static __attribute__((noinline)) bool h2e(CommitWork &work, size_t hash, const uint8_t *ssid, size_t ssidLen,
    const uint8_t *password, size_t passwordLen, const uint8_t *identifier, size_t idLen,
    const uint8_t addresses[12], uint8_t *point)
{
    const Curve &c = work.curve;
    auto &seed = work.seed;
    auto &uniform = work.uniform;
    auto &second = work.second;
    auto &val = work.val;
    const uint8_t one = 1;
    const size_t length = c.n + (c.n + 1) / 2;
    {
        Hmac extract(hash, ssid, ssidLen);
        extract.update(password, passwordLen);
        extract.update(identifier, idLen);
        extract.finish(seed);
    }
    expand(hash, seed, "SAE Hash to Element u1 P1", uniform, length);
    c.map(uniform, length, point);
    expand(hash, seed, "SAE Hash to Element u2 P2", uniform, length);
    c.map(uniform, length, second);
    explicit_bzero(uniform, sizeof(uniform));
    const bool added = api_muladd(point, second, 1 + 2 * c.n, &one, 1, &one, 1, c.id);
    explicit_bzero(second, sizeof(second));
    Hmac h(hash, NULL, 0);
    h.update(addresses, 12);
    h.finish(seed);
    Integer &reduced = work.reduced, &divisor = work.divisor;
    const Integer unit = small(c.order.v, 1);
    divisor = c.order;
    br_i31_sub(divisor.v, unit.v, 1);
    br_i31_decode_reduce(reduced.v, seed, hash, divisor.v);
    br_i31_add(reduced.v, unit.v, 1);
    br_i31_encode(val, c.n, reduced.v);
    explicit_bzero(seed, sizeof(seed));
    return added && api_mul(point, 1 + 2 * c.n, val, c.n, c.id);
}

} // namespace sae_crypto
} // namespace
#endif
