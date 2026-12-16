#!/usr/bin/env python3
"""Host ASan/UBSan tests for Connac2 AWDL unicast data rate selection & feedback ladder."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
mwx_src = (root / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()

def extract_fn(src: str, sig: str) -> str:
    idx = src.index(sig)
    start = src.rfind("\nstatic ", 0, idx)
    end = src.index("\n}\n", idx) + 3
    return src[start + 1:end]

fn_rate_val = extract_fn(mwx_src, "\nmwx_awdl_rate_val(")
fn_rate_fb = extract_fn(mwx_src, "\nmwx_awdl_rate_feedback(")

awdl_txwi_start = mwx_src.index("\tif (awdlAnnouncement != MwxAwdlTx::None) {")
awdl_txwi_end = mwx_src.index("\n#else\n", awdl_txwi_start)
awdl_txwi_block = mwx_src[awdl_txwi_start:awdl_txwi_end]

fn_apply_awdl_txwi = """
enum class MwxAwdlTx : uint8_t { None, Sync, Service, VerifiedService, Data, GroupData };
struct mbuf { uint8_t buf[64]; };
struct mt76_txwi { uint32_t txwi[8]; };
struct mwx_txwi { MwxAwdlTx mt_awdl; uint32_t mt_awdl_epoch; };
static inline uint32_t le32toh(uint32_t v) { return v; }
static inline uint32_t htole32(uint32_t v) { return v; }
#define mtod(m, t) ((t)((m)->buf))

#define HW_BSSID_1 1
#define MT_TXD1_WLAN_IDX_MASK 0x000003ffU
#define MT_TXD1_OWN_MAC_MASK 0x3f000000U
#define MT_TXD1_OWN_MAC_SHIFT 24
#define MT_TXD2_FIX_RATE (1U << 31)
#define MT_TXD3_SN_VALID (1U << 31)
#define MT_TXD3_BA_DISABLE (1U << 28)
#define MT_TXD3_SEQ 0x0fff0000U
#define MT_TXD3_REM_TX_COUNT_MASK 0x0000f800U
#define MT_TXD3_REM_TX_COUNT_SHIFT 11
#define MT_TXD3_PROTECT_FRAME (1U << 1)
#define MT_TXD3_NO_ACK (1U << 0)
#define MT_TXD6_FIXED_BW (1U << 2)
#define MT_TXD6_TX_RATE_SHIFT 16
#define MT_TXD6_TX_RATE_MASK 0x3fff0000U
#define MT_TXD7_HW_AMSDU (1U << 10)

