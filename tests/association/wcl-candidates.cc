#include <cassert>
#include <initializer_list>
#include <sys/types.h>
#include "AirportMtkWlan/WCL/WCL.hpp"

using namespace AirportWCL;

// Model only the node storage and HAL callouts used by the production code.
#define AIRPORT_WCL
#define IEEE80211_STA_ONLY
#define XYLog(...)
#define DPRINTF(...)
#define RB_MIN(type, root) (*(root))
#define RB_NEXT(type, root, ni) ((ni)->next)
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_ADDR_EQ(a, b) (!memcmp(a, b, 6))
#define IEEE80211_ADDR_COPY(a, b) memcpy(a, b, 6)
#define IEEE80211_IS_CHAN_2GHZ(ch) ((ch) <= 14)
#define IEEE80211_IS_CHAN_5GHZ(ch) ((ch) > 14)
#define IEEE80211_SEND_MGMT(ic, ni, type, seq) submit(ic, ni, type, seq)
#define MWX_DEV_LOG(...)
#define ieee80211_new_state(ic, state, mgt) ((ic)->ic_newstate(ic, state, mgt))
#define ISSET(x, y) ((x) & (y))
#define isclr(active, ch) (!(active)[ch])
enum {
    IEEE80211_F_RSNON=1, IEEE80211_F_PSK=2, IEEE80211_F_MFPR=4,
    IEEE80211_F_DESBSSID=8, IEEE80211_F_BGSCAN=16, IEEE80211_F_WEPON=32,
    IEEE80211_F_AUTO_JOIN=64, IEEE80211_F_DISABLE_BG_AUTO_CONNECT=128,
    IEEE80211_C_MFP=1, IEEE80211_C_SCANALLBAND=2, IEEE80211_CHAN_ANYC=0,
    IEEE80211_CAPINFO_ESS=1, IEEE80211_CAPINFO_PRIVACY=2,
    IEEE80211_AKM_PSK=1, IEEE80211_AKM_SHA256_PSK=2, IEEE80211_AKM_SAE=4,
    IEEE80211_AKM_FT_SAE=8, IEEE80211_RSNCAP_MFPC=1, IEEE80211_RSNCAP_MFPR=2,
    IEEE80211_PROTO_RSN=1, IEEE80211_AES_CIPHERS=12, IEEE80211_CIPHER_WEP40=1,
    IEEE80211_CIPHER_TKIP=2, IEEE80211_CIPHER_WEP104=16, IEEE80211_CIPHER_USEGROUP=0,
    IEEE80211_NODE_ASSOCFAIL_ESSID=1, IEEE80211_NODE_ASSOCFAIL_BSSID=2,
    IEEE80211_NODE_ASSOCFAIL_CHAN=4, IEEE80211_NODE_ASSOCFAIL_IBSS=8,
    IEEE80211_NODE_ASSOCFAIL_PRIVACY=16, IEEE80211_NODE_ASSOCFAIL_BASIC_RATE=32,
    IEEE80211_NODE_ASSOCFAIL_WPA_PROTO=64, IEEE80211_RATE_BASIC=128,
    IEEE80211_RSSI_THRES_RATIO_5GHZ=1, IEEE80211_RSSI_THRES_5GHZ=1,
    IEEE80211_F_DONEGO=1, IEEE80211_F_DOSORT=2, IEEE80211_F_DOFRATE=4, IEEE80211_F_DODEL=8,
    IEEE80211_M_STA=1, IEEE80211_STA_BSS, IEEE80211_S_SCAN, IEEE80211_S_AUTH,
    IEEE80211_S_ASSOC, IEEE80211_S_RUN, IEEE80211_FC0_SUBTYPE_DEAUTH, IEEE80211_FC0_SUBTYPE_AUTH,
    IEEE80211_STATUS_UNSPECIFIED=1, IEEE80211_EVT_STA_ASSOC_DONE, FT_AUTHENTICATING,
    IFF_DEBUG=1, IEEE80211_STATUS_SUCCESS=0, IEEE80211_S_INIT=0,
    IEEE80211_AUTH_OPEN_REQUEST=1, IEEE80211_FC0_SUBTYPE_ASSOC_REQ,
    IEEE80211_FC0_SUBTYPE_REASSOC_REQ, FT_REASSOCIATING, SAE_STATE_COMMITTED, SAE_STATE_CONFIRMED
};
enum ieee80211_akm : unsigned {};
bool ieee80211_is_sae_akm(ieee80211_akm akm) {
    return akm == IEEE80211_AKM_SAE || akm == IEEE80211_AKM_FT_SAE;
}
struct ieee80211_sae { int state = SAE_STATE_COMMITTED, group = 19; };
constexpr int32_t kIOReturnError = static_cast<int32_t>(0xe00002bcU), kIOReturnSuccess = 0;
int ieee80211_debug = 0;
enum ieee80211_phymode { mode };
struct _ifnet { int if_flags = 0, if_timer = 0; };
struct ieee80211_node {
    ieee80211_sae *ni_sae = nullptr;
    ieee80211_node *next = nullptr;
    uint8_t ni_macaddr[6]{}, ni_bssid[6]{}, ni_essid[32]{'x'}, ni_rsnxe[3]{};
    int ni_esslen = 1, ni_chan = 1, ni_rssi = 1, ni_capinfo = 3, ni_fails = 0, ni_assoc_fail = 0;
    int ni_rsnprotos = IEEE80211_PROTO_RSN, ni_rsnakms = IEEE80211_AKM_SAE;
    int ni_rsncaps = IEEE80211_RSNCAP_MFPC, ni_rsncipher = 4, ni_rsnciphers = 4;
    int ni_rsngroupcipher = 4, ni_rsngroupmgmtcipher = 1;
    bool ni_has_mde = false, ni_sae_h2e_only = false;
    ieee80211_node(uint8_t id = 0, int channel = 1, int signal = 20) : ni_chan(channel), ni_rssi(signal) {
        ni_macaddr[0] = ni_bssid[0] = 2;
        ni_macaddr[5] = ni_bssid[5] = id;
    }
};
struct ieee80211com {
    _ifnet ic_if;
    JoinCandidates ic_wcl_candidates{};
    bool ic_wcl_join_requested = true, ic_auth_comeback_pending = false, ic_auth_comeback_retried = false;
    bool ic_wcl_auth_completed = false;
    int ic_opmode = IEEE80211_M_STA, ic_state = IEEE80211_S_SCAN, ic_mgt_timer = 0;
    int ic_flags = IEEE80211_F_RSNON | IEEE80211_F_DESBSSID;
    int ic_caps = IEEE80211_C_SCANALLBAND | IEEE80211_C_MFP;
    int ic_des_chan = 0, ic_des_esslen = 1, ic_max_rssi = 0, ic_bgscan_timeout = 0;
    int ic_rsnprotos = IEEE80211_PROTO_RSN, ic_rsnakms = IEEE80211_AKM_SAE;
    int ic_rsnciphers = IEEE80211_AES_CIPHERS, ic_sae_password_len = 8, ic_sae_identifier_len = 0;
    uint8_t ic_des_essid[32]{'x'}, ic_des_bssid[6]{}, ic_chan_active[256]{};
    struct { bool permits(const uint8_t *, int, bool, int) const { return true; } } ic_transition;
    struct { int phase = 0; } ic_ft;
    struct { bool hold = false; bool holdRetries() const { return hold; } } ic_assoc_wait;
    unsigned enqueued[3]{}, ftFallbacks = 0;
    bool queueFull = false;
    uint16_t ic_assoc_status = 0;
    ieee80211_phymode ic_curmode = mode;
    ieee80211_node *ic_tree = nullptr, *ic_bss = nullptr;
    bool (*ic_node_checkrssi)(ieee80211com *, ieee80211_node *) =
        [](ieee80211com *, ieee80211_node *) { return true; };
    void (*ic_node_copy)(ieee80211com *, ieee80211_node *, ieee80211_node *) =
        [](ieee80211com *, ieee80211_node *to, ieee80211_node *from) { *to = *from; };
    int queued = 0, scans = 0, scanError = 0;
    int (*ic_newstate)(ieee80211com *, int, int) = [](ieee80211com *ic, int state, int) {
        ic->queued = state;
        if (state != IEEE80211_S_SCAN) return 0;
        ++ic->scans;
        return ic->scanError;
    };
    bool joinPending = true, assocNotified = false, joinDeferred = false, wclStopping = false;
    bool replaceOnFailure = false;
    unsigned notifications = 0, failures = 0;
    uint8_t joinBSSID[6]{};
    uint8_t wire[28]{};
    void postMessage(int code, void *data, size_t size, bool notify) {
        assert(code == 211 && size == sizeof(wire) && notify);
        ++notifications;
        memcpy(wire, data, size);
        if (replaceOnFailure) {
            assert(!ic_wcl_join_requested && !ic_wcl_candidates.count);
            joinPending = ic_wcl_join_requested = true;
            ic_wcl_candidates.append(joinBSSID, 36);
        }
    }
    void finishWCLJoin(int status, int reason, int driverStatus) {
        assert(status && status == (wire[0] | wire[1] << 8));
        assert(reason == 0 && driverStatus == kIOReturnError);
        assert(!memcmp(joinBSSID, wire + 5, sizeof(joinBSSID)));
        ++failures;
        joinPending = ic_wcl_join_requested = false;
    }
    // Independent wire oracle. Using sizeof(AssociationEvent) or reading its
    // fields here would silently accept the old 16-byte layout.
    void checkWire(const uint8_t *peer, uint16_t status, bool authValid, int32_t auth, int32_t assoc) {
        uint8_t expected[28]{};
        memcpy(expected, &status, 2);
        expected[4] = authValid;
        memcpy(expected + 5, peer, 6);
        memcpy(expected + 12, &auth, 4);
        memcpy(expected + 20, &assoc, 4);
        assert(!memcmp(wire, expected, sizeof(expected)));
    }
    void handle(int code, void *data);
    void (*ic_event_handler)(ieee80211com *, int, void *) =
        [](ieee80211com *ic, int code, void *data) { ic->handle(code, data); };
};
#include "result.inc"
void ieee80211com::handle(int code, void *data) {
    auto *ic = this;
    switch (code) {
#include "completion.inc"
    }
}
int ieee80211_chan2ieee(ieee80211com *, int ch) { return ch; }
ieee80211_phymode ieee80211_chan2mode(ieee80211com *, int) { return mode; }
void ieee80211_setmode(ieee80211com *, ieee80211_phymode) {}
void ieee80211_free_node(ieee80211com *, ieee80211_node *) {}
int ieee80211_node_cmp(ieee80211_node *a, ieee80211_node *b) { return a == b ? 0 : 1; }
void ieee80211_node_newstate(ieee80211_node *, int) {}
void ieee80211_choose_rsnparams(ieee80211com *) {}
int ieee80211_fix_rate(ieee80211com *, ieee80211_node *, int) { return 0; }
bool ieee80211_is_bip_cipher(int value) { return value == 1; }
bool ieee80211_is_aes_cipher(int value) { return value & IEEE80211_AES_CIPHERS; }
void timeout_del(int *) {}
ieee80211_node *ieee80211_find_node(ieee80211com *ic, const uint8_t *) { return ic->ic_tree; }
void ieee80211_deselect_ess(ieee80211com *) { assert(false); }
void ieee80211_node_join_bss(ieee80211com *, ieee80211_node *, int = 0);
#include "retry.inc"
// Model successful management enqueue, including the timer rearm in ieee80211_send_mgmt.
static int submit(ieee80211com *ic, ieee80211_node *ni, int, int) {
    if (ic->queueFull) return 1;
    assert(ni == ic->ic_bss && ni->ni_bssid[5] < 3);
    ++ic->enqueued[ni->ni_bssid[5]];
    ic->ic_mgt_timer = IEEE80211_TRANS_WAIT;
    return 0;
}
static void ieee80211_ft_rx_auth(ieee80211com *ic, ieee80211_node *, void *, int, int) {
    ++ic->ftFallbacks;
}
#include "selection.inc"

