#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#define le16toh(x) uint16_t(x)
#define le32toh(x) uint32_t(x)
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_NWID_LEN 32
#define GENMASK(high, low) ((UINT32_MAX >> (31 - (high))) & (UINT32_MAX << (low)))
#define htole16(x) uint16_t(x)
#define htole32(x) uint32_t(x)
#include "if_mwxreg.h"
#include "MtkMwxAwdlPeer.hpp"
#include "MtkMwxOffchannel.hpp"
#include <HAL/MtkAwdlAnnouncement.hpp>
using MwxOffchannel::Phase;

using IOReturn = int;
using OSObject = void;
using mbuf_t = void *;
constexpr int kIOReturnSuccess = 0, IFF_RUNNING = 1, MWX_FLAG_SCANNING = 1, MWX_FLAG_BGSCAN = 2;
struct Loop {
    template<typename F> void runAction(F f, void *owner, void *arg) { f(owner, arg, nullptr, nullptr, nullptr); }
};
struct InterruptHandle { Loop *workloop; };
using pci_intr_handle_t = InterruptHandle *;
struct Controller {
    uint32_t count = 0;
    std::string step;
    void setProperty(const char *key, uint32_t value, unsigned) {
        assert(!strcmp(key,"MtkAwdlMcuTimeouts")); count = value;
    }
    void setProperty(const char *key, const char *value) {
        assert(!strcmp(key,"MtkAwdlMcuLastTimeoutStep")); step = value;
    }
};
struct IOLock {};
static void IOLockLock(IOLock *) {}
static void IOLockUnlock(IOLock *) {}
struct mwx_softc {
    IOLock *sc_mcu_lock = nullptr;
    struct Wait { int mcu_done; mbuf_t mcu_m; uint32_t mcu_int; uint32_t mcu_cmd; int mcu_error; uint8_t mcu_state; } sc_mcu_wait[16]{};
    unsigned sc_mcu_timeouts = 0, sc_awdl_mcu_timeouts = 0;
    uint16_t sc_offchan_late_mask = 0;
    uint64_t sc_offchan_late_until[16]{};
    uint8_t sc_awdl_late_seq = 0;
    uint32_t sc_mcu_seq = 0;
    Controller *sc_awdl_controller;
    uint64_t sc_awdl_peer_retry_us = 0;
    bool sc_awdl_waiting_retry = false;
    bool sc_fw_loaded = true, sc_memh = true, sc_awdl_want_dev = true, sc_awdl_dev_active = true;
    bool sc_suspended = false, sc_detaching = false, sc_resetting = false, sc_hard_reset = false;
    int sc_stopping = 0;
    bool sc_awdl_peer_quarantined = false, sc_awdl_peer_busy = false;
    unsigned sc_ns_state = 4, sc_flags = 0;
    uint8_t sc_awdl_mac[6]{};
    int sc_nswq = 0, sc_awdl_peer_task = 0, sc_awdl_ba_task = 0;
    bool sc_awdl_tx_amsdu = false;
    MwxOffchannel::State sc_offchan{};
    struct {
        MtkAwdl::BaRequest request;
        uint8_t mac[6];
        uint8_t channel;
        bool valid;
    } sc_awdl_pending_rx_ba{};
    struct ieee80211_node { int unused = 0; };
    struct { unsigned ic_state = 4, ic_caps = 0; ieee80211_node *ic_bss = nullptr; struct { uint16_t tx_mcs_80 = 0xfffa; } ic_he_mcs_nss_supp; struct { unsigned if_flags = IFF_RUNNING; } ic_if; } sc_ic;
    struct { uint8_t num_streams = 2, antenna_mask = 3; } sc_capa;
    struct { uint8_t wmm_idx = 0; struct { ieee80211_node ni; } vif_mn; } sc_vif;
    MwxAwdlPeer::StationConfig sc_awdl_station_config{};
    MwxAwdlPeer::HeLink sc_awdl_he{};
    pci_intr_handle_t sc_ih;
    MwxAwdlPeer::Slot sc_awdl_peer{};
    MtkAwdl::RxReorder<MtkAwdl::ReorderEntry<mbuf_t>> sc_awdl_reorder[MwxAwdlPeer::rxBaTids]{};
    MwxAwdlPeer::ChannelWidth sc_awdl_width{CMD_CBW_80MHZ,155};
    uint8_t sc_awdl_peer_requested[6] = {2,1,2,3,4,5};
    uint8_t sc_awdl_peer_requested_channel = 157, sc_awdl_tx_channel = 157;
    MtkAwdl::AnnouncementCompletions sc_awdl_completions{};
    bool sc_awdl_peer_wtbl_prera_valid = false;
    uint32_t sc_awdl_peer_wtbl_prera[16]{};
    bool sc_offchan_bgscan = false;
};
static constexpr unsigned IEEE80211_C_HE = 0x200000;
static constexpr unsigned IEEE80211_S_RUN = 4;
static unsigned delbaSent = 0;
static int mwx_awdl_ba_send(mwx_softc *, mwx_softc::ieee80211_node *, const uint8_t *, size_t, uint8_t = 0) {
    ++delbaSent;
    return 0;
}
static unsigned sent, failAt, rejectAt, resets;
static std::vector<std::vector<uint8_t>> requests;
static uint64_t now;
static uint64_t mwx_now_us() { return now; }
static uint32_t mwx_read(mwx_softc *, uint32_t) { return 0; }
static void mwx_write(mwx_softc *, uint32_t, uint32_t) {}
static void mwx_reset(mwx_softc *) { ++resets; }
static unsigned sleptMs;
static void tsleep_nsec(void *, int, const char *, uint64_t ns) {
    // Simulate an early wake during a custom deadline.
    if (ns > 100000000) ns = 100000000;
    sleptMs += unsigned(ns / 1000000);
    now += ns / 1000;
}
static void m_freem(mbuf_t) {}
static void mwx_awdl_rx_free_chain(mbuf_t) {}
static void mwx_awdl_amsdu_drop_tid(mwx_softc *, uint8_t) {}
static void mwx_awdl_rx_deliver(mwx_softc *, mbuf_t, uint8_t, uint64_t = 0) {}
static void IOLog(const char *, ...) {}
static void mwx_awdl_peer_unlock(mwx_softc *sc) { sc->sc_awdl_peer_busy = false; }
static void mwx_awdl_peer_error(mwx_softc *, MwxAwdlPeer::Failure e) { assert(e.code == ETIMEDOUT); }
static uint8_t mwx_mcu_next_seq(mwx_softc *);
static int mwx_mcu_send_msg(mwx_softc *sc, uint32_t, void *payload, size_t len, int *seq) {
    ++sent;
    *seq = mwx_mcu_next_seq(sc);
    const auto *p = static_cast<uint8_t *>(payload);
    requests.emplace_back(p, p+len);
    sc->sc_mcu_wait[*seq] = {sent != failAt, nullptr, sent == rejectAt ? 0xc00000bbU : 0, 0, 0, 1};
    return 0;
}
#define KASSERT(x) assert(x)
#define nitems(x) int(sizeof(x) / sizeof(x[0]))
#define DEVNAME(sc) "test"
#define MSEC_TO_NSEC(x) (uint64_t(x) * 1000000)
#define MTK_NATIVE_AWDL 1
#define MTK_AWDL_HAL 1
#define AIRPORT_WCL 1
#define __IO80211_TARGET __MAC_26_0
static uint32_t mwx_awdl_send_command(mwx_softc *, uint32_t, void *, size_t, const char *, bool * = nullptr);
struct mbuf { std::vector<uint8_t> bytes; };
#define mtod(m,t) reinterpret_cast<t>((m)->bytes.data())
static size_t mbuf_len(mbuf *m) { return m->bytes.size(); }
static size_t mbuf_pkthdr_len(mbuf *m) { return m->bytes.size(); }
static void task_add(int, int *pending) { ++*pending; }
int mwx_mcu_wait_resp_int(mwx_softc *, uint32_t, int, uint32_t *, bool, unsigned = 0);
#include "mcu.inc"

