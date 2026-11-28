#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_NWID_LEN 32
#define GENMASK(high, low) ((UINT32_MAX >> (31 - (high))) & (UINT32_MAX << (low)))
#define htole16(x) uint16_t(x)
#define htole32(x) uint32_t(x)
#include "if_mwxreg.h"
#include "MtkMwxAwdlPeer.hpp"
#include <HAL/MtkAwdlAnnouncement.hpp>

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
struct mwx_softc {
    struct Wait { int mcu_done; mbuf_t mcu_m; uint32_t mcu_int; } sc_mcu_wait[16]{};
    unsigned sc_mcu_timeouts = 0, sc_awdl_mcu_timeouts = 0;
    uint8_t sc_awdl_late_seq = 0;
    uint32_t sc_mcu_seq = 0;
    Controller *sc_awdl_controller;
    uint64_t sc_awdl_peer_retry_us = 0;
    bool sc_awdl_waiting_retry = false;
    bool sc_fw_loaded = true, sc_memh = true, sc_awdl_want_dev = true, sc_awdl_dev_active = true;
    bool sc_suspended = false, sc_detaching = false, sc_resetting = false, sc_hard_reset = false;
    bool sc_awdl_peer_quarantined = false, sc_awdl_peer_busy = false;
    unsigned sc_ns_state = 4, sc_flags = 0;
    struct { unsigned ic_state = 4; struct { unsigned if_flags = IFF_RUNNING; } ic_if; } sc_ic;
    struct { uint8_t num_streams = 2, antenna_mask = 3; } sc_capa;
    struct { uint8_t wmm_idx = 0; } sc_vif;
    MwxAwdlPeer::StationConfig sc_awdl_station_config{};
    pci_intr_handle_t sc_ih;
    MwxAwdlPeer::Slot sc_awdl_peer{};
    MtkAwdl::RxReorder<mbuf_t> sc_awdl_reorder[MwxAwdlPeer::rxBaTids]{};
    MwxAwdlPeer::ChannelWidth sc_awdl_width{CMD_CBW_80MHZ,155};
    uint8_t sc_awdl_peer_requested[6] = {2,1,2,3,4,5};
    uint8_t sc_awdl_peer_requested_channel = 157, sc_awdl_tx_channel = 157;
    MtkAwdl::AnnouncementCompletions sc_awdl_completions{};
};
static unsigned sent, failAt, resets;
static uint64_t now;
static uint64_t mwx_now_us() { return now; }
static void mwx_reset(mwx_softc *) { ++resets; }
static void tsleep_nsec(void *, int, const char *, int) {}
static void m_freem(mbuf_t) {}
static void mbuf_freem(mbuf_t) {}
static void mwx_awdl_rx_deliver(mwx_softc *, mbuf_t, uint8_t) {}
static void IOLog(const char *, ...) {}
static void mwx_awdl_peer_unlock(mwx_softc *sc) { sc->sc_awdl_peer_busy = false; }
static void mwx_awdl_peer_error(mwx_softc *, MwxAwdlPeer::Failure e) { assert(e.code == ETIMEDOUT); }
static uint8_t mwx_mcu_next_seq(mwx_softc *);
static int mwx_mcu_send_msg(mwx_softc *sc, uint32_t, void *, size_t, int *seq) {
    ++sent;
    *seq = mwx_mcu_next_seq(sc);
    sc->sc_mcu_wait[*seq] = {sent != failAt, nullptr, 0};
    return 0;
}
#define KASSERT(x) assert(x)
#define nitems(x) int(sizeof(x) / sizeof(x[0]))
#define DEVNAME(sc) "test"
#define MSEC_TO_NSEC(x) (x)
#define MTK_NATIVE_AWDL 1
#define AIRPORT_WCL 1
#define __IO80211_TARGET __MAC_26_0
#include "mcu.inc"

int main() {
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
        failAt = sent+1;
        assert(fw.programBa(peer.ba,true) == ETIMEDOUT && sent == failAt && ctl.step == "tx-ba-wtbl-add");
        now += awdlPeerRetryUS; failAt = sent+2;
        assert(fw.programRxBa(peer.rxBa[0],peer.mac,true) == ETIMEDOUT && sent == failAt && ctl.step == "rx-ba-sta-add");
        now += awdlPeerRetryUS; failAt = sent+1;
        assert(peer.remove(fw).code == ETIMEDOUT && sent == failAt && ctl.step == "sta-remove");
        assert(ctl.count == 4 && sc.sc_awdl_dev_active && !resets);
        sc.sc_mcu_wait[1] = {};
        assert(mwx_mcu_wait_resp_int(&sc,1,1,nullptr,true) == ETIMEDOUT && resets == 1);
        resets = 0;
    }
}
