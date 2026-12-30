"""Exercise bounded departure before the shutdown notification is acknowledged."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()


def body(signature):
    start = src.index(signature)
    return src[start:src.index("\n}", start) + 2]


for name in ("AirportMtkWlan/IOPCIEDeviceWrapper.cpp", "SimpleMtkWlan/SimpleMtkWlan.cpp"):
    frontend = (root / name).read_text()
    assert frontend.index("hal->shutdownWiFi()") < frontend.index("super::systemWillShutdown(")
actual = src[src.index("struct mwx_shutdown_leave {"):src.index("void\nMtkMwx::shutdownWiFi()")]
actual += body("void\nMtkMwx::shutdownWiFi()")
mock = r"""
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <string>
using UInt16 = uint16_t;
using IOReturn = int;
struct OSObject {};
enum { MT_CONN_ON_LPCTL, MT_WFDMA0_HOST_INT_ENA, MT_PCIE_MAC_INT_ENABLE,
       kIOPCIConfigCommand, PCIE_LPCR_HOST_OWN_SYNC = 4, MWX_HW_MT7922 = 22,
       kIOPCICommandBusMaster = 4, IFF_RUNNING = 1, kIOReturnSuccess = 0, kIOReturnBusy, kIOReturnCannotLock };
void MWX_DEV_LOG(void *, const char *, ...) {}
void MWX_LOG(const char *, ...) {}
void OSSynchronizeIO() {}
uint64_t elapsed;
bool inGate;
uint64_t mwx_now_us() { return elapsed; }
bool *inFlight;
uint64_t completion;
void IOSleep(unsigned ms) {
    assert(!inGate);
    elapsed += ms * 1000;
    if (inFlight && elapsed >= completion) *inFlight = false;
}
std::string events;
struct Pci {
    UInt16 command = 2;
    void setBusMasterEnable(bool enable) { assert(!enable); events += 'B'; }
    UInt16 configRead16(int reg) { assert(reg == kIOPCIConfigCommand); events += 'C'; return command; }
} pci;
struct Gate {
    unsigned blocked = 0;
    template<class Action> int attemptAction(Action action, void *arg) {
        assert(!inGate);
        if (blocked) { --blocked; return kIOReturnCannotLock; }
        inGate = true;
        auto rv = action(nullptr, arg, nullptr, nullptr, nullptr);
        inGate = false;
        return rv;
    }
};
struct Queue { unsigned busy = 0; bool stopped = false; } systemQueue;
bool taskq_is_running(Queue *q) { return q->busy != 0; }
#define MTK_AWDL_HAL 1
enum class Phase { Home, Away };
enum { IEEE80211_M_STA = 1, IEEE80211_S_RUN = 4, IEEE80211_F_RSNON = 8,
       IEEE80211_NODE_MFP = 1, IEEE80211_NODE_TXMGMTPROT = 2,
       IEEE80211_F_TX_MGMT_ONLY = 4, IEEE80211_FC0_SUBTYPE_DEAUTH = 0xc0,
       IEEE80211_REASON_AUTH_LEAVE = 3 };
