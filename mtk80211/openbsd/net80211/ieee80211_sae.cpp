//
//  ieee80211_sae.cpp
//  SimpleMtkWlan / AirportMtkWlan
//
//  WPA3-Personal SAE (Simultaneous Authentication of Equals / Dragonfly)
//  RFC 7664 / IEEE 802.11-2016 Section 12.4
//

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/malloc.h>
#include <sys/kernel.h>
#include <sys/endian.h>
#include <sys/_arc4random.h>

#include <crypto/sha2.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_priv.h>
#include <net80211/ieee80211_sae.h>

#include "ieee80211_sae_crypto.h"
#include "ieee80211_sae_pk.h"

namespace {
using namespace sae_crypto;

/* Generate both private scalars by rejection sampling in [2, q-1].
 * The scalar sum has the same restrictions. Never reduce the random input. */
static __attribute__((noinline)) bool make_commit(const Curve &c, ieee80211_sae *s)
{
    struct {
        Integer random, mask, sum;
        uint8_t maskBytes[66], element[133];
    } tmp = {};
    bool ok = false;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        arc4random_buf(s->rand_sta, c.n);
        arc4random_buf(tmp.maskBytes, c.n);
        const uint8_t top = 0xff >> (8 * c.n - c.bits);
        s->rand_sta[0] &= top;
        tmp.maskBytes[0] &= top;
        if (!valid_scalar(s->rand_sta, c.n, c.order.v, tmp.random) ||
            !valid_scalar(tmp.maskBytes, c.n, c.order.v, tmp.mask))
            continue;
        tmp.sum = add(tmp.random, tmp.mask, c.order.v);
        br_i31_encode(s->own, c.n, tmp.sum.v);
        if (!valid_scalar(s->own, c.n, c.order.v, tmp.sum))
            continue;
        /* -(mask * PWE) = (q - mask) * PWE. */
        tmp.mask = sub(small(c.order.v, 0), tmp.mask, c.order.v);
        br_i31_encode(tmp.maskBytes, c.n, tmp.mask.v);
        memcpy(tmp.element, s->pwe, 1 + 2 * c.n);
        ok = api_mul(tmp.element, 1 + 2 * c.n, tmp.maskBytes, c.n, c.id);
        if (ok)
            memcpy(s->own + c.n, tmp.element + 1, 2 * c.n);
        break;
    }
    explicit_bzero(&tmp, sizeof(tmp));
    return ok;
}

static bool begin_group(ieee80211com *ic, ieee80211_node *ni, unsigned group)
{
    ieee80211_sae *s = ni->ni_sae;
    Scratch<CommitWork> work;
    if (!work.p)
        return false;
    Curve &c = work.p->curve;
    if (!c.init(group))
        return false;
    s->group = group;
    s->send_confirm = 1;
    s->token_len = 0;
    s->prime_len = c.n;
    s->hash_len = !s->h2e || group == 19 ? 32 : (group == 20 ? 48 : 64);
    uint8_t addresses[12];
    ordered_addresses(ic->ic_myaddr, ni->ni_bssid, addresses);
    const auto *pwd = (const uint8_t *)ic->ic_sae_password;
    const bool ready = s->h2e ?
        h2e(*work.p, s->hash_len, ni->ni_essid, ni->ni_esslen, pwd,
            ic->ic_sae_password_len, ic->ic_sae_identifier,
            ic->ic_sae_identifier_len, addresses, s->pwe) :
        hunt(c, pwd, ic->ic_sae_password_len, addresses, s->pwe);
    if (!ready || !make_commit(c, s))
        return false;
    s->state = SAE_STATE_COMMITTED;
    XYLog("%s: SAE Commit group=%u h2e=%u pk=%u\n", ic->ic_if.if_xname, group, s->h2e, s->pk);
    return true;
}