static void transition(ieee80211com *ic, int nstate) {
    const int ostate = ic->ic_state;
    auto *ni = ic->ic_bss;
#include "transition.inc"
    if (nstate == IEEE80211_S_RUN) {
#include "run.inc"
    }
}
static void reject(ieee80211com *ic, uint16_t status) {
    auto *ni = ic->ic_bss;
#include "reject.inc"
}

static void candidateRetries() {
    enum Scenario { Silent, Refused, BothSilent, AuthSilent, FullQueue, Comeback, Single, FtAuth };
    for (auto scenario : {Silent, Refused, BothSilent, AuthSilent, FullQueue, Comeback, Single, FtAuth}) {
        ieee80211_node a(1, 6), b(2, 36), active;
        ieee80211_sae sae;
        a.next = &b;
        a.ni_sae = b.ni_sae = &sae;
        ieee80211com state{};
        auto *ic = &state;
        ic->ic_tree = &a;
        ic->ic_bss = &active;
        ic->ic_chan_active[6] = ic->ic_chan_active[36] = true;
        memcpy(ic->ic_des_bssid, a.ni_bssid, 6);
        auto &list = ic->ic_wcl_candidates;
        list.append(a.ni_bssid, 6);
        if (scenario != Single) list.append(b.ni_bssid, 36);
        struct { uint32_t sc_assoc_gen = 1; } radio, *sc = &radio;
        mwx_mgmt_retry retry{};
        auto tick = [&] {
            // AirportItlwm::halDebugPollGated runs these in this order.
            ieee80211_watchdog(&ic->ic_if);
#include "poll.inc"
        };
        auto join = [&](ieee80211_node *expected) {
            auto *choice = ieee80211_node_choose_bss(ic, 0, nullptr);
            assert(choice == expected);
            ieee80211_node_join_bss(ic, choice);
            assert(ic->queued == IEEE80211_S_AUTH);
            transition(ic, IEEE80211_S_AUTH);
            assert(!submit(ic, &active, IEEE80211_FC0_SUBTYPE_AUTH, 1));
            if (scenario == AuthSilent && expected == &a) return;
            if (scenario == FtAuth) { ic->ic_ft.phase = FT_AUTHENTICATING; return; }
            transition(ic, IEEE80211_S_ASSOC);
            assert(!submit(ic, &active, IEEE80211_FC0_SUBTYPE_ASSOC_REQ, 0));
        };
        auto exhaust = [&] {
            // Stay silent until a state change, FT fallback or a terminal failure.
            ic->queued = -1;
            for (int i = 0; i < 2 * IEEE80211_TRANS_WAIT && ic->queued < 0 && !ic->ftFallbacks; ++i)
                tick();
        };
        join(&a);
        if (scenario == Comeback) {
            ic->ic_assoc_wait.hold = true;
            tick(); tick();
            assert(ic->enqueued[1] == 2 && !ic->scans);
            ic->ic_assoc_wait.hold = false;
            assert(!submit(ic, &active, IEEE80211_FC0_SUBTYPE_ASSOC_REQ, 0));
        }
        ic->queueFull = scenario == FullQueue;
        if (scenario == Refused) {
            reject(ic, 17);
        } else {
            const auto sent = ic->enqueued[1];
            exhaust();
            assert((ic->enqueued[1] > sent) == (scenario != FullQueue));
        }
        assert(!ic->notifications);
        if (scenario == Single) {
            assert(ic->queued == IEEE80211_S_INIT && !ic->scans);
            continue;
        }
        if (scenario == FtAuth) {
            assert(ic->ftFallbacks == 1 && !ic->scans && list.current(a.ni_bssid));
            continue;
        }
        assert(ic->scans == 1 && ic->queued == IEEE80211_S_SCAN && !ic->ic_mgt_timer);
        assert(!list.current(a.ni_bssid) && !ic->enqueued[2]);
        reject(ic, 17); // A late response cannot advance an already retired candidate.
        assert(ic->scans == 1 && !ic->notifications);
        ++sc->sc_assoc_gen;
        ic->queueFull = false;
        transition(ic, IEEE80211_S_SCAN);
        join(&b);
        assert(ic->enqueued[2] == 2 && list.current(b.ni_bssid));
        if (scenario == BothSilent) {
            exhaust();
            assert(ic->failures == 1 && !ic->joinPending);
            ic->checkWire(b.ni_bssid, IEEE80211_STATUS_UNSPECIFIED, true, 0, kIOReturnError);
        } else {
            transition(ic, IEEE80211_S_RUN);
            assert(!ic->failures && ic->assocNotified);
            ic->checkWire(b.ni_bssid, 0, true, 0, 0);
        }
        assert(!ieee80211_wcl_candidate_failed(ic, 17) && ic->notifications == 1);
    }
}

