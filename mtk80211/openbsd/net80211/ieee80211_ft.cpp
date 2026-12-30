/*
 * IEEE 802.11r FT-SAE for a station. SAE establishes the initial PMK.
 * The initial four-way exchange authenticates the mobility domain and key
 * holder IDs. Subsequent over-the-air transitions use FT authentication and
 * the MIC-protected Reassociation exchange, without another EAPOL exchange.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/malloc.h>
#include <sys/kernel.h>
#include <sys/endian.h>
#include <sys/_arc4random.h>
#include <crypto/sha2.h>
#include <crypto/aes.h>
#include <crypto/cmac.h>
#include <crypto/key_wrap.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_priv.h>
#include <net80211/ieee80211_sae.h>

namespace {

struct FtElements {
    const uint8_t *rsn, *md, *ft, *xe;
    const uint8_t *r0, *r1, *gtk, *igtk;
};

static bool same_ie(const uint8_t *a, const uint8_t *b)
{
    return a && b && a[1] == b[1] && !memcmp(a, b, 2 + a[1]);
}

static bool parse_ftie(FtElements &e)
{
    /* MIC control[2], 128-bit MIC, ANonce, SNonce. No FT-SAE-EXT-KEY. */
    if (!e.ft || e.ft[1] < 82 || (e.ft[2] & ~1u)) return false;
    const uint8_t *p = e.ft + 84;
    size_t n = e.ft[1] - 82;
    while (n) {
        if (n < 2 || p[1] + 2u > n) return false;
        const size_t size = 2 + p[1];
        switch (p[0]) {
        case 1:
            if (e.r1 || p[1] != 6) return false;
            e.r1 = p;
            break;
        case 2:
            if (e.gtk) return false;
            e.gtk = p;
            break;
        case 3:
            if (e.r0 || !p[1] || p[1] > 48) return false;
            e.r0 = p;
            break;
        case 4:
            if (e.igtk) return false;
            e.igtk = p;
            break;
        }
        n -= size;
        p += size;
    }
    return e.r0 && e.r1;
}

static bool parse_elements(const uint8_t *p, size_t n, FtElements &e)
{
    while (n) {
        if (n < 2 || p[1] + 2u > n) return false;
        const size_t size = 2 + p[1];
        switch (p[0]) {
        case IEEE80211_ELEMID_RSN:
            if (e.rsn) return false;
            e.rsn = p;
            break;
        case IEEE80211_ELEMID_MDE:
            if (e.md || p[1] != 3) return false;
            e.md = p;
            break;
        case IEEE80211_ELEMID_FTE:
            if (e.ft) return false;
            e.ft = p;
            break;
        case IEEE80211_ELEMID_RSNXE:
            if (e.xe || !p[1] || 1 + (p[2] & 15) != p[1]) return false;
            e.xe = p;
            break;
        case 57: /* RIC Data is not requested by this station. */
            return false;
        }
        n -= size;
        p += size;
    }
    return e.md && parse_ftie(e);
}

/* Check the AP's advertised suites and capabilities, allowing only the addition
 * of one PMKR1Name. In particular a 0 PMKID Count can be absent in beacons. */
static bool response_rsn(ieee80211com *ic, const ieee80211_node *ni, const uint8_t *ie,
    const uint8_t *name, bool matchBeacon)
{
    ieee80211_rsnparams r = {};
    if (!ie || ie[0] != IEEE80211_ELEMID_RSN ||
        ieee80211_parse_rsn(ic, ie, &r) || r.rsn_npmkids != 1 ||
        timingsafe_bcmp(r.rsn_pmkids, name, 16) || !(r.rsn_akms & IEEE80211_AKM_FT_SAE) ||
        !(r.rsn_caps & IEEE80211_RSNCAP_MFPC) || !(r.rsn_ciphers & ni->ni_rsncipher) ||
        r.rsn_groupcipher != ni->ni_rsngroupcipher ||
        r.rsn_groupmgmtcipher != ni->ni_rsngroupmgmtcipher)
        return false;
    if (!matchBeacon) return true;
    const uint8_t *ap = ni->ni_rsnie;
    const size_t prefix = r.rsn_pmkids - ie - 4; /* exclude IE header and PMKID count */
    const size_t suffix = 2 + ie[1] - (r.rsn_pmkids + 16 - ie);
    if (!ap || ap[1] < prefix || memcmp(ap + 2, ie + 2, prefix)) return false;
    if (ap[1] == prefix) return !suffix;
    return ap[1] == prefix + 2 + suffix && !LE_READ_2(ap + 2 + prefix) &&
        !memcmp(ap + 4 + prefix, r.rsn_pmkids + 16, suffix);
}

