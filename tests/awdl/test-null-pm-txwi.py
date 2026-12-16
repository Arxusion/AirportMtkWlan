#!/usr/bin/env python3
"""Host ASan/UBSan test verifying Null Data (PM=1/0) TXWI queue priority and basic rate."""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
mwx_src = (root / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()


def extract_fn(src: str, sig: str) -> str:
    idx = src.index(sig)
    start = src.rfind("\n\n", 0, idx)
    start = 0 if start == -1 else start + 2
    end = src.index("\n}\n", idx) + 3
    return src[start:end]


fn_is_null = extract_fn(mwx_src, "mwx_is_null_data(const struct ieee80211_frame *wh)\n{")
fn_txwi_80211 = extract_fn(mwx_src, "mt7921_mac_write_txwi_80211(struct mwx_softc *sc,")
fn_lmac_map = extract_fn(mwx_src, "mt7921_lmac_mapping(uint8_t ac)\n{")
fn_txwi = extract_fn(mwx_src, "mt7921_mac_write_txwi(struct mwx_softc *sc,")

harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

typedef unsigned int u_int;

#define htole32(x) (x)
#define le32toh(x) (x)
#define NBPFILTER 0

#define IEEE80211_FC0_TYPE_MASK        0x0c
#define IEEE80211_FC0_TYPE_SHIFT       2
#define IEEE80211_FC0_TYPE_MGT         0x00
#define IEEE80211_FC0_TYPE_CTL         0x04
#define IEEE80211_FC0_TYPE_DATA        0x08
#define IEEE80211_FC0_SUBTYPE_MASK     0xf0
#define IEEE80211_FC0_SUBTYPE_SHIFT    4
#define IEEE80211_FC0_SUBTYPE_NODATA   0x40
#define IEEE80211_FC0_SUBTYPE_QOS      0x80
#define IEEE80211_FC0_SUBTYPE_ACTION   0xd0
#define IEEE80211_FC1_PROTECTED        0x40
#define IEEE80211_QOS_TID              0x000f
#define IEEE80211_CATEG_BA             3
#define IEEE80211_ACTION_ADDBA_REQ     0
#define IEEE80211_BA_AGREED            2
#define IEEE80211_ADDBA_AMSDU          0x0001
#define IEEE80211_IS_MULTICAST(a)      (((a)[0] & 1) != 0)

#define MT_TXD_SIZE                    32
#define MT_PACKET_ID_NO_SKB            0
#define MT_PACKET_ID_FIRST             1
#define MWX_MAX_WMM_SETS               4
#define MT_TX_TYPE_CT                  (2U << 23)
#define MT_LMAC_ALTX0                  0x10
#define MT_TXD0_TX_BYTES_MASK          0x0000ffffU
#define MT_TXD0_Q_IDX(x)               (((uint32_t)(x) & 0x7fU) << 25)
#define MT_TXD1_WLAN_IDX_MASK          0x000003ffU
#define MT_TXD1_HDR_INFO(x)            (((uint32_t)(x) & 0x1fU) << 16)
#define MT_TXD1_TID(x)                 (((uint32_t)(x) & 0x7U) << 21)
#define MT_TXD1_OWN_MAC_SHIFT          24
#define MT_TXD1_OWN_MAC_MASK           (0x3fU << 24)
#define MT_TXD1_TGID                   (1U << 30)
#define MT_TXD1_LONG_FORMAT            (1U << 31)
#define MT_HDR_FORMAT_802_11           (2U << 13)
#define MT_TXD2_SUB_TYPE(x)            (((uint32_t)(x) & 0xfU) << 0)
#define MT_TXD2_FRAME_TYPE(x)          (((uint32_t)(x) & 0x3U) << 4)
#define MT_TXD2_HTC_VLD                (1U << 13)
#define MT_TXD2_MULTICAST              (1U << 30)
#define MT_TXD2_FIX_RATE               (1U << 31)
#define MT_TXD3_REM_TX_COUNT_SHIFT     11
#define MT_TXD3_BA_DISABLE             (1U << 28)
#define MT_TXD3_SW_POWER_MGMT          (1U << 29)
#define MT_TXD3_PROTECT_FRAME          (1U << 31)
#define MT_TXD5_PID                    0x000000ffU
#define MT_TXD5_TX_STATUS_HOST         (1U << 10)
#define MT_TXD5_ADD_BA                 (1U << 14)
#define MT_TXD6_FIXED_BW               (1U << 12)
#define MT_TXD6_TX_RATE_SHIFT          16
#define MT_TXD6_TX_RATE_MASK           (0x3fffU << 16)
#define MT_TXD7_TYPE(x)                (((uint32_t)(x) & 0x3U) << 20)
#define MT_TXD7_SUB_TYPE(x)            (((uint32_t)(x) & 0xfU) << 22)
#define MT_TXD7_HW_AMSDU               (1U << 11)

enum mt76_txq_id { MT_TXQ_BE = 2, MT_TXQ_PSD = 4 };

struct ieee80211_frame {
    uint8_t i_fc[2];
    uint8_t i_dur[2];
    uint8_t i_addr1[6];
    uint8_t i_addr2[6];
    uint8_t i_addr3[6];
    uint8_t i_seq[2];
};

struct ieee80211_qosframe {
    struct ieee80211_frame hdr;
    uint8_t i_qos[2];
};

struct mbuf {
    uint8_t data[128];
    size_t len;
};

#define mtod(m, t) reinterpret_cast<t>((m)->data)
static size_t mbuf_len(struct mbuf *m) { return m->len; }
static size_t mbuf_pkthdr_len(struct mbuf *m) { return m->len; }

static bool ieee80211_has_qos(const struct ieee80211_frame *wh) {
    return (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
           (wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_QOS) != 0;
}

static uint16_t ieee80211_get_qos(const struct ieee80211_frame *wh) {
    const auto *qwh = reinterpret_cast<const struct ieee80211_qosframe *>(wh);
    return uint16_t(qwh->i_qos[0]) | (uint16_t(qwh->i_qos[1]) << 8);
}

static u_int ieee80211_get_hdrlen(const struct ieee80211_frame *wh) {
    return ieee80211_has_qos(wh) ? sizeof(struct ieee80211_qosframe) : sizeof(struct ieee80211_frame);
}

struct ieee80211_frame_min { uint8_t raw[16]; };

struct ieee80211_tx_ba {
    int ba_state = 0;
    uint16_t ba_params = 0;
};

struct ieee80211_node {
    ieee80211_tx_ba ni_tx_ba[8];
};

struct mwx_node {
    ieee80211_node ni;
    uint16_t wcid = 1;
};

struct mt76_txwi {
    uint32_t txwi[8];
};

struct mwx_vif {
    uint32_t omac_idx = 0;
    uint8_t wmm_idx = 1;
    uint8_t band_idx = 0;
};

struct ieee80211com {};

struct mwx_softc {
    ieee80211com sc_ic;
    mwx_vif sc_vif;
    int sc_tx_amsdu = 1;
};

static uint32_t g_basic_rate = 0x004b;
static uint32_t mt7921_mac_tx_rate_val(struct mwx_softc *) { return g_basic_rate; }
static int mwx_is_eapol(struct mbuf *, u_int) { return 0; }
'''

tests = r'''
static uint8_t qidx_of(const mt76_txwi &txp) {
    return uint8_t((txp.txwi[0] >> 25) & 0x7fU);
}

int main() {
    mwx_softc sc{};
    mwx_node mn{};
    mn.ni.ni_tx_ba[0].ba_state = IEEE80211_BA_AGREED;
    mn.ni.ni_tx_ba[0].ba_params = IEEE80211_ADDBA_AMSDU;

    auto make_frame = [&](uint8_t fc0, uint8_t qos0, size_t len) {
        mbuf m{};
        m.len = len;
        auto *wh = mtod(&m, ieee80211_frame *);
        wh->i_fc[0] = fc0;
        wh->i_addr1[0] = 0x02; // unicast AP BSSID
        if (len >= sizeof(ieee80211_qosframe)) {
            auto *qwh = mtod(&m, ieee80211_qosframe *);
            qwh->i_qos[0] = qos0;
        }
        return m;
    };

    // 1. Non-QoS Null Data (PM=1/0): must use VO queue (wmm_idx*4 + 3 = 7), fixed basic rate,
    //    BA_DISABLE, SW_POWER_MGMT, and no HW_AMSDU.
    {
        mbuf m = make_frame(IEEE80211_FC0_TYPE_DATA | IEEE80211_FC0_SUBTYPE_NODATA, 0, sizeof(ieee80211_frame));
        mt76_txwi txp{};
        mt7921_mac_write_txwi(&sc, &m, &mn.ni, &txp);
        assert(qidx_of(txp) == 7); // wmm_idx=1, ac=0 (VO) -> 4 + 3
        assert((txp.txwi[2] & MT_TXD2_FIX_RATE) != 0);
        assert((txp.txwi[3] & MT_TXD3_BA_DISABLE) != 0);
        assert((txp.txwi[3] & MT_TXD3_SW_POWER_MGMT) != 0);
        assert((txp.txwi[6] & MT_TXD6_FIXED_BW) != 0);
        assert(((txp.txwi[6] & MT_TXD6_TX_RATE_MASK) >> MT_TXD6_TX_RATE_SHIFT) == g_basic_rate);
        assert((txp.txwi[7] & MT_TXD7_HW_AMSDU) == 0);
    }

    // 2. QoS Null Data (0xc8): same VO + fixed basic rate + SW_POWER_MGMT + no HW_AMSDU.
    {
        mbuf m = make_frame(IEEE80211_FC0_TYPE_DATA | IEEE80211_FC0_SUBTYPE_QOS | IEEE80211_FC0_SUBTYPE_NODATA,
                            0, sizeof(ieee80211_qosframe));
        mt76_txwi txp{};
        mt7921_mac_write_txwi(&sc, &m, &mn.ni, &txp);
        assert(qidx_of(txp) == 7);
        assert((txp.txwi[2] & MT_TXD2_FIX_RATE) != 0);
        assert((txp.txwi[3] & MT_TXD3_BA_DISABLE) != 0);
        assert((txp.txwi[3] & MT_TXD3_SW_POWER_MGMT) != 0);
        assert((txp.txwi[7] & MT_TXD7_HW_AMSDU) == 0);
    }

    // 3. Regular QoS Data (TID 0, BE): must stay on BE queue (wmm_idx*4 + 1 = 5), RA rate,
    //    BA enabled, HW_AMSDU enabled, no SW_POWER_MGMT.
    {
        mbuf m = make_frame(IEEE80211_FC0_TYPE_DATA | IEEE80211_FC0_SUBTYPE_QOS, 0, 120);
        mt76_txwi txp{};
        mt7921_mac_write_txwi(&sc, &m, &mn.ni, &txp);
        assert(qidx_of(txp) == 5); // wmm_idx=1, ac=2 (BE) -> 4 + 1
        assert((txp.txwi[2] & MT_TXD2_FIX_RATE) == 0);
        assert((txp.txwi[3] & MT_TXD3_BA_DISABLE) == 0);
        assert((txp.txwi[3] & MT_TXD3_SW_POWER_MGMT) == 0);
        assert((txp.txwi[7] & MT_TXD7_HW_AMSDU) != 0);
    }

    // LLW QoS must use VO without inheriting the TID 0 A-MSDU agreement.
    {
        mbuf m = make_frame(IEEE80211_FC0_TYPE_DATA | IEEE80211_FC0_SUBTYPE_QOS, 7, 120);
        mt76_txwi txp{};
        mt7921_mac_write_txwi(&sc, &m, &mn.ni, &txp);
        assert(qidx_of(txp) == 7);
        assert((txp.txwi[1] & MT_TXD1_TID(7)) == MT_TXD1_TID(7));
        assert(!(txp.txwi[7] & MT_TXD7_HW_AMSDU));
    }

    // 4. Regular non-QoS Data (0x08): stays on BE queue without FIX_RATE or SW_POWER_MGMT.
    {
        mbuf m = make_frame(IEEE80211_FC0_TYPE_DATA, 0, 120);
        mt76_txwi txp{};
        mt7921_mac_write_txwi(&sc, &m, &mn.ni, &txp);
        assert(qidx_of(txp) == 5);
        assert((txp.txwi[2] & MT_TXD2_FIX_RATE) == 0);
        assert((txp.txwi[3] & MT_TXD3_BA_DISABLE) == 0);
        assert((txp.txwi[3] & MT_TXD3_SW_POWER_MGMT) == 0);
    }

    // 5. Management frame: VO queue + FIX_RATE + BA_DISABLE, without SW_POWER_MGMT.
    {
        mbuf m = make_frame(IEEE80211_FC0_TYPE_MGT | IEEE80211_FC0_SUBTYPE_ACTION, 0, 64);
        mt76_txwi txp{};
        mt7921_mac_write_txwi(&sc, &m, &mn.ni, &txp);
        assert(qidx_of(txp) == 7);
        assert((txp.txwi[2] & MT_TXD2_FIX_RATE) != 0);
        assert((txp.txwi[3] & MT_TXD3_BA_DISABLE) != 0);
        assert((txp.txwi[3] & MT_TXD3_SW_POWER_MGMT) == 0);
    }

    puts("PASS Null PM TXWI: VO queue, basic rate, BA_DISABLE, SW_POWER_MGMT verified");
    return 0;
}
'''

src_path = Path("tmp/test_null_pm_txwi.cpp")
bin_path = Path("tmp/test_null_pm_txwi")
src_path.write_text("\n".join([harness, fn_is_null, fn_txwi_80211, fn_lmac_map, fn_txwi, tests]))
subprocess.run(
    ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-variable", "-Werror", "-fsanitize=address,undefined",
     str(src_path), "-o", str(bin_path)],
    check=True,
)
subprocess.run([str(bin_path)], check=True)