static void apply_awdl_txwi_patch(mwx_softc *sc, const mbuf *m, mwx_txwi *mt,
                                  mt76_txwi *txp, MwxAwdlTx awdlAnnouncement)
{
	mt->mt_awdl = awdlAnnouncement;
	if (awdlAnnouncement == MwxAwdlTx::VerifiedService)
		mt->mt_awdl_epoch = sc->sc_awdl_channel_epoch;
""" + awdl_txwi_block + "\n}\n"

harness = r"""
#include <cassert>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <cstddef>
#include <cerrno>
#define htole16(x) (uint16_t(x))
#define htole32(x) (uint32_t(x))
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_NWID_LEN 32
#define GENMASK(high, low) ((UINT32_MAX >> (31 - (high))) & (UINT32_MAX << (low)))
#include "if_mwxreg.h"
#include "MtkMwxAwdlPeer.hpp"
#include "MtkMwxOffchannel.hpp"
#include <HAL/MtkAwdlAnnouncement.hpp>
using MwxOffchannel::Phase;

static int g_knob_rate = 1;
static int g_knob_ht = 1;
static int g_knob_vht = 1;

static int PE_parse_boot_argn(const char *arg, void *ptr, int len)
{
    if (len < static_cast<int>(sizeof(int)) || !ptr)
        return 0;
    if (strcmp(arg, "amtk_awdl_rate") == 0 && g_knob_rate != 1) {
        *static_cast<int *>(ptr) = g_knob_rate;
        return 1;
    }
    if (strcmp(arg, "amtk_awdl_ht") == 0 && g_knob_ht != 1) {
        *static_cast<int *>(ptr) = g_knob_ht;
        return 1;
    }
    if (strcmp(arg, "amtk_awdl_vht") == 0 && g_knob_vht != 1) {
        *static_cast<int *>(ptr) = g_knob_vht;
        return 1;
    }
    return 0;
}

constexpr int MWX_HW_MT7922=22;
static uint64_t mwx_now_us() {return 1000000;}
static uint32_t lastTxd5;
struct mwx_awdl_completions_stub {
    MtkAwdl::LLWNegotiation llwNegotiation;
    uint8_t txRateIdx = 0;
};

struct mwx_softc {
    int sc_hwtype=MWX_HW_MT7922;
    mwx_awdl_completions_stub sc_awdl_completions{};
    MwxOffchannel::State sc_offchan{};
    MwxAwdlPeer::Slot sc_awdl_peer{};
    struct { int num_streams = 2; } sc_capa;
    struct { int fixedMcs = 11; } sc_awdl_he;
    uint8_t sc_awdl_rate_idx = 0;
    uint16_t sc_awdl_rate_hold = 0;
    uint16_t sc_awdl_rate_acks = 0;
    uint8_t sc_awdl_rate_fails = 0;
    uint8_t sc_awdl_rate_consec_fails = 0;
    uint16_t sc_awdl_rate_window = 0;
    uint8_t sc_awdl_tx_channel = 161;
    MwxAwdlPeer::ChannelWidth sc_awdl_width{};
    uint32_t sc_awdl_channel_epoch = 7;
    bool sc_awdl_dev_active = true;
    struct {
        struct { uint16_t wcid = 0x55; } vif_mn;
    } sc_vif;
};
"""

# Exercise the same channel, WCID and bandwidth decisions that feed TXD6 in mwx_tx.
tx = mwx_src.split("int\nmwx_tx(", 1)[1]
dedicated = tx[tx.index("const bool onHome"):tx.index("const bool qosTidZero")]
rate = tx[tx.index("const MwxAwdlPeer::ChannelWidth width"):tx.index("const uint32_t mode")]
descriptor = """
static unsigned mbuf_len(unsigned n) { return n; }
static uint32_t dataTxd6(mwx_softc *sc, unsigned m = 24, unsigned fc = 8, unsigned tid = 0) {
    struct { uint8_t mt_awdl_away; } record{sc->sc_offchan.away}, *mt = &record;
    auto &peer = sc->sc_awdl_peer;
    constexpr bool unicast = true, baAction = false;
    struct {uint32_t txwi[8];} desc{}, *txp=&desc;
    uint8_t header[512]{};
    if (m==140) {
        auto ip=header+34;
        ip[0]=0x60; ip[5]=ip[45]=66; ip[6]=17;
        ip[8]=ip[24]=0xfd; ip[40]=1; ip[42]=2;
    }
    header[0] = fc;
    header[24] = tid;
    const uint8_t snap[] = {0xaa,0xaa,3,0,0,0,0x86,0xdd};
    memcpy(header + (fc == 8 ? 24 : 26), snap, 8);
    memcpy(header + 4, peer.mac, 6);
""" + dedicated + rate + "lastTxd5=txp->txwi[5]; return MwxAwdlPeer::fixedDataRate(rateVal, width); }"

tests = r"""
static inline uint32_t expected_ofdm(uint16_t rix)
{
    return (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | rix;
}

static inline uint32_t expected_vht(uint16_t nssIdx, uint16_t mcs)
{
    return (nssIdx << MT_TX_RATE_NSS_SHIFT) | (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | mcs;
}

int main()
{
    mwx_softc visit{};
    visit.sc_awdl_tx_channel = 157;
    visit.sc_awdl_peer.active = true;
    visit.sc_awdl_peer.channel = 157;
    visit.sc_awdl_peer.width = {CMD_CBW_80MHZ, 155};
    visit.sc_awdl_rate_idx = 15;
    visit.sc_offchan.phase = Phase::Away;
    visit.sc_offchan.away = 149;
    const auto narrow = MwxAwdlPeer::ChannelWidth{};
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate(expected_vht(1,8), narrow));
    // Off-channel visits never emit unadvertised HE; WCID 14 on 149 uses 20 MHz VHT 2SS MCS8.
    visit.sc_awdl_peer.channel = 149;
    visit.sc_awdl_peer.width = {CMD_CBW_20MHZ, 149};
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate(expected_vht(1, 8), {CMD_CBW_20MHZ, 149}));
    // Dual-channel 20 MHz peer installed on 149 remains usable on 5 GHz home 157 when offchan is enabled,
    // and uses active home RA / HE rate without falling back to cross-channel fixed-rate legacy clamp.
    visit.sc_offchan.enabled = true;
    visit.sc_offchan.phase = Phase::Home;
    constexpr uint32_t expected_he_2ss_mcs11 = (1u << 10) | (8u << 6) | 11;
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate(expected_he_2ss_mcs11, {CMD_CBW_20MHZ, 149}));
    // Wide 80 MHz peer installed on 149 remains usable on 5 GHz 80 MHz home 157 without WCID teardown.
    visit.sc_awdl_width = {CMD_CBW_80MHZ, 155};
    visit.sc_awdl_peer.width = {CMD_CBW_80MHZ, 155};
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate(expected_he_2ss_mcs11, {CMD_CBW_80MHZ, 155}));
    const auto basic = MwxAwdlPeer::fixedDataRate(expected_ofdm(11), narrow);
    assert(dataTxd6(&visit, 138) == basic && dataTxd6(&visit, 140, 0x88) == dataTxd6(&visit));
    assert(!lastTxd5 && !visit.sc_awdl_completions.llwNegotiation.requests);
    assert(dataTxd6(&visit, 140, 0x88, 7) == basic);
    assert(lastTxd5==(MT_TXD5_TX_STATUS_HOST | MtkAwdl::llwTxStatusPid));
    assert(dataTxd6(&visit, 140, 0x88, 7)==basic && !lastTxd5);
    assert(dataTxd6(&visit, 256) == basic && dataTxd6(&visit, 257) == dataTxd6(&visit));
    visit.sc_awdl_width = {};
    visit.sc_offchan.enabled = false;
    visit.sc_offchan.phase = Phase::Away;
    visit.sc_awdl_peer.channel = 157;
    visit.sc_awdl_peer.width = {CMD_CBW_80MHZ, 155};
    g_knob_vht = 0;
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate((MT_PHY_TYPE_HT << MT_TX_RATE_MODE_SHIFT) | 7, narrow));
    g_knob_vht = 1;
    visit.sc_offchan.away = 6;
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate(expected_ofdm(12), narrow));
    mwx_awdl_rate_feedback(&visit, false, false, 0, true);
    assert(visit.sc_awdl_rate_idx == 5);
    for (int n = 0; n < 3; ++n) mwx_awdl_rate_feedback(&visit, true, false, 0, true);
    assert(visit.sc_awdl_rate_idx == 4);
    assert(dataTxd6(&visit) == MwxAwdlPeer::fixedDataRate(expected_ofdm(8), narrow));

    mwx_softc sc{};
    // Initial rung is 6 Mbps OFDM (rix 11).
    assert(mwx_awdl_rate_val(&sc, true) == expected_ofdm(11));

    // Climb all 11 rungs on 5 GHz (8 consecutive ACKs per rung).
    const uint32_t rungs[] = {
        expected_ofdm(11), expected_ofdm(10), expected_ofdm(9),
        expected_ofdm(13), expected_ofdm(8),  expected_ofdm(12),
        (MT_PHY_TYPE_HT << MT_TX_RATE_MODE_SHIFT) | 7,
        expected_vht(0, 8),
        expected_vht(1, 5),
        expected_vht(1, 7),
        expected_vht(1, 8),
    };
    for (size_t i = 0; i < 10; ++i) {
        assert(mwx_awdl_rate_val(&sc, true) == rungs[i]);
        for (int a = 0; a < 7; ++a)
            mwx_awdl_rate_feedback(&sc, false);
        assert(sc.sc_awdl_rate_idx == i);
        mwx_awdl_rate_feedback(&sc, false);
        assert(sc.sc_awdl_rate_idx == i + 1);
        assert(sc.sc_awdl_completions.txRateIdx == i + 1);
    }
    assert(mwx_awdl_rate_val(&sc, true) == rungs[10]);

    auto wide = sc;
    for (int a = 0; a < 8; ++a)
        mwx_awdl_rate_feedback(&wide, false, true);
    assert(wide.sc_awdl_rate_idx == 11);
    assert(mwx_awdl_rate_val(&wide, true, true) == expected_vht(1, 9));
    assert(mwx_awdl_rate_val(&wide, true, false) == expected_vht(1, 8));
    mwx_awdl_rate_feedback(&wide, false, false);
    assert(wide.sc_awdl_rate_idx == 10);

    for (bool wideBw : {false,true}) {
        auto he = sc;
        const unsigned lastVht = wideBw ? 11 : 10;
        he.sc_awdl_rate_idx = lastVht;
        for (unsigned i = 8; i <= 11; ++i) {
            for (int ack = 0; ack < 8; ++ack) mwx_awdl_rate_feedback(&he, false, wideBw, 11);
            assert(mwx_awdl_rate_val(&he,true,wideBw,11) ==
                ((1u << 10) | (8u << 6) | i));
        }
        assert((mwx_awdl_rate_val(&he,true,wideBw,9) & 63) == 9);
        for (unsigned i = 0; i < 12; ++i) mwx_awdl_rate_feedback(&he,true,wideBw,11);
        assert(he.sc_awdl_rate_idx == lastVht);
        assert(mwx_awdl_rate_val(&he,true,wideBw,11) == expected_vht(1,wideBw ? 9 : 8));
    }
    // 2.4 GHz (useHt=false) must cap at 54 Mbps OFDM even if idx==10.
    assert(mwx_awdl_rate_val(&sc, false) == expected_ofdm(12));

    // amtk_awdl_vht=0 must cap 5 GHz at HT MCS7.
    g_knob_vht = 0;
    assert(mwx_awdl_rate_val(&sc, true) == rungs[6]);
    g_knob_vht = 1;

    // amtk_awdl_ht=0 must cap 5 GHz at 54 Mbps OFDM too.
    g_knob_ht = 0;
    assert(mwx_awdl_rate_val(&sc, true) == expected_ofdm(12));
    g_knob_ht = 1;

    // amtk_awdl_rate=0 locks permanently to 6 Mbps OFDM.
    g_knob_rate = 0;
    assert(mwx_awdl_rate_val(&sc, true) == expected_ofdm(11));
    g_knob_rate = 1;

    // Isolated 1-2 misses must NOT drop the rung (prevents edge-jitter death spiral).
    mwx_awdl_rate_feedback(&sc, true);
    mwx_awdl_rate_feedback(&sc, true);
    assert(sc.sc_awdl_rate_idx == 10);

    // 3rd consecutive failure steps down immediately and arms 16-ack holdback.
    mwx_awdl_rate_feedback(&sc, true);
    assert(sc.sc_awdl_rate_idx == 9 && sc.sc_awdl_rate_hold == 16);

    // Subsequent ACKs decrement holdback first without climbing prematurely.
    for (int a = 0; a < 16; ++a)
        mwx_awdl_rate_feedback(&sc, false);
    assert(sc.sc_awdl_rate_idx == 9 && sc.sc_awdl_rate_hold == 0);

    // >=4 failures within a 16-frame window (>=25% loss) also steps down.
    sc.sc_awdl_rate_window = 0;
    sc.sc_awdl_rate_fails = 0;
    for (int k = 0; k < 3; ++k) {
        mwx_awdl_rate_feedback(&sc, true);
        mwx_awdl_rate_feedback(&sc, false);
    }
    assert(sc.sc_awdl_rate_idx == 9);
    mwx_awdl_rate_feedback(&sc, true);
    assert(sc.sc_awdl_rate_idx == 8 && sc.sc_awdl_rate_hold == 16);

    // Bounded exponential backoff caps at 64 after repeated drops (never 4096 death spiral).
    for (int step = 0; step < 30; ++step)
        mwx_awdl_rate_feedback(&sc, true);
    assert(sc.sc_awdl_rate_idx == 0 && sc.sc_awdl_rate_hold == 64);
    assert(sc.sc_awdl_completions.txRateIdx == 0);

    // Null guard.
    mwx_awdl_rate_feedback(nullptr, true);

    puts("PASS: extracted AWDL Connac2 rate ladder (OFDM/HT/VHT 2SS, 8-ACK climb, 3-consec/25%-window drop, 16..64 cooldown) under ASan/UBSan.");
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix="mtk-awdl-rate-") as tmp:
    cpp = Path(tmp) / "test-awdl-rate.cpp"
    exe = Path(tmp) / "test-awdl-rate"
    cpp.write_text("\n".join([harness, fn_rate_val, fn_rate_fb, descriptor, tests]))
    subprocess.run(
        ["clang++", "-std=c++14", "-fsanitize=address,undefined", "-g", "-I", str(root / "include"), "-I", str(root / "SimpleMtkWlan/hal_mwx"), str(cpp), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)