static bool derive_keys(ieee80211com *ic, ieee80211_node *ni, const uint8_t *peer,
    const uint8_t *rejected, size_t rejectedLen)
{
    ieee80211_sae *s = ni->ni_sae;
    struct DeriveWork {
        Curve curve;
        Integer remote, local;
        uint8_t element[133], shared[133], seed[64], keys[160], scalar[66], salt[258];
    };
    Scratch<DeriveWork> work;
    if (!work.p)
        return false;
    auto &tmp = *work.p;
    Curve &c = tmp.curve;
    Integer &remote = tmp.remote, &local = tmp.local;
    if (!c.init(s->group) || !valid_scalar(peer, c.n, c.order.v, remote) ||
        !valid_scalar(s->own, c.n, c.order.v, local))
        return false;
    const size_t plen = 1 + 2 * c.n;
    const uint8_t unit = 1;
    tmp.element[0] = 4;
    memcpy(tmp.element + 1, peer + c.n, 2 * c.n);
    memcpy(tmp.shared, s->pwe, plen);
    /* Both point encodings and the sum are checked by the curve backend. */
    bool ok = api_muladd(tmp.shared, tmp.element, plen, peer, c.n, &unit, 1, c.id) &&
        api_mul(tmp.shared, plen, s->rand_sta, c.n, c.id);
    if (ok) {
        size_t saltLen = 0;
        if (s->h2e && (s->rejected_len || rejectedLen)) {
            const bool ownFirst = memcmp(ic->ic_myaddr, ni->ni_bssid, 6) > 0;
            memcpy(tmp.salt + (ownFirst ? 0 : rejectedLen), s->rejected, s->rejected_len);
            if (rejectedLen)
                memcpy(tmp.salt + (ownFirst ? s->rejected_len : 0), rejected, rejectedLen);
            saltLen = s->rejected_len + rejectedLen;
        }
        Hmac mac(s->hash_len, tmp.salt, saltLen);
        mac.update(tmp.shared + 1, c.n);
        mac.finish(tmp.seed);
        Integer sum = add(local, remote, c.order.v);
        br_i31_encode(tmp.scalar, c.n, sum.v);
        const size_t keyLen = s->hash_len + IEEE80211_PMK_LEN;
        kdf(s->hash_len, tmp.seed, s->pk ? "SAE-PK keys" : "SAE KCK and PMK", tmp.scalar, c.n,
            tmp.keys, 8 * (keyLen + (s->pk ? s->hash_len : 0)));
        if (s->pk)
            memcpy(s->kek, tmp.keys + keyLen, s->hash_len);
        memcpy(s->kck, tmp.keys, s->hash_len);
        memcpy(s->pmk, tmp.keys + s->hash_len, IEEE80211_PMK_LEN);
        memcpy(s->pmkid, tmp.scalar, IEEE80211_PMKID_LEN);
        memcpy(s->peer, peer, 3 * c.n);
        s->have_peer_commit = true;
        explicit_bzero(s->rand_sta, sizeof(s->rand_sta));
        explicit_bzero(s->pwe, sizeof(s->pwe));
    }
    return ok;
}

static void confirm_mac(const ieee80211_sae *s, const uint8_t counter[2],
    bool peer, uint8_t *out)
{
    Hmac mac(s->hash_len, s->kck, s->hash_len);
    mac.update(counter, 2);
    mac.update(peer ? s->peer : s->own, 3 * s->prime_len);
    mac.update(peer ? s->own : s->peer, 3 * s->prime_len);
    mac.finish(out);
}

static mbuf_t auth_frame(size_t length, uint16_t seq, uint16_t status)
{
    mbuf_t m = nullptr;
    unsigned chunks = 1;
    if (mbuf_allocpacket(MBUF_DONTWAIT, length, &chunks, &m))
        return nullptr;
    mbuf_setlen(m, length);
    mbuf_pkthdr_setlen(m, length);
    uint8_t *frm = mtod(m, uint8_t *);
    LE_WRITE_2(frm, IEEE80211_AUTH_ALG_SAE);
    LE_WRITE_2(frm + 2, seq);
    LE_WRITE_2(frm + 4, status);
    return m;
}

static uint8_t *extension(uint8_t *p, uint8_t type, const uint8_t *data, size_t n)
{
    if (!n) return p;
    *p++ = 255;
    *p++ = n + 1;
    *p++ = type;
    memcpy(p, data, n);
    return p + n;
}

static bool accept_token(ieee80211_sae *s, const uint8_t *p, size_t n)
{
    if (n <= 2 || LE_READ_2(p) != s->group) return false;
    p += 2;
    n -= 2;
    if (s->h2e) {
        if (n < 4 || p[0] != 255 || p[1] + 2u != n || p[2] != IEEE80211_SAE_TOKEN_EXT)
            return false;
        p += 3;
        n -= 3;
    }
    if (n > sizeof(s->token)) return false;
    memcpy(s->token, p, n);
    s->token_len = n;
    return true;
}

/* Validate all variable-length extensions before accepting the Commit. */
static bool commit_extensions(const ieee80211com *ic, const ieee80211_sae *s,
    const uint8_t *p, size_t n, const uint8_t *&rejected, size_t &rejectedLen)
{
    bool id = false;
    while (n) {
        if (n < 2 || p[1] + 2u > n) return false;
        const size_t size = p[1] + 2;
        if (p[0] == 255) {
            if (size < 3) return false;
            const size_t len = size - 3;
            if (p[2] == IEEE80211_SAE_ID_EXT) {
                if (!len || id || len != ic->ic_sae_identifier_len ||
                    timingsafe_bcmp(ic->ic_sae_identifier, p + 3, len))
                    return false;
                id = true;
            } else if (p[2] == IEEE80211_SAE_REJECTED_EXT) {
                if (!s->h2e || rejected || !len || (len & 1))
                    return false;
                rejected = p + 3;
                rejectedLen = len;
                for (size_t i = 0; i < len; i += 2) {
                    const unsigned g = LE_READ_2(rejected + i);
                    if (g >= 19 && g <= 21) return false;
                }
            } else if (p[2] == IEEE80211_SAE_TOKEN_EXT)
                return false; /* only sent by the station */
        }
        p += size;
        n -= size;
    }
    return id == (ic->ic_sae_identifier_len != 0);
}