static void derive_r0(ieee80211_ft &f, const uint8_t pmk[32])
{
    static const uint8_t label[] = "FT-R0";
    SHA2_CTX hash;
    uint8_t context[1 + 32 + 2 + 1 + 48 + 6], key[48], digest[32];
    uint8_t *p = context;
    *p++ = f.ssid_len;
    memcpy(p, f.ssid, f.ssid_len); p += f.ssid_len;
    memcpy(p, f.mdie + 2, 2); p += 2;
    *p++ = f.r0kh_len;
    memcpy(p, f.r0kh, f.r0kh_len); p += f.r0kh_len;
    memcpy(p, f.sta, 6); p += 6;
    ieee80211_kdf(pmk, 32, label, sizeof(label) - 1, context, p - context, key, sizeof(key));
    memcpy(f.pmk_r0, key, 32);
    SHA256Init(&hash);
    SHA256Update(&hash, (const uint8_t *)"FT-R0N", 6);
    SHA256Update(&hash, key + 32, 16);
    SHA256Final(digest, &hash);
    memcpy(f.r0_name, digest, 16);
    explicit_bzero(key, sizeof(key));
    explicit_bzero(digest, sizeof(digest));
}

static void derive_r1(const ieee80211_ft &f, ieee80211_node *ni)
{
    static const uint8_t label[] = "FT-R1";
    SHA2_CTX hash;
    uint8_t context[12], digest[32];
    memcpy(context, f.r1kh, 6);
    memcpy(context + 6, f.sta, 6);
    ieee80211_kdf(f.pmk_r0, 32, label, sizeof(label) - 1, context, sizeof(context), ni->ni_pmk, 32);
    SHA256Init(&hash);
    SHA256Update(&hash, (const uint8_t *)"FT-R1N", 6);
    SHA256Update(&hash, f.r0_name, 16);
    SHA256Update(&hash, context, sizeof(context));
    SHA256Final(digest, &hash);
    memcpy(ni->ni_pmkid, digest, 16);
    ni->ni_flags |= IEEE80211_NODE_PMK | IEEE80211_NODE_PMKID;
    explicit_bzero(digest, sizeof(digest));
}

static void ft_mic(const ieee80211com *ic, const ieee80211_node *ni, uint8_t seq,
    const FtElements &e, uint8_t out[16])
{
    static const uint8_t zero[16] = {};
    AES_CMAC_CTX mac;
    AES_CMAC_Init(&mac);
    AES_CMAC_SetKey(&mac, ni->ni_ptk.kck);
    AES_CMAC_Update(&mac, ic->ic_myaddr, 6);
    AES_CMAC_Update(&mac, ni->ni_bssid, 6);
    AES_CMAC_Update(&mac, &seq, 1);
    AES_CMAC_Update(&mac, e.rsn, 2 + e.rsn[1]);
    AES_CMAC_Update(&mac, e.md, 5);
    AES_CMAC_Update(&mac, e.ft, 4);
    AES_CMAC_Update(&mac, zero, 16);
    AES_CMAC_Update(&mac, e.ft + 20, e.ft[1] - 18);
    if (e.xe) AES_CMAC_Update(&mac, e.xe, 2 + e.xe[1]);
    AES_CMAC_Final(out, &mac);
    explicit_bzero(&mac, sizeof(mac));
}

static uint8_t *write_ftie(const ieee80211com *ic, const ieee80211_node *ni,
    uint8_t *p, bool reassoc)
{
    const auto &f = ic->ic_ft;
    uint8_t *start = p;
    memset(p, 0, 84);
    p[0] = IEEE80211_ELEMID_FTE;
    if (reassoc) {
        p[2] = 1; /* RSNXE Used */
        p[3] = 4;
        memcpy(p + 20, ni->ni_nonce, 32);
    }
    memcpy(p + 52, ic->ic_nonce, 32);
    p += 84;
    if (reassoc) {
        *p++ = 1;
        *p++ = 6;
        memcpy(p, f.r1kh, 6); p += 6;
    }
    *p++ = 3;
    *p++ = f.r0kh_len;
    memcpy(p, f.r0kh, f.r0kh_len); p += f.r0kh_len;
    start[1] = p - start - 2;
    return p;
}