static void testHeTransactions() {
    using namespace MwxAwdlPeer;
    Loop loop; InterruptHandle ih{&loop};
    for (unsigned reject : {0u,1u,3u,4u,7u}) {
        mwx_softc sc{}; Controller ctl;
        sc.sc_ih = &ih; sc.sc_awdl_controller = &ctl;
        sc.sc_ic.ic_caps = IEEE80211_C_HE;
        auto &he = sc.sc_awdl_he;
        he.enabled = true;
        he.observedChannel = 157;
        memcpy(he.observedMac, sc.sc_awdl_peer_requested, 6);
        he.caps.rxMcs = 0xfffa;
        he.caps.mac[0] = IEEE80211_HE_MAC_CAP0_HTC_HE;
        he.caps.phy[0] = 0xfe; he.caps.phy[1] = IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD;
        he.caps.phy[7] = 0xff;
        failAt = sent = 0; rejectAt = reject; requests.clear();
        mwx_awdl_peer_task(&sc);
        assert(sc.sc_awdl_peer.active && !sc.sc_hard_reset && !resets && !ctl.count);
        assert(he.active == !reject && he.ready == (!reject || reject == 7));
        assert(he.fixedMcs == (reject ? 0 : 11));
        assert(he.seen(sc.sc_awdl_peer.mac,157));
        uint8_t legacy[staRequestMax];
        auto len = buildStationRequest(legacy,he.observedMac,157,true,StationUpdate::Associate,sc.sc_awdl_width);
        if (reject) {
            assert(he.fallback(he.observedMac,157));
            assert(requests.back().size() == len && !memcmp(requests.back().data(),legacy,len));
            if (reject != 7) {
                auto basic = makeBssRequest(he.observedMac,157,0,true);
                assert(requests[reject].size() == sizeof(basic));
                assert(!memcmp(requests[reject].data(),&basic,sizeof(basic)));
            }
            continue;
        }
        assert(requests.size() == 7);
        assert(requests[5].size() == len && !memcmp(requests[5].data(),legacy,len));
        auto basic = makeBssRequest(he.observedMac,157,0,true,true);
        assert(basic.basic.phymode == 0xb1 && !memcmp(requests[0].data(),&basic,sizeof(basic)));
        auto basic24 = makeBssRequest(he.observedMac,6,0,true,true);
        assert(basic24.basic.phymode == 0x4e);
        const uint8_t bss[] = {1,0,0,0, UNI_BSS_INFO_HE_BASIC,0,16,0, 0xff,3,4,0, 0xfa,0xff,0xff,0xff,0xff,0xff,0,0};
        const uint8_t color[] = {1,0,0,0, UNI_BSS_INFO_BSS_COLOR,0,8,0,0,0,0,0};
        assert(requests[2] == std::vector<uint8_t>(bss,bss+sizeof(bss)));
        assert(requests[3] == std::vector<uint8_t>(color,color+sizeof(color)));
        const auto &sta = requests.back();
        assert(sta.size() == len + sizeof(sta_rec_he) + sizeof(sta_rec_he_v2));
        unsigned heRecords = 0;
        for (size_t pos = sizeof(sta_req_hdr); pos < sta.size();) {
            const uint8_t *p = sta.data()+pos;
            const auto tag = ItlAWDL::read16(p), size = ItlAWDL::read16(p+2);
            assert(size >= 4 && size <= sta.size()-pos);
            if (tag == STA_REC_PHY) assert(p[offsetof(sta_rec_phy,phy_type)] & PHY_TYPE_BIT_HE);
            if (tag == STA_REC_HE) {
                sta_rec_he v; assert(size == sizeof(v)); memcpy(&v,p,size);
                assert(v.he_cap & STA_REC_HE_CAP_LDPC); assert(v.he_cap & STA_REC_HE_CAP_HTC);
                assert(v.max_nss_mcs[0] == 0xfffa && v.max_nss_mcs[1] == 0xffff && v.max_nss_mcs[2] == 0xffff);
                assert(v.pkt_ext == 2); ++heRecords;
            }
            if (tag == STA_REC_HE_V2) {
                sta_rec_he_v2 v; assert(size == sizeof(v)); memcpy(&v,p,size);
                assert(v.he_mac_cap[0] == he.caps.mac[0] && v.he_phy_cap[0] == 0x44 && v.he_phy_cap[7] == 0x3f);
                assert(v.max_nss_mcs[0] == 0xfffa && v.max_nss_mcs[1] == 0xffff && v.max_nss_mcs[2] == 0xffff);
                assert(v.pkt_ext == 2); ++heRecords;
            }
            pos += size;
        }
        assert(heRecords == 2);
        for (uint8_t code : {CMD_CBW_20MHZ,CMD_CBW_40MHZ,CMD_CBW_80MHZ}) {
            HeStation records{}; uint8_t top = 0;
            assert(mwx_awdl_he_station(he.caps,157,{code,157},2,0xfff5,records,top));
            assert(top == 9 && records.opmode == (code | 16) && records.v2.he_phy_cap[0] == (code ? 0x44 : 0x40));
            assert(mwx_awdl_he_station(he.caps,157,{code,157},1,0xfffa,records,top));
            assert(top == 0 && records.v1.max_nss_mcs[0] == 0xfffe && records.opmode == code);
            assert(fixedDataRate((1<<10) | (8<<6) | 11,{code,157}) == (0x060b1804u | code));
        }
        he.caps.phy[0] = 0;
        HeStation narrow{}; uint8_t top = 11;
        assert(mwx_awdl_he_station(he.caps,157,{CMD_CBW_80MHZ,155},2,0xfffa,narrow,top));
        assert(top == 0 && narrow.opmode == 16);
        // A late HE advertisement upgrades an already active WCID without touching BA.
        he.active = false;
        sc.sc_awdl_peer.ba.state = MtkAwdl::PeerBaState::Active;
        sc.sc_awdl_peer_requested_channel = 157;
        failAt = sent+1;
        mwx_awdl_peer_task(&sc);
        assert(sent == failAt && ctl.step == "sta-he" && mwx_awdl_retry_pending(&sc) && !he.fallback(sc.sc_awdl_peer.mac,157));
        assert(!resets && sc.sc_awdl_peer.active && sc.sc_awdl_peer.ba.active() && !he.active);
    }
    rejectAt = failAt = sent = 0;
}

