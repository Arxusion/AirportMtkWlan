"""验证硬件拆分子帧的长度、填充及丢弃计数。"""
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
int main() {
    Driver sc{};
    for (unsigned pad : {0,2}) for (unsigned tail : {0,1,2,3}) for (unsigned group : {0,1}) {
        Packet m; m.bytes.resize(26 + pad + 14 + 71 + tail);
        m.bytes[0] = 0x88; m.bytes[4] = 2;
        auto *sub = m.bytes.data() + 26 + pad;
        sub[0] = group ? 0x33 : 0x06;
        sub[6] = 0x42; sub[13] = 71; sub[14] = 0xaa; sub[15] = 0xaa; sub[16] = 0x03;
        Info info{};
        assert(fill(&sc, &m, 1, &info) == 0 && info.rxi_flags == 16);
        assert(m.start == pad && mbuf_len(&m) == 26 + 14 + 71);
        auto *frame = mtod(&m, uint8_t *);
        assert(frame[24] == 128 && frame[26] == (group ? 0x33 : 0x06) && frame[40] == 0xaa);
    }
    Packet m; m.bytes.resize(40); Info info{};
    assert(fill(&sc, &m, 1, &info) < 0 && sc.sc_rx_drops.amsduNoQos == 1);
    m.bytes[0] = 0x88;
    m.bytes.resize(39);
    assert(fill(&sc, &m, 1, &info) < 0 && sc.sc_rx_drops.amsduShort == 1);
    m.bytes.resize(44); m.bytes[39] = 32; m.bytes[41] = 32;
    assert(fill(&sc, &m, 1, &info) < 0 && sc.sc_rx_drops.amsduSublen == 1 && !info.rxi_flags);
}
"""
for bit, counter in [("MT_RXD2_NORMAL_AMSDU_ERR", "amsduErr"), ("MT_RXD2_NORMAL_MAX_LEN_ERROR", "maxLen"),
                     ("MT_RXD1_NORMAL_TKIP_MIC_ERR", "tkip")]:
    branch = rx.split(" & " + bit + ") {", 1)[1].split("return ", 1)[0]
    assert "++sc->sc_rx_drops." + counter in branch

with tempfile.TemporaryDirectory(dir=root / "build", prefix="split-msdu-") as temp:
    cpp = Path(temp) / "split.cpp"
    cpp.write_text(pre + "static int mwx_split_msdu_offset(" + helper + "\n}\n" +
                   "int fill(Driver *sc, Packet *m, unsigned rxd4, Info *rxi) {" + split + "\n}\n" + tests)
    exe = cpp.with_suffix("")
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