static bool unwrap_group(const FtElements &e, ieee80211_ft &f, const ieee80211_node *ni)
{
    const unsigned g = ieee80211_cipher_keylen(ni->ni_rsngroupcipher);
    const unsigned i = ieee80211_cipher_keylen(ni->ni_rsngroupmgmtcipher);
    if (!e.gtk || !e.igtk || !g || !i || g > 32 || i > 32 ||
        e.gtk[1] != 11 + g + 8 || e.gtk[4] != g ||
        e.igtk[1] != 9 + i + 8 || e.igtk[10] != i)
        return false;
    const unsigned kid = LE_READ_2(e.igtk + 2);
    if (kid != 4 && kid != 5) return false;
    /* Normalize the two FT subelements to the KDE layout used by EAPOL.
     * Only authenticated and unwrapped material reaches the key callbacks. */
    aes_key_wrap_ctx ctx;
    aes_key_wrap_set_key(&ctx, ni->ni_ptk.kek, 16);
    const bool ok = !aes_key_unwrap(&ctx, e.gtk + 13, f.gtk + 8, g / 8) &&
        !aes_key_unwrap(&ctx, e.igtk + 11, f.igtk + 14, i / 8);
    explicit_bzero(&ctx, sizeof(ctx));
    if (!ok) {
        explicit_bzero(f.gtk, sizeof(f.gtk));
        explicit_bzero(f.igtk, sizeof(f.igtk));
        return false;
    }
    f.gtk[1] = 6 + g;
    f.gtk[6] = e.gtk[2] & 3;
    memcpy(f.rsc, e.gtk + 5, 6);
    f.igtk[1] = 12 + i;
    memcpy(f.igtk + 6, e.igtk + 2, 8);
    return true;
}

} // namespace

void ieee80211_ft_clear(ieee80211com *ic)
{
    explicit_bzero(&ic->ic_ft, sizeof(ic->ic_ft));
}

/* A native join can select a new BSSID while the first link is still
 * authorized. Carry only the current mobility domain through that scan.
 * The scanned peer must still match MDID, AKM, PWE mode and all ciphers. */
bool ieee80211_ft_prepare_rejoin(ieee80211com *ic, const uint8_t *ssid, size_t ssidLen,
    const uint8_t *bssid, const uint8_t *password, size_t passwordLen,
    const uint8_t *identifier, size_t identifierLen)
{
    auto &f = ic->ic_ft;
    static const uint8_t zero[6] = {};
    if (f.phase != FT_CONNECTED || ic->ic_state != IEEE80211_S_RUN ||
        !ic->ic_bss || !ic->ic_bss->ni_port_valid ||
        ic->ic_bss->ni_rsnakms != IEEE80211_AKM_FT_SAE ||
        memcmp(f.previous, ic->ic_bss->ni_bssid, 6) || memcmp(f.sta, ic->ic_myaddr, 6) ||
        !bssid || (bssid[0] & 1) || !memcmp(bssid, zero, 6) || !memcmp(f.previous, bssid, 6) ||
        !ssid || !ssidLen || ssidLen > sizeof(f.ssid) || ssidLen != f.ssid_len ||
        memcmp(f.ssid, ssid, ssidLen) || !password || !passwordLen ||
        passwordLen > sizeof(ic->ic_sae_password) || passwordLen != ic->ic_sae_password_len ||
        timingsafe_bcmp(ic->ic_sae_password, password, passwordLen) ||
        identifierLen > sizeof(ic->ic_sae_identifier) || identifierLen != ic->ic_sae_identifier_len ||
        (identifierLen && (!identifier || memcmp(ic->ic_sae_identifier, identifier, identifierLen))))
        return false;
    memcpy(f.target, bssid, sizeof(f.target));
    f.phase = FT_ROAM_PENDING;
    return true;
}

