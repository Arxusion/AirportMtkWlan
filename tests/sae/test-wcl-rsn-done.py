"""Exercise net80211 port opening and WCL join completion in both orders."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
net = root / "mtk80211/openbsd/net80211"
wcl = (root / "AirportMtkWlan/WCL/WCL.cpp").read_text()


def function(source, signature):
    i = source.index(signature)
    return source[i:source.index("\n}", i) + 2] + "\n"


src = r"""
#include <cassert>
#include "AirportMtkWlan/WCL/WCL.hpp"
#define AIRPORT_WCL 1
#define IEEE80211_STA_ONLY 1
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_ADDR_EQ(x,y) (memcmp(x,y,6) == 0)
#define XYLog(...)
#define explicit_bzero(p,n) memset(p,0,n)
#define ieee80211_clear_sae_credentials(ic) ((void)0)
#define ieee80211_sae_free(ni) ((void)0)
#define OSDynamicCast(type, p) static_cast<type *>(p)
using OSObject = void;
using IOTimerEventSource = void;
constexpr int kIOReturnTimeout = -2;
using IOReturn = int;
enum { kIOReturnSuccess = 0, LINK_STATE_DOWN = 0, LINK_STATE_UP = 1,
       kIONetworkLinkValid = 1, kIONetworkLinkActive = 2, IEEE80211_M_MONITOR = 8,
       IEEE80211_S_RUN = 4, IEEE80211_AKM_FT_SAE = 128, FT_FOUR_WAY = 1, FT_CONNECTED,
       RNSA_SUPP_PTKDONE = 3, IEEE80211_NODE_MFP = 128, IEEE80211_F_RSNON = 0x200000,
       IEEE80211_PROTO_RSN = 1, IEEE80211_KEY_GROUP = 1, IEEE80211_KEY_IGTK = 4,
       IEEE80211_KEY_PENDING = 8, IEEE80211_CIPHER_USEGROUP = 0 };