static void decode() {
    uint8_t bytes[0x2cc]{};
    bytes[0x10] = 1;
    bytes[0x15] = 0x10;
    bytes[0x1c] = 1;
    bytes[0x20] = 'x';
    bytes[0x44] = 8;
    bytes[0x48] = 10;
    memset(bytes + 0x50, 'x', 8);
    bytes[0xd4] = 2;
    bytes[0xd6] = 48;
    auto peer = [&](unsigned i, uint8_t first, uint8_t id, uint8_t channel) {
        uint8_t *p = bytes + 0x218 + 18 * i;
        p[4] = first; p[9] = id; p[16] = channel; p[17] = 0xc0;
    };
    JoinRequest j{};
    assert(!decodeJoin(bytes, sizeof(bytes), j)); // empty
    bytes[0x214] = 11;
    assert(!decodeJoin(bytes, sizeof(bytes), j));
    bytes[0x214] = 10;
    peer(0, 1, 1, 6);
    assert(!decodeJoin(bytes, sizeof(bytes), j)); // multicast or zero
    peer(2, 2, 7, 0); peer(3, 2, 7, 6); peer(9, 2, 9, 149);
    assert(decodeJoin(bytes, sizeof(bytes), j));
    assert(j.candidates.count == 2 && j.bssid[5] == 7 && j.channelSpec == 0xc006);
    assert(j.candidates.peers[1].bssid[5] == 9 && j.candidates.peers[1].channelSpec == 0xc095);
    assert(j.upperAuth == 0x1000 && j.keyLength == 8 && j.key[7] == 'x' && j.rsn[0] == 48);
    for (unsigned len = 0; len < sizeof(bytes); ++len) {
        assert(!decodeJoin(bytes, len, j));
        assert(!j.candidates.count && !j.keyLength && !j.key[0]);
    }
    for (unsigned i = 0; i < 10; ++i) peer(i, 2, uint8_t(i + 1), 36);
    assert(decodeJoin(bytes, sizeof(bytes), j) && j.candidates.count == 10);
    for (unsigned i = 0; i < 10; ++i) {
        const auto *addr = j.candidates.peers[i].bssid;
        assert(j.candidates.select(addr) && j.candidates.current(addr));
        assert(j.candidates.rejectCurrent() == (i < 9));
        assert(!j.candidates.current(addr) && !j.candidates.select(addr));
    }
    struct {
        unsigned ad_ssid_len = 1, ad_rsn_ie_len = 0, ad_auth_lower = 1, ad_auth_upper = 0, ad_flags = 0;
        uint8_t ad_ssid[32]{'x'}, ad_rsn_ie[257]{};
        struct { uint8_t octet[6]{}; } ad_bssid;
        struct { unsigned key_len = 0, key_cipher_type = 0, key_index = 0; uint8_t key[32]{}; } ad_key;
    } legacy;
    assert(decodeLegacyJoin(legacy, j) && !j.candidates.count && !j.bssid[0]);
}