static void testLateHeAdvertisement() {
    using namespace MwxAwdlPeer;
    Loop loop; InterruptHandle ih{&loop}; Controller ctl;
    mwx_softc sc{}; sc.sc_ih = &ih; sc.sc_awdl_controller = &ctl;
    auto &he = sc.sc_awdl_he;
    he.configure(true,true); sc.sc_ic.ic_caps = IEEE80211_C_HE;
    failAt = rejectAt = sent = 0;
    mwx_awdl_peer_task(&sc);
    auto &slot = sc.sc_awdl_peer;
    assert(sent == 6 && slot.active && he.ready && !he.active);
    slot.ba.state = MtkAwdl::PeerBaState::Active;
    mbuf m{}; m.bytes.resize(70);
    uint8_t *p = m.bytes.data(); p[0] = 0xd0; memcpy(p+10,slot.mac,6);
    const uint8_t bssid[] = {0,0x25,0,0xff,0x94,0x73}, sig[] = {0x7f,0,0x17,0xf2,8,0x10};
    memcpy(p+16,bssid,6); memcpy(p+24,sig,6);
    p[40] = 4; p[41] = 27;
    m.bytes.insert(m.bytes.end(),{17,24,0,255,22,35});
    m.bytes.resize(97); m.bytes[93] = 0xfa; m.bytes[94] = 0xff;
    m.bytes[82] = 4; m.bytes[83] = 0x20;
    mwx_awdl_observe_he(&sc,&m,149); assert(!sc.sc_awdl_peer_task);
    m.bytes[10] ^= 4;
    mwx_awdl_observe_he(&sc,&m,157); assert(!sc.sc_awdl_peer_task);
    m.bytes[10] ^= 4;
    mwx_awdl_observe_he(&sc,&m,157); assert(sc.sc_awdl_peer_task == 1 && he.seen(slot.mac,157));
    mwx_awdl_peer_task(&sc);
    assert(sent == 7 && he.active && he.fixedMcs == 11 && slot.active && slot.ba.active());
    mwx_awdl_observe_he(&sc,&m,157); assert(sc.sc_awdl_peer_task == 1);
}

