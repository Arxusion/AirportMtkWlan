from pathlib import Path
import re
import subprocess

base = Path(__file__).resolve().parents[2]
input_c = (base / "mtk80211/openbsd/net80211/ieee80211_input.c").read_text()
wcl_cpp = (base / "AirportMtkWlan/WCL/WCL.cpp").read_text()

# Verify setWCL_REASSOC returns kIOReturnSuccess cleanly without issuing same-BSSID REASSOC_REQ.
m_wcl = re.search(
    r"IOReturn AirportItlwmSkywalkInterface::setWCL_REASSOC\([^)]*\)\s*\{(.*?)\n\}",
    wcl_cpp,
    re.S,
)
assert m_wcl, "setWCL_REASSOC not found"
assert "kIOReturnSuccess" in m_wcl.group(1)
assert "IEEE80211_SEND_MGMT" not in m_wcl.group(1)

# Extract the RSN/WEP state block from ieee80211_recv_assoc_resp and test under ASan/UBSan.
start = input_c.index("void\nieee80211_recv_assoc_resp(")
end = input_c.index("\n}\n", start) + 3
fn = input_c[start:end]
block_match = re.search(
    r"(if \(ic->ic_flags & IEEE80211_F_RSNON\).*?else if \(ic->ic_flags & IEEE80211_F_WEPON\)\s*ni->ni_flags \|= IEEE80211_NODE_TXRXPROT;)",
    fn,
    re.S,
)
assert block_match, "RSN assoc response state block not found"
block = block_match.group(1)

code = f"""
#include <cassert>
#include <cstddef>
#include <cstdint>

#define IEEE80211_F_RSNON 0x01
#define IEEE80211_F_WEPON 0x02
#define IEEE80211_NODE_TXRXPROT 0x04
#define IEEE80211_NODE_TXMGMTPROT 0x08
#define IEEE80211_NODE_RXMGMTPROT 0x10
#define IEEE80211_NODE_SA_QUERY 0x20
#define RSNA_SUPP_PTKSTART 1

struct ieee80211_key {{ int cipher; }};
struct ieee80211_node {{
    unsigned ni_flags;
    int ni_port_valid;
    int ni_replaycnt_ok;
    int ni_rsn_supp_state;
    ieee80211_key ni_pairwise_key;
}};
struct ieee80211com {{
    unsigned ic_flags;
    void (*ic_delete_key)(ieee80211com *, ieee80211_node *, ieee80211_key *);
}};

static int delete_calls = 0;
static void test_delete_key(ieee80211com *, ieee80211_node *, ieee80211_key *k) {{
    ++delete_calls;
    k->cipher = 0;
}}

static void apply_assoc_resp_security(ieee80211com *ic, ieee80211_node *ni, int reassoc) {{
    {block}
}}

int main() {{
    ieee80211com ic{{IEEE80211_F_RSNON, test_delete_key}};
    ieee80211_node ni{{
        IEEE80211_NODE_TXRXPROT | IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT | IEEE80211_NODE_SA_QUERY | 0x100,
        1, 1, 99, {{1}}
    }};

    // Initial assoc preserves flags until handshake runs.
    apply_assoc_resp_security(&ic, &ni, 0);
    assert(ni.ni_rsn_supp_state == RSNA_SUPP_PTKSTART);
    assert(ni.ni_port_valid == 1);
    assert(delete_calls == 0);

    // Reassoc clears pairwise RX/TX protection & replay state so EAPOL 1/4 isn't dropped.
    apply_assoc_resp_security(&ic, &ni, 1);
    assert(ni.ni_rsn_supp_state == RSNA_SUPP_PTKSTART);
    assert((ni.ni_flags & (IEEE80211_NODE_TXRXPROT | IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT | IEEE80211_NODE_SA_QUERY)) == 0);
    assert((ni.ni_flags & 0x100) == 0x100);
    assert(ni.ni_port_valid == 0);
    assert(ni.ni_replaycnt_ok == 0);
    assert(delete_calls == 1);
    assert(ni.ni_pairwise_key.cipher == 0);
    return 0;
}}
"""

src = Path("/tmp/test-reassoc-rsn.cpp")
exe = Path("/tmp/test-reassoc-rsn")
src.write_text(code)
try:
    subprocess.run(
        ["clang++", "-std=c++17", "-Wall", "-Wextra", "-fsanitize=address,undefined", str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)
finally:
    src.unlink(missing_ok=True)
    exe.unlink(missing_ok=True)