static void associationEvents() {
    ieee80211_node ap;
    const uint8_t peer[] = {0x02, 0x31, 0x42, 0x53, 0x64, 0x75};
    memcpy(ap.ni_bssid, peer, sizeof(peer));
    ieee80211com ic{};
    ic.ic_bss = &ap;
    memcpy(ic.ic_des_bssid, peer, sizeof(peer));
    ic.ic_wcl_candidates.append(peer, 36);
    transition(&ic, IEEE80211_S_AUTH);
    transition(&ic, IEEE80211_S_ASSOC);
    auto refused = ic, replaced = ic, deferred = ic;
    // The response code and address must come from this event, even if a
    // previous attempt left a different ic_assoc_status in the controller.
    ic.ic_assoc_status = 0xffff;
    transition(&ic, IEEE80211_S_RUN);
    assert(ic.assocNotified && ic.notifications == 1 && !ic.failures);
    ic.checkWire(peer, 0, true, 0, 0);
    reject(&refused, 0x1234);
    reject(&refused, 17);
    assert(refused.notifications == 1 && refused.failures == 1);
    refused.checkWire(peer, 0x1234, true, 0, kIOReturnError);
    replaced.replaceOnFailure = true;
    reject(&replaced, 17);
    assert(replaced.notifications == 1 && !replaced.failures && replaced.joinPending &&
           replaced.ic_wcl_join_requested && replaced.ic_wcl_candidates.count == 1);
    deferred.joinDeferred = true;
    reject(&deferred, 17);
    assert(!deferred.notifications);

    // A legacy wildcard join and a reassociation with no fresh auth result.
    ieee80211com legacy{};
    legacy.ic_flags &= ~IEEE80211_F_DESBSSID;
    legacy.ic_bss = &ap;
    legacy.ic_state = IEEE80211_S_RUN;
    legacy.ic_wcl_auth_completed = true;
    transition(&legacy, IEEE80211_S_ASSOC);
    transition(&legacy, IEEE80211_S_RUN);
    assert(legacy.notifications == 1 && !memcmp(legacy.joinBSSID, peer, sizeof(peer)));
    legacy.checkWire(peer, 0, false, 0, 0);
}