struct ieee80211_key { int k_cipher, k_flags; };
struct ieee80211_node {
    uint8_t ni_bssid[6] = {2};
    int ni_port_valid = 0, ni_rsnprotos = IEEE80211_PROTO_RSN, ni_rsnakms = 8;
    int ni_flags = IEEE80211_NODE_MFP, ni_rsn_supp_state = RNSA_SUPP_PTKDONE;
    int ni_rsncipher = 9, ni_rsngroupcipher = 9, ni_rsngroupmgmtcipher = 12;
    ieee80211_key ni_pairwise_key = {9, 0};
};
struct Controller {
    int getCurrentMedium() { return 0; }
    void setLinkStatus(int, int = 0) {} // Native link already up at FirstBeacon.
};
struct _ifnet { int if_link_state; Controller *controller; };
struct ieee80211com {
    int ic_opmode = 0, ic_flags = IEEE80211_F_RSNON, ic_state = IEEE80211_S_RUN;
    int ic_igtk_kid = 4, ic_def_txkey = 1;
    bool ic_wcl_join_requested = true, ic_wcl_enterprise = false;
    bool assocActive = true;
    AirportWCL::JoinCandidates ic_wcl_candidates = {};
    uint8_t ic_psk[32] = {};
    ieee80211_node *ic_bss;
    ieee80211_key ic_nw_keys[6] = {{}, {9, IEEE80211_KEY_GROUP}, {}, {}, {12, IEEE80211_KEY_IGTK}};
    struct { int phase; uint8_t previous[6]; } ic_ft = {};
    _ifnet ic_if;
    void (*ic_event_handler)(ieee80211com *, int, void *);
};
static void ieee80211_assoc_cancel(ieee80211com *ic) { ic->assocActive = false; }
"""
src += next(line for line in (net / "ieee80211_var.h").read_text().splitlines()
            if line.startswith("#define IEEE80211_EVT_RSN_KEYS_READY ")) + "\n"
src += function((net / "ieee80211_crypto.c").read_text(), "int\nieee80211_rsn_keys_ready(")
src += function((net / "ieee80211_proto.c").read_text(), "void\nieee80211_set_link_state(")
src += r"""
struct AirportItlwmSkywalkInterface : Controller {
    ieee80211com ic;
    ieee80211_node node;
    AirportItlwmSkywalkInterface *instance = this, *joinTimer = this, *fHalService = this;
    bool joinPending = true, joinDeferred = false, firstBeaconNotified = true;
    bool wclRsnPending = false, wclStopping = false, portAuthorized = true;
    bool wclLinkIndicated = true, wclBssValid = true;
    uint8_t joinBSSID[6] = {2}, deferredJoin[1] = {};
    int connects = 0, reports = 0;
    bool replaceOnFailure = false;
    unsigned leaves = 0;
    AirportItlwmSkywalkInterface() {
        ic.ic_bss = &node;
        ic.ic_if = {LINK_STATE_UP, this};
        ic.ic_event_handler = [](ieee80211com *ic, int code, void *data) {
            assert(code == IEEE80211_EVT_RSN_KEYS_READY && !data);
            static_cast<AirportItlwmSkywalkInterface *>(ic->ic_if.controller)->handleWCLEvent(code);
        };
    }
    ieee80211com *get80211Controller() { return &ic; }
    void cancelTimeout() {}
    void clearWCLPMKSA() {}
    int getAwdlInterface() { return 0; }
    void enableVirtualInterface(int) {}
    void updateWCLLinkQuality(bool) {}
    void finishWCLJoin(uint16_t, uint16_t, IOReturn);
    static void wclJoinTimeout(OSObject *, IOTimerEventSource *);
    void leaveWCLNetwork(const char *) { ++leaves; }
    void handleWCLLink(bool);
    void reportWCLKeysIfReady();
    void handleWCLEvent(int code) {
        switch (code) {
"""
event = wcl.index("case IEEE80211_EVT_RSN_KEYS_READY:")
src += wcl[event:wcl.index("break;", event) + len("break;")]
src += r"""
        default: assert(false);
        }
    }
    void signal() { ieee80211_set_link_state(&ic, LINK_STATE_UP); }
    void postMessage(unsigned msg, void *ptr, size_t size, bool notify) {
        assert(notify);
        if (msg == AirportWCL::LinkStatus) return;
        if (msg == AirportWCL::ConnectComplete) {
            ++connects;
            if (replaceOnFailure) {
                assert(!joinPending && !ic.ic_wcl_join_requested && !ic.ic_wcl_candidates.count);
                assert(!ic.assocActive);
                ic.assocActive = true;
                joinPending = ic.ic_wcl_join_requested = true;
                ic.ic_wcl_candidates.append(joinBSSID, 36);
                ic.ic_psk[0] = 7;
            }
            return;
        }
        assert(msg == 76 && size == 40 && connects > reports && node.ni_port_valid);
        uint32_t expected[10] = {0xe0820406, 0xe0822c00, 0};
        assert(memcmp(ptr, expected, sizeof(expected)) == 0);
        ++reports;
        signal(); // A synchronous callback must not post again.
    }
};
"""
for method in ("finishWCLJoin", "wclJoinTimeout", "handleWCLLink", "reportWCLKeysIfReady"):
    src += function(wcl, "void AirportItlwmSkywalkInterface::" + method + "(")
src += r"""
int main() {
    constexpr int expected = __IO80211_TARGET == __MAC_26_0;
    AirportItlwmSkywalkInterface a;
    a.finishWCLJoin(0, 0, 0);
    a.signal();
    assert(a.connects == 1 && !a.reports); // Early link-up does not authorize RSN.
    a.node.ni_port_valid = 1;
    a.ic.ic_wcl_join_requested = false; a.signal(); a.ic.ic_wcl_join_requested = true;
    a.wclStopping = true; a.signal(); a.wclStopping = false;
    a.ic.ic_state = 1; a.signal(); a.ic.ic_state = IEEE80211_S_RUN;
    a.node.ni_rsnprotos = 2; a.signal(); a.node.ni_rsnprotos = IEEE80211_PROTO_RSN;
    a.node.ni_bssid[5] = 1; a.signal(); a.node.ni_bssid[5] = 0;
    a.node.ni_rsn_supp_state = 2; a.signal(); a.node.ni_rsn_supp_state = RNSA_SUPP_PTKDONE;
    a.node.ni_pairwise_key.k_flags = IEEE80211_KEY_PENDING; a.signal();
    a.node.ni_pairwise_key.k_flags = 0;
    a.ic.ic_nw_keys[1].k_flags |= IEEE80211_KEY_PENDING; a.signal();
    a.ic.ic_nw_keys[1].k_flags = IEEE80211_KEY_GROUP;
    a.ic.ic_nw_keys[4].k_flags = 0; a.signal();
    a.ic.ic_nw_keys[4].k_flags = IEEE80211_KEY_IGTK;
    assert(!a.reports);
    a.signal(); a.signal();
    assert(a.reports == expected);
    a.handleWCLLink(false);
    a.joinPending = a.wclBssValid = a.wclLinkIndicated = true;
    a.ic.ic_if.if_link_state = LINK_STATE_DOWN;
    a.node.ni_rsnakms = IEEE80211_AKM_FT_SAE;
    a.ic.ic_ft.phase = FT_FOUR_WAY;
    a.signal(); // FT keys before ConnectComplete.
    assert(a.ic.ic_ft.phase == FT_CONNECTED && a.reports == expected);
    a.finishWCLJoin(0, 0, 0); a.signal();
    assert(a.reports == 2 * expected);
    AirportItlwmSkywalkInterface failed, left, open;
    failed.node.ni_port_valid = 1;
    failed.finishWCLJoin(1, 0, -1); failed.signal();
    left.finishWCLJoin(0, 0, 0); left.handleWCLLink(false);
    left.node.ni_port_valid = 1; left.signal();
    open.ic.ic_flags = 0; open.node.ni_port_valid = 1;
    open.finishWCLJoin(0, 0, 0); open.signal();
    assert(!failed.reports && !left.reports && !open.reports);
    AirportItlwmSkywalkInterface timeout, replacement;
    timeout.wclJoinTimeout(&timeout, nullptr);
    timeout.wclJoinTimeout(&timeout, nullptr); // stale timer
    assert(timeout.connects == 1 && timeout.leaves == 1);
    replacement.ic.ic_wcl_candidates.append(replacement.joinBSSID, 6);
    replacement.replaceOnFailure = true;
    replacement.wclJoinTimeout(&replacement, nullptr);
    assert(!replacement.leaves && replacement.joinPending && replacement.ic.ic_wcl_join_requested &&
           replacement.ic.assocActive);
    assert(replacement.ic.ic_wcl_candidates.count == 1 &&
           replacement.ic.ic_wcl_candidates.peers[0].channelSpec == 36 && replacement.ic.ic_psk[0] == 7);
    AirportItlwmSkywalkInterface psk;
    psk.node.ni_flags = 0; psk.node.ni_rsnakms = 2;
    psk.ic.ic_igtk_kid = -1; // WPA2 without negotiated PMF.
    psk.finishWCLJoin(0, 0, 0);
    psk.node.ni_port_valid = 1; psk.signal();
    assert(psk.reports == expected);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "rsn-done"
    for target in ("__MAC_26_0", "__MAC_15_2"):
        subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", str(root), "-D__MAC_26_0=260000",
                        "-D__MAC_15_2=150200", "-D__IO80211_TARGET=" + target,
                        "-x", "c++", "-", "-o", str(exe)], input=src, text=True, check=True)
        subprocess.run([exe], check=True)