struct Node { bool ni_port_valid = true; unsigned ni_flags = 3; };
struct Token { int mt_idx; bool mt_busy; };
struct Descriptor { Token *md_txwi; };
struct mwx_softc {
    Pci *sc_tag = &pci;
    Queue tasks, *sc_nswq = &tasks;
    unsigned sc_hwtype = MWX_HW_MT7922, sc_syspm_req = 0, sc_syspm_done = 0;
    bool sc_memh = true, sc_dma_started = true, sc_suspended = false, sc_bootstrapping = false;
    bool sc_detaching = false, sc_resetting = false, sc_stopping = false, sc_dma_resetting = false;
    struct {
        struct { unsigned if_flags = IFF_RUNNING; bool if_snd = false; } ic_if;
        int ic_opmode = IEEE80211_M_STA, ic_state = IEEE80211_S_RUN;
        unsigned ic_flags = IEEE80211_F_RSNON, ic_xflags = 0x10;
        Node node, *ic_bss = &node;
        bool ic_mgtq = false;
    } sc_ic;
    bool sc_fw_loaded = false, sc_net_attached = true, sc_sta_added = true;
    bool room = true, enqueue = true;
    int error = 0;
    struct { Phase phase = Phase::Home; } sc_offchan;
    Token tokens[2] = {{0,false}, {1,false}};
    struct { unsigned mt_count = 2; Token *mt_data; } sc_txwi{2, tokens};
    Descriptor ring[2]{};
    struct { unsigned mq_prod; Descriptor *mq_data; } sc_txq{0, ring};
    unsigned lpctl = 0;
    bool dmaBusy = false, lost = false;
};
bool mq_empty(bool *pending) { return !*pending; }
bool ifq_is_oactive(bool *active) { return *active; }
bool mwx_tx_has_room(mwx_softc *s, unsigned n) { assert(n == 1); return s->room; }
int sendLeave(mwx_softc *s, Node *ni, int type, int reason) {
    assert(inGate && !s->lpctl && !s->sc_detaching && !s->tasks.stopped);
    assert(ni == s->sc_ic.ic_bss && type == IEEE80211_FC0_SUBTYPE_DEAUTH);
    assert(reason == IEEE80211_REASON_AUTH_LEAVE && (s->sc_ic.ic_xflags & IEEE80211_F_TX_MGMT_ONLY));
    assert(!inFlight && s->sc_offchan.phase == Phase::Home);
    events += 'T';
    if (s->error || !s->enqueue) return s->error;
    s->ring[s->sc_txq.mq_prod].md_txwi = &s->tokens[1];
    s->sc_txq.mq_prod ^= 1;
    inFlight = &s->tokens[1].mt_busy;
    *inFlight = true;
    return 0;
}
#define IEEE80211_SEND_MGMT(ic, ni, type, reason) sendLeave(sc, ni, type, reason)
unsigned mwx_read(mwx_softc *s, int reg) {
    assert(reg == MT_CONN_ON_LPCTL && s->sc_memh && !s->sc_suspended);
    events += 'L';
    return s->lpctl;
}
struct MtkMwx {
    mwx_softc dev, *com = &dev;
    Gate gate;
    Gate *getMainCommandGate() { return &gate; }
    void shutdownWiFi();
};
"""
cases = r"""
int main() {
    for (int path = 0; path < 18; ++path) {
        events.clear(); elapsed = 0; inFlight = nullptr; completion = 2000;
        systemQueue = {};
        MtkMwx hal;
        auto &s = hal.dev;
        s.sc_fw_loaded = true;
        auto &ic = s.sc_ic;
        const char *want = "";
        unsigned duration = 0;
        switch (path) {
        case 0: want = "LT"; duration = 2000; break;
        case 1: completion = 80000; want = "LT"; duration = 30000; break;
        case 2: s.sc_hwtype = 21; want = "LT"; duration = 2000; break;
        case 3: ic.node.ni_flags = IEEE80211_NODE_MFP; break;
        case 4: ic.node.ni_port_valid = false; break;
        case 5: s.sc_offchan.phase = Phase::Away; duration = 30000; break;
        case 6: s.lpctl = 4; want = "L"; break;
        case 7: s.error = EINVAL; want = "LT"; break;
        case 8: s.enqueue = false; want = "LT"; break;
        case 9: s.room = false; duration = 30000; break;
        case 10: ic.ic_mgtq = true; duration = 30000; break;
        case 11: ic.ic_bss = nullptr; break;
        case 12: ic.ic_state = 3; break;
        case 13: s.sc_sta_added = false; break;
        case 14: s.sc_txq.mq_prod = 1; ic.ic_xflags |= IEEE80211_F_TX_MGMT_ONLY;
                 want = "LT"; duration = 2000; break;
        case 15: s.tasks.busy = 1; duration = 30000; break;
        case 16: s.sc_txwi.mt_data = nullptr; break;
        case 17: ic.ic_if.if_snd = true; duration = 30000; break;
        }
        auto flags = ic.ic_xflags;
        hal.shutdownWiFi();
        assert(events == want && !inGate && elapsed == duration && ic.ic_xflags == flags);
        assert(!s.tasks.stopped && !s.sc_detaching && s.sc_dma_started);
        if (inFlight) assert(*inFlight == (path == 1));
        inFlight = nullptr;
    }
}
"""
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / "wifi-shutdown"
    subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                    "-Wall", "-Wextra", "-Werror", "-x", "c++", "-", "-o", str(exe)],
                   input=mock + actual + cases, text=True, check=True)
    subprocess.run([exe], check=True)
