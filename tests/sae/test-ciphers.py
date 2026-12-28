"""CCMP/GCMP/BIP wire bytes, receive, replay and rekey tests, no network or device."""
import hashlib
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
openbsd = here.parents[1] / "mtk80211/openbsd"
net = openbsd / "net80211"
crypto = openbsd / "crypto"


def section(name, begin, end):
    text = (net / ("ieee80211_" + name)).read_text()
    i = text.index(begin)
    return text[i:text.index(end, i)]


def source(path):
    return "\n".join(line for line in path.read_text().splitlines()
                     if not line.startswith("#include ")) + "\n"


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / "crypto").mkdir()
    for name in ["aes.h", "cmac.h", "gmac.h"]:
        (path / "crypto" / name).write_text((crypto / name).read_text())
    body = '#include "cipher-host.hpp"\n'
    body += section("crypto.h", "enum ieee80211_cipher {", "#define IEEE80211_PMK_LEN")
    body += section("crypto.h", "struct ieee80211_key {", "#define IEEE80211_KEYBUF_SIZE")
    node = (net / "ieee80211_node.h").read_text()
    body += "\n".join(line for line in node.splitlines()
                      if line.startswith(("#define IEEE80211_NODE_", "#define IEEE80211_RXI_",
                                          "#define IEEE80211_SA_QUERY_")) and not line.endswith("\\")) + "\n"
    body += '#include "pmf-host.hpp"\n'
    body += section("crypto.c", "int\nieee80211_cipher_keylen(", "/* A retransmitted message")
    body += source(crypto / "aes.c") + source(crypto / "cmac.c")
    body += source(crypto / "gmac.c").split("#define AESCTR_NONCESIZE")[0]
    body += source(net / "ieee80211_gcm.h")
    body += source(net / "ieee80211_crypto_ccmp.c")
    body += source(net / "ieee80211_crypto_bip.c")
    body += section("crypto.c", "int\nieee80211_rsn_keys_ready(", "struct ieee80211_key *\nieee80211_get_txkey")
    body += section("crypto.c", "struct ieee80211_key *\nieee80211_get_rxkey(", "mbuf_t\nieee80211_decrypt")
    body += section("crypto.c", "mbuf_t\nieee80211_decrypt(", "/*\n * SHA1-based")
    body += section("pae_input.c", "int\nieee80211_must_update_group_key(", "static int\nieee80211_install_ptk(")
    body += section("input.c", "mbuf_t\nieee80211_input_hwdecrypt(", "/*\n * Process a received frame")
    text = (net / "ieee80211.h").read_text()
    a = text.index("enum {\n\tIEEE80211_CATEG_SPECTRUM")
    body += text[a:text.index("\n}", text.index("ieee80211_robust_mgmt(", a)) + 3]
    body += section("output.c", "static mbuf_t\nieee80211_protect_mgmt(", "/*\n * Send a management frame")
    body += section("proto.c", "void\nieee80211_sa_query_timeout(", "void\nieee80211_ht_negotiate_chw")
    body += section("input.c", "void\nieee80211_recv_sa_query_req(", "void\nieee80211_recv_action(")
    body += """
static mbuf_t rx_mgmt(ieee80211com *ic, ieee80211_node *ni, mbuf_t m, ieee80211_rxinfo *rxi) {
    auto *wh = mtod(m, struct ieee80211_frame *);
    int hdrlen = sizeof(*wh), subtype = wh->i_fc[0] & 0xf0;
    {
"""
    body += section("input.c", "                const bool hw = rxi->rxi_flags", "#if NBPFILTER")
    body += """
    return m;
out:
    if (m) mbuf_freem(m);
    return nullptr;
}
#include "pmf-cases.hpp"
#include "cipher-cases.hpp"
"""
    exe = path / "test"
    subprocess.run(["clang++", "-std=c++14", "-Wno-unknown-attributes",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(path), "-I", str(here), "-x", "c++", "-", "-o", str(exe)],
                   input=body, text=True, check=True)
    wire = subprocess.check_output([exe])
    # Per-suite packet digests generated independently by cipher-reference.py.inc.
    expected = [
        "46ba5d3cbfa56a06110c4f2a1ca3c8310d58c391a7ae60b7d7ffe702dfeae0d2",
        "78aca2177d76e73497e20fa8adac5294434514b85f4e3a31be36091d4590fbf1",
        "990b3690576073f507b122dbfad1b7bdbd3ff4cadbdf06abdb404d598edb38eb",
        "39f715d24a0feaef2893b007d4d0363f463b8e6f9b5109c19d096b25d3798a19",
        "f2e10f1a8cabf052c8b5e5fd5aef227bec9dac4aed14b2335ad47a1fa1a59a81",
        "ac0cb40b88ed8d6f147eb2f993c6917492288a1bc98f56bd7e5f8e99a8b1099c",
        "65aa3209a0fb425545f432cd2fb51b9d5a04faea17b2d00f5943e7a8c4a5f15d",
        "4b805a68c7c771ea1e42b729f76c11324f6d1cb87163ac83102dab63ac659fae",
    ]
    nbytes = sum((0, 1, 15, 16, 17, 47, 127, 128, 129, 1500))
    for suite, digest in enumerate(expected):
        if suite < 4:
            n = nbytes * 3 + 10 * (24 + 26 + 32 + 3 * (16 if suite == 0 else 24))
        else:
            n = nbytes + 10 * (24 + (18 if suite == 4 else 26))
        assert hashlib.sha256(wire[:n]).hexdigest() == digest, suite
        wire = wire[n:]
    assert not wire
