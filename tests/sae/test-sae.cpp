#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cassert>
#include <cstdlib>
#include <initializer_list>
#include <cerrno>
#include "host-hmac.hpp"
#include <sys/types.h>
#include "sha-driver.inc"

// IEEE Std 802.11-2020 Annex J.10, as used in hostap common_module_tests.c.
static const uint8_t addr1[] = {
    0x4d, 0x3f, 0x2f, 0xff, 0xe3, 0x87,
};
static const uint8_t addr2[] = {
    0xa5, 0xd8, 0xaa, 0x95, 0x8e, 0x3c,
};
static const uint8_t local_rand[] = {
    0x99, 0x24, 0x65, 0xfd, 0x3d, 0xaa, 0x3c, 0x60, 0xaa, 0x65, 0x65, 0xb7,
    0xf6, 0x2a, 0x2a, 0x7f, 0x2e, 0x12, 0xdd, 0x12, 0xf1, 0x98, 0xfa, 0xf4,
    0xfb, 0xed, 0x89, 0xd7, 0xff, 0x1a, 0xce, 0x94,
};
static const uint8_t local_mask[] = {
    0x95, 0x07, 0xa9, 0x0f, 0x77, 0x7a, 0x04, 0x4d, 0x6a, 0x08, 0x30, 0xb9,
    0x1e, 0xa3, 0xd5, 0xdd, 0x70, 0xbe, 0xce, 0x44, 0xe1, 0xac, 0xff, 0xb8,
    0x69, 0x83, 0xb5, 0xe1, 0xbf, 0x9f, 0xb3, 0x22,
};
static const uint8_t local_commit[] = {
    0x13, 0x00, 0x2e, 0x2c, 0x0f, 0x0d, 0xb5, 0x24, 0x40, 0xad, 0x14, 0x6d,
    0x96, 0x71, 0x14, 0xce, 0x00, 0x5c, 0xe1, 0xea, 0xb0, 0xaa, 0x2c, 0x2e,
    0x5c, 0x28, 0x71, 0xb7, 0x74, 0xf6, 0xc2, 0x57, 0x5c, 0x65, 0xd5, 0xad,
    0x9e, 0x00, 0x82, 0x97, 0x07, 0xaa, 0x36, 0xba, 0x8b, 0x85, 0x97, 0x38,
    0xfc, 0x96, 0x1d, 0x08, 0x24, 0x35, 0x05, 0xf4, 0x7c, 0x03, 0x53, 0x76,
    0xd7, 0xac, 0x4b, 0xc8, 0xd7, 0xb9, 0x50, 0x83, 0xbf, 0x43, 0x82, 0x7d,
    0x0f, 0xc3, 0x1e, 0xd7, 0x78, 0xdd, 0x36, 0x71, 0xfd, 0x21, 0xa4, 0x6d,
    0x10, 0x91, 0xd6, 0x4b, 0x6f, 0x9a, 0x1e, 0x12, 0x72, 0x62, 0x13, 0x25,
    0xdb, 0xe1,
};
static const uint8_t peer_commit[] = {
    0x13, 0x00, 0x59, 0x1b, 0x96, 0xf3, 0x39, 0x7f, 0xb9, 0x45, 0x10, 0x08,
    0x48, 0xe7, 0xb5, 0x50, 0x54, 0x3b, 0x67, 0x20, 0xd8, 0x83, 0x37, 0xee,
    0x93, 0xfc, 0x49, 0xfd, 0x6d, 0xf7, 0xe0, 0x8b, 0x52, 0x23, 0xe7, 0x1b,
    0x9b, 0xb0, 0x48, 0xd3, 0x87, 0x3f, 0x20, 0x55, 0x69, 0x53, 0xa9, 0x6c,
    0x91, 0x53, 0x6f, 0xd8, 0xee, 0x6c, 0xa9, 0xb4, 0xa6, 0x8a, 0x14, 0x8b,
    0x05, 0x6a, 0x90, 0x9b, 0xe0, 0x3e, 0x83, 0xae, 0x20, 0x8f, 0x60, 0xf8,
    0xef, 0x55, 0x37, 0x85, 0x80, 0x74, 0xdb, 0x06, 0x68, 0x70, 0x32, 0x39,
    0x98, 0x62, 0x99, 0x9b, 0x51, 0x1e, 0x0a, 0x15, 0x52, 0xa5, 0xfe, 0xa3,
    0x17, 0xc2,
};
static const uint8_t kck[] = {
    0x1e, 0x73, 0x3f, 0x6d, 0x9b, 0xd5, 0x32, 0x56, 0x28, 0x73, 0x04, 0x33,
    0x88, 0x31, 0xb0, 0x9a, 0x39, 0x40, 0x6d, 0x12, 0x10, 0x17, 0x07, 0x3a,
    0x5c, 0x30, 0xdb, 0x36, 0xf3, 0x6c, 0xb8, 0x1a,
};
static const uint8_t pmk[] = {
    0x4e, 0x4d, 0xfa, 0xb1, 0xa2, 0xdd, 0x8a, 0xc1, 0xa9, 0x17, 0x90, 0xf9,
    0x53, 0xfa, 0xaa, 0x45, 0x2a, 0xe5, 0xc6, 0x87, 0x3a, 0xb7, 0x5b, 0x63,
    0x60, 0x5b, 0xa6, 0x63, 0xf8, 0xa7, 0xfe, 0x59,
};
static const uint8_t pmkid[] = {
    0x87, 0x47, 0xa6, 0x00, 0xee, 0xa3, 0xf9, 0xf2, 0x24, 0x75, 0xdf, 0x58,
    0xca, 0x1e, 0x54, 0x98,
};

