#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate the A-MSDU subframe length and LLC/SNAP checks in the RX path."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()
helper = source.split("static int mwx_split_msdu_offset(", 1)[1].split("\n}\n", 1)[0]
rx = source.split("\nmt7921_mac_fill_rx(struct mwx_softc *sc,", 1)[1].split("\n}\n", 1)[0]
split = rx[rx.index("\n\tif ((rxd4 & MT_RXD4_NORMAL_PAYLOAD_FORMAT)"):]
pre = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
using u_int = unsigned;
struct ieee80211_frame { uint8_t i_fc[2], duration[2], i_addr1[6], rest[14]; };
struct Packet { std::vector<uint8_t> bytes; size_t start = 0; };
#define mtod(m,t) reinterpret_cast<t>((m)->bytes.data() + (m)->start)
#define MT_RXD4_NORMAL_PAYLOAD_FORMAT 3
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_FC1_ORDER 128
#define IEEE80211_QOS_AMSDU 128
#define MWX_RXI_AMSDU_SHIFT 4
static size_t mbuf_len(Packet *m) { return m->bytes.size() - m->start; }
static void m_adj(Packet *m, int n) {
    if (n < 0) m->bytes.resize(m->bytes.size() + n);
    else m->start += n;
}
static bool ieee80211_has_qos(ieee80211_frame *f) { return f->i_fc[0] == 0x88; }
static unsigned ieee80211_get_hdrlen(ieee80211_frame *f) { return ieee80211_has_qos(f) ? 26 : 24; }
struct Driver { struct { unsigned amsduNoQos, amsduShort, amsduSublen; } sc_rx_drops; };
struct Info { unsigned rxi_flags; };
"""
tests = r"""
static const uint8_t unicast[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
static const uint8_t group[6] = {0x33, 0x11, 0x22, 0x33, 0x44, 0x55};

int main() {
    Driver sc{};
    Info info{};

    // Well-formed subframes: with and without the 2 pad bytes, 0-3 trailing
    // bytes, unicast and group addressed. The subframe DA is our address, so
    // the pad-byte detection picks the offset the frame really carries.
    for (unsigned pad : {0,2}) for (unsigned tail : {0,1,2,3}) for (unsigned g : {0,1}) {
        Packet m; m.bytes.assign(26 + pad + 14 + 71 + tail, 0);
        m.bytes[0] = 0x88;
        memcpy(m.bytes.data() + 4, g ? group : unicast, 6);
        auto *sub = m.bytes.data() + 26 + pad;
        memcpy(sub, g ? group : unicast, 6);
        sub[6] = 0x42;
        sub[12] = 0; sub[13] = 71;
        sub[14] = 0xaa; sub[15] = 0xaa; sub[16] = 0x03; // LLC/SNAP header
        Info i{};
        assert(fill(&sc, &m, 1, &i) == 0 && i.rxi_flags == 16);
        assert(m.start == pad && mbuf_len(&m) == 26 + 14 + 71);
        auto *frame = mtod(&m, uint8_t *);
        assert(frame[24] == 128 && memcmp(frame + 26, g ? group : unicast, 6) == 0 && frame[40] == 0xaa);
    }

    // Payload without the LLC/SNAP header: the length field belongs to some
    // other byte position, drop the subframe instead of delivering it.
    Packet m; m.bytes.assign(26 + 2 + 14 + 71 + 3, 0);
    m.bytes[0] = 0x88;
    memcpy(m.bytes.data() + 4, unicast, 6);
    auto *body = m.bytes.data() + 26 + 2;
    memcpy(body, unicast, 6);
    body[12] = 0; body[13] = 71;
    assert(fill(&sc, &m, 1, &info) < 0);

    // MSDU shorter than the 8-byte SNAP header: drop.
    m = Packet{};
    m.bytes.assign(26 + 2 + 14 + 5 + 3, 0);
    m.bytes[0] = 0x88;
    memcpy(m.bytes.data() + 4, unicast, 6);
    body = m.bytes.data() + 26 + 2;
    memcpy(body, unicast, 6);
    body[12] = 0; body[13] = 5;
    body[14] = 0xaa; body[15] = 0xaa; body[16] = 0x03;
    assert(fill(&sc, &m, 1, &info) < 0);

    // A 1-byte candidate must be rejected by the length check before the SNAP
    // probe, which would otherwise read past the subframe (ASan catches it).
    m = Packet{};
    m.bytes.assign(26 + 2 + 14 + 1, 0);
    m.bytes[0] = 0x88;
    memcpy(m.bytes.data() + 4, unicast, 6);
    body = m.bytes.data() + 26 + 2;
    memcpy(body, unicast, 6);
    body[12] = 0; body[13] = 1;
    body[14] = 0xaa; // 首字节命中探针，旧顺序会继续读 +15/+16
    assert(fill(&sc, &m, 1, &info) < 0);

    // MSDU above the 2304-byte 802.11 maximum: drop even though it fits.
    m = Packet{};
    m.bytes.assign(26 + 2 + 14 + 2306, 0);
    m.bytes[0] = 0x88;
    memcpy(m.bytes.data() + 4, unicast, 6);
    body = m.bytes.data() + 26 + 2;
    memcpy(body, unicast, 6);
    body[12] = 2306 >> 8; body[13] = 2306 & 0xff;
    body[14] = 0xaa; body[15] = 0xaa; body[16] = 0x03;
    assert(fill(&sc, &m, 1, &info) < 0);

    // The 2304-byte maximum itself is legal and must still be accepted.
    m = Packet{};
    m.bytes.assign(26 + 2 + 14 + 2304, 0);
    m.bytes[0] = 0x88;
    memcpy(m.bytes.data() + 4, unicast, 6);
    body = m.bytes.data() + 26 + 2;
    memcpy(body, unicast, 6);
    body[12] = 2304 >> 8; body[13] = 2304 & 0xff;
    body[14] = 0xaa; body[15] = 0xaa; body[16] = 0x03;
    Info big{};
    assert(fill(&sc, &m, 1, &big) == 0 && big.rxi_flags == 16 && mbuf_len(&m) == 26 + 14 + 2304);
}
"""
build = Path(os.environ.get("MTK_TEST_BUILD_DIR", root / "build/tests"))
build.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=build, prefix="amsdu-sublen-") as temp:
    cpp = Path(temp) / "sublen.cpp"
    cpp.write_text(pre + "static int mwx_split_msdu_offset(" + helper + "\n}\n" +
                   "int fill(Driver *sc, Packet *m, unsigned rxd4, Info *rxi) {" + split + "\n}\n" + tests)
    exe = cpp.with_suffix("")
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