static void testBssHeTimeout() {
    for (unsigned failure : {1u,3u,4u}) {
        Loop loop; InterruptHandle ih{&loop}; Controller ctl;
        mwx_softc sc{}; sc.sc_ih = &ih; sc.sc_awdl_controller = &ctl;
        auto &he = sc.sc_awdl_he;
        sc.sc_ic.ic_caps = IEEE80211_C_HE; he.configure(true,true);
        sent = rejectAt = 0; now = 100; failAt = failure;
        mwx_awdl_peer_task(&sc);
        assert(sent == failure && !resets && ctl.count == 1 && he.enabled && !he.ready);
        sc.sc_awdl_peer_requested_channel = 157;
        mwx_awdl_peer_task(&sc); assert(sent == failure);
        now += awdlPeerRetryUS;
        mwx_awdl_peer_task(&sc);
        assert(sc.sc_awdl_peer.active && !he.ready && !he.active && !he.fallbackChannel && !resets);
    }
}

static void testOffchannelPeerInstallAndPendingRxBa() {
    using namespace MwxAwdlPeer;
    Loop loop; InterruptHandle ih{&loop};
    mwx_softc sc{}; Controller ctl;
    sc.sc_ih = &ih; sc.sc_awdl_controller = &ctl;
    sc.sc_awdl_tx_channel = 157;
    sc.sc_awdl_width = {CMD_CBW_80MHZ, 155};
    sc.sc_offchan.phase = Phase::Away;
    sc.sc_offchan.away = 149;
    now = 10000;
    sc.sc_offchan.visitEnd = now + 80000;
    sc.sc_awdl_peer_requested_channel = 149;
    sc.sc_awdl_pending_rx_ba = {{7, 0, 42, 64, true, false}, {}, 149, true};
    memcpy(sc.sc_awdl_pending_rx_ba.mac, sc.sc_awdl_peer_requested, 6);
    failAt = rejectAt = sent = 0; requests.clear();
    mwx_awdl_peer_task(&sc);
    assert(sc.sc_awdl_peer.active && sc.sc_awdl_peer.channel == 149);
    assert(sc.sc_awdl_peer.width.code == CMD_CBW_20MHZ && sc.sc_awdl_peer.width.mhz() == 20);
    assert(sc.sc_awdl_completions.peerBw == 20);
    assert(!sc.sc_awdl_pending_rx_ba.valid);
    assert(sc.sc_awdl_peer.rxBa[0].pending && sc.sc_awdl_peer.rxBa[0].pendingRequest.ssn == 42);
    assert(sc.sc_awdl_ba_task == 0 && !resets && !ctl.count);

    // Same peer first installed at 80 MHz on home 157 with HE requested and active TX BA narrows in-place
    // to 20 MHz on away 149 without tearing down WCID 14, emitting HE commands, or dropping TX BA.
    mwx_softc dual{}; dual.sc_ih = &ih; dual.sc_awdl_controller = &ctl;
    dual.sc_ic.ic_caps = IEEE80211_C_HE; dual.sc_awdl_he.configure(true, true);
    dual.sc_awdl_tx_channel = 157;
    dual.sc_awdl_width = {CMD_CBW_80MHZ, 155};
    dual.sc_offchan.enabled = true;
    dual.sc_offchan.phase = Phase::Home;
    dual.sc_awdl_peer_requested_channel = 157;
    sent = 0; requests.clear();
    mwx_awdl_peer_task(&dual);
    assert(dual.sc_awdl_peer.active && dual.sc_awdl_peer.width.code == CMD_CBW_80MHZ && dual.sc_awdl_he.requested);
    dual.sc_awdl_peer.ba.state = MtkAwdl::PeerBaState::Active;
    dual.sc_offchan.phase = Phase::Away;
    dual.sc_offchan.away = 149;
    dual.sc_offchan.visitEnd = now + 80000;
    dual.sc_awdl_peer_requested_channel = 149;
    const unsigned beforeNarrow = sent;
    mwx_awdl_peer_task(&dual);
    assert(sent == beforeNarrow + 2);  // Only rlm + sta-associate, no teardown or HE commands!
    assert(!dual.sc_awdl_he.requested && !dual.sc_awdl_he.ready && !dual.sc_awdl_he.active);
    assert(dual.sc_awdl_peer.active && dual.sc_awdl_peer.channel == 149 &&
           dual.sc_awdl_peer.width.code == CMD_CBW_20MHZ && dual.sc_awdl_peer.ba.active());
    assert(dual.sc_awdl_peer.usableOnChannel(dual.sc_awdl_peer.mac, 149, true));
    assert(dual.sc_awdl_peer.usableOnChannel(dual.sc_awdl_peer.mac, 157, true));
}