struct Packet { size_t len; uint8_t bytes[2048]; };
using mbuf_t = Packet *;
#include "ieee80211_sae.h"
struct ieee80211_frame { uint8_t hdr[10], i_addr2[6], tail[8]; };
struct ieee80211com {
    uint8_t ic_myaddr[6], ic_psk[32];
    char ic_sae_password[64];
    uint8_t ic_sae_password_len, ic_sae_identifier[254], ic_sae_identifier_len;
    unsigned commits;
    int ic_assoc_status, ic_rsngroupmgmtcipher, state, transition;
    unsigned confirms;
};
struct ieee80211_node {
    ieee80211_sae *ni_sae;
    uint8_t ni_bssid[6], ni_pmk[32], ni_pmkid[16];
    int ni_flags, ni_rsngroupmgmtcipher;
    int ni_rsnakms = 0x10;
    uint8_t ni_essid[32], ni_esslen, ni_rsnxe[18];
    bool ni_sae_h2e_only, ni_sae_pk, ni_sae_pk_required;
};
struct ieee80211_pmk { uint8_t pmk_pmkid[16]; } cache;
#define IEEE80211_AKM_SAE 0x10
#define ieee80211_pmksa_add(...) (&cache)
#define IEEE80211_FC0_SUBTYPE_AUTH 0xb0
#define ieee80211_new_state(ic,s,arg) do { (ic)->state = (s); (ic)->transition = (arg); } while (0)
#define IEEE80211_SEND_MGMT(ic,ni,t,seq) do { \
    assert((t) == IEEE80211_FC0_SUBTYPE_AUTH && ((seq) == 2 || (seq) == 1)); \
    if ((seq) == 2) ++(ic)->confirms; else ++(ic)->commits; \
} while (0)
#define IEEE80211_S_ASSOC 3
#define IEEE80211_NODE_PMK 0x0100
#define IEEE80211_NODE_PMKID 0x0200
#define IEEE80211_NODE_MFP 0x0080
#define IEEE80211_CIPHER_BIP 0x20
#define IEEE80211_AUTH_ALG_SAE 3
#define IEEE80211_STATUS_SUCCESS 0
#define IEEE80211_STATUS_UNSPECIFIED 1
#define IEEE80211_PMK_LEN 32
#define IEEE80211_PMKID_LEN 16
#define XYLog(...) ((void)0)
#define mbuf_allocpacket(a,n,c,p) ((*(p) = new Packet{}), 0)
#define mbuf_pkthdr_setlen(m,n) ((void)0)
#define mbuf_setlen(m,n) ((m)->len=(n))
#define mbuf_len(m) ((m)->len)
#define mtod(m,t) reinterpret_cast<t>((m)->bytes)
#define LE_WRITE_2(p,v) do { (p)[0]=(v)&255; (p)[1]=(v)>>8; } while(0)
#define LE_READ_2(p) ((p)[0] | ((p)[1]<<8))
static int fail_after = -1;
static void *test_alloc(size_t len) {
    if (fail_after >= 0 && fail_after-- == 0) return nullptr;
    return std::malloc(len);
}
#define malloc(n,...) test_alloc(n)
#define explicit_bzero(p,n) memset(p,0,n)
static bool fixtures;
static unsigned draws;
static void test_draw(void *out, size_t n) {
    if (fixtures) {
        ++draws;
        for (size_t i = 0; i < n; ++i)
            static_cast<uint8_t *>(out)[i] = (draws * 17 + i * 7) & 255;
        return;
    }
    assert(n == 32 && draws < 2);
    auto value = draws++ ? local_mask : local_rand;
    for (size_t i = 0; i < n; ++i)
        static_cast<uint8_t *>(out)[i] = value[i];
}
#define arc4random_buf test_draw
#include "sae-driver.inc"