static void fail(ieee80211com *ic, ieee80211_sae *s, uint16_t status)
{
    ic->ic_assoc_status = status ? status : IEEE80211_STATUS_UNSPECIFIED;
    explicit_bzero(s, sizeof(*s));
    s->state = SAE_STATE_NOTHING;
}

} // namespace

extern "C" {

void ieee80211_sae_free(ieee80211_node *ni)
{
    if (ni && ni->ni_sae) {
        explicit_bzero(ni->ni_sae, sizeof(*ni->ni_sae));
        free(ni->ni_sae);
        ni->ni_sae = nullptr;
    }
}

int ieee80211_sae_start(ieee80211com *ic, ieee80211_node *ni)
{
    if (!ic || !ni || !ic->ic_sae_password_len ||
        ic->ic_sae_password_len > sizeof(ic->ic_sae_password) ||
        ic->ic_sae_identifier_len > sizeof(ic->ic_sae_identifier))
        return EINVAL;
    ieee80211_sae_free(ni);
    ni->ni_sae_pk = false;
    const bool useH2E = ni->ni_rsnxe[1] && (ni->ni_rsnxe[2] & 0x20);
    if (!useH2E && (ni->ni_sae_h2e_only || ic->ic_sae_identifier_len))
        return EINVAL;
    ni->ni_sae = (ieee80211_sae *)malloc(sizeof(ieee80211_sae), 0, 0);
    if (!ni->ni_sae) return ENOMEM;
    memset(ni->ni_sae, 0, sizeof(*ni->ni_sae));
    ni->ni_sae->h2e = useH2E;
    ni->ni_sae->pk = useH2E && (ni->ni_rsnxe[2] & 0x40) &&
        sae_pk::password((const uint8_t *)ic->ic_sae_password, ic->ic_sae_password_len);
    if (ni->ni_sae_pk_required && !ni->ni_sae->pk) {
        ieee80211_sae_free(ni);
        return EINVAL;
    }
    if (!begin_group(ic, ni, IEEE80211_SAE_GROUP_P256)) {
        ieee80211_sae_free(ni);
        return EINVAL;
    }
    return 0;
}

mbuf_t ieee80211_sae_build_commit(ieee80211com *ic, ieee80211_node *ni)
{
    if (!ni || !ni->ni_sae || ni->ni_sae->state != SAE_STATE_COMMITTED)
        return nullptr;
    const ieee80211_sae *s = ni->ni_sae;
    const size_t length = 8 + 3 * s->prime_len + s->token_len +
        (s->h2e && s->token_len ? 3 : 0) +
        (ic->ic_sae_identifier_len ? 3 + ic->ic_sae_identifier_len : 0) +
        (s->h2e && s->rejected_len ? 3 + s->rejected_len : 0);
    mbuf_t m = auth_frame(length, 1, s->pk ? IEEE80211_SAE_PK : s->h2e ? IEEE80211_SAE_H2E : 0);
    if (!m) return nullptr;
    uint8_t *p = mtod(m, uint8_t *) + 6;
    LE_WRITE_2(p, s->group);
    p += 2;
    if (!s->h2e && s->token_len) {
        memcpy(p, s->token, s->token_len);
        p += s->token_len;
    }
    memcpy(p, s->own, 3 * s->prime_len);
    p += 3 * s->prime_len;
    p = extension(p, IEEE80211_SAE_ID_EXT, ic->ic_sae_identifier, ic->ic_sae_identifier_len);
    if (s->h2e) {
        p = extension(p, IEEE80211_SAE_REJECTED_EXT, s->rejected, s->rejected_len);
        extension(p, IEEE80211_SAE_TOKEN_EXT, s->token, s->token_len);
    }
    return m;
}

mbuf_t ieee80211_sae_build_confirm(ieee80211com *, ieee80211_node *ni)
{
    if (!ni || !ni->ni_sae || !ni->ni_sae->have_peer_commit ||
        ni->ni_sae->state != SAE_STATE_CONFIRMED)
        return nullptr;
    ieee80211_sae *s = ni->ni_sae;
    mbuf_t m = auth_frame(8 + s->hash_len, 2, 0);
    if (!m) return nullptr;
    uint8_t *p = mtod(m, uint8_t *) + 6;
    LE_WRITE_2(p, s->send_confirm);
    confirm_mac(s, p, false, p + 2);
    if (s->send_confirm < 0xffff) ++s->send_confirm;
    return m;
}

void ieee80211_sae_rx_auth(ieee80211com *ic, mbuf_t m, ieee80211_node *ni,
    uint16_t seq, uint16_t status)
{
    if (!ni || !ni->ni_sae) return;
    ieee80211_sae *s = ni->ni_sae;
    const auto *wh = mtod(m, const struct ieee80211_frame *);
    if (mbuf_len(m) < sizeof(*wh) + 6 || memcmp(wh->i_addr2, ni->ni_bssid, 6) ||
        (s->state != SAE_STATE_COMMITTED && s->state != SAE_STATE_CONFIRMED))
        return;
    const uint8_t *p = (const uint8_t *)(wh + 1) + 6;
    const size_t len = mbuf_len(m) - sizeof(*wh) - 6;
    if (seq == 1) {
        if (status == IEEE80211_SAE_TOKEN_REQUEST || status == IEEE80211_SAE_GROUP_REJECTED) {
            if (s->state != SAE_STATE_COMMITTED || len < 2 || LE_READ_2(p) != s->group)
                return;
            if (++s->sync > IEEE80211_SAE_SYNC_LIMIT) {
                fail(ic, s, status);
                return;
            }
            if (status == IEEE80211_SAE_TOKEN_REQUEST) {
                if (!accept_token(s, p, len)) return;
            } else {
                if (s->group >= IEEE80211_SAE_GROUP_P521) {
                    fail(ic, s, status);
                    return;
                }
                LE_WRITE_2(s->rejected + s->rejected_len, s->group);
                s->rejected_len += 2;
                if (!begin_group(ic, ni, s->group + 1)) {
                    fail(ic, s, status);
                    return;
                }
            }
            IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_AUTH, 1);
            return;
        }
        if (status != (s->pk ? IEEE80211_SAE_PK : s->h2e ? IEEE80211_SAE_H2E : 0)) {
            fail(ic, s, status);
            return;
        }
        const size_t bytes = 3 * s->prime_len;
        if (len < 2 + bytes || LE_READ_2(p) != s->group)
            return;
        p += 2;
        const uint8_t *rejected = nullptr;
        size_t rejectedLen = 0;
        if (!commit_extensions(ic, s, p + bytes, len - 2 - bytes, rejected, rejectedLen))
            return;
        if (s->state == SAE_STATE_CONFIRMED) {
            if (!memcmp(p, s->peer, bytes) && s->sync < IEEE80211_SAE_SYNC_LIMIT) {
                ++s->sync;
                IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_AUTH, 2);
            }
            return;
        }
        if (!memcmp(p, s->own, bytes) || !derive_keys(ic, ni, p, rejected, rejectedLen))
            return;
        s->state = SAE_STATE_CONFIRMED;
        IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_AUTH, 2);
        return;
    }
    if (seq != 2 || s->state != SAE_STATE_CONFIRMED || !s->have_peer_commit)
        return;
    if (status || len < 2u + s->hash_len) {
        fail(ic, s, status);
        return;
    }
    uint8_t expected[64];
    confirm_mac(s, p, true, expected);
    const bool verified = timingsafe_bcmp(expected, p + 2, s->hash_len) == 0;
    explicit_bzero(expected, sizeof(expected));
    const size_t offset = 2 + s->hash_len;
    if (!verified || (s->pk && !sae_pk::verify(ic, ni, p + offset, len - offset))) {
        fail(ic, s, IEEE80211_STATUS_UNSPECIFIED);
        return;
    }
    ni->ni_sae_pk = s->pk;
    memcpy(ni->ni_pmk, s->pmk, IEEE80211_PMK_LEN);
    memcpy(ni->ni_pmkid, s->pmkid, IEEE80211_PMKID_LEN);
    ni->ni_flags |= IEEE80211_NODE_PMK | IEEE80211_NODE_PMKID | IEEE80211_NODE_MFP;
    /* FT uses PMK-R1 and PMKR1Name for the selected key holder. Never
     * store its pre-derivation SAE PMK as an FT PMKSA. */
    if (ni->ni_rsnakms == IEEE80211_AKM_SAE) {
        auto *cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_SAE, ni->ni_bssid,
            s->pmk, IEEE80211_PMK_INFINITE);
        if (cached)
            memcpy(cached->pmk_pmkid, s->pmkid, IEEE80211_PMKID_LEN);
    }
    explicit_bzero(s, sizeof(*s));
    s->state = SAE_STATE_ACCEPTED;
    XYLog("%s: SAE Confirm verified, starting association\n", ic->ic_if.if_xname);
    ieee80211_new_state(ic, IEEE80211_S_ASSOC, IEEE80211_FC0_SUBTYPE_AUTH);
}

} // extern "C"