int ieee80211_sae_auth_start(ieee80211com *ic, ieee80211_node *ni)
{
    auto &f = ic->ic_ft;
    const bool ft = ni->ni_rsnakms == IEEE80211_AKM_FT_SAE;
    const bool h2e = ni->ni_rsnxe[1] && (ni->ni_rsnxe[2] & 0x20);
    const bool selected = f.phase == FT_CONNECTED ||
        (f.phase == FT_ROAM_PENDING && !memcmp(f.target, ni->ni_bssid, 6));
    const bool roam = ft && selected && f.ssid_len == ni->ni_esslen &&
        f.ssid_len && f.ssid_len <= sizeof(f.ssid) &&
        !memcmp(f.ssid, ni->ni_essid, f.ssid_len) && !memcmp(f.sta, ic->ic_myaddr, 6) &&
        memcmp(f.previous, ni->ni_bssid, 6) && ni->ni_has_mde &&
        LE_READ_2(f.mdie + 2) == ni->ni_mdid && h2e == f.h2e &&
        (!ni->ni_sae_pk_required || f.pk) && (!f.pk || (ni->ni_rsnxe[2] & 0x40)) &&
        f.pairwise == ni->ni_rsncipher &&
        f.group == ni->ni_rsngroupcipher && f.integrity == ni->ni_rsngroupmgmtcipher;

    ieee80211_sae_free(ni);
    ni->ni_flags &= ~(IEEE80211_NODE_PMK | IEEE80211_NODE_PMKID);
    explicit_bzero(ni->ni_pmk, sizeof(ni->ni_pmk));
    explicit_bzero(ni->ni_pmkid, sizeof(ni->ni_pmkid));
    explicit_bzero(&ni->ni_ptk, sizeof(ni->ni_ptk));
    if (roam) {
        f.phase = FT_AUTHENTICATING;
        f.mdie[4] = ni->ni_ft_cap_policy;
        ni->ni_sae_pk = f.pk;
        memcpy(ni->ni_pmkid, f.r0_name, 16);
        ni->ni_flags |= IEEE80211_NODE_PMKID | IEEE80211_NODE_MFP;
        arc4random_buf(ic->ic_nonce, 32);
        return 0;
    }
    ieee80211_ft_clear(ic);
    if (ft && (!ni->ni_has_mde || !ni->ni_esslen || ni->ni_esslen > sizeof(f.ssid)))
        return EINVAL;
    const int err = ieee80211_sae_start(ic, ni);
    if (err || !ft) return err;
    f.phase = FT_INITIAL_ASSOC;
    memcpy(f.sta, ic->ic_myaddr, 6);
    f.ssid_len = ni->ni_esslen;
    memcpy(f.ssid, ni->ni_essid, f.ssid_len);
    f.mdie[0] = IEEE80211_ELEMID_MDE;
    f.mdie[1] = 3;
    LE_WRITE_2(f.mdie + 2, ni->ni_mdid);
    f.mdie[4] = ni->ni_ft_cap_policy;
    f.pairwise = ni->ni_rsncipher;
    f.group = ni->ni_rsngroupcipher;
    f.integrity = ni->ni_rsngroupmgmtcipher;
    f.h2e = h2e;
    return 0;
}

mbuf_t ieee80211_ft_build_auth(ieee80211com *ic, ieee80211_node *ni)
{
    if (ic->ic_ft.phase != FT_AUTHENTICATING) return nullptr;
    /* Fixed fields, RSNE, MDIE, FTIE including a 48-byte R0KH-ID. */
    const size_t maxLen = 6 + 2 + IEEE80211_RSNIE_MAXLEN + 5 + 84 + 2 + 48;
    mbuf_t m = nullptr;
    unsigned chunks = 1;
    if (mbuf_allocpacket(MBUF_DONTWAIT, maxLen, &chunks, &m)) return nullptr;
    uint8_t *start = mtod(m, uint8_t *);
    LE_WRITE_2(start, IEEE80211_AUTH_ALG_FT);
    LE_WRITE_2(start + 2, 1);
    LE_WRITE_2(start + 4, 0);
    uint8_t *p = ieee80211_add_rsn(start + 6, ic, ni);
    memcpy(p, ic->ic_ft.mdie, 5);
    p = write_ftie(ic, ni, p + 5, false);
    mbuf_setlen(m, p - start);
    mbuf_pkthdr_setlen(m, p - start);
    return m;
}