static void receive_commit(ieee80211com &ic, ieee80211_node &ni, Packet &rx) {
    rx.len = sizeof(ieee80211_frame) + 6 + sizeof(peer_commit);
    memcpy(rx.bytes + 10, addr2, sizeof(addr2));
    memcpy(rx.bytes + 30, peer_commit, sizeof(peer_commit));
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 0);
    assert(ic.state == 0 && ic.confirms == 1);
    assert(ni.ni_sae->state == SAE_STATE_CONFIRMED);
    assert(!memcmp(ni.ni_sae->kck, kck, sizeof(kck)));
    assert(!memcmp(ni.ni_sae->pmk, pmk, sizeof(pmk)));
}

#include "sae-peer.hpp"

int main(int argc, char **argv) {
    if (argc > 2) return peer_test(argc, argv);
    if (argc > 1) {
        using namespace sae_crypto;
        Curve c = {};
        assert(c.init(19));
        uint8_t input[64], result[32];
        while (fread(input, sizeof(input), 1, stdin) == 1) {
            Integer number = {};
            br_i31_decode_reduce(number.v, input, sizeof(input), c.params->p);
            br_i31_encode(result, sizeof(result), number.v);
            fwrite(result, sizeof(result), 1, stdout);
        }
        return 0;
    }
    ieee80211com ic{};
    ieee80211_node ni{};
    memcpy(ic.ic_myaddr, addr1, sizeof(addr1));
    memcpy(ni.ni_bssid, addr2, sizeof(addr2));
    strcpy(ic.ic_sae_password, "mekmitasdigoat");
    ic.ic_sae_password_len = strlen(ic.ic_sae_password);
    ni.ni_sae_pk_required = true;
    ni.ni_rsnxe[1] = 1;
    for (unsigned flags : {0, 0x20, 0x60}) {
        ni.ni_rsnxe[2] = flags;
        assert(ieee80211_sae_start(&ic, &ni) == EINVAL && !ni.ni_sae);
    }
    ni.ni_sae_pk_required = false;
    memset(ni.ni_rsnxe, 0, sizeof(ni.ni_rsnxe));
    for (int step = 0; step < 2; ++step) {
        fail_after = step;
        assert(ieee80211_sae_start(&ic, &ni) != 0 && !ni.ni_sae);
        assert(!ni.ni_flags && !ic.state && !ic.confirms);
    }
    assert(ieee80211_sae_start(&ic, &ni) == 0);
    auto commit = ieee80211_sae_build_commit(&ic, &ni);
    assert(commit && commit->len == 6 + sizeof(local_commit));
    assert(!memcmp(commit->bytes + 6, local_commit, sizeof(local_commit)));
    delete commit;

    // Ignore a different sender, a truncated message and our own Commit.
    Packet rx{};
    rx.len = 30 + sizeof(peer_commit);
    memcpy(rx.bytes + 10, addr1, sizeof(addr1));
    memcpy(rx.bytes + 30, peer_commit, sizeof(peer_commit));
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 0);
    assert(!ni.ni_sae->have_peer_commit && !ic.confirms);
    memcpy(rx.bytes + 10, addr2, sizeof(addr2));
    --rx.len;
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 0);
    assert(!ni.ni_sae->have_peer_commit && !ic.confirms);
    ++rx.len;
    memcpy(rx.bytes + 30, local_commit, sizeof(local_commit));
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 0);
    assert(!ni.ni_sae->have_peer_commit && !ic.confirms);

    memcpy(rx.bytes + 30, peer_commit, sizeof(peer_commit));
    fail_after = 0;
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 0);
    assert(!ni.ni_sae->have_peer_commit && !ni.ni_flags && !ic.confirms);
    receive_commit(ic, ni, rx);
    // A repeat from this peer requests another Confirm without associating.
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 0);
    assert(ic.confirms == 2 && ic.state == 0);
    assert(!memcmp(ni.ni_sae->kck, kck, sizeof(kck)));
    auto confirm = ieee80211_sae_build_confirm(&ic, &ni);
    uint8_t msg[194] = {1, 0}, token[32];
    memcpy(msg + 2, local_commit + 2, 96);
    memcpy(msg + 98, peer_commit + 2, 96);
    CCHmac(kCCHmacAlgSHA256, kck, sizeof(kck), msg, sizeof(msg), token);
    assert(confirm && confirm->len == 40);
    assert(!memcmp(confirm->bytes + 8, token, sizeof(token)));
    delete confirm;

    memcpy(msg + 2, peer_commit + 2, 96);
    memcpy(msg + 98, local_commit + 2, 96);
    rx.len = 64;
    LE_WRITE_2(rx.bytes + 30, 1);
    CCHmac(kCCHmacAlgSHA256, kck, sizeof(kck), msg, sizeof(msg), rx.bytes + 32);
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 2, 0);
    assert(ic.state == IEEE80211_S_ASSOC && ic.transition == IEEE80211_FC0_SUBTYPE_AUTH);
    assert(ni.ni_flags == (IEEE80211_NODE_PMK | IEEE80211_NODE_PMKID | IEEE80211_NODE_MFP));
    assert(!memcmp(ni.ni_pmk, pmk, sizeof(pmk)));
    assert(!memcmp(ni.ni_pmkid, pmkid, sizeof(pmkid)));
    assert(!memcmp(cache.pmk_pmkid, pmkid, sizeof(pmkid)));
    ieee80211_sae_free(&ni);

    draws = 0;
    ic.state = ic.transition = ic.confirms = 0;
    ni.ni_flags = 0;
    cache = {};
    assert(ieee80211_sae_start(&ic, &ni) == 0);
    receive_commit(ic, ni, rx);
    rx.len = 64;
    memset(rx.bytes + 30, 0, 34);
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 2, 0);
    assert(!ic.state && !ic.transition && !ni.ni_flags);
    assert(ni.ni_sae->state == SAE_STATE_NOTHING);
    assert(ic.ic_assoc_status == IEEE80211_STATUS_UNSPECIFIED);
    ieee80211_sae_free(&ni);
    puts("PASS IEEE 802.11-2020 J.10 SAE Commit, KCK, PMK, Confirm and PMKID");
}
