"""Execute Connac2 key and RX paths with synthetic MCU completions and descriptors."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
net = root / "mtk80211/openbsd/net80211"
mwx = root / "SimpleMtkWlan/hal_mwx"
driver = (mwx / "MtkMwx.cpp").read_text()
regs = (mwx / "if_mwxreg.h").read_text()
node = (net / "ieee80211_node.h").read_text()
header = (net / "ieee80211_crypto.h").read_text()
crypto = (net / "ieee80211_crypto.c").read_text()


def section(text, a, b):
    i = text.index(a)
    return text[i:text.index(b, i)] + "\n"


def constants(text, names):
    return "".join(line + "\n" for line in text.splitlines()
                   if re.match(r"^#define\s+(" + names + r")\w*\s+", line)
                   and not line.endswith("\\"))


src = r"""
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/types.h>
#define __packed __attribute__((packed))
#define IEEE80211_NUM_TID 16
#define IEEE80211_S_RUN 4
#define IEEE80211_S_SCAN 1
#define LINK_STATE_UP 1
#define LINK_STATE_DOWN 0
#define DPRINTF(...)
#define MWX_DEV_LOG(...)
#define htole16(x) (x)
#define KASSERT(x) assert(x)
#define nitems(a) (sizeof(a)/sizeof((a)[0]))
"""
src += section(header, "enum ieee80211_cipher {", "#define IEEE80211_PMK_LEN")
src += section(header, "struct ieee80211_key {", "#define IEEE80211_KEYBUF_SIZE")
src += section(node, "struct ieee80211_rxinfo {", "/* Block Acknowledgement Record")
src += constants(node, "IEEE80211_NODE_")
src += constants(driver, "MWX_NODE_FLAG_HAVE_")
src += constants(regs, "MT_RXD1_NORMAL_KEY_ID_|MT_RXD1_NORMAL_SEC_MODE_")
src += section(regs, "#define STA_REC_KEY", "#define\tSTA_REC_PHY")
src += section(driver, "static void\nmwx_rx_security(", "int\nmt7921_mac_fill_rx(")
src += r"""
struct ieee80211_node {
    unsigned ni_flags, ni_port_valid, ni_assoc_fail;
    ieee80211_cipher ni_rsncipher, ni_rsngroupcipher, ni_rsngroupmgmtcipher;
    ieee80211_key ni_pairwise_key;
};
struct ieee80211com {
    void *ic_softc;
    int ic_state, ic_igtk_kid, ic_def_txkey;
    ieee80211_key ic_nw_keys[6];
    ieee80211_node *ic_bss;
};
struct mwx_node { ieee80211_node node; unsigned key_gen[2][8], flags; };
"""
src += section(driver, "struct mwx_setkey_task_arg {", "struct mwx_softc {")
src += r"""
struct mwx_softc {
    ieee80211com sc_ic;
    mwx_setkey_task_arg sc_setkey_arg[8];
    unsigned sc_assoc_gen, sc_setkey_cur, sc_setkey_tail, sc_stopping, sc_detaching;
};
static unsigned up, down, scans;
static void ieee80211_set_link_state(ieee80211com *, int state) { state ? ++up : ++down; }
static void ieee80211_new_state(ieee80211com *ic, int state, int) { ic->ic_state = state; ++scans; }
static int ieee80211_set_key(ieee80211com *, ieee80211_node *, ieee80211_key *k) {
    k->k_flags |= IEEE80211_KEY_SWCRYPTO; k->k_priv = k; return 0;
}
static ieee80211_node *ieee80211_ref_node(ieee80211_node *ni) { return ni; }
#define task_add(...) ((void)0)
struct mbuf { uint8_t bytes[64]; unsigned n; };
static void *mwx_append_len(mbuf *m, unsigned n) {
    assert(m->n+n <= sizeof(m->bytes));
    auto *p = m->bytes+m->n;
    m->n += n;
    return p;
}
static void *mwx_append_tlv(mbuf *m, uint16_t *count, unsigned tag, unsigned len) {
    ++*count;
    auto *sec = static_cast<sta_rec_sec*>(mwx_append_len(m,len));
    sec->tag = tag; sec->len = len;
    return sec;
}
"""
src += section(crypto, "int\nieee80211_cipher_keylen(", "int\nieee80211_set_key(")
src += section(driver, "int\nmwx_set_key(", "void\nmwx_delete_key(")
src += section(driver, "struct mwx_key_completion {", "void\nmwx_setkey_task(")
src += section(driver, "static int\nmt7921_key_to_cipher_id(", "int\nmt7921_mcu_sta_key_update(")
src += '#include "mwx-cases.hpp"\n'
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "security"
    subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", "-I", str(Path(__file__).parent),
                    "-x", "c++", "-", "-o", str(exe)], input=src, text=True, check=True)
    subprocess.run([exe], check=True)