void ieee80211_ft_rx_auth(ieee80211com *ic, ieee80211_node *ni, const uint8_t *p, size_t n,
    uint16_t status)
{
    auto &f = ic->ic_ft;
    if (f.phase != FT_AUTHENTICATING) return;
    if (status) {
        /* A key holder may have expired its PMK-R0. Reauthenticate with
         * full SAE under the same AKM, never switch to PSK. */
        ieee80211_ft_clear(ic);
        if (!ieee80211_sae_auth_start(ic, ni))
            IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_AUTH, 1);
        return;
    }
    FtElements e = {};
    if (!parse_elements(p, n, e) || !same_ie(f.mdie, e.md) || e.gtk || e.igtk ||
        e.r0[1] != f.r0kh_len || memcmp(e.r0 + 2, f.r0kh, f.r0kh_len) ||
        memcmp(e.ft + 52, ic->ic_nonce, 32) || !response_rsn(ic, ni, e.rsn, f.r0_name, false))
        return;
    memcpy(f.r1kh, e.r1 + 2, 6);
    memcpy(ni->ni_nonce, e.ft + 20, 32);
    derive_r1(f, ni);
    ieee80211_derive_ptk(IEEE80211_AKM_FT_SAE, ni->ni_rsncipher, ni->ni_pmk,
        ni->ni_bssid, ic->ic_myaddr, ni->ni_nonce, ic->ic_nonce, &ni->ni_ptk);
    f.phase = FT_REASSOCIATING;
    ieee80211_new_state(ic, IEEE80211_S_ASSOC, IEEE80211_FC0_SUBTYPE_AUTH);
}

uint8_t *ieee80211_ft_add_request(ieee80211com *ic, ieee80211_node *ni, uint8_t *p,
    const uint8_t *rsn)
{
    /* The RSNXE is placed after HT/VHT/HE by the common association builder. */
    uint8_t *md = p;
    memcpy(md, ic->ic_ft.mdie, 5);
    p += 5;
    if (ic->ic_ft.phase != FT_REASSOCIATING) return p;
    uint8_t xe[3];
    ieee80211_add_rsnxe(xe, ni);
    FtElements e = {rsn, md, p, xe, nullptr, nullptr, nullptr, nullptr};
    uint8_t *end = write_ftie(ic, ni, p, true);
    ft_mic(ic, ni, 5, e, p + 4);
    return end;
}

bool ieee80211_ft_assoc_response(ieee80211com *ic, ieee80211_node *ni,
    const uint8_t *p, size_t n, bool reassoc)
{
    auto &f = ic->ic_ft;
    FtElements e = {};
    if (ni->ni_rsnakms != IEEE80211_AKM_FT_SAE ||
        !(ni->ni_flags & IEEE80211_NODE_PMK) ||
        !(ni->ni_flags & IEEE80211_NODE_MFP) ||
        !parse_elements(p, n, e) || !same_ie(f.mdie, e.md))
        return false;
    if (!reassoc && f.phase == FT_INITIAL_ASSOC) {
        if (e.gtk || e.igtk) return false;
        f.r0kh_len = e.r0[1];
        memcpy(f.r0kh, e.r0 + 2, f.r0kh_len);
        memcpy(f.r1kh, e.r1 + 2, 6);
        memcpy(f.sae_pmkid, ni->ni_pmkid, 16);
        f.pk = ni->ni_sae_pk;
        derive_r0(f, ni->ni_pmk);
        derive_r1(f, ni);
        f.phase = FT_FOUR_WAY;
    } else if (reassoc && f.phase == FT_REASSOCIATING) {
        if (e.r0[1] != f.r0kh_len || memcmp(e.r0 + 2, f.r0kh, f.r0kh_len) ||
            memcmp(e.r1 + 2, f.r1kh, 6) || memcmp(e.ft + 20, ni->ni_nonce, 32) ||
            memcmp(e.ft + 52, ic->ic_nonce, 32) || e.ft[3] != (e.xe ? 4 : 3) ||
            ((e.ft[2] & 1) && !e.xe) ||
            (e.xe ? !same_ie(e.xe, ni->ni_rsnxe) : ni->ni_rsnxe[1] != 0) ||
            !response_rsn(ic, ni, e.rsn, ni->ni_pmkid, true))
            return false;
        uint8_t mic[16];
        ft_mic(ic, ni, 6, e, mic);
        if (timingsafe_bcmp(mic, e.ft + 4, 16) || !unwrap_group(e, f, ni))
            return false;
        f.phase = FT_INSTALLING;
    } else {
        return false;
    }
    memcpy(f.ftie, e.ft, 2 + e.ft[1]);
    return true;
}

bool ieee80211_ft_verify_m3(ieee80211com *ic, ieee80211_node *ni,
    const uint8_t *rsn, const uint8_t *mdie, const uint8_t *ftie)
{
    const auto &f = ic->ic_ft;
    return (f.phase == FT_FOUR_WAY || f.phase == FT_CONNECTED) &&
        same_ie(f.mdie, mdie) && same_ie(f.ftie, ftie) &&
        response_rsn(ic, ni, rsn, ni->ni_pmkid, true);
}