int main() {
    testOffchannelPeerInstallAndPendingRxBa();
    testBssHeTimeout();
    testHeTransactions();
    testLateHeAdvertisement();
    Loop loop; InterruptHandle ih{&loop};
    const char *steps[] = {"bss-add", "bss-rlm", "sta-create", "sta-associate"};
    for (unsigned fail = 1; fail <= 4; ++fail) {
        mwx_softc sc{}; Controller ctl;
        sc.sc_awdl_controller = &ctl; sc.sc_ih = &ih;
        sent = 0; failAt = fail; now = 1000;
        mwx_awdl_peer_task(&sc);
        assert(sent == fail && ctl.count == 1 && ctl.step == steps[fail-1]);
        assert(!resets && sc.sc_awdl_dev_active && sc.sc_awdl_peer.bssMayExist && !sc.sc_awdl_peer.active);
        assert(!sc.sc_awdl_peer_busy && sc.sc_awdl_late_seq && sc.sc_mcu_wait[sc.sc_awdl_late_seq].mcu_done == -1);
        unsigned used = 0;
        for (unsigned j = 0; j < 28; ++j)
            used |= 1u << mwx_mcu_next_seq(&sc);
        assert(used == (0xfffeu & ~(1u << sc.sc_awdl_late_seq)));
        sc.sc_awdl_peer_requested_channel = 157;
        now += awdlPeerRetryUS-1; mwx_awdl_peer_task(&sc); assert(sent == fail);
        ++now; mwx_awdl_peer_task(&sc); assert(sc.sc_awdl_peer.active && ctl.count == 1);
        MwxAwdlPeerFirmware fw{&sc};
        auto &peer = sc.sc_awdl_peer;
        peer.ba.request(1,now); peer.ba.window = 64;
        auto &seven = peer.llw.tx;
        seven.nextSequence = 4095;
        seven.request(129,now);
        seven.window = 32;
        seven.firmwareMayExist = true;
        requests.clear();
        assert(fw.programBa(seven,true,157)==0 && requests.size()==2);
        assert(fw.clearBa(seven)==0 && requests.size()==4);
        for (unsigned i=0;i<2;++i) {
            const auto wt = MwxAwdlPeer::makeWtblBa(4095,32,i==0,7);
            const auto sta = MwxAwdlPeer::makeStaBa(4095,32,i==0,7);
            assert(requests[2*i].size()==sizeof(wt) && !memcmp(requests[2*i].data(),&wt,sizeof(wt)));
            assert(requests[2*i+1].size()==sizeof(sta) && !memcmp(requests[2*i+1].data(),&sta,sizeof(sta)));
        }
        assert(peer.ba.accepted() && peer.ba.window==64 && peer.ba.token==1);
        seven = {};
        failAt = sent+1;
        assert(fw.programBa(peer.ba,true) == ETIMEDOUT && sent == failAt && ctl.step == "tx-ba-wtbl-add");
        now += awdlPeerRetryUS; failAt = sent+2;
        assert(fw.programRxBa(peer.rxBa[0],peer.mac,true) == ETIMEDOUT && sent == failAt && ctl.step == "rx-ba-sta-add");
        now += awdlPeerRetryUS; failAt = sent+1;
        assert(peer.remove(fw).code == ETIMEDOUT && sent == failAt && ctl.step == "sta-remove");
        assert(ctl.count == 4 && sc.sc_awdl_dev_active && !resets);
        sc.sc_mcu_wait[1] = {};
        sleptMs = 0;
        assert(mwx_mcu_wait_resp_int(&sc,1,1,nullptr,false,500) == ETIMEDOUT && sleptMs == 500 && resets == 0);
        assert(sc.sc_mcu_wait[1].mcu_state == 3 && sc.sc_mcu_wait[1].mcu_done == -1);
        sc.sc_mcu_wait[1] = {};
        assert(mwx_mcu_wait_resp_int(&sc,1,1,nullptr,true) == ETIMEDOUT && resets == 1);
        resets = 0;
        // Verify active sync/async/timed-out slots are never reused until retired.
        mwx_softc seqSc{};
        seqSc.sc_mcu_wait[2].mcu_state = 1;
        seqSc.sc_mcu_wait[3].mcu_state = 2;
        seqSc.sc_mcu_wait[4].mcu_state = 3;
        unsigned seqMask = 0;
        for (int k = 0; k < 30; ++k)
            seqMask |= 1u << mwx_mcu_next_seq(&seqSc);
        assert((seqMask & ((1u << 2) | (1u << 3) | (1u << 4))) == 0);
        // Verify reset retirement propagates ECONNRESET cleanly and frees the slot.
        seqSc.sc_mcu_wait[5] = {1, nullptr, 0, 0, ECONNRESET, 1};
        assert(mwx_mcu_wait_resp_int(&seqSc, 1, 5, nullptr, false) == ECONNRESET);
        assert(seqSc.sc_mcu_wait[5].mcu_state == 0 && seqSc.sc_mcu_wait[5].mcu_done == 0);
    }
}