int main() {
    decode();
    associationEvents();
    candidateRetries();
    ieee80211_node a(1, 6, 10), b(2, 149, 80), other(3, 36, 90), active;
    other.next = &b; b.next = &a;
    ieee80211com ic{};
    ic.ic_tree = &other; ic.ic_bss = &active;
    ic.ic_chan_active[6] = ic.ic_chan_active[36] = ic.ic_chan_active[149] = true;
    auto &list = ic.ic_wcl_candidates;
    list.append(a.ni_bssid, 0x1006); list.append(b.ni_bssid, 0xc095);
    auto usable = [&](unsigned ch) { return ic.ic_chan_active[ch]; };
    uint8_t mask[32]{};
    assert(list.takeScanChannels(mask, usable));
    assert(scanChannelSelected(mask, true, 6) && scanChannelSelected(mask, true, 149));
    assert(!scanChannelSelected(mask, true, 36) && !list.takeScanChannels(mask, usable));
    auto hints = list;
    hints.hintsUsed = false; hints.peers[1].channelSpec = 0;
    assert(!hints.takeScanChannels(mask, usable));
    hints.hintsUsed = false; hints.peers[1].channelSpec = 165;
    assert(!hints.takeScanChannels(mask, usable));
    auto choose = [&] { return ieee80211_node_choose_bss(&ic, 0, nullptr); };
    assert(choose() == &a); // WCL order beats tree order, RSSI and band preference.
    b.next = nullptr; assert(choose() == &b); b.next = &a;
    a.ni_rsncaps = 0; assert(choose() == &b); a.ni_rsncaps = IEEE80211_RSNCAP_MFPC;
    a.ni_rsnakms = IEEE80211_AKM_PSK; assert(choose() == &b); a.ni_rsnakms = IEEE80211_AKM_SAE;
    a.ni_rsnciphers = IEEE80211_CIPHER_TKIP; assert(choose() == &b); a.ni_rsnciphers = 4;
    a.ni_essid[0] = 'y'; assert(choose() == &b); a.ni_essid[0] = 'x';
    ic.ic_chan_active[6] = false; assert(choose() == &b); ic.ic_chan_active[6] = true;
    a.ni_fails = 1; assert(choose() == &b); a.ni_fails = 0;
    ieee80211_node_join_bss(&ic, &other);
    assert(!ic.queued && !list.selected);
    ieee80211_node_join_bss(&ic, choose());
    assert(ic.queued == IEEE80211_S_AUTH && list.current(a.ni_bssid));
    transition(&ic, IEEE80211_S_AUTH);
    ic.ic_mgt_timer = 1;
    ieee80211_watchdog(&ic.ic_if);
    assert(!ic.notifications && ic.scans == 1 && !list.current(a.ni_bssid));
    assert(ieee80211_wcl_candidate_failed(&ic, 17) && ic.scans == 1); // late reply
    assert(list.takeScanChannels(mask, usable) && scanChannelSelected(mask, true, 149));
    assert(!scanChannelSelected(mask, true, 6));
    transition(&ic, IEEE80211_S_SCAN);
    assert(choose() == &b);
    ieee80211_node_join_bss(&ic, choose());
    assert(!list.current(a.ni_bssid) && list.current(b.ni_bssid) && ic.ic_des_bssid[5] == 2);
    transition(&ic, IEEE80211_S_AUTH);
    auto authFailure = ic;
    authFailure.ic_newstate = [](ieee80211com *ic, int state, int) {
        ic->ic_bss = nullptr; // SCAN may already have retired the peer.
        transition(ic, state);
        return 0;
    };
    assert(ieee80211_wcl_candidate_failed(&authFailure, 13));
    assert(authFailure.notifications == 1 && authFailure.failures == 1);
    authFailure.checkWire(b.ni_bssid, 13, true, kIOReturnError, 0);
    transition(&ic, IEEE80211_S_ASSOC);
    auto exhausted = ic;
    exhausted.ic_newstate = authFailure.ic_newstate;
    assert(ieee80211_wcl_candidate_failed(&exhausted, 17));
    assert(exhausted.notifications == 1 && exhausted.failures == 1);
    exhausted.checkWire(b.ni_bssid, 17, true, 0, kIOReturnError);
    assert(!ieee80211_wcl_candidate_failed(&exhausted, 17) && exhausted.notifications == 1);
    auto ftInstall = ic;
    ftInstall.ic_state = IEEE80211_S_RUN;
    assert(ieee80211_wcl_candidate_failed(&ftInstall, 1));
    assert(ftInstall.failures == 1);
    ftInstall.checkWire(b.ni_bssid, 1, true, 0, kIOReturnError);
    ieee80211_wcl_assoc_result stale(&ic, &a, 0), current(&ic, &b, 0);
    ic.handle(IEEE80211_EVT_STA_ASSOC_DONE, &current); // not RUN yet
    assert(!ic.notifications);
    ic.ic_state = IEEE80211_S_RUN;
    ic.handle(IEEE80211_EVT_STA_ASSOC_DONE, &stale);
    assert(!ic.notifications);
    ic.handle(IEEE80211_EVT_STA_ASSOC_DONE, &current);
    ic.handle(IEEE80211_EVT_STA_ASSOC_DONE, &current);
    assert(ic.notifications == 1 && !ic.failures && !list.count);
    ic.checkWire(b.ni_bssid, 0, true, 0, 0);
    assert(!ieee80211_wcl_candidate_failed(&ic, 1));
    assert(choose() == &b); // success stays pinned, even on a later scan
    ic.ic_state = IEEE80211_S_AUTH;
    list.append(b.ni_bssid, 149);
    assert(!ieee80211_wcl_candidate_failed(&ic, 17)); // keep single-AP retries
    list.append(a.ni_bssid, 6); assert(list.select(b.ni_bssid));
    ic.ic_wcl_join_requested = false;
    assert(!choose() && !ieee80211_wcl_candidate_failed(&ic, 17));
    ic.ic_wcl_join_requested = true; ic.scanError = 5; ic.assocNotified = false;
    assert(ieee80211_wcl_candidate_failed(&ic, 17) && ic.failures == 1);
}
