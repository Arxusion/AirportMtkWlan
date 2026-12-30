//
//  MtkMwx.cpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/5/5.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

/*	$OpenBSD: if_mwx.c,v 1.9 2026/05/09 12:13:15 claudio Exp $ */
/*
 * Copyright (c) 2022 Claudio Jeker <claudio@openbsd.org>
 * Copyright (c) 2021 MediaTek Inc.
 * Copyright (c) 2021 Lorenzo Bianconi <lorenzo.bianconi83@gmail.com>
 * Copyright (c) 2017 Stefan Sperling <stsp@openbsd.org>
 * Copyright (c) 2016 Felix Fietkau <nbd@nbd.name>
 * Copyright (c) 2007-2010 Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <HAL/MtkPerf.hpp>
#include "MtkMwx.hpp"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMapper.h>
#include <HAL/MtkNvramHelper.hpp>

char nmx_wifi_band;	/* NVRAM nullmoth-wifi-band, read at preinit: '5', '2' or 0 (prefer 5 GHz) */

/* Prefer-5 GHz scans 5 GHz first; only suppress 2.4 GHz twins in strict 5 GHz mode ('5'). */
bool
nmx_hide_24ghz_twin(struct ieee80211com *ic, const struct ieee80211_node *node)
{
	struct ieee80211_node *o;

	if (nmx_wifi_band != '5' || node->ni_esslen == 0 ||
	    node->ni_chan == NULL || node->ni_chan == IEEE80211_CHAN_ANYC || !IEEE80211_IS_CHAN_2GHZ(node->ni_chan))
		return false;
	RB_FOREACH(o, ieee80211_tree, &ic->ic_tree) {
		if (o == node || o->ni_chan == NULL || o->ni_chan == IEEE80211_CHAN_ANYC ||
		    !IEEE80211_IS_CHAN_5GHZ(o->ni_chan) || o->ni_esslen != node->ni_esslen ||
		    memcmp(o->ni_essid, node->ni_essid, node->ni_esslen) != 0)
			continue;
		if (o->ni_rssi + 15 >= node->ni_rssi)
			return true;
	}
	return false;
}
#ifdef AIRPORT_WCL
#include "WCL/WCL.hpp"
#if defined(MTK_AWDL_HAL)
#include <HAL/CountryLocale.hpp>
#include <HAL/MtkAwdlDiagnostics.hpp>
#include <HAL/MtkAwdlAnnouncement.hpp>
#include <HAL/Awdl/AWDLChannels.hpp>
#include "MtkMwxOffchannel.hpp"
using MwxOffchannel::Phase;
static void mwx_offchan_cancel(struct mwx_softc *);
void mtkAwdlChannelChanged(IOEthernetController *);
void mtkAwdlObserveAction(IOEthernetController *, mbuf_t, uint32_t, int32_t);
void mtkAwdlObserveData(IOEthernetController *, mbuf_t, uint32_t, bool = false, uint64_t = 0);
void mtkAwdlFlushRx(IOEthernetController *);
void mtkAwdlTxCompleted(IOEthernetController *);
#endif
#endif

#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/bitfield.h>
#include <sys/kpi_mbuf.h>
#include <sys/_if_ether.h>
#include <sys/_if_media.h>
#include <sys/_malloc.h>
#include <sys/_mbuf.h>
#include <sys/_task.h>
#include <net/ethernet.h>
#include <net80211/ieee80211_proto.h>
#include <net80211/ieee80211_radiotap.h>
#include <net80211/ieee80211_sae.h>
#include <FwData.h>

#include "if_mwxreg.h"

#if defined(MTK_AWDL_HAL)
#include "MtkMwxAwdlPeer.hpp"
#endif

OSDefineMetaClassAndStructors(MtkMwx, MtkHalService)

#ifndef NBPFILTER
#define NBPFILTER 0
#endif

#define PCI_VENDOR_MEDIATEK            0x14c3
#define PCI_PRODUCT_MEDIATEK_MT7921    0x7961
#define PCI_PRODUCT_MEDIATEK_MT7921K   0x0608
#define PCI_PRODUCT_MEDIATEK_MT7922    0x7922
#define PCI_PRODUCT_MEDIATEK_MT7922K   0x0616
#define PCI_PRODUCT_MEDIATEK_MT7920    0x7920	/* MT7921 family, own firmware (Linux mt7921 'introduce mt7920 PCIe support') */

/*
 * RX rate histogram from the P-RXV (RXD group 3) of unicast frames, to see
 * which rates the AP actually uses. Field layout from Linux mt76_connac2_mac.h.
 */
#define MWX_PRXV_TX_RATE(v)	((v) & 0x7f)
#define MWX_PRXV_NSTS(v)	(((v) >> 7) & 0x7)
#define MWX_PRXV_LDPC(v)	(((v) >> 11) & 0x1)
#define MWX_PRXV_FRAME_MODE(v)	(((v) >> 12) & 0x7)
#define MWX_PRXV_SGI(v)		(((v) >> 15) & 0x3)
#define MWX_PRXV_STBC(v)	(((v) >> 22) & 0x3)
#define MWX_PRXV_TX_MODE(v)	(((v) >> 24) & 0xf)
static uint32_t mwx_rxr_mode[16], mwx_rxr_bw[4], mwx_rxr_nss[4], mwx_rxr_mcs[16];
static uint32_t mwx_rxr_sgi, mwx_rxr_stbc, mwx_rxr_ldpc, mwx_rxr_total;
/* Last unicast RX rate: the firmware does TX rate control and reports none. */
static int mwx_rxr_last_mcs = -1;
static uint32_t mwx_rxr_last_kbps;

/* HT/VHT 1SS long GI data rates in 100 kbit/s, by bandwidth (20/40/80/160) and MCS 0-9. */
static const uint16_t mwx_vht_rate[4][10] = {
	{ 65, 130, 195, 260, 390, 520, 585, 650, 780, 867 },
	{ 135, 270, 405, 540, 810, 1080, 1215, 1350, 1620, 1800 },
	{ 293, 585, 878, 1170, 1755, 2340, 2633, 2925, 3510, 3900 },
	{ 585, 1170, 1755, 2340, 3510, 4680, 5265, 5850, 7020, 7800 },
};

/* HE (802.11ax) 1SS 0.8us GI data rates in 100 kbit/s, by bandwidth (20/40/80/160) and MCS 0-11. */
static const uint16_t mwx_he_rate[4][12] = {
	{ 86, 172, 258, 344, 516, 688, 774, 860, 1032, 1147, 1290, 1434 },
	{ 172, 344, 516, 688, 1032, 1376, 1549, 1721, 2065, 2294, 2581, 2868 },
	{ 360, 721, 1081, 1441, 2162, 2882, 3243, 3603, 4324, 4804, 5404, 6005 },
	{ 721, 1441, 2162, 2882, 4324, 5765, 6485, 7206, 8647, 9608, 10809, 12010 },
};

static void
mwx_rx_rate_account(uint32_t v0)
{
	uint32_t mode = MWX_PRXV_TX_MODE(v0), idx = MWX_PRXV_TX_RATE(v0);
	uint32_t nss = MWX_PRXV_NSTS(v0) + 1;
	uint32_t bw = MWX_PRXV_FRAME_MODE(v0) & 3;

	mwx_rxr_total++;
	mwx_rxr_mode[mode & 0xf]++;
	mwx_rxr_bw[bw]++;
	if (mode == 2 || mode == 3) {		/* HT: idx = MCS 0-15 */
		nss = (idx >> 3) + 1;
		idx &= 7;
	}
	mwx_rxr_nss[(nss - 1) & 3]++;
	mwx_rxr_mcs[idx & 0xf]++;
	if (MWX_PRXV_SGI(v0))
		mwx_rxr_sgi++;
	if (MWX_PRXV_STBC(v0))
		mwx_rxr_stbc++;
	if (MWX_PRXV_LDPC(v0))
		mwx_rxr_ldpc++;

	if (mode >= MT_PHY_TYPE_HE_SU && mode <= MT_PHY_TYPE_HE_MU && (idx & 0xf) <= 11) {
		uint32_t he_mcs = idx & 0xf;
		uint32_t kbps = mwx_he_rate[bw][he_mcs] * 100 * nss;
		mwx_rxr_last_kbps = kbps;
		mwx_rxr_last_mcs = (int)he_mcs;
	} else if (mode >= 2 && mode <= 4 && idx <= 9) {
		uint32_t kbps = mwx_vht_rate[bw][idx] * 100 * nss;
		if (MWX_PRXV_SGI(v0))
			kbps = kbps * 10 / 9;
		mwx_rxr_last_kbps = kbps;
		mwx_rxr_last_mcs = mode == 4 ? (int)idx : (int)(idx + 8 * (nss - 1));
	}
}

extern uint32_t ieee80211_bar_rx_count;

/* RX decrypt path counters, reported by MtkMwx::debugPoll(). */
static uint32_t mwx_rx_hwdec_cnt, mwx_rx_swdec_cnt;
static uint32_t mwx_rx_ctl_cnt, mwx_rx_bar_cnt;	/* control frames reaching the driver */

/* RX drop reason counters, reported by MtkMwx::debugPoll(). */
#define MWX_RX_DROP_REASONS	12
static const char *mwx_rx_drop_name[MWX_RX_DROP_REASONS];
static uint32_t mwx_rx_drop_cnt[MWX_RX_DROP_REASONS];

static void
mwx_rx_drop_count(const char *reason)
{
	int i;

	for (i = 0; i < MWX_RX_DROP_REASONS; i++) {
		if (mwx_rx_drop_name[i] == NULL)
			mwx_rx_drop_name[i] = reason;
		if (mwx_rx_drop_name[i] == reason) {
			mwx_rx_drop_cnt[i]++;
			return;
		}
	}
}

/* Route every HAL printf through the persistent debug log. */
#undef printf
#define printf(x...) mtk_dbg_log(x)

/*
 * mwx_mcu_alloc_msg() reserves room for the MCU TXD in front of the payload.
 * Keep payload + TXD within one 4K cluster: a 4096-byte chunk needs a 16K
 * jumbo cluster, which is often unavailable during early boot (ENOMEM).
 */
#define MWX_FW_CHUNK_SIZE	(2048 - sizeof(struct mwx_mcu_txd))

#define MWX_LOG(x...) printf("SimpleMtkWlan-mwx: " x)
#define MWX_DEV_LOG(sc, fmt, args...) \
	printf("SimpleMtkWlan-mwx: %s: " fmt, DEVNAME(sc), ##args)

#define ifnet _ifnet
#define mbuf __mbuf

#undef KASSERT
#define KASSERT(exp, ...) do { if (!(exp)) panic("mwx assertion failed: %s", #exp); } while (0)
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef ISSET
#define ISSET(t, f) (((t) & (f)) != 0)
#endif
#ifndef IEEE80211_CHAN_40MHZ
#define IEEE80211_CHAN_40MHZ IEEE80211_CHAN_HT40
#endif
#ifndef IEEE80211_CHAN_6GHZ
#define IEEE80211_CHAN_6GHZ 0
#endif
#ifndef IEEE80211_IS_CHAN_6GHZ
#define IEEE80211_IS_CHAN_6GHZ(_c) false
#endif

#ifndef M_DEVBUF
#define M_DEVBUF 0
#endif
#ifndef M_NOWAIT
#define M_NOWAIT 0
#endif
#ifndef M_WAITOK
#define M_WAITOK 0
#endif
#ifndef M_ZERO
#define M_ZERO 0
#endif

static MtkMwx *gMwxHal;

static inline void *
mallocarray(size_t n, size_t size, int type, int flags)
{
	if (size != 0 && n > SIZE_MAX / size)
		return NULL;
	return malloc(n * size, type, flags);
}

static inline void
mwx_free_mem(void *addr)
{
	free(addr);
}

#define free(addr, type, size) mwx_free_mem(addr)

static inline int
loadfirmware(const char *name, u_char **buf, size_t *len)
{
	MWX_LOG("firmware lookup start name=%s\n", name);
	OSData *data = getFWDescByName(name);
	if (data == NULL) {
		MWX_LOG("firmware lookup failed name=%s error=%d\n", name, ENOENT);
		return ENOENT;
	}
	*len = data->getLength();
	*buf = (u_char *)malloc(*len, M_DEVBUF, M_WAITOK);
	if (*buf == NULL) {
		data->release();
		MWX_LOG("firmware copy allocation failed name=%s size=%zu error=%d\n",
		    name, *len, ENOMEM);
		return ENOMEM;
	}
	memcpy(*buf, data->getBytesNoCopy(), *len);
	data->release();
	MWX_LOG("firmware lookup ok name=%s size=%zu\n", name, *len);
	return 0;
}

static inline int
tsleep_nsec(void *ident, int priority, const char *wmesg, uint64_t timo)
{
	if (gMwxHal == NULL)
		return EWOULDBLOCK;
	return gMwxHal->mwxSleepNsec(ident, priority, wmesg, timo);
}

static inline void
config_mountroot(struct device *self, void (*fn)(struct device *))
{
	fn(self);
}

static inline void delay(int usec) {
    if (usec <= 0) return;
    if (usec < 1000) IODelay(usec);
    else IOSleep((usec + 999) / 1000);
}

static inline struct mbuf *
m_pullup(struct mbuf *m, size_t len)
{
	struct mbuf *n = NULL;
	size_t pktlen;
	u_int32_t chunks = 1;
	static uint32_t pullup_rebuild_log_count;

	if (m == NULL)
		return NULL;
	if (mbuf_len(m) >= len)
		return m;

	pktlen = mbuf_pkthdr_len(m);
	if (len > pktlen) {
		m_freem(m);
		return NULL;
	}

	if (pullup_rebuild_log_count < 32) {
		MWX_LOG("m_pullup rebuild len=%zu first_len=%zu pktlen=%zu\n",
		    len, mbuf_len(m), pktlen);
		pullup_rebuild_log_count++;
	}
	if (mbuf_allocpacket(M_DONTWAIT, pktlen, &chunks, &n) != 0) {
		m_freem(m);
		return NULL;
	}
	mbuf_setlen(n, pktlen);
	mbuf_pkthdr_setlen(n, pktlen);
	if (mbuf_copydata(m, 0, pktlen, mtod(n, void *)) != 0) {
		m_freem(n);
		m_freem(m);
		return NULL;
	}
	m_freem(m);
	return n;
}

static inline void
m_adj(struct mbuf *m, int len)
{
	mbuf_adj(m, len);
}

static inline struct mbuf *
m_prepend(struct mbuf *m, size_t len, int how)
{
	return mbuf_prepend(&m, len, how) == 0 ? m : NULL;
}

static inline size_t
m_leadingspace(struct mbuf *m)
{
	return mbuf_leadingspace(m);
}

static inline size_t
m_trailingspace(struct mbuf *m)
{
	return mbuf_trailingspace(m);
}

static inline struct mbuf *
m_gethdr(int how, int type)
{
	struct mbuf *m = NULL;
	mbuf_gethdr(how, type, &m);
	return m;
}

static inline struct mbuf *
MCLGETL(struct mbuf *m, int how, size_t len)
{
	u_int32_t chunks = 1;
	if (m == NULL) {
		if (mbuf_allocpacket(how, len, &chunks, &m) != 0)
			return NULL;
	} else if (mbuf_getcluster(how, mbuf_type(m), len, &m) != 0) {
		return NULL;
	}
	return m;
}

static const struct pci_matchid mwx_devices[] = {
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7921 },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7921K },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7922 },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7922K },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7920 },
};

/* Keep the OpenBSD DPRINTF path available, but do not enable it by default.
 * The PCIe interrupt and MCU paths can otherwise flood the kernel log. */
/* #define MWX_DEBUG	1 */

#define	MT7921_ROM_PATCH	"mwx-mt7961_patch_mcu_1_2_hdr"
#define	MT7921_FIRMWARE_WM	"mwx-mt7961_ram_code_1"
#define	MT7922_ROM_PATCH	"mwx-mt7922_patch_mcu_1_1_hdr"
#define	MT7922_FIRMWARE_WM	"mwx-mt7922_ram_code_1"
/* MT7920: same MT7961 silicon family, "1a" firmware (linux-firmware WIFI_*_MT7961_1a*) */
#define	MT7920_ROM_PATCH	"mwx-mt7961_patch_mcu_1a_2_hdr"
#define	MT7920_FIRMWARE_WM	"mwx-mt7961_ram_code_1a"

#if NBPFILTER > 0
struct mwx_rx_radiotap_header {
	struct ieee80211_radiotap_header	wr_ihdr;
	uint64_t				wr_tsft;
	uint8_t					wr_flags;
	uint8_t					wr_rate;
	uint16_t				wr_chan_freq;
	uint16_t				wr_chan_flags;
	int8_t					wr_dbm_antsignal;
	int8_t					wr_dbm_antnoise;
} __packed;

#define	MWX_RX_RADIOTAP_PRESENT				\
	((1 << IEEE80211_RADIOTAP_TSFT) |		\
	(1 << IEEE80211_RADIOTAP_FLAGS) |		\
	(1 << IEEE80211_RADIOTAP_RATE) |		\
	(1 << IEEE80211_RADIOTAP_CHANNEL) |		\
	(1 << IEEE80211_RADIOTAP_DBM_ANTSIGNAL) |	\
	(1 << IEEE80211_RADIOTAP_DBM_ANTNOISE))

struct mwx_tx_radiotap_header {
	struct ieee80211_radiotap_header	wt_ihdr;
	uint8_t					wt_flags;
	uint8_t					wt_rate;
	uint16_t				wt_chan_freq;
	uint16_t				wt_chan_flags;
} __packed;

#define	MWX_TX_RADIOTAP_PRESENT			\
	((1 << IEEE80211_RADIOTAP_FLAGS) |	\
	(1 << IEEE80211_RADIOTAP_RATE) |	\
	(1 << IEEE80211_RADIOTAP_CHANNEL))

#endif

enum class MwxAwdlTx : uint8_t { None, Sync, Service, VerifiedService, Data, GroupData, BaAction, BaRequest, LlwAction, UnicastMI };

struct mwx_txwi {
	struct mt76_txwi		*mt_desc;
	struct mbuf			*mt_mbuf;
	bus_dmamap_t			mt_map;
	LIST_ENTRY(mwx_txwi)		mt_entry;
	u_int32_t			mt_addr;
	u_int				mt_idx;
	int				mt_busy;
#if defined(MTK_AWDL_HAL)
	MwxAwdlTx			mt_awdl;
	uint32_t			mt_awdl_epoch;
	uint32_t			mt_awdl_visit;
	bool				mt_awdl_peer;
	bool				mt_awdl_aggregate, mt_llw7;
	uint8_t				mt_awdl_away;
	uint64_t			mt_awdl_queue_time;
#endif
};

struct mwx_txwi_desc {
	struct mt76_txwi		*mt_desc;
	struct mwx_txwi			*mt_data;

	u_int				mt_count;
	u_int				mt_nfree;	/* entries on mt_freelist */
	bus_dmamap_t			mt_map;
	bus_dma_segment_t		mt_seg;
	LIST_HEAD(, mwx_txwi)		mt_freelist;
};

struct mwx_queue_data {
	struct mbuf			*md_mbuf;
	struct mwx_txwi			*md_txwi;
	bus_dmamap_t			md_map;
	/* Raw RX slots: address inside the preallocated block (no mbuf map). */
	bus_addr_t			md_paddr;
	void				*md_va;
};

struct mwx_queue {
	uint32_t			mq_regbase;
	u_int				mq_count;
	u_int				mq_prod;
	u_int				mq_cons;

	struct mwx_desc		*mq_desc;
	struct mwx_queue_data		*mq_data;

	bus_dmamap_t			mq_map;
	bus_dma_segment_t		mq_seg;
	/*
	 * Raw RX rings own one physically contiguous cacheable block instead
	 * of one mbuf per slot: slot i lives at mq_rx_seg[0].ds_addr + i*size.
	 */
	bus_dma_segment_t		*mq_rx_seg;
	int				mq_rx_nsegs;
	bus_size_t			mq_rx_len;
	void				*mq_rx_va;
	int				mq_raw;
	u_int				mq_buf_size;
	/* Frame spanning several slots, carried across drain calls. */
	struct mbuf			*mq_partial, *mq_partial_tail;
	bool				mq_partial_discard;
	int				mq_wakeme;
	unsigned int			mq_cleanup_state; /* 0=idle, 1=running, 2=pending */
};

struct mwx_hw_capa {
	int8_t		has_2ghz;
	int8_t		has_5ghz;
	int8_t		has_6ghz;
	uint8_t		antenna_mask;
	uint8_t		num_streams;
	uint64_t	chip_cap;	/* MT_NIC_CAP_CHIP_CAP; bit3 = WF_RF_PIN_CTRL */
};

struct mwx_node {
	struct ieee80211_node	ni;
	uint16_t		wcid;
	uint16_t		flags;
	uint32_t		key_gen[2][8]; /* [isGroup][k_id & 7] key install/delete epoch */
};
#define	MWX_NODE_FLAG_HAVE_PAIRWISE_KEY		0x1
#define	MWX_NODE_FLAG_HAVE_GROUP_KEY		0x2

struct mwx_vif {
	struct mwx_node		vif_mn;
	uint8_t			idx;
	uint8_t			omac_idx;
	uint8_t			band_idx;
	uint8_t			wmm_idx;
	uint8_t			scan_seq_num;
};

enum mwx_hw_type {
	MWX_HW_MT7921,
	MWX_HW_MT7922,
};

/* Keep management retries local to one interface and one exchange. In
 * particular SAE changes transaction number within S_AUTH and 802.11r uses
 * Reassociation, not Association, even when it must retransmit. */
struct mwx_mgmt_retry {
	enum Action { Wait, Send, Exhausted };
	uint32_t generation;
	uint8_t peer[6], type, seq, attempts;
	uint16_t group;
	bool active;

	Action next(const struct ieee80211com *ic, uint32_t gen)
	{
		const auto *ni = ic->ic_bss;
		uint8_t subtype = IEEE80211_FC0_SUBTYPE_AUTH, transaction = 1;
		uint16_t saeGroup = 0;
		if (!ni || ic->ic_opmode != IEEE80211_M_STA || !ic->ic_mgt_timer ||
		    ic->ic_auth_comeback_pending ||
		    (ic->ic_state == IEEE80211_S_ASSOC && ic->ic_assoc_wait.holdRetries()) ||
		    (ic->ic_state != IEEE80211_S_AUTH && ic->ic_state != IEEE80211_S_ASSOC)) {
			active = false;
			return Wait;
		}
		if (ic->ic_state == IEEE80211_S_ASSOC) {
			subtype = ic->ic_ft.phase == FT_REASSOCIATING ?
			    IEEE80211_FC0_SUBTYPE_REASSOC_REQ : IEEE80211_FC0_SUBTYPE_ASSOC_REQ;
			transaction = 0;
		} else if (ic->ic_ft.phase != FT_AUTHENTICATING &&
		    ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
			const auto *sae = ni->ni_sae;
			if (!sae || (sae->state != SAE_STATE_COMMITTED && sae->state != SAE_STATE_CONFIRMED)) {
				active = false;
				return Wait;
			}
			saeGroup = sae->group;
			transaction = sae->state == SAE_STATE_CONFIRMED ? 2 : 1;
		}
		if (!active || generation != gen || type != subtype || seq != transaction ||
		    group != saeGroup || memcmp(peer, ni->ni_bssid, sizeof(peer))) {
			generation = gen;
			type = subtype;
			seq = transaction;
			group = saeGroup;
			memcpy(peer, ni->ni_bssid, sizeof(peer));
			attempts = 0;
			active = true;
			return Wait;
		}
		if (attempts == 3) {
			active = false;
			return Exhausted;
		}
		++attempts;
		return Send;
	}
};

struct mwx_setkey_task_arg {
	struct ieee80211_node	*ni;
	struct ieee80211_key	 k;
	uint32_t		 assoc_gen;
	uint32_t		 key_gen;
	bool			 valid;
};

struct mwx_softc {
	struct device		sc_dev;
	struct ieee80211com	sc_ic;

	enum mwx_hw_type	sc_hwtype;
	bool			sc_is_mt7920;	/* MT7921 code paths, MT7920 firmware */

	struct mwx_queue	sc_txq;
	struct mwx_queue	sc_txmcuq;
	struct mwx_queue	sc_txfwdlq;

	struct mwx_queue	sc_rxq;
	struct mwx_queue	sc_rxmcuq;
	struct mwx_queue	sc_rxfwdlq;

	struct mwx_txwi_desc	sc_txwi;
#if defined(MTK_AWDL_HAL)
	MtkAwdl::AnnouncementCompletions sc_awdl_completions;
	uint8_t sc_awdl_tx_channel;
	uint8_t sc_awdl_assoc_channel;
	uint8_t sc_awdl_standalone_chan;
	uint32_t sc_awdl_channel_epoch;
	uint8_t sc_awdl_mac[ETHER_ADDR_LEN];
	bool sc_awdl_dev_active;
	bool sc_awdl_want_dev;
	MwxAwdlPeer::Slot sc_awdl_peer;
	MtkAwdl::RxReorder<MtkAwdl::ReorderEntry<mbuf_t>> sc_awdl_reorder[MwxAwdlPeer::rxBaTids];
	struct {
		mbuf_t head, tail;
		uint8_t ta[ETHER_ADDR_LEN];
		uint8_t channel, qosCtrl;
		uint16_t sn;
		uint64_t rxTimeUS;
		bool active;
	} sc_awdl_amsdu[MwxAwdlPeer::rxBaTids];
	MwxAwdlPeer::ChannelWidth sc_awdl_width, sc_awdl_radio_width;
	uint8_t sc_awdl_radio_primary;
	uint8_t sc_awdl_max_bw;
	struct task sc_awdl_peer_task;
	struct task sc_awdl_ba_task, sc_offchan_task;
	MwxOffchannel::State sc_offchan;
	bool sc_offchan_initialized, sc_offchan_bgscan, sc_offchan_stop, sc_offchan_restart, sc_offchan_suspend;
	bool sc_offchan_tag_pm, sc_offchan_ack, sc_offchan_pm_done;
	unsigned sc_offchan_pm_index;
	uint32_t sc_offchan_filter_bits, sc_offchan_published_rx, sc_offchan_published_tx;
	uint64_t sc_offchan_published_us;
	uint16_t sc_offchan_late_mask;
	uint64_t sc_offchan_late_until[16];
	bool sc_awdl_ba_enabled;
	bool sc_awdl_rx_ba_enabled, sc_awdl_offchan_rx_ba, sc_awdl_fixed_ba, sc_awdl_tx_amsdu;
	MwxAwdlPeer::WtblProfile sc_awdl_wtbl_profile;
	MwxAwdlPeer::StationConfig sc_awdl_station_config;
	MwxAwdlPeer::HeLink sc_awdl_he;
	struct {
		MtkAwdl::BaRequest request;
		uint8_t mac[ETHER_ADDR_LEN];
		uint8_t channel;
		bool valid;
	} sc_awdl_pending_rx_ba;
	struct {
		uint32_t total, chanMismatch, fragOrShort, peerFiltered, parseFail, noSync;
		uint32_t tlv17Seen, tlv17BadIe, heFound;
		uint16_t psfScore, mifScore, tlv17Score, tlv7Score, tlv12Score, tlv18Score;
		char psf[192];
		char mif[192];
		char tlv17[224];
		char ext35[160];
		char tlv7[64];
		char tlv12[160];
		char tlv18[160];
	} sc_awdl_he_diag;
	uint32_t sc_awdl_last_pkt_rxv0, sc_awdl_peer_rxv0, sc_awdl_peer_rxv_samples;
	uint32_t sc_awdl_peer_rxv_mode[4], sc_awdl_peer_rxv_bw[4], sc_awdl_peer_rxv_nss[4];
	bool sc_awdl_in_rx_batch, sc_awdl_rx_batch_dirty;
	uint32_t sc_awdl_tune_gen;
	uint32_t sc_awdl_wtbl_diag_gen;
	uint32_t sc_awdl_peer_wtbl_prera[16];
	bool sc_awdl_peer_wtbl_prera_valid;
	uint32_t sc_awdl_last_infra_txd[8];
	struct {
		uint32_t ok, sendErr, nack, toNoDone, toWaitFree, cFail, cFailMax;
		uint32_t okUsLast, okUsMax;
		uint32_t awdlFailHome, awdlFailAway;
		uint32_t bgRest;
		uint32_t scanCount, lastScanCh, lastScanMs;
		uint64_t scanStartUs;
	} sc_pm_diag;
	bool sc_awdl_last_infra_txd_valid;
	uint32_t sc_awdl_last_peer_txd[8];
	bool sc_awdl_last_peer_txd_valid;
	bool sc_awdl_wtbl_patch_valid;
	uint8_t sc_awdl_wtbl_patch_dw;
	uint32_t sc_awdl_wtbl_patch_old;
	uint32_t sc_awdl_wtbl_patch_new;
	uint32_t sc_awdl_txs_sampling;
	uint8_t sc_awdl_ba_token;
	uint8_t sc_awdl_peer_requested[IEEE80211_ADDR_LEN];
	uint8_t sc_awdl_peer_requested_channel;
	bool sc_awdl_peer_busy;
	bool sc_awdl_peer_quarantined;
	bool sc_awdl_waiting_retry;
	uint32_t sc_awdl_mcu_timeouts;
	uint8_t sc_awdl_late_seq;
	uint64_t sc_awdl_peer_retry_us;
	uint32_t sc_awdl_peer_errors;
	MwxAwdlPeer::Failure sc_awdl_peer_last_failure;
	uint8_t sc_awdl_rate_idx;
	uint8_t sc_awdl_rate_fails;
	uint8_t sc_awdl_rate_consec_fails;
	uint16_t sc_awdl_rate_acks;
	uint16_t sc_awdl_rate_window;
	uint16_t sc_awdl_rate_hold;
#endif

	bus_space_tag_t		sc_st;
	bus_space_handle_t	sc_memh;
	bus_size_t		sc_mems;
	bus_dma_tag_t		sc_dmat;
	pcitag_t		sc_tag;
	pci_chipset_tag_t	sc_pc;
	void			*sc_ih;

	int			(*sc_newstate)(struct ieee80211com *,
				    enum ieee80211_state, int);

	struct taskq		*sc_nswq;
	struct task		sc_newstate_task;
	struct task		sc_bgscan_done_task;
	struct task		sc_setkey_task;
	struct task		sc_scan_task;
	struct task		sc_reset_task;
	struct task		sc_ba_task;
	uint8_t			sc_txba_start;	/* TX BA TIDs to program (bitmask) */
	uint8_t			sc_txba_stop;	/* TX BA TIDs to tear down (bitmask) */
	CTimeout		*sc_reset_to;
	u_int			sc_flags;
#define MWX_FLAG_SCANNING		0x01
#define MWX_FLAG_BGSCAN			0x02
	int			sc_coredump_cnt;
	int8_t			sc_resetting;
	int			sc_stopping;	/* mwx_stop in progress: block/drain sc_nswq */
	int8_t			sc_hard_reset;	/* reload firmware on reset */
	int8_t			sc_fw_restart;	/* full hardware/fw re-download inside mwx_fullreset_task */
	int8_t			sc_tx_amsdu;	/* hardware TX A-MSDU (-mtknoamsdu: off) */
	volatile int8_t		sc_suspended;	/* system sleep: leave the hardware alone */
	volatile int8_t		sc_dma_resetting; /* DMA rings quiesced for reset/rebuild */
	uint32_t		sc_dma_reset_gen; /* Incremented on each MCU TX ring reset */
	uint32_t		sc_fwdl_reset_gen; /* DMA reset_gen bound to active FW region init */
	volatile int8_t		sc_sys_suspended; /* runtime/S3 HIF suspended state */
	uint32_t		sc_syspm_suspends;
	uint32_t		sc_syspm_resumes;
	uint32_t		sc_syspm_failures;
	uint32_t		sc_syspm_last_step;
	uint32_t		sc_syspm_dma_busy;
	uint32_t		sc_syspm_dma_reinit;
	uint32_t		sc_syspm_fw_reloads;
	int			sc_syspm_last_error;
	int			sc_syspm_result;
	volatile int8_t		sc_syspm_want;
	SInt32			sc_syspm_req;
	SInt32			sc_syspm_done;
	struct task		sc_syspm_task;
	struct task		sc_fullreset_task;
	CTimeout		*sc_dma_to;
	uint32_t		sc_knobs;
#define MWX_KNOB_AUTORESET	0x04	/* auto-recover WFDMA stalls, SER & deaf RX */
	uint64_t		sc_fullreset_last_at_us;
	uint32_t		sc_full_resets;
	uint32_t		sc_fullreset_last_reason;
#define MWX_FULLRESET_DMA_DISABLED	1
#define MWX_FULLRESET_SER		2
#define MWX_FULLRESET_DEAF_RX		3
	uint32_t		sc_dma_stalls;
	int			sc_dma_stall_logged;
	uint32_t		sc_ser_events;
	uint32_t		sc_rx_irq_rescues;
	uint32_t		sc_rx_deaf_resets;
	uint32_t		sc_rx_deaf_scans;
	uint32_t		sc_rx_deaf_channels;
	uint32_t		sc_rx_deaf_mdrdy;
	uint32_t		sc_rx_deaf_baseline;
	uint32_t		sc_scan_start_rx;
	uint32_t		sc_mcu_cmd_irqs;
	uint32_t		sc_last_mcu_cmd;
	uint32_t		sc_mcu_timeouts;
	uint32_t		sc_tx_full_cnt;	/* output paused: no TXWI / ring slot */
#if MTK_PERF
	uint64_t		sc_tx_pause_started;
#endif
	int8_t			sc_sta_added;	/* peer STA record exists in fw */
	bool sc_detaching, sc_net_attached;
	int8_t			sc_fw_loaded;

	enum ieee80211_state	sc_ns_state;
	int			sc_ns_arg;

	struct ieee80211_node_switch_bss_arg	*sc_bgscan_arg;
	size_t			sc_bgscan_arg_size;

	struct mwx_setkey_task_arg	sc_setkey_arg[8];
	int			sc_setkey_cur;
	int			sc_setkey_tail;
	uint32_t		sc_assoc_gen;
	struct mwx_mgmt_retry	sc_mgmt_retry;

#if NBPFILTER > 0
	caddr_t			sc_drvbpf;
	union {
		struct mwx_rx_radiotap_header th;
		uint8_t pad[IEEE80211_RADIOTAP_HDRLEN];
	}			sc_rxtapu;
	int			sc_rxtap_len;
	union {
		struct mwx_tx_radiotap_header th;
		uint8_t pad[IEEE80211_RADIOTAP_HDRLEN];
	}			sc_txtapu;
	int			sc_txtap_len;
#define	sc_rxtap	sc_rxtapu.th
#define	sc_txtap	sc_txtapu.th
#endif

	struct mwx_vif		sc_vif;
	uint32_t		sc_wcid_mask;
	uint32_t		sc_intr_mask;

	/* mcu */
	IOLock			*sc_mcu_lock;
	uint32_t		sc_mcu_seq;
	struct {
		struct mbuf	*mcu_m;
		uint32_t	 mcu_cmd;
		uint32_t	 mcu_int;
		int		 mcu_error;
		volatile int	 mcu_done;
		uint8_t		 mcu_state; /* 0=free, 1=sync, 2=async, 3=timedout */
	}			sc_mcu_wait[16];
	uint8_t			sc_scan_seq_num;
	uint32_t		sc_scan_gen;
	uint32_t		sc_scan_done_gen;
#if defined(MTK_AWDL_HAL)
	uint32_t		sc_awdl_diag_frames;
	IOEthernetController *sc_awdl_controller;
#endif
	uint64_t		sc_last_bgscan_ns;
	uint64_t		sc_last_active_traffic_ns;
	uint64_t		sc_last_traffic_pkts;
	uint64_t		sc_last_traffic_check_ns;
	struct task		sc_edca_task;
	CTimeout		*sc_intr_to;
	uint32_t		sc_intr_pending;

	/* phy / hw */
	struct mwx_hw_capa	sc_capa;
	uint8_t			sc_lladdr[ETHER_ADDR_LEN];
	char			sc_alpha2[4]; /* regulatory-domain */

	int16_t			sc_coverage_class;
	uint8_t			sc_slottime;

	/* mac specific */
	uint32_t		sc_rxfilter;

	/* diagnostic counters, all rate-limited at print sites */
	uint32_t		sc_rx_process_events;
	uint32_t		sc_rx_pkt_event;
	uint32_t		sc_rx_pkt_txrx_notify;
	uint32_t		sc_rx_pkt_normal_mcu;
	uint32_t		sc_rx_pkt_normal;
	uint32_t		sc_rx_pkt_unknown;
	uint32_t		sc_rx_fill_fail;
	struct {
		uint32_t hdrTrans, fcs, icv, shortFrame, band;
		uint32_t amsduErr, amsduErrU2m, maxLen, tkip, amsduNoQos, amsduShort, amsduSublen;
	} sc_rx_drops;
	uint32_t sc_rx_published_drops;
	uint32_t		sc_rx_delivered;
	uint8_t			sc_pmf_rx_seen;
	uint32_t		sc_scan_done_count;
	uint32_t		sc_scan_last_ieee80211_nodes;

	/* RX A-MSDU: subframes split by hardware (MDP_DCR0_DAMSDU_EN) reassembly */
#define	MWX_AMSDU_MAX_SUB	16
	struct mbuf		*sc_amsdu_sub[MWX_AMSDU_MAX_SUB];
	uint16_t		 sc_amsdu_len[MWX_AMSDU_MAX_SUB];	/* subframe bytes (14 + payload) */
	int			 sc_amsdu_n;
	u_int			 sc_amsdu_hdrlen;
	uint16_t		 sc_amsdu_seq;
	uint16_t		 sc_amsdu_tid;
	uint8_t			 sc_amsdu_ta[IEEE80211_ADDR_LEN];
	struct ieee80211_rxinfo	 sc_amsdu_rxi;
	CTimeout		*sc_amsdu_to;
	uint64_t		 sc_amsdu_last_ticks;
#if MTK_PERF
	bool			 sc_amsdu_cross_batch;
#endif

};

const uint8_t mwx_channels_2ghz[] = {
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

#define MWX_NUM_2GHZ_CHANNELS   nitems(mwx_channels_2ghz)

const uint8_t mwx_channels_5ghz[] = {
	36, 40, 44, 48, 52, 56, 60, 64,
	100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
	149, 153, 157, 161, 165, 169, 173
};

#define MWX_NUM_5GHZ_CHANNELS   nitems(mwx_channels_5ghz)

const uint8_t mwx_channels_6ghz[] = {
	/* UNII-5 */
	1, 5, 9, 13, 17, 21, 25, 29, 33, 37, 41, 45, 49, 53, 57,
	61, 65, 69, 73, 77, 81, 85, 89, 93,
	/* UNII-6 */
	97, 101, 105, 109, 113, 117,
	/* UNII-7 */
	121, 125, 129, 133, 137, 141, 145, 149, 153, 157, 161, 165, 169,
	173, 177, 181, 185,
	/* UNII-8 */
	189, 193, 197, 201, 205, 209, 213, 217, 221, 225, 229, 233
};

const struct mwx_rate {
	uint16_t	rate;
	uint16_t	hw_value;
} mt76_rates[] = {
	{	2,	(MT_PHY_TYPE_CCK << 8) | 0 },
	{	4,	(MT_PHY_TYPE_CCK << 8) | 1 },
	{	11,	(MT_PHY_TYPE_CCK << 8) | 2 },
	{	22,	(MT_PHY_TYPE_CCK << 8) | 3 },
	{	12,	(MT_PHY_TYPE_OFDM << 8) | 11 },
	{	18,	(MT_PHY_TYPE_OFDM << 8) | 15 },
	{	24,	(MT_PHY_TYPE_OFDM << 8) | 10 },
	{	36,	(MT_PHY_TYPE_OFDM << 8) | 14 },
	{	48,	(MT_PHY_TYPE_OFDM << 8) | 9 },
	{	72,	(MT_PHY_TYPE_OFDM << 8) | 13 },
	{	96,	(MT_PHY_TYPE_OFDM << 8) | 8 },
	{	108,	(MT_PHY_TYPE_OFDM << 8) | 12 },
};


#define MWX_NUM_6GHZ_CHANNELS   nitems(mwx_channels_6ghz)

#define MWX_RATE_HT_SISO_MCS_INV_PLCP 0x20

#define	DEVNAME(s)	((s)->sc_dev.dv_xname)
#define	DEVDEBUG(x)	((x)->sc_ic.ic_if.if_flags & IFF_DEBUG)

#define MWX_RX_DROP_LOG(sc, reason, rv, rxd0, rxd1, rxd2, rxd3, rxd4) do { \
	mwx_rx_drop_count(reason); \
	if ((sc)->sc_rx_fill_fail < 64) { \
		MWX_DEV_LOG((sc), \
		    "rx drop reason=%s rv=%d rxd=%08x/%08x/%08x/%08x/%08x len=%zu\n", \
		    (reason), (rv), (rxd0), (rxd1), (rxd2), (rxd3), \
		    (rxd4), mbuf_len(m)); \
	} \
} while (0)

#ifdef MWX_DEBUG
#define	DPRINTF(x...)		MWX_LOG(x)
#else
#define	DPRINTF(x...)
#endif

#ifdef MWX_PACKET_HEXDUMP
static void
pkt_hex_dump(struct mbuf *m)
{
	int len, rowsize = 16;
	int i, l, linelen;
	uint8_t *data;

	printf("Packet hex dump:\n");
	data = mtod(m, uint8_t *);
	len = mbuf_len(m);

	for (i = 0; i < len; i += linelen) {
		printf("%04x\t", i);
		linelen = len - i;
		if (len - i > rowsize)
			linelen = rowsize;
		for (l = 0; l < linelen; l++)
			printf("%02X ", (uint32_t)data[l]);
		data += linelen;
		printf("\n");
	}
}
#endif

int	mwx_init(struct ifnet *);
int	mwx_init_hw(struct ifnet *);
void	mwx_stop(struct ifnet *);
static void mwx_amsdu_purge(struct mwx_softc *);
static void mwx_amsdu_purge_synced(struct mwx_softc *);
static void mwx_amsdu_timeout(void *);
#if MTK_PERF
static void mwx_tx_pause_end(struct mwx_softc *, bool);
#endif
void	mwx_watchdog(struct ifnet *);
void	mwx_start(struct ifnet *);
int	mwx_ioctl(struct ifnet *, u_long, caddr_t);

struct ieee80211_node *mwx_node_alloc(struct ieee80211com *);
int	mwx_media_change(struct ifnet *);
#if NBPFILTER > 0
void	mwx_radiotap_attach(struct mwx_softc *);
#endif

int	mwx_newstate(struct ieee80211com *, enum ieee80211_state, int);
void	mwx_newstate_task(void *);
int	mwx_scan(struct mwx_softc *);
int	mwx_bgscan(struct ieee80211com *);
void	mwx_bgscan_done(struct ieee80211com *,
	    struct ieee80211_node_switch_bss_arg *, size_t);
void	mwx_bgscan_done_task(void *);
void	mwx_updateedca(struct ieee80211com *);
void	mwx_edca_task(void *);
int	mwx_set_key(struct ieee80211com *, struct ieee80211_node *,
	    struct ieee80211_key *);
void	mwx_delete_key(struct ieee80211com *, struct ieee80211_node *,
	    struct ieee80211_key *);
void	mwx_setkey_task(void *);

int	mwx_tx(struct mwx_softc *, struct mbuf *, struct ieee80211_node *,
	    bool = true, MwxAwdlTx = MwxAwdlTx::None);
int	mwx_send_null_pm(struct mwx_softc *, int);
static int mwx_is_eapol(struct mbuf *, u_int);
void	mwx_pci_disable_aspm(struct mwx_softc *, IOPCIDevice *);
void	mwx_rx(struct mwx_softc *, struct mbuf *, struct mbuf_list *);
int	mwx_count_nodes(struct ieee80211com *);
int	mwx_intr(void *);
void	mwx_intr_timeout(void *);
void	mwx_update_stream_caps(struct mwx_softc *);
int	mwx_preinit(struct mwx_softc *);
void	mwx_attach_hook(struct device *);
bool	mwx_attach(struct device *, struct device *, void *);
int	mwx_activate(struct device *, int);

void	mwx_reset(struct mwx_softc *);
void	mwx_reset_timeo(void *);
void	mwx_reset_task(void *);
void	mwx_fullreset_task(void *);
void	mwx_syspm_task(void *);
void	mwx_dma_timeo(void *);
void	mwx_update_slot(struct ieee80211com *);
static void mwx_scan_reset_rx_deaf(struct mwx_softc *);
static bool mwx_scan_check_rx_deaf(struct mwx_softc *, uint32_t, uint32_t,
	    uint32_t, uint32_t);
static bool mwx_request_fullreset(struct mwx_softc *, const char *, uint32_t);
static uint64_t mwx_now_us(void);
int	mwx_txwi_alloc(struct mwx_softc *, int);
void	mwx_txwi_free(struct mwx_softc *);
struct mwx_txwi	*mwx_txwi_get(struct mwx_softc *);
void	mwx_txwi_put(struct mwx_softc *, struct mwx_txwi *);
int	mwx_txwi_enqueue(struct mwx_softc *, struct mwx_txwi *, struct mbuf *);
int	mwx_queue_alloc(struct mwx_softc *, struct mwx_queue *, int, uint32_t);
void	mwx_queue_free(struct mwx_softc *, struct mwx_queue *);
void	mwx_queue_reset(struct mwx_softc *, struct mwx_queue *);
int	mwx_buf_fill(struct mwx_softc *, struct mwx_queue *,
	    struct mwx_queue_data *,
	    struct mwx_desc *);
int	mwx_queue_fill(struct mwx_softc *, struct mwx_queue *);
int	mwx_dma_alloc(struct mwx_softc *);
int	mwx_dma_reset(struct mwx_softc *, int);
void	mwx_dma_free(struct mwx_softc *);
int	mwx_dma_tx_enqueue(struct mwx_softc *, struct mwx_queue *,
	    struct mbuf *);
int	mwx_dma_txwi_enqueue(struct mwx_softc *, struct mwx_queue *,
	    struct mwx_txwi *, bool = true);
void	mwx_dma_tx_cleanup(struct mwx_softc *, struct mwx_queue *);
void	mwx_dma_tx_done(struct mwx_softc *);
void	mwx_dma_rx_process(struct mwx_softc *, struct mbuf_list *);
void	mwx_dma_rx_dequeue(struct mwx_softc *, struct mwx_queue *,
	    struct mbuf_list *, int, bool *);
bool	mwx_dma_rx_done(struct mwx_softc *, struct mwx_queue *);

struct mbuf	*mwx_mcu_alloc_msg(size_t);
void	mwx_mcu_set_len(struct mbuf *, void *);
int	mwx_mcu_send_mbuf(struct mwx_softc *, uint32_t, struct mbuf *, int *);
int	mwx_mcu_send_msg(struct mwx_softc *, uint32_t, void *, size_t, int *);
int	mwx_mcu_send_wait(struct mwx_softc *, uint32_t, void *, size_t);
int	mwx_mcu_send_mbuf_wait(struct mwx_softc *, uint32_t, struct mbuf *);
void	mwx_mcu_rx_event(struct mwx_softc *, struct mbuf *);
int	mwx_mcu_wait_resp_int(struct mwx_softc *, uint32_t, int, uint32_t *, bool resetOnTimeout = true, unsigned timeoutMs = 0);
int	mwx_mcu_wait_resp_msg(struct mwx_softc *, uint32_t, int,
	    struct mbuf **);

int		mwx_dma_disable(struct mwx_softc *sc, int force);
void		mwx_dma_enable(struct mwx_softc *sc);
int		mwx_pci_flr(struct mwx_softc *, IOPCIDevice *);
static void	mwx_node_chan_width(struct ieee80211_node *, uint8_t *, uint8_t *);
int		mwx_ampdu_rx_start(struct ieee80211com *, struct ieee80211_node *,
		    uint8_t);
void		mwx_ampdu_rx_stop(struct ieee80211com *, struct ieee80211_node *,
		    uint8_t);
int		mwx_ampdu_tx_start(struct ieee80211com *, struct ieee80211_node *,
		    uint8_t);
void		mwx_ampdu_tx_stop(struct ieee80211com *, struct ieee80211_node *,
		    uint8_t);
void		mwx_ba_task(void *);
int		mwx_mcu_fw_pmctrl(struct mwx_softc *);
int		mwx_mcu_drv_pmctrl(struct mwx_softc *);
int		mwx_wfsys_reset(struct mwx_softc *sc);
int		mwx_ensure_drv_own(struct mwx_softc *, const char *);
uint32_t	mwx_reg_addr(struct mwx_softc *, uint32_t);
int		mwx_init_hardware(struct mwx_softc *);
int		mt7921_mcu_init(struct mwx_softc *);
int		mwx_load_firmware(struct mwx_softc *);
int		mwx_mac_wtbl_update(struct mwx_softc *, int);
void		mwx_mac_init_band(struct mwx_softc *sc, uint32_t);
void		mwx_mac_init(struct mwx_softc *);
int		mwx_mcu_patch_sem_ctrl(struct mwx_softc *, int);
int		mwx_mcu_init_download(struct mwx_softc *, uint32_t,
		    uint32_t, uint32_t);
int		mwx_mcu_send_firmware(struct mwx_softc *, int,
		    u_char *, size_t, size_t);
int		mwx_mcu_start_patch(struct mwx_softc *);
int		mwx_mcu_start_firmware(struct mwx_softc *, uint32_t,
		    uint32_t);
int		mt7921_mcu_get_nic_capability(struct mwx_softc *);
int		mt7921_mcu_fw_log_2_host(struct mwx_softc *, uint8_t);
int		mt7921_mcu_set_eeprom(struct mwx_softc *);
int		mt7921_mcu_set_rts_thresh(struct mwx_softc *, uint32_t,
		    uint8_t);
int		mwx_mcu_set_deep_sleep(struct mwx_softc *, int);
void		mt7921_mcu_low_power_event(struct mwx_softc *, struct mbuf *);
void		mt7921_mcu_tx_done_event(struct mwx_softc *, struct mbuf *);
void		mwx_end_scan_task(void *);
void		mt7921_mcu_scan_event(struct mwx_softc *, struct mbuf *);
int		mt7921_mcu_hw_scan(struct mwx_softc *, int);
int		mt7921_mcu_hw_scan_cancel(struct mwx_softc *);
int		mt7921_mcu_set_mac_enable(struct mwx_softc *, int, int);
int		mt7921_mcu_set_channel_domain(struct mwx_softc *);
uint8_t		mt7921_mcu_chan_bw(struct ieee80211_channel *channel);
int		mt7921_mcu_set_chan_info(struct mwx_softc *, int, bool awdl = false, uint8_t visit = 0, uint8_t bw = 0, uint8_t center = 0);
void		mt7921_mcu_build_sku(struct mwx_softc *, int, int8_t *);
int		mt7921_mcu_rate_txpower_band(struct mwx_softc *, int,
		    const uint8_t *, int, int);
int		mt7921_mcu_set_rate_txpower(struct mwx_softc *);
void		mt7921_mac_reset_counters(struct mwx_softc *);
void		mt7921_mac_set_timing(struct mwx_softc *, uint8_t physical = 0);
int		mt7921_mcu_uni_add_dev(struct mwx_softc *, struct mwx_vif *,
		    struct mwx_node *, int);
#if defined(MTK_AWDL_HAL)
static uint32_t	mt7921_mcu_awdl_dev_update(struct mwx_softc *, const uint8_t *, int);
static constexpr uint64_t awdlPeerRetryUS = 5000000;
static bool mwx_awdl_retry_pending(struct mwx_softc *sc)
{
	return sc->sc_awdl_waiting_retry && mwx_now_us() < sc->sc_awdl_peer_retry_us;
}
static uint32_t	mwx_awdl_send_command(struct mwx_softc *, uint32_t, void *, size_t, const char *, bool *rejected = nullptr);
static void	mwx_awdl_peer_task(void *);
static void mwx_offchan_service_awdl_peer(struct mwx_softc *);
static void mwx_offchan_task(void *);
static void mwx_offchan_cancel(struct mwx_softc *);
static bool mwx_offchan_stop_barrier(struct mwx_softc *);
static void mwx_offchan_publish(struct mwx_softc *);
static void mwx_offchan_release_filter(struct mwx_softc *);
static void mwx_awdl_observe_he(struct mwx_softc *, struct mbuf *, uint8_t);
static void mwx_awdl_diag_observe_action(struct mwx_softc *, struct mbuf *, uint8_t);
static void	mwx_awdl_ba_task(void *);
static void	mwx_awdl_ba_error(struct mwx_softc *, uint32_t, bool, bool = false);
static bool	mwx_awdl_ba_rx(struct mwx_softc *, mbuf_t, uint8_t);
static void	mwx_awdl_rx_deliver(struct mwx_softc *, mbuf_t, uint8_t, uint64_t = 0);
static void	mwx_awdl_rx_free_chain(mbuf_t);
static void	mwx_awdl_amsdu_drop_tid(struct mwx_softc *, uint8_t);
static void	mwx_awdl_amsdu_drop_matching(struct mwx_softc *, const uint8_t *, size_t);
static void	mwx_awdl_amsdu_purge(struct mwx_softc *);
static bool	mwx_awdl_amsdu_rx(struct mwx_softc *, mbuf_t, const struct ieee80211_rxinfo *);
static bool	mwx_awdl_rx_ba_bar(struct mwx_softc *, mbuf_t, uint8_t);
static void	mwx_awdl_rx_data(struct mwx_softc *, mbuf_t, uint8_t);
static int	mwx_awdl_ba_send(struct mwx_softc *, struct ieee80211_node *, const uint8_t *, size_t,
    uint8_t visitChannel = 0);
static int	mwx_awdl_peer_shutdown(struct mwx_softc *, bool, bool, uint8_t reason = 0);
static void	mwx_awdl_peer_error(struct mwx_softc *, MwxAwdlPeer::Failure);
#endif
int		mt7921_mcu_set_sniffer(struct mwx_softc *, int);
int		mt7921_mcu_set_beacon_filter(struct mwx_softc *, int);
int		mt7921_mcu_set_bss_pm(struct mwx_softc *, int);
int		mt7921_mcu_set_tx(struct mwx_softc *, struct mwx_vif *);
int		mt7921_mac_fill_rx(struct mwx_softc *, struct mbuf *,
		    struct ieee80211_rxinfo *);
uint32_t	mt7921_mac_tx_rate_val(struct mwx_softc *);
void		mt7921_mac_write_txwi_80211(struct mwx_softc *, struct mbuf *,
		    struct ieee80211_node *, struct mt76_txwi *);
void		mt7921_mac_write_txwi(struct mwx_softc *, struct mbuf *,
		    struct ieee80211_node *, struct mt76_txwi *);
void		mwx_mac_tx_free(struct mwx_softc *, struct mbuf *);
int		mt7921_set_channel(struct mwx_softc *);
int mt7921_mcu_set_associated_bss(struct mwx_softc *, int);
int mt7921_mcu_set_associated_peer(struct mwx_softc *);

uint8_t		 mt7921_get_phy_mode_v2(struct mwx_softc *,
		    struct ieee80211_node *);
struct mbuf	*mwx_alloc_sta_req_tlv(int);
void		*mwx_append_len(struct mbuf *, int);
void		*mwx_append_tlv(struct mbuf *, uint16_t *, int, int);
struct mbuf	*mwx_fill_sta_req_hdr(struct mbuf *, struct mwx_vif *,
		    uint8_t, uint16_t, uint16_t);
void		 mt7921_mcu_add_basic_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *, int, int);
void		 mt7921_mcu_add_sta_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *, int, int);
static void	 mwx_yy_sta_he_tlv(struct mbuf *, uint16_t *, struct ieee80211com *,
		    struct ieee80211_node *);
int		 mt7921_mcu_wtbl_generic_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *);
int		 mt7921_mcu_wtbl_hdr_trans_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *);
int		 mt7921_mcu_wtbl_ht_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *);
int		 mt7921_mac_sta_update(struct mwx_softc *,
		    struct ieee80211_node *, int, int);
void		 mt7921_mcu_add_key_tlv(struct mbuf *, uint16_t *,
		    struct ieee80211_key *, int);
int		 mt7921_mcu_sta_key_update(struct mwx_softc *,
		    struct ieee80211_node *, struct ieee80211_key *, uint32_t, uint32_t);
void		 mt7921_mcu_sta_key_delete(struct mwx_softc *,
			    struct ieee80211_node *, struct ieee80211_key *);

static inline int
mwx_dbm_to_rssi(int dbm)
{
	if (dbm <= -100)
		return 0;
	if (dbm >= 0)
		return 100;
	return dbm + 100;
}

static inline uint32_t
mwx_read(struct mwx_softc *sc, uint32_t reg)
{
	reg = mwx_reg_addr(sc, reg);
	return bus_space_read_4(sc->sc_st, sc->sc_memh, reg);
}

static inline void
mwx_write(struct mwx_softc *sc, uint32_t reg, uint32_t val)
{
	reg = mwx_reg_addr(sc, reg);
	bus_space_write_4(sc->sc_st, sc->sc_memh, reg, val);
}

static inline void
mwx_barrier(struct mwx_softc *sc)
{
	bus_space_barrier(sc->sc_st, sc->sc_memh, 0, sc->sc_mems,
	    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
}

static inline uint32_t
mwx_rmw(struct mwx_softc *sc, uint32_t reg, uint32_t val, uint32_t mask)
{
	reg = mwx_reg_addr(sc, reg);
	val |= bus_space_read_4(sc->sc_st, sc->sc_memh, reg) & ~mask;
	bus_space_write_4(sc->sc_st, sc->sc_memh, reg, val);
	return val;
}

static inline uint32_t
mwx_set(struct mwx_softc *sc, uint32_t reg, uint32_t bits)
{
	return mwx_rmw(sc, reg, bits, 0);
}

static inline uint32_t
mwx_clear(struct mwx_softc *sc, uint32_t reg, uint32_t bits)
{
	return mwx_rmw(sc, reg, 0, bits);
}

static inline uint32_t
mt7921_map_reg_l1(struct mwx_softc *sc, uint32_t reg)
{
	uint32_t offset = MWX_HIF_REG_OFFSET(reg);
	uint32_t base = MWX_HIF_REG_BASE(reg);

	mwx_rmw(sc, MT7921_HIF_REMAP_L1,
	    base << MT7921_HIF_REMAP_L1_SHIFT, MT7921_HIF_REMAP_L1_MASK);
	mwx_barrier(sc);

	return MT7921_HIF_REMAP_BASE_L1 + offset;
}

/*
 * Poll for timeout milliseconds or until register reg read the value val
 * after applying the mask to the value read. Returns 0 on success ETIMEDOUT
 * on failure.
 */
int
mwx_poll(struct mwx_softc *sc, uint32_t reg, uint32_t val, uint32_t mask,
    int timeout)
{
	uint32_t cur;

	reg = mwx_reg_addr(sc, reg);
	timeout *= 100;
	do {
		cur = bus_space_read_4(sc->sc_st, sc->sc_memh, reg) & mask;
		if (cur == val)
			return 0;
		delay(10);
	} while (timeout-- > 0);

	DPRINTF("%s: poll timeout reg %x val %x mask %x cur %x\n",
	    DEVNAME(sc), reg, val, mask, cur);
	return ETIMEDOUT;
}

/*
 * ifp specific functions
 */
int
mwx_init(struct ifnet *ifp)
{
#ifdef AIRPORT_WCL
	/*
	 * The native Wi-Fi interface (AirportMtkWlan) reports the adapter to
	 * macOS as resetting, then available or gone, from these events.
	 */
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	int rv;

#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan_stop) { sc->sc_offchan_restart = true; return 0; }
#endif
	if (ic->ic_event_handler)
		ic->ic_event_handler(ic, IEEE80211_EVT_DRIVER_RESET_BEGIN, NULL);
	rv = mwx_init_hw(ifp);
	if (rv != 0)
		ic->ic_wcl_mac_reconfig = false;
	if (ic->ic_event_handler)
		ic->ic_event_handler(ic, rv ? IEEE80211_EVT_DRIVER_STOPPED :
		    IEEE80211_EVT_DRIVER_READY, NULL);
	return rv;
#else
	return mwx_init_hw(ifp);
#endif
}

/*
 * MT7921 WiFi/BT shared RF front-end pin control (antenna switch).
 *
 * Linux mt7921_mcu_wf_rf_pin_ctrl() (mt7921/mcu.c): MCU_EXT_CMD 0xbd with
 * payload {action, value}. WF_RF_PIN_INIT (0) programs the pin mux that routes
 * the shared 2.4GHz antenna between WiFi and BT. Without it the BT LNA/antenna
 * path stays disconnected and the BT radio is receive-deaf: it can advertise
 * (TX) but never hears nearby devices (RX), so pairing fails. Linux gates the
 * call on MT792x_CHIP_CAP_WF_RF_PIN_CTRL_EVT_EN; we send it best-effort and
 * log the result.
 */
static int
mwx_mcu_wf_rf_pin_ctrl(struct mwx_softc *sc, uint8_t action)
{
	struct {
		uint8_t action;
		uint8_t value;
	} req = { .action = action, .value = 0 };
	int seq = 0;

	return mwx_mcu_send_msg(sc, MCU_EXT_CMD_WF_RF_PIN_CTRL, &req,
	    sizeof(req), &seq);
}

int
mwx_init_hw(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	struct mwx_node *mn;
	const uint8_t *lladdr = ((struct arpcom *)ifp)->ac_enaddr;
	bool reloaded;
	int rv;

	if (sc->sc_hard_reset)
		sc->sc_fw_loaded = 0;

	reloaded = !sc->sc_fw_loaded;
 retry_init:
	if (!sc->sc_fw_loaded) {
		rv = mwx_preinit(sc);
		if (rv) {
			MWX_DEV_LOG(sc, "init preinit failed error=%d\n", rv);
			return rv;
		}
	}

	/*
	 * Use the address the upper layers set (macOS's private Wi-Fi address
	 * per network), like iwx_preinit(): net80211 sends with ic_myaddr and
	 * the firmware's vif (registered below) filters on it. Otherwise DHCP
	 * runs on the private address while the AP knows us by the factory one.
	 */
	if (!IEEE80211_ADDR_EQ(lladdr, etheranyaddr) &&
	    !IEEE80211_ADDR_EQ(lladdr, ic->ic_myaddr)) {
		IEEE80211_ADDR_COPY(ic->ic_myaddr, lladdr);
		MWX_DEV_LOG(sc, "init mac address now %s\n",
		    ether_sprintf(ic->ic_myaddr));
	}

	MWX_DEV_LOG(sc, "init start opmode=%d flags=0x%x ic_state=%d\n",
	    ic->ic_opmode, ifp->if_flags, ic->ic_state);
	rv = mwx_mcu_set_deep_sleep(sc, 0);
	if (rv)
		MWX_DEV_LOG(sc, "init disable deep sleep returned %d\n", rv);
	else
		MWX_DEV_LOG(sc, "init deep sleep disabled\n");

	rv = mt7921_mcu_set_mac_enable(sc, 0, 1);
	if (rv) {
		MWX_DEV_LOG(sc, "init mac enable failed error=%d\n", rv);
		goto warm_fail;
	}
	MWX_DEV_LOG(sc, "init mac enable ok\n");

	rv = mt7921_mcu_set_channel_domain(sc);
	if (rv) {
		MWX_DEV_LOG(sc, "init channel domain failed error=%d\n", rv);
		goto warm_fail;
	}
	MWX_DEV_LOG(sc, "init channel domain ok\n");

#if 0
	/* XXX no channel available yet */
	rv = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH);
	if (rv)
		goto warm_fail;
#endif

	rv = mt7921_mcu_set_rate_txpower(sc);
	if (rv) {
		MWX_DEV_LOG(sc, "init rate txpower failed error=%d\n", rv);
		goto warm_fail;
	}
	MWX_DEV_LOG(sc, "init rate txpower ok\n");

	/*
	 * Route the shared 2.4GHz antenna to BT via WF_RF_PIN_CTRL (MCU 0xbd),
	 * mirroring Linux __mt7921_start(). Gated on chip_cap bit3
	 * (MT792x_CHIP_CAP_WF_RF_PIN_CTRL_EVT_EN): sending it on a chip that does
	 * not advertise the capability wedges the BT controller (State Off, HCI
	 * Revision 0000, SRS_7923). The INIT action is fire-and-forget in Linux,
	 * matching mwx_mcu_send_msg().
	 */
	if (sc->sc_capa.chip_cap & 0x8) {
		int pinRv = mwx_mcu_wf_rf_pin_ctrl(sc, 0 /* WF_RF_PIN_INIT */);
		MWX_DEV_LOG(sc,
		    "WF_RF_PIN_CTRL INIT sent chip_cap=0x%016llx rv=%d\n",
		    (unsigned long long)sc->sc_capa.chip_cap, pinRv);
	} else {
		MWX_DEV_LOG(sc,
		    "WF_RF_PIN_CTRL skipped (chip_cap bit3 unset, 0x%016llx)\n",
		    (unsigned long long)sc->sc_capa.chip_cap);
	}

	mt7921_mac_reset_counters(sc);
	MWX_DEV_LOG(sc, "init counters reset\n");

	mn = &sc->sc_vif.vif_mn;
	MWX_DEV_LOG(sc, "init vif node=%p wcid=%u\n", mn,
	    mn != NULL ? mn->wcid : 0);

	mwx_mac_wtbl_update(sc, mn->wcid);
	MWX_DEV_LOG(sc, "init wtbl updated wcid=%u\n", mn->wcid);

	rv = mt7921_mcu_uni_add_dev(sc, &sc->sc_vif, mn, 1);
	if (rv) {
		MWX_DEV_LOG(sc, "init add dev failed error=%d\n", rv);
		goto warm_fail;
	}
	MWX_DEV_LOG(sc, "init add dev ok\n");
#if defined(MTK_AWDL_HAL)
	sc->sc_awdl_dev_active = false;
	sc->sc_awdl_peer_quarantined = false;
	sc->sc_awdl_peer = {};
	sc->sc_awdl_pending_rx_ba = {};
	sc->sc_awdl_peer_requested_channel = 0;
	sc->sc_offchan_filter_bits = 0;
	if (!sc->sc_offchan_initialized) {
		int enable = 1, twoGHz = 0, normalSwitch = 1, dwell = 60, home = 250;
		PE_parse_boot_argn("amtk_awdl_offchan", &enable, sizeof(enable));
		PE_parse_boot_argn("amtk_awdl_offchan_2g", &twoGHz, sizeof(twoGHz));
		PE_parse_boot_argn("amtk_awdl_offchan_normal_switch", &normalSwitch, sizeof(normalSwitch));
		auto &v = sc->sc_offchan;
		v.dwellTuned = PE_parse_boot_argn("amtk_awdl_offchan_dwell_ms", &dwell, sizeof(dwell));
		v.homeTuned = PE_parse_boot_argn("amtk_awdl_offchan_home_ms", &home, sizeof(home));
		v.enabled = enable != 0;
		v.twoGHz = twoGHz != 0;
		v.openUnicast = false;
		v.normalSwitch = normalSwitch != 0;
		v.allowHomeData = true;
		v.dwellMs = v.clamp(dwell, 20, 400);
		v.homeMs = v.clamp(home, 80, 2000);
		sc->sc_offchan_initialized = true;
	}
	if (!sc->sc_awdl_tune_gen) {
		// MT7922 is verified with HE80 + 3839B HW TX A-MSDU; MT7921 drops HE80/HW-AMSDU frames on WCID 14 (#39) so defaults to VHT80.
		const int mt7922Default = (sc->sc_hwtype == MWX_HW_MT7922) ? 1 : 0;
		int he = mt7922Default;
		PE_parse_boot_argn("amtk_awdl_he", &he, sizeof(he));
		sc->sc_awdl_he.configure(he != 0, ic->ic_caps & IEEE80211_C_HE);
		int awdlBa = 1;
		PE_parse_boot_argn("amtk_awdl_ba", &awdlBa, sizeof(awdlBa));
		sc->sc_awdl_ba_enabled = awdlBa != 0;
		int awdlRxBa = 1, awdlOffchanRxBa = 1, awdlFixedBa = 0;
		PE_parse_boot_argn("amtk_awdl_rx_ba", &awdlRxBa, sizeof(awdlRxBa));
		PE_parse_boot_argn("amtk_awdl_offchan_rx_ba", &awdlOffchanRxBa, sizeof(awdlOffchanRxBa));
		PE_parse_boot_argn("amtk_awdl_fixed_ba", &awdlFixedBa, sizeof(awdlFixedBa));
		sc->sc_awdl_rx_ba_enabled = sc->sc_awdl_ba_enabled && awdlRxBa != 0;
		sc->sc_awdl_offchan_rx_ba = sc->sc_awdl_rx_ba_enabled && awdlOffchanRxBa != 0;
		sc->sc_awdl_fixed_ba = awdlFixedBa != 0;
		int awdlWtblProfile = -1;
		if (PE_parse_boot_argn("amtk_awdl_wtbl_profile", &awdlWtblProfile, sizeof(awdlWtblProfile)) && awdlWtblProfile >= 0) {
			sc->sc_awdl_wtbl_profile = MwxAwdlPeer::wtblProfileFromBootArg(awdlWtblProfile);
			sc->sc_awdl_station_config = MwxAwdlPeer::stationConfigFromProfile(sc->sc_awdl_wtbl_profile);
		} else {
			sc->sc_awdl_wtbl_profile = MwxAwdlPeer::WtblProfile::MatchingSco;
			sc->sc_awdl_station_config = MwxAwdlPeer::defaultStationConfig();
		}
		int awdlCapMask = -1;
		if (PE_parse_boot_argn("amtk_awdl_cap_mask", &awdlCapMask, sizeof(awdlCapMask)) && awdlCapMask >= 0)
			sc->sc_awdl_station_config.capMask = uint8_t(awdlCapMask) & MwxAwdlPeer::capMaskAll;
		int awdlSco = -1;
		if (PE_parse_boot_argn("amtk_awdl_sco", &awdlSco, sizeof(awdlSco)) && awdlSco >= 0)
			sc->sc_awdl_station_config.matchingSco = awdlSco != 0;
		int awdlApRole = -1;
		if (PE_parse_boot_argn("amtk_awdl_ap_role", &awdlApRole, sizeof(awdlApRole)) && awdlApRole >= 0)
			sc->sc_awdl_station_config.apRole = awdlApRole != 0;
		int awdlBw = 80;
		PE_parse_boot_argn("amtk_awdl_bw", &awdlBw, sizeof(awdlBw));
		sc->sc_awdl_max_bw = MwxAwdlPeer::sanitizeMaxBw(awdlBw);
		// Keep hardware A-MSDU opt-in. Some peers drop small control frames
		// in aggregates, which can stall bulk transfers.
		int awdlAmsdu = 0;
		PE_parse_boot_argn("amtk_awdl_amsdu", &awdlAmsdu, sizeof(awdlAmsdu));
		sc->sc_awdl_tx_amsdu = awdlAmsdu != 0;
		sc->sc_awdl_station_config.txAmsdu = sc->sc_awdl_tx_amsdu;
	}
	sc->sc_awdl_radio_width = {};
	sc->sc_awdl_radio_primary = 0;
	sc->sc_awdl_assoc_channel = 0;
	sc->sc_awdl_standalone_chan = 0;
	sc->sc_awdl_rate_idx = 0;
	sc->sc_awdl_rate_acks = 0;
	sc->sc_awdl_rate_window = 0;
	sc->sc_awdl_rate_fails = 0;
	sc->sc_awdl_rate_consec_fails = 0;
	sc->sc_awdl_rate_hold = 0;
	sc->sc_awdl_completions.txRateIdx = 0;
	sc->sc_awdl_completions.dataInFlight = 0;
	if (sc->sc_awdl_want_dev && mtk_awdl_diagnostics_enabled() &&
	    !IEEE80211_ADDR_EQ(sc->sc_awdl_mac, etheranyaddr) &&
	    !(sc->sc_awdl_mac[0] & 1)) {
		const auto error = mt7921_mcu_awdl_dev_update(sc, sc->sc_awdl_mac, 1);
		sc->sc_awdl_dev_active = !error;
		if (error)
			mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::DevUpdate, error});
	}
#endif

	rv = mt7921_mcu_set_tx(sc, &sc->sc_vif);
	if (rv) {
		MWX_DEV_LOG(sc, "init set tx failed error=%d\n", rv);
		goto warm_fail;
	}
	MWX_DEV_LOG(sc, "init set tx ok\n");

	if (ic->ic_opmode == IEEE80211_M_MONITOR) {
		rv = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH);
		if (rv)
			goto warm_fail;
		rv = mt7921_set_channel(sc);
		if (rv)
			goto warm_fail;

		rv = mt7921_mcu_set_sniffer(sc, 1);
		MWX_DEV_LOG(sc, "init monitor sniffer enable returned %d\n", rv);
		rv = mt7921_mcu_set_beacon_filter(sc, 0);
		MWX_DEV_LOG(sc, "init monitor beacon filter disable returned %d\n", rv);
		sc->sc_rxfilter = 0;
		mwx_set(sc, MT_DMA_DCR0(0), MT_DMA_DCR0_RXD_G5_EN);
	} else {
		rv = mt7921_mcu_set_sniffer(sc, 0);
		MWX_DEV_LOG(sc, "init sniffer disable returned %d\n", rv);
		sc->sc_rxfilter |= MT_WF_RFCR_DROP_OTHER_UC;
		mwx_clear(sc, MT_DMA_DCR0(0), MT_DMA_DCR0_RXD_G5_EN);
	}
	mwx_write(sc, MT_WF_RFCR(0), sc->sc_rxfilter);
	MWX_DEV_LOG(sc, "init rxfilter set 0x%08x\n", sc->sc_rxfilter);

#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan.phase == Phase::Recovery) {
		sc->sc_offchan.home = 0;
		sc->sc_offchan.phase = Phase::Home;
	}
#endif
	ifp->if_flags |= IFF_RUNNING;
	ifq_clr_oactive(&ifp->if_snd);
	sc->sc_dma_stall_logged = 0;
	sc->sc_resetting = 0;
	mwx_scan_reset_rx_deaf(sc);
	if (sc->sc_dma_to != NULL)
		timeout_add_sec(&sc->sc_dma_to, 2);
	MWX_DEV_LOG(sc, "init interface running flags=0x%x\n", ifp->if_flags);

	if (ic->ic_opmode == IEEE80211_M_MONITOR) {
		ic->ic_bss->ni_chan = ic->ic_ibss_chan;
		ieee80211_new_state(ic, IEEE80211_S_RUN, -1);
		MWX_DEV_LOG(sc, "init monitor state run\n");
		return 0;
	}

#ifdef AIRPORT_WCL
	if (ic->ic_wcl_mac_reconfig) {
		MWX_DEV_LOG(sc, "init mac reconfig: skipping unsolicited scan\n");
		return 0;
	}
#endif
	MWX_DEV_LOG(sc, "init begin scan\n");
	ieee80211_begin_scan(ifp);
	MWX_DEV_LOG(sc, "init begin scan returned state=%d flags=0x%x sc_flags=0x%x\n",
	    ic->ic_state, ifp->if_flags, sc->sc_flags);

	/*
	 * ieee80211_begin_scan() ends up scheduling mwx_newstate_task().
	 * Wait until the transition to SCAN state has completed.
	 */

	return 0;

 warm_fail:
	if (!reloaded) {
		MWX_DEV_LOG(sc, "init warm step failed error=%d, reloading firmware\n", rv);
		sc->sc_fw_loaded = 0;
		sc->sc_hard_reset = 1;
		reloaded = true;
		goto retry_init;
	}
	return rv;
}

static void
mwx_nswq_idle_wakeup(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	if (sc->sc_stopping)
		wakeup(&sc->sc_stopping);
}

static void
mwx_cancel_nswq_tasks(struct mwx_softc *sc)
{
	if (sc->sc_nswq == NULL)
		return;
	task_del(sc->sc_nswq, &sc->sc_newstate_task);
	task_del(sc->sc_nswq, &sc->sc_bgscan_done_task);
	task_del(sc->sc_nswq, &sc->sc_setkey_task);
	task_del(sc->sc_nswq, &sc->sc_reset_task);
	task_del(sc->sc_nswq, &sc->sc_edca_task);
	task_del(sc->sc_nswq, &sc->sc_ba_task);
#if defined(MTK_AWDL_HAL)
	task_del(sc->sc_nswq, &sc->sc_awdl_peer_task);
	task_del(sc->sc_nswq, &sc->sc_awdl_ba_task);
	task_del(sc->sc_nswq, &sc->sc_offchan_task);
#endif
}

static bool
mwx_drain_nswq(struct mwx_softc *sc)
{
	if (sc->sc_nswq == NULL || taskq_on_thread(sc->sc_nswq))
		return true;
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;
	if (ih && ih->workloop && ih->workloop->onThread())
		return !taskq_is_running(sc->sc_nswq);
	for (int i = 0; i < 500; i++) {
		mwx_cancel_nswq_tasks(sc);
		if (!taskq_is_running(sc->sc_nswq))
			return true;
		tsleep_nsec(&sc->sc_stopping, 0, "mwxstop", MSEC_TO_NSEC(10));
	}
	MWX_DEV_LOG(sc, "stop: sc_nswq task still running after 5 s\n");
	return !taskq_is_running(sc->sc_nswq);
}

static void
mwx_clear_setkey_queue(struct mwx_softc *sc)
{
	while (sc->sc_setkey_tail != sc->sc_setkey_cur) {
		struct mwx_setkey_task_arg *a = &sc->sc_setkey_arg[sc->sc_setkey_tail];
		if (a->ni != NULL)
			ieee80211_release_node(&sc->sc_ic, a->ni);
		memset(a, 0, sizeof(*a));
		sc->sc_setkey_tail = (sc->sc_setkey_tail + 1) %
		    nitems(sc->sc_setkey_arg);
	}
}

void
mwx_stop(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	int s = splnet();

	sc->sc_stopping++;
	sc->sc_scan_gen++;
	sc->sc_assoc_gen++;
	ieee80211_assoc_cancel(ic);
#if defined(MTK_AWDL_HAL)
	if (!mwx_offchan_stop_barrier(sc)) { sc->sc_stopping--; splx(s); return; }
	sc->sc_offchan.clearManagement();
	sc->sc_offchan.home = 0;
	sc->sc_offchan.paused = false;
	sc->sc_offchan_bgscan = false;
#endif
	DPRINTF("%s: stop\n", DEVNAME(sc));

	/*
	 * Cancel queued worker tasks and drain any already-executing sc_nswq
	 * callback before sending DEAUTH or issuing MCU teardown commands.
	 * Otherwise an in-flight mwx_newstate_task (e.g. from setDISASSOCIATE
	 * milliseconds before Private Wi-Fi Address setHardwareAddress) races
	 * with mwx_stop's BSS/STA/OMAC teardown and causes firmware timeouts.
	 */
	mwx_cancel_nswq_tasks(sc);
	const bool nswq_idle = mwx_drain_nswq(sc);
	mwx_cancel_nswq_tasks(sc);
	if (nswq_idle)
		mwx_clear_setkey_queue(sc);

	int was_running = (ifp->if_flags & IFF_RUNNING) != 0;

	/*
	 * Tell the AP we are leaving (shutdown, interface down). Otherwise it
	 * keeps our session and ignores the first association after reboot.
	 */
	if (was_running && nswq_idle && ic->ic_state == IEEE80211_S_RUN &&
	    sc->sc_sta_added &&
	    ic->ic_opmode == IEEE80211_M_STA && ic->ic_bss != NULL) {
		int drv = IEEE80211_SEND_MGMT(ic, ic->ic_bss,
		    IEEE80211_FC0_SUBTYPE_DEAUTH, IEEE80211_REASON_AUTH_LEAVE);
		mwx_start(ifp);
		delay(30 * 1000);
		MWX_DEV_LOG(sc, "stop: deauth sent to AP rv=%d\n", drv);
	}

	sc->sc_txba_start = sc->sc_txba_stop = 0;
	task_del(systq, &sc->sc_scan_task);
	timeout_del(&sc->sc_reset_to);
	timeout_del(&sc->sc_intr_to);
	timeout_del(&sc->sc_dma_to);
	mwx_scan_reset_rx_deaf(sc);
	sc->sc_intr_pending = 0;

	ifp->if_timer = 0;
	ifp->if_flags &= ~IFF_RUNNING;
	mwx_amsdu_purge_synced(sc);
#if defined(MTK_AWDL_HAL)
	mwx_awdl_amsdu_purge(sc);
#endif
#if MTK_PERF
	mwx_tx_pause_end(sc, false);
#endif
	ifq_clr_oactive(&ifp->if_snd);

	if (was_running) {
		struct mwx_node *mn;
		int fw_err = 0;
		uint32_t glo = sc->sc_resetting ? mwx_read(sc, MT_WFDMA0_GLO_CFG) :
		    (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
		bool fw_dma_up = nswq_idle && (glo != UINT32_MAX) &&
		    ((glo & (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN)) ==
		     (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN));

		free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
		sc->sc_bgscan_arg = NULL;
		sc->sc_bgscan_arg_size = 0;
		if (sc->sc_flags & (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN)) {
			if (fw_dma_up && mt7921_mcu_hw_scan_cancel(sc) != 0)
				fw_err = 1;
			sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
		}

#if defined(MTK_AWDL_HAL)
		if (mwx_awdl_peer_shutdown(sc, fw_dma_up && !fw_err, true, 1) != 0)
			fw_err = 1;
		sc->sc_awdl_assoc_channel = 0;
		sc->sc_awdl_standalone_chan = 0;
#endif

		/*
		 * Tear down the active BSS and peer STA before disabling the
		 * device/OMAC; deactivating UNI_BSS_INFO_BASIC while a peer
		 * WCID is still bound causes MT7921 firmware to coredump.
		 */
		if (fw_dma_up && !fw_err && ic->ic_opmode == IEEE80211_M_STA &&
		    sc->sc_sta_added) {
			int brv = (ic->ic_state == IEEE80211_S_RUN) ?
			    mt7921_mcu_set_associated_bss(sc, 0) : 0;
			int srv = (ic->ic_bss != NULL) ?
			    mt7921_mac_sta_update(sc, ic->ic_bss, 0, 0) : 0;
			MWX_DEV_LOG(sc, "stop leave BSS: bss_off=%d sta_remove=%d\n",
			    brv, srv);
			if (srv == 0)
				sc->sc_sta_added = 0;
			if (brv != 0 || srv != 0)
				fw_err = 1;
		}

		mn = &sc->sc_vif.vif_mn;
		if (fw_dma_up && !fw_err && mt7921_mcu_uni_add_dev(sc, &sc->sc_vif, mn, 0) != 0)
			fw_err = 1;
		if (fw_dma_up && !fw_err && mt7921_mcu_set_mac_enable(sc, 0, 0) != 0)
			fw_err = 1;
		if (fw_dma_up && !fw_err && mwx_mcu_set_deep_sleep(sc, 1) != 0)
			fw_err = 1;
		if (fw_err || !fw_dma_up) {
			MWX_DEV_LOG(sc, "stop: MCU teardown skipped/failed (dma_up=%d), marking hard reset\n",
			    fw_dma_up ? 1 : 0);
			sc->sc_fw_loaded = 0;
			sc->sc_hard_reset = 1;
		}
	}

	sc->sc_newstate(ic, IEEE80211_S_INIT, -1);
	sc->sc_ns_state = IEEE80211_S_INIT;
	ifp->if_timer = 0;

#ifdef AIRPORT_WCL
	/* A stopped firmware scan cannot deliver its completion event. */
	ic->ic_flags &= ~(IEEE80211_F_BGSCAN | IEEE80211_F_ASCAN);
	ic->ic_wcl_scan_requested = false;
	ic->ic_wcl_scan_active = false;
	ic->ic_wcl_scan_ssid_length = 0;
	ic->ic_wcl_scan_idle = false;
	sc->sc_last_bgscan_ns = 0;
	if (ic->ic_event_handler)
		ic->ic_event_handler(ic, IEEE80211_EVT_DRIVER_STOPPED, NULL);
#endif

	sc->sc_stopping--;
	splx(s);
}

void
mwx_watchdog(struct ifnet *ifp)
{
	ifp->if_timer = 0;
	ieee80211_watchdog(ifp);
}

static inline int mwx_dma_free_slots(struct mwx_queue *);

/*
 * TXWIs held back from the data path so ic_mgtq frames (BA, keepalive,
 * EAPOL) can always allocate one while the uplink is saturated.
 */
#define MWX_TXWI_RESERVED	8

/* Data RX slots: one contiguous block, 8 KB per slot unless degraded. */
#define	MWX_RX_SLOT_SIZE	8192
#define	MWX_RX_MEM_SEGS_MAX	8
/* Upper bound for a single RX record assembled from several slots. */
#define	MWX_RX_RECORD_MAX	16384

/* Free TXWIs and TX ring slots for at least `need` frames. */
static inline int
mwx_tx_has_room(struct mwx_softc *sc, u_int need)
{
	return sc->sc_txwi.mt_nfree >= need &&
	    mwx_dma_free_slots(&sc->sc_txq) >= (int)need;
}

#if MTK_PERF
/* Time only pause/resume boundaries; both resource causes can apply. */
static void
mwx_tx_pause_begin(struct mwx_softc *sc)
{
	sc->sc_tx_pause_started = mach_absolute_time();
	if (sc->sc_txwi.mt_nfree == 0)
		mp_add(mp_tx_full_token);
	if (mwx_dma_free_slots(&sc->sc_txq) == 0)
		mp_add(mp_tx_full_ring);
}

static void
mwx_tx_pause_end(struct mwx_softc *sc, bool resumed)
{
	if (sc->sc_tx_pause_started == 0)
		return;
	mp_time(mp_tx_pause_samples, mach_absolute_time() - sc->sc_tx_pause_started);
	if (!resumed)
		mp_add(mp_tx_pause_abort);
	sc->sc_tx_pause_started = 0;
}
#endif

/* Restart output after TX completions freed enough room. */
static void
mwx_tx_kick(struct mwx_softc *sc)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;

#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan.phase != Phase::Home) return;
#endif
	if (!ifq_is_oactive(&ifp->if_snd))
		return;
	if (!mwx_tx_has_room(sc, 32)) {
#if MTK_PERF
		if (mwx_tx_has_room(sc, 1))
			mp_add(mp_tx_wake_below_threshold);
#endif
		return;
	}
#if MTK_PERF
	mwx_tx_pause_end(sc, true);
#endif
	ifq_clr_oactive(&ifp->if_snd);
	mwx_start(ifp);
#ifdef __PRIVATE_SPI__
	if (ifp->iface != NULL)
		ifp->iface->signalOutputThread();
#endif
}

void
mwx_start(struct ifnet *ifp)
{
#if MTK_PERF
	MpTimer perf(mp_tx_start_samples);
#endif

	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni;
	struct ether_header *eh;
	struct mbuf *m;
	uint32_t since_doorbell = 0;
#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan.phase != Phase::Home) return;
#endif

	if (!(ifp->if_flags & IFF_RUNNING) || ifq_is_oactive(&ifp->if_snd))
		return;

	for (;;) {
		/*
		 * Stop pulling packets while the TXWI pool or the TX ring is
		 * full instead of dropping them (TCP saw that as loss); the TX
		 * free event restarts output (mwx_tx_kick).
		 */
		if (!mwx_tx_has_room(sc, 1)) {
			ifq_set_oactive(&ifp->if_snd);
			sc->sc_tx_full_cnt++;
#if MTK_PERF
			mwx_tx_pause_begin(sc);
#endif
			break;
		}

		/* need to send management frames even if we're not RUNning */
#if defined(MTK_AWDL_HAL)
		bool infra_unicast = false;
		uint32_t infra_tx_bytes = 0;
#endif
		m = mq_dequeue(&ic->ic_mgtq);
		if (m) {
			ni = (struct ieee80211_node *)mbuf_pkthdr_rcvif(m);
			goto sendit;
		}

		if (ic->ic_state != IEEE80211_S_RUN ||
		    (ic->ic_xflags & IEEE80211_F_TX_MGMT_ONLY))
			break;

		/*
		 * Data frames stop above the reserve so a management frame
		 * that arrives while the uplink is saturated still finds a
		 * TXWI. mwx_tx_kick() restarts output once the pool refills.
		 */
		if (!mwx_tx_has_room(sc, MWX_TXWI_RESERVED + 1)) {
			ifq_set_oactive(&ifp->if_snd);
			sc->sc_tx_full_cnt++;
#if MTK_PERF
			mwx_tx_pause_begin(sc);
#endif
			break;
		}

		m = ifq_dequeue(&ifp->if_snd);
		if (!m)
			break;
		if (mbuf_len(m) < sizeof (*eh) &&
		    (m = m_pullup(m, sizeof (*eh))) == NULL) {
			ifp->if_oerrors++;
			continue;
		}
#if defined(MTK_AWDL_HAL)
		infra_unicast = !(mtod(m, const uint8_t *)[0] & 1);
		infra_tx_bytes = uint32_t(mbuf_pkthdr_len(m));
#endif
#if NBPFILTER > 0
		if (ifp->if_bpf != NULL)
			bpf_mtap(ifp->if_bpf, m, BPF_DIRECTION_OUT);
#endif
		if ((m = ieee80211_encap(ifp, m, &ni)) == NULL) {
			ifp->if_oerrors++;
			continue;
		}

 sendit:
#if NBPFILTER > 0
		if (ic->ic_rawbpf != NULL)
			bpf_mtap(ic->ic_rawbpf, m, BPF_DIRECTION_OUT);
#endif
		/* Defer the PCIe CPU_IDX MMIO doorbell to once per burst (or every 16 frames). */
#if MTK_PERF
		size_t perf_len = mbuf_pkthdr_len(m);
#endif
		int rv = mwx_tx(sc, m, ni, false);
#if MTK_PERF
		mp_add(rv ? mp_tx_dma_drop : mp_tx_dma_ok);
		if (!rv) mp_add(mp_tx_dma_bytes, perf_len);
#endif

		/* mwx_tx copies node metadata into the descriptor; completion uses
		 * the packet/token only, so release the enqueue reference here. */
		ieee80211_release_node(ic, ni);
		if (rv != 0) {
			ifp->if_oerrors++;
			if (ifp->netStat)
				ifp->netStat->outputErrors++;
			continue;
		}
		if (++since_doorbell >= 16) {
			mwx_write(sc, sc->sc_txq.mq_regbase + MT_DMA_CPU_IDX,
			    sc->sc_txq.mq_prod);
			since_doorbell = 0;
		}
		if (ifp->netStat)
			ifp->netStat->outputPackets++;
#if defined(MTK_AWDL_HAL)
		if (infra_unicast && sc->sc_offchan.enabled)
			sc->sc_offchan.noteInfraData(infra_tx_bytes, mwx_now_us());
#endif

		if (ifp->if_flags & IFF_UP)
			ifp->if_timer = 1;
	}
	if (since_doorbell > 0)
		mwx_write(sc, sc->sc_txq.mq_regbase + MT_DMA_CPU_IDX,
		    sc->sc_txq.mq_prod);
}

int
mwx_ioctl(struct ifnet *ifp, u_long cmd, caddr_t data)
{
	int s, err = 0;

	s = splnet();
	switch (cmd) {
	case SIOCSIFADDR:
		ifp->if_flags |= IFF_UP;
		/* FALLTHROUGH */
	case SIOCSIFFLAGS:
		if (ifp->if_flags & IFF_UP) {
			if (!(ifp->if_flags & IFF_RUNNING)) {
				mwx_stop(ifp);
				err = mwx_init(ifp);
			}
		} else {
			if (ifp->if_flags & IFF_RUNNING)
				mwx_stop(ifp);
		}
		break;
	default:
		err = ieee80211_ioctl(ifp, cmd, data);
		break;
	}

	if (err == ENETRESET) {
		err = 0;
		if ((ifp->if_flags & (IFF_UP | IFF_RUNNING)) ==
		    (IFF_UP | IFF_RUNNING)) {
			mwx_stop(ifp);
			err = mwx_init(ifp);
		}
	}
	splx(s);
	return err;
}

int
mwx_media_change(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	int err;

	err = ieee80211_media_change(ifp);
	if (err != ENETRESET)
		return err;

	/* TODO lot more handling here */
	if (ic->ic_fixed_mcs != -1) {
		;
	} else if (ic->ic_fixed_rate != -1) {
		;
	}
	if ((ifp->if_flags & (IFF_UP | IFF_RUNNING)) ==
	    (IFF_UP | IFF_RUNNING)) {
		/* XXX could be a bit harsh */
		mwx_stop(ifp);
		err = mwx_init(ifp);
	}
	return err;
}

/*
 * net80211 specific functions.
 */

struct ieee80211_node *
mwx_node_alloc(struct ieee80211com *ic)
{
	/* XXX this is just wrong */
	static uint32_t wcid = 0;
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_node *mn;

	mn = (struct mwx_node *)malloc(sizeof(struct mwx_node), M_DEVBUF, M_NOWAIT | M_ZERO);
	if (mn == NULL)
		return NULL;
#if defined(MTK_AWDL_HAL)
	mn->wcid = MwxAwdlPeer::infraNodeWcid(wcid++);
#else
	mn->wcid = 1 + wcid++ % (MWX_WTBL_STA - 1);
#endif

	/* init WCID table entry */
	mwx_mac_wtbl_update(sc, mn->wcid);

	return &mn->ni;
}

void
mwx_newassoc(struct ieee80211com *ic, struct ieee80211_node *ni, int isnew)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_node *mn = (struct mwx_node *)ni;
	uint16_t wcid = 0;

	if (isnew && ni->ni_associd != 0) {
		/* only interested in true associations */
		wcid = IEEE80211_AID(ni->ni_associd);

	}
	printf("%s: new assoc isnew=%d addr=%s WCID=%d\n", DEVNAME(sc),
	    isnew, ether_sprintf(ni->ni_macaddr), mn->wcid);

	/* XXX TODO rate handling here */
}

#ifndef IEEE80211_STA_ONLY
void
mwx_node_leave(struct ieee80211com *ic, struct ieee80211_node *ni)
{
#if 0
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_node *mn = (struct mwx_node *)ni;
	uint16_t wcid = mn->wcid;

	/* TODO clear WCID */
#endif
}
#endif

int
mwx_scan(struct mwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	int rv;
#if defined(MTK_AWDL_HAL)
	mwx_offchan_cancel(sc);
#endif

	if (sc->sc_flags & MWX_FLAG_BGSCAN) {
		rv = mt7921_mcu_hw_scan_cancel(sc);
		if (rv) {
			printf("%s: could not abort background scan\n",
			    DEVNAME(sc));
			return rv;
		}
	}

#ifdef AIRPORT_WCL
	/*
	 * When WCL leaves a BSS (leaveWCLNetwork), avoid launching an
	 * unsolicited full-band hardware scan that would stall a subsequent
	 * single-channel join or targeted scan. Enter idle SCAN until WCL
	 * explicitly requests a scan or join.
	 */
	if (!ic->ic_wcl_scan_requested && !ic->ic_wcl_join_requested &&
	    ic->ic_state != IEEE80211_S_INIT) {
		ieee80211_set_link_state(ic, LINK_STATE_DOWN);
		ieee80211_node_cleanup(ic, ic->ic_bss);
		ieee80211_reset_scan(ifp);
		ic->ic_flags &= ~IEEE80211_F_ASCAN;
		ic->ic_wcl_scan_idle = true;
		ic->ic_state = IEEE80211_S_SCAN;
		return 0;
	}
#endif

#if defined(MTK_AWDL_HAL)
	// MT7922 firmware blocks MCU_CE_CMD_START_HW_SCAN (13s timeout, 0 off-home beacons)
	// while an active AP-role AWDL peer BSS (bss_idx=1) is installed on band 0.
	if (sc->sc_awdl_peer.bssMayExist || sc->sc_awdl_peer_busy) {
		int shutRv = mwx_awdl_peer_shutdown(sc, sc->sc_fw_loaded && !sc->sc_suspended, false, 6);
		if (shutRv != 0 || sc->sc_awdl_peer.bssMayExist) {
			MWX_DEV_LOG(sc, "foreground scan aborted: AWDL peer shutdown rv=%d bss=%d\n",
			    shutRv, sc->sc_awdl_peer.bssMayExist ? 1 : 0);
			return shutRv ? shutRv : EBUSY;
		}
	}
	sc->sc_awdl_standalone_chan = 0;
#endif
	rv = mt7921_mcu_hw_scan(sc, 0);
	if (rv) {
		printf("%s: could not initiate scan\n", DEVNAME(sc));
		return rv;
	}

	/*
	 * The current mode might have been fixed during association.
	 * Ensure all channels get scanned.
	 */
	if (IFM_MODE(ic->ic_media.ifm_cur->ifm_media) != IFM_AUTO)
		ieee80211_setmode(ic, IEEE80211_MODE_AUTO);

	sc->sc_flags |= MWX_FLAG_SCANNING;
	if (ifp->if_flags & IFF_DEBUG)
		printf("%s: %s -> %s\n", ifp->if_xname,
		    ieee80211_state_name[ic->ic_state],
		    ieee80211_state_name[IEEE80211_S_SCAN]);
	if ((sc->sc_flags & MWX_FLAG_BGSCAN) == 0) {
		ieee80211_set_link_state(ic, LINK_STATE_DOWN);
		ieee80211_node_cleanup(ic, ic->ic_bss);
	}
	ic->ic_state = IEEE80211_S_SCAN;

	return 0;
}

int
mwx_newstate(struct ieee80211com *ic, enum ieee80211_state nstate, int arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	/*
	 * Prevent attempts to transition towards the same state, unless
	 * we are scanning in which case a SCAN -> SCAN transition
	 * triggers another scan iteration. And AUTH -> AUTH is needed
	 * to support band-steering.
	 */
	if (sc->sc_ns_state == nstate && nstate != IEEE80211_S_SCAN &&
	    nstate != IEEE80211_S_AUTH)
		return 0;

	if (sc->sc_stopping)
		return 0;

	if (!(ic->ic_if.if_flags & IFF_UP) && nstate > IEEE80211_S_INIT)
		return 0;

	if (ic->ic_state == IEEE80211_S_RUN) {
		/* cancel other tasks here */
	}
	if (nstate != IEEE80211_S_RUN) {
		/* Invalidate pending RX and comeback work before the asynchronous
		 * state task can retire this peer or reuse its BSS node. */
		ieee80211_assoc_cancel(ic);
		task_del(sc->sc_nswq, &sc->sc_ba_task);
		sc->sc_txba_start = sc->sc_txba_stop = 0;
	}
	if (nstate < IEEE80211_S_AUTH ||
	    (ic->ic_state == IEEE80211_S_RUN && nstate != IEEE80211_S_RUN))
		sc->sc_assoc_gen++;
	if (ic->ic_state == IEEE80211_S_RUN && nstate != IEEE80211_S_RUN &&
	    (sc->sc_flags & MWX_FLAG_BGSCAN))
		sc->sc_scan_gen++;
	/* S093 pattern: HT stays advertised from the next association on, so
	 * ht_negotiate can pass and NODE_HT gets set for ADDBA. */
	if (nstate == IEEE80211_S_SCAN || nstate == IEEE80211_S_AUTH)
		ic->ic_flags |= IEEE80211_F_HTON;
	if (nstate == IEEE80211_S_AUTH)
		sc->sc_pmf_rx_seen = 0;

#if defined(MTK_AWDL_HAL)
	if (nstate != IEEE80211_S_RUN) mwx_offchan_cancel(sc);
#endif
	if (nstate != IEEE80211_S_RUN)
		mwx_amsdu_purge_synced(sc);
	sc->sc_ns_state = nstate;
	sc->sc_ns_arg = arg;

	task_add(sc->sc_nswq, &sc->sc_newstate_task);
	return 0;
}

void
mwx_newstate_task(void *ptr)
{
	struct mwx_softc *sc = (struct mwx_softc *)ptr;
	struct ieee80211com *ic = &sc->sc_ic;
	enum ieee80211_state ostate = ic->ic_state;
	enum ieee80211_state nstate = sc->sc_ns_state;
	uint32_t generation = sc->sc_assoc_gen;
	int arg = sc->sc_ns_arg;
	int s = splnet();
	int rv = 0;

#if defined(MTK_AWDL_HAL)
	if (ostate != nstate && nstate == IEEE80211_S_RUN) {
		sc->sc_offchan.paused = false;
		sc->sc_offchan.home = 0;
		sc->sc_offchan.retryAfter = 0;
		sc->sc_offchan.lastAwayData = sc->sc_offchan.urgentUntil = 0;
	}
	if (ostate != nstate && (ostate == IEEE80211_S_RUN ||
	    nstate == IEEE80211_S_AUTH || nstate == IEEE80211_S_RUN))
		(void)mwx_awdl_peer_shutdown(sc, sc->sc_fw_loaded && !sc->sc_suspended, false, 2);
#endif

	switch (ostate) {
	case IEEE80211_S_RUN:
		if (nstate != ostate) {
#if defined(MTK_AWDL_HAL)
			sc->sc_offchan_bgscan = false;
#endif
			if (sc->sc_flags & MWX_FLAG_BGSCAN) {
				sc->sc_scan_gen++;
				mt7921_mcu_hw_scan_cancel(sc);
				sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
				ic->ic_flags &= ~(IEEE80211_F_BGSCAN |
				    IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
				timeout_del(&ic->ic_bgscan_timeout);
#ifdef AIRPORT_WCL
				if (ic->ic_wcl_scan_requested) {
					ic->ic_wcl_scan_requested = false;
					if (ic->ic_event_handler)
						(*ic->ic_event_handler)(ic,
						    IEEE80211_EVT_SCAN_ABORTED, NULL);
				}
#endif
			}
			task_del(sc->sc_nswq, &sc->sc_bgscan_done_task);
			free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
			sc->sc_bgscan_arg = NULL;
			sc->sc_bgscan_arg_size = 0;
			if (!(ic->ic_if.if_flags & IFF_RUNNING))
				mwx_mcu_set_deep_sleep(sc, 1);
		}
		/*
		 * Leaving the BSS: tell the firmware the BSS is gone and remove
		 * the peer station record (like Linux does on disassoc). Without
		 * this the next association reused wcid 1 on top of the stale
		 * record and the chip stopped decrypting RX in hardware.
		 */
		if (nstate < IEEE80211_S_RUN &&
		    ic->ic_opmode == IEEE80211_M_STA) {
			int brv = mt7921_mcu_set_associated_bss(sc, 0);
			int srv = mt7921_mac_sta_update(sc, ic->ic_bss, 0, 0);
			MWX_DEV_LOG(sc, "leave BSS: bss_off=%d sta_remove=%d\n",
			    brv, srv);
			if (srv == 0)
				sc->sc_sta_added = 0;
		}
		break;
	case IEEE80211_S_AUTH:
	case IEEE80211_S_ASSOC:
		if (nstate < IEEE80211_S_AUTH &&
		    ic->ic_opmode == IEEE80211_M_STA &&
		    sc->sc_sta_added && ic->ic_bss != NULL) {
			int srv = mt7921_mac_sta_update(sc, ic->ic_bss, 0, 0);
			MWX_DEV_LOG(sc, "leave AUTH/ASSOC: sta_remove=%d\n",
			    srv);
			if (srv == 0)
				sc->sc_sta_added = 0;
		}
		break;
	case IEEE80211_S_SCAN:
		if (nstate == ostate) {
			if (sc->sc_flags & MWX_FLAG_SCANNING) {
				splx(s);
				return;
			}
		}
		break;
	default:
		break;
	}

	DPRINTF("%s: %s %d -> %d\n", DEVNAME(sc), __func__, ostate, nstate);
	MWX_DEV_LOG(sc, "newstate task %d -> %d arg=%d\n", ostate, nstate, arg);

	if (nstate > IEEE80211_S_INIT &&
	    (sc->sc_stopping ||
	     (ic->ic_if.if_flags & (IFF_UP | IFF_RUNNING)) !=
	     (IFF_UP | IFF_RUNNING))) {
		MWX_DEV_LOG(sc, "newstate task skipped: interface down flags=0x%x\n",
		    ic->ic_if.if_flags);
		splx(s);
		return;
	}

	switch (nstate) {
	case IEEE80211_S_INIT:
		break;
	case IEEE80211_S_SCAN:
		rv = mwx_scan(sc);
		if (rv)
			break;
		break;
	case IEEE80211_S_AUTH:
		rv = mt7921_set_channel(sc);
		if (rv)
			break;
		mwx_mcu_set_deep_sleep(sc, 0);
		/*
		 * A previous attempt (failed association, or AUTH retry on
		 * another AP) may have left the peer record in firmware; adding
		 * a new peer on top of it breaks hardware decryption.
		 */
		/*
		 * Starting a new connection: clean up local firmware peer state.
		 * Do not send over-the-air deauth to the AP before authenticating;
		 * mobile hotspots (e.g. Android hostapd) treat pre-auth deauth as an
		 * immediate client teardown and reject subsequent association with Reason 9.
		 */
		if (sc->sc_sta_added) {
			int srv = mt7921_mac_sta_update(sc, sc->sc_ic.ic_bss, 0, 0);
			MWX_DEV_LOG(sc, "AUTH: removed stale peer record rv=%d\n", srv);
			sc->sc_sta_added = 0;
		}
		if (mt7921_mac_sta_update(sc, sc->sc_ic.ic_bss, 1, 1) == 0)
			sc->sc_sta_added = 1;
		break;
	case IEEE80211_S_ASSOC:
		mwx_mcu_set_deep_sleep(sc, 0);
		break;
	case IEEE80211_S_RUN:
		if (ic->ic_opmode == IEEE80211_M_MONITOR)
			break;

		mt7921_mcu_hw_scan_cancel(sc);
		mwx_mcu_set_deep_sleep(sc, 0);
		{
			struct ieee80211_node *bni = ic->ic_bss;
			MWX_DEV_LOG(sc,
			    "RUN peer ht=%d vht=%d chw=%d vht_chanwidth=%u vht_chan1=%u center_freq1=%u htcaps=0x%04x vhtcaps=0x%08x\n",
			    !!(bni->ni_flags & IEEE80211_NODE_HT),
			    !!(bni->ni_flags & IEEE80211_NODE_VHT), bni->ni_chw,
			    bni->ni_vht_chanwidth, bni->ni_vht_chan1,
			    bni->ni_chan->ic_center_freq1, bni->ni_htcaps,
			    bni->ni_vhtcaps);
			uint8_t rbw, rcenter;
			mwx_node_chan_width(bni, &rbw, &rcenter);
#if defined(MTK_AWDL_HAL)
			sc->sc_awdl_radio_width = {};
			sc->sc_awdl_radio_primary = 0;
#endif
			if (rbw != CMD_CBW_20MHZ) {
				int crv = mt7921_mcu_set_chan_info(sc,
				    MCU_EXT_CMD_CHANNEL_SWITCH);
#if defined(MTK_AWDL_HAL)
				if (crv == 0) {
					sc->sc_awdl_radio_width = {rbw, rcenter};
					sc->sc_awdl_radio_primary = ieee80211_chan2ieee(ic, bni->ni_chan);
				}
#endif
				MWX_DEV_LOG(sc, "RUN switch to %s MHz center=%u rv=%d\n",
				    rbw == CMD_CBW_160MHZ ? "160" : rbw == CMD_CBW_80MHZ ? "80" : "40", rcenter, crv);
			}
		}
		mt7921_mac_set_timing(sc);
		mt7921_mcu_set_tx(sc, &sc->sc_vif);
		rv = mt7921_mcu_set_associated_bss(sc, 1);
		if (!rv)
			rv = mt7921_mcu_set_associated_peer(sc);
		if (rv)
			break;
		mt7921_mcu_set_rts_thresh(sc, 0x92b, 0);
		break;
	}

	if (rv)
		mwx_reset(sc);
	else {
		sc->sc_newstate(ic, nstate, arg);
		if (nstate == IEEE80211_S_RUN && ostate == IEEE80211_S_ASSOC) {
			/* Serialize with RX after both firmware BSS and STA updates.
			 * A normal M1 may already have advanced the supplicant. */
			auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
			if (ih && ih->workloop)
				ih->workloop->runAction([](OSObject *, void *arg, void *token,
				    void *, void *) -> IOReturn {
					auto *sc = static_cast<mwx_softc *>(arg);
					if (!sc->sc_stopping && !sc->sc_detaching && !sc->sc_resetting &&
					    (sc->sc_ic.ic_if.if_flags & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING) &&
					    sc->sc_assoc_gen == *static_cast<const uint32_t *>(token) &&
					    sc->sc_ns_state == IEEE80211_S_RUN &&
					    sc->sc_ic.ic_state == IEEE80211_S_RUN)
						ieee80211_assoc_run(&sc->sc_ic);
					return kIOReturnSuccess;
				}, ih, sc, &generation);
		}
#ifdef AIRPORT_WCL
		if (ic->ic_event_handler)
			(*ic->ic_event_handler)(ic, IEEE80211_EVT_STATE_CHANGED, NULL);
#endif
	}
	splx(s);
}

static bool
mwx_traffic_active(struct mwx_softc *sc, uint64_t now_ns)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;

	if (ifp->netStat != NULL) {
		uint64_t pkts = ifp->netStat->inputPackets +
		    ifp->netStat->outputPackets;
		if (sc->sc_last_traffic_check_ns == 0 ||
		    pkts < sc->sc_last_traffic_pkts) {
			sc->sc_last_traffic_pkts = pkts;
			sc->sc_last_traffic_check_ns = now_ns;
		} else {
			uint64_t elapsed = now_ns - sc->sc_last_traffic_check_ns;
			if (elapsed >= 500000000ULL) {
				uint64_t delta = pkts - sc->sc_last_traffic_pkts;
				if ((delta * 1000000000ULL) / elapsed >= 200ULL)
					sc->sc_last_active_traffic_ns = now_ns;
				sc->sc_last_traffic_pkts = pkts;
				sc->sc_last_traffic_check_ns = now_ns;
			}
		}
	}
	return sc->sc_last_active_traffic_ns != 0 &&
	    now_ns - sc->sc_last_active_traffic_ns < 3ULL * 1000000000ULL;
}

void
mwx_updateedca(struct ieee80211com *ic)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (!sc->sc_detaching && !sc->sc_stopping && sc->sc_nswq != NULL)
		task_add(sc->sc_nswq, &sc->sc_edca_task);
}

void
mwx_edca_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;

	if (sc->sc_detaching || sc->sc_suspended ||
	    sc->sc_ic.ic_state != IEEE80211_S_RUN)
		return;
	mt7921_mcu_set_tx(sc, &sc->sc_vif);
}

int
mwx_bgscan(struct ieee80211com *ic)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	int err;
#if defined(MTK_AWDL_HAL)
	mwx_offchan_cancel(sc);
#endif

	if (sc->sc_stopping)
		return EBUSY;

	if (sc->sc_flags & MWX_FLAG_SCANNING)
		return 0;

	/*
	 * While associated, a full hardware scan keeps the radio off the
	 * home channel for seconds. Defer background sweeps while active
	 * data traffic is streaming (WCL replays cached scan results instead),
	 * unless looking for an explicit SSID.
	 */
	if (ic->ic_state == IEEE80211_S_RUN) {
		uint64_t now_ns, min_ns = 120ULL * 1000000000ULL;
		bool explicit_ssid = false;

		absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
#ifdef AIRPORT_WCL
		/*
		 * macOS WCL dispatches multi-phase channel batches and explicit
		 * UI scans while associated; never stall restricted batches
		 * behind an earlier scan, and cap full WCL sweeps at 10 s.
		 */
		if (ic->ic_wcl_scan_requested) {
			explicit_ssid = ic->ic_wcl_scan_ssid_length > 0;
			min_ns = ic->ic_wcl_scan_restricted ? 0ULL :
			    (10ULL * 1000000000ULL);
		}
#endif
#if defined(MTK_AWDL_HAL)
		const auto &peer = sc->sc_awdl_peer;
		const uint64_t lastData = max(peer.lastDataAckUS, peer.lastDataRxUS);
		const uint64_t nowUS = now_ns / 1000;
		// While an AWDL peer has active unicast traffic, serve wildcard WCL
		// scans from cache so multi-second off-channel sweeps cannot break
		// AirDrop. Directed SSID/target scans and recovery sweeps still run.
		if (ic->ic_wcl_scan_requested && ic->ic_wcl_scan_cache_ok &&
		    ic->ic_if.if_link_state == LINK_STATE_UP && sc->sc_ns_state == IEEE80211_S_RUN &&
		    peer.active &&
		    (sc->sc_awdl_completions.dataInFlight > 0 ||
		     (lastData && nowUS >= lastData && nowUS - lastData < 5000000))) {
			++sc->sc_awdl_completions.bgScanDeferred;
			return EBUSY;
		}
#endif
		if (!explicit_ssid && mwx_traffic_active(sc, now_ns))
			return EBUSY;

		if (min_ns > 0) {
			if (sc->sc_last_bgscan_ns != 0 &&
			    now_ns - sc->sc_last_bgscan_ns < min_ns)
				return EBUSY;
			sc->sc_last_bgscan_ns = now_ns;
		}
	}

#if defined(MTK_AWDL_HAL)
	// Defer HW scan to sc_nswq whenever off-channel is active or an AWDL peer
	// BSS (bss_idx=1) needs on-demand teardown before MCU_CE_CMD_START_HW_SCAN.
	if (sc->sc_offchan.phase != Phase::Home ||
	    sc->sc_awdl_peer.bssMayExist || sc->sc_awdl_peer_busy) {
		sc->sc_offchan_bgscan = true;
		if (sc->sc_nswq != NULL)
			task_add(sc->sc_nswq, &sc->sc_offchan_task);
		return 0;
	}
#endif
	err = mt7921_mcu_hw_scan(sc, 1);
	if (err) {
		printf("%s: could not initiate scan\n", DEVNAME(sc));
		return err;
	}

	sc->sc_flags |= MWX_FLAG_BGSCAN;
	return 0;
}

void
mwx_bgscan_done(struct ieee80211com *ic,
    struct ieee80211_node_switch_bss_arg *arg, size_t arg_size)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (sc->sc_stopping) {
		free(arg, M_DEVBUF, arg_size);
		return;
	}
	free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
	sc->sc_bgscan_arg = arg;
	sc->sc_bgscan_arg_size = arg_size;
	task_add(sc->sc_nswq, &sc->sc_bgscan_done_task);
}

void
mwx_bgscan_done_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	int err = 0;
	int s = splnet();

	if (ic->ic_state != IEEE80211_S_RUN ||
	    (ic->ic_flags & IEEE80211_F_BGSCAN) == 0) {
		err = ENXIO;
		goto done;
	}

	/*
	 * net80211 queued a deauth for the current AP. Push it out on the
	 * current channel before switching; otherwise the AP keeps a stale
	 * session and rejects us (disassoc 8 / deauth 9) when we come back.
	 */
	mwx_start(&ic->ic_if);
	delay(30 * 1000);

	/*
	 * Remove installed crypto keys while we still have access to them.
	 * Once mwx_newstate() is entered ic_bss will already contain
	 * information about our next AP.
	 */
	sc->sc_assoc_gen++;
	if (ic->ic_flags & IEEE80211_F_RSNON) {
		struct ieee80211_key *k;

		if (ni->ni_pairwise_key.k_cipher != IEEE80211_CIPHER_NONE)
			(*ic->ic_delete_key)(ic, ni, &ni->ni_pairwise_key);

		for (unsigned id = 0; id < IEEE80211_GROUP_NKID; ++id) {
			k = &ic->ic_nw_keys[id];
			if (k->k_flags & (IEEE80211_KEY_GROUP | IEEE80211_KEY_IGTK))
				(*ic->ic_delete_key)(ic, ni, k);
		}

		ni->ni_port_valid = 0;
		ni->ni_flags &= ~IEEE80211_NODE_TXRXPROT;
		ni->ni_flags &= ~IEEE80211_NODE_TXMGMTPROT;
		ni->ni_flags &= ~IEEE80211_NODE_RXMGMTPROT;
		ni->ni_rsn_supp_state = RSNA_SUPP_INITIALIZE;
	}

	/*
	 * Hold an explicit reference across callback setup so releasing it
	 * runs ieee80211_node_switch_bss even if TX references already drained.
	 */
	ieee80211_ref_node(ni);
	ni->ni_unref_arg = sc->sc_bgscan_arg;
	ni->ni_unref_arg_size = sc->sc_bgscan_arg_size;
	ni->ni_unref_cb = ieee80211_node_switch_bss;
	sc->sc_bgscan_arg = NULL;
	sc->sc_bgscan_arg_size = 0;
	ieee80211_release_node(ic, ni);

 done:
	if (err) {
		free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
		sc->sc_bgscan_arg = NULL;
		sc->sc_bgscan_arg_size = 0;
	}
	splx(s);
}

int
mwx_set_key(struct ieee80211com *ic, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_setkey_task_arg *a;

	DPRINTF("%s: set_key: ni %p, k_id %d, k_flags %x k_cipher %d\n",
	    DEVNAME(sc), ni, k->k_id, k->k_flags, k->k_cipher);

	/*
	 * MT7921 does not reliably decrypt group-addressed frames with the
	 * GTK installed in hardware; those arrive without RXI_HWDEC and were
	 * dropped as wepfail (broadcast ARP / DHCP never reached the stack).
	 * Also set up the software crypto context for group keys so net80211
	 * can decrypt them itself. Group keys are RX-only for a station.
	 */
	/*
	 * Same fallback for the pairwise key: after a reassociation the chip
	 * sometimes stops decrypting unicast frames too. net80211 never
	 * encrypts TX in software, so this only affects RX.
	 */
	if (sc->sc_stopping || sc->sc_detaching)
		return ECANCELED;
	const bool integrity = (k->k_flags & IEEE80211_KEY_IGTK) != 0;
	if (integrity != !!ieee80211_is_bip_cipher(k->k_cipher) ||
	    (integrity ? (k->k_id != 4 && k->k_id != 5) : k->k_id > 3) ||
	    !k->k_len ||
	    k->k_len != ieee80211_cipher_keylen(k->k_cipher))
		return EINVAL;
	if (!(k->k_flags & IEEE80211_KEY_SWCRYPTO)) {
		int err = ieee80211_set_key(ic, ni, k);
		MWX_DEV_LOG(sc, "%s key id=%d cipher=%d sw crypto setup=%d\n",
		    integrity ? "integrity" : (k->k_flags & IEEE80211_KEY_GROUP) ? "group" : "pairwise",
		    k->k_id, k->k_cipher, err);
		if (err)
			return err;
	}

	/* A Connac2 data key TLV cannot represent a standalone IGTK. Verify
	 * group-addressed robust management frames in net80211 for all BIP suites. */
	if (integrity)
		return 0;

	if ((sc->sc_setkey_cur + 1) % nitems(sc->sc_setkey_arg) ==
	    sc->sc_setkey_tail)
		return ENOSPC;

	struct ieee80211_node *target = ni != NULL ? ni : ic->ic_bss;
	struct mwx_node *tmn = (struct mwx_node *)target;
	const int isGroup = (k->k_flags & IEEE80211_KEY_GROUP) != 0 ? 1 : 0;
	const unsigned kid = k->k_id & 7;

	a = &sc->sc_setkey_arg[sc->sc_setkey_cur];
	a->ni = target != NULL ? ieee80211_ref_node(target) : NULL;
	k->k_flags |= IEEE80211_KEY_PENDING;
	a->k = *k;
	a->k.k_priv = NULL; /* The async worker only owns the copied key bytes. */
	a->assoc_gen = sc->sc_assoc_gen;
	a->key_gen = tmn != NULL ?
	    __atomic_add_fetch(&tmn->key_gen[isGroup][kid], 1u, __ATOMIC_ACQ_REL) : 0;
	a->valid = true;
	sc->sc_setkey_cur = (sc->sc_setkey_cur + 1) % nitems(sc->sc_setkey_arg);
	task_add(sc->sc_nswq, &sc->sc_setkey_task);
	return EBUSY;
}

void
mwx_delete_key(struct ieee80211com *ic, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	DPRINTF("%s: delete_key: ni %p, k_id %d, k_flags %x k_cipher %d\n",
	    DEVNAME(sc), ni, k->k_id, k->k_flags, k->k_cipher);

	if (k->k_cipher == IEEE80211_CIPHER_NONE)
		return;
	if (!(k->k_flags & IEEE80211_KEY_IGTK))
		mt7921_mcu_sta_key_delete(sc, ni, k);
	else if (k->k_id == ic->ic_igtk_kid) {
		struct ieee80211_node *target = ni ? ni : ic->ic_bss;
		ic->ic_igtk_kid = 0;
		if (target && (target->ni_flags & IEEE80211_NODE_MFP)) {
			target->ni_port_valid = 0;
			target->ni_flags &= ~(IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT);
		}
	}
	/* release the software crypto context set up in mwx_set_key() */
	if (k->k_flags & IEEE80211_KEY_SWCRYPTO)
		ieee80211_delete_key(ic, ni, k);
}

/* All changes to the live key slots happen on the same workloop as
 * association and RX. A late reply from an old BSS or a replaced slot
 * must neither authorize the new peer nor tear down its connection. */
struct mwx_key_completion {
	struct mwx_softc *sc;
	struct ieee80211_node *ni;
	const struct ieee80211_key *key;
	uint32_t assoc_gen, key_gen;
	int status;
};

static void
mwx_finish_key_install(const struct mwx_key_completion &done)
{
	struct mwx_softc *sc = done.sc;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = done.ni;
	struct mwx_node *mn = (struct mwx_node *)ni;
	const struct ieee80211_key *k = done.key;
	const bool group = (k->k_flags & IEEE80211_KEY_GROUP) != 0;
	const unsigned kid = k->k_id;
	if (!ni || kid > 3 || done.assoc_gen != sc->sc_assoc_gen ||
	    sc->sc_stopping || sc->sc_detaching || ni != ic->ic_bss ||
	    ic->ic_state != IEEE80211_S_RUN ||
	    done.key_gen != __atomic_load_n(&mn->key_gen[group][kid], __ATOMIC_ACQUIRE))
		return;
	struct ieee80211_key *slot = group ? &ic->ic_nw_keys[kid] : &ni->ni_pairwise_key;
	if (slot->k_cipher != k->k_cipher || slot->k_id != kid ||
	    !(slot->k_flags & IEEE80211_KEY_PENDING))
		return;
	if (done.status) {
		MWX_DEV_LOG(sc, "key install failed id=%u cipher=%d rv=%d\n",
		    kid, k->k_cipher, done.status);
		ni->ni_port_valid = 0;
		ieee80211_set_link_state(ic, LINK_STATE_DOWN);
		ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
		return;
	}
	slot->k_flags &= ~IEEE80211_KEY_PENDING;
	mn->flags |= group ? MWX_NODE_FLAG_HAVE_GROUP_KEY : MWX_NODE_FLAG_HAVE_PAIRWISE_KEY;
	const unsigned required = MWX_NODE_FLAG_HAVE_PAIRWISE_KEY | MWX_NODE_FLAG_HAVE_GROUP_KEY;
	MWX_DEV_LOG(sc, "key add done id=%u cipher=%d node_flags=0x%x\n", kid, k->k_cipher, mn->flags);
	if ((mn->flags & required) != required || !ieee80211_rsn_keys_ready(ic, ni))
		return;
	if (ni->ni_flags & IEEE80211_NODE_MFP)
		ni->ni_flags |= IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT;
	ni->ni_assoc_fail = 0;
	if (!ni->ni_port_valid) {
		ni->ni_port_valid = 1;
		MWX_DEV_LOG(sc, "key add complete port valid node_flags=0x%x\n", mn->flags);
		ieee80211_set_link_state(ic, LINK_STATE_UP);
	}
}

void
mwx_setkey_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct mwx_setkey_task_arg *a;
	int s = splnet();

	while (sc->sc_setkey_tail != sc->sc_setkey_cur) {
		a = &sc->sc_setkey_arg[sc->sc_setkey_tail];
		struct ieee80211_node *ni = a->ni;
		struct ieee80211_key key = a->k;
		const uint32_t gen = a->assoc_gen;
		const uint32_t kgen = a->key_gen;
		const bool valid = a->valid;
		memset(a, 0, sizeof(*a));
		sc->sc_setkey_tail = (sc->sc_setkey_tail + 1) %
		    nitems(sc->sc_setkey_arg);
		if (valid && ni && gen == sc->sc_assoc_gen && !sc->sc_stopping && !sc->sc_detaching) {
			mwx_key_completion done = { sc, ni, &key, gen, kgen,
			    mt7921_mcu_sta_key_update(sc, ni, &key, gen, kgen) };
			auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
			if (ih && ih->workloop) {
				ih->workloop->runAction([](OSObject *, void *p, void *, void *, void *) -> IOReturn {
					mwx_finish_key_install(*static_cast<mwx_key_completion *>(p));
					return kIOReturnSuccess;
				}, ih, &done);
			} else {
				mwx_finish_key_install(done);
			}
		}
		explicit_bzero(&key, sizeof(key));
		if (ni != NULL)
			ieee80211_release_node(&sc->sc_ic, ni);
	}

	splx(s);
}

#if NBPFILTER > 0
void
mwx_radiotap_attach(struct mwx_softc *sc)
{
	bpfattach(&sc->sc_drvbpf, &sc->sc_ic.ic_if, DLT_IEEE802_11_RADIO,
	    sizeof(struct ieee80211_frame) + IEEE80211_RADIOTAP_HDRLEN);

	sc->sc_rxtap_len = sizeof sc->sc_rxtapu;
	sc->sc_rxtap.wr_ihdr.it_len = htole16(sc->sc_rxtap_len);
	sc->sc_rxtap.wr_ihdr.it_present = htole32(MWX_RX_RADIOTAP_PRESENT);

	sc->sc_txtap_len = sizeof sc->sc_txtapu;
	sc->sc_txtap.wt_ihdr.it_len = htole16(sc->sc_txtap_len);
	sc->sc_txtap.wt_ihdr.it_present = htole32(MWX_TX_RADIOTAP_PRESENT);
}
#endif

/*
 * Copy a TX frame into one freshly allocated cluster so the firmware sees a
 * single contiguous buffer. Experiment: the WFDMA stalled on the first DHCP
 * frame (a multi-mbuf chain) on MT7921.
 */
static struct mbuf *
mwx_tx_linearize(struct mbuf *m)
{
	size_t len = mbuf_pkthdr_len(m);
	struct mbuf *n;

	if (mbuf_next(m) == NULL || len == 0 || len > MCLBYTES * 2)
		return m;
	{
		static uint32_t lin_log_count;
		if (lin_log_count < 48) {
			struct mbuf *c;
			char chain[96];
			size_t off = 0;

			chain[0] = 0;
			for (c = m; c != NULL && off < sizeof(chain) - 12;
			    c = mbuf_next(c))
				off += snprintf(chain + off, sizeof(chain) - off,
				    "%zu%s@%p,", mbuf_len(c),
				    (mbuf_flags(c) & MBUF_EXT) ? "e" : "",
				    mbuf_data(c));
			MWX_LOG("tx linearize len=%zu chain=%s\n", len, chain);
			lin_log_count++;
		}
	}
	n = MCLGETL(NULL, M_DONTWAIT, len);
	if (n == NULL)
		return m;
	if (mbuf_next(n) != NULL) {
		m_freem(n);
		return m;
	}
	mbuf_setlen(n, len);
	mbuf_pkthdr_setlen(n, len);
	if (mbuf_copydata(m, 0, len, mtod(n, void *)) != 0) {
		m_freem(n);
		return m;
	}
	m_freem(m);
	return n;
}

#if defined(MTK_AWDL_HAL)
static uint32_t
mwx_awdl_rate_val(struct mwx_softc *sc, bool useHt, bool wide = false, uint8_t heMcs = 0)
{
	int rateKnob = 1;
	PE_parse_boot_argn("amtk_awdl_rate", &rateKnob, sizeof(rateKnob));
	if (rateKnob == 0)
		return (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 11;

	int htKnob = 1;
	PE_parse_boot_argn("amtk_awdl_ht", &htKnob, sizeof(htKnob));
	int vhtKnob = 1;
	PE_parse_boot_argn("amtk_awdl_vht", &vhtKnob, sizeof(vhtKnob));
	static const uint16_t kRungs[] = {
		(MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 11, /* 0:  6 Mbps OFDM */
		(MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 10, /* 1: 12 Mbps OFDM */
		(MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 9,  /* 2: 24 Mbps OFDM */
		(MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 13, /* 3: 36 Mbps OFDM */
		(MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 8,  /* 4: 48 Mbps OFDM */
		(MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 12, /* 5: 54 Mbps OFDM */
		(MT_PHY_TYPE_HT   << MT_TX_RATE_MODE_SHIFT) | 7,  /* 6: 65 Mbps HT 1SS MCS7 */
		(MT_PHY_TYPE_VHT  << MT_TX_RATE_MODE_SHIFT) | 8,  /* 7: 78 Mbps VHT 1SS MCS8 */
		(1U << MT_TX_RATE_NSS_SHIFT) | (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 5, /* 8: 104 Mbps VHT 2SS MCS5 */
		(1U << MT_TX_RATE_NSS_SHIFT) | (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 7, /* 9: 130 Mbps VHT 2SS MCS7 */
		(1U << MT_TX_RATE_NSS_SHIFT) | (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 8, /* 10: 156 Mbps VHT 2SS MCS8 */
		(1U << MT_TX_RATE_NSS_SHIFT) | (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 9, /* 11: 780 Mbps VHT80 2SS MCS9 */
	};
	uint8_t maxIdx = 5;
	if (useHt && htKnob != 0)
		maxIdx = (vhtKnob != 0) ? (wide ? 11 : 10) : 6;
	const uint8_t idx = sc->sc_awdl_rate_idx;
	if (heMcs >= 8 && idx > maxIdx && useHt && htKnob && vhtKnob) {
		const uint8_t mcs = 7 + idx - maxIdx;
		return (1U << MT_TX_RATE_NSS_SHIFT) | (MT_PHY_TYPE_HE_SU << MT_TX_RATE_MODE_SHIFT) |
		    (mcs < heMcs ? mcs : heMcs);
	}
	return kRungs[idx > maxIdx ? maxIdx : idx];
}

static void
mwx_awdl_rate_feedback(struct mwx_softc *sc, bool failed, bool wide = false, uint8_t heMcs = 0,
    bool ofdmOnly = false)
{
	if (!sc)
		return;
	const uint8_t maxRung = ofdmOnly ? 5 : (wide ? 11 : 10) + (heMcs >= 8 ? heMcs - 7 : 0);
	if (sc->sc_awdl_rate_idx > maxRung)
		sc->sc_awdl_rate_idx = maxRung;
	if (!failed) {
		sc->sc_awdl_rate_consec_fails = 0;
		sc->sc_awdl_rate_acks++;
		sc->sc_awdl_rate_window++;
		if (sc->sc_awdl_rate_window >= 16) {
			sc->sc_awdl_rate_window = 0;
			sc->sc_awdl_rate_fails = 0;
		}
		if (sc->sc_awdl_rate_hold > 0) {
			sc->sc_awdl_rate_hold--;
		} else if (sc->sc_awdl_rate_acks >= 8 && sc->sc_awdl_rate_idx < maxRung) {
			sc->sc_awdl_rate_idx++;
			sc->sc_awdl_rate_acks = 0;
			sc->sc_awdl_rate_fails = 0;
			sc->sc_awdl_rate_window = 0;
		}
	} else {
		sc->sc_awdl_rate_consec_fails++;
		sc->sc_awdl_rate_fails++;
		sc->sc_awdl_rate_window++;
		sc->sc_awdl_rate_acks = 0;
		const bool drop = (sc->sc_awdl_rate_consec_fails >= 3) ||
		    (sc->sc_awdl_rate_fails >= 4);
		if (drop && sc->sc_awdl_rate_idx > 0) {
			sc->sc_awdl_rate_idx--;
			sc->sc_awdl_rate_consec_fails = 0;
			sc->sc_awdl_rate_fails = 0;
			sc->sc_awdl_rate_window = 0;
			sc->sc_awdl_rate_hold = (sc->sc_awdl_rate_hold == 0) ? 16 :
			    ((sc->sc_awdl_rate_hold < 64) ? (sc->sc_awdl_rate_hold * 2) : 64);
		} else if (sc->sc_awdl_rate_window >= 16) {
			sc->sc_awdl_rate_window = 0;
			sc->sc_awdl_rate_fails = 0;
		}
	}
	sc->sc_awdl_completions.txRateIdx = sc->sc_awdl_rate_idx;
}
#endif

int
mwx_tx(struct mwx_softc *sc, struct mbuf *m, struct ieee80211_node *ni,
    bool doorbell, MwxAwdlTx awdlAnnouncement)
{
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mwx_txwi *mt;
	struct mt76_txwi *txp;
	int rv;
#ifdef AIRPORT_WCL
	struct ieee80211_frame *wcl_wh;
	bool wcl_data;
	unsigned wcl_ac;
#endif

	if ((mt = mwx_txwi_get(sc)) == NULL) {
		m_freem(m);
		return ENOBUFS;
	}
	m = mwx_tx_linearize(m);
	/* XXX DMA memory access without BUS_DMASYNC_PREWRITE */
	txp = mt->mt_desc;
	memset(txp, 0, sizeof(*txp));
	mt7921_mac_write_txwi(sc, m, ni, txp);
#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan_tag_pm) sc->sc_offchan_pm_index = mt->mt_idx;
	mt->mt_awdl_away = awdlAnnouncement != MwxAwdlTx::None && sc->sc_offchan.phase == Phase::Away ?
	    sc->sc_offchan.away : 0;
	mt->mt_awdl = awdlAnnouncement;
	mt->mt_awdl_visit = mt->mt_awdl_away ? sc->sc_offchan.managementVisit : 0;
	if (awdlAnnouncement == MwxAwdlTx::Data || awdlAnnouncement == MwxAwdlTx::GroupData)
		++sc->sc_awdl_completions.dataInFlight;
	else if (mt->mt_awdl_away)
		++sc->sc_offchan.awayMgmtInFlight;
	if (awdlAnnouncement == MwxAwdlTx::VerifiedService || awdlAnnouncement == MwxAwdlTx::Data)
		mt->mt_awdl_epoch = sc->sc_awdl_channel_epoch;
	else if (awdlAnnouncement == MwxAwdlTx::UnicastMI)
		mt->mt_awdl_epoch = ++sc->sc_awdl_completions.umiIssued;
	if (awdlAnnouncement != MwxAwdlTx::None) {
		const auto *header = mtod(m, const uint8_t *);
		const uint32_t sequence = (header[22] | (uint32_t(header[23]) << 8)) >> 4;
		const uint32_t txd1 = le32toh(txp->txwi[1]) & ~MT_TXD1_WLAN_IDX_MASK;
		uint32_t txd3 = le32toh(txp->txwi[3]);
		txd3 &= ~(MT_TXD3_REM_TX_COUNT_MASK | MT_TXD3_SEQ | MT_TXD3_PROTECT_FRAME);
		txp->txwi[7] &= ~htole32(MT_TXD7_HW_AMSDU);
		const bool unicast = (awdlAnnouncement == MwxAwdlTx::Data) && !(header[4] & 1);
		// Unicast MI uses the acknowledged, basic-rate management descriptor.
		const bool baAction = awdlAnnouncement == MwxAwdlTx::UnicastMI ||
		    awdlAnnouncement == MwxAwdlTx::LlwAction || awdlAnnouncement == MwxAwdlTx::BaAction ||
		    awdlAnnouncement == MwxAwdlTx::BaRequest;
		auto &peer = sc->sc_awdl_peer;
		const bool onHome = sc->sc_offchan.phase == Phase::Home;
		const uint8_t peerChan = onHome ? sc->sc_awdl_tx_channel : mt->mt_awdl_away;
		const bool dedicated = peerChan && (unicast || baAction) && sc->sc_awdl_dev_active &&
		    peer.usableOnChannel(header + 4, peerChan, sc->sc_offchan.enabled,
		        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code);
		const bool qosTidZero = unicast && header[0] == 0x88 && mbuf_pkthdr_len(m) >= 26 &&
		    header[24] == 0 && header[25] == 0;
		const bool llw7 = dedicated && unicast && header[0]==0x88 && mbuf_len(m)>=26 &&
		    header[24]==7 && !header[25] && MtkAwdl::isLLWData(header,mbuf_len(m));
		const bool ba7 = llw7 && peer.llw.tx.active() && peer.llw.tx.firmwareMayExist &&
		    onHome && peerChan==peer.llw.channel;
		if (llw7) {
			mt->mt_llw7 = true;
			++peer.llw.tx.inFlight;
		}
		if (unicast) {
			txd3 &= ~MT_TXD3_NO_ACK;
			const MwxAwdlPeer::ChannelWidth width = dedicated ? peer.width : MwxAwdlPeer::ChannelWidth{};
			const uint8_t channel = onHome ? sc->sc_awdl_tx_channel : mt->mt_awdl_away;
			// When dedicated onHome, usableOnChannel already guarantees exact matching width
			// (e.g. peer installed on 149/80 reused on 36/80 or 157/80), so firmware RA works
			// natively on home without falling back to fixed-rate / non-aggregated OFDM.
			const bool onActivePeerChan = dedicated &&
			    (onHome || (peer.channel == channel && sc->sc_offchan.normalSwitch && channel >= 36));
			const uint8_t heMcs = onActivePeerChan ? sc->sc_awdl_he.fixedMcs : 0;
			// Exclude sparse LLW probes from rate selection for bulk AWDL traffic.
			const bool llwControl = MtkAwdl::isLLWControl(header, mbuf_len(m));
			if (dedicated && llwControl && sc->sc_hwtype == MWX_HW_MT7922 &&
			    sc->sc_awdl_completions.llwNegotiation.request(header,mbuf_len(m),mwx_now_us())) {
				txp->txwi[5] &= ~htole32(MT_TXD5_PID);
				txp->txwi[5] |= htole32(MT_TXD5_TX_STATUS_HOST | MtkAwdl::llwTxStatusPid);
			}
			constexpr uint32_t basicRate = (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 11;
			const uint32_t rateVal = llwControl ? basicRate : mwx_awdl_rate_val(sc, channel >= 36,
			    width.code == CMD_CBW_80MHZ && sc->sc_capa.num_streams >= 2, heMcs);
			const uint32_t mode = (rateVal & MT_TX_RATE_MODE_MASK) >> MT_TX_RATE_MODE_SHIFT;
			// Off-channel CH_SWITCH_SCAN_BYPASS_DPD keeps BSS_0 width in firmware RA,
			// so drive non-normal off-channel and cross-channel 20 MHz A-MPDUs with fixed BW + rate.
			const bool useFixedBa = sc->sc_awdl_fixed_ba || !onActivePeerChan;
			txd3 = MwxAwdlPeer::dataBaFlags(txd3, dedicated, peer.ba, qosTidZero, mode, useFixedBa);
			if (ba7) {
				txd3 &= ~MT_TXD3_BA_DISABLE;
				++sc->sc_awdl_completions.llwBa.aggregated;
			}
			if (!ba7 && MwxAwdlPeer::fixedBaRate(txd3, useFixedBa)) {
				txp->txwi[2] |= htole32(MT_TXD2_FIX_RATE);
				txp->txwi[6] = htole32(MwxAwdlPeer::fixedDataRate(rateVal, width));
			} else {
				txp->txwi[2] &= ~htole32(MT_TXD2_FIX_RATE);
				txp->txwi[6] = 0;
			}
			if (!ba7 && !(txd3 & MT_TXD3_BA_DISABLE)) {
				mt->mt_awdl_aggregate = true;
				++peer.ba.inFlight;
				++sc->sc_awdl_completions.peerTxSampleRequests;
				if (sc->sc_awdl_tx_amsdu && peer.ba.amsdu && onHome && channel >= 36)
					txp->txwi[7] |= htole32(MT_TXD7_HW_AMSDU);
				if ((++sc->sc_awdl_txs_sampling & 15) == 1) {
					txp->txwi[5] &= ~htole32(MT_TXD5_PID);
					txp->txwi[5] |= htole32(MT_TXD5_TX_STATUS_HOST | MtkAwdl::awdlTxStatusPid);
				}
			}
		} else if (baAction) {
			txd3 &= ~(MT_TXD3_NO_ACK | MT_TXD3_SN_VALID);
			txd3 |= MT_TXD3_BA_DISABLE;
			constexpr uint32_t rate6Mbps = (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 11;
			txp->txwi[2] |= htole32(MT_TXD2_FIX_RATE);
			txp->txwi[6] = htole32(MT_TXD6_FIXED_BW |
			    ((rate6Mbps << MT_TXD6_TX_RATE_SHIFT) & MT_TXD6_TX_RATE_MASK));
		} else {
			txd3 |= MT_TXD3_NO_ACK;
			const uint32_t ofdm6 = (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 11;
			txp->txwi[2] |= htole32(MT_TXD2_FIX_RATE);
			txp->txwi[6] = htole32(MT_TXD6_FIXED_BW |
			    ((ofdm6 << MT_TXD6_TX_RATE_SHIFT) & MT_TXD6_TX_RATE_MASK));
		}
		// Once BA seeds WTBL, its TID sequence remains authoritative even
		// when a rate fallback temporarily disables aggregation.
		txd3 = MwxAwdlPeer::txSequenceFlags(txd3, sequence,
		    baAction || ba7 || (dedicated && qosTidZero && peer.ba.hardwareSequence));
		txd3 |= (unicast || baAction ? 7u : 1u) << MT_TXD3_REM_TX_COUNT_SHIFT;
		uint16_t wcid = sc->sc_vif.vif_mn.wcid;
		if (dedicated) {
			wcid = MwxAwdlPeer::wcid;
			mt->mt_awdl_peer = true;
			++sc->sc_awdl_peer.inFlight;
		}
		uint32_t awdlTxd1 = txd1 | (wcid & MT_TXD1_WLAN_IDX_MASK);
		if (sc->sc_awdl_dev_active) {
			awdlTxd1 = (awdlTxd1 & ~MT_TXD1_OWN_MAC_MASK) |
			    ((uint32_t(HW_BSSID_1) << MT_TXD1_OWN_MAC_SHIFT) & MT_TXD1_OWN_MAC_MASK);
		}
		txp->txwi[1] = htole32(awdlTxd1);
		txp->txwi[3] = htole32(txd3);
		if (unicast && (mt->mt_awdl_aggregate || !sc->sc_awdl_last_peer_txd_valid)) {
			for (unsigned i = 0; i < 8; ++i)
				sc->sc_awdl_last_peer_txd[i] = le32toh(txp->txwi[i]);
			sc->sc_awdl_last_peer_txd_valid = true;
		}
	} else if (ni && ni == sc->sc_ic.ic_bss &&
	    !(le32toh(txp->txwi[2]) & MT_TXD2_MULTICAST) &&
	    (!sc->sc_awdl_last_infra_txd_valid || !(le32toh(txp->txwi[3]) & MT_TXD3_BA_DISABLE))) {
		const auto *wh = mtod(m, const struct ieee80211_frame *);
		if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
		    !(wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_NODATA)) {
			for (unsigned i = 0; i < 8; ++i)
				sc->sc_awdl_last_infra_txd[i] = le32toh(txp->txwi[i]);
			sc->sc_awdl_last_infra_txd_valid = true;
		}
	}
#else
	(void)awdlAnnouncement;
#endif

#ifdef AIRPORT_WCL
	/* Per access category data counters for macOS's link quality. */
	wcl_wh = mtod(m, struct ieee80211_frame *);
	wcl_data = (wcl_wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
	    !(wcl_wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_NODATA);
	wcl_ac = ieee80211_has_qos(wcl_wh) ?
	    ieee80211_wcl_ac(ieee80211_get_qos(wcl_wh) & IEEE80211_QOS_TID) : EDCA_AC_BE;
#endif
	rv = mwx_txwi_enqueue(sc, mt, m);
	if (rv != 0) {
		/* Mapping failed before ownership reached the TXWI. */
		m_freem(m);
		mwx_txwi_put(sc, mt);
		return rv;
	}
#ifdef AIRPORT_WCL
	if (wcl_data)
		++sc->sc_ic.ic_wcl_tx_packets[wcl_ac];
#endif

	static uint32_t tx_log_count;
	if (tx_log_count < 32) {
		MWX_DEV_LOG(sc, "tx frame wcid=%u pid=%d len=%zu\n",
		    mn->wcid, mt->mt_idx, mbuf_pkthdr_len(m));
		MWX_DEV_LOG(sc,
		    "txwi %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    txp->txwi[0], txp->txwi[1], txp->txwi[2], txp->txwi[3],
		    txp->txwi[4], txp->txwi[5], txp->txwi[6], txp->txwi[7]);
		MWX_DEV_LOG(sc,
		    "tx desc msdu=%u/%u/%u/%u len=%u/%u/%u/%u\n",
		    txp->msdu_id[0], txp->msdu_id[1], txp->msdu_id[2],
		    txp->msdu_id[3], txp->ptr[0].len0, txp->ptr[0].len1,
		    txp->ptr[1].len0, txp->ptr[1].len1);
		tx_log_count++;
	}

#if defined(MTK_AWDL_HAL)
	if (awdlAnnouncement == MwxAwdlTx::VerifiedService)
		mt->mt_awdl_queue_time = mach_absolute_time();
#endif
	rv = mwx_dma_txwi_enqueue(sc, &sc->sc_txq, mt, doorbell);
	if (rv != 0)
		mwx_txwi_put(sc, mt);
	return rv;
}

int
mwx_send_null_pm(struct mwx_softc *sc, int pwr_mgmt)
{
	struct ieee80211_node *ni = sc->sc_ic.ic_bss;
	struct mbuf *m;
	struct ieee80211_frame *wh;

	if (sc->sc_ic.ic_state != IEEE80211_S_RUN || ni == NULL)
		return -1;

	m = m_gethdr(M_DONTWAIT, MT_DATA);
	if (m == NULL)
		return -1;

	mbuf_setlen(m, sizeof(struct ieee80211_frame));
	mbuf_pkthdr_setlen(m, sizeof(struct ieee80211_frame));

	wh = mtod(m, struct ieee80211_frame *);
	memset(wh, 0, sizeof(*wh));
	wh->i_fc[0] = IEEE80211_FC0_TYPE_DATA | IEEE80211_FC0_SUBTYPE_NODATA;
	wh->i_fc[1] = IEEE80211_FC1_DIR_TODS;
	if (pwr_mgmt)
		wh->i_fc[1] |= IEEE80211_FC1_PWR_MGT;

	IEEE80211_ADDR_COPY(wh->i_addr1, ni->ni_bssid);
	IEEE80211_ADDR_COPY(wh->i_addr2, sc->sc_ic.ic_myaddr);
	IEEE80211_ADDR_COPY(wh->i_addr3, ni->ni_bssid);

	return mwx_tx(sc, m, ni, true);
}

/* Hand one received MPDU to net80211. */
static void
mwx_rx_deliver(struct mwx_softc *sc, struct mbuf *m, struct ieee80211_rxinfo *rxi,
    struct mbuf_list *ml)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
	struct ieee80211_node *ni;

	/* grab a reference to the source node */
	ni = ieee80211_find_rxnode(ic, wh);

	if (ic->ic_max_rssi && rxi->rxi_rssi < 0)
		rxi->rxi_rssi = mwx_dbm_to_rssi(rxi->rxi_rssi);

#if MTK_PERF
	mp_add(mp_rx_mpdu);
	mp_add(mp_rx_mpdu_bytes, mbuf_pkthdr_len(m));
#endif
#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan.enabled && ic->ic_state == IEEE80211_S_RUN &&
	    (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
	    (wh->i_fc[1] & IEEE80211_FC1_DIR_MASK) == IEEE80211_FC1_DIR_FROMDS &&
	    !(wh->i_addr1[0] & 1) && ic->ic_bss && ni == ic->ic_bss &&
	    IEEE80211_ADDR_EQ(wh->i_addr2, ic->ic_bss->ni_bssid))
		sc->sc_offchan.noteInfraData(uint32_t(mbuf_pkthdr_len(m)), mwx_now_us());
#endif
	/* send the frame to the 802.11 layer */
	ieee80211_inputm(ifp, m, ni, rxi, ml);

	/* node is no longer needed */
	ieee80211_release_node(ic, ni);
}

/*
 * RX A-MSDU reassembly helpers (mwx_amsdu_*) adapted from YYavicWiFi by
 * yusufcanyavic (https://github.com/yusufcanyavic/YYavicWiFi, GPL-3.0-or-later).
 *
 * RX A-MSDU: deliver the collected subframes as one A-MSDU MPDU
 * (802.11 header of the first, then every subframe padded to 4 bytes but
 * the last), as it was sent over the air. One subframe goes as it is.
 */
static void
mwx_amsdu_flush(struct mwx_softc *sc, struct mbuf_list *ml)
{
	int n = sc->sc_amsdu_n, i;
	u_int hl = sc->sc_amsdu_hdrlen;
	size_t total, off;
	struct mbuf *nm = NULL;
	unsigned int chunks = 0;

	if (n == 0)
		return;
#if MTK_PERF
	mp_add(mp_rx_amsdu_flush);
#endif
	sc->sc_amsdu_n = 0;
	if (n == 1) {
		mwx_rx_deliver(sc, sc->sc_amsdu_sub[0], &sc->sc_amsdu_rxi, ml);
		sc->sc_amsdu_sub[0] = NULL;
		return;
	}
	total = hl;
	for (i = 0; i < n; i++)
		total += i < n - 1 ? ((sc->sc_amsdu_len[i] + 3) & ~3U) : sc->sc_amsdu_len[i];

	if (mbuf_allocpacket(MBUF_DONTWAIT, total, &chunks, &nm) != 0 || nm == NULL) {
#if MTK_PERF
		mp_add(mp_rx_amsdu_alloc_fail);
#endif
		/* If allocation failed under memory pressure, deliver subframe 0 directly */
		mwx_rx_deliver(sc, sc->sc_amsdu_sub[0], &sc->sc_amsdu_rxi, ml);
		sc->sc_amsdu_sub[0] = NULL;
		for (i = 1; i < n; i++) {
			m_freem(sc->sc_amsdu_sub[i]);
			sc->sc_amsdu_sub[i] = NULL;
		}
		return;
	}

	/*
	 * mbuf_allocpacket reserves capacity but leaves each segment length at zero.
	 * copyback only grows the tail, so initialize lengths throughout the chain
	 * before copying. Otherwise, net80211 rejects the empty head as a short frame
	 * before BA reordering. See Apple XNU bsd/kern/kpi_mbuf.c::mbuf_copyback
	 * at commit f6217f891ac0bb64f3d375211650a4c1ff8ca1ea.
	 */
	{
		size_t remaining = total;
		for (struct mbuf *seg = nm; seg != NULL; seg = mbuf_next(seg)) {
			size_t capacity = mbuf_len(seg) + mbuf_trailingspace(seg);
			size_t used = remaining < capacity ? remaining : capacity;
			mbuf_setlen(seg, used);
			remaining -= used;
		}
		if (remaining != 0 || mbuf_len(nm) < hl)
			goto copy_failed;
	}
	mbuf_pkthdr_setlen(nm, total);

	if (mbuf_next(nm) == NULL) {
		uint8_t *dst = mtod(nm, uint8_t *);
		memcpy(dst, mtod(sc->sc_amsdu_sub[0], uint8_t *), hl);
		off = hl;
		for (i = 0; i < n; i++) {
			struct mbuf *sm = sc->sc_amsdu_sub[i];
			u_int len = sc->sc_amsdu_len[i];

			if (mbuf_copydata(sm, hl, len, dst + off) != 0)
				goto copy_failed;
			off += len;
			if (i < n - 1) {
				u_int pad = ((len + 3) & ~3U) - len;
				memset(dst + off, 0, pad);
				off += pad;
			}
			m_freem(sm);
			sc->sc_amsdu_sub[i] = NULL;
		}
	} else {
		static const uint8_t zero_pad[4] = { 0, 0, 0, 0 };
#if MTK_PERF
		mp_add(mp_rx_amsdu_chain);
#endif
		if (mbuf_copyback(nm, 0, hl, mtod(sc->sc_amsdu_sub[0], uint8_t *), MBUF_DONTWAIT) != 0)
			goto copy_failed;
		off = hl;
		for (i = 0; i < n; i++) {
			struct mbuf *sm = sc->sc_amsdu_sub[i];
			u_int len = sc->sc_amsdu_len[i];
			uint8_t smbuf[2048];

			if (len <= sizeof(smbuf)) {
				if (mbuf_copydata(sm, hl, len, smbuf) != 0 ||
				    mbuf_copyback(nm, off, len, smbuf, MBUF_DONTWAIT) != 0)
					goto copy_failed;
			} else {
				size_t copied = 0;
				while (copied < len) {
					size_t cur = len - copied;
					if (cur > sizeof(smbuf))
						cur = sizeof(smbuf);
					if (mbuf_copydata(sm, hl + copied, cur, smbuf) != 0 ||
					    mbuf_copyback(nm, off + copied, cur, smbuf, MBUF_DONTWAIT) != 0)
						goto copy_failed;
					copied += cur;
				}
			}
			off += len;
			if (i < n - 1) {
				u_int pad = ((len + 3) & ~3U) - len;
				if (pad > 0) {
					if (mbuf_copyback(nm, off, pad, zero_pad, MBUF_DONTWAIT) != 0)
						goto copy_failed;
					off += pad;
				}
			}
			m_freem(sm);
			sc->sc_amsdu_sub[i] = NULL;
		}
	}
	mwx_rx_deliver(sc, nm, &sc->sc_amsdu_rxi, ml);
	return;

copy_failed:
#if MTK_PERF
	mp_add(mp_rx_amsdu_copy_fail);
#endif
	m_freem(nm);
	for (i = 0; i < n; i++) {
		if (sc->sc_amsdu_sub[i] != NULL)
			m_freem(sc->sc_amsdu_sub[i]);
		sc->sc_amsdu_sub[i] = NULL;
	}
}

/* Wait for subframes across batches using elapsed time, independent of MCU/TX events.
 * The timer and RX processing share the main workloop gate. Arm at batch end
 * as needed; stale callbacks are harmless after completion, and a new aggregate
 * gets its full wait from the last subframe timestamp. The 2 ms threshold is a
 * minimum wait for incomplete aggregates; gate contention can delay callbacks.
 */
#define MWX_AMSDU_TIMEOUT_MS 2

static void
mwx_amsdu_purge(struct mwx_softc *sc)
{
	timeout_del(&sc->sc_amsdu_to);
#if MTK_PERF
	mp_add(mp_rx_amsdu_purge_sub, sc->sc_amsdu_n);
	sc->sc_amsdu_cross_batch = false;
#endif
	for (int i = 0; i < sc->sc_amsdu_n; i++) {
		m_freem(sc->sc_amsdu_sub[i]);
		sc->sc_amsdu_sub[i] = NULL;
	}
	sc->sc_amsdu_n = 0;
	sc->sc_amsdu_last_ticks = 0;
}

static void
mwx_amsdu_purge_synced(struct mwx_softc *sc)
{
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;
	if (ih && ih->workloop) {
		ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
			mwx_amsdu_purge(static_cast<struct mwx_softc *>(arg));
			return kIOReturnSuccess;
		}, ih, sc);
	} else {
		mwx_amsdu_purge(sc);
	}
}

static void
mwx_amsdu_arm(struct mwx_softc *sc, struct mbuf_list *ml, int msec)
{
	if (!timeout_add_msec(&sc->sc_amsdu_to, msec)) {
#if MTK_PERF
		mp_add(mp_rx_amsdu_timer_fail);
#endif
		/* If scheduling fails, deliver the partial aggregate rather than hold it indefinitely. */
		mwx_amsdu_flush(sc, ml);
	}
}

static void
mwx_amsdu_schedule(struct mwx_softc *sc, struct mbuf_list *ml)
{
	if (sc->sc_detaching || sc->sc_suspended ||
		!(sc->sc_ic.ic_if.if_flags & IFF_RUNNING)) {
		mwx_amsdu_purge(sc);
		return;
	}
	if (sc->sc_amsdu_n == 0)
		return;

#if MTK_PERF
	sc->sc_amsdu_cross_batch = true;
#endif
	if (!timeout_pending(&sc->sc_amsdu_to))
		mwx_amsdu_arm(sc, ml, MWX_AMSDU_TIMEOUT_MS);
}

static void
mwx_amsdu_timeout(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct mbuf_list ml = MBUF_LIST_INITIALIZER();
	uint64_t elapsed_ns = 0;
	const uint64_t limit_ns = MWX_AMSDU_TIMEOUT_MS * 1000000ULL;

	if (sc->sc_detaching || sc->sc_suspended ||
		!(sc->sc_ic.ic_if.if_flags & IFF_RUNNING)) {
		mwx_amsdu_purge(sc);
		return;
	}
	if (sc->sc_amsdu_n == 0)
		return;
	absolutetime_to_nanoseconds(mach_absolute_time() - sc->sc_amsdu_last_ticks,
		&elapsed_ns);
	if (elapsed_ns < limit_ns) {
		mwx_amsdu_arm(sc, &ml, (int)((limit_ns - elapsed_ns + 999999) / 1000000));
	} else {
#if MTK_PERF
		mp_add(mp_rx_amsdu_timer_flush);
#endif
		mwx_amsdu_flush(sc, &ml);
	}
	if (!ml_empty(&ml))
		if_input(&sc->sc_ic.ic_if, &ml);
}

/* RX A-MSDU: collect one hardware-split subframe (see fill_rx). */
static void
mwx_amsdu_add(struct mwx_softc *sc, struct mbuf *m, struct ieee80211_rxinfo *rxi,
    struct mbuf_list *ml)
{
	struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
	int fmt = (rxi->rxi_flags & MWX_RXI_AMSDU_MASK) >> MWX_RXI_AMSDU_SHIFT;
	uint16_t seq = letoh16(*(uint16_t *)wh->i_seq) >> IEEE80211_SEQ_SEQ_SHIFT;
	uint8_t tid = ieee80211_has_qos(wh) ?
	    (ieee80211_get_qos(wh) & IEEE80211_QOS_TID) : 0;
	u_int hl = ieee80211_get_hdrlen(wh);

#if MTK_PERF
	mp_add(mp_rx_amsdu_sub);
	mp_add(mp_rx_amsdu_sub_bytes, mbuf_pkthdr_len(m));
#endif
	rxi->rxi_flags &= ~MWX_RXI_AMSDU_MASK;
	if (sc->sc_amsdu_n > 0 &&
	    (fmt == MT_RXD4_FIRST_AMSDU_FRAME || seq != sc->sc_amsdu_seq ||
	     tid != sc->sc_amsdu_tid || hl != sc->sc_amsdu_hdrlen ||
	     !IEEE80211_ADDR_EQ(wh->i_addr2, sc->sc_amsdu_ta))) {
		mwx_amsdu_flush(sc, ml);
	}
	if (sc->sc_amsdu_n == MWX_AMSDU_MAX_SUB) {
		mwx_amsdu_flush(sc, ml);
	}
	sc->sc_amsdu_last_ticks = mach_absolute_time();
	if (sc->sc_amsdu_n == 0) {
#if MTK_PERF
		sc->sc_amsdu_cross_batch = false;
#endif
		sc->sc_amsdu_seq = seq;
		sc->sc_amsdu_tid = tid;
		sc->sc_amsdu_hdrlen = hl;
		IEEE80211_ADDR_COPY(sc->sc_amsdu_ta, wh->i_addr2);
		sc->sc_amsdu_rxi = *rxi;
	}
	sc->sc_amsdu_sub[sc->sc_amsdu_n] = m;
	sc->sc_amsdu_len[sc->sc_amsdu_n] = (uint16_t)(mbuf_len(m) - hl);	/* one RX buffer */
	sc->sc_amsdu_n++;
#if MTK_PERF
	if (fmt == MT_RXD4_LAST_AMSDU_FRAME && sc->sc_amsdu_cross_batch)
		mp_add(mp_rx_amsdu_cross_batch_complete);
#endif
	if (fmt == MT_RXD4_LAST_AMSDU_FRAME)
		mwx_amsdu_flush(sc, ml);
}

#if defined(MTK_AWDL_HAL)
static bool
mwx_offchan_split(struct mwx_softc *sc, mbuf_t m, uint8_t channel)
{
	const uint8_t bssid[] = {0, 0x25, 0, 0xff, 0x94, 0x73};
	auto *frame = mtod(m, uint8_t *);
	const size_t n = mbuf_len(m);
	if (channel != sc->sc_offchan.away || n < 26 || frame[0] != 0x88 ||
	    (frame[1] & 3) || memcmp(frame + 16, bssid, 6)) return false;
	++sc->sc_offchan.rx;
	const size_t hdr = 26 + ((frame[1] & IEEE80211_FC1_ORDER) ? 4 : 0);
	// fill_rx already removed the RXD pad and trimmed the payload to the subframe length.
	if (n >= hdr + 14 && !(frame[1] & 0x44) && !memcmp(frame + 10, frame + hdr + 6, 6)) {
		if (!(frame[hdr] & 1)) {
			if (memcmp(frame + hdr, sc->sc_awdl_mac, 6)) {
				m_freem(m);
				return true;
			}
			++sc->sc_offchan.localDataRx;
			sc->sc_offchan.noteAwayPeerRx(channel, frame + 10);
			sc->sc_offchan.noteAwayData(channel, frame + 10, mwx_now_us());
		}
		memcpy(frame + 4, frame + hdr, 6);
		frame[0] = 0x08;
		frame[1] &= ~IEEE80211_FC1_ORDER;
		memmove(frame + hdr + 14 - 24, frame, 24);
		m_adj(m, hdr + 14 - 24);
		mwx_awdl_rx_deliver(sc, m, channel);
	} else {
		m_freem(m);
	}
	return true;
}

#endif

void
mwx_rx(struct mwx_softc *sc, struct mbuf *m, struct mbuf_list *ml)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct ieee80211_frame *wh;
	struct ieee80211_rxinfo rxi = { 0 };
	int rv;

#if MTK_PERF
	mp_add(mp_rx_normal);
	mp_add(mp_rx_normal_bytes, mbuf_pkthdr_len(m));
#endif
#if defined(MTK_AWDL_HAL)
	sc->sc_awdl_last_pkt_rxv0 = 0;
#endif
	rv = mt7921_mac_fill_rx(sc, m, &rxi);
	if (rv != 0) {
		if (sc->sc_rx_fill_fail < 32) {
			MWX_DEV_LOG(sc,
			    "rx fill failed rv=%d len=%zu fail_count=%u\n",
			    rv, mbuf_len(m), sc->sc_rx_fill_fail + 1);
		}
#if MTK_PERF
		mp_add(mp_rx_fill_drop);
#endif
		sc->sc_rx_fill_fail++;
		ifp->if_ierrors++;
		m_freem(m);
		return;
	}

#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan.foreignReceiver(rxi.rxi_chan, mtod(m, const uint8_t *), mbuf_len(m),
	    sc->sc_awdl_mac)) {
		m_freem(m);
		return;
	}
#endif
	if (rxi.rxi_flags & MWX_RXI_AMSDU_MASK) {	/* RX A-MSDU subframe */
#if defined(MTK_AWDL_HAL)
		if (mwx_awdl_amsdu_rx(sc, m, &rxi))
			return;
#endif
		mwx_amsdu_add(sc, m, &rxi, ml);
		return;
	}
	wh = mtod(m, struct ieee80211_frame *);
#if defined(MTK_AWDL_HAL)
	{
		static const uint8_t awdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
		if (mtk_awdl_diagnostics_enabled() && mbuf_len(m) >= sizeof(*wh) &&
		    (wh->i_fc[0] == 0x08 || wh->i_fc[0] == 0x88) &&
		    !(wh->i_fc[1] & 3) && !memcmp(wh->i_addr3, awdlBssid, sizeof(awdlBssid))) {
			auto &v = sc->sc_offchan;
			if (v.phase == Phase::Away && v.away == rxi.rxi_chan) {
				++v.rx;
				if (IEEE80211_ADDR_EQ(wh->i_addr1, sc->sc_awdl_mac)) {
					++v.localDataRx;
					const bool wokeTx = v.noteAwayPeerRx(v.away, wh->i_addr2);
					v.noteAwayData(v.away, wh->i_addr2, mwx_now_us());
					if (wokeTx) mtkAwdlTxCompleted(sc->sc_awdl_controller);
				}
			}
			if (v.enabled && (v.phase == Phase::Home || v.phase == Phase::Entering) &&
			    rxi.rxi_chan == sc->sc_awdl_tx_channel && IEEE80211_ADDR_EQ(wh->i_addr1, sc->sc_awdl_mac) &&
			    (!v.hasOwner || v.matchesOwner(wh->i_addr2))) {
				v.noteHomeActivity(mwx_now_us());
				if (v.phase == Phase::Entering && !v.suppressHomeBusyBlock &&
				    v.sessionMode != MtkAwdl::SessionMode::OffChannelSession)
					mwx_offchan_cancel(sc);
			}
			mwx_awdl_rx_data(sc, m, rxi.rxi_chan);
			return;
		}
		if (mbuf_len(m) >= 20 && wh->i_fc[0] == 0x84 && mwx_awdl_rx_ba_bar(sc, m, rxi.rxi_chan)) {
			m_freem(m);
			return;
		}
		const bool isAction = mbuf_len(m) >= sizeof(*wh) &&
		    (wh->i_fc[0] & (IEEE80211_FC0_TYPE_MASK | IEEE80211_FC0_SUBTYPE_MASK)) ==
		    (IEEE80211_FC0_TYPE_MGT | IEEE80211_FC0_SUBTYPE_ACTION);
		if (isAction && mwx_awdl_ba_rx(sc, m, rxi.rxi_chan)) {
			m_freem(m);
			return;
		}
		if (isAction && mtk_awdl_diagnostics_enabled()) {
			static const uint8_t signature[5] = {127, 0x00, 0x17, 0xf2, 8};
			uint8_t action[7];
			if (mbuf_pkthdr_len(m) >= sizeof(*wh) + sizeof(action) &&
			    mbuf_copydata(m, sizeof(*wh), sizeof(action), action) == 0 &&
			    memcmp(action, signature, sizeof(signature)) == 0) {
				uint32_t count = __atomic_add_fetch(&sc->sc_awdl_diag_frames,
				    1, __ATOMIC_RELAXED);
				if (count <= 8 || (count && (count & (count - 1)) == 0))
					MWX_DEV_LOG(sc, "AWDL diag: action RX count=%u subtype=%u channel=%u rssi=%d\n",
					    count, action[6], rxi.rxi_chan, rxi.rxi_rssi);
				mwx_awdl_diag_observe_action(sc, m, rxi.rxi_chan);
				mwx_awdl_observe_he(sc, m, rxi.rxi_chan);
				bool wokeAwayTx = false;
				if (sc->sc_offchan.phase == Phase::Away && sc->sc_offchan.away == rxi.rxi_chan) {
					++sc->sc_offchan.rx;
					++sc->sc_offchan.actionRx;
					wokeAwayTx = sc->sc_offchan.noteAwayPeerRx(rxi.rxi_chan, wh->i_addr2);
				}
				mtkAwdlObserveAction(sc->sc_awdl_controller, m, rxi.rxi_chan, rxi.rxi_rssi);
				if (wokeAwayTx) mtkAwdlTxCompleted(sc->sc_awdl_controller);
				m_freem(m);
				return;
			}
		}
	}
#endif
	/* Only a non-AMSDU data frame from the same TA ends a pending A-MSDU;
	 * beacons/mgmt/control frames must not split it into ba_below drops. */
	if (sc->sc_amsdu_n > 0 &&
	    (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
	    IEEE80211_ADDR_EQ(wh->i_addr2, sc->sc_amsdu_ta))
		mwx_amsdu_flush(sc, ml);
	if (sc->sc_rx_delivered < 32) {
		uint8_t type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
		uint8_t subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;

		MWX_DEV_LOG(sc,
		    "rx frame delivered type=0x%02x subtype=0x%02x chan=%u rssi=%d len=%zu\n",
		    type, subtype, rxi.rxi_chan, rxi.rxi_rssi, mbuf_len(m));
	}
	{
		static uint32_t rx_run_log_count;
		uint8_t type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
		uint8_t subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;

		if (rx_run_log_count < 48 &&
		    (type == IEEE80211_FC0_TYPE_DATA ||
		    (ic->ic_state == IEEE80211_S_RUN &&
		    (rxi.rxi_flags & IEEE80211_RXI_HWDEC)))) {
			MWX_DEV_LOG(sc,
			    "rx run frame state=%d fc=%02x/%02x type=0x%02x subtype=0x%02x rxi_flags=0x%x chan=%u rssi=%d len=%zu\n",
			    ic->ic_state, wh->i_fc[0], wh->i_fc[1], type, subtype,
			    rxi.rxi_flags, rxi.rxi_chan, rxi.rxi_rssi, mbuf_len(m));
			rx_run_log_count++;
		}
	}
	sc->sc_rx_delivered++;
	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_CTL) {
		mwx_rx_ctl_cnt++;
		if ((wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK) ==
		    IEEE80211_FC0_SUBTYPE_BAR)
			mwx_rx_bar_cnt++;
	}
	if (rxi.rxi_flags & IEEE80211_RXI_HWDEC)
		mwx_rx_hwdec_cnt++;
	else if (wh->i_fc[1] & IEEE80211_FC1_PROTECTED)
		mwx_rx_swdec_cnt++;

#if NBPFILTER > 0
	if (__predict_false(sc->sc_drvbpf != NULL)) {
		struct mwx_rx_radiotap_header *tap = &sc->sc_rxtap;
		uint32_t tsf_lo, tsf_hi;
		/* get timestamp (low and high 32 bits) */
		tsf_hi = 0;
		tsf_lo = 0;
		tap->wr_tsft = htole64(((uint64_t)tsf_hi << 32) | tsf_lo);
		tap->wr_flags = 0;
		tap->wr_rate = 2;	/* XXX */
		tap->wr_chan_freq =
		    htole16(ic->ic_channels[rxi.rxi_chan].ic_freq);
		tap->wr_chan_flags =
		    ic->ic_channels[rxi.rxi_chan].ic_flags;
		tap->wr_dbm_antsignal = rxi.rxi_rssi;
		bpf_mtap_hdr(sc->sc_drvbpf, tap, sc->sc_rxtap_len, m,
		    BPF_DIRECTION_IN);
	}
#endif

	mwx_rx_deliver(sc, m, &rxi, ml);
}

int
mwx_count_nodes(struct ieee80211com *ic)
{
	struct ieee80211_node *ni;
	int count = 0;

	RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree)
		count++;
	return count;
}

/*
 * Driver specific functions.
 */
static uint32_t mwx_intr_calls;

void
mwx_intr_timeout(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;

	if (sc->sc_detaching || sc->sc_suspended || !sc->sc_memh)
		return;
	mwx_intr(sc);
}

int
mwx_intr(void *arg)
{
#if MTK_PERF
	MpTimer perf(mp_rx_intr_samples);
#endif

	struct mwx_softc *sc = (struct mwx_softc *)arg;
	uint32_t intr, intr_sw, forced;
	uint32_t mask = sc->sc_intr_mask;
	/* Drain budget: up to 4 passes per interrupt (draining up to 2048 packets). */
	const int max_passes = 4;
	uint32_t work_remaining = 0;
	static uint32_t intr_log_count;
	static uint32_t intr_unhandled_log_count;

	mwx_intr_calls++;

	/*
	 * Asleep, or the card is not powered yet after wake: its registers
	 * read all ones and the DMA rings are stale. Touching them panicked
	 * (NULL mbuf in mwx_dma_rx_dequeue) on wake.
	 */
	if (sc->sc_suspended || sc->sc_dma_resetting)
		return 0;

	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	forced = sc->sc_intr_pending;
	sc->sc_intr_pending = 0;
	intr = mwx_read(sc, MT_WFDMA0_HOST_INT_STA);
	if (intr == 0xffffffff) {
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, mask);
		return 0;
	}
	intr |= forced;
	if ((intr & mask) == 0) {
		if (intr != 0 && intr_unhandled_log_count < 16) {
			printf("%s: unhandled interrupt %08x\n", DEVNAME(sc),
			    intr & ~mask);
			intr_unhandled_log_count++;
		}
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, mask);
		(void)mwx_read(sc, MT_WFDMA0_HOST_INT_ENA);
		intr = mwx_read(sc, MT_WFDMA0_HOST_INT_STA) & mask;
		if (intr == 0)
			return 0;
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	}

	/* TODO power management */
//	mt76_connac_pm_ref(&dev->mphy, &dev->pm);

	if (intr_log_count < 16) {
		MWX_DEV_LOG(sc, "interrupt status=0x%08x mask=0x%08x\n",
		    intr, mask);
		intr_log_count++;
	}

	if ((intr & ~mask) != 0 && intr_unhandled_log_count < 16) {
		printf("%s: unhandled interrupt %08x\n", DEVNAME(sc),
		    intr & ~mask);
		intr_unhandled_log_count++;
	}
	/* ack interrupts */
	intr &= mask;
	mwx_write(sc, MT_WFDMA0_HOST_INT_STA, intr);

	if (intr & MT_INT_MCU_CMD) {
		intr_sw = mwx_read(sc, MT_MCU_CMD);
		sc->sc_mcu_cmd_irqs++;
		sc->sc_last_mcu_cmd = intr_sw;
		if (intr_log_count < 16 || (intr_sw & ~MT_MCU_CMD_WAKE_RX_PCIE))
			MWX_DEV_LOG(sc, "mcu interrupt status=0x%08x\n", intr_sw);
		/* ack MCU2HOST_SW_INT_STA */
		mwx_write(sc, MT_MCU_CMD, intr_sw);
		if (intr_sw != UINT32_MAX &&
		    (intr_sw & (MT_MCU_CMD_STOP_DMA | MT_MCU_CMD_STOP_DMA_FW_RELOAD))) {
			sc->sc_ser_events++;
			mwx_request_fullreset(sc, "firmware SER", MWX_FULLRESET_SER);
		}
		if (intr_sw & MT_MCU_CMD_WAKE_RX_PCIE)
			intr |= MT_INT_RX_DONE_DATA;
	}

	for (int pass = 0; ; pass++) {
		uint32_t rx_more = 0;

		if (intr & MT_INT_TX_DONE_ALL)
			mwx_dma_tx_done(sc);

		if (intr & MT_INT_RX_DONE_WM) {
			if (mwx_dma_rx_done(sc, &sc->sc_rxfwdlq))
				rx_more |= MT_INT_RX_DONE_WM;
		}
		if (intr & MT_INT_RX_DONE_WM2) {
			if (mwx_dma_rx_done(sc, &sc->sc_rxmcuq))
				rx_more |= MT_INT_RX_DONE_WM2;
		}
		if (intr & MT_INT_RX_DONE_DATA) {
			if (mwx_dma_rx_done(sc, &sc->sc_rxq))
				rx_more |= MT_INT_RX_DONE_DATA;
		}

		if (pass + 1 >= max_passes) {
			work_remaining = rx_more;
			break;
		}

		intr = mwx_read(sc, MT_WFDMA0_HOST_INT_STA) & mask;
		if (intr == 0 && rx_more == 0) {
			/*
			 * MSI is edge triggered: restore HOST_INT_ENA, flush
			 * the posted write, and recheck STA & mask so events
			 * raised while masked cannot strand for 1000ms.
			 */
			mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, mask);
			(void)mwx_read(sc, MT_WFDMA0_HOST_INT_ENA);
			intr = mwx_read(sc, MT_WFDMA0_HOST_INT_STA) & mask;
			if (intr == 0)
				return 1;
			mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
		}
		if (intr != 0) {
			mwx_write(sc, MT_WFDMA0_HOST_INT_STA, intr);
			if (intr & MT_INT_MCU_CMD) {
				intr_sw = mwx_read(sc, MT_MCU_CMD);
				sc->sc_mcu_cmd_irqs++;
				sc->sc_last_mcu_cmd = intr_sw;
				mwx_write(sc, MT_MCU_CMD, intr_sw);
				if (intr_sw != UINT32_MAX &&
				    (intr_sw & (MT_MCU_CMD_STOP_DMA | MT_MCU_CMD_STOP_DMA_FW_RELOAD))) {
					sc->sc_ser_events++;
					mwx_request_fullreset(sc, "firmware SER", MWX_FULLRESET_SER);
				}
				if (intr_sw & MT_MCU_CMD_WAKE_RX_PCIE)
					intr |= MT_INT_RX_DONE_DATA;
			}
		}
		intr |= rx_more;
	}

	/* TODO power management */
//	mt76_connac_pm_unref(&dev->mphy, &dev->pm);

	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, mask);
	(void)mwx_read(sc, MT_WFDMA0_HOST_INT_ENA);
	if ((mwx_read(sc, MT_WFDMA0_HOST_INT_STA) & mask) != 0 ||
	    work_remaining != 0) {
		sc->sc_intr_pending |= work_remaining;
		if (!sc->sc_detaching && !sc->sc_suspended &&
		    sc->sc_intr_to != NULL)
			timeout_add_msec(&sc->sc_intr_to, 1);
#ifndef TEST_HARNESS
		pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;
		if (ih && ih->intr)
			ih->intr->interruptOccurred(0, 0, 0);
#endif
	}

	return 1;
}

void
mwx_update_stream_caps(struct mwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	/* 2 bits per NSS: 2 = MCS 0-9 (0-11 for HE), 3 = not supported */
	uint16_t mcs_map_2ss = (sc->sc_capa.num_streams >= 2) ? 0xfffa : 0xfffe;
	bool enable_160 = (ic->ic_vhtcaps &
	    IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_160MHZ) != 0;

	/* HT MCS set: MCS 0-7 per spatial stream. */
	memset(ic->ic_sup_mcs, 0, sizeof(ic->ic_sup_mcs));
	ic->ic_sup_mcs[0] = 0xff;
	if (sc->sc_capa.num_streams >= 2)
		ic->ic_sup_mcs[1] = 0xff;
	ic->ic_tx_mcs_set = IEEE80211_TX_MCS_SET_DEFINED;

	/* VHT & HE MCS maps (must refresh once firmware fills sc_capa). */
	ic->ic_vht_rx_mcs_map = mcs_map_2ss;
	ic->ic_vht_tx_mcs_map = mcs_map_2ss;
	ic->ic_he_mcs_nss_supp.rx_mcs_80 = htole16(mcs_map_2ss);
	ic->ic_he_mcs_nss_supp.tx_mcs_80 = htole16(mcs_map_2ss);
	if (enable_160) {
		ic->ic_he_mcs_nss_supp.rx_mcs_160 = htole16(mcs_map_2ss);
		ic->ic_he_mcs_nss_supp.tx_mcs_160 = htole16(mcs_map_2ss);
	} else {
		ic->ic_he_mcs_nss_supp.rx_mcs_160 = htole16(0xffff);
		ic->ic_he_mcs_nss_supp.tx_mcs_160 = htole16(0xffff);
	}
}

int
mwx_preinit(struct mwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	int rv, i;
	uint8_t chan;

	MWX_DEV_LOG(sc, "preinit start fw_loaded=%d hard_reset=%d\n",
	    sc->sc_fw_loaded, sc->sc_hard_reset);

	if (sc->sc_hard_reset) {
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
		if (mwx_ensure_drv_own(sc, "preinit") != 0)
			return EIO;
		mwx_set(sc, MT_MCU2HOST_SW_INT_ENA,
		    MT_MCU_CMD_WAKE_RX_PCIE | MT_MCU_CMD_STOP_DMA |
		    MT_MCU_CMD_STOP_DMA_FW_RELOAD);
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
		mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);
		sc->sc_hard_reset = 0;
	}

	for (i = 0; i < 3; i++) {
		rv = mwx_init_hardware(sc);
		if (rv != EAGAIN || sc->sc_detaching)
			break;
		MWX_DEV_LOG(sc,
		    "preinit hardware init returned EAGAIN (attempt=%d), retrying\n",
		    i + 1);
		if (i + 1 < 3)
			delay(250 * 1000);
	}
	if (rv != 0) {
		MWX_DEV_LOG(sc, "preinit hardware init failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "preinit hardware init ok\n");

	if ((rv = mwx_mcu_set_deep_sleep(sc, 1)) != 0) {
		MWX_DEV_LOG(sc, "preinit deep sleep enable failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "preinit deep sleep enabled\n");

	ic->ic_sup_rates[IEEE80211_MODE_11B] = ieee80211_std_rateset_11b;
	ic->ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;
	MWX_DEV_LOG(sc, "preinit capability 2ghz=%d 5ghz=%d 6ghz=%d streams=%u antenna_mask=0x%x\n",
	    sc->sc_capa.has_2ghz, sc->sc_capa.has_5ghz,
	    sc->sc_capa.has_6ghz, sc->sc_capa.num_streams,
	    sc->sc_capa.antenna_mask);

	/*
	 * Wi-Fi band selection knob (NVRAM mtk-wifi-band / nullmoth-wifi-band):
	 *   '5'   = 5 GHz only (2.4 GHz channels are omitted from scans and associations)
	 *   '2'   = neutral band handling (no 5 GHz preference)
	 *   unset = prefer 5 GHz (scans 5 GHz channels first, hides 2.4 GHz twins of 5 GHz SSIDs)
	 */
	nmx_wifi_band = 0;
	{
		char bandBuf[8];
		if (mtkReadNvramAscii("mtk-wifi-band", "nullmoth-wifi-band",
		    bandBuf, sizeof(bandBuf)))
			nmx_wifi_band = mtkParseBandOption(bandBuf, sizeof(bandBuf));
	}
	bool only5 = nmx_wifi_band == '5';
	MWX_DEV_LOG(sc, "preinit wifi-band=%c: %s\n", nmx_wifi_band ? nmx_wifi_band : '-',
	    only5 ? "5 GHz only" : nmx_wifi_band == '2' ? "no band preference" : "prefer 5 GHz");

	if (sc->sc_capa.has_2ghz && !(only5 && sc->sc_capa.has_5ghz)) {
		for (i = 0; i < MWX_NUM_2GHZ_CHANNELS; i++) {
			chan = mwx_channels_2ghz[i];
			ic->ic_channels[chan].ic_freq =
			    ieee80211_ieee2mhz(chan, IEEE80211_CHAN_2GHZ);
			ic->ic_channels[chan].ic_flags =
			    IEEE80211_CHAN_CCK | IEEE80211_CHAN_OFDM |
			    IEEE80211_CHAN_DYN | IEEE80211_CHAN_2GHZ |
			    IEEE80211_CHAN_HT20;
		}

	}
	if (sc->sc_capa.has_5ghz) {
		ic->ic_sup_rates[IEEE80211_MODE_11A] =
		    ieee80211_std_rateset_11a;
		/* set supported .11a channels */
		for (i = 0; i < MWX_NUM_5GHZ_CHANNELS; i++) {
			chan = mwx_channels_5ghz[i];
			ic->ic_channels[chan].ic_freq =
			    ieee80211_ieee2mhz(chan, IEEE80211_CHAN_5GHZ);
			/*
			 * Capability flags only; the operating width comes
			 * from what net80211 negotiates (ni_chw).
			 */
			ic->ic_channels[chan].ic_flags = IEEE80211_CHAN_A |
			    IEEE80211_CHAN_HT20 | IEEE80211_CHAN_HT40 |
			    IEEE80211_CHAN_VHT20 |
			    IEEE80211_CHAN_VHT40 | IEEE80211_CHAN_VHT80;
			if (chan >= 52 && chan <= 144) {
				ic->ic_channels[chan].ic_flags |= IEEE80211_CHAN_DFS | IEEE80211_CHAN_PASSIVE;
			}
			int no_160 = 0;
			if ((sc->sc_hwtype == MWX_HW_MT7922) &&
			    !PE_parse_boot_argn("-no160", &no_160, sizeof(no_160)) &&
			    ((chan >= 36 && chan <= 64) || (chan >= 100 && chan <= 128)))
				ic->ic_channels[chan].ic_flags |= IEEE80211_CHAN_VHT160;
		}
	}
#ifdef NOTYET
	/* TODO support for 6GHz */
	if (sc->sc_capa.has_6ghz) {
		for (i = 0; i < MWX_NUM_6GHZ_CHANNELS; i++) {
		}
	}
#endif

	/* Update HT, VHT, and HE spatial-stream capabilities from firmware info. */
	mwx_update_stream_caps(sc);

	/* Configure channel information obtained from firmware. */
	ieee80211_channel_init(ifp);
	/* Retain IEEE80211_MODE_11AX for Wi-Fi 6 (HE) unless -nohe is specified. */
	{
		int no_he = 0;
		if (PE_parse_boot_argn("-nohe", &no_he, sizeof(no_he)))
			ic->ic_modecaps &= ~(1 << IEEE80211_MODE_11AX);
	}
	MWX_DEV_LOG(sc, "preinit channel table ready\n");

	if (IEEE80211_ADDR_EQ(etheranyaddr, sc->sc_ic.ic_myaddr))
		IEEE80211_ADDR_COPY(ic->ic_myaddr, sc->sc_lladdr);

	/* Configure MAC address. */
	rv = if_setlladdr(ifp, ic->ic_myaddr);
	if (rv)
		printf("%s: could not set MAC address (error %d)\n",
		    DEVNAME(sc), rv);
	else
		MWX_DEV_LOG(sc, "preinit mac address=%s\n",
		    ether_sprintf(ic->ic_myaddr));

	ieee80211_media_init(ifp);
	/* Enable HT, VHT and HE when supported */
	if (ic->ic_modecaps & (1 << IEEE80211_MODE_11N))
		ic->ic_flags |= IEEE80211_F_HTON;
	if (ic->ic_modecaps & (1 << IEEE80211_MODE_11AC))
		ic->ic_flags |= IEEE80211_F_VHTON;
	if (ic->ic_modecaps & (1 << IEEE80211_MODE_11AX))
		ic->ic_flags |= IEEE80211_F_HEON;
	ic->ic_flags |= IEEE80211_F_QOS;
	MWX_DEV_LOG(sc, "preinit 11n htcaps=0x%04x mcs=%02x%02x hton=%d qos=%d vhton=%d heon=%d vhtcaps=0x%08x\n",
	    ic->ic_htcaps, ic->ic_sup_mcs[1], ic->ic_sup_mcs[0],
	    !!(ic->ic_flags & IEEE80211_F_HTON),
	    !!(ic->ic_flags & IEEE80211_F_QOS),
	    !!(ic->ic_flags & IEEE80211_F_VHTON),
	    !!(ic->ic_flags & IEEE80211_F_HEON), ic->ic_vhtcaps);

	sc->sc_sta_added = 0;	/* fresh firmware has no peer records */
	sc->sc_fw_loaded = 1;
	MWX_DEV_LOG(sc, "preinit complete\n");
	return 0;
}

void
mwx_attach_hook(struct device *self)
{
	struct mwx_softc *sc = (struct mwx_softc *)self;

	MWX_DEV_LOG(sc, "attach hook start\n");
	mwx_preinit(sc);
	MWX_DEV_LOG(sc, "attach hook done fw_loaded=%d\n", sc->sc_fw_loaded);
}

bool
mwx_attach(struct device *parent, struct device *self, void *aux)
{
	struct mwx_softc *sc = (struct mwx_softc *)self;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct pci_attach_args *pa = (struct pci_attach_args *)aux;
	pci_intr_handle_t ih;
	pcireg_t memtype;
	uint32_t hwid, hwrev;
	int error;

	MWX_DEV_LOG(sc, "attach start pci_id=0x%08x vendor=0x%04x product=0x%04x\n",
	    pa->pa_id, PCI_VENDOR(pa->pa_id), PCI_PRODUCT(pa->pa_id));
	sc->sc_pc = pa->pa_pc;
	sc->sc_tag = pa->pa_tag;
	sc->sc_dmat = pa->pa_dmat;
	sc->sc_intr_mask = MT_INT_RX_DONE_ALL | MT_INT_TX_DONE_ALL |
	    MT_INT_MCU_CMD;
	if (PCI_PRODUCT(pa->pa_id) == PCI_PRODUCT_MEDIATEK_MT7922 ||
	    PCI_PRODUCT(pa->pa_id) == PCI_PRODUCT_MEDIATEK_MT7922K)
		sc->sc_hwtype = MWX_HW_MT7922;
	else
		sc->sc_hwtype = MWX_HW_MT7921;
	sc->sc_is_mt7920 = (PCI_PRODUCT(pa->pa_id) == PCI_PRODUCT_MEDIATEK_MT7920);
	MWX_DEV_LOG(sc, "attach hardware type=%s\n",
	    sc->sc_hwtype == MWX_HW_MT7922 ? "MT7922" : "MT7921");

	memtype = pci_mapreg_type(pa->pa_pc, pa->pa_tag, PCI_MAPREG_START);
	if (pci_mapreg_map(pa, PCI_MAPREG_START, memtype, 0,
	    &sc->sc_st, &sc->sc_memh, NULL, &sc->sc_mems, 0)) {
		printf("%s: can't map mem space\n", DEVNAME(sc));
		return false;
	}
	MWX_DEV_LOG(sc, "attach BAR mapped memtype=0x%x size=%zu\n",
	    memtype, (size_t)sc->sc_mems);

	if (pci_intr_map_msix(pa, 0, &ih) &&
	    pci_intr_map_msi(pa, &ih) &&
	    pci_intr_map(pa, &ih)) {
		printf("%s: can't map interrupt\n", DEVNAME(sc));
		/* HAL detach owns the mapping on failure. */
		return false;
	}
	MWX_DEV_LOG(sc, "attach interrupt mapped source=%s\n",
	    pci_intr_string(pa->pa_pc, ih));

	/*
	 * Disable PCIe ASPM/L1SS before the first MMIO/LPCTL handshake so
	 * endpoint L1/L1.2 transitions do not block driver-own or WFSYS reset.
	 */
	mwx_pci_disable_aspm(sc, pa->pa_tag);
	if (mwx_ensure_drv_own(sc, "attach") != 0)
		goto fail;
	MWX_DEV_LOG(sc, "attach MCU power control ok\n");

	hwid = mwx_read(sc, MT_HW_CHIPID) & 0xffff;
	hwrev = mwx_read(sc, MT_HW_REV) & 0xff;
	if (sc->sc_hwtype == MWX_HW_MT7921 && hwid == 0x7961 &&
	    (mwx_read(sc, MT_HW_BOUND) & (1U << 7)))
		sc->sc_is_mt7920 = true;
	MWX_DEV_LOG(sc, "attach mt7920=%d (pci product 0x%04x, hw_bound bit7)\n",
	    sc->sc_is_mt7920 ? 1 : 0, PCI_PRODUCT(pa->pa_id));

	MWX_DEV_LOG(sc, "attach chip id=0x%04x hwrev=0x%02x interrupt=%s\n",
	    hwid, hwrev, pci_intr_string(pa->pa_pc, ih));

	mwx_set(sc, MT_MCU2HOST_SW_INT_ENA,
	    MT_MCU_CMD_WAKE_RX_PCIE | MT_MCU_CMD_STOP_DMA |
	    MT_MCU_CMD_STOP_DMA_FW_RELOAD);
	if (mwx_wfsys_reset(sc) != 0) {
		MWX_DEV_LOG(sc, "attach WFSYS reset failed\n");
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach WFSYS reset ok\n");

	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);

	sc->sc_ih = pci_intr_establish(pa->pa_pc, ih, IPL_NET,
	    mwx_intr, sc, DEVNAME(sc));
	if (sc->sc_ih == NULL) {
		printf("%s: can't establish interrupt\n", DEVNAME(sc));
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach interrupt established handle=%p\n",
	    (void *)sc->sc_ih);

	if ((error = mwx_txwi_alloc(sc, MWX_TXWI_MAX)) != 0) {
		printf("%s: failed to allocate DMA resources %d\n",
		    DEVNAME(sc), error);
		goto fail;
	}

	if ((error = mwx_dma_alloc(sc)) != 0) {
		printf("%s: failed to allocate DMA resources %d\n",
		    DEVNAME(sc), error);
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach DMA resources ready\n");

	/* Initialize regulatory domain from boot-arg/NVRAM, defaulting to '00'. */
	memset(sc->sc_alpha2, 0, sizeof(sc->sc_alpha2));
	sc->sc_alpha2[0] = '0';
	sc->sc_alpha2[1] = '0';
	{
		char rawCc[8] = {0};
		char normCc[3] = {0};
		if ((PE_parse_boot_argn("mtk_cc", rawCc, sizeof(rawCc)) ||
		     PE_parse_boot_argn("itlwm_cc", rawCc, sizeof(rawCc)) ||
		     mtkReadNvramAscii("mtk-wifi-cc", "nullmoth-wifi-cc",
		         rawCc, sizeof(rawCc))) &&
		    mtkNormalizeCountryCode(rawCc, sizeof(rawCc), normCc)) {
			sc->sc_alpha2[0] = normCc[0];
			sc->sc_alpha2[1] = normCc[1];
		}
	}
#if defined(MTK_AWDL_HAL)
	sc->sc_offchan.disallowCh149 = !mtkcc::awdlAllowsChannel149(sc->sc_alpha2);
#endif

	ic->ic_phytype = IEEE80211_T_OFDM;	/* not only, but not used */
	ic->ic_opmode = IEEE80211_M_STA;	/* default to BSS mode */
	ic->ic_state = IEEE80211_S_INIT;

	/* Set device capabilities. */
	ic->ic_caps =
#if NOTYET
	    IEEE80211_C_QOS | IEEE80211_C_TX_AMPDU | /* A-MPDU */
	    IEEE80211_C_ADDBA_OFFLOAD | /* device sends ADDBA/DELBA frames */
#endif
	    IEEE80211_C_WEP |		/* WEP */
	    IEEE80211_C_RSN |		/* WPA/RSN */
	    IEEE80211_C_SCANALL |	/* device scans all channels at once */
	    IEEE80211_C_SCANALLBAND |	/* device scans all bands at once */
	    IEEE80211_C_MONITOR |	/* monitor mode supported */
#ifndef IEEE80211_STA_ONLY
	    IEEE80211_C_IBSS |		/* IBSS mode supported */
	    IEEE80211_C_HOSTAP |	/* HostAP mode supported */
	    IEEE80211_C_APPMGT |	/* HostAP power management */
#endif
	    IEEE80211_C_SHSLOT |	/* short slot time supported */
	    IEEE80211_C_SHPREAMBLE |	/* short preamble supported */
	    IEEE80211_C_QOS |		/* WMM, required for 11n */
	    IEEE80211_C_AMSDU_IN_AMPDU | /* RX A-MSDU inside A-MPDU */
	    IEEE80211_C_HE |		/* Wi-Fi 6 (802.11ax) HE support */
	    IEEE80211_C_TX_AMPDU;	/* TX A-MPDU, BA set up in firmware */

	{
		int pmf = 1;
		PE_parse_boot_argn("amtk_pmf", &pmf, sizeof(pmf));
		if (pmf != 0)
			ic->ic_caps |= IEEE80211_C_MFP;
	}

	/*
	 * Hardware TX A-MSDU (MT_TXD7_HW_AMSDU), like Linux mt7921 and
	 * pengubow's MT7922 port: the MAC packs several MSDUs of a TID with a
	 * Block Ack agreement into one A-MSDU when the AP allows A-MSDU in
	 * A-MPDU. Fewer, larger frames: more upload.
	 */
	{
		int off = 0;
		sc->sc_tx_amsdu = !PE_parse_boot_argn("-mtknoamsdu", &off,
		    sizeof(off));
		if (sc->sc_tx_amsdu)
			ic->ic_caps |= IEEE80211_C_TX_AMSDU_IN_AMPDU;
	}

	/*
	 * 802.11n. 20/40 MHz must be advertised even when only VHT80 is used:
	 * an AP treats a station without the HT "20/40" bit as 20 MHz-only and
	 * never transmits 80 MHz to it. 40 MHz is only actually used on 5 GHz
	 * (2.4 GHz channels are not marked HT40, so net80211 masks the bit).
	 */
	ic->ic_htcaps = IEEE80211_HTCAP_LDPC |
	    IEEE80211_HTCAP_SGI20 | IEEE80211_HTCAP_SGI40 |
	    IEEE80211_HTCAP_CBW20_40 |
	    (1U << IEEE80211_HTCAP_RXSTBC_SHIFT);	/* RX STBC, 1 stream */
	ic->ic_htcaps |=
	    (IEEE80211_HTCAP_SMPS_DIS << IEEE80211_HTCAP_SMPS_SHIFT);
	ic->ic_htxcaps = 0;
	ic->ic_txbfcaps = 0;
	ic->ic_aselcaps = 0;
	ic->ic_ampdu_params = (IEEE80211_AMPDU_PARAM_SS_4 | 0x3 /* 64k */);

	/*
	 * 802.11ac: 80 MHz, SGI80, RX LDPC, MCS 0-9 on 2 streams. MPDUs are
	 * capped at 3895 bytes and A-MPDUs at 64K (RX buffers are 2 KB clusters).
	 */
	/*
	 * SU/MU beamformee with 4 sounding dimensions (STS 3), like Linux
	 * mt7921 and pengubow's MT7922 port: lets the AP beamform toward us,
	 * worth a few dB (higher MCS) on a weak link. The firmware answers the
	 * sounding (NDPA/NDP) by itself.
	 */
	ic->ic_vhtcaps = IEEE80211_VHTCAP_MAX_MPDU_LENGTH_3895 |
	    IEEE80211_VHTCAP_RXLDPC | IEEE80211_VHTCAP_SHORT_GI_80 |
	    IEEE80211_VHTCAP_RXSTBC_1 |
	    IEEE80211_VHTCAP_SU_BEAMFORMEE_CAPABLE |
	    IEEE80211_VHTCAP_MU_BEAMFORMEE_CAPABLE |
	    (3U << IEEE80211_VHTCAP_BEAMFORMEE_STS_SHIFT) |
	    (3U << IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT) |
	    IEEE80211_VHTCAP_RX_ANTENNA_PATTERN |
	    IEEE80211_VHTCAP_TX_ANTENNA_PATTERN;

	{
		bool enable_160 = (sc->sc_hwtype == MWX_HW_MT7922);
		int no_160 = 0;
		if (PE_parse_boot_argn("-no160", &no_160, sizeof(no_160)))
			enable_160 = false;

		if (enable_160) {
			ic->ic_vhtcaps |= IEEE80211_VHTCAP_SHORT_GI_160 |
			    IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_160MHZ;
		}
		ic->ic_vht_rx_highest = 0;
		ic->ic_vht_tx_highest = 0;

		/* 802.11ax Wi-Fi 6 HE capabilities & MCS rates */
		memset(&ic->ic_he_cap_elem, 0, sizeof(ic->ic_he_cap_elem));
		memset(ic->ic_ppe_thres, 0, sizeof(ic->ic_ppe_thres));

		ic->ic_he_cap_elem.mac_cap_info[0] =
		    IEEE80211_HE_MAC_CAP0_HTC_HE;
		ic->ic_he_cap_elem.mac_cap_info[2] =
		    IEEE80211_HE_MAC_CAP2_BSR;
		ic->ic_he_cap_elem.mac_cap_info[3] =
		    IEEE80211_HE_MAC_CAP3_OMI_CONTROL |
		    IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_USE_VHT;
		ic->ic_he_cap_elem.mac_cap_info[4] =
		    IEEE80211_HE_MAC_CAP4_BQR |
		    IEEE80211_HE_MAC_CAP4_AMDSU_IN_AMPDU;

		ic->ic_he_cap_elem.phy_cap_info[0] =
		    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G |
		    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G;
		ic->ic_he_cap_elem.phy_cap_info[1] =
		    IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD |
		    IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US;
		ic->ic_he_cap_elem.phy_cap_info[2] =
		    IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US |
		    IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ;
		ic->ic_he_cap_elem.phy_cap_info[4] =
		    IEEE80211_HE_PHY_CAP4_SU_BEAMFORMEE |
		    IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_UNDER_80MHZ_4;
		ic->ic_he_cap_elem.phy_cap_info[5] =
		    IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_1 |
		    IEEE80211_HE_PHY_CAP5_NG16_SU_FEEDBACK |
		    IEEE80211_HE_PHY_CAP5_NG16_MU_FEEDBACK;
		ic->ic_he_cap_elem.phy_cap_info[6] =
		    IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_42_SU |
		    IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_75_MU |
		    IEEE80211_HE_PHY_CAP6_TRIG_SU_BEAMFORMER_FB |
		    IEEE80211_HE_PHY_CAP6_TRIG_MU_BEAMFORMER_FB |
		    IEEE80211_HE_PHY_CAP6_PARTIAL_BW_EXT_RANGE;
		ic->ic_he_cap_elem.phy_cap_info[7] =
		    IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI;
		ic->ic_he_cap_elem.phy_cap_info[8] =
		    IEEE80211_HE_PHY_CAP8_HE_ER_SU_PPDU_4XLTF_AND_08_US_GI |
		    IEEE80211_HE_PHY_CAP8_20MHZ_IN_40MHZ_HE_PPDU_IN_2G |
		    IEEE80211_HE_PHY_CAP8_HE_ER_SU_1XLTF_AND_08_US_GI;
		ic->ic_he_cap_elem.phy_cap_info[9] =
		    IEEE80211_HE_PHY_CAP9_NON_TRIGGERED_CQI_FEEDBACK |
		    IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU |
		    IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU |
		    IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_COMP_SIGB |
		    IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_NON_COMP_SIGB |
		    IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US;

		if (enable_160) {
			ic->ic_he_cap_elem.phy_cap_info[0] |=
			    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G;
			ic->ic_he_cap_elem.phy_cap_info[4] |=
			    IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_ABOVE_80MHZ_4;
			ic->ic_he_cap_elem.phy_cap_info[7] |=
			    IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ;
			ic->ic_he_cap_elem.phy_cap_info[8] |=
			    IEEE80211_HE_PHY_CAP8_20MHZ_IN_160MHZ_HE_PPDU |
			    IEEE80211_HE_PHY_CAP8_80MHZ_IN_160MHZ_HE_PPDU;
		}
		ic->ic_he_mcs_nss_supp.rx_mcs_80p80 = htole16(0xffff);
		ic->ic_he_mcs_nss_supp.tx_mcs_80p80 = htole16(0xffff);
		mwx_update_stream_caps(sc);
	}

#if NOTYET
	ic->ic_vhtcaps = IEEE80211_VHTCAP_MAX_MPDU_LENGTH_11454 |
	    (IEEE80211_VHTCAP_MAX_AMPDU_LEN_64K <<
	    IEEE80211_VHTCAP_MAX_AMPDU_LEN_SHIFT) |
	    (IEEE80211_VHTCAP_CHAN_WIDTH_80 <<
	    IEEE80211_VHTCAP_CHAN_WIDTH_SHIFT) | IEEE80211_VHTCAP_SGI80 |
	    IEEE80211_VHTCAP_RX_ANT_PATTERN | IEEE80211_VHTCAP_TX_ANT_PATTERN;
#endif

	/* IBSS channel undefined for now. */
	ic->ic_ibss_chan = &ic->ic_channels[1];

	/* HW supports up to 288 STAs in HostAP and IBSS modes */
	ic->ic_max_aid = min(IEEE80211_AID_MAX, MWX_WTBL_STA - 1);

	ic->ic_max_rssi = 100;	/* rxi_rssi is normalized for ni_rssi. */

	ifp->if_softc = sc;
	ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
	ifp->if_ioctl = mwx_ioctl;
	ifp->if_start = mwx_start;
	ifp->if_watchdog = mwx_watchdog;
	memcpy(ifp->if_xname, DEVNAME(sc), IFNAMSIZ);

	if_attach(ifp);
	ieee80211_ifattach(ifp, gMwxHal->mwxController());
	sc->sc_net_attached = true;
	ieee80211_media_init(ifp);
	MWX_DEV_LOG(sc, "attach net80211 attached caps=0x%x max_aid=%u\n",
	    ic->ic_caps, ic->ic_max_aid);

#if NBPFILTER > 0
	mwx_radiotap_attach(sc);
#endif

	ic->ic_node_alloc = mwx_node_alloc;
	ic->ic_newassoc = mwx_newassoc;
#ifndef IEEE80211_STA_ONLY
	ic->ic_node_leave = mwx_node_leave;
#endif
	ic->ic_bgscan_start = mwx_bgscan;
	ic->ic_bgscan_done = mwx_bgscan_done;
	ic->ic_updateslot = mwx_update_slot;
	ic->ic_updateedca = mwx_updateedca;
	ic->ic_set_key = mwx_set_key;
	ic->ic_ampdu_rx_start = mwx_ampdu_rx_start;
	ic->ic_ampdu_rx_stop = mwx_ampdu_rx_stop;
	ic->ic_ampdu_tx_start = mwx_ampdu_tx_start;
	ic->ic_ampdu_tx_stop = mwx_ampdu_tx_stop;
	ic->ic_delete_key = mwx_delete_key;

	/* Override 802.11 state transition machine. */
	sc->sc_newstate = ic->ic_newstate;
	ic->ic_newstate = mwx_newstate;

	sc->sc_nswq = taskq_create("mwxns", 1, IPL_NET, 0);
	if (sc->sc_nswq == NULL) {
		printf("%s: can't create task queue\n", DEVNAME(sc));
		goto fail;
	}
	taskq_set_idle_hook(sc->sc_nswq, mwx_nswq_idle_wakeup, sc);

	task_set(&sc->sc_newstate_task, mwx_newstate_task, sc, "mwx_newstate");
	task_set(&sc->sc_bgscan_done_task, mwx_bgscan_done_task, sc, "mwx_bgscan");
	task_set(&sc->sc_edca_task, mwx_edca_task, sc, "mwx_edca");
#if defined(MTK_AWDL_HAL)
	task_set(&sc->sc_awdl_peer_task, mwx_awdl_peer_task, sc, "mwx_awdl_peer");
	task_set(&sc->sc_offchan_task, mwx_offchan_task, sc, "mwx_offchan");
	task_set(&sc->sc_awdl_ba_task, mwx_awdl_ba_task, sc, "mwx_awdl_ba");
#endif
	task_set(&sc->sc_setkey_task, mwx_setkey_task, sc, "mwx_setkey");
	task_set(&sc->sc_reset_task, mwx_reset_task, sc, "mwx_reset");
	task_set(&sc->sc_ba_task, mwx_ba_task, sc, "mwx_ba");
	task_set(&sc->sc_fullreset_task, mwx_fullreset_task, sc, "mwx_fullreset");
	task_set(&sc->sc_syspm_task, mwx_syspm_task, sc, "mwx_syspm");
	task_set(&sc->sc_scan_task, mwx_end_scan_task, sc, "mwx_scan");
	timeout_set(&sc->sc_reset_to, mwx_reset_timeo, sc);
	timeout_set(&sc->sc_dma_to, mwx_dma_timeo, sc);
	timeout_set(&sc->sc_intr_to, mwx_intr_timeout, sc);
	timeout_set(&sc->sc_amsdu_to, mwx_amsdu_timeout, sc);

	sc->sc_knobs = MWX_KNOB_AUTORESET;
	{
		uint32_t knobs = 0;
		if (PE_parse_boot_argn("amtk_knobs", &knobs, sizeof(knobs)))
			sc->sc_knobs = knobs;
		int autoreset = 1;
		if (PE_parse_boot_argn("amtk_autoreset", &autoreset, sizeof(autoreset))) {
			if (autoreset == 0)
				sc->sc_knobs &= ~MWX_KNOB_AUTORESET;
			else
				sc->sc_knobs |= MWX_KNOB_AUTORESET;
		}
	}

	/*
	 * We cannot read the MAC address without loading the
	 * firmware from disk. Postpone until mountroot is done.
	 */
	config_mountroot(self, mwx_attach_hook);

	MWX_DEV_LOG(sc, "attach complete\n");
	return true;

fail:
	/* The HAL caller owns partial-attach cleanup through detach(). */
	return false;
}

int
mwx_activate(struct device *self, int act)
{
	/* XXX TODO */
	return 0;
}

#if 0
/* OpenBSD autoconf metadata is replaced by SimpleMtkWlan's IOKit matching path. */
struct cfdriver mwx_cd = {
	NULL, "mwx", DV_IFNET
};

struct cfattach mwx_ca = {
	sizeof(struct mwx_softc), mwx_match, mwx_attach,
	NULL, mwx_activate
};
#endif

void
mwx_reset(struct mwx_softc *sc)
{
	if (sc->sc_resetting || sc->sc_detaching || sc->sc_stopping)
		return;
	sc->sc_resetting = 1;
	task_add(sc->sc_nswq, &sc->sc_reset_task);
}

void
mwx_reset_timeo(void *arg)
{
	mwx_reset((struct mwx_softc *)arg);
}

static uint64_t
mwx_now_us(void)
{
	uint64_t now_ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
	return now_ns / 1000ULL;
}

static void
mwx_dump_dma_state(struct mwx_softc *sc, const char *why)
{
	if (!sc || !sc->sc_memh)
		return;
	MWX_DEV_LOG(sc,
	    "dma state (%s): glo=0x%08x int_sta=0x%08x int_ena=0x%08x lpctl=0x%08x mcu_cmd=0x%08x misc=0x%08x\n",
	    why ? why : "?",
	    mwx_read(sc, MT_WFDMA0_GLO_CFG),
	    mwx_read(sc, MT_WFDMA0_HOST_INT_STA),
	    mwx_read(sc, MT_WFDMA0_HOST_INT_ENA),
	    mwx_read(sc, MT_CONN_ON_LPCTL),
	    mwx_read(sc, MT_MCU_CMD),
	    mwx_read(sc, MT_CONN_ON_MISC));
}

static void
mwx_scan_reset_rx_deaf(struct mwx_softc *sc)
{
	sc->sc_rx_deaf_scans = 0;
	sc->sc_rx_deaf_channels = 0;
	sc->sc_rx_deaf_mdrdy = 0;
	sc->sc_rx_deaf_baseline = 0;
}

static bool
mwx_request_fullreset(struct mwx_softc *sc, const char *reason,
    uint32_t reason_code)
{
	const uint64_t cooldown_us = 30000000ULL;
	uint64_t now;

	if ((sc->sc_knobs & MWX_KNOB_AUTORESET) == 0 || sc->sc_resetting ||
	    sc->sc_stopping || sc->sc_detaching || sc->sc_sys_suspended ||
	    sc->sc_nswq == NULL || (sc->sc_ic.ic_if.if_flags & IFF_RUNNING) == 0)
		return false;
	now = mwx_now_us();
	if (sc->sc_fullreset_last_at_us != 0 &&
	    now >= sc->sc_fullreset_last_at_us &&
	    now - sc->sc_fullreset_last_at_us < cooldown_us)
		return false;
	sc->sc_fullreset_last_reason = reason_code;
	sc->sc_fullreset_last_at_us = now;
	sc->sc_resetting = 1;
	MWX_DEV_LOG(sc, "requesting full reset (%s, code=%u)\n",
	    reason, reason_code);
	task_add(sc->sc_nswq, &sc->sc_fullreset_task);
	return true;
}

static bool
mwx_scan_check_rx_deaf(struct mwx_softc *sc, uint32_t complete_ch,
    uint32_t beacon_scan, uint32_t probe_sum, uint32_t mdrdy_sum)
{
	uint32_t rx_now = sc->sc_rx_pkt_normal + sc->sc_rx_pkt_normal_mcu;

	if (complete_ch == 0)
		return false;
	if (beacon_scan > 0 || probe_sum > 0 || rx_now != sc->sc_scan_start_rx) {
		mwx_scan_reset_rx_deaf(sc);
		return false;
	}
	if (mdrdy_sum == 0)
		return false;
	if (sc->sc_rx_deaf_scans == 0 || rx_now != sc->sc_rx_deaf_baseline) {
		sc->sc_rx_deaf_scans = 0;
		sc->sc_rx_deaf_channels = 0;
		sc->sc_rx_deaf_mdrdy = 0;
		sc->sc_rx_deaf_baseline = rx_now;
	}
	sc->sc_rx_deaf_scans++;
	sc->sc_rx_deaf_channels += complete_ch;
	sc->sc_rx_deaf_mdrdy += mdrdy_sum;
	if (sc->sc_rx_deaf_scans >= 2 && sc->sc_rx_deaf_channels >= 16 &&
	    sc->sc_rx_deaf_mdrdy >= 64) {
		MWX_DEV_LOG(sc,
		    "deaf RX detected: scans=%u channels=%u mdrdy=%u rx=%u; requesting full reset\n",
		    sc->sc_rx_deaf_scans, sc->sc_rx_deaf_channels,
		    sc->sc_rx_deaf_mdrdy, rx_now);
		mwx_scan_reset_rx_deaf(sc);
		if (mwx_request_fullreset(sc, "deaf RX during scan",
		    MWX_FULLRESET_DEAF_RX)) {
			sc->sc_rx_deaf_resets++;
			return true;
		}
	}
	return false;
}

void
mwx_fullreset_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	int rv, s = splnet();

	sc->sc_full_resets++;
	MWX_DEV_LOG(sc, "full reset %u start reason=%u\n",
	    sc->sc_full_resets, sc->sc_fullreset_last_reason);
	mwx_dump_dma_state(sc, "before full reset");
	sc->sc_resetting = 1;
	mwx_scan_reset_rx_deaf(sc);
	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);
	if ((mwx_read(sc, MT_CONN_ON_LPCTL) & PCIE_LPCR_HOST_OWN_SYNC) != 0)
		(void)mwx_mcu_drv_pmctrl(sc);
	sc->sc_fw_loaded = 0;
	sc->sc_hard_reset = 1;
	sc->sc_fw_restart = 1;
	rv = mwx_init_hardware(sc);
	if (rv != 0 && !sc->sc_detaching) {
		MWX_DEV_LOG(sc, "full reset hardware init retry rv=%d\n", rv);
		sc->sc_fw_loaded = 0;
		sc->sc_hard_reset = 1;
		rv = mwx_init_hardware(sc);
	}
	if (rv == 0) {
		sc->sc_fw_loaded = 1;
		sc->sc_hard_reset = 0;
	}
	sc->sc_fw_restart = 0;
	sc->sc_resetting = 0;
	if (rv == 0 && (ifp->if_flags & IFF_UP))
		rv = mwx_init(ifp);
	MWX_DEV_LOG(sc, "full reset done rv=%d\n", rv);
	splx(s);
}

static bool
mwx_dma_rx_pending(struct mwx_softc *sc, struct mwx_queue *q)
{
	uint32_t hw;

	if (q->mq_count == 0 || q->mq_desc == NULL || q->mq_data == NULL)
		return false;
	hw = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
	if (hw >= q->mq_count)
		return false;
	return hw != q->mq_cons;
}

void
mwx_dma_timeo(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	uint32_t glo, mcu_cmd;
	const uint32_t dma_en =
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN;

	if ((ifp->if_flags & IFF_RUNNING) == 0 || sc->sc_resetting ||
	    sc->sc_detaching || sc->sc_suspended || sc->sc_sys_suspended)
		return;

	glo = mwx_read(sc, MT_WFDMA0_GLO_CFG);
	if (glo == UINT32_MAX) {
		if (!sc->sc_dma_stall_logged) {
			sc->sc_dma_stall_logged = 1;
			sc->sc_dma_stalls++;
			MWX_DEV_LOG(sc, "dma watchdog: GLO_CFG reads all ones\n");
		}
		timeout_add_sec(&sc->sc_dma_to, 2);
		return;
	}
	if ((glo & dma_en) != dma_en) {
		if (!sc->sc_dma_stall_logged) {
			sc->sc_dma_stall_logged = 1;
			sc->sc_dma_stalls++;
			mwx_dump_dma_state(sc, "WFDMA disabled");
		}
		if (mwx_request_fullreset(sc, "WFDMA disabled",
		    MWX_FULLRESET_DMA_DISABLED))
			return;
		timeout_add_sec(&sc->sc_dma_to, 2);
		return;
	}

	mcu_cmd = mwx_read(sc, MT_MCU_CMD);
	if (mcu_cmd != UINT32_MAX &&
	    (mcu_cmd & (MT_MCU_CMD_STOP_DMA | MT_MCU_CMD_STOP_DMA_FW_RELOAD))) {
		sc->sc_ser_events++;
		sc->sc_last_mcu_cmd = mcu_cmd;
		mwx_write(sc, MT_MCU_CMD, mcu_cmd);
		mwx_dump_dma_state(sc, "firmware SER (poll)");
		if (mwx_request_fullreset(sc, "firmware SER",
		    MWX_FULLRESET_SER))
			return;
	}

	struct mwx_queue *rxqs[3] = { &sc->sc_rxq, &sc->sc_rxmcuq, &sc->sc_rxfwdlq };
	for (int i = 0; i < 3; i++) {
		if (mwx_dma_rx_pending(sc, rxqs[i])) {
			sc->sc_rx_irq_rescues++;
			(void)mwx_dma_rx_done(sc, rxqs[i]);
		}
	}
	mwx_dma_tx_done(sc);
	timeout_add_sec(&sc->sc_dma_to, 2);
}

void
mwx_reset_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	int fatal = 0;

	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);

	if (sc->sc_hard_reset) {
		/*
		 * Keep sc_hard_reset set until mwx_preinit() performs the WFSYS
		 * reset + firmware reload, even if the interface is currently down.
		 */
		MWX_DEV_LOG(sc, "hard reset: reloading firmware\n");
		sc->sc_fw_loaded = 0;
	}

	if (!fatal && (ifp->if_flags & (IFF_UP | IFF_RUNNING)) == IFF_UP) {
		int rv = mwx_init(ifp);
		MWX_DEV_LOG(sc, "reset done init=%d fw_loaded=%d\n", rv,
		    sc->sc_fw_loaded);
	}
	sc->sc_resetting = 0;
	sc->sc_coredump_cnt = 0;
}

int
mwx_txwi_alloc(struct mwx_softc *sc, int count)
{
	int error, nsegs, i;
	struct mwx_txwi_desc *q = &sc->sc_txwi;
	bus_size_t size = count * sizeof(*q->mt_desc);
	uint32_t addr;

	MWX_DEV_LOG(sc, "txwi alloc start count=%d size=%zu\n",
	    count, (size_t)size);
	LIST_INIT(&q->mt_freelist);
	q->mt_nfree = 0;
	q->mt_count = count;

	error = bus_dmamap_create(sc->sc_dmat, size, 1, size, 0,
	    BUS_DMA_NOWAIT, &q->mt_map);
	if (error != 0) {
		printf("%s: could not create desc TWXI map\n", DEVNAME(sc));
		goto fail;
	}

	/*
	 * Descriptor memory is written by the CPU on every frame: keep it
	 * cacheable. The allocation is not zero-filled, so clear it below.
	 */
	error = bus_dmamem_alloc_cached(sc->sc_dmat, size, PAGE_SIZE,
	    &q->mt_seg, &nsegs);
	if (error != 0) {
		printf("%s: could not allocate TWXI memory\n", DEVNAME(sc));
		goto fail;
	}

	error = bus_dmamem_map(sc->sc_dmat, &q->mt_seg, nsegs, size,
	    (void **)&q->mt_desc, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: can't map desc DMA memory\n", DEVNAME(sc));
		goto fail;
	}
	memset(q->mt_desc, 0, size);

	error = bus_dmamap_load(sc->sc_dmat, q->mt_map, &q->mt_seg,
	    BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: could not load desc DMA map\n", DEVNAME(sc));
		goto fail;
	}

	addr = q->mt_map->dm_segs[0].ds_addr;

	q->mt_data = (struct mwx_txwi *)mallocarray(count, sizeof(*q->mt_data),
	    M_DEVBUF, M_NOWAIT | M_ZERO);
	if (q->mt_data == NULL) {
		printf("%s: could not allocate soft data\n", DEVNAME(sc));
		error = ENOMEM;
		goto fail;
	}

	for (i = 0; i < count; i++) {
		q->mt_data[i].mt_idx = i;
		q->mt_data[i].mt_desc = &q->mt_desc[i];
		q->mt_data[i].mt_addr = addr + i * sizeof(*q->mt_desc);
		error = bus_dmamap_create(sc->sc_dmat, MT_TXD_LEN_MASK,
		    MT_MAX_SCATTER, MT_TXD_LEN_MASK, 0, BUS_DMA_NOWAIT,
		    &q->mt_data[i].mt_map);
		if (error != 0) {
			printf("%s: could not create data DMA map\n",
			    DEVNAME(sc));
			goto fail;
		}
	}

	for (i = count - 1; i >= MT_PACKET_ID_FIRST; i--) {
		LIST_INSERT_HEAD(&q->mt_freelist, &q->mt_data[i], mt_entry);
		q->mt_nfree++;
	}

	MWX_DEV_LOG(sc, "txwi alloc ok count=%d dma=0x%08x\n", count, addr);
	return 0;

fail:
	MWX_DEV_LOG(sc, "txwi alloc failed error=%d\n", error);
	mwx_txwi_free(sc);
	return error;
}

void
mwx_txwi_free(struct mwx_softc *sc)
{
	struct mwx_txwi_desc *q = &sc->sc_txwi;

	if (q->mt_data != NULL) {
		int i;
		for (i = 0; i < q->mt_count; i++) {
			struct mwx_txwi *mt = &q->mt_data[i];
			bus_dmamap_destroy(sc->sc_dmat, mt->mt_map);
			m_freem(mt->mt_mbuf);
		}
		free(q->mt_data, M_DEVBUF, q->mt_count * sizeof(*q->mt_data));
	}
	LIST_INIT(&q->mt_freelist);
	q->mt_nfree = 0;

	if (q->mt_desc != NULL) {
		bus_dmamap_sync(sc->sc_dmat, q->mt_map, 0,
			q->mt_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_dmat, q->mt_map);
	}

	if (q->mt_desc != NULL)
		bus_dmamem_unmap(sc->sc_dmat, (caddr_t)q->mt_desc,
			q->mt_count * sizeof(*q->mt_desc));
	if (q->mt_seg.ds_len != 0)
		bus_dmamem_free(sc->sc_dmat, &q->mt_seg, 1);
	if (q->mt_map != NULL)
		bus_dmamap_destroy(sc->sc_dmat, q->mt_map);

	memset(q, 0, sizeof(*q));
}

struct mwx_txwi *
mwx_txwi_get(struct mwx_softc *sc)
{
	struct mwx_txwi *mt;

	mt = LIST_FIRST(&sc->sc_txwi.mt_freelist);
	if (mt == NULL)
		return NULL;
	LIST_REMOVE(mt, mt_entry);
	sc->sc_txwi.mt_nfree--;
	mt->mt_busy = 1;
	return mt;
}

void
mwx_txwi_put(struct mwx_softc *sc, struct mwx_txwi *mt)
{
	if (mt->mt_busy == 0)
		return;

	if (mt->mt_mbuf != NULL) {
		bus_dmamap_sync(sc->sc_dmat, mt->mt_map, 0,
		    mt->mt_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_dmat, mt->mt_map);
		m_freem(mt->mt_mbuf);
		mt->mt_mbuf = NULL;
	}

	memset(mt->mt_desc, 0, sizeof(*mt->mt_desc));
	mt->mt_busy = 0;
#if defined(MTK_AWDL_HAL)
	if (mt->mt_awdl == MwxAwdlTx::Data || mt->mt_awdl == MwxAwdlTx::GroupData) {
		if (sc->sc_awdl_completions.dataInFlight > 0)
			--sc->sc_awdl_completions.dataInFlight;
	} else if (mt->mt_awdl_visit && mt->mt_awdl_visit == sc->sc_offchan.managementVisit) {
		--sc->sc_offchan.awayMgmtInFlight;
	}
	mt->mt_awdl_visit = 0;
	if (mt->mt_llw7) {
		mt->mt_llw7 = false;
		auto &pending = sc->sc_awdl_peer.llw.tx.inFlight;
		if (pending) --pending;
	}
	if (mt->mt_awdl_aggregate) {
		mt->mt_awdl_aggregate = false;
		auto &inFlight = sc->sc_awdl_peer.ba.inFlight;
		if (inFlight && --inFlight == 0)
			wakeup(&inFlight);
	}
	if (mt->mt_awdl_peer) {
		mt->mt_awdl_peer = false;
		if (sc->sc_awdl_peer.inFlight && --sc->sc_awdl_peer.inFlight == 0)
			wakeup(&sc->sc_awdl_peer.inFlight);
	}
	mt->mt_awdl = MwxAwdlTx::None;
#endif

	if (mt->mt_idx < MT_PACKET_ID_FIRST)
		return;
	LIST_INSERT_HEAD(&sc->sc_txwi.mt_freelist, mt, mt_entry);
	sc->sc_txwi.mt_nfree++;
}

int
mwx_txwi_enqueue(struct mwx_softc *sc, struct mwx_txwi *mt, struct mbuf *m)
{
	struct mwx_txwi_desc *q = &sc->sc_txwi;
	struct mt76_txwi *txp = mt->mt_desc;
	struct mt76_connac_txp_ptr *ptr = &txp->ptr[0];
	uint32_t addr;
	uint16_t len;
	int i, nsegs, rv;

	rv = bus_dmamap_load_mbuf(sc->sc_dmat, mt->mt_map, m,
	    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv == EFBIG && m_defrag(m, M_DONTWAIT) == 0)
		rv = bus_dmamap_load_mbuf(sc->sc_dmat, mt->mt_map, m,
		    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv != 0)
		return rv;

	nsegs = mt->mt_map->dm_nsegs;

	{
		static uint32_t seg_log_count;
		if (seg_log_count < 64) {
			struct mbuf *c;
			int nmb = 0;
			char chain[96];
			size_t off = 0;

			chain[0] = 0;
			for (c = m; c != NULL && off < sizeof(chain) - 12;
			    c = mbuf_next(c), nmb++)
				off += snprintf(chain + off, sizeof(chain) - off,
				    "%zu%s,", mbuf_len(c),
				    (mbuf_flags(c) & MBUF_EXT) ? "e" : "");
			MWX_DEV_LOG(sc,
			    "txseg idx=%u len=%zu nmbuf=%d chain=%s nsegs=%d bounce=%d s0=0x%llx/%llu s1=0x%llx/%llu s2=0x%llx/%llu s3=0x%llx/%llu\n",
			    mt->mt_idx, mbuf_pkthdr_len(m), nmb, chain, nsegs,
			    mt->mt_map->dm_bounce,
			    nsegs > 0 ? (unsigned long long)mt->mt_map->dm_segs[0].ds_addr : 0ULL,
			    nsegs > 0 ? (unsigned long long)mt->mt_map->dm_segs[0].ds_len : 0ULL,
			    nsegs > 1 ? (unsigned long long)mt->mt_map->dm_segs[1].ds_addr : 0ULL,
			    nsegs > 1 ? (unsigned long long)mt->mt_map->dm_segs[1].ds_len : 0ULL,
			    nsegs > 2 ? (unsigned long long)mt->mt_map->dm_segs[2].ds_addr : 0ULL,
			    nsegs > 2 ? (unsigned long long)mt->mt_map->dm_segs[2].ds_len : 0ULL,
			    nsegs > 3 ? (unsigned long long)mt->mt_map->dm_segs[3].ds_addr : 0ULL,
			    nsegs > 3 ? (unsigned long long)mt->mt_map->dm_segs[3].ds_len : 0ULL);
			seg_log_count++;
		}
	}
	if (nsegs > MT_HW_TXP_MAX_BUF_NUM) {
		MWX_DEV_LOG(sc, "txseg idx=%u too many segments %d, dropping\n",
		    mt->mt_idx, nsegs);
		bus_dmamap_unload(sc->sc_dmat, mt->mt_map);
		return EFBIG;
	}

	bus_dmamap_sync(sc->sc_dmat, mt->mt_map, 0, mt->mt_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	txp->msdu_id[0] = htole16(mt->mt_idx | MT_MSDU_ID_VALID);
	mt->mt_mbuf = m;

	bus_dmamap_sync(sc->sc_dmat, q->mt_map, 0, q->mt_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);
	for (i = 0; i < nsegs; i++) {
		KASSERT(mt->mt_map->dm_segs[i].ds_addr <= UINT32_MAX);
		KASSERT(mt->mt_map->dm_segs[i].ds_len <= MT_TXD_LEN_MASK);
		addr = mt->mt_map->dm_segs[i].ds_addr;
		len = mt->mt_map->dm_segs[i].ds_len;

		if (i == nsegs - 1)
			len |= MT_TXD_LEN_LAST;

		if ((i & 1) == 0) {
			ptr->buf0 = htole32(addr);
			ptr->len0 = htole16(len);
		} else {
			ptr->buf1 = htole32(addr);
			ptr->len1 = htole16(len);
			ptr++;
		}
	}
	bus_dmamap_sync(sc->sc_dmat, q->mt_map, 0, q->mt_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	return 0;
}

int
mwx_queue_alloc(struct mwx_softc *sc, struct mwx_queue *q, int count,
    uint32_t regbase)
{
	int error, nsegs, i;
	bus_size_t size = count * sizeof(*q->mq_desc);

	MWX_DEV_LOG(sc, "queue alloc start regbase=0x%08x count=%d size=%zu\n",
	    regbase, count, (size_t)size);
	q->mq_regbase = regbase;
	q->mq_count = count;

	error = bus_dmamap_create(sc->sc_dmat, size, 1, size, 0,
	    BUS_DMA_NOWAIT, &q->mq_map);
	if (error != 0) {
		printf("%s: could not create desc DMA map\n", DEVNAME(sc));
		goto fail;
	}

	/*
	 * Ring descriptors are touched by the CPU for every frame; keep them
	 * cacheable. The allocation is not zero-filled, so clear it below.
	 */
	error = bus_dmamem_alloc_cached(sc->sc_dmat, size, PAGE_SIZE,
	    &q->mq_seg, &nsegs);
	if (error != 0) {
		printf("%s: could not allocate DMA memory\n", DEVNAME(sc));
		goto fail;
	}

	error = bus_dmamem_map(sc->sc_dmat, &q->mq_seg, nsegs, size,
	    (void **)&q->mq_desc, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: can't map desc DMA memory\n", DEVNAME(sc));
		goto fail;
	}
	memset(q->mq_desc, 0, size);

	error = bus_dmamap_load(sc->sc_dmat, q->mq_map, &q->mq_seg,
	    BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: could not load desc DMA map\n", DEVNAME(sc));
		goto fail;
	}

	q->mq_data = (struct mwx_queue_data *)mallocarray(count, sizeof(*q->mq_data),
	    M_DEVBUF, M_NOWAIT | M_ZERO);
	if (q->mq_data == NULL) {
		printf("%s: could not allocate soft data\n", DEVNAME(sc));
		error = ENOMEM;
		goto fail;
	}

	/*
	 * The data ring gets one physically contiguous cacheable block instead
	 * of one mbuf per slot. With mbufs every frame crosses the 32-bit DMA
	 * boundary, so it is copied through a bounce buffer and that copy is
	 * charged to the RX hot path; a raw slot is DMA'd into place and read
	 * directly. Slots stay 2 KB for the MCU and firmware-download rings,
	 * which only carry short messages.
	 */
	if (regbase == MT_RX_DATA_RING_BASE) {
		u_int slot = MWX_RX_SLOT_SIZE;
		bus_dma_segment_t rxseg[MWX_RX_MEM_SEGS_MAX];
		bus_size_t bsz;
		int rsegs = 0, contig, j;

		for (;;) {
			contig = 1;
			bsz = (bus_size_t)count * slot;
			error = bus_dmamem_alloc_cached(sc->sc_dmat, bsz,
			    PAGE_SIZE, rxseg, &rsegs);
			if (error == 0 && (rsegs < 1 ||
			    rsegs > MWX_RX_MEM_SEGS_MAX)) {
				if (rsegs > MWX_RX_MEM_SEGS_MAX)
					(void)bus_dmamem_free(sc->sc_dmat,
					    rxseg, rsegs);
				error = ENOMEM;
			}
			if (error == 0) {
				/* Slot i is addressed as base + i * slot. */
				for (j = 1; j < rsegs; j++)
					if (rxseg[j - 1].ds_addr +
					    rxseg[j - 1].ds_len !=
					    rxseg[j].ds_addr) {
						contig = 0;
						break;
					}
				if (!contig) {
					(void)bus_dmamem_free(sc->sc_dmat,
					    rxseg, rsegs);
					error = ENOMEM;
				}
			}
			if (error == 0)
				break;
			if (slot == MT_RX_BUF_SIZE) {
				printf("%s: could not allocate RX buffers\n",
				    DEVNAME(sc));
				goto fail;
			}
			printf("%s: %u-byte RX slots unusable (%d), using %d\n",
			    DEVNAME(sc), slot, error, MT_RX_BUF_SIZE);
			slot = MT_RX_BUF_SIZE;
		}

		error = bus_dmamem_map(sc->sc_dmat, rxseg, rsegs, bsz,
		    &q->mq_rx_va, BUS_DMA_NOWAIT);
		if (error != 0) {
			(void)bus_dmamem_free(sc->sc_dmat, rxseg, rsegs);
			printf("%s: could not map RX buffers\n", DEVNAME(sc));
			goto fail;
		}
		q->mq_rx_seg = (bus_dma_segment_t *)mallocarray(rsegs,
		    sizeof(bus_dma_segment_t), M_DEVBUF, M_NOWAIT);
		if (q->mq_rx_seg == NULL) {
			(void)bus_dmamem_free(sc->sc_dmat, rxseg, rsegs);
			error = ENOMEM;
			goto fail;
		}
		memcpy(q->mq_rx_seg, rxseg, rsegs * sizeof(bus_dma_segment_t));
		q->mq_rx_nsegs = rsegs;
		q->mq_rx_len = bsz;
		q->mq_buf_size = slot;
		q->mq_raw = 1;
		for (i = 0; i < (int)count; i++) {
			q->mq_data[i].md_paddr =
			    q->mq_rx_seg[0].ds_addr + (bus_addr_t)i * slot;
			q->mq_data[i].md_va =
			    (void *)((uint8_t *)q->mq_rx_va + (size_t)i * slot);
		}
	}

	for (i = 0; i < count; i++) {
		if (q->mq_raw)
			break;		/* raw slots need no mbuf DMA map */
		error = bus_dmamap_create(sc->sc_dmat, MT_MAX_SIZE,
		    MT_MAX_SCATTER, MT_MAX_SIZE, 0, BUS_DMA_NOWAIT,
		    &q->mq_data[i].md_map);
		if (error != 0) {
			printf("%s: could not create data DMA map\n",
			    DEVNAME(sc));
			goto fail;
		}
	}

	mwx_queue_reset(sc, q);
	MWX_DEV_LOG(sc, "queue alloc ok regbase=0x%08x count=%d dma=0x%llx\n",
	    regbase, count, (unsigned long long)q->mq_map->dm_segs[0].ds_addr);
	return 0;

fail:
	MWX_DEV_LOG(sc, "queue alloc failed regbase=0x%08x error=%d\n",
	    regbase, error);
	mwx_queue_free(sc, q);
	return error;
}

void
mwx_queue_free(struct mwx_softc *sc, struct mwx_queue *q)
{
	if (q->mq_data != NULL) {
		int i;
		for (i = 0; i < q->mq_count; i++) {
			struct mwx_queue_data  *md = &q->mq_data[i];
			bus_dmamap_destroy(sc->sc_dmat, md->md_map);
			m_freem(md->md_mbuf);
		}
		free(q->mq_data, M_DEVBUF, q->mq_count * sizeof(*q->mq_data));
	}

	if (q->mq_desc != NULL) {
		bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0,
			q->mq_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_dmat, q->mq_map);
	}

	/*
	 * XXX TODO this is probably not correct as a check, should use
	 * some state variable bitfield to decide which steps need to be run.
	 */
	if (q->mq_seg.ds_len != 0)
		bus_dmamem_unmap(sc->sc_dmat, (caddr_t)q->mq_desc,
			q->mq_count * sizeof(*q->mq_desc));
	if (q->mq_partial != NULL) {
		m_freem(q->mq_partial);
		q->mq_partial = q->mq_partial_tail = NULL;
	}
	if (q->mq_rx_va != NULL)
		bus_dmamem_unmap(sc->sc_dmat, (caddr_t)q->mq_rx_va,
		    q->mq_rx_len);
	if (q->mq_rx_seg != NULL) {
		(void)bus_dmamem_free(sc->sc_dmat, q->mq_rx_seg,
		    q->mq_rx_nsegs);
		free(q->mq_rx_seg, M_DEVBUF,
		    q->mq_rx_nsegs * sizeof(bus_dma_segment_t));
		q->mq_rx_seg = NULL;
	}
	if (q->mq_seg.ds_len != 0)
		bus_dmamem_free(sc->sc_dmat, &q->mq_seg, 1);
	if (q->mq_map != NULL)
		bus_dmamap_destroy(sc->sc_dmat, q->mq_map);

	memset(q, 0, sizeof(*q));
}

void
mwx_queue_reset(struct mwx_softc *sc, struct mwx_queue *q)
{
	int i;
	uint32_t dmaaddr;
	struct mwx_queue_data *md;

	/* clear descriptors */
	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	for (i = 0; i < q->mq_count; i++) {
		q->mq_desc[i].buf0 = 0;
		q->mq_desc[i].buf1 = 0;
		q->mq_desc[i].info = 0;
		q->mq_desc[i].ctrl = htole32(MT_DMA_CTL_DMA_DONE);
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	/* reset DMA registers */
	KASSERT(q->mq_map->dm_nsegs == 1);
	KASSERT(q->mq_map->dm_segs[0].ds_addr <= UINT32_MAX);
	dmaaddr	= q->mq_map->dm_segs[0].ds_addr;
	mwx_write(sc, q->mq_regbase + MT_DMA_DESC_BASE, dmaaddr);
	mwx_write(sc, q->mq_regbase + MT_DMA_RING_SIZE, q->mq_count);
	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, 0);
	mwx_write(sc, q->mq_regbase + MT_DMA_DMA_IDX, 0);
	q->mq_cons = 0;
	q->mq_prod = 0;
	__atomic_store_n(&q->mq_cleanup_state, 0u, __ATOMIC_RELEASE);

	/* free buffers */
	if (q->mq_partial != NULL) {
		/* A raw-ring record carried across drains must not survive a reset. */
		m_freem(q->mq_partial);
		q->mq_partial = q->mq_partial_tail = NULL;
		q->mq_partial_discard = false;
	}
	for (i = 0; i < q->mq_count; i++) {
		md = &q->mq_data[i];
		if (md->md_mbuf != NULL) {
			bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
			    md->md_map->dm_mapsize,
			    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
			bus_dmamap_unload(sc->sc_dmat, md->md_map);
			m_freem(md->md_mbuf);
			md->md_mbuf = NULL;
		}
		if (md->md_txwi != NULL) {
			/* return TXWI (and its frame) owned by this slot */
			mwx_txwi_put(sc, md->md_txwi);
			md->md_txwi = NULL;
		}
	}
}

int
mwx_buf_fill(struct mwx_softc *sc, struct mwx_queue *q,
    struct mwx_queue_data *md, struct mwx_desc *desc)
{
	struct mbuf *m;
	uint32_t buf0, len0, ctrl;
	int rv;

	/* Raw slot: the DMA address is fixed, nothing to allocate or map. */
	if (q->mq_raw) {
		desc->buf0 = htole32(md->md_paddr);
		desc->buf1 = 0;
		desc->info = 0;
		desc->ctrl = htole32(MT_DMA_CTL_SD_LEN0(q->mq_buf_size) |
		    MT_DMA_CTL_LAST_SEC0);
		return (0);
	}

	m = MCLGETL(NULL, M_DONTWAIT, MT_RX_BUF_SIZE);
	if (m == NULL)
		return (ENOMEM);

	mbuf_setlen(m, MT_RX_BUF_SIZE);
	mbuf_pkthdr_setlen(m, MT_RX_BUF_SIZE);

	rv = bus_dmamap_load_mbuf(sc->sc_dmat, md->md_map, m,
	     BUS_DMA_READ | BUS_DMA_NOWAIT);
	if (rv != 0) {
		printf("%s: could not load data, %d\n", DEVNAME(sc), rv);
		m_freem(m);
		return (rv);
	}

	bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
	    md->md_map->dm_mapsize, BUS_DMASYNC_PREREAD);

	md->md_mbuf = m;

	KASSERT(md->md_map->dm_nsegs == 1);
	KASSERT(md->md_map->dm_segs[0].ds_addr <= UINT32_MAX);
	buf0 = md->md_map->dm_segs[0].ds_addr;
	len0 = md->md_map->dm_segs[0].ds_len;
	ctrl = MT_DMA_CTL_SD_LEN0(len0);
	ctrl |= MT_DMA_CTL_LAST_SEC0;

	desc->buf0 = htole32(buf0);
	desc->buf1 = 0;
	desc->info = 0;
	desc->ctrl = htole32(ctrl);

	return 0;
}

int
mwx_queue_fill(struct mwx_softc *sc, struct mwx_queue *q)
{
	u_int idx, last;
	int rv;

	last = (q->mq_count + q->mq_cons - 1) % q->mq_count;
	idx = q->mq_prod;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	while (idx != last) {
		rv = mwx_buf_fill(sc, q, &q->mq_data[idx], &q->mq_desc[idx]);
		if (rv != 0) {
			printf("%s: could not fill data, slot %d err %d\n",
			    DEVNAME(sc), idx, rv);
			return rv;
		}
		idx = (idx + 1) % q->mq_count;
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_prod = idx;
	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, q->mq_prod);

	return 0;
}

int
mwx_dma_alloc(struct mwx_softc *sc)
{
	int rv;

	MWX_DEV_LOG(sc, "dma alloc start\n");
	/* TX queues */
	if ((rv = mwx_queue_alloc(sc, &sc->sc_txq, MWX_TX_RING_COUNT,
	    MT_TX_DATA_RING_BASE)) != 0)
		return rv;
	if ((rv = mwx_queue_alloc(sc, &sc->sc_txmcuq, 256,
	    MT_TX_MCU_RING_BASE)) != 0)
		return rv;
	if ((rv = mwx_queue_alloc(sc, &sc->sc_txfwdlq, 16 /* XXX */,
	    MT_TX_FWDL_RING_BASE)) != 0)
		return rv;

	/* RX queues */
	if ((rv = mwx_queue_alloc(sc, &sc->sc_rxq, MWX_RX_RING_COUNT,
	    MT_RX_DATA_RING_BASE)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxq)) != 0)
		return rv;
	if ((rv = mwx_queue_alloc(sc, &sc->sc_rxmcuq, 256,
	    MT_RX_MCU_RING_BASE)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxmcuq)) != 0)
		return rv;
	if ((rv = mwx_queue_alloc(sc, &sc->sc_rxfwdlq, 16 /* XXX */,
	    MT_RX_FWDL_RING_BASE)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxfwdlq)) != 0)
		return rv;

	/* enable DMA engine */
	mwx_dma_enable(sc);

	MWX_DEV_LOG(sc, "dma alloc complete\n");
	return 0;
}

static void
mwx_txwi_reclaim_all(struct mwx_softc *sc)
{
	struct mwx_txwi_desc *q = &sc->sc_txwi;
	if (q->mt_data == NULL)
		return;
	for (int i = 0; i < q->mt_count; i++) {
		if (q->mt_data[i].mt_busy)
			mwx_txwi_put(sc, &q->mt_data[i]);
	}
}

static void
mwx_mcu_retire_all(struct mwx_softc *sc)
{
	struct mbuf *stale[16] = {};
	bool wake[16] = {};
	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	for (int seq = 1; seq < nitems(sc->sc_mcu_wait); ++seq) {
		auto &slot = sc->sc_mcu_wait[seq];
		if (slot.mcu_state == 1) {
			/* Every Sync slot stays owned by its waiter until the waiter reclaims it. */
			if (slot.mcu_done == 0) {
				stale[seq] = slot.mcu_m;
				slot.mcu_m = NULL;
				slot.mcu_error = ECONNRESET;
				slot.mcu_done = 1;
				wake[seq] = true;
			}
		} else {
			stale[seq] = slot.mcu_m;
			slot.mcu_m = NULL;
			slot.mcu_cmd = 0;
			slot.mcu_int = 0;
			slot.mcu_error = 0;
			slot.mcu_done = 0;
			slot.mcu_state = 0;
		}
	}
#if defined(MTK_AWDL_HAL)
	sc->sc_offchan_late_mask = 0;
	sc->sc_awdl_late_seq = 0;
	memset(sc->sc_offchan_late_until, 0, sizeof(sc->sc_offchan_late_until));
#endif
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);
	for (int seq = 1; seq < nitems(sc->sc_mcu_wait); ++seq) {
		if (wake[seq])
			wakeup(&sc->sc_mcu_wait[seq]);
		if (stale[seq] != NULL)
			m_freem(stale[seq]);
	}
}

static int
mwx_dma_reset_rings_locked(struct mwx_softc *sc)
{
	int rv;

#if defined(MTK_AWDL_HAL)
	sc->sc_offchan.clearManagement();
	mwx_awdl_amsdu_purge(sc);
	for (auto &reorder : sc->sc_awdl_reorder)
		reorder.clear([](const MtkAwdl::ReorderEntry<mbuf_t> &e) { mwx_awdl_rx_free_chain(e.packet); });
#endif
	/* TX queues (serialize MCU TX rings against concurrent producers via sc_mcu_lock) */
	mwx_queue_reset(sc, &sc->sc_txq);
	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	sc->sc_dma_reset_gen++;
	mwx_queue_reset(sc, &sc->sc_txmcuq);
	mwx_queue_reset(sc, &sc->sc_txfwdlq);
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);

	/* RX queues */
	mwx_queue_reset(sc, &sc->sc_rxq);
	mwx_queue_reset(sc, &sc->sc_rxmcuq);
	mwx_queue_reset(sc, &sc->sc_rxfwdlq);

	/* Reclaim busy TXWI tokens already detached from TX descriptors before TX_FREE arrived. */
	mwx_txwi_reclaim_all(sc);
	/* Retire all pre-reset MCU waiters and timed-out sequence slots across the reset boundary. */
	mwx_mcu_retire_all(sc);

	/* refill RX queues */
	if ((rv = mwx_queue_fill(sc, &sc->sc_rxq)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxmcuq)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxfwdlq)) != 0)
		return rv;

	/* enable DMA engine */
	mwx_dma_enable(sc);
	sc->sc_dma_resetting = 0;
	OSSynchronizeIO();
	return 0;
}

int
mwx_dma_reset(struct mwx_softc *sc, int fullreset)
{
	int rv;
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;

	DPRINTF("%s: DMA reset\n", DEVNAME(sc));

	/*
	 * Quiesce the interrupt workloop before touching hardware or ring state so
	 * an already-entered mwx_intr cannot race on mq_partial or descriptors.
	 */
	if (ih && ih->workloop) {
		ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
			auto *sc = static_cast<struct mwx_softc *>(arg);
			sc->sc_dma_resetting = 1;
			OSSynchronizeIO();
			if (sc->sc_memh)
				mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
			return kIOReturnSuccess;
		}, ih, sc);
	} else {
		sc->sc_dma_resetting = 1;
		OSSynchronizeIO();
		if (sc->sc_memh)
			mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	}

	if ((rv = mwx_dma_disable(sc, fullreset)) != 0)
		return rv;
	if (fullreset)
		if ((rv = mwx_wfsys_reset(sc)) != 0)
			return rv;
	if (fullreset)
		sc->sc_sta_added = 0;

	if (ih && ih->workloop) {
		int ringRv = 0;
		ih->workloop->runAction([](OSObject *, void *arg, void *outRv, void *, void *) -> IOReturn {
			*static_cast<int *>(outRv) = mwx_dma_reset_rings_locked(
			    static_cast<struct mwx_softc *>(arg));
			return kIOReturnSuccess;
		}, ih, sc, &ringRv);
		rv = ringRv;
	} else {
		rv = mwx_dma_reset_rings_locked(sc);
	}

	return rv;
}

void
mwx_dma_free(struct mwx_softc *sc)
{
	/* TX queues */
	mwx_queue_free(sc, &sc->sc_txq);
	mwx_queue_free(sc, &sc->sc_txmcuq);
	mwx_queue_free(sc, &sc->sc_txfwdlq);

	/* RX queues */
	mwx_queue_free(sc, &sc->sc_rxq);
	mwx_queue_free(sc, &sc->sc_rxmcuq);
	mwx_queue_free(sc, &sc->sc_rxfwdlq);
}

static inline int
mwx_dma_free_slots(struct mwx_queue *q)
{
	int free = q->mq_count - 1;
	free += q->mq_cons;
	free -= q->mq_prod;
	free %= q->mq_count;
	return free;
}

int
mwx_dma_tx_enqueue(struct mwx_softc *sc, struct mwx_queue *q, struct mbuf *m)
{
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	int i, nsegs, idx, rv;

	idx = q->mq_prod;
	md = &q->mq_data[idx];
	desc = &q->mq_desc[idx];

	rv = bus_dmamap_load_mbuf(sc->sc_dmat, md->md_map, m,
	    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv == EFBIG && m_defrag(m, M_DONTWAIT) == 0)
		rv = bus_dmamap_load_mbuf(sc->sc_dmat, md->md_map, m,
		    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv != 0)
		return rv;

	nsegs = md->md_map->dm_nsegs;

	/* check if there is enough space */
	if ((nsegs + 1)/2 > mwx_dma_free_slots(q)) {
		bus_dmamap_unload(sc->sc_dmat, md->md_map);
		return EBUSY;
	}

	bus_dmamap_sync(sc->sc_dmat, md->md_map, 0, md->md_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);
	md->md_mbuf = m;
	md->md_txwi = NULL;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);
	for (i = 0; i < nsegs; i += 2) {
		uint32_t	buf0, buf1 = 0;
		uint32_t	len0, len1 = 0, ctrl;

		KASSERT(md->md_map->dm_segs[i].ds_addr <= UINT32_MAX);
		buf0 = md->md_map->dm_segs[i].ds_addr;
		len0 = md->md_map->dm_segs[i].ds_len;
		ctrl = MT_DMA_CTL_SD_LEN0(len0);

		if (i < nsegs - 1) {
			KASSERT(md->md_map->dm_segs[i + 1].ds_addr <=
			    UINT32_MAX);
			buf1 = md->md_map->dm_segs[i + 1].ds_addr;
			len1 = md->md_map->dm_segs[i + 1].ds_len;
			ctrl |= MT_DMA_CTL_SD_LEN1(len1);
		}

		if (i == nsegs - 1)
			ctrl |= MT_DMA_CTL_LAST_SEC0;
		else if (i == nsegs - 2)
			ctrl |= MT_DMA_CTL_LAST_SEC1;

		desc->buf0 = htole32(buf0);
		desc->buf1 = htole32(buf1);
		desc->info = 0;
		desc->ctrl = htole32(ctrl);

		idx = (idx + 1) % q->mq_count;
		KASSERT(idx != q->mq_cons);
		md = &q->mq_data[idx];
		desc = &q->mq_desc[idx];
	}
	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_prod = idx;

	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, q->mq_prod);

	return 0;
}

int
mwx_dma_txwi_enqueue(struct mwx_softc *sc, struct mwx_queue *q,
    struct mwx_txwi *mt, bool doorbell)
{
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	uint32_t buf0, len0, ctrl;
	int idx;

	idx = q->mq_prod;
	md = &q->mq_data[idx];
	desc = &q->mq_desc[idx];

	/* check if there is enough space */
	if (1 > mwx_dma_free_slots(q))
		return EBUSY;

	md->md_txwi = mt;
	md->md_mbuf = NULL;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	buf0 = mt->mt_addr;
	len0 = sizeof(*mt->mt_desc);
	ctrl = MT_DMA_CTL_SD_LEN0(len0);
	ctrl |= MT_DMA_CTL_LAST_SEC0;

	static uint32_t txwi_dma_log_count;
	if (txwi_dma_log_count < 16) {
		MWX_DEV_LOG(sc, "txwi dma idx=%d addr=0x%08x len=%u\n",
		    idx, buf0, len0);
		txwi_dma_log_count++;
	}

	desc->buf0 = htole32(buf0);
	desc->buf1 = 0;
	desc->info = 0;
	desc->ctrl = htole32(ctrl);

	idx = (idx + 1) % q->mq_count;
	KASSERT(idx != q->mq_cons);

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_prod = idx;

	if (doorbell)
		mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, q->mq_prod);

	return 0;
}

void
mwx_dma_tx_cleanup(struct mwx_softc *sc, struct mwx_queue *q)
{
	enum { MQ_CLEANUP_IDLE = 0, MQ_CLEANUP_RUNNING = 1, MQ_CLEANUP_PENDING = 2 };
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	int idx, last;
	unsigned int prev;
	const bool mcuQueue = (q == &sc->sc_txmcuq || q == &sc->sc_txfwdlq);

	if (mcuQueue) {
		struct mbuf *free_head = NULL;
		bool need_wake = false;
		if (sc->sc_mcu_lock)
			IOLockLock(sc->sc_mcu_lock);
		if (!sc->sc_dma_resetting) {
			idx = q->mq_cons;
			last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
			if (last >= 0 && last < (int)q->mq_count && idx != last) {
				bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
				    BUS_DMASYNC_PREWRITE);
				while (idx != last) {
					md = &q->mq_data[idx];
					desc = &q->mq_desc[idx];
					if (md->md_mbuf != NULL) {
						struct mbuf *m = md->md_mbuf;
						md->md_mbuf = NULL;
						bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
						    md->md_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
						bus_dmamap_unload(sc->sc_dmat, md->md_map);
						mbuf_setnextpkt(m, free_head);
						free_head = m;
					}
					desc->buf0 = 0;
					desc->buf1 = 0;
					desc->info = 0;
					desc->ctrl = htole32(MT_DMA_CTL_DMA_DONE);
					idx = (idx + 1) % q->mq_count;
					if (idx == last) {
						int next_last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
						if (next_last < 0 || next_last >= (int)q->mq_count)
							break;
						last = next_last;
					}
				}
				bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
				    BUS_DMASYNC_POSTWRITE);
				q->mq_cons = idx;
				if (q->mq_wakeme) {
					q->mq_wakeme = 0;
					need_wake = true;
				}
			}
		}
		if (sc->sc_mcu_lock)
			IOLockUnlock(sc->sc_mcu_lock);
		if (need_wake)
			wakeup(q);
		while (free_head != NULL) {
			struct mbuf *next = mbuf_nextpkt(free_head);
			mbuf_setnextpkt(free_head, NULL);
			m_freem(free_head);
			free_head = next;
		}
		return;
	}

	if (__atomic_exchange_n(&q->mq_cleanup_state, MQ_CLEANUP_PENDING,
	    __ATOMIC_ACQ_REL) != MQ_CLEANUP_IDLE)
		return;

	do {
		__atomic_store_n(&q->mq_cleanup_state, MQ_CLEANUP_RUNNING, __ATOMIC_RELEASE);

		idx = q->mq_cons;
		last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);

		if (last >= 0 && last < (int)q->mq_count && idx != last) {
			bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
			    BUS_DMASYNC_PREWRITE);

			while (idx != last) {
				md = &q->mq_data[idx];
				desc = &q->mq_desc[idx];

				if (md->md_mbuf != NULL) {
					struct mbuf *m = md->md_mbuf;
					md->md_mbuf = NULL;
					bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
					    md->md_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
					bus_dmamap_unload(sc->sc_dmat, md->md_map);
					if (m != NULL)
						m_freem(m);
				}
				if (md->md_txwi != NULL) {
					static uint32_t txwi_ack_log_count;

					/* TXWI cleanup is driven by the firmware TX free event. */
					md->md_txwi = NULL;
					if (txwi_ack_log_count < 32) {
						MWX_DEV_LOG(sc, "txwi acked idx=%d\n", idx);
						txwi_ack_log_count++;
					}
				}

				/* clear DMA desc just to be sure */
				desc->buf0 = 0;
				desc->buf1 = 0;
				desc->info = 0;
				desc->ctrl = htole32(MT_DMA_CTL_DMA_DONE);

				idx = (idx + 1) % q->mq_count;

				/* check if more data made it in */
				if (idx == last) {
					int next_last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
					if (next_last < 0 || next_last >= (int)q->mq_count)
						break;
					last = next_last;
				}
			}

			bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
			    BUS_DMASYNC_POSTWRITE);

			q->mq_cons = idx;
			if (q->mq_wakeme) {
				q->mq_wakeme = 0;
				wakeup(q);
			}
		}

		prev = MQ_CLEANUP_RUNNING;
	} while (!__atomic_compare_exchange_n(&q->mq_cleanup_state, &prev,
	    MQ_CLEANUP_IDLE, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

void
mwx_dma_tx_done(struct mwx_softc *sc)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;

	mwx_dma_tx_cleanup(sc, &sc->sc_txq);
	mwx_dma_tx_cleanup(sc, &sc->sc_txmcuq);
	mwx_dma_tx_cleanup(sc, &sc->sc_txfwdlq);

	if (ifq_is_oactive(&ifp->if_snd) && mwx_tx_has_room(sc, 1))
		mwx_tx_kick(sc);
}

/* XXX wrong place */
void
mwx_dma_rx_process(struct mwx_softc *sc, struct mbuf_list *ml)
{
#if MTK_PERF
	MpTimer perf(mp_rx_process_samples);
#endif

	struct mbuf_list mlout = MBUF_LIST_INITIALIZER();
	struct mbuf *m;
	uint32_t *data, rxd, type, flag;
	uint32_t event_count = 0, notify_count = 0, normal_mcu_count = 0;
	uint32_t normal_count = 0, unknown_count = 0;
	uint32_t first_unknown_type = 0, first_unknown_flag = 0, first_unknown_rxd = 0;

#if defined(MTK_AWDL_HAL)
	sc->sc_awdl_in_rx_batch = true;
	sc->sc_awdl_rx_batch_dirty = false;
#endif
	while ((m = ml_dequeue(ml)) != NULL) {
		data = mtod(m, uint32_t *);
		rxd = le32toh(data[0]);

		type = MT_RXD0_PKT_TYPE_GET(rxd);
		flag = (rxd & MT_RXD0_PKT_FLAG_MASK) >> MT_RXD0_PKT_FLAG_SHIFT;

		if (type == PKT_TYPE_RX_EVENT && flag == 0x1)
			type = PKT_TYPE_NORMAL_MCU;

		switch (type) {
		case PKT_TYPE_RX_EVENT:
			event_count++;
			mwx_mcu_rx_event(sc, m);
			break;
		case PKT_TYPE_TXRX_NOTIFY:
			notify_count++;
			mwx_mac_tx_free(sc, m);
			break;
		case PKT_TYPE_TXS:
#if defined(MTK_AWDL_HAL)
			if (sc->sc_awdl_peer.active) {
				uint32_t report[8];
				const size_t length = mbuf_pkthdr_len(m);
				for (size_t offset = 8; offset <= length && length - offset >= sizeof(report);
				    offset += sizeof(report)) {
					if (mbuf_copydata(m, offset, sizeof(report), report))
						break;
					if ((le32toh(report[3])>>24) == MtkAwdl::llwTxStatusPid) {
						auto &n = sc->sc_awdl_completions.llwNegotiation;
						const auto prev = n.matched;
						const auto now = mwx_now_us();
						n.report(le32toh(report[0]),le32toh(report[1]),le32toh(report[2]),
						    le32toh(report[3]),MwxAwdlPeer::wcid,now);
						if (n.matched!=prev && !(le32toh(report[0]) & (7u<<16)))
							sc->sc_awdl_peer.llw.confirmed(n.last,now);
						continue;
					}
					sc->sc_awdl_completions.peerTxStatus.record(le32toh(report[0]),
					    le32toh(report[2]), le32toh(report[3]), MwxAwdlPeer::wcid);
				}
			}
#endif
			m_freem(m);
			break;
		case PKT_TYPE_NORMAL_MCU:
			normal_mcu_count++;
			mwx_rx(sc, m, &mlout);
			break;
		case PKT_TYPE_NORMAL:
			normal_count++;
			mwx_rx(sc, m, &mlout);
			break;
		default:
			if (unknown_count == 0) {
				first_unknown_type = type;
				first_unknown_flag = flag;
				first_unknown_rxd = rxd;
			}
			unknown_count++;
			m_freem(m);
			break;
		}
	}

	if (event_count || notify_count || normal_mcu_count ||
	    normal_count || unknown_count) {
		sc->sc_rx_pkt_event += event_count;
		sc->sc_rx_pkt_txrx_notify += notify_count;
		sc->sc_rx_pkt_normal_mcu += normal_mcu_count;
		sc->sc_rx_pkt_normal += normal_count;
		sc->sc_rx_pkt_unknown += unknown_count;
		if (sc->sc_rx_process_events < 64 || unknown_count != 0) {
			MWX_DEV_LOG(sc,
			    "rx process event=%u notify=%u normal_mcu=%u normal=%u unknown=%u totals e=%u n=%u nmcu=%u norm=%u unk=%u\n",
			    event_count, notify_count, normal_mcu_count,
			    normal_count, unknown_count, sc->sc_rx_pkt_event,
			    sc->sc_rx_pkt_txrx_notify,
			    sc->sc_rx_pkt_normal_mcu, sc->sc_rx_pkt_normal,
			    sc->sc_rx_pkt_unknown);
			if (unknown_count != 0) {
				MWX_DEV_LOG(sc,
				    "rx unknown first type=%u flag=0x%x rxd0=0x%08x\n",
				    first_unknown_type, first_unknown_flag,
				    first_unknown_rxd);
			}
		}
		sc->sc_rx_process_events++;
	}

#if defined(MTK_AWDL_HAL)
	sc->sc_awdl_in_rx_batch = false;
	if (sc->sc_awdl_rx_batch_dirty) {
		sc->sc_awdl_rx_batch_dirty = false;
		mtkAwdlFlushRx(sc->sc_awdl_controller);
	}
#endif
	mwx_amsdu_schedule(sc, &mlout);
	if_input(&sc->sc_ic.ic_if, &mlout);
}

void
mwx_dma_rx_dequeue(struct mwx_softc *sc, struct mwx_queue *q,
    struct mbuf_list *ml, int budget, bool *morep)
{
#if MTK_PERF
	MpTimer perf(mp_rx_dequeue_samples);
#endif

	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	struct mbuf *m, *m0 = NULL, *mtail = NULL;
	int idx, last, frames = 0;
	bool broken = false;

	if (morep != NULL)
		*morep = false;

	/* A record that spans slots resumes where the last drain stopped. */
	if (q->mq_raw) {
		m0 = q->mq_partial;
		mtail = q->mq_partial_tail;
	}

	idx = q->mq_cons;
	last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);

	if (idx == last)
		return;
	/* card gone or not reinitialized (all-ones read, e.g. after wake) */
	if (last < 0 || last >= (int)q->mq_count)
		return;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	     BUS_DMASYNC_PREREAD);

	while (idx != last) {
		uint32_t ctrl, seglen;
		void *src;

		md = &q->mq_data[idx];
		desc = &q->mq_desc[idx];

		/*
		 * Only take descriptors the DMA engine marked done. Trusting
		 * DMA_IDX alone can consume a slot before the writeback lands
		 * and leave cons ahead of the hardware, after which the ring
		 * never refills.
		 */
		if ((le32toh(desc->ctrl) & MT_DMA_CTL_DMA_DONE) == 0)
			break;

		/* only buf0 is used on RX rings */
		ctrl = le32toh(desc->ctrl);
		seglen = MT_DNA_CTL_SD_GET_LEN0(ctrl);

		if (q->mq_raw) {
			/*
			 * Raw slots are DMA'd straight into the preallocated
			 * block: no map to unload and no bounce copy to
			 * service, so read the slot where it landed.
			 */
			if (md->md_va == NULL || seglen == 0 ||
			    seglen > q->mq_buf_size) {
				static uint32_t rx_raw_badlen;

				if (rx_raw_badlen++ < 8)
					MWX_DEV_LOG(sc,
					    "rx slot %d raw len=%u max=%u\n",
					    idx, seglen, q->mq_buf_size);
				/* Skip the bad slot: leaving mq_cons on it would
				 * retry the same descriptor forever. */
				if (m0 != NULL) {
					m_freem(m0);
					m0 = mtail = NULL;
				}
				q->mq_partial_discard = false;
				idx = (idx + 1) % q->mq_count;
				broken = true;
				break;
			}
			src = md->md_va;
		} else {
			/* Unloading clears dm_mapsize before the descriptor is checked. */
			const auto mapped_size = md->md_map->dm_mapsize;

			bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
			    mapped_size, BUS_DMASYNC_POSTREAD);
			bus_dmamap_unload(sc->sc_dmat, md->md_map);

			/* dequeue mbuf */
			m = md->md_mbuf;
			if (m == NULL) {
				/* ring out of sync with the hardware: let a reset fix it */
				static uint32_t rx_empty_log;
				if (rx_empty_log++ < 8)
					MWX_DEV_LOG(sc, "rx slot %d without buffer (dma idx %d)\n",
					    idx, last);
				mwx_reset(sc);
				broken = true;
				break;
			}
			md->md_mbuf = NULL;

			if (seglen == 0 || seglen > mapped_size) {
				static uint32_t rx_badlen_log;
				if (rx_badlen_log++ < 8)
					MWX_DEV_LOG(sc, "rx slot %d invalid len=%u max=%u\n",
					    idx, seglen, (uint32_t)mapped_size);
				m_freem(m);
				if (m0 != NULL) {
					m_freem(m0);
					m0 = mtail = NULL;
				}
				idx = (idx + 1) % q->mq_count;
				broken = true;
				break;
			}
			mbuf_setlen(m, seglen);
			src = mtod(m, void *);
		}
#if MTK_PERF
		mp_add(mp_rx_desc);
		mp_add(mp_rx_desc_bytes, seglen);
#endif

		if (q->mq_raw) {
			uint32_t have = m0 != NULL ? mbuf_pkthdr_len(m0) : 0;

			/*
			 * Refuse to grow a record without bound: a device that
			 * never sets LAST must not allocate forever.
			 */
			if (seglen != 0 && !q->mq_partial_discard &&
			    have + seglen > MWX_RX_RECORD_MAX) {
				if (m0 != NULL) {
					m_freem(m0);
					m0 = mtail = NULL;
				}
				q->mq_partial_discard = true;
#if MTK_PERF
				mp_add(mp_rx_partial_drop);
#endif
			}
			if (seglen != 0 && !q->mq_partial_discard) {
				struct mbuf *n = NULL;
				u_int32_t chunks = 1;

				if (mbuf_allocpacket(M_DONTWAIT, seglen,
				    &chunks, &n) != 0 || n == NULL)
					break;	/* descriptor stays with us */
				memcpy(mtod(n, void *), src, seglen);
				mbuf_setlen(n, seglen);
				if (m0 == NULL) {
					m0 = mtail = n;
					mbuf_pkthdr_setlen(m0, seglen);
				} else {
					mbuf_setnext(mtail, n);
					mtail = n;
					mbuf_pkthdr_setlen(m0, have + seglen);
				}
			}
		} else {
			if (m0 == NULL) {
				m0 = mtail = m;
				mbuf_pkthdr_setlen(m0, mbuf_len(m));
			} else {
				mbuf_setnext(mtail, m);
				mtail = m;
				mbuf_pkthdr_setlen(m0, mbuf_pkthdr_len(m0) + mbuf_len(m));
			}
		}

		/* check if this was the last mbuf of the chain */
		if (ctrl & MT_DMA_CTL_LAST_SEC0) {
#if MTK_PERF
			mp_add(mp_rx_records);
			mp_add(mp_rx_record_bytes,
			    m0 != NULL ? mbuf_pkthdr_len(m0) : 0);
#endif
			if (m0 != NULL && q->mq_partial_discard) {
				m_freem(m0);
			} else if (m0 != NULL) {
				ml_enqueue(ml, m0);
			}
			m0 = NULL;
			mtail = NULL;
			q->mq_partial_discard = false;
			frames++;
		}

		idx = (idx + 1) % q->mq_count;
		if (budget > 0 && frames >= budget && m0 == NULL)
			break;
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTREAD);

	q->mq_cons = idx;

	if (q->mq_raw) {
		/* Keep an unfinished record for the next drain, drop it on a reset. */
		if (broken && m0 != NULL) {
#if MTK_PERF
			mp_add(mp_rx_partial_drop);
#endif
			m_freem(m0);
			m0 = mtail = NULL;
			q->mq_partial_discard = false;
		}
		q->mq_partial = m0;
		q->mq_partial_tail = mtail;
	} else if (m0 != NULL) {
		/* a chain cut short by the out-of-sync check above */
#if MTK_PERF
		mp_add(mp_rx_partial_drop);
#endif
		m_freem(m0);
		m0 = NULL;
		KASSERT(m0 == NULL);
	}

	if (morep != NULL && !broken && idx != last)
		*morep = true;
}

bool
mwx_dma_rx_done(struct mwx_softc *sc, struct mwx_queue *q)
{
	const int batch = 128;
	const int max_chunks = 4;
	bool more = false;

	for (int chunk = 0; chunk < max_chunks; chunk++) {
		struct mbuf_list ml = MBUF_LIST_INITIALIZER();

		more = false;
		mwx_dma_rx_dequeue(sc, q, &ml, batch, &more);
		if (ml_empty(&ml) && !more)
			break;

		if (!ml_empty(&ml)) {
#if MTK_PERF
			{
				MpTimer fill(mp_rx_refill_samples);
				if (mwx_queue_fill(sc, q)) mp_add(mp_rx_refill_fail);
			}
#else
			mwx_queue_fill(sc, q);	/* TODO what if it fails, run timer? */
#endif
			mwx_dma_rx_process(sc, &ml);
		}
		if (!more)
			break;
	}

#if MTK_PERF
	if (more) mp_add(mp_rx_budget_more);
#endif
	return more;
}

struct mbuf *
mwx_mcu_alloc_msg(size_t len)
{
	const int headspace = sizeof(struct mwx_mcu_txd);
	struct mbuf *m;

	/* Allocate mbuf with enough space */
	m = MCLGETL(NULL, M_DONTWAIT, len + headspace);
	if (m == NULL)
		return NULL;
	mbuf_setlen(m, len + headspace);
	mbuf_pkthdr_setlen(m, len + headspace);
	m_adj(m, headspace);

	return m;
}

void
mwx_mcu_set_len(struct mbuf *m, void *end)
{
	uint8_t *start = mtod(m, uint8_t *);
	uint8_t *finish = (uint8_t *)end;
	int len = mbuf_pkthdr_len(m), adj;

	KASSERT(start <= finish && finish - start <= len);
	adj = len - (finish - start);
	m_adj(m, -adj);
}

static bool
mwx_mcu_is_uni_status_cmd(uint32_t cmd)
{
	return cmd == MCU_UNI_CMD_DEV_INFO_UPDATE ||
	    cmd == MCU_UNI_CMD_BSS_INFO_UPDATE ||
	    cmd == MCU_UNI_CMD_STA_REC_UPDATE ||
	    cmd == MCU_UNI_CMD_HIF_CTRL ||
	    cmd == MCU_UNI_CMD_OFFLOAD ||
	    cmd == MCU_UNI_CMD_SUSPEND;
}

static uint8_t
mwx_mcu_next_seq(struct mwx_softc *sc)
{
	const uint64_t now = mwx_now_us();
#if defined(MTK_AWDL_HAL)
	const uint8_t reserved = sc->sc_awdl_late_seq;
#else
	const uint8_t reserved = 0;
#endif
	/* Reserve each in-flight or timed-out sequence until its response or a reset retires it. */
	for (int tries = 0; tries < 15; ++tries) {
		uint8_t seq = ++sc->sc_mcu_seq & 0x0f;
		if (!seq)
			seq = ++sc->sc_mcu_seq & 0x0f;
		if (seq == reserved)
			continue;
		auto &slot = sc->sc_mcu_wait[seq];
		if (slot.mcu_state == 1 || slot.mcu_state == 2)
			continue;
#if defined(MTK_AWDL_HAL)
		if (slot.mcu_state == 3 || (sc->sc_offchan_late_mask & (1u << seq))) {
			if (sc->sc_offchan_late_until[seq] && now >= sc->sc_offchan_late_until[seq]) {
				slot.mcu_state = 0;
				slot.mcu_done = 0;
				slot.mcu_cmd = 0;
				slot.mcu_error = 0;
				sc->sc_offchan_late_mask &= ~(1u << seq);
				sc->sc_offchan_late_until[seq] = 0;
			} else {
				continue;
			}
		}
#else
		if (slot.mcu_state == 3)
			continue;
#endif
		return seq;
	}
	return 0;
}

int
mwx_mcu_send_mbuf(struct mwx_softc *sc, uint32_t cmd, struct mbuf *m, int *seqp)
{
	struct mwx_uni_txd *uni_txd;
	struct mwx_mcu_txd *mcu_txd;
	struct mwx_queue *q;
	uint32_t *txd, val;
	int rv, txd_len = 0, mcu_cmd = cmd & MCU_CMD_FIELD_ID_MASK;
	int tot_len, len = mbuf_pkthdr_len(m);
	size_t lead;
	uint8_t seq = 0;
	uint32_t myResetGen = 0;
	bool slotOwned = false;
	bool expectsAck = false;
	struct mbuf *staleSlotMbuf = NULL;

	if (cmd == MCU_CMD_FW_SCATTER) {
		myResetGen = sc->sc_fwdl_reset_gen;
		q = &sc->sc_txfwdlq;
		goto enqueue;
	}

	txd_len = cmd & MCU_CMD_FIELD_UNI ? sizeof(*uni_txd) : sizeof(*mcu_txd);
	tot_len = txd_len + len;
	lead = m_leadingspace(m);
	if (lead < (size_t)txd_len) {
		static uint32_t rebuild_log_count;
		struct mbuf *n;

		if (rebuild_log_count < 32) {
			MWX_DEV_LOG(sc,
			    "MCU tx mbuf rebuild cmd=0x%08x len=%d lead=%zu txd_len=%d\n",
			    cmd, len, lead, txd_len);
			rebuild_log_count++;
		}
		n = MCLGETL(NULL, M_DONTWAIT, len + txd_len);
		if (n == NULL) {
			m_freem(m);
			return ENOMEM;
		}
		mbuf_setlen(n, len + txd_len);
		mbuf_pkthdr_setlen(n, len + txd_len);
		if (len != 0 &&
		    mbuf_copydata(m, 0, len, mtod(n, uint8_t *) + txd_len) != 0) {
			m_freem(n);
			m_freem(m);
			return EINVAL;
		}
		m_freem(m);
		m = n;
	} else {
		m = m_prepend(m, txd_len, M_DONTWAIT);
		if (m == NULL)
			return ENOMEM;
	}
	txd = mtod(m, uint32_t *);
	memset(txd, 0, txd_len);

	val = (tot_len & MT_TXD0_TX_BYTES_MASK) |
	    MT_TX_TYPE_CMD | MT_TXD0_Q_IDX(MT_TX_MCU_PORT_RX_Q0);
	txd[0] = htole32(val);

	val = MT_TXD1_LONG_FORMAT | MT_HDR_FORMAT_CMD;
	txd[1] = htole32(val);

	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	if (sc->sc_dma_resetting) {
		if (sc->sc_mcu_lock)
			IOLockUnlock(sc->sc_mcu_lock);
		m_freem(m);
		return EAGAIN;
	}
	myResetGen = sc->sc_dma_reset_gen;
	seq = mwx_mcu_next_seq(sc);
	if (seq == 0) {
		if (sc->sc_mcu_lock)
			IOLockUnlock(sc->sc_mcu_lock);
		MWX_DEV_LOG(sc, "mcu seq pool exhausted cmd=0x%08x\n", cmd);
		m_freem(m);
		return EBUSY;
	}
	KASSERT(seq < nitems(sc->sc_mcu_wait));

	expectsAck = (seqp != NULL);
	if (cmd & MCU_CMD_FIELD_UNI) {
		uni_txd = (struct mwx_uni_txd *)txd;
		uni_txd->len = htole16(tot_len - sizeof(uni_txd->txd));
		uni_txd->option = MCU_CMD_UNI_EXT_ACK;
		uni_txd->cid = htole16(mcu_cmd);
		uni_txd->s2d_index = CMD_S2D_IDX_H2N;
		uni_txd->pkt_type = MCU_PKT_ID;
		uni_txd->seq = seq;
		expectsAck = true;
	} else {
		mcu_txd = (struct mwx_mcu_txd *)txd;
		mcu_txd->len = htole16(tot_len - sizeof(uni_txd->txd));
		mcu_txd->pq_id = htole16(MCU_PQ_ID(MT_TX_PORT_IDX_MCU,
			MT_TX_MCU_PORT_RX_Q0));
		mcu_txd->pkt_type = MCU_PKT_ID;
		mcu_txd->seq = seq;
		mcu_txd->cid = mcu_cmd;
		mcu_txd->s2d_index = CMD_S2D_IDX_H2N;
		mcu_txd->ext_cid = MCU_GET_EXT_CMD(cmd);

		if (mcu_txd->ext_cid || (cmd & MCU_CMD_FIELD_CE)) {
			if (cmd & MCU_CMD_FIELD_QUERY)
				mcu_txd->set_query = MCU_Q_QUERY;
			else
				mcu_txd->set_query = MCU_Q_SET;
			mcu_txd->ext_cid_ack = !!mcu_txd->ext_cid;
			if (mcu_txd->ext_cid_ack)
				expectsAck = true;
		} else {
			mcu_txd->set_query = MCU_Q_NA;
		}
	}

	if (seqp != NULL || expectsAck) {
		auto &slot = sc->sc_mcu_wait[seq];
		staleSlotMbuf = slot.mcu_m;
		slot.mcu_m = NULL;
		slot.mcu_cmd = cmd;
		slot.mcu_int = 0;
		slot.mcu_error = 0;
		slot.mcu_done = 0;
		slot.mcu_state = (seqp != NULL) ? 1 : 2;
		slotOwned = true;
		if (seqp != NULL)
			*seqp = seq;
	}
	q = &sc->sc_txmcuq;
	/* Fast path: enqueue in the same critical section as seq/slot reservation. */
	rv = mwx_dma_tx_enqueue(sc, q, m);
	if (rv != 0 && rv != EBUSY && slotOwned) {
		memset(&sc->sc_mcu_wait[seq], 0, sizeof(sc->sc_mcu_wait[0]));
		slotOwned = false;
	}
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);
	if (staleSlotMbuf != NULL) {
		m_freem(staleSlotMbuf);
		staleSlotMbuf = NULL;
	}
	if (rv != EBUSY) {
		if (cmd != MCU_CMD_FW_SCATTER) {
			static uint32_t mcu_tx_log_count;
			if (mcu_tx_log_count < 96) {
				MWX_DEV_LOG(sc,
				    "mcu tx cmd=0x%08x seq=%u len=%d txd_len=%d q_reg=0x%08x\n",
				    cmd, seq, len, txd_len, q->mq_regbase);
				mcu_tx_log_count++;
			}
		}
		if (rv != 0)
			m_freem(m);
		return rv;
	}
enqueue:

	if (cmd != MCU_CMD_FW_SCATTER) {
		static uint32_t mcu_tx_log_count;

		if (mcu_tx_log_count < 96) {
			MWX_DEV_LOG(sc,
			    "mcu tx cmd=0x%08x seq=%u len=%d txd_len=%d q_reg=0x%08x\n",
			    cmd, seq, len, txd_len, q->mq_regbase);
			mcu_tx_log_count++;
		}
#ifdef MWX_PACKET_HEXDUMP
		pkt_hex_dump(m);
#endif
	}

	{
		int attempts = 0;
		while (1) {
			if (sc->sc_mcu_lock)
				IOLockLock(sc->sc_mcu_lock);
			if (sc->sc_dma_resetting)
				rv = EAGAIN;
			else if (sc->sc_dma_reset_gen != myResetGen)
				rv = ECONNRESET;
			else
				rv = mwx_dma_tx_enqueue(sc, q, m);
			if (sc->sc_mcu_lock)
				IOLockUnlock(sc->sc_mcu_lock);
			if (rv != EBUSY)
				break;
			if (++attempts > 50000) {
				MWX_LOG("mcu send msg queue busy timeout cmd=0x%08x\n", cmd);
				break;
			}
			q->mq_wakeme = 1;
			mwx_dma_tx_cleanup(sc, q);
			IODelay(200);
		}
	}
	if (rv != 0) {
		if (slotOwned) {
			struct mbuf *retireMbuf = NULL;
			if (sc->sc_mcu_lock)
				IOLockLock(sc->sc_mcu_lock);
			/*
			 * Sync slots (seqp != NULL) remain owned exclusively by this thread across a
			 * DMA reset, while async slots are freed by mwx_mcu_retire_all() and may be
			 * reused once sc_dma_reset_gen advances.
			 */
			if (seqp != NULL || sc->sc_dma_reset_gen == myResetGen) {
				retireMbuf = sc->sc_mcu_wait[seq].mcu_m;
				memset(&sc->sc_mcu_wait[seq], 0,
				    sizeof(sc->sc_mcu_wait[0]));
			}
			if (sc->sc_mcu_lock)
				IOLockUnlock(sc->sc_mcu_lock);
			if (retireMbuf != NULL)
				m_freem(retireMbuf);
		}
		m_freem(m);
	}
	return rv;
}

int
mwx_mcu_send_msg(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len,
    int *seqp)
{
	struct mbuf *m;

	m = mwx_mcu_alloc_msg(len);
	if (m == NULL) {
		MWX_LOG("mcu msg alloc failed cmd=0x%08x len=%zu\n", cmd, len);
		return ENOMEM;
	}

	if (len != 0)
		memcpy(mtod(m, caddr_t), data, len);

	return mwx_mcu_send_mbuf(sc, cmd, m, seqp);
}

int
mwx_mcu_send_wait(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len)
{
	int rv, seq;
	uint32_t status = 0;

	rv = mwx_mcu_send_msg(sc, cmd, data, len, &seq);
	if (rv != 0)
		return rv;
	rv = mwx_mcu_wait_resp_int(sc, cmd, seq, &status);
	if (rv != 0)
		return rv;
	if (mwx_mcu_is_uni_status_cmd(cmd) && status != 0) {
		MWX_DEV_LOG(sc, "mcu cmd=0x%08x rejected status=0x%x\n", cmd, status);
		return EIO;
	}
	return 0;
}

int
mwx_mcu_send_mbuf_wait(struct mwx_softc *sc, uint32_t cmd, struct mbuf *m)
{
	int rv, seq;
	uint32_t status = 0;

	rv = mwx_mcu_send_mbuf(sc, cmd, m, &seq);
	if (rv != 0)
		return rv;
	rv = mwx_mcu_wait_resp_int(sc, cmd, seq, &status);
	if (rv != 0)
		return rv;
	if (mwx_mcu_is_uni_status_cmd(cmd) && status != 0) {
		MWX_DEV_LOG(sc, "mcu cmd=0x%08x rejected status=0x%x\n", cmd, status);
		return EIO;
	}
	return 0;
}

void
mwx_mcu_rx_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct mwx_mcu_rxd *rxd;
	uint32_t cmd, mcu_int = 0;
	uint8_t rxd_eid, rxd_ext_eid, rxd_seq;
	int len, rxd_size;

	rxd_size = MT7921_MCU_RXD_SIZE;
	if ((m = m_pullup(m, sizeof(*rxd) + rxd_size)) == NULL)
		return;
	m_adj(m, rxd_size);
	rxd = mtod(m, struct mwx_mcu_rxd *);

	if (rxd->ext_eid == MCU_EXT_EVENT_RATE_REPORT) {
		printf("%s: MCU_EXT_EVENT_RATE_REPORT COMMAND\n", DEVNAME(sc));
		m_freem(m);
		return;
	}

	len = le16toh(rxd->len);
	/* make sure all the data is in one mbuf */
	if ((m = m_pullup(m, len)) == NULL) {
		printf("%s: mwx_mcu_rx_event m_pullup failed\n", DEVNAME(sc));
		return;
	}
	/* refetch after pullup */
	rxd = mtod(m, struct mwx_mcu_rxd *);
	rxd_eid = rxd->eid;
	rxd_ext_eid = rxd->ext_eid;
	rxd_seq = rxd->seq;
	m_adj(m, sizeof(*rxd));

	switch (rxd_eid) {
	case MCU_EVENT_SCHED_SCAN_DONE:
	case MCU_EVENT_SCAN_DONE:
		mt7921_mcu_scan_event(sc, m);
		break;
#if 0
	case MCU_EVENT_BSS_BEACON_LOSS:
		mt7921_mcu_connection_loss_event(dev, skb);
		break;
	case MCU_EVENT_BSS_ABSENCE:
		mt7921_mcu_bss_event(dev, skb);
		break;
	case MCU_EVENT_DBG_MSG:
		mt7921_mcu_debug_msg_event(dev, skb);
		break;
#endif
	case MCU_EVENT_COREDUMP:
#if defined(MTK_AWDL_HAL)
		if (sc->sc_awdl_peer.bssMayExist && !sc->sc_awdl_peer_quarantined) {
			sc->sc_awdl_peer.active = false;
			sc->sc_awdl_peer.ba.stop(MtkAwdl::PeerBaState::Failed);
			sc->sc_awdl_peer.llw.tx.stop(MtkAwdl::PeerBaState::Failed);
			sc->sc_awdl_peer_quarantined = true;
			mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::FirmwareCoredump, EIO});
		}
#endif
		/* Firmware crashed; force WFSYS reset + firmware reload on recovery. */
		if (!sc->sc_resetting)
			printf("%s: coredump event\n", DEVNAME(sc));
		sc->sc_hard_reset = 1;
		sc->sc_fw_loaded = 0;
		mwx_reset(sc);
		break;
	case MCU_EVENT_LP_INFO:
		mt7921_mcu_low_power_event(sc, m);
		break;
	case MCU_EVENT_TX_DONE:
		mt7921_mcu_tx_done_event(sc, m);
		break;
	case 0x6:
		printf("%s: MAGIC COMMAND\n", DEVNAME(sc));
	default: {
		if (rxd_seq == 0)
			break;
		if (rxd_seq >= nitems(sc->sc_mcu_wait)) {
			printf("%s: mcu rx bad seq %x\n", DEVNAME(sc),
			    rxd_seq);
			break;
		}

		if (sc->sc_mcu_lock)
			IOLockLock(sc->sc_mcu_lock);
		auto &slot = sc->sc_mcu_wait[rxd_seq];
		if (slot.mcu_state == 2) {
			/* Async command ACK: consume and retire sequence slot. */
			slot.mcu_cmd = 0;
			slot.mcu_int = 0;
			slot.mcu_error = 0;
			slot.mcu_done = 0;
			slot.mcu_state = 0;
			if (sc->sc_mcu_lock)
				IOLockUnlock(sc->sc_mcu_lock);
			break;
		}
		if (slot.mcu_state == 3 || slot.mcu_done == -1) {
			/* Late response for a timed-out request: discard and retire slot. */
			slot.mcu_cmd = 0;
			slot.mcu_int = 0;
			slot.mcu_error = 0;
			slot.mcu_done = 0;
			slot.mcu_state = 0;
#if defined(MTK_AWDL_HAL)
			sc->sc_offchan_late_mask &= ~(1u << rxd_seq);
			sc->sc_offchan_late_until[rxd_seq] = 0;
			if (sc->sc_awdl_late_seq == rxd_seq)
				sc->sc_awdl_late_seq = 0;
#endif
			if (sc->sc_mcu_lock)
				IOLockUnlock(sc->sc_mcu_lock);
			break;
		}
		if (slot.mcu_state != 1 || slot.mcu_done != 0) {
			if (sc->sc_mcu_lock)
				IOLockUnlock(sc->sc_mcu_lock);
			break;
		}
		cmd = slot.mcu_cmd;
		bool valid = true;

		if (cmd == MCU_CMD_PATCH_SEM_CONTROL ||
		    cmd == MCU_CMD_PATCH_FINISH_REQ) {
			mcu_int = rxd_ext_eid;
			MWX_DEV_LOG(sc, "MCU patch response cmd=0x%08x seq=%u status=0x%x\n",
			    cmd, rxd_seq, mcu_int);
		} else if (cmd == MCU_EXT_CMD_THERMAL_CTRL) {
			if (mbuf_len(m) < sizeof(uint32_t) * 2)
				valid = false;
			else
				mcu_int = le32toh(mtod(m, uint32_t *)[1]);
		} else if (cmd == MCU_EXT_CMD_EFUSE_ACCESS) {
			//ret = mt7921_mcu_parse_eeprom(sc, m);
			printf("%s: mcu resp no handled yet\n", DEVNAME(sc));
		} else if (mwx_mcu_is_uni_status_cmd(cmd)) {
			struct mt7921_mcu_uni_event *event;

			if (mbuf_len(m) < sizeof(*event)) {
				valid = false;
			} else {
				event = mtod(m, struct mt7921_mcu_uni_event *);
				if (event->cid != (cmd & MCU_CMD_FIELD_ID_MASK)) {
					MWX_DEV_LOG(sc,
					    "mcu rx uni cid mismatch seq=%u got=0x%x expect=0x%x\n",
					    rxd_seq, event->cid, cmd & MCU_CMD_FIELD_ID_MASK);
					valid = false;
				} else {
					mcu_int = le32toh(event->status);
				}
			}
		} else if (cmd == MCU_CE_QUERY_REG_READ) {
			struct mt7921_mcu_reg_event *event;

			if (mbuf_len(m) < sizeof(*event))
				valid = false;
			else {
				event = mtod(m, struct mt7921_mcu_reg_event *);
				mcu_int = le32toh(event->val);
			}
		}

		if (!valid) {
			if (sc->sc_mcu_lock)
				IOLockUnlock(sc->sc_mcu_lock);
			break;
		}

		slot.mcu_int = mcu_int;
		slot.mcu_m = m;
		slot.mcu_done = 1;
		if (sc->sc_mcu_lock)
			IOLockUnlock(sc->sc_mcu_lock);
		wakeup(&slot);
		return;
	}
	}

	m_freem(m);
}

int
mwx_mcu_wait_resp_int(struct mwx_softc *sc, uint32_t cmd, int seq,
    uint32_t *val, bool resetOnTimeout, unsigned timeoutMs)
{
	KASSERT(seq < nitems(sc->sc_mcu_wait));
	const uint64_t deadline = timeoutMs ? mwx_now_us() + uint64_t(timeoutMs) * 1000 : 0;
	int remaining_ms = 3000;
	while (sc->sc_mcu_wait[seq].mcu_done <= 0 && !sc->sc_detaching && remaining_ms > 0) {
		uint64_t ns = MSEC_TO_NSEC(10);
		if (deadline) {
			const auto now = mwx_now_us();
			if (now >= deadline) break;
			const uint64_t rem = (deadline - now) * 1000;
			if (rem < ns) ns = rem;
		} else {
			remaining_ms -= 10;
		}
		tsleep_nsec(&sc->sc_mcu_wait[seq], 0, "mwxwait", ns);
	}
	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	auto &slot = sc->sc_mcu_wait[seq];
	if (slot.mcu_done <= 0) {
		slot.mcu_done = -1;
		slot.mcu_state = 3;
#if defined(MTK_AWDL_HAL)
		if (!resetOnTimeout && !sc->sc_offchan_late_until[seq]) {
			sc->sc_offchan_late_until[seq] = mwx_now_us() + 5000000;
			sc->sc_offchan_late_mask |= 1u << seq;
		}
#endif
		if (sc->sc_mcu_lock)
			IOLockUnlock(sc->sc_mcu_lock);
		if (sc->sc_detaching)
			return ENXIO;
		sc->sc_mcu_timeouts++;
		printf("%s: command %x timeout (seq=%d)\n", DEVNAME(sc), cmd, seq);
		if (resetOnTimeout)
			mwx_reset(sc);
		return ETIMEDOUT;
	}

	auto resp = slot.mcu_m;
	const uint32_t outVal = slot.mcu_int;
	const int outErr = slot.mcu_error;
	slot.mcu_m = NULL;
	slot.mcu_cmd = 0;
	slot.mcu_int = 0;
	slot.mcu_error = 0;
	slot.mcu_done = 0;
	slot.mcu_state = 0;
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);

	if (resp != NULL)
		m_freem(resp);
	if (outErr != 0)
		return outErr;
	if (val != NULL)
		*val = outVal;
	return 0;
}

int
mwx_mcu_wait_resp_msg(struct mwx_softc *sc, uint32_t cmd, int seq,
    struct mbuf **mp)
{
	int remaining_ms = 3000;

	KASSERT(seq < nitems(sc->sc_mcu_wait));

	while (sc->sc_mcu_wait[seq].mcu_done <= 0 && !sc->sc_detaching && remaining_ms > 0) {
		tsleep_nsec(&sc->sc_mcu_wait[seq], 0, "mwxwait", MSEC_TO_NSEC(10));
		remaining_ms -= 10;
	}
	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	auto &slot = sc->sc_mcu_wait[seq];
	if (slot.mcu_done <= 0) {
		slot.mcu_done = -1;
		slot.mcu_state = 3;
		if (sc->sc_mcu_lock)
			IOLockUnlock(sc->sc_mcu_lock);
		if (sc->sc_detaching)
			return ENXIO;
		sc->sc_mcu_timeouts++;
		printf("%s: command %x timeout (seq=%d)\n", DEVNAME(sc), cmd, seq);
		mwx_reset(sc);
		return ETIMEDOUT;
	}
	struct mbuf *resp = slot.mcu_m;
	const int outErr = slot.mcu_error;
	slot.mcu_m = NULL;
	slot.mcu_cmd = 0;
	slot.mcu_int = 0;
	slot.mcu_error = 0;
	slot.mcu_done = 0;
	slot.mcu_state = 0;
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);
	if (outErr != 0) {
		if (resp != NULL)
			m_freem(resp);
		return outErr;
	}
	if (resp == NULL) {
		printf("%s: command response missing\n", DEVNAME(sc));
		return ENOENT;
	}
	if (mp != NULL)
		*mp = resp;
	else
		m_freem(resp);
	return 0;
}

int
mwx_dma_disable(struct mwx_softc *sc, int force)
{
	int rv;

	/* disable WFDMA0 */
	mwx_clear(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
	    MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
	    MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
	    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO |
	    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);

	rv = mwx_poll(sc, MT_WFDMA0_GLO_CFG, 0,
	    MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
	if (!force && rv != 0)
		return rv;

	/* disable DMASHDL and set bypass */
	mwx_clear(sc, MT_WFDMA0_GLO_CFG_EXT0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
	mwx_set(sc, MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS);

	if (force) {
		/* reset */
		mwx_clear(sc, MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST |
		    MT_WFDMA0_RST_LOGIC_RST);
		mwx_set(sc, MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST |
		    MT_WFDMA0_RST_LOGIC_RST);
		delay(20);
	}

	return 0;
}

void
mwx_dma_enable(struct mwx_softc *sc)
{
#define PREFETCH(base, depth)   ((base) << 16 | (depth))
	/* configure perfetch settings */
	mwx_write(sc, MT_WFDMA0_RX_RING0_EXT_CTRL, PREFETCH(0x0, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING2_EXT_CTRL, PREFETCH(0x40, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING3_EXT_CTRL, PREFETCH(0x80, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING4_EXT_CTRL, PREFETCH(0xc0, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING5_EXT_CTRL, PREFETCH(0x100, 0x4));

	mwx_write(sc, MT_WFDMA0_TX_RING0_EXT_CTRL, PREFETCH(0x140, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING1_EXT_CTRL, PREFETCH(0x180, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING2_EXT_CTRL, PREFETCH(0x1c0, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING3_EXT_CTRL, PREFETCH(0x200, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING4_EXT_CTRL, PREFETCH(0x240, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING5_EXT_CTRL, PREFETCH(0x280, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING6_EXT_CTRL, PREFETCH(0x2c0, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING16_EXT_CTRL, PREFETCH(0x340, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING17_EXT_CTRL, PREFETCH(0x380, 0x4));

	/* reset dma idx */
	mwx_write(sc, MT_WFDMA0_RST_DTX_PTR, ~0);

	/* configure delay interrupt */
	mwx_write(sc, MT_WFDMA0_PRI_DLY_INT_CFG0, 0);

	mwx_set(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_WB_DDONE |
	    MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN |
	    MT_WFDMA0_GLO_CFG_CLK_GAT_DIS |
	    MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
	    MT_WFDMA0_GLO_CFG_DMA_SIZE(3) |
	    MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK |
	    MT_WFDMA0_GLO_CFG_RX_WB_DDONE |
	    MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
	    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);

	mwx_barrier(sc);
	mwx_set(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);

	mwx_set(sc, MT_WFDMA_DUMMY_CR, MT_WFDMA_NEED_REINIT);

	/* enable interrupts for TX/RX rings */
	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, sc->sc_intr_mask);
	mwx_set(sc, MT_MCU2HOST_SW_INT_ENA,
	    MT_MCU_CMD_WAKE_RX_PCIE | MT_MCU_CMD_STOP_DMA |
	    MT_MCU_CMD_STOP_DMA_FW_RELOAD);
	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);
}

/*
 * PCIe Function Level Reset: resets the whole function like a power cycle.
 * Config space (BARs, command, MSI) is saved and restored around it.
 */
/*
 * Disable PCIe ASPM (L0s/L1) and L1 PM Substates (L1.1/L1.2) on downstream
 * endpoint first, then its upstream root/switch port (matches Linux
 * mt76_pci_disable_aspm). On Ryzen + MT7921/MT7922 systems, leaving L1SS/L1
 * active caps throughput near 40 Mbps and stalls DMA completions.
 */
static void
mwx_pci_clear_aspm_dev(struct mwx_softc *sc, IOPCIDevice *d, const char *role,
    bool clear_l1ss = true)
{
	IOByteCount l1ss = 0;
	UInt8 pcie = 0;

	if (d == NULL)
		return;
	if (clear_l1ss &&
	    d->extendedFindPCICapability(kIOPCIExpressL1PMSubstatesCapability,
	    &l1ss) != 0 && l1ss >= 0x100) {
		uint32_t ctl1 = d->extendedConfigRead32(l1ss + 0x08);
		if (ctl1 & 0x0000000fU) {
			d->extendedConfigWrite32(l1ss + 0x08, ctl1 & ~0x0000000fU);
			MWX_DEV_LOG(sc, "aspm(%s): L1SS CTL1 0x%08x -> 0x%08x\n",
			    role, ctl1, d->extendedConfigRead32(l1ss + 0x08));
		}
	}
	if (d->findPCICapability(kIOPCICapabilityIDPCIExpress, &pcie) != 0 &&
	    pcie != 0) {
		uint16_t lnkctl = d->configRead16((UInt8)(pcie + 0x10));
		if (lnkctl & 0x0003U) {
			d->configWrite16((UInt8)(pcie + 0x10),
			    (UInt16)(lnkctl & ~0x0003U));
			MWX_DEV_LOG(sc, "aspm(%s): LNKCTL 0x%04x -> 0x%04x\n",
			    role, lnkctl, d->configRead16((UInt8)(pcie + 0x10)));
		}
	}
}

void
mwx_pci_disable_aspm(struct mwx_softc *sc, IOPCIDevice *dev)
{
	int allow = 0, no_parent = 0, force_parent = 0;

	if (dev == NULL || PE_parse_boot_argn("-mtkallowaspm", &allow,
	    sizeof(allow)))
		return;

	PE_parse_boot_argn("-mtknoparentaspm", &no_parent, sizeof(no_parent));
	PE_parse_boot_argn("-mtkforceparentaspm", &force_parent,
	    sizeof(force_parent));

	/*
	 * PCIe Base Spec 5.4.1.3: Software must disable ASPM on the Downstream
	 * Port (parent) BEFORE disabling ASPM on the Upstream Port (endpoint).
	 *
	 * On AMD Ryzen platforms (PCI vendor 0x1022), macOS does not own native
	 * PCIe power management via ACPI _OSC; touching the upstream root port
	 * registers can hang or corrupt the PCIe link state machine, causing a
	 * hard system freeze when DMA starts. Skip parent on AMD unless
	 * -mtkforceparentaspm is passed.
	 *
	 * Also, parent bridges should NEVER have their L1SS registers modified
	 * directly (matching Linux mt76_pci_disable_aspm).
	 */
	IOPCIDevice *parent = NULL;
	for (IORegistryEntry *e = dev->getParentEntry(gIOServicePlane);
	    e != NULL; e = e->getParentEntry(gIOServicePlane)) {
		parent = OSDynamicCast(IOPCIDevice, e);
		if (parent != NULL)
			break;
	}

	if (parent != NULL && !no_parent) {
		uint16_t parent_vendor = parent->configRead16(0);
		if (parent_vendor == 0x1022 && !force_parent) {
			MWX_DEV_LOG(sc, "aspm: skipping parent bridge for AMD vendor 0x1022\n");
		} else {
			mwx_pci_clear_aspm_dev(sc, parent, "parent", false);
		}
	}

	mwx_pci_clear_aspm_dev(sc, dev, "ep", true);
}

static void
mwx_pci_ensure_d0(IOPCIDevice *dev)
{
	UInt8 pm_cap = 0;
	if (dev == NULL ||
	    !dev->findPCICapability(kIOPCIPowerManagementCapability, &pm_cap) ||
	    pm_cap == 0)
		return;
	UInt16 pmcsr = dev->configRead16((UInt8)(pm_cap + 0x04));
	if ((pmcsr & 0x0003U) != 0 || (pmcsr & 0x8000U) != 0) {
		dev->configWrite16((UInt8)(pm_cap + 0x04),
		    (UInt16)((pmcsr & ~0x0003U) | 0x8000U));
		IOSleep(10);
	}
}

int
mwx_pci_flr(struct mwx_softc *sc, IOPCIDevice *dev)
{
	UInt8 cap = 0;
	UInt32 devcap;
	UInt16 devctl;

	if (dev == NULL ||
	    !dev->findPCICapability(kIOPCICapabilityIDPCIExpress, &cap) ||
	    cap == 0) {
		MWX_DEV_LOG(sc, "FLR: no PCIe capability\n");
		return ENODEV;
	}
	devcap = dev->configRead32(cap + 0x04);
	if (!(devcap & (1U << 28))) {
		MWX_DEV_LOG(sc, "FLR: not supported devcap=0x%08x\n", devcap);
		return ENODEV;
	}
	mwx_pci_ensure_d0(dev);
	mwx_pci_disable_aspm(sc, dev);
	dev->saveDeviceState();
	devctl = dev->configRead16(cap + 0x08);
	dev->configWrite16(cap + 0x08, devctl | (1U << 15));
	IOSleep(150);
	for (int i = 0; i < 10; i++) {
		UInt16 devsts = dev->configRead16(cap + 0x0a);
		if (devsts != 0xffffU && (devsts & (1U << 5)) == 0)
			break;
		IOSleep(10);
	}
	dev->restoreDeviceState();
	mwx_pci_ensure_d0(dev);
	dev->setMemoryEnable(true);
	dev->setBusMasterEnable(true);
	mwx_pci_disable_aspm(sc, dev);
	MWX_DEV_LOG(sc, "FLR done vendor=0x%04x\n", dev->configRead16(0));
	return 0;
}

int
mwx_mcu_fw_pmctrl(struct mwx_softc *sc)
{
	int i;

	for (i = 0; i < MWX_MCU_INIT_RETRY_COUNT; i++) {
		mwx_write(sc, MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_SET_OWN);
		if (mwx_poll(sc, MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_OWN_SYNC,
		    4, 50) == 0)
			break;
	}

	if (i == MWX_MCU_INIT_RETRY_COUNT) {
		printf("%s: firmware own failed\n", DEVNAME(sc));
		return EIO;
	}

	return 0;
}

int
mwx_mcu_drv_pmctrl(struct mwx_softc *sc)
{
	int i;

	for (i = 0; i < MWX_MCU_INIT_RETRY_COUNT; i++) {
		mwx_write(sc, MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
		delay(3000);
		if (mwx_poll(sc, MT_CONN_ON_LPCTL, 0,
		    PCIE_LPCR_HOST_OWN_SYNC, 500) == 0)
			break;
	}

	if (i == MWX_MCU_INIT_RETRY_COUNT) {
		printf("%s: driver own failed\n", DEVNAME(sc));
		return EIO;
	}

	return 0;
}

int
mwx_wfsys_reset(struct mwx_softc *sc)
{
	DPRINTF("%s: WFSYS reset\n", DEVNAME(sc));

	mwx_clear(sc, MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B);
	delay(50 * 1000);
	mwx_set(sc, MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B);

	return mwx_poll(sc, MT_WFSYS_SW_RST_B, WFSYS_SW_INIT_DONE,
	    WFSYS_SW_INIT_DONE, 500);
}

static void
mwx_pci_d3_cycle(struct mwx_softc *sc, IOPCIDevice *dev)
{
	UInt8 pm_cap = 0;

	if (dev == NULL ||
	    !dev->findPCICapability(kIOPCIPowerManagementCapability, &pm_cap) ||
	    pm_cap == 0)
		return;
	UInt16 pmcsr = dev->configRead16((UInt8)(pm_cap + 0x04));
	dev->saveDeviceState();
	dev->configWrite16((UInt8)(pm_cap + 0x04), (UInt16)((pmcsr & ~0x0003U) | 0x0003U));
	IOSleep(50);
	dev->configWrite16((UInt8)(pm_cap + 0x04), (UInt16)((pmcsr & ~0x0003U) | 0x8000U));
	IOSleep(20);
	dev->restoreDeviceState();
	mwx_pci_ensure_d0(dev);
	dev->setMemoryEnable(true);
	dev->setBusMasterEnable(true);
	mwx_pci_disable_aspm(sc, dev);
	MWX_DEV_LOG(sc, "PCI D3hot->D0 cycle done vendor=0x%04x\n", dev->configRead16(0));
}

int
mwx_ensure_drv_own(struct mwx_softc *sc, const char *ctx)
{
	uint32_t lpctl = mwx_read(sc, MT_CONN_ON_LPCTL);
	if ((lpctl & PCIE_LPCR_HOST_OWN_SYNC) == 0) {
		/*
		 * If already host-owned on attach, cycle through firmware own
		 * and back to driver own to ensure sleep state from warm reboot
		 * is cleared.
		 */
		if (strcmp(ctx, "attach") == 0) {
			mwx_mcu_fw_pmctrl(sc);
			if (mwx_mcu_drv_pmctrl(sc) == 0)
				return 0;
		} else {
			return 0;
		}
	}

	if (mwx_mcu_drv_pmctrl(sc) == 0)
		return 0;

	/*
	 * A warm reboot, sleep/wake, or firmware coredump can leave LPCTL
	 * wedged; escalate from WFSYS reset to PCIe FLR and D3hot->D0 before
	 * giving up.
	 */
	MWX_DEV_LOG(sc, "%s MCU power control failed lpctl=0x%08x misc=0x%08x, "
	    "trying WFSYS reset\n", ctx, mwx_read(sc, MT_CONN_ON_LPCTL),
	    mwx_read(sc, MT_CONN_ON_MISC));
	int wfsys_rv = mwx_wfsys_reset(sc);
	if (mwx_mcu_drv_pmctrl(sc) == 0) {
		MWX_DEV_LOG(sc, "%s MCU power control recovered wfsys_rv=%d\n",
		    ctx, wfsys_rv);
		return 0;
	}

	if (sc->sc_tag != NULL) {
		MWX_DEV_LOG(sc, "%s still failing lpctl=0x%08x wfsys_rv=%d, trying PCIe FLR\n",
		    ctx, mwx_read(sc, MT_CONN_ON_LPCTL), wfsys_rv);
		if (mwx_pci_flr(sc, sc->sc_tag) == 0) {
			if (mwx_mcu_drv_pmctrl(sc) == 0) {
				MWX_DEV_LOG(sc, "%s MCU power control recovered via FLR\n",
				    ctx);
				return 0;
			}
			MWX_DEV_LOG(sc,
			    "%s post-FLR driver own failed lpctl=0x%08x, trying WFSYS reset\n",
			    ctx, mwx_read(sc, MT_CONN_ON_LPCTL));
			wfsys_rv = mwx_wfsys_reset(sc);
			if (mwx_mcu_drv_pmctrl(sc) == 0) {
				MWX_DEV_LOG(sc,
				    "%s MCU power control recovered via FLR+WFSYS wfsys_rv=%d\n",
				    ctx, wfsys_rv);
				return 0;
			}
		}
		MWX_DEV_LOG(sc,
		    "%s still failing lpctl=0x%08x wfsys_rv=%d, trying D3hot->D0 cycle\n",
		    ctx, mwx_read(sc, MT_CONN_ON_LPCTL), wfsys_rv);
		mwx_pci_d3_cycle(sc, sc->sc_tag);
		wfsys_rv = mwx_wfsys_reset(sc);
		if (mwx_mcu_drv_pmctrl(sc) == 0) {
			MWX_DEV_LOG(sc,
			    "%s MCU power control recovered via D3+WFSYS wfsys_rv=%d\n",
			    ctx, wfsys_rv);
			return 0;
		}
	}

	MWX_DEV_LOG(sc, "%s MCU power control failed after recovery lpctl=0x%08x misc=0x%08x wfsys_rv=%d\n",
	    ctx, mwx_read(sc, MT_CONN_ON_LPCTL), mwx_read(sc, MT_CONN_ON_MISC), wfsys_rv);
	return EIO;
}

/*
 * To be honest this is ridiculous.
 */
uint32_t
mwx_reg_addr(struct mwx_softc *sc, uint32_t reg)
{
	static const struct {
		uint32_t phys;
		uint32_t mapped;
		uint32_t size;
	} fixed_map[] = {
	{ 0x820d0000, 0x30000, 0x10000 }, /* WF_LMAC_TOP (WF_WTBLON) */
	{ 0x820ed000, 0x24800, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_MIB) */
	{ 0x820e4000, 0x21000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_TMAC) */
	{ 0x820e7000, 0x21e00, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_DMA) */
	{ 0x820eb000, 0x24200, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_LPON) */
	{ 0x820e2000, 0x20800, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_AGG) */
	{ 0x820e3000, 0x20c00, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_ARB) */
	{ 0x820e5000, 0x21400, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_RMAC) */
	{ 0x00400000, 0x80000, 0x10000 }, /* WF_MCU_SYSRAM */
	{ 0x00410000, 0x90000, 0x10000 }, /* WF_MCU_SYSRAM (conf register) */
	{ 0x40000000, 0x70000, 0x10000 }, /* WF_UMAC_SYSRAM */
	{ 0x54000000, 0x02000, 0x01000 }, /* WFDMA PCIE0 MCU DMA0 */
	{ 0x55000000, 0x03000, 0x01000 }, /* WFDMA PCIE0 MCU DMA1 */
	{ 0x58000000, 0x06000, 0x01000 }, /* WFDMA PCIE1 MCU DMA0 (MEM_DMA) */
	{ 0x59000000, 0x07000, 0x01000 }, /* WFDMA PCIE1 MCU DMA1 */
	{ 0x7c000000, 0xf0000, 0x10000 }, /* CONN_INFRA */
	{ 0x7c020000, 0xd0000, 0x10000 }, /* CONN_INFRA, WFDMA */
	{ 0x7c060000, 0xe0000, 0x10000 }, /* CONN_INFRA, conn_host_csr_top */
	{ 0x80020000, 0xb0000, 0x10000 }, /* WF_TOP_MISC_OFF */
	{ 0x81020000, 0xc0000, 0x10000 }, /* WF_TOP_MISC_ON */
	{ 0x820c0000, 0x08000, 0x04000 }, /* WF_UMAC_TOP (PLE) */
	{ 0x820c8000, 0x0c000, 0x02000 }, /* WF_UMAC_TOP (PSE) */
	{ 0x820cc000, 0x0e000, 0x01000 }, /* WF_UMAC_TOP (PP) */
	{ 0x820cd000, 0x0f000, 0x01000 }, /* WF_MDP_TOP */
	{ 0x820ce000, 0x21c00, 0x00200 }, /* WF_LMAC_TOP (WF_SEC) */
	{ 0x820cf000, 0x22000, 0x01000 }, /* WF_LMAC_TOP (WF_PF) */
	{ 0x820e0000, 0x20000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_CFG) */
	{ 0x820e1000, 0x20400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_TRB) */
	{ 0x820e9000, 0x23400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_WTBLOFF) */
	{ 0x820ea000, 0x24000, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_ETBF) */
	{ 0x820ec000, 0x24600, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_INT) */
	{ 0x820f0000, 0xa0000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_CFG) */
	{ 0x820f1000, 0xa0600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_TRB) */
	{ 0x820f2000, 0xa0800, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_AGG) */
	{ 0x820f3000, 0xa0c00, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_ARB) */
	{ 0x820f4000, 0xa1000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_TMAC) */
	{ 0x820f5000, 0xa1400, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_RMAC) */
	{ 0x820f7000, 0xa1e00, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_DMA) */
	{ 0x820f9000, 0xa3400, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_WTBLOFF) */
	{ 0x820fa000, 0xa4000, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_ETBF) */
	{ 0x820fb000, 0xa4200, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_LPON) */
	{ 0x820fc000, 0xa4600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_INT) */
	{ 0x820fd000, 0xa4800, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_MIB) */
	};
	int i;

	if (reg < 0x100000)
		return reg;

	for (i = 0; i < nitems(fixed_map); i++) {
		uint32_t ofs;

		if (reg < fixed_map[i].phys)
			continue;

		ofs = reg - fixed_map[i].phys;
		if (ofs > fixed_map[i].size)
			continue;

		return fixed_map[i].mapped + ofs;
	}

	if ((reg >= 0x18000000 && reg < 0x18c00000) ||
	    (reg >= 0x70000000 && reg < 0x78000000) ||
	    (reg >= 0x7c000000 && reg < 0x7c400000))
		return mt7921_map_reg_l1(sc, reg);

	panic("%s: Access to currently unsupported address %08x\n",
	    DEVNAME(sc), reg);
}

int
mwx_init_hardware(struct mwx_softc *sc)
{
	int rv;

	MWX_DEV_LOG(sc, "hardware init start\n");
	/* reset dma */
	rv = mwx_dma_reset(sc, 1);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init dma reset failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "hardware init dma reset ok\n");

	/*
	 * force firmware operation mode into normal state,
	 * which should be set before firmware download stage.
	 */
	mwx_write(sc, MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE);
	mwx_barrier(sc);
	MWX_DEV_LOG(sc, "hardware init normal firmware mode set\n");

	rv = mt7921_mcu_init(sc);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init MCU init failed error=%d\n", rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "hardware init MCU init ok\n");
#if defined(MTK_AWDL_HAL)
	sc->sc_awdl_late_seq = 0;
	sc->sc_awdl_peer_quarantined = false;
	sc->sc_awdl_peer = {};
	sc->sc_awdl_he = {sc->sc_awdl_he.enabled};
	sc->sc_awdl_peer_requested_channel = 0;
	sc->sc_awdl_dev_active = false;
#endif
	/* TODO override eeprom for systems with FDT */
	rv = mt7921_mcu_set_eeprom(sc);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init EEPROM setup failed error=%d\n", rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "hardware init EEPROM setup ok\n");
	mwx_mac_init(sc);

	sc->sc_vif.vif_mn.wcid = MWX_WTBL_RESERVED;

	/* MAYBE alloc beacon and mgmt frame wcid 0 here */

	MWX_DEV_LOG(sc, "hardware init complete\n");
	return 0;

 fail:
	/* reset dma */
	MWX_DEV_LOG(sc, "hardware init recovery dma reset start\n");
	rv = mwx_dma_reset(sc, 1);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init recovery dma reset failed error=%d\n",
		    rv);
		return rv;
	}
	return EAGAIN;
}

int
mt7921_mcu_init(struct mwx_softc *sc)
{
	int rv;

	MWX_DEV_LOG(sc, "MCU init start\n");
	/* this read is needed to make interrupts work */
	(void) mwx_read(sc, MT_TOP_LPCR_HOST_BAND0);
	mwx_write(sc, MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_DRV_OWN);
	if (mwx_poll(sc, MT_TOP_LPCR_HOST_BAND0, 0, MT_TOP_LPCR_HOST_FW_OWN,
	    5000) != 0) {
	    MWX_DEV_LOG(sc, "MCU init timeout for driver own\n");
	    return EIO;
	}
	MWX_DEV_LOG(sc, "MCU init driver own ok\n");

	mwx_set(sc, MT_PCIE_MAC_PM, MT_PCIE_MAC_PM_L0S_DIS);

	if ((rv = mwx_load_firmware(sc)) != 0) {
		MWX_DEV_LOG(sc, "MCU init firmware load failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "MCU init firmware load ok\n");

	if ((rv = mt7921_mcu_get_nic_capability(sc)) != 0) {
		MWX_DEV_LOG(sc, "MCU init NIC capability failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "MCU init NIC capability ok\n");
	if ((rv = mt7921_mcu_fw_log_2_host(sc, 1)) != 0) {
		MWX_DEV_LOG(sc, "MCU init firmware log enable failed error=%d\n",
		    rv);
		return rv;
	}

	/* TODO mark MCU running */

	MWX_DEV_LOG(sc, "MCU init complete\n");
	return 0;
}

static inline uint32_t
mwx_get_data_mode(struct mwx_softc *sc, uint32_t info)
{
	uint32_t mode = DL_MODE_NEED_RSP;

	if (info == PATCH_SEC_NOT_SUPPORT)
		return mode;
	switch (info & PATCH_SEC_ENC_TYPE_MASK) {
	case PATCH_SEC_ENC_TYPE_PLAIN:
		break;
	case PATCH_SEC_ENC_TYPE_AES:
		mode |= DL_MODE_ENCRYPT;
		mode |= (info << DL_MODE_KEY_IDX_SHIFT) & DL_MODE_KEY_IDX_MASK;
		mode |= DL_MODE_RESET_SEC_IV;
		break;
	case PATCH_SEC_ENC_TYPE_SCRAMBLE:
		mode |= DL_MODE_ENCRYPT;
		mode |= DL_CONFIG_ENCRY_MODE_SEL;
		mode |= DL_MODE_RESET_SEC_IV;
		break;
	default:
		printf("%s: encryption type not supported\n", DEVNAME(sc));
	}
	return mode;
}

static inline uint32_t
mwx_mcu_gen_dl_mode(uint8_t feature_set)
{
	uint32_t ret = DL_MODE_NEED_RSP;

	if (feature_set & FW_FEATURE_SET_ENCRYPT)
		ret |= (DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV);
	if (feature_set & FW_FEATURE_ENCRY_MODE)
		ret |= DL_CONFIG_ENCRY_MODE_SEL;

	/* FW_FEATURE_SET_KEY_IDX_MASK == DL_MODE_KEY_IDX_MASK */
	ret |= feature_set & FW_FEATURE_SET_KEY_IDX_MASK;

	return ret;
}


int
mwx_load_firmware(struct mwx_softc *sc)
{
	struct mwx_patch_hdr *hdr;
	struct mwx_fw_trailer *fwhdr;
	const char *rompatch, *fw;
	u_char *buf = NULL, *fwbuf = NULL, *dl;
	size_t buflen = 0, fwlen = 0, offset = 0;
	uint32_t reg, n_region, override = 0, option = 0;
	int i, rv, sem;

	MWX_DEV_LOG(sc, "firmware load start hwtype=%s\n",
	    sc->sc_hwtype == MWX_HW_MT7922 ? "MT7922" : "MT7921");
	reg = mwx_read(sc, MT_CONN_ON_MISC) & MT_TOP_MISC2_FW_N9_RDY;
	if (reg == MT_TOP_MISC2_FW_N9_RDY) {
		MWX_DEV_LOG(sc, "firmware already downloaded status=0x%08x\n", reg);
		return 0;
	}

	switch (sc->sc_hwtype) {
	case MWX_HW_MT7921:
		if (sc->sc_is_mt7920) {
			rompatch = MT7920_ROM_PATCH;
			fw = MT7920_FIRMWARE_WM;
		} else {
			rompatch = MT7921_ROM_PATCH;
			fw = MT7921_FIRMWARE_WM;
		}
		break;
	case MWX_HW_MT7922:
		rompatch = MT7922_ROM_PATCH;
		fw = MT7922_FIRMWARE_WM;
		break;
	}
	MWX_DEV_LOG(sc, "firmware selected patch=%s wm=%s\n", rompatch, fw);

	if ((rv = loadfirmware(rompatch, &buf, &buflen)) != 0) {
		MWX_DEV_LOG(sc, "patch firmware load failed name=%s error=%d\n",
		    rompatch, rv);
		return rv;
	}
	if ((rv = loadfirmware(fw, &fwbuf, &fwlen)) != 0) {
		MWX_DEV_LOG(sc, "WM firmware load failed name=%s error=%d\n",
		    fw, rv);
		free(buf, M_DEVBUF, buflen);
		return rv;
	}
	MWX_DEV_LOG(sc, "firmware blobs loaded patch_size=%zu wm_size=%zu\n",
	    buflen, fwlen);

	/*
	 * On MT7921/MT7922 combo chips, the Bluetooth USB driver shares the
	 * ROM patch semaphore with Wi-Fi during cold boot.  Retry transient
	 * contention (EAGAIN) and skip the ROM patch upload when the MCU
	 * reports PATCH_IS_DL (-1).
	 */
	for (i = 0; i < 10; i++) {
		rv = mwx_mcu_patch_sem_ctrl(sc, 1);
		if (rv != EAGAIN || sc->sc_detaching)
			break;
		MWX_DEV_LOG(sc,
		    "patch semaphore busy (attempt=%d), retrying\n", i + 1);
		if (i + 1 < 10)
			delay(200 * 1000);
	}
	if (rv == -1) {
		MWX_DEV_LOG(sc, "patch already downloaded, skipping ROM patch\n");
		rv = 0;
		goto load_wm;
	}
	if (rv != 0) {
		MWX_DEV_LOG(sc, "patch semaphore acquire failed error=%d\n", rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "patch semaphore acquired\n");

	if (buflen < sizeof(*hdr)) {
		MWX_DEV_LOG(sc, "invalid patch firmware size=%zu min=%zu\n",
		    buflen, sizeof(*hdr));
		rv = EINVAL;
		goto out;
	}
	hdr = (struct mwx_patch_hdr *)buf;
	n_region = be32toh(hdr->desc.n_region);
	if (buflen < sizeof(*hdr) + n_region * sizeof(struct mwx_patch_sec)) {
		MWX_DEV_LOG(sc, "invalid patch firmware short header size=%zu regions=%u\n",
		    buflen, n_region);
		rv = EINVAL;
		goto out;
	}
	MWX_DEV_LOG(sc, "patch header hw_sw=0x%x patch_ver=0x%x regions=%u build=%.15s\n",
	    be32toh(hdr->hw_sw_ver), be32toh(hdr->patch_ver),
	    n_region, hdr->build_date);

	for (i = 0; i < n_region; i++) {
		struct mwx_patch_sec *sec;
		uint32_t len, addr, mode, sec_info;

		sec = (struct mwx_patch_sec *)(buf + sizeof(*hdr) +
		    i * sizeof(*sec));
		if ((be32toh(sec->type) & PATCH_SEC_TYPE_MASK) !=
		    PATCH_SEC_TYPE_INFO) {
			MWX_DEV_LOG(sc, "invalid patch region index=%d type=0x%x\n",
			    i, be32toh(sec->type));
			rv = EINVAL;
			goto out;
		}

		addr = be32toh(sec->info.addr);
		len = be32toh(sec->info.len);
		dl = buf + be32toh(sec->offs);
		sec_info = be32toh(sec->info.sec_key_idx);
		mode = mwx_get_data_mode(sc, sec_info);
		MWX_DEV_LOG(sc, "patch region index=%d addr=0x%08x len=%u mode=0x%08x sec=0x%08x\n",
		    i, addr, len, mode, sec_info);

		if (dl + len > buf + buflen) {
			MWX_DEV_LOG(sc, "patch region index=%d exceeds payload len=%u\n",
			    i, len);
			rv = EINVAL;
			goto out;
		}

		rv = mwx_mcu_init_download(sc, addr, len, mode);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "patch download request failed index=%d error=%d\n",
			    i, rv);
			goto out;
		}
		rv = mwx_mcu_send_firmware(sc, MCU_CMD_FW_SCATTER,
		    dl, len, MWX_FW_CHUNK_SIZE);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "patch send failed index=%d error=%d\n",
			    i, rv);
			goto out;
		}
	}

	delay(5000);
	rv = mwx_mcu_start_patch(sc);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "patch start failed error=%d\n", rv);
		goto out;
	}
	MWX_DEV_LOG(sc, "patch start ok\n");

out:
	sem = mwx_mcu_patch_sem_ctrl(sc, 0);
	if (sem != 0)
		rv = sem;
	if (rv != 0)
		goto fail;

load_wm:
	if (fwlen < sizeof(*fwhdr)) {
		MWX_DEV_LOG(sc, "invalid WM firmware size=%zu min=%zu\n",
		    fwlen, sizeof(*fwhdr));
		rv = EINVAL;
		goto fail;
	}
	fwhdr = (struct mwx_fw_trailer *)(fwbuf + fwlen - sizeof(*fwhdr));
	MWX_DEV_LOG(sc, "WM header version=%.10s build=%.15s chip=0x%02x eco=0x%02x regions=%u\n",
	    fwhdr->fw_ver, fwhdr->build_date, fwhdr->chip_id,
	    fwhdr->eco_code, fwhdr->n_region);

	if (fwlen < sizeof(*fwhdr) +
	    fwhdr->n_region * sizeof(struct mwx_fw_region)) {
		MWX_DEV_LOG(sc, "invalid WM firmware short header size=%zu regions=%u\n",
		    fwlen, fwhdr->n_region);
		rv = EINVAL;
		goto fail;
	}

	for (i = 0; i < fwhdr->n_region; i++) {
		struct mwx_fw_region *region;
		uint32_t len, addr, mode;

		region = (struct mwx_fw_region *)((u_char *)fwhdr -
		    (fwhdr->n_region - i) * sizeof(*region));

		addr = le32toh(region->addr);
		len = le32toh(region->len);
		mode = mwx_mcu_gen_dl_mode(region->feature_set);

		if (region->feature_set & FW_FEATURE_OVERRIDE_ADDR)
			override = addr;
		MWX_DEV_LOG(sc, "WM region index=%d addr=0x%08x len=%u mode=0x%08x feature=0x%02x offset=%zu\n",
		    i, addr, len, mode, region->feature_set, offset);

		if (offset + len > fwlen - sizeof(*fwhdr) -
		    fwhdr->n_region * sizeof(struct mwx_fw_region)) {
			MWX_DEV_LOG(sc, "WM region index=%d exceeds payload len=%u offset=%zu\n",
			    i, len, offset);
			rv = EINVAL;
			goto fail;
		}

		if (region->feature_set & FW_FEATURE_NON_DL) {
			offset += len;
			continue;
		}

		rv = mwx_mcu_init_download(sc, addr, len, mode);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "WM download request failed index=%d error=%d\n",
			    i, rv);
			goto fail;
		}

		rv = mwx_mcu_send_firmware(sc, MCU_CMD_FW_SCATTER,
		    fwbuf + offset, len, MWX_FW_CHUNK_SIZE);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "WM send failed index=%d error=%d\n",
			    i, rv);
			goto fail;
		}
		offset += len;
	}

	if (override != 0)
		option |= FW_START_OVERRIDE;

	rv = mwx_mcu_start_firmware(sc, override, option);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "firmware start failed override=0x%08x option=0x%08x error=%d\n",
		    override, option, rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "firmware start ok override=0x%08x option=0x%08x\n",
	    override, option);

	/* XXX should not busy poll here */
	if (mwx_poll(sc, MT_CONN_ON_MISC, MT_TOP_MISC2_FW_N9_RDY,
	    MT_TOP_MISC2_FW_N9_RDY, 1500) != 0) {
		MWX_DEV_LOG(sc, "firmware ready poll timed out\n");
		rv = EIO;
		goto fail;
	}

	MWX_DEV_LOG(sc, "firmware loaded and ready\n");
	rv = 0;

fail:
	if (buf != NULL)
		free(buf, M_DEVBUF, buflen);
	if (fwbuf != NULL)
		free(fwbuf, M_DEVBUF, fwlen);
	return rv;
}

int
mwx_mac_wtbl_update(struct mwx_softc *sc, int idx)
{
	mwx_rmw(sc, MT_WTBL_UPDATE,
	    (idx & MT_WTBL_UPDATE_WLAN_IDX_MASK) | MT_WTBL_UPDATE_ADM_COUNT_CLEAR,
	    MT_WTBL_UPDATE_WLAN_IDX_MASK);

	return mwx_poll(sc, MT_WTBL_UPDATE, 0, MT_WTBL_UPDATE_BUSY, 5000);
}

void
mwx_mac_init_band(struct mwx_softc *sc, uint32_t band)
{
	mwx_rmw(sc, MT_TMAC_CTCR0(band), 0x3f, MT_TMAC_CTCR0_INS_DDLMT_REFTIME);
	mwx_set(sc, MT_TMAC_CTCR0(band),
	    MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN |
	    MT_TMAC_CTCR0_INS_DDLMT_EN);

	mwx_set(sc, MT_WF_RMAC_MIB_TIME0(band), MT_WF_RMAC_MIB_RXTIME_EN);
	mwx_set(sc, MT_WF_RMAC_MIB_AIRTIME0(band), MT_WF_RMAC_MIB_RXTIME_EN);

	/* enable MIB tx-rx time reporting */
	mwx_set(sc, MT_MIB_SCR1(band), MT_MIB_TXDUR_EN);
	mwx_set(sc, MT_MIB_SCR1(band), MT_MIB_RXDUR_EN);

	mwx_rmw(sc, MT_DMA_DCR0(band),
	    1536 << MT_DMA_DCR0_MAX_RX_LEN_SHIFT, MT_DMA_DCR0_MAX_RX_LEN_MASK);
	/* disable rx rate report by default due to hw issues */
	mwx_clear(sc, MT_DMA_DCR0(band), MT_DMA_DCR0_RXD_G5_EN);

	/* filter out non-resp frames and get instantaneous signal reporting */
	mwx_rmw(sc, MT_WTBLOFF_TOP_RSCR(band),
	    0 << MT_WTBLOFF_TOP_RSCR_RCPI_MODE_SHIFT |
	    0x3 << MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_SHIFT,
	    MT_WTBLOFF_TOP_RSCR_RCPI_MODE_MASK |
	    MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_MASK);
}

void
mwx_mac_init(struct mwx_softc *sc)
{
	int i;

	mwx_rmw(sc, MT_MDP_DCR1, 1536 << MT_MDP_DCR1_MAX_RX_LEN_SHIFT,
	    MT_MDP_DCR1_MAX_RX_LEN_MASK);

	/* enable hardware de-agg */
	mwx_set(sc, MT_MDP_DCR0, MT_MDP_DCR0_DAMSDU_EN);
#if 0
	/* not enabled since our stack does not handle 802.3 frames */
	/* enable hardware rx header translation */
	mwx_set(sc, MT_MDP_DCR0, MT_MDP_DCR0_RX_HDR_TRANS_EN);
#endif

	for (i = 0; i < MWX_WTBL_SIZE; i++)
		mwx_mac_wtbl_update(sc, i);

	mwx_mac_init_band(sc, 0);
	mwx_mac_init_band(sc, 1);

	sc->sc_rxfilter = mwx_read(sc, MT_WF_RFCR(0));
}

int
mwx_mcu_patch_sem_ctrl(struct mwx_softc *sc, int semget)
{
#define	PATCH_SEM_RELEASE		0
#define PATCH_SEM_GET			1
#define	PATCH_NOT_DL_SEM_FAIL		0
#define	PATCH_IS_DL			1
#define	PATCH_NOT_DL_SEM_SUCCESS	2
#define	PATCH_REL_SEM_SUCCESS		3

	uint32_t op = semget ? PATCH_SEM_GET : PATCH_SEM_RELEASE;
	struct {
		uint32_t op;
	} req = {
		.op = htole32(op),
	};
	int rv, seq;
	uint32_t sem;

	rv = mwx_mcu_send_msg(sc, MCU_CMD_PATCH_SEM_CONTROL,
	    &req, sizeof(req), &seq);
	if (rv != 0)
		return rv;

	rv = mwx_mcu_wait_resp_int(sc, MCU_CMD_PATCH_SEM_CONTROL, seq, &sem, false);
	if (rv != 0)
		return rv;

	if (semget) {
		switch (sem) {
		case PATCH_IS_DL:
			return -1;
		case PATCH_NOT_DL_SEM_SUCCESS:
			return 0;
		default:
			DPRINTF("%s: failed to %s patch semaphore\n",
			    DEVNAME(sc), "get");
			return EAGAIN;
		}
	} else {
		switch (sem) {
		case PATCH_REL_SEM_SUCCESS:
			return 0;
		default:
			DPRINTF("%s: failed to %s patch semaphore\n",
			    DEVNAME(sc), "release");
			return EAGAIN;
		}
	}
}

int
mwx_mcu_init_download(struct mwx_softc *sc, uint32_t addr,
    uint32_t len, uint32_t mode)
{
	struct {
		uint32_t addr;
		uint32_t len;
		uint32_t mode;
	} req = {
		.addr = htole32(addr),
		.len = htole32(len),
		.mode = htole32(mode),
	};
	int cmd, rv;
	uint32_t dlGen = 0;

	if (addr == 0x200000 || addr == 0x900000)
		cmd = MCU_CMD_PATCH_START_REQ;
	else
		cmd = MCU_CMD_TARGET_ADDRESS_LEN_REQ;

	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	dlGen = sc->sc_dma_reset_gen;
	sc->sc_fwdl_reset_gen = dlGen;
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);

	rv = mwx_mcu_send_wait(sc, cmd, &req, sizeof(req));
	if (rv != 0)
		return rv;

	if (sc->sc_mcu_lock)
		IOLockLock(sc->sc_mcu_lock);
	if (sc->sc_dma_reset_gen != dlGen)
		rv = ECONNRESET;
	if (sc->sc_mcu_lock)
		IOLockUnlock(sc->sc_mcu_lock);
	return rv;
}

int
mwx_mcu_send_firmware(struct mwx_softc *sc, int cmd, u_char *data,
    size_t len, size_t max_len)
{
	size_t cur_len;
	int rv;

	while (len > 0) {
		cur_len = len;
		if (cur_len > max_len)
			cur_len = max_len;

		rv = mwx_mcu_send_msg(sc, cmd, data, cur_len, NULL);
		if (rv != 0)
			return rv;

		data += cur_len;
		len -= cur_len;

		mwx_dma_tx_cleanup(sc, &sc->sc_txfwdlq);
	}

	return 0;
}

int
mwx_mcu_start_patch(struct mwx_softc *sc)
{
	struct {
		uint8_t check_crc;
		uint8_t reserved[3];
	} req = {
		.check_crc = 0,
	};

	return mwx_mcu_send_wait(sc, MCU_CMD_PATCH_FINISH_REQ, &req,
	    sizeof(req));
}

int
mwx_mcu_start_firmware(struct mwx_softc *sc, uint32_t addr, uint32_t option)
{
	struct {
		uint32_t option;
		uint32_t addr;
	} req = {
		.option = htole32(option),
		.addr = htole32(addr),
	};

	return mwx_mcu_send_wait(sc, MCU_CMD_FW_START_REQ, &req, sizeof(req));
}

int
mt7921_mcu_get_nic_capability(struct mwx_softc *sc)
{
	struct mt76_connac_cap_hdr {
		uint16_t	n_elements;
		uint16_t	pad;
	} __packed *hdr;
	struct tlv_hdr {
		uint32_t	type;
		uint32_t	len;
	} __packed *tlv;
	struct mt76_connac_phy_cap {
		uint8_t		ht;
		uint8_t		vht;
		uint8_t		_5g;
		uint8_t		max_bw;
		uint8_t		nss;
		uint8_t		dbdc;
		uint8_t		tx_ldpc;
		uint8_t		rx_ldpc;
		uint8_t		tx_stbc;
		uint8_t		rx_stbc;
		uint8_t		hw_path;
		uint8_t		he;
	} __packed *cap;
	struct mbuf *m;
	int rv, seq, count, i;

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_GET_NIC_CAPAB, NULL, 0, &seq);
	if (rv != 0)
		return rv;

	rv = mwx_mcu_wait_resp_msg(sc, MCU_CE_CMD_GET_NIC_CAPAB, seq, &m);
	if (rv != 0)
		return rv;

	/* the message was already pulled up by mwx_mcu_rx_event() */
	if (mbuf_len(m) < sizeof(*hdr)) {
		printf("%s: GET_NIC_CAPAB response size error\n", DEVNAME(sc));
		m_freem(m);
		return EINVAL;
	}
	hdr = mtod(m, struct mt76_connac_cap_hdr *);
	count = le16toh(hdr->n_elements);
	m_adj(m, sizeof(*hdr));

	for (i = 0; i < count; i++) {
		uint32_t type, len;

		if (mbuf_len(m) < sizeof(*tlv)) {
			printf("%s: GET_NIC_CAPAB tlv size error\n",
			    DEVNAME(sc));
			m_freem(m);
			return EINVAL;
		}

		tlv = mtod(m, struct tlv_hdr *);
		type = le32toh(tlv->type);
		len = le32toh(tlv->len);
		m_adj(m, sizeof(*tlv));

		if (mbuf_len(m) < len)
			break;
		switch (type) {
		case MT_NIC_CAP_6G:
			sc->sc_capa.has_6ghz = 1;
			break;
		case MT_NIC_CAP_MAC_ADDR:
			if (len < ETHER_ADDR_LEN)
				break;
			memcpy(sc->sc_lladdr, mtod(m, caddr_t), ETHER_ADDR_LEN);
			break;
		case MT_NIC_CAP_PHY:
			if (len < sizeof(*cap))
				break;
			cap = mtod(m, struct mt76_connac_phy_cap *);

			sc->sc_capa.num_streams = cap->nss;
			sc->sc_capa.antenna_mask = (1U << cap->nss) - 1;
			sc->sc_capa.has_2ghz = cap->hw_path & 0x01;
			sc->sc_capa.has_5ghz = cap->hw_path & 0x02;
			break;
		case MT_NIC_CAP_CHIP_CAP:
			/*
			 * 8-byte chip capability bitmask. bit3
			 * (MT792x_CHIP_CAP_WF_RF_PIN_CTRL_EVT_EN) gates the
			 * WF_RF_PIN_CTRL MCU command that routes the shared 2.4GHz
			 * antenna to BT. Sending it on a chip without the bit wedges
			 * the BT controller, so capture the mask and only send when
			 * Linux would.
			 */
			if (len >= sizeof(uint64_t)) {
				memcpy(&sc->sc_capa.chip_cap,
				    mtod(m, caddr_t), sizeof(uint64_t));
				MWX_DEV_LOG(sc,
				    "NIC cap chip_cap=0x%016llx WF_RF_PIN_CTRL=%d\n",
				    (unsigned long long)sc->sc_capa.chip_cap,
				    !!(sc->sc_capa.chip_cap & 0x8));
			}
			break;
		case MT_NIC_CAP_TX_RESOURCE:
			/* unused on PCIe devices */
			break;
		}
		m_adj(m, len);
	}

	printf("%s: address %s\n", DEVNAME(sc), ether_sprintf(sc->sc_lladdr));

	m_freem(m);
	return 0;
}

int
mt7921_mcu_fw_log_2_host(struct mwx_softc *sc, uint8_t ctrl)
{
	struct {
		uint8_t	ctrl;
		uint8_t	pad[3];
	} req = {
		.ctrl = ctrl,
	};

	return mwx_mcu_send_msg(sc, MCU_CE_CMD_FWLOG_2_HOST, &req,
	    sizeof(req), NULL);
}

int
mt7921_mcu_set_eeprom(struct mwx_softc *sc)
{
	struct req_hdr {
		uint8_t	buffer_mode;
		uint8_t	format;
		uint8_t pad[2];
	} req = {
		.buffer_mode = EE_MODE_EFUSE,
		.format = EE_FORMAT_WHOLE,
	};

	return mwx_mcu_send_wait(sc, MCU_EXT_CMD_EFUSE_BUFFER_MODE, &req,
	    sizeof(req));
}

int
mt7921_mcu_set_rts_thresh(struct mwx_softc *sc, uint32_t val, uint8_t band)
{
	struct {
		uint8_t		prot_idx;
		uint8_t		band;
		uint8_t		rsv[2];
		uint32_t	len_thresh;
		uint32_t	pkt_thresh;
	} __packed req = {
		.prot_idx = 1,
		.band = band,
		.len_thresh = htole32(val),
		.pkt_thresh = htole32(0x2),
	};

	return mwx_mcu_send_wait(sc, MCU_EXT_CMD_PROTECT_CTRL, &req,
	    sizeof(req));
}

int
mwx_mcu_set_deep_sleep(struct mwx_softc *sc, int ena)
{
	struct mwx_connac_config req = {
		.resp_type = 0,
	};

	DPRINTF("%s: %s deep sleep\n", DEVNAME(sc), ena ? "enable" : "disable");
	snprintf((char *)req.data, sizeof(req.data), "KeepFullPwr %d", !ena);
	return mwx_mcu_send_msg(sc, MCU_CE_CMD_CHIP_CONFIG, &req,
	     sizeof(req), NULL);
}

void
mt7921_mcu_low_power_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct mt7921_mcu_lp_event {
		uint8_t state;
		uint8_t reserved[3];
	} __packed *event;

	if (mbuf_len(m) < sizeof(*event))
		return;
	event = mtod(m, struct mt7921_mcu_lp_event *);
	DPRINTF("%s: low power event state %d\n", DEVNAME(sc), event->state);
}

void
mt7921_mcu_tx_done_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct mt7921_mcu_tx_done_event {
		uint8_t		pid;
		uint8_t		status;
		uint16_t	seq;
		uint8_t		wlan_idx;
		uint8_t		tx_cnt;
		uint16_t	tx_rate;
		uint8_t		flag;
		uint8_t		tid;
		uint8_t		rsp_rate;
		uint8_t		mcs;
		uint8_t		bw;
		uint8_t		tx_pwr;
		uint8_t		reason;
		uint8_t		rsv0[1];
		uint32_t	delay;
		uint32_t	timestamp;
		uint32_t	applied_flag;
		uint8_t		txs[28];
		uint8_t		rsv1[32];
	} __packed *event;

	if (mbuf_len(m) < sizeof(*event))
		return;
	event = mtod(m, struct mt7921_mcu_tx_done_event *);
	// TODO mt7921_mac_add_txs(dev, event->txs);
}

int
mt7921_mcu_hw_scan(struct mwx_softc *sc, int bgscan)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_channel *c;
	struct mt76_connac_hw_scan_req	*req;
	struct mbuf *m;
	int n_ssids = 0;
	int rv;
	uint8_t nchan, n_2g = 0, n_5g = 0;

	m = mwx_mcu_alloc_msg(sizeof(*req));
	if (m == NULL)
		return ENOMEM;
	req = mtod(m, struct mt76_connac_hw_scan_req *);
	/* The mbuf payload is not initialized by allocation. */
	memset(req, 0, sizeof(*req));

	sc->sc_flags |= MWX_FLAG_SCANNING;
	sc->sc_scan_start_rx = sc->sc_rx_pkt_normal + sc->sc_rx_pkt_normal_mcu;
	sc->sc_scan_seq_num = (sc->sc_scan_seq_num + 1) & 0x7f;

	req->seq_num = sc->sc_scan_seq_num /* | sc->sc_band_idx << 7 */;
	req->bss_idx = /* mvif->idx */ 0;
	req->scan_type = /* sreq->n_ssids ? 1 : */ 0;
	req->probe_req_num = /* sreq->n_ssids ? 2 : */ 0;
	req->version = 1;

#ifdef AIRPORT_WCL
	/*
	 * Active WCL scans copy up to 4 primary + 6 extended SSID targets
	 * (Instant Hotspot / hidden SSIDs). Explicit joins without a separate
	 * scan request probe ic_des_essid and visit the candidate channels first.
	 */
	if (ic->ic_wcl_scan_requested && ic->ic_wcl_scan_active &&
	    ic->ic_wcl_scan_target_count > 0 &&
	    ic->ic_wcl_scan_target_count <= 10) {
		for (unsigned i = 0; i < ic->ic_wcl_scan_target_count; i++) {
			uint8_t slen = ic->ic_wcl_scan_target_lengths[i];
			if (!slen || slen > IEEE80211_NWID_LEN)
				continue;
			auto *dst = (n_ssids < 4) ? &req->ssids[n_ssids] :
			    &req->ext_ssids[n_ssids - 4];
			dst->ssid_len = htole32(slen);
			memcpy(dst->ssid, ic->ic_wcl_scan_targets[i], slen);
			n_ssids++;
		}
	}
	if (ic->ic_wcl_scan_requested && ic->ic_wcl_scan_active &&
	    n_ssids == 0 && ic->ic_wcl_scan_ssid_length > 0 &&
	    ic->ic_wcl_scan_ssid_length <= IEEE80211_NWID_LEN) {
		req->ssids[0].ssid_len = htole32(ic->ic_wcl_scan_ssid_length);
		memcpy(req->ssids[0].ssid, ic->ic_wcl_scan_ssid,
		    ic->ic_wcl_scan_ssid_length);
		n_ssids = 1;
	}
	if (!ic->ic_wcl_scan_requested && ic->ic_wcl_join_requested &&
	    ic->ic_des_esslen > 0 && ic->ic_des_esslen <= IEEE80211_NWID_LEN) {
		req->ssids[0].ssid_len = htole32(ic->ic_des_esslen);
		memcpy(req->ssids[0].ssid, ic->ic_des_essid, ic->ic_des_esslen);
		n_ssids = 1;
	}
	if (n_ssids || (ic->ic_wcl_scan_requested &&
	    AirportWCL::scanUsesProbes(true, ic->ic_wcl_scan_active))) {
		req->scan_type = 1;
		req->probe_req_num = 2;
	}
#endif

	req->ssid_type = n_ssids ? 0x4 : 0x1;
	req->ssid_type_ext = (n_ssids
#ifdef AIRPORT_WCL
	    && !(ic->ic_wcl_scan_requested && ic->ic_wcl_scan_wildcard)
#endif
	    ) ? 1 : 0;
	req->ssids_num = (n_ssids < 4) ? n_ssids : 4;
	req->ext_ssids_num = (n_ssids > 4) ? (n_ssids - 4) : 0;

#ifdef AIRPORT_WCL
	uint8_t join_channels[32];
	const bool restrict_join = !ic->ic_wcl_scan_requested && ic->ic_wcl_join_requested &&
	    ic->ic_wcl_candidates.takeScanChannels(join_channels, [ic](unsigned index) {
		    return index <= IEEE80211_CHAN_MAX && ic->ic_channels[index].ic_flags != 0;
	    });
#endif

	/* Prefer-5 GHz mode visits 5 GHz first, so a dual-band SSID's 5 GHz node is known before its 2.4 GHz beacon. */
	bool from5 = nmx_wifi_band != '2' && nmx_wifi_band != '5';
	nchan = 0;
	for (int pass = 0; pass < (from5 ? 2 : 1); pass++)
	for (c = &ic->ic_channels[1];
	    c <= &ic->ic_channels[IEEE80211_CHAN_MAX] &&
	    nchan < 64; c++) {
		struct mt76_connac_mcu_scan_channel *chan;
		uint8_t channel_num;

		if (c->ic_flags == 0)
			continue;
#ifdef AIRPORT_WCL
		if (restrict_join && !AirportWCL::scanChannelSelected(join_channels, true,
		    unsigned(c - ic->ic_channels)))
			continue;
#endif
		/* prefer-5 GHz: pass 0 takes the 5 GHz channels, pass 1 the 2.4 GHz ones */
		if (from5 && (pass == 0) == IEEE80211_IS_CHAN_2GHZ(c))
			continue;
#ifdef AIRPORT_WCL
		bool restrict_chan = ic->ic_wcl_scan_requested && ic->ic_wcl_scan_restricted;
		if (!AirportWCL::scanChannelSelected(ic->ic_wcl_scan_channels,
		    restrict_chan,
		    ieee80211_mhz2ieee(c->ic_freq, 0)))
			continue;
#endif

		if (nchan < 32)
			chan = &req->channels[nchan];
		else
			chan = &req->ext_channels[nchan - 32];

		channel_num = ieee80211_mhz2ieee(c->ic_freq, 0);
		/* TODO IEEE80211_IS_CHAN_6GHZ -> chan->band = 3*/
		if (IEEE80211_IS_CHAN_2GHZ(c)) {
			chan->band = 1;
			n_2g++;
		} else {
			chan->band = 2;
			n_5g++;
		}
		chan->channel_num = channel_num;
		nchan++;
	}

	if (nchan <= 32) {
		req->channels_num = nchan;
	} else {
		req->channels_num = 32;
		req->ext_channels_num = nchan - 32;
	}

	req->channel_type = nchan ? 4 : 0;
	/*
	 * Match Linux mt76_connac_mcu_hw_scan() for Connac2 (MT7921/MT7922):
	 * passing 0 with SCAN_FUNC_SPLIT_SCAN lets firmware use its native fast
	 * split-scan dwell instead of forcing >=120 ms/ch (~240 ms with home
	 * return = 8-12 s per UI scan).
	 */
	req->timeout_value = 0;
	req->channel_min_dwell_time = 0;
	req->channel_dwell_time = 0;


#ifdef NOTYET
	if (sreq->ie_len > 0) {
		memcpy(req->ies, sreq->ie, sreq->ie_len);
		req->ies_len = htole16(sreq->ie_len);
	}
#endif

	req->scan_func |= SCAN_FUNC_SPLIT_SCAN;

	/* wildcard BSSID */
	memset(req->bssid, 0xff, ETHER_ADDR_LEN);
#ifdef NOTYET
	if (sreq->flags & NL80211_SCAN_FLAG_RANDOM_ADDR) {
		get_random_mask_addr(req->random_mac, sreq->mac_addr,
		    sreq->mac_addr_mask);
		req->scan_func |= SCAN_FUNC_RANDOM_MAC;
	}
#endif

	MWX_DEV_LOG(sc,
	    "scan request seq=%u channels=%u 2g=%u 5g=%u primary=%u ext=%u timeout=%u dwell=%u min_dwell=%u scan_func=0x%08x ssid_type=0x%x\n",
	    sc->sc_scan_seq_num, nchan, n_2g, n_5g, req->channels_num,
	    req->ext_channels_num, le16toh(req->timeout_value),
	    le16toh(req->channel_dwell_time),
	    le16toh(req->channel_min_dwell_time),
	    le32toh(req->scan_func), req->ssid_type);

	++sc->sc_scan_gen;
	rv = mwx_mcu_send_mbuf(sc, MCU_CE_CMD_START_HW_SCAN, m, NULL);
	if (rv != 0)
		sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
#if defined(KERNEL) && defined(MTK_AWDL_HAL)
	else {
		sc->sc_pm_diag.scanStartUs = mwx_now_us();
		sc->sc_pm_diag.lastScanCh = nchan;
	}
#endif

	return rv;
}

int
mt7921_mcu_hw_scan_cancel(struct mwx_softc *sc)
{
	struct {
		uint8_t		seq_num;
		uint8_t		is_ext_channel;
		uint8_t		rsv[2];
	} __packed req = {
		.seq_num = sc->sc_scan_seq_num,
	};
	int rv;

	++sc->sc_scan_gen;
	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_CANCEL_HW_SCAN, &req,
	    sizeof(req), NULL);
	if (rv == 0)
		sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
	return rv;
}

void
mwx_end_scan_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	int s;
	uint32_t myGen = __atomic_exchange_n(&sc->sc_scan_done_gen, 0u, __ATOMIC_ACQ_REL);

	if (!myGen || myGen != sc->sc_scan_gen) {
		MWX_DEV_LOG(sc, "ignoring stale scan task done_gen=%u cur_gen=%u\n",
		    myGen, sc->sc_scan_gen);
		return;
	}

	auto finishScan = [](struct mwx_softc *sc, uint32_t gen) {
		struct ieee80211com *ic = &sc->sc_ic;
		bool restoreOk = true;
		if (gen != sc->sc_scan_gen || sc->sc_stopping || sc->sc_detaching)
			return;
#if defined(MTK_AWDL_HAL)
		const bool restoreHome = (sc->sc_flags & MWX_FLAG_BGSCAN) &&
		    sc->sc_fw_loaded && !sc->sc_detaching && !sc->sc_suspended &&
		    !sc->sc_sys_suspended && !sc->sc_resetting &&
		    ic->ic_state == IEEE80211_S_RUN &&
		    sc->sc_ns_state == IEEE80211_S_RUN &&
		    ic->ic_bss && ic->ic_bss->ni_chan &&
		    ic->ic_bss->ni_chan != IEEE80211_CHAN_ANYC;
		if (restoreHome) {
			int r1 = mwx_mcu_set_deep_sleep(sc, 0);
			if (gen != sc->sc_scan_gen || sc->sc_stopping || sc->sc_detaching)
				return;
			int r2 = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH);
			if (gen != sc->sc_scan_gen || sc->sc_stopping || sc->sc_detaching)
				return;
			int r3 = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_CHANNEL_SWITCH);
			if (gen != sc->sc_scan_gen || sc->sc_stopping || sc->sc_detaching)
				return;
			mwx_write(sc, MT_WF_RFCR(0), sc->sc_rxfilter & ~sc->sc_offchan_filter_bits);
			mt7921_mac_set_timing(sc);
			mwx_set(sc, MT_MIB_SCR1(0), MT_MIB_TXDUR_EN | MT_MIB_RXDUR_EN);
			int r4 = mwx_send_null_pm(sc, 0);
			if (gen != sc->sc_scan_gen || sc->sc_stopping || sc->sc_detaching)
				return;
			if (r2 != 0 || r3 != 0 || r4 != 0) {
				restoreOk = false;
				MWX_DEV_LOG(sc,
				    "bgscan home restore failed ds=%d rxp=%d ch=%d pm0=%d\n",
				    r1, r2, r3, r4);
				mwx_reset(sc);
			} else {
				++sc->sc_pm_diag.bgRest;
				mwx_offchan_publish(sc);
			}
		}
		if (restoreOk)
			sc->sc_flags &= ~MWX_FLAG_BGSCAN;
#endif
		if (gen != sc->sc_scan_gen || sc->sc_stopping || sc->sc_detaching)
			return;
		if (!restoreOk) {
			ic->ic_flags &= ~(IEEE80211_F_BGSCAN | IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
#ifdef AIRPORT_WCL
			if (ic->ic_wcl_scan_requested && ic->ic_event_handler) {
				ic->ic_wcl_scan_requested = false;
				(*ic->ic_event_handler)(ic, IEEE80211_EVT_SCAN_ABORTED, NULL);
			}
#endif
			return;
		}
		/*
		 * Entering RUN cancels the hardware scan, but the firmware can still
		 * report its completion afterwards. Ending that stale scan made
		 * net80211 choose and re-join the BSS we had just associated to
		 * (without a deauth), which the AP then ignored. Only background
		 * scans may complete while associated.
		 */
		if (ic->ic_state == IEEE80211_S_RUN &&
		    (ic->ic_flags & IEEE80211_F_BGSCAN) == 0) {
			MWX_DEV_LOG(sc, "ignoring stale scan completion in RUN\n");
			return;
		}
		ieee80211_end_scan(&ic->ic_if);
	};

	struct EndScanCtx {
		struct mwx_softc *sc;
		uint32_t gen;
		decltype(finishScan) *fn;
	} ctx = { sc, myGen, &finishScan };
	auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
	if (ih && ih->workloop) {
		ih->workloop->runAction([](OSObject *, void *p, void *, void *, void *) -> IOReturn {
			auto *c = static_cast<EndScanCtx *>(p);
			(*c->fn)(c->sc, c->gen);
			return kIOReturnSuccess;
		}, ih, &ctx);
	} else {
		s = splnet();
		finishScan(sc, myGen);
		splx(s);
	}
}

void
mt7921_mcu_scan_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct mt76_connac_hw_scan_done *event;
	uint32_t probe_sum = 0, mdrdy_sum = 0;
	int i, nodes_before;

	if (!(sc->sc_flags & MWX_FLAG_SCANNING)) {
		MWX_DEV_LOG(sc, "scan done ignored: not scanning\n");
		return;
	}
	if (mbuf_len(m) >= sizeof(*event)) {
		event = mtod(m, struct mt76_connac_hw_scan_done *);
		if ((event->seq_num & 0x7f) != sc->sc_scan_seq_num) {
			MWX_DEV_LOG(sc,
			    "scan done ignored: stale seq=%u expected=%u\n",
			    event->seq_num, sc->sc_scan_seq_num);
			return;
		}
	}

	sc->sc_scan_done_count++;
	nodes_before = mwx_count_nodes(ic);
	sc->sc_scan_last_ieee80211_nodes = nodes_before;

	if (mbuf_len(m) >= sizeof(*event)) {
		event = mtod(m, struct mt76_connac_hw_scan_done *);
		for (i = 0; i < MT76_HW_SCAN_DONE_MAX_CHANNEL_NUM; i++) {
			probe_sum += event->beacon_probe_num[i];
			mdrdy_sum += event->mdrdy_count[i];
		}
		MWX_DEV_LOG(sc,
		    "scan done #%u seq=%u complete_ch=%u state=%u version=%u beacon_scan=%u probe_sum=%u mdrdy_sum=%u beacon_2g=%u beacon_5g=%u nodes_before=%d rx_norm=%u rx_fail=%u\n",
		    sc->sc_scan_done_count, event->seq_num,
		    event->complete_channel_num, event->current_state,
		    event->version, le32toh(event->beacon_scan_num),
		    probe_sum, mdrdy_sum, le32toh(event->beacon_2g_num),
		    le32toh(event->beacon_5g_num), nodes_before,
		    sc->sc_rx_pkt_normal, sc->sc_rx_fill_fail);
		if (mwx_scan_check_rx_deaf(sc, event->complete_channel_num,
		    le32toh(event->beacon_scan_num), probe_sum, mdrdy_sum))
			return;
	} else {
		MWX_DEV_LOG(sc,
		    "scan done #%u short event len=%zu nodes_before=%d rx_norm=%u rx_fail=%u\n",
		    sc->sc_scan_done_count, mbuf_len(m), nodes_before,
		    sc->sc_rx_pkt_normal, sc->sc_rx_fill_fail);
	}

#if defined(MTK_AWDL_HAL)
	if (sc->sc_pm_diag.scanStartUs) {
		const uint64_t now = mwx_now_us();
		sc->sc_pm_diag.lastScanMs = now > sc->sc_pm_diag.scanStartUs ?
		    uint32_t((now - sc->sc_pm_diag.scanStartUs) / 1000) : 0;
		sc->sc_pm_diag.scanStartUs = 0;
	}
	++sc->sc_pm_diag.scanCount;
	/*
	 * Firmware already completed this scan (MCU_EVENT_SCAN_DONE); sending
	 * CANCEL_HW_SCAN afterwards confuses firmware state. Keep MWX_FLAG_BGSCAN
	 * until mwx_end_scan_task() restores the home radio/PM state so AWDL
	 * off-channel visits cannot race with post-BGSCAN restoration.
	 */
	sc->sc_flags &= ~MWX_FLAG_SCANNING;
	if (ic->ic_state != IEEE80211_S_RUN)
		sc->sc_flags &= ~MWX_FLAG_BGSCAN;
#else
	sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
#endif
	__atomic_store_n(&sc->sc_scan_done_gen, sc->sc_scan_gen, __ATOMIC_RELEASE);
	task_add(systq, &sc->sc_scan_task);
}

int
mt7921_mcu_set_mac_enable(struct mwx_softc *sc, int band, int enable)
{
	struct {
		uint8_t		enable;
		uint8_t		band;
		uint8_t		rsv[2];
	} __packed req = {
		.enable = (uint8_t)enable,
		.band = (uint8_t)band,
	};

	return mwx_mcu_send_wait(sc, MCU_EXT_CMD_MAC_INIT_CTRL, &req,
	    sizeof(req));
}

int
mt7921_mcu_set_channel_domain(struct mwx_softc *sc)
{
	struct {
		uint8_t		alpha2[4]; /* regulatory_request.alpha2 */
		uint8_t		bw_2g;	/* BW_20_40M		0
					 * BW_20M		1
					 * BW_20_40_80M		2
					 * BW_20_40_80_160M	3
					 * BW_20_40_80_8080M	4
					 */
		uint8_t		bw_5g;
		uint8_t		bw_6g;
		uint8_t		pad;
		uint8_t		n_2ch;
		uint8_t		n_5ch;
		uint8_t		n_6ch;
		uint8_t		pad2;
	} __packed *hdr;
	struct {
		uint16_t	hw_value;
		uint16_t	pad;
		uint32_t	flags;
	} __packed *channel;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_channel *chan;
	struct mbuf *m;
	int i, len, rv;
	int n_2ch = 0, n_5ch = 0, n_6ch = 0;

	len = sizeof(*hdr) + IEEE80211_CHAN_MAX * sizeof(channel);
	m = mwx_mcu_alloc_msg(len);
	if (m == NULL)
		return ENOMEM;
	hdr = (decltype(hdr))mbuf_data(m);

	hdr->alpha2[0] = '0';
	hdr->alpha2[1] = '0';

	channel = (decltype(channel))(hdr + 1);

	hdr->bw_2g = 0;	/* BW_20_40M */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		chan = &ic->ic_channels[i];
		if (!IEEE80211_IS_CHAN_2GHZ(chan))
			continue;

		channel->hw_value = htole16(ieee80211_chan2ieee(ic, chan));
		channel->flags = htole32(0);	/* XXX */

		channel++;
		n_2ch++;
	}
	int no_160 = 0;
	bool allow_160 = (sc->sc_hwtype == MWX_HW_MT7922) &&
	    !PE_parse_boot_argn("-no160", &no_160, sizeof(no_160));
	hdr->bw_5g = allow_160 ? 3 : 2; /* 3 = 160M, 2 = 80M */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		chan = &ic->ic_channels[i];
		if (!IEEE80211_IS_CHAN_5GHZ(chan))
			continue;

		channel->hw_value = htole16(ieee80211_chan2ieee(ic, chan));
		channel->flags = htole32(0);	/* XXX */

		channel++;
		n_5ch++;
	}
#ifdef NOTYET
	/* 6GHz handling */
	hdr->bw_6g = (sc->sc_hwtype == MWX_HW_MT7922) ? 3 : 2; /* 3 = 160M, 2 = 80M */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		chan = &ic->ic_channels[i];
		if (!IEEE80211_IS_CHAN_6GHZ(chan))
			continue;

		channel->hw_value = htole16(ieee80211_chan2ieee(ic, chan));
		channel->flags = htole32(0);	/* XXX */

		channel++;
		n_6ch++;
	}
#endif

	memcpy(hdr->alpha2, sc->sc_alpha2, sizeof(sc->sc_alpha2));
	hdr->n_2ch = n_2ch;
	hdr->n_5ch = n_5ch;
	hdr->n_6ch = n_6ch;

	mwx_mcu_set_len(m, channel);
	rv = mwx_mcu_send_mbuf(sc, MCU_CE_CMD_SET_CHAN_DOMAIN, m, NULL);
	return rv;
}

uint8_t
mt7921_mcu_chan_bw(struct ieee80211_channel *channel)
{
	/*
	 * following modes are not yet supported
	 *  CMD_CBW_5MHZ, CMD_CBW_10MHZ, CMD_CBW_8080MHZ
	 */
	if (channel->ic_flags & IEEE80211_CHAN_VHT160)
		return CMD_CBW_160MHZ;
	if (channel->ic_flags & IEEE80211_CHAN_VHT80)
		return CMD_CBW_80MHZ;
	if (channel->ic_flags & IEEE80211_CHAN_40MHZ)
		return CMD_CBW_40MHZ;
	return CMD_CBW_20MHZ;
}

/*
 * Operating bandwidth and center channel negotiated with the AP: VHT80,
 * HT40 or 20 MHz.
 */
static void
mwx_node_chan_width(struct ieee80211_node *ni, uint8_t *bw, uint8_t *center)
{
	*bw = CMD_CBW_20MHZ;
	*center = ieee80211_mhz2ieee(ni->ni_chan->ic_freq, ni->ni_chan->ic_flags);
	if (ni->ni_chan->ic_center_freq1 == 0)
		return;
	if (((ni->ni_flags & IEEE80211_NODE_VHT) || (ni->ni_flags & IEEE80211_NODE_HE)) &&
	    ni->ni_chw == IEEE80211_CHAN_WIDTH_160) {
		*bw = CMD_CBW_160MHZ;
		*center = ieee80211_mhz2ieee(ni->ni_chan->ic_center_freq1,
		    ni->ni_chan->ic_flags);
	} else if (((ni->ni_flags & IEEE80211_NODE_VHT) || (ni->ni_flags & IEEE80211_NODE_HE)) &&
	    ni->ni_chw == IEEE80211_CHAN_WIDTH_80) {
		*bw = CMD_CBW_80MHZ;
		*center = ieee80211_mhz2ieee(ni->ni_chan->ic_center_freq1,
		    ni->ni_chan->ic_flags);
	} else if ((ni->ni_flags & (IEEE80211_NODE_HT | IEEE80211_NODE_VHT | IEEE80211_NODE_HE)) &&
	    ni->ni_chw == IEEE80211_CHAN_WIDTH_40) {
		*bw = CMD_CBW_40MHZ;
		*center = ieee80211_mhz2ieee(ni->ni_chan->ic_center_freq1,
		    ni->ni_chan->ic_flags);
	}
}

int
mt7921_mcu_set_chan_info(struct mwx_softc *sc, int cmd, bool awdl, uint8_t visit, uint8_t bw, uint8_t center)
{
	struct ieee80211_channel *channel;
	struct {
		uint8_t		control_ch;
		uint8_t		center_ch;
		uint8_t		bw;
		uint8_t		tx_streams_num;
		uint8_t		rx_streams;	/* mask or num */
		uint8_t		switch_reason;
		uint8_t		band_idx;
		uint8_t		center_ch2;	/* for 80+80 only */
		uint16_t	cac_case;
		uint8_t		channel_band;
		uint8_t		rsv0;
		uint32_t	outband_freq;
		uint8_t		txpower_drop;
		uint8_t		ap_bw;
		uint8_t		ap_center_ch;
		uint8_t		rsv1[57];
	} __packed req = {
		.tx_streams_num = sc->sc_capa.num_streams,
		.rx_streams = sc->sc_capa.antenna_mask,
		.band_idx = 0,	/* XXX 0 or 1 */
	};

	if (sc->sc_ic.ic_opmode == IEEE80211_M_STA && sc->sc_ic.ic_bss != NULL &&
	    sc->sc_ic.ic_bss->ni_chan != NULL && sc->sc_ic.ic_bss->ni_chan != IEEE80211_CHAN_ANYC)
		channel = sc->sc_ic.ic_bss->ni_chan;
	else
		channel = sc->sc_ic.ic_ibss_chan;
	if (channel == NULL || channel == IEEE80211_CHAN_ANYC || channel->ic_freq == 0)
		channel = &sc->sc_ic.ic_channels[6];

	req.control_ch = ieee80211_mhz2ieee(channel->ic_freq,
		    channel->ic_flags);
	req.center_ch = req.control_ch;
	req.bw = CMD_CBW_20MHZ;
	/* Use the negotiated operating width, not the channel capabilities. */
	if (sc->sc_ic.ic_opmode == IEEE80211_M_STA && sc->sc_ic.ic_bss != NULL &&
	    channel == sc->sc_ic.ic_bss->ni_chan)
		mwx_node_chan_width(sc->sc_ic.ic_bss, &req.bw, &req.center_ch);

	req.ap_bw = req.bw;
	req.ap_center_ch = req.center_ch;

#ifdef NOTYET
	if (channel->ic_flags & IEEE80211_CHAN_6GHZ)
		req.channel_band = 2;
	else
#endif
	if (channel->ic_flags & IEEE80211_CHAN_5GHZ)
		req.channel_band = 1;
	else
		req.channel_band = 0;

#ifdef NOTYET
	if (dev->mt76.hw->conf.flags & IEEE80211_CONF_OFFCHANNEL)
		req.switch_reason = CH_SWITCH_SCAN_BYPASS_DPD;
	else if ((chandef->chan->flags & IEEE80211_CHAN_RADAR) &&
		 chandef->chan->dfs_state != NL80211_DFS_AVAILABLE)
		req.switch_reason = CH_SWITCH_DFS;
	else
#endif
		req.switch_reason = CH_SWITCH_NORMAL;

	if (cmd == MCU_EXT_CMD_CHANNEL_SWITCH)
		req.rx_streams = sc->sc_capa.num_streams;

#ifdef NOTYET
	if (chandef->width == NL80211_CHAN_WIDTH_80P80) {
		int freq2 = chandef->center_freq2;
		req.center_ch2 = ieee80211_frequency_to_channel(freq2);
	}
#endif

#if defined(MTK_AWDL_HAL)
	if (visit) {
		static_assert(CH_SWITCH_SCAN_BYPASS_DPD == 9, "Connac2 scan switch reason");
		req.control_ch = visit;
		req.center_ch = req.ap_center_ch = center;
		req.bw = req.ap_bw = bw;
		req.channel_band = visit <= 14 ? 0 : 1;
		if (awdl) {
			req.switch_reason = CH_SWITCH_NORMAL;
			return mwx_awdl_send_command(sc, cmd, &req, sizeof(req), "standalone-channel");
		}
		req.switch_reason = (cmd == MCU_EXT_CMD_CHANNEL_SWITCH && !sc->sc_offchan.normalSwitch) ?
		    CH_SWITCH_SCAN_BYPASS_DPD : CH_SWITCH_NORMAL;
		int seq;
		int err = mwx_mcu_send_msg(sc, cmd, &req, sizeof(req), &seq);
		if (err) return err;
		err = mwx_mcu_wait_resp_int(sc, cmd, seq, nullptr, false, 500);
		if (err == ETIMEDOUT) {
			sc->sc_mcu_wait[seq].mcu_done = -1;
			sc->sc_offchan_late_until[seq] = mwx_now_us() + 5000000;
			sc->sc_offchan_late_mask |= 1u << seq;
		}
		return err;
	}
	if (awdl)
		return mwx_awdl_send_command(sc, cmd, &req, sizeof(req), "standalone-channel");
#endif
	return mwx_mcu_send_wait(sc, cmd, &req, sizeof(req));
}

/* hardcoded version of what linux does */
void
mt7921_mcu_build_sku(struct mwx_softc *sc, int band, int8_t *sku)
{
	int max_power = 127;
	int i, offset = 4;

	memset(sku, max_power, MT_SKU_POWER_LIMIT);

	if (band == MT_TX_PWR_BAND_2GHZ) {
		/* cck */
		memset(sku, 0x28, 4);
	}

	/* ofdm */
	memset(sku + offset, 0x28, 8);
	offset += 8;

	/* ht */
	for (i = 0; i < 2; i++) {
		memset(sku + offset, 0x28, 8);
		offset += 8;
	}
	sku[offset++] = 0x28;

	/* vht */
	for (i = 0; i < 4; i++) {
		/* this only sets 10 out of 12 bytes on purpose */
		memset(sku + offset, 0x28, 10);
		offset += 12;
	}

	/* he */
	for (i = 0; i < 7; i++) {
		memset(sku + offset, 0x28, 12);
		offset += 12;
	}
}

int
mt7921_mcu_rate_txpower_band(struct mwx_softc *sc, int band,
    const uint8_t *chans, int n_chans, int is_last)
{
	struct mt76_connac_sku_tlv *sku_tlv;
	struct mt76_connac_tx_power_limit_tlv *tx_power_tlv;
	struct mbuf *m;
	int batch_size = 8;
	const int len = sizeof(*tx_power_tlv) + batch_size * sizeof(*sku_tlv);
	int rv = 0, idx, j;

	for (idx = 0; idx < n_chans; ) {
		int num_ch = batch_size;

		m = mwx_mcu_alloc_msg(len);
		if (m == NULL)
			return ENOMEM;
		tx_power_tlv = mtod(m, struct mt76_connac_tx_power_limit_tlv *);
		tx_power_tlv->n_chan = num_ch;
		tx_power_tlv->band = band;
		memcpy(tx_power_tlv->alpha2, sc->sc_alpha2,
		    sizeof(sc->sc_alpha2));

		if (n_chans - idx < batch_size) {
			num_ch = n_chans - idx;
			if (is_last)
				tx_power_tlv->last_msg = 1;
		}

		sku_tlv = (struct mt76_connac_sku_tlv *)(tx_power_tlv + 1);

		for (j = 0; j < num_ch; j++, idx++) {
			sku_tlv->channel = chans[idx];
			mt7921_mcu_build_sku(sc, band, sku_tlv->pwr_limit);
			sku_tlv++;
		}

		mwx_mcu_set_len(m, sku_tlv);
		rv = mwx_mcu_send_mbuf(sc, MCU_CE_CMD_SET_RATE_TX_POWER, m,
		    NULL);
		if (rv != 0)
			break;
	}

	return rv;
}

int
mt7921_mcu_set_rate_txpower(struct mwx_softc *sc)
{
	static const uint8_t chan_list_2ghz[] = {
	    1, 2,  3,  4,  5,  6,  7,
	    8, 9, 10, 11, 12, 13, 14
	};
	static const uint8_t chan_list_5ghz[] = {
	    36,  38,  40,  42,  44,  46,  48,
	    50,  52,  54,  56,  58,  60,  62,
	    64, 100, 102, 104, 106, 108, 110,
	    112, 114, 116, 118, 120, 122, 124,
	    126, 128, 132, 134, 136, 138, 140,
	    142, 144, 149, 151, 153, 155, 157,
	    159, 161, 165
	};
	static const uint8_t chan_list_6ghz[] = {
	    1,   3,   5,   7,   9,  11,  13,
	    15,  17,  19,  21,  23,  25,  27,
	    29,  33,  35,  37,  39,  41,  43,
	    45,  47,  49,  51,  53,  55,  57,
	    59,  61,  65,  67,  69,  71,  73,
	    75,  77,  79,  81,  83,  85,  87,
	    89,  91,  93,  97,  99, 101, 103,
	    105, 107, 109, 111, 113, 115, 117,
	    119, 121, 123, 125, 129, 131, 133,
	    135, 137, 139, 141, 143, 145, 147,
	    149, 151, 153, 155, 157, 161, 163,
	    165, 167, 169, 171, 173, 175, 177,
	    179, 181, 183, 185, 187, 189, 193,
	    195, 197, 199, 201, 203, 205, 207,
	    209, 211, 213, 215, 217, 219, 221,
	    225, 227, 229, 233
	};
	int rv = 0;

	if (sc->sc_capa.has_2ghz)
		rv = mt7921_mcu_rate_txpower_band(sc, MT_TX_PWR_BAND_2GHZ,
		    chan_list_2ghz, nitems(chan_list_2ghz),
		    !(sc->sc_capa.has_5ghz || sc->sc_capa.has_6ghz));
	if (rv == 0 && sc->sc_capa.has_5ghz)
		rv = mt7921_mcu_rate_txpower_band(sc, MT_TX_PWR_BAND_5GHZ,
		    chan_list_5ghz, nitems(chan_list_5ghz),
		    !sc->sc_capa.has_6ghz);
	if (rv == 0 && sc->sc_capa.has_6ghz)
		rv = mt7921_mcu_rate_txpower_band(sc, MT_TX_PWR_BAND_6GHZ,
		    chan_list_6ghz, nitems(chan_list_6ghz), 1);
	return rv;
}

void
mt7921_mac_reset_counters(struct mwx_softc *sc)
{
	int i;

	for (i = 0; i < 4; i++) {
		mwx_read(sc, MT_TX_AGG_CNT(0, i));
		mwx_read(sc, MT_TX_AGG_CNT2(0, i));
	}

	/* XXX TODO stats in softc */

	/* reset airtime counters */
	mwx_read(sc, MT_MIB_SDR9(0));
	mwx_read(sc, MT_MIB_SDR36(0));
	mwx_read(sc, MT_MIB_SDR37(0));
	mwx_set(sc, MT_WF_RMAC_MIB_TIME0(0), MT_WF_RMAC_MIB_RXTIME_CLR);
	mwx_set(sc, MT_WF_RMAC_MIB_AIRTIME0(0), MT_WF_RMAC_MIB_RXTIME_CLR);
}

void
mt7921_mac_set_timing(struct mwx_softc *sc, uint8_t physical)
{
	uint16_t coverage_class = 0;		/* XXX */
	uint32_t val, reg_offset;
	uint32_t cck = MT_TIMEOUT_CCK_DEF_VAL;
	uint32_t ofdm = MT_TIMEOUT_OFDM_DEF_VAL;
	uint32_t offset;
	struct ieee80211_channel *chan = NULL;
	if (sc->sc_ic.ic_opmode == IEEE80211_M_STA && sc->sc_ic.ic_bss != NULL)
		chan = sc->sc_ic.ic_bss->ni_chan;
	else
		chan = sc->sc_ic.ic_ibss_chan;

#if defined(MTK_AWDL_HAL)
	if (!physical && sc->sc_offchan.phase == Phase::Away) physical = sc->sc_offchan.away;
#endif
	bool is_2ghz = physical ? physical <= 14 : (!chan || IEEE80211_IS_CHAN_2GHZ(chan));
	uint32_t sifs = is_2ghz ? 10 : 16;
	uint32_t slottime = (!is_2ghz || (sc->sc_ic.ic_flags & IEEE80211_F_SHSLOT)) ?
	    IEEE80211_DUR_DS_SHSLOT : 20;

#ifdef NOTYET
	if (!test_bit(MT76_STATE_RUNNING, &phy->mt76->state))
		return;
#endif

	mwx_set(sc, MT_ARB_SCR(0),
	    MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
	delay(1);

	offset = 3 * coverage_class;
	reg_offset = offset | (offset << 16);

	mwx_write(sc, MT_TMAC_CDTR(0), cck + reg_offset);
	mwx_write(sc, MT_TMAC_ODTR(0), ofdm + reg_offset);
	mwx_write(sc, MT_TMAC_ICR0(0),
	    MT_IFS_EIFS_DEF | MT_IFS_RIFS_DEF |
	    (sifs << MT_IFS_SIFS_SHIFT) |
	    (slottime << MT_IFS_SLOT_SHIFT));

	if (slottime < 20 || !is_2ghz)
		val = MT7921_CFEND_RATE_DEFAULT;
	else
		val = MT7921_CFEND_RATE_11B;

	mwx_rmw(sc, MT_AGG_ACR0(0), val, MT_AGG_ACR_CFEND_RATE_MASK);
	mwx_clear(sc, MT_ARB_SCR(0),
	    MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
}

void
mwx_update_slot(struct ieee80211com *ic)
{
	if (!(ic->ic_if.if_flags & IFF_RUNNING))
		return;
	mt7921_mac_set_timing((struct mwx_softc *)ic->ic_if.if_softc);
}

int
mt7921_mcu_uni_add_dev(struct mwx_softc *sc, struct mwx_vif *mvif,
    struct mwx_node *mn, int enable)
{
	struct {
		struct {
			uint8_t		omac_idx;
			uint8_t		band_idx;
			uint16_t	pad;
		} __packed hdr;
		struct req_tlv {
			uint16_t	tag;
			uint16_t	len;
			uint8_t		active;
			uint8_t		pad;
			uint8_t		omac_addr[ETHER_ADDR_LEN];
		} __packed tlv;
	} dev_req = {
		.hdr = {
			.omac_idx = mvif->omac_idx,
			.band_idx = mvif->band_idx,
		},
		.tlv = {
			.tag = htole16(DEV_INFO_ACTIVE),
			.len = htole16(sizeof(dev_req.tlv)),
			.active = (uint8_t)enable,
		},
	};
	struct {
		struct {
			uint8_t		bss_idx;
			uint8_t		pad[3];
		} __packed hdr;
		struct mt76_connac_bss_basic_tlv basic;
	} basic_req = {
		.hdr = {
			.bss_idx = mvif->idx,
		},
		.basic = {
			.tag = htole16(UNI_BSS_INFO_BASIC),
			.len = htole16(
			    sizeof(struct mt76_connac_bss_basic_tlv)),
			.omac_idx = mvif->omac_idx,
			.band_idx = mvif->band_idx,
			.wmm_idx = mvif->wmm_idx,
			.active = (uint8_t)enable,
			.bmc_tx_wlan_idx = htole16(mn->wcid),
			.sta_idx = htole16(mn->wcid),
			.conn_state = 1,
		},
	};
	int rv, idx, cmd, len;
	void *data;

	switch (sc->sc_ic.ic_opmode) {
	case IEEE80211_M_MONITOR:
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_HOSTAP:
#endif
		basic_req.basic.conn_type =
		    htole32(STA_TYPE_AP | NETWORK_INFRA);
		break;
	case IEEE80211_M_STA:
		basic_req.basic.conn_type =
		    htole32(STA_TYPE_STA | NETWORK_INFRA);
		break;
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_IBSS:
		basic_req.basic.conn_type =
		    htole32(STA_TYPE_ADHOC | NETWORK_IBSS);
		break;
#endif
	default:
		panic("%s: unknown operation mode", DEVNAME(sc));
	}

	idx = mvif->omac_idx > EXT_BSSID_START ? HW_BSSID_0 : mvif->omac_idx;
	basic_req.basic.hw_bss_idx = idx;

	/* The address the vif answers to: the current one, not the factory one. */
	memcpy(dev_req.tlv.omac_addr,
	    IEEE80211_ADDR_EQ(sc->sc_ic.ic_myaddr, etheranyaddr) ?
	    sc->sc_lladdr : sc->sc_ic.ic_myaddr, ETHER_ADDR_LEN);

	if (enable) {
		cmd = MCU_UNI_CMD_DEV_INFO_UPDATE;
		data = &dev_req;
		len = sizeof(dev_req);
	} else {
		cmd = MCU_UNI_CMD_BSS_INFO_UPDATE;
		data = &basic_req;
		len = sizeof(basic_req);
	}

printf("%s: %s cmd %x mvif idx %d omac %d band %d wmm %d\n", DEVNAME(sc), __func__, cmd, mvif->idx, mvif->omac_idx, mvif->band_idx, mvif->wmm_idx);
	rv = mwx_mcu_send_wait(sc, cmd, data, len);
	if (rv < 0)
		return rv;

	if (enable) {
		cmd = MCU_UNI_CMD_BSS_INFO_UPDATE;
		data = &basic_req;
		len = sizeof(basic_req);
	} else {
		cmd = MCU_UNI_CMD_DEV_INFO_UPDATE;
		data = &dev_req;
		len = sizeof(dev_req);
	}

printf("%s: %s cmd %x wcid %d\n", DEVNAME(sc), __func__, cmd, mn->wcid);
	return mwx_mcu_send_wait(sc, cmd, data, len);
}

#if defined(MTK_AWDL_HAL)
static uint32_t
mt7921_mcu_awdl_dev_update(struct mwx_softc *sc, const uint8_t *mac, int enable)
{
	struct {
		struct {
			uint8_t		omac_idx;
			uint8_t		band_idx;
			uint16_t	pad;
		} __packed hdr;
		struct req_tlv {
			uint16_t	tag;
			uint16_t	len;
			uint8_t		active;
			uint8_t		pad;
			uint8_t		omac_addr[ETHER_ADDR_LEN];
		} __packed tlv;
	} dev_req = {
		.hdr = {
			.omac_idx = HW_BSSID_1,
			.band_idx = 0,
		},
		.tlv = {
			.tag = htole16(DEV_INFO_ACTIVE),
			.len = htole16(sizeof(dev_req.tlv)),
			.active = (uint8_t)(enable ? 1 : 0),
		},
	};
	if (mac)
		memcpy(dev_req.tlv.omac_addr, mac, ETHER_ADDR_LEN);
	return mwx_awdl_send_command(sc, MCU_UNI_CMD_DEV_INFO_UPDATE, &dev_req, sizeof(dev_req),
	    enable ? "dev-add" : "dev-remove");
}
#endif

int
mt7921_mcu_set_sniffer(struct mwx_softc *sc, int enable)
{
	struct {
		uint8_t		band_idx;
		uint8_t		pad[3];
		struct sniffer_enable_tlv {
			uint16_t	tag;
			uint16_t	len;
			uint8_t		enable;
			uint8_t		pad[3];
		}		enable;
	} req = {
		.band_idx = 0,
		.enable = {
			.tag = htole16(0),
			.len = htole16(sizeof(req.enable)),
			.enable = (uint8_t)enable,
		},
	};

	return mwx_mcu_send_wait(sc, MCU_UNI_CMD_SNIFFER, &req, sizeof(req));
}

int
mt7921_mcu_set_beacon_filter(struct mwx_softc *sc, int enable)
{
	int rv;

	if (enable) {
#ifdef NOTYET
		rv = mt7921_mcu_uni_bss_bcnft(dev, vif, true);
		if (rv)
			return rv;
#endif
		mwx_set(sc, MT_WF_RFCR(0), MT_WF_RFCR_DROP_OTHER_BEACON);
	} else {
		rv = mt7921_mcu_set_bss_pm(sc, 0);
		if (rv)
			return rv;
		mwx_clear(sc, MT_WF_RFCR(0), MT_WF_RFCR_DROP_OTHER_BEACON);
	}
	return 0;
}

int
mt7921_mcu_set_bss_pm(struct mwx_softc *sc, int enable)
{
#ifdef NOTYET
	struct {
		uint8_t		bss_idx;
		uint8_t		dtim_period;
		uint16_t	aid;
		uint16_t	bcn_interval;
		uint16_t	atim_window;
		uint8_t		uapsd;
		uint8_t		bmc_delivered_ac;
		uint8_t		bmc_triggered_ac;
		uint8_t		pad;
	} req = {
		.bss_idx = mvif->mt76.idx,
		.aid = htole16(vif->cfg.aid),
		.dtim_period = vif->bss_conf.dtim_period,
		.bcn_interval = htole16(vif->bss_conf.beacon_int),
	};
#endif
	struct {
		uint8_t		bss_idx;
		uint8_t		pad[3];
	} req_hdr = {
		.bss_idx = /* mvif->mt76.idx XXX */ 0,
	};
	int rv;

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_SET_BSS_ABORT,
		&req_hdr, sizeof(req_hdr), NULL);
#ifdef NOTYET
	if (rv != 0 || !enable)
		return rv;
	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_SET_BSS_CONNECTED,
		&req, sizeof(req), NULL);
#endif
	return rv;
}

#define IEEE80211_NUM_ACS	4
int
mt7921_mcu_set_tx(struct mwx_softc *sc, struct mwx_vif *mvif)
{
	struct edca {
		uint16_t	cw_min;
		uint16_t	cw_max;
		uint16_t	txop;
		uint16_t	aifs;
		uint8_t		guardtime;
		uint8_t		acm;
	} __packed;
	struct mt7921_mcu_tx {
		struct edca	edca[IEEE80211_NUM_ACS];
		uint8_t		bss_idx;
		uint8_t		qos;
		uint8_t		wmm_idx;
		uint8_t		pad;
	} __packed req = {
		.bss_idx = mvif->idx,
		.qos = (uint8_t)((sc->sc_ic.ic_flags & IEEE80211_F_QOS) ? 1 : 0),
		.wmm_idx = mvif->wmm_idx,
	};
#ifdef NOTYET
	struct mu_edca {
		uint8_t		cw_min;
		uint8_t		cw_max;
		uint8_t		aifsn;
		uint8_t		acm;
		uint8_t		timer;
		uint8_t		padding[3];
	};
	struct mt7921_mcu_mu_tx {
		uint8_t		ver;
		uint8_t		pad0;
		uint16_t	len;
		uint8_t		bss_idx;
		uint8_t		qos;
		uint8_t		wmm_idx;
		uint8_t		pad1;
		struct mu_edca	edca[IEEE80211_NUM_ACS];
		uint8_t		pad3[32];
	} __packed req_mu = {
		.bss_idx = mvif->mt76.idx,
		.qos = vif->bss_conf.qos,
		.wmm_idx = mvif->mt76.wmm_idx,
	};
#endif
	/*
	 * OpenBSD EDCA_AC_* (0=BE, 1=BK, 2=VI, 3=VO) -> MT7921 MCU edca[]
	 * indices (0=VI, 1=VO, 2=BE, 3=BK).
	 */
	static const int to_aci[IEEE80211_NUM_ACS] = { 2, 3, 0, 1 };
	struct ieee80211com *ic = &sc->sc_ic;
	bool qos = (ic->ic_flags & IEEE80211_F_QOS) != 0;
	int ac, rv;

	for (ac = 0; ac < IEEE80211_NUM_ACS; ac++) {
		const struct ieee80211_edca_ac_params *q =
		    &ic->ic_edca_ac[ac];
		struct edca *e = &req.edca[to_aci[ac]];

		if (qos && q->ac_aifsn != 0) {
			e->aifs = htole16(q->ac_aifsn);
			e->txop = htole16(q->ac_txoplimit);
			e->cw_min = htole16(q->ac_ecwmin ? q->ac_ecwmin : 5);
			e->cw_max = htole16(q->ac_ecwmax ? q->ac_ecwmax : 10);
			e->acm = q->ac_acm;
		} else {
			e->aifs = htole16(2);
			e->txop = htole16(0);
			e->cw_min = htole16(5);
			e->cw_max = htole16(10);
		}
	}

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_SET_EDCA_PARMS, &req,
	    sizeof(req), NULL);

#ifdef NOTYET
	if (rv)
		return rv;
	if (!vif->bss_conf.he_support)
		return 0;

	for (ac = 0; ac < IEEE80211_NUM_ACS; ac++) {
		struct ieee80211_he_mu_edca_param_ac_rec *q;
		struct mu_edca *e;

		if (!mvif->queue_params[ac].mu_edca)
			break;

		q = &mvif->queue_params[ac].mu_edca_param_rec;
		e = &(req_mu.edca[to_aci[ac]]);

		e->cw_min = q->ecw_min_max & 0xf;
		e->cw_max = (q->ecw_min_max & 0xf0) >> 4;
		e->aifsn = q->aifsn;
		e->timer = q->mu_edca_timer;
	}

	rv = mt76_mcu_send_msg(&dev->mt76, MCU_CE_CMD(SET_MU_EDCA_PARMS),
	    &req_mu, sizeof(req_mu), false);
#endif
	return rv;
}

static int mwx_split_msdu_offset(const uint8_t *p, size_t size, const uint8_t *receiver)
{
    int best = -1;
    size_t trailing = size;
    for (int offset = 0; offset <= 2; offset += 2) {
        if (size < size_t(offset + 14)) continue;
        const size_t n = (unsigned(p[offset + 12]) << 8) | p[offset + 13];
        const size_t available = size - offset - 14;
        if (!n || n > available) continue;
        const size_t extra = available - n;
        if (extra > 3) continue;
        if (extra < trailing || (extra == trailing && !memcmp(p + offset, receiver, 6))) {
            best = offset;
            trailing = extra;
        }
    }
    return best;
}

/* RXD group 1 retains the packet number after IV stripping. Its cipher
 * numbers are distinct from the Connac2 MCU key-install IDs. The caller
 * validates the length of all enabled descriptor groups before this read. */
static void
mwx_rx_security(struct ieee80211_rxinfo *rxi, uint32_t rxd1, const uint8_t *pn)
{
	if (!(rxi->rxi_flags & IEEE80211_RXI_HWDEC))
		return;
	switch ((rxd1 & MT_RXD1_NORMAL_SEC_MODE_MASK) >> MT_RXD1_NORMAL_SEC_MODE_SHIFT) {
	case 4:  rxi->rxi_cipher = IEEE80211_CIPHER_CCMP; break;
	case 10: rxi->rxi_cipher = IEEE80211_CIPHER_CCMP_256; break;
	case 11: rxi->rxi_cipher = IEEE80211_CIPHER_GCMP; break;
	case 12: rxi->rxi_cipher = IEEE80211_CIPHER_GCMP_256; break;
	default: return;
	}
	rxi->rxi_pn = 0;
	for (unsigned octet = 0; octet < 6; ++octet)
		rxi->rxi_pn |= uint64_t(pn[octet]) << (8 * octet);
	rxi->rxi_keyid = (rxd1 & MT_RXD1_NORMAL_KEY_ID_MASK) >> MT_RXD1_NORMAL_KEY_ID_SHIFT;
	rxi->rxi_flags |= IEEE80211_RXI_PN_VALID;
}

int
mt7921_mac_fill_rx(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_rxinfo *rxi)
{
	struct ieee80211com *ic = &sc->sc_ic;
	uint32_t *rxd, *rxv = NULL;
	uint32_t rxd0, rxd1, rxd2, rxd3, rxd4;
//	uint32_t mode = 0;
	uint16_t hdr_gap /*, seq_ctrl = 0, fc = 0 */;
	uint8_t chfnum, remove_pad /*, qos_ctl = 0, amsdu_info */;
	int idx, unicast, num_rxd = 6;
	int i;
//	bool insert_ccmp_hdr = false;

	if (mbuf_len(m) < num_rxd * sizeof(uint32_t)) {
		++sc->sc_rx_drops.shortFrame;
		if (sc->sc_rx_fill_fail < 64) {
			MWX_DEV_LOG(sc,
			    "rx drop reason=short-rxd len=%zu need=%zu\n",
			    mbuf_len(m), num_rxd * sizeof(uint32_t));
		}
		return -1;
	}

	rxd = mtod(m, uint32_t *);
	rxd0 = le32toh(rxd[0]);
	rxd1 = le32toh(rxd[1]);
	rxd2 = le32toh(rxd[2]);
	rxd3 = le32toh(rxd[3]);
	rxd4 = le32toh(rxd[4]);

	if (rxd1 & MT_RXD1_NORMAL_BAND_IDX) {
		++sc->sc_rx_drops.band;
		MWX_RX_DROP_LOG(sc, "band-idx", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -1;
	}

	if (rxd2 & MT_RXD2_NORMAL_AMSDU_ERR) {
		++sc->sc_rx_drops.amsduErr;
		if ((rxd3 & MT_RXD3_NORMAL_ADDR_TYPE_MASK) == MT_RXD3_NORMAL_U2M)
			++sc->sc_rx_drops.amsduErrU2m;
		MWX_RX_DROP_LOG(sc, "amsdu-err", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -1;
	}

	if (rxd2 & MT_RXD2_NORMAL_HDR_TRANS) {
		++sc->sc_rx_drops.hdrTrans;
		MWX_RX_DROP_LOG(sc, "hdr-trans", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -1;
	}

	/* ICV error or CCMP/BIP/WPI MIC error */
	if (rxd1 & MT_RXD1_NORMAL_ICV_ERR) {
		++sc->sc_rx_drops.icv;
		MWX_RX_DROP_LOG(sc, "icv", -1, rxd0, rxd1, rxd2, rxd3,
		    rxd4);
		ic->ic_stats.is_rx_decryptcrc++;
		return -1;
	}

	if (rxd1 & MT_RXD1_NORMAL_FCS_ERR) {
		++sc->sc_rx_drops.fcs;
		MWX_RX_DROP_LOG(sc, "fcs", -1, rxd0, rxd1, rxd2, rxd3,
		    rxd4);
		return -1;
	}

	if (rxd1 & MT_RXD1_NORMAL_TKIP_MIC_ERR) {
		/* report MIC failures to net80211 for TKIP */
		++sc->sc_rx_drops.tkip;
		MWX_RX_DROP_LOG(sc, "tkip-mic", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		ic->ic_stats.is_rx_locmicfail++;
		ieee80211_michael_mic_failure(ic, 0/* XXX */);
		return -1;
	}


	chfnum = (rxd3 & MT_RXD3_NORMAL_CH_NUM_MASK) >>
	    MT_RXD3_NORMAL_CH_NUM_SHIFT;
	unicast = (rxd3 & MT_RXD3_NORMAL_ADDR_TYPE_MASK) == MT_RXD3_NORMAL_U2M;
	idx = rxd1 & MT_RXD1_NORMAL_WLAN_IDX_MASK;

#if 0
	status->wcid = mt7921_rx_get_wcid(dev, idx, unicast);
	if (status->wcid) {
		struct mt7921_sta *msta;

		msta = container_of(status->wcid, struct mt7921_sta, wcid);
		spin_lock_bh(&dev->sta_poll_lock);
		if (list_empty(&msta->poll_list))
			list_add_tail(&msta->poll_list, &dev->sta_poll_list);
		spin_unlock_bh(&dev->sta_poll_lock);
	}
#endif

#if NOTYET
	if ((rxd0 & (MT_RXD0_NORMAL_IP_SUM | MT_RXD0_NORMAL_UDP_TCP_SUM)) ==
	    (MT_RXD0_NORMAL_IP_SUM | MT_RXD0_NORMAL_UDP_TCP_SUM)) {
		m->m_pkthdr.csum_flags = M_IPV4_CSUM_IN_OK |
		    M_TCP_CSUM_IN_OK | M_UDP_CSUM_IN_OK;
	}
#endif

	if ((rxd1 & MT_RXD1_NORMAL_SEC_MODE_MASK) != 0 &&
	    !(rxd1 & (MT_RXD1_NORMAL_CLM | MT_RXD1_NORMAL_CM))) {
		rxi->rxi_flags |= IEEE80211_RXI_HWDEC;
	} else if (ic->ic_state == IEEE80211_S_RUN) {
		/* Diagnose why the chip did not decrypt this frame. */
		static uint32_t nodec_log_count;
		if (nodec_log_count < 24) {
			MWX_DEV_LOG(sc,
			    "rx no-hwdec wlan_idx=%u sec_mode=%u cm=%d clm=%d sec_done=%d unicast=%d rxd=%08x/%08x/%08x/%08x\n",
			    rxd1 & MT_RXD1_NORMAL_WLAN_IDX_MASK,
			    (rxd1 & MT_RXD1_NORMAL_SEC_MODE_MASK) >> 16,
			    !!(rxd1 & MT_RXD1_NORMAL_CM),
			    !!(rxd1 & MT_RXD1_NORMAL_CLM),
			    !!(rxd1 & MT_RXD1_NORMAL_SEC_DONE),
			    (rxd3 & MT_RXD3_NORMAL_ADDR_TYPE_MASK) ==
			    MT_RXD3_NORMAL_U2M, rxd0, rxd1, rxd2, rxd3);
			nodec_log_count++;
		}
	}

	remove_pad = (rxd2 & MT_RXD2_NORMAL_HDR_OFFSET_MASK) >>
	    MT_RXD2_NORMAL_HDR_OFFSET_SHIFT;

	if (rxd2 & MT_RXD2_NORMAL_MAX_LEN_ERROR) {
		++sc->sc_rx_drops.maxLen;
		MWX_RX_DROP_LOG(sc, "max-len", -EINVAL, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -EINVAL;
	}

    num_rxd += (rxd1 & MT_RXD1_NORMAL_GROUP_4 ? 4 : 0) + (rxd1 & MT_RXD1_NORMAL_GROUP_1 ? 4 : 0) +
               (rxd1 & MT_RXD1_NORMAL_GROUP_2 ? 2 : 0);
    if (rxd1 & MT_RXD1_NORMAL_GROUP_3)
        num_rxd += (rxd1 & MT_RXD1_NORMAL_GROUP_5) ? 20 : 2;
	if (mbuf_len(m) < num_rxd * sizeof(uint32_t)) {
		++sc->sc_rx_drops.shortFrame;
		if (sc->sc_rx_fill_fail < 64) {
			MWX_DEV_LOG(sc,
			    "rx drop reason=short-groups len=%zu need=%zu rxd=%08x/%08x/%08x/%08x/%08x\n",
			    mbuf_len(m), num_rxd * sizeof(uint32_t),
			    rxd0, rxd1, rxd2, rxd3, rxd4);
		}
		return -1;
	}

	rxd += 6;

	if (rxd1 & MT_RXD1_NORMAL_GROUP_4) {
		rxd += 4;
	}
	if (rxd1 & MT_RXD1_NORMAL_GROUP_1) {
		mwx_rx_security(rxi, rxd1, (const uint8_t *)rxd);
		rxd += 4;
	}
	if (rxd1 & MT_RXD1_NORMAL_GROUP_2) {
		rxi->rxi_tstamp = le32toh(rxd[0]);
		rxd += 2;
	}
	if (rxd1 & MT_RXD1_NORMAL_GROUP_3) {	
		uint32_t v0, v1;
		int8_t chain[4], signal;

		rxv = rxd;
		rxd += 2;

		v0 = le32toh(rxv[0]); /* XXX not implemented yet */ 
		v1 = le32toh(rxv[1]);
#if defined(MTK_AWDL_HAL)
		sc->sc_awdl_last_pkt_rxv0 = v0;
#endif
		if ((rxd3 & MT_RXD3_NORMAL_ADDR_TYPE_MASK) == MT_RXD3_NORMAL_U2M)
			mwx_rx_rate_account(v0);

		if (rxd1 & MT_RXD1_NORMAL_GROUP_5) {
			rxd += 6;
			rxv = rxd;
			v1 = le32toh(rxv[0]); 
			rxd += 12;
		}
	

		chain[0] = rcpi_to_rssi(MT_PRXV_RCPI0_SHIFT, v1);
		chain[1] = rcpi_to_rssi(MT_PRXV_RCPI1_SHIFT, v1);
		chain[2] = rcpi_to_rssi(MT_PRXV_RCPI2_SHIFT, v1);
		chain[3] = rcpi_to_rssi(MT_PRXV_RCPI3_SHIFT, v1);

		signal = -128;
		for (i = 0; i < sc->sc_capa.num_streams; i++) {
			if (!(sc->sc_capa.antenna_mask & (1U << i)))
				continue;	
			if (chain[i] >= 0)
				continue;
			signal = MAX(signal, chain[i]);
		}
		rxi->rxi_rssi = signal;
		}

#if 0
	if (rxd1 & MT_RXD1_NORMAL_GROUP_4) {
		uint32_t v0 = le32toh(rxd[0]);
		uint32_t v2 = le32toh(rxd[2]);

		fc = htole16(FIELD_GET(MT_RXD6_FRAME_CONTROL, v0));
		seq_ctrl = FIELD_GET(MT_RXD8_SEQ_CTRL, v2);
		qos_ctl = FIELD_GET(MT_RXD8_QOS_CTL, v2);

		rxd += 4;
	}

	if (rxd1 & MT_RXD1_NORMAL_GROUP_1) {
		u8 *data = (u8 *)rxd;

		if (status->flag & RX_FLAG_DECRYPTED) {
			switch (FIELD_GET(MT_RXD1_NORMAL_SEC_MODE, rxd1)) {
			case MT_CIPHER_AES_CCMP:
			case MT_CIPHER_CCMP_CCX:
			case MT_CIPHER_CCMP_256:
				insert_ccmp_hdr =
					(rxd2 & MT_RXD2_NORMAL_FRAG);
				/* FALLTHROUGH */
			case MT_CIPHER_TKIP:
			case MT_CIPHER_TKIP_NO_MIC:
			case MT_CIPHER_GCMP:
			case MT_CIPHER_GCMP_256:
				status->iv[0] = data[5];
				status->iv[1] = data[4];
				status->iv[2] = data[3];
				status->iv[3] = data[2];
				status->iv[4] = data[1];
				status->iv[5] = data[0];
				break;
			default:
				break;
			}
		}
		rxd += 4;
	}

	if (rxd1 & MT_RXD1_NORMAL_GROUP_2) {
		status->timestamp = le32_to_cpu(rxd[0]);
		status->flag |= RX_FLAG_MACTIME_START;

		if (!(rxd2 & MT_RXD2_NORMAL_NON_AMPDU)) {
			status->flag |= RX_FLAG_AMPDU_DETAILS;

			/* all subframes of an A-MPDU have the same timestamp */
			if (phy->rx_ampdu_ts != status->timestamp) {
				if (!++phy->ampdu_ref)
					phy->ampdu_ref++;
			}
			phy->rx_ampdu_ts = status->timestamp;

			status->ampdu_ref = phy->ampdu_ref;
		}

		rxd += 2;
	}

	/* RXD Group 3 - P-RXV */
	if (rxd1 & MT_RXD1_NORMAL_GROUP_3) {
		u8 stbc, gi;
		u32 v0, v1;
		bool cck;

		rxv = rxd;
		rxd += 2;

		v0 = le32_to_cpu(rxv[0]);
		v1 = le32_to_cpu(rxv[1]);

		if (v0 & MT_PRXV_HT_AD_CODE)
			status->enc_flags |= RX_ENC_FLAG_LDPC;

		status->chains = mphy->antenna_mask;
		status->chain_signal[0] = to_rssi(MT_PRXV_RCPI0, v1);
		status->chain_signal[1] = to_rssi(MT_PRXV_RCPI1, v1);
		status->chain_signal[2] = to_rssi(MT_PRXV_RCPI2, v1);
		status->chain_signal[3] = to_rssi(MT_PRXV_RCPI3, v1);
		status->signal = -128;
		for (i = 0; i < hweight8(mphy->antenna_mask); i++) {
			if (!(status->chains & BIT(i)) ||
			    status->chain_signal[i] >= 0)
				continue;

			status->signal = max(status->signal,
					     status->chain_signal[i]);
		}

		stbc = FIELD_GET(MT_PRXV_STBC, v0);
		gi = FIELD_GET(MT_PRXV_SGI, v0);
		cck = false;

		idx = i = FIELD_GET(MT_PRXV_TX_RATE, v0);
		mode = FIELD_GET(MT_PRXV_TX_MODE, v0);

		switch (mode) {
		case MT_PHY_TYPE_CCK:
			cck = true;
			fallthrough;
		case MT_PHY_TYPE_OFDM:
			i = mt76_get_rate(&dev->mt76, sband, i, cck);
			break;
		case MT_PHY_TYPE_HT_GF:
		case MT_PHY_TYPE_HT:
			status->encoding = RX_ENC_HT;
			if (i > 31)
				return -EINVAL;
			break;
		case MT_PHY_TYPE_VHT:
			status->nss =
				FIELD_GET(MT_PRXV_NSTS, v0) + 1;
			status->encoding = RX_ENC_VHT;
			if (i > 9)
				return -EINVAL;
			break;
		case MT_PHY_TYPE_HE_MU:
		case MT_PHY_TYPE_HE_SU:
		case MT_PHY_TYPE_HE_EXT_SU:
		case MT_PHY_TYPE_HE_TB:
			status->nss =
				FIELD_GET(MT_PRXV_NSTS, v0) + 1;
			status->encoding = RX_ENC_HE;
			i &= GENMASK(3, 0);

			if (gi <= NL80211_RATE_INFO_HE_GI_3_2)
				status->he_gi = gi;

			status->he_dcm = !!(idx & MT_PRXV_TX_DCM);
			break;
		default:
			return -EINVAL;
		}

		status->rate_idx = i;

		switch (FIELD_GET(MT_PRXV_FRAME_MODE, v0)) {
		case IEEE80211_STA_RX_BW_20:
			break;
		case IEEE80211_STA_RX_BW_40:
			if (mode & MT_PHY_TYPE_HE_EXT_SU &&
			    (idx & MT_PRXV_TX_ER_SU_106T)) {
				status->bw = RATE_INFO_BW_HE_RU;
				status->he_ru =
					NL80211_RATE_INFO_HE_RU_ALLOC_106;
			} else {
				status->bw = RATE_INFO_BW_40;
			}
			break;
		case IEEE80211_STA_RX_BW_80:
			status->bw = RATE_INFO_BW_80;
			break;
		case IEEE80211_STA_RX_BW_160:
			status->bw = RATE_INFO_BW_160;
			break;
		default:
			return -EINVAL;
		}

		status->enc_flags |= RX_ENC_FLAG_STBC_MASK * stbc;
		if (mode < MT_PHY_TYPE_HE_SU && gi)
			status->enc_flags |= RX_ENC_FLAG_SHORT_GI;

		if (rxd1 & MT_RXD1_NORMAL_GROUP_5) {
			rxd += 18;
		}
	}

	amsdu_info = FIELD_GET(MT_RXD4_NORMAL_PAYLOAD_FORMAT, rxd4);
	status->amsdu = !!amsdu_info;
	if (status->amsdu) {
		status->first_amsdu = amsdu_info == MT_RXD4_FIRST_AMSDU_FRAME;
		status->last_amsdu = amsdu_info == MT_RXD4_LAST_AMSDU_FRAME;
	}
#endif

	hdr_gap = num_rxd * sizeof(uint32_t) + 2 * remove_pad;
	if (mbuf_len(m) < hdr_gap + sizeof(struct ieee80211_frame_min)) {
		++sc->sc_rx_drops.shortFrame;
		if (sc->sc_rx_fill_fail < 64) {
			MWX_DEV_LOG(sc,
			    "rx drop reason=short-80211 len=%zu hdr_gap=%u rxd=%08x/%08x/%08x/%08x/%08x\n",
			    mbuf_len(m), hdr_gap, rxd0, rxd1, rxd2, rxd3,
			    rxd4);
		}
		return -1;
	}
	m_adj(m, hdr_gap);
#if 0
	if (status->amsdu) {
		memmove(skb->data + 2, skb->data,
			ieee80211_get_hdrlen_from_skb(skb));
		skb_pull(skb, 2);
	}

	struct ieee80211_hdr *hdr;

	if (insert_ccmp_hdr) {
		u8 key_id = FIELD_GET(MT_RXD1_NORMAL_KEY_ID, rxd1);

		mt76_insert_ccmp_hdr(skb, key_id);
	}

	hdr = mt76_skb_get_hdr(skb);
	fc = hdr->frame_control;
	if (ieee80211_is_data_qos(fc)) {
		seq_ctrl = le16_to_cpu(hdr->seq_ctrl);
		qos_ctl = *ieee80211_get_qos_ctl(hdr);
	}

	if (!status->wcid || !ieee80211_is_data_qos(fc))
		return 0;

	status->aggr = unicast && !ieee80211_is_qos_nullfunc(fc);
	status->seqno = IEEE80211_SEQ_TO_SN(seq_ctrl);
	status->qos_ctl = qos_ctl;
#endif
	rxi->rxi_chan = chfnum;

	if (rxi->rxi_flags & IEEE80211_RXI_HWDEC) {
		/* Unicast management RX must use the current AP's pairwise slot.
		 * Group-addressed management RX is authenticated in software. */
		if (mbuf_len(m) < sizeof(struct ieee80211_frame))
			return -EINVAL;
		struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
		const bool mgmt = (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_MGT;
		if (ic->ic_bss && (ic->ic_bss->ni_flags & IEEE80211_NODE_MFP) &&
		    IEEE80211_ADDR_EQ(wh->i_addr2, ic->ic_bss->ni_bssid)) {
			/* Report each descriptor shape only once per association. No
			 * key material, sequence numbers or packet bytes are logged. */
			const bool havePn = rxi->rxi_flags & IEEE80211_RXI_PN_VALID;
			const unsigned seen = 1u << (4 * mgmt + 2 * !!unicast + havePn);
			if (!(sc->sc_pmf_rx_seen & seen)) {
				sc->sc_pmf_rx_seen |= seen;
				MWX_DEV_LOG(sc, "PMF RX mgmt=%u unicast=%u sec=%u group1=%u pn_valid=%u\n",
				    mgmt, !!unicast,
				    (rxd1 & MT_RXD1_NORMAL_SEC_MODE_MASK) >> MT_RXD1_NORMAL_SEC_MODE_SHIFT,
				    !!(rxd1 & MT_RXD1_NORMAL_GROUP_1), havePn);
			}
		}
		if (mgmt &&
		    (!unicast || !ic->ic_bss || idx != ((struct mwx_node *)ic->ic_bss)->wcid ||
		    !(rxi->rxi_flags & IEEE80211_RXI_PN_VALID)))
			return -EINVAL;
		wh->i_fc[1] &= ~IEEE80211_FC1_PROTECTED;
	}

	/* RXD group 2 records the MAC receive time. Compare it with host
	 * delivery order during a join, without logging any frame contents. */
	if (ic->ic_state == IEEE80211_S_ASSOC && ic->ic_bss &&
	    mbuf_len(m) >= sizeof(struct ieee80211_frame)) {
		const auto *wh = mtod(m, const struct ieee80211_frame *);
		const auto type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
		const auto subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;
		if (IEEE80211_ADDR_EQ(wh->i_addr1, ic->ic_myaddr) &&
		    IEEE80211_ADDR_EQ(wh->i_addr2, ic->ic_bss->ni_bssid) &&
		    ((type == IEEE80211_FC0_TYPE_MGT && subtype == IEEE80211_FC0_SUBTYPE_ASSOC_RESP) ||
		     (type == IEEE80211_FC0_TYPE_DATA && mwx_is_eapol(m, ieee80211_get_hdrlen(wh)))))
			MWX_DEV_LOG(sc, "join RX %s group2=%u timestamp=%u packet_type=%u\n",
			    type == IEEE80211_FC0_TYPE_MGT ? "assoc" : "EAPOL",
			    !!(rxd1 & MT_RXD1_NORMAL_GROUP_2), rxi->rxi_tstamp, MT_RXD0_PKT_TYPE_GET(rxd0));
	}

	/* Hardware delivers one A-MSDU subframe at a time. Its length excludes optional padding after the header. */
	if ((rxd4 & MT_RXD4_NORMAL_PAYLOAD_FORMAT) != 0) {
		struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
		uint8_t *d = mtod(m, uint8_t *);
		size_t plen = mbuf_len(m);
		u_int hdrlen = ieee80211_get_hdrlen(wh);
		u_int off, sublen;
		int fmt = rxd4 & MT_RXD4_NORMAL_PAYLOAD_FORMAT;

		if (!ieee80211_has_qos(wh)) {
			++sc->sc_rx_drops.amsduNoQos;
			return -1;
		}
		if (plen < hdrlen + 14) {
			++sc->sc_rx_drops.amsduShort;
#if defined(MTK_AWDL_HAL)
			mwx_awdl_amsdu_drop_matching(sc, d, plen);
#endif
			return -1;
		}
		const int detected = mwx_split_msdu_offset(d + hdrlen, plen - hdrlen, wh->i_addr1);
		if (detected < 0) {
			++sc->sc_rx_drops.amsduSublen;
#if defined(MTK_AWDL_HAL)
			mwx_awdl_amsdu_drop_matching(sc, d, plen);
#endif
			return -1;
		}
		off = detected;
		if (off) {
			memmove(d + off, d, hdrlen);
			m_adj(m, off);
			d = mtod(m, uint8_t *);
			wh = (struct ieee80211_frame *)d;
			plen = mbuf_len(m);
		}
		sublen = ((u_int)d[hdrlen + 12] << 8) | d[hdrlen + 13];
		if (hdrlen + 14 + sublen > plen) {
			++sc->sc_rx_drops.amsduSublen;
#if defined(MTK_AWDL_HAL)
			mwx_awdl_amsdu_drop_matching(sc, d, plen);
#endif
			return -1;
		}
		/*
		 * An A-MSDU subframe body is LLC/SNAP encapsulated and carries one
		 * full MSDU, so its length is 8 (SNAP header) to 2304 (802.11 MSDU
		 * maximum) bytes and the payload starts with 0xaa 0xaa 0x03. A
		 * subframe that fails either test means the pad-byte detection
		 * above picked the wrong offset and the length field belongs to
		 * some other byte position: trimming to it hands net80211 a
		 * corrupt frame, so drop the subframe instead (counted as a fill
		 * drop). Keep the bounds test first, otherwise the header probe
		 * reads past a one-byte subframe.
		 */
		if (sublen < 8 || sublen > 2304 ||
		    d[hdrlen + 14] != 0xaa || d[hdrlen + 15] != 0xaa ||
		    d[hdrlen + 16] != 0x03) {
			++sc->sc_rx_drops.amsduSublen;
#if defined(MTK_AWDL_HAL)
			mwx_awdl_amsdu_drop_matching(sc, d, plen);
#endif
			return -1;
		}
		if (plen > hdrlen + 14 + sublen)
			m_adj(m, -(int)(plen - (hdrlen + 14 + sublen)));
		{
			u_int qoff = hdrlen - 2;
			if ((wh->i_fc[1] & IEEE80211_FC1_ORDER) && hdrlen >= 30)
				qoff -= 4;
			d[qoff] |= (IEEE80211_QOS_AMSDU & 0xff);
		}
		rxi->rxi_flags |= (uint32_t)fmt << MWX_RXI_AMSDU_SHIFT;
	}

	return 0;
}

uint32_t
mt7921_mac_tx_rate_val(struct mwx_softc *sc)
{
	int rateidx = 0, offset = 4;
	uint32_t rate, mode;

	/* XXX TODO basic_rates
	rateidx = ffs(vif->bss_conf.basic_rates) - 1;
	*/

	if (sc->sc_ic.ic_bss && sc->sc_ic.ic_bss->ni_chan &&
	    sc->sc_ic.ic_bss->ni_chan != IEEE80211_CHAN_ANYC &&
	    IEEE80211_IS_CHAN_2GHZ(sc->sc_ic.ic_bss->ni_chan))
		offset = 0;
#if defined(MTK_AWDL_HAL)
	if (sc->sc_offchan.phase == Phase::Away)
		offset = sc->sc_offchan.away <= 14 ? 0 : 4;
#endif
	/* pick the lowest rate for hidden nodes */
	if (rateidx < 0)
		rateidx = 0;

	rateidx += offset;

	if (rateidx >= nitems(mt76_rates))
		rateidx = offset;

	rate =  mt76_rates[rateidx].hw_value;
	mode = (rate >> 8) << MT_TX_RATE_MODE_SHIFT;
	rate &= 0xff;

	return (rate & MT_TX_RATE_IDX_MASK) | (mode & MT_TX_RATE_MODE_MASK);
}

/* Is this 802.11 data frame an EAPOL frame (LLC/SNAP, ethertype 0x888e)? (luzility 110c92c) */
static int
mwx_is_eapol(struct mbuf *m, u_int hdrlen)
{
	static const uint8_t eapol_llc[8] = {
		0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e
	};
	uint8_t llc[sizeof(eapol_llc)];

	if (mbuf_pkthdr_len(m) < hdrlen + sizeof(llc))
		return 0;
	if (mbuf_copydata(m, hdrlen, sizeof(llc), llc) != 0)
		return 0;
	return memcmp(llc, eapol_llc, sizeof(llc)) == 0;
}

static inline bool
mwx_is_null_data(const struct ieee80211_frame *wh)
{
	const uint8_t fc_type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
	const uint8_t fc_subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;

	return fc_type == IEEE80211_FC0_TYPE_DATA &&
	    (fc_subtype == IEEE80211_FC0_SUBTYPE_NODATA ||
	     fc_subtype == (IEEE80211_FC0_SUBTYPE_QOS | IEEE80211_FC0_SUBTYPE_NODATA));
}

void
mt7921_mac_write_txwi_80211(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_node *ni, struct mt76_txwi *txp)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_frame *wh;
	uint32_t val;
	uint8_t fc_type, type, subtype, tid = 0;
	u_int hdrlen;
	int multicast;


	wh = mtod(m, struct ieee80211_frame *);
	/*
	 * fc_type keeps net80211's in-place encoding for comparisons with IEEE80211_FC0_TYPE_*; type/subtype are
	 * shifted for the TXD fields. Comparing the shifted value with IEEE80211_FC0_TYPE_DATA (0x08) took every
	 * data frame for management: fixed basic rate (1 Mbit/s CCK on 2.4 GHz, 6 Mbit/s OFDM on 5 GHz) and
	 * BA_DISABLE on all TX (WIFI-7: upload 0.9 / 5.1 Mbit/s). Same fix as luzility/SimpleMtkWlan 110c92c.
	 */
	fc_type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
	type = fc_type >> IEEE80211_FC0_TYPE_SHIFT;
	subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;
	subtype >>= IEEE80211_FC0_SUBTYPE_SHIFT;
	multicast = IEEE80211_IS_MULTICAST(wh->i_addr1);
	const bool is_null = mwx_is_null_data(wh);

	if (fc_type == IEEE80211_FC0_TYPE_CTL)
		hdrlen = sizeof(struct ieee80211_frame_min);
	else
		hdrlen = ieee80211_get_hdrlen(wh);

	/* Put QoS frames on the data queue which maps to their TID. */
	if (ieee80211_has_qos(wh)) {
		uint16_t qos = ieee80211_get_qos(wh);

		tid = qos & IEEE80211_QOS_TID;
	}

	/* A-MSDU enablement for TIDs whose agreement allows it. Whether a
	 * frame may be aggregated is decided by the firmware from the WTBL
	 * BA record; writing MT_TXD3_BA_DISABLE here suppressed every
	 * aggregation attempt while the ADDBA handshake was still running
	 * (and, on open networks, forever). */
	if (type == (IEEE80211_FC0_TYPE_DATA >> IEEE80211_FC0_TYPE_SHIFT) &&
	    !multicast && !is_null) {
		struct ieee80211_tx_ba *ba = ieee80211_has_qos(wh) && tid < 8 ?
		    &ni->ni_tx_ba[tid] : NULL;

		if (ba != NULL && ba->ba_state == IEEE80211_BA_AGREED &&
		    sc->sc_tx_amsdu &&
		    (ba->ba_params & IEEE80211_ADDBA_AMSDU))
			txp->txwi[7] |= htole32(MT_TXD7_HW_AMSDU);
	}

#ifdef NOTYET
	if (ieee80211_is_action(fc) &&
	    mgmt->u.action.category == WLAN_CATEGORY_BACK &&
	    mgmt->u.action.u.addba_req.action_code == WLAN_ACTION_ADDBA_REQ) {
		u16 capab = le16_to_cpu(mgmt->u.action.u.addba_req.capab);

		txp->txwi[5] |= htole32(MT_TXD5_ADD_BA);
		tid = (capab >> 2) & IEEE80211_QOS_CTL_TID_MASK;
	} else if (ieee80211_is_back_req(hdr->frame_control)) {
		struct ieee80211_bar *bar = (struct ieee80211_bar *)hdr;
		u16 control = le16_to_cpu(bar->control);

		tid = FIELD_GET(IEEE80211_BAR_CTRL_TID_INFO_MASK, control);
	}
#endif

	/* Let the firmware know about our ADDBA requests (as Linux does). */
	if (type == (IEEE80211_FC0_TYPE_MGT >> IEEE80211_FC0_TYPE_SHIFT) &&
	    subtype == (IEEE80211_FC0_SUBTYPE_ACTION >>
	    IEEE80211_FC0_SUBTYPE_SHIFT) &&
	    mbuf_len(m) >= hdrlen + 5) {
		uint8_t *act = mtod(m, uint8_t *) + hdrlen;
		if (act[0] == IEEE80211_CATEG_BA &&
		    act[1] == IEEE80211_ACTION_ADDBA_REQ) {
			uint16_t capab = act[3] | (act[4] << 8);
			txp->txwi[5] |= htole32(MT_TXD5_ADD_BA);
			tid = (capab >> 2) & 0xf;
		}
	}

	val = MT_HDR_FORMAT_802_11 | MT_TXD1_HDR_INFO(hdrlen / 2) |
	    MT_TXD1_TID(tid);
	txp->txwi[1] |= htole32(val);

	val = MT_TXD2_FRAME_TYPE(type) | MT_TXD2_SUB_TYPE(subtype);
	if (multicast)
		val |= MT_TXD2_MULTICAST;

#ifdef NOTYET
	if (key && multicast && ieee80211_is_robust_mgmt_frame(skb) &&
	    key->cipher == WLAN_CIPHER_SUITE_AES_CMAC) {
		val |= MT_TXD2_BIP;
		txp->txwi[3] &= ~htole32(MT_TXD3_PROTECT_FRAME);
	}
#endif

	/* Like mt76 with IEEE80211_TX_CTL_USE_MINRATE, keep EAPOL and Null PM frames at the basic rate. */
	if (multicast || fc_type != IEEE80211_FC0_TYPE_DATA ||
	    is_null || mwx_is_eapol(m, hdrlen)) {
		/* Fixed rata is available just for 802.11 txd */
		uint32_t rate, val6;

		val |= MT_TXD2_FIX_RATE;
		/* hardware won't add HTC for mgmt/ctrl frame */
		val |= htole32(MT_TXD2_HTC_VLD);

		rate = mt7921_mac_tx_rate_val(sc);

		val6 = MT_TXD6_FIXED_BW;
		val6 |= (rate << MT_TXD6_TX_RATE_SHIFT) & MT_TXD6_TX_RATE_MASK;
		txp->txwi[6] |= htole32(val6);
		txp->txwi[3] |= htole32(MT_TXD3_BA_DISABLE);
	}

	txp->txwi[2] |= htole32(val);

	if (is_null) {
		txp->txwi[3] |= htole32(MT_TXD3_SW_POWER_MGMT);
	}

#ifdef NOTYET
	if (ieee80211_is_beacon(fc)) {
		txp->txwi[3] &= ~htole32(MT_TXD3_SW_POWER_MGMT);
		txp->txwi[3] |= htole32(MT_TXD3_REM_TX_COUNT);
	}

	if (info->flags & IEEE80211_TX_CTL_INJECTED) {
		u16 seqno = le16_to_cpu(hdr->seq_ctrl);

		if (ieee80211_is_back_req(hdr->frame_control)) {
			struct ieee80211_bar *bar;

			bar = (struct ieee80211_bar *)skb->data;
			seqno = le16_to_cpu(bar->start_seq_num);
		}

		val = MT_TXD3_SN_VALID |
			FIELD_PREP(MT_TXD3_SEQ, IEEE80211_SEQ_TO_SN(seqno));
		txp->txwi[3] |= htole32(val);
		txp->txwi[7] &= ~htole32(MT_TXD7_HW_AMSDU);
	}
#endif

	val = MT_TXD7_TYPE(type) | MT_TXD7_SUB_TYPE(subtype);
	txp->txwi[7] |= htole32(val);

#if NBPFILTER > 0
	if (__predict_false(sc->sc_drvbpf != NULL)) {
		struct mwx_tx_radiotap_header *tap = &sc->sc_txtap;
		uint16_t chan_flags;

		tap->wt_flags = 0;
		tap->wt_chan_freq = htole16(ni->ni_chan->ic_freq);
		chan_flags = ni->ni_chan->ic_flags;
		if (ic->ic_curmode != IEEE80211_MODE_11N &&
			ic->ic_curmode != IEEE80211_MODE_11AC) {
			chan_flags &= ~IEEE80211_CHAN_HT;
			chan_flags &= ~IEEE80211_CHAN_40MHZ;
		}
		if (ic->ic_curmode != IEEE80211_MODE_11AC)
			chan_flags &= ~IEEE80211_CHAN_VHT;
		tap->wt_chan_flags = htole16(chan_flags);
#ifdef NOTYET
		if ((ni->ni_flags & IEEE80211_NODE_HT) &&
		    !IEEE80211_IS_MULTICAST(wh->i_addr1) &&
		    type == IEEE80211_FC0_TYPE_DATA &&
		    rinfo->ht_plcp != MWX_RATE_HT_SISO_MCS_INV_PLCP) {
			tap->wt_rate = (0x80 | rinfo->ht_plcp);
		} else
			tap->wt_rate = rinfo->rate;
#endif
		tap->wt_rate = 2;
		if ((ic->ic_flags & IEEE80211_F_WEPON) &&
		    (wh->i_fc[1] & IEEE80211_FC1_PROTECTED))
			tap->wt_flags |= IEEE80211_RADIOTAP_F_WEP;

		bpf_mtap_hdr(sc->sc_drvbpf, tap, sc->sc_txtap_len,
		    m, BPF_DIRECTION_OUT);
	}
#endif

}

static inline uint8_t
mt7921_lmac_mapping(uint8_t ac)
{
	/* LMAC uses the reverse order of mac80211 AC indexes */
	return 3 - ac;
}

void
mt7921_mac_write_txwi(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_node *ni, struct mt76_txwi *txp)
{
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct ieee80211_frame *wh;
	uint32_t val, p_fmt, omac_idx;
	uint8_t q_idx, wmm_idx, band_idx;
	uint8_t phy_idx = 0;
	/*
	 * No per-frame TX status: TXWIs are released by the TX free event,
	 * and a TXS event for every frame only loaded the RX ring (Linux
	 * asks for status only when mac80211 needs it).
	 */
	int pid = MT_PACKET_ID_NO_SKB;
	enum mt76_txq_id qid = MT_TXQ_BE;
	/* mac80211 AC index (VO=0, VI=1, BE=2, BK=3) of the hardware queue */
	uint8_t ac = 0;

	wh = mtod(m, struct ieee80211_frame *);
	/*
	 * Data goes to the queue of its access category; management, control,
	 * and Null Data (PM=1/0) frames stay on VO, like mac80211, so power-save
	 * transitions do not queue behind bulk BE traffic or lose EDCA contention
	 * on busy 2.4 GHz channels.
	 */
	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
	    !mwx_is_null_data(wh)) {
		static const uint8_t tid_to_ac[8] = { 2, 3, 3, 2, 1, 1, 0, 0 };

		ac = ieee80211_has_qos(wh) ?
		    tid_to_ac[ieee80211_get_qos(wh) & IEEE80211_QOS_TID & 7] : 2;
	}
	omac_idx = sc->sc_vif.omac_idx << MT_TXD1_OWN_MAC_SHIFT;
	wmm_idx = sc->sc_vif.wmm_idx;
	band_idx = sc->sc_vif.band_idx;

	if (qid >= MT_TXQ_PSD) {
		p_fmt = MT_TX_TYPE_CT;
		q_idx = MT_LMAC_ALTX0;
	} else {
		p_fmt = MT_TX_TYPE_CT;
		q_idx = wmm_idx * MWX_MAX_WMM_SETS + mt7921_lmac_mapping(ac);

#ifdef NOTYET
		/* counting non-offloading skbs */
		wcid->stats.tx_bytes += skb->len;
		wcid->stats.tx_packets++;
#endif
	}

	val = ((mbuf_pkthdr_len(m) + MT_TXD_SIZE) & MT_TXD0_TX_BYTES_MASK) |
		p_fmt | MT_TXD0_Q_IDX(q_idx);
	txp->txwi[0] = htole32(val);

	val = MT_TXD1_LONG_FORMAT | (mn->wcid & MT_TXD1_WLAN_IDX_MASK) |
	    (omac_idx & MT_TXD1_OWN_MAC_MASK);
	if (phy_idx || band_idx)
		val |= MT_TXD1_TGID;
	txp->txwi[1] = htole32(val);
	txp->txwi[2] = 0;

	val = 15 << MT_TXD3_REM_TX_COUNT_SHIFT;
	if (wh->i_fc[1] & IEEE80211_FC1_PROTECTED)
		val |= MT_TXD3_PROTECT_FRAME;
#ifdef NOTYET
	if (info->flags & IEEE80211_TX_CTL_NO_ACK)
		val |= MT_TXD3_NO_ACK;
#endif
	txp->txwi[3] = htole32(val);
	txp->txwi[4] = 0;

	val = pid & MT_TXD5_PID;
	if (pid >= MT_PACKET_ID_FIRST)
		val |= MT_TXD5_TX_STATUS_HOST;
	txp->txwi[5] = htole32(val);
	txp->txwi[6] = 0;
	txp->txwi[7] = /* XXX wcid->amsdu ? htole32(MT_TXD7_HW_AMSDU) : */ 0;

#ifdef NOTYET
	if (is_8023)
		mt76_connac2_mac_write_txwi_8023(txp, m, wcid);
	else
#endif
		mt7921_mac_write_txwi_80211(sc, m, ni, txp);
}

void
mwx_mac_tx_free(struct mwx_softc *sc, struct mbuf *m)
{
	struct mwx_txwi *mt;
	uint32_t *txfree;
	uint32_t txval;
	int count, i;
#if defined(MTK_AWDL_HAL)
	bool awdlDataReleased = false;
#endif

	mwx_dma_tx_cleanup(sc, &sc->sc_txq);

	/* Both the event header and each PAIR/MSDU word must be present. */
	if (mbuf_pkthdr_len(m) < 2 * sizeof(txval))
		goto out;

	if ((m = m_pullup(m, mbuf_pkthdr_len(m))) == NULL)
		return;

	txfree = mtod(m, uint32_t *);
	txval = le32toh(txfree[0]);
	m_adj(m, 2 * sizeof(txval));

	count = MT_TX_FREE0_MSDU_CNT_GET(txval);

	if (count * sizeof(txval) > mbuf_len(m))
		goto out;

	txfree = mtod(m, uint32_t *);
	for (i = 0; i < count; i++) {
		uint16_t msdu;

		/* PAIR words extend count, but never the received payload. */
		if ((size_t)i >= mbuf_len(m) / sizeof(*txfree))
			break;
		txval = le32toh(txfree[i]);
		if (txval & MT_TX_FREE_PAIR) {
			count++;
			continue;
		}

		msdu = MT_TX_FREE_MSDU_ID_GET(txval);
		if (msdu >= sc->sc_txwi.mt_count)
			continue;
		mt = &sc->sc_txwi.mt_data[msdu];
		if (mt->mt_busy == 0)
			continue;
#if defined(MTK_AWDL_HAL)
		if (sc->sc_offchan.phase == Phase::Entering && msdu == sc->sc_offchan_pm_index) {
			sc->sc_offchan_ack = !(txval & MT_TX_FREE_STATUS_MASK);
			sc->sc_offchan_pm_done = true;
			sc->sc_offchan_pm_index = 0;
			wakeup(&sc->sc_offchan);
		}
		if (mt->mt_awdl == MwxAwdlTx::UnicastMI) {
			auto &counts = sc->sc_awdl_completions;
			if (mt->mt_awdl_epoch == counts.umiIssued) {
				counts.umiDone = mt->mt_awdl_epoch;
				counts.umiStatus = (txval & MT_TX_FREE_STATUS_MASK) >> 13;
			}
		} else if (mt->mt_awdl == MwxAwdlTx::LlwAction) {
			auto &stats = sc->sc_awdl_completions.llwBa;
			if (txval & MT_TX_FREE_STATUS_MASK) ++stats.actionFail;
			else ++stats.actionOK;
		} else if (mt->mt_awdl == MwxAwdlTx::BaRequest) {
			auto &counts = sc->sc_awdl_completions;
			const auto status = (txval & MT_TX_FREE_STATUS_MASK) >> 13;
			counts.peerBaReqAcked += (status == 0);
			counts.peerBaReqFailed += (status != 0);
		} else if (mt->mt_awdl == MwxAwdlTx::BaAction) {
			auto &counts = sc->sc_awdl_completions;
			const auto status = (txval & MT_TX_FREE_STATUS_MASK) >> 13;
			counts.peerBaRxRespAcked += (status == 0);
			counts.peerBaRxRespFailed += (status != 0);
		} else if (mt->mt_awdl != MwxAwdlTx::None) {
			auto &counts = sc->sc_awdl_completions;
			const auto status = (txval & MT_TX_FREE_STATUS_MASK) >> 13;
			const bool verified = mt->mt_awdl == MwxAwdlTx::VerifiedService;
			const bool service = verified || mt->mt_awdl == MwxAwdlTx::Service;
			if (mt->mt_awdl_away && mt->mt_awdl == MwxAwdlTx::Data) {
				sc->sc_offchan.dataAck += (status == 0);
				sc->sc_offchan.dataFailed += (status != 0);
			}
			if (mt->mt_awdl_away && !status)
				++sc->sc_offchan.tx;
			counts.lastStatus = status;
			if (mt->mt_awdl == MwxAwdlTx::Data || mt->mt_awdl == MwxAwdlTx::GroupData) {
				awdlDataReleased = true;
				counts.dataSent += (status == 0);
				counts.dataFailed += (status != 0);
				if (mt->mt_awdl == MwxAwdlTx::Data) {
					if (mt->mt_awdl_aggregate) {
						counts.peerAggTxSent += status == 0;
						counts.peerAggTxFailed += status != 0;
						counts.peerAggLastStatus = status;
						if (status == 0) {
							counts.peerAggTxAway += (mt->mt_awdl_away != 0);
							counts.peerAggTxHome += (mt->mt_awdl_away == 0);
						}
					} else if (mt->mt_awdl_peer) {
						counts.peerNonAggTxSent += status == 0;
						counts.peerNonAggTxFailed += status != 0;
					}
					counts.unicastReportedSent += (status == 0);
					if (!status && mt->mt_awdl_epoch == sc->sc_awdl_channel_epoch &&
					    mt->mt_mbuf && mbuf_len(mt->mt_mbuf) >= 10) {
						const auto *destination = mtod(mt->mt_mbuf, const uint8_t *) + 4;
						const auto now = mwx_now_us();
						counts.unicastAcks.note(destination, now);
						auto &visit = sc->sc_offchan;
						const bool validAway = mt->mt_awdl_away && mt->mt_awdl_visit &&
						    mt->mt_awdl_visit == visit.managementVisit &&
						    (!visit.hasOwner || visit.matchesOwner(destination));
						if (validAway) {
							visit.noteAwayData(mt->mt_awdl_away, destination, now);
							memcpy(counts.awayAck.address, destination, 6);
							counts.awayAck.channel = mt->mt_awdl_away;
							counts.awayAck.timeUS = now;
						} else if (!mt->mt_awdl_away && visit.enabled && visit.phase == Phase::Home &&
						           (!visit.hasOwner || visit.matchesOwner(destination))) {
							visit.noteHomeActivity(now);
						}
						auto &peer = sc->sc_awdl_peer;
						if (mt->mt_awdl_peer && peer.active && !memcmp(destination, peer.mac, 6) &&
						    (!mt->mt_awdl_away || validAway)) {
							peer.lastDataAckUS = now;
							if (mt->mt_awdl_away)
								peer.awayAck = {mt->mt_awdl_away, now};
							else
								peer.homeAck = {sc->sc_awdl_tx_channel, now};
						}
					}
					counts.unicastReportedFailed += (status != 0);
					if (status != 0)
						counts.unicastLastFailStatus = status;
					const bool dedicatedPeer = mt->mt_awdl_peer && sc->sc_awdl_peer.active;
					const bool onHomeTx = !mt->mt_awdl_away;
					const uint8_t txChan = onHomeTx ? sc->sc_awdl_tx_channel : mt->mt_awdl_away;
					const bool activePeerChan = dedicatedPeer &&
					    (onHomeTx || (sc->sc_awdl_peer.channel == txChan &&
					                  sc->sc_offchan.normalSwitch && mt->mt_awdl_away >= 36));
					const bool widePeer = activePeerChan &&
					    counts.peerBw == 80 && sc->sc_capa.num_streams >= 2;
					const bool awayBoundaryFail = mt->mt_awdl_away && status != 0 &&
					    (sc->sc_offchan.phase != Phase::Away || sc->sc_offchan.away != mt->mt_awdl_away ||
					     sc->sc_offchan.cancelled || mwx_now_us() >= sc->sc_offchan.txUntil());
					const bool llwData = mt->mt_mbuf && MtkAwdl::isLLWData(
					    mtod(mt->mt_mbuf, const uint8_t *), mbuf_len(mt->mt_mbuf));
					if (llwData) {
						if (status) ++counts.llwFailed;
						else ++counts.llwSent;
					} else if (!awayBoundaryFail) {
						mwx_awdl_rate_feedback(sc, status != 0, widePeer,
						    activePeerChan ? sc->sc_awdl_he.fixedMcs : 0,
						    mt->mt_awdl_away && mt->mt_awdl_away < 36);
					}
				}
			} else if (status == 0) {
				if (verified && mt->mt_awdl_epoch == sc->sc_awdl_channel_epoch) {
					++counts.verifiedServiceSent;
					uint64_t elapsedNS = 0;
					absolutetime_to_nanoseconds(mach_absolute_time() - mt->mt_awdl_queue_time, &elapsedNS);
					const uint64_t elapsedUS = elapsedNS / 1000;
					counts.verifiedCompletionLastUS = elapsedUS > UINT32_MAX ? UINT32_MAX : uint32_t(elapsedUS);
					if (counts.verifiedCompletionLastUS > counts.verifiedCompletionMaxUS)
						counts.verifiedCompletionMaxUS = counts.verifiedCompletionLastUS;
				}
				++counts.sent;
				counts.serviceSent += service;
			} else {
				++counts.failed;
				counts.serviceFailed += service;
#ifdef KERNEL
				if (mt->mt_awdl_away) ++sc->sc_pm_diag.awdlFailAway;
				else ++sc->sc_pm_diag.awdlFailHome;
#endif
			}
		}
#endif
		mwx_txwi_put(sc, mt);
	}

out:
	m_freem(m);
	mwx_tx_kick(sc);
#if defined(MTK_AWDL_HAL)
	if (awdlDataReleased)
		mtkAwdlTxCompleted(sc->sc_awdl_controller);
#endif
}

int
mt7921_set_channel(struct mwx_softc *sc)
{
	int rv;

	/* stop queues, block other configs (MT76_RESET) */
	// XXX NOTYET mt76_set_channel(sc);

	rv = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_CHANNEL_SWITCH);
	if (rv)
		return rv;
	mt7921_mac_set_timing(sc);
	mt7921_mac_reset_counters(sc);

	/* restart queues */
	return 0;
}

uint8_t
mt7921_get_phy_mode_v2(struct mwx_softc *sc, struct ieee80211_node *ni)
{
	uint8_t mode = 0;

	if (ni == NULL)
		ni = sc->sc_ic.ic_bss;

	if (IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) {
		mode |= PHY_TYPE_BIT_HR_DSSS | PHY_TYPE_BIT_ERP;
		if (ieee80211_node_supports_ht(ni))
			mode |= PHY_TYPE_BIT_HT;
		if (ni->ni_flags & IEEE80211_NODE_HE)
			mode |= PHY_TYPE_BIT_HE;
	} else if (IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) /* || CHAN_6GHZ */) {
		mode |= PHY_TYPE_BIT_OFDM;
		if (ieee80211_node_supports_ht(ni))
			mode |= PHY_TYPE_BIT_HT;
		/* only once VHT is actually negotiated (not just supported) */
		if (ni->ni_flags & IEEE80211_NODE_VHT)
			mode |= PHY_TYPE_BIT_VHT;
		if (ni->ni_flags & IEEE80211_NODE_HE)
			mode |= PHY_TYPE_BIT_HE;
	}
	return mode;
}

struct mbuf *
mwx_alloc_sta_req_tlv(int len)
{
	struct mbuf *m;

	/* Allocate mbuf cluster with enough space */
	m = MCLGETL(NULL, M_DONTWAIT, MCLBYTES);
	if (m == NULL)
		return NULL;

	/* align to have space for the mcu header */
	mbuf_setdata(m, (uint8_t *)mbuf_data(m) + sizeof(struct mwx_mcu_txd) + len, 0);
	mbuf_setlen(m, 0);
	mbuf_pkthdr_setlen(m, 0);

	return m;
}

void *
mwx_append_len(struct mbuf *m, int len)
{
	caddr_t p;
	size_t oldlen;

	KASSERT(m_trailingspace(m) >= len);

	oldlen = mbuf_len(m);
	p = mtod(m, caddr_t) + oldlen;
	mbuf_setlen(m, oldlen + len);
	mbuf_pkthdr_setlen(m, mbuf_len(m));
	memset(p, 0, len);

	return p;
}

/*
 * Reserve len bytes at the end of mbuf m, return to start of that area
 * after initializing the data. It also sets the tag and len hdr.
 */
void *
mwx_append_tlv(struct mbuf *m, uint16_t *tlvnum, int tag, int len)
{
	struct {
		uint16_t	tag;
		uint16_t	len;
	} tlv = {
		.tag = htole16(tag),
		.len = htole16(len),
	};
	caddr_t p;

	p = (caddr_t)mwx_append_len(m, len);
	memcpy(p, &tlv, sizeof(tlv));

	*tlvnum += 1;

	return p;
}

struct mbuf *
mwx_fill_sta_req_hdr(struct mbuf *m, struct mwx_vif *mvif,
    uint8_t muar_idx, uint16_t wcid, uint16_t tlvnum)
{
	struct sta_req_hdr *hdr;

	KASSERT(m_leadingspace(m) >= sizeof(struct sta_req_hdr));
	m = m_prepend(m, sizeof(struct sta_req_hdr), M_DONTWAIT);
	if (m == NULL)
		return NULL;
	hdr = mtod(m, struct sta_req_hdr *);
	memset(hdr, 0, sizeof(struct sta_req_hdr));

	hdr->bss_idx = mvif->idx;
	hdr->wlan_idx_lo = wcid & 0xff;
	hdr->wlan_idx_hi = wcid >> 8;
	hdr->muar_idx = muar_idx;
	hdr->is_tlv_append = 1;
	hdr->tlv_num = htole16(tlvnum);
	return m;
}

void
mt7921_mcu_add_basic_tlv(struct mbuf *m, uint16_t *tlvnum, struct mwx_softc *sc,
    struct ieee80211_node *ni, int add, int isnew)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct sta_rec_basic *basic;

	basic = (struct sta_rec_basic *)mwx_append_tlv(m, tlvnum,
	    STA_REC_BASIC, sizeof(*basic));

	basic->extra_info = htole16(EXTRA_INFO_VER);
	if (add) {
		if (isnew)
			basic->extra_info |= htole16(EXTRA_INFO_NEW);
		basic->conn_state = CONN_STATE_PORT_SECURE;
	} else {
		basic->conn_state = CONN_STATE_DISCONNECT;
	}

	if (ni == NULL) {
		basic->conn_type = htole32(STA_TYPE_BC | NETWORK_INFRA);
		memset(basic->peer_addr, 0xff, sizeof(basic->peer_addr));
		return;
	}

	switch (ic->ic_opmode) {
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_HOSTAP:
		basic->conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
		break;
#endif
	case IEEE80211_M_STA:
		basic->conn_type = htole32(STA_TYPE_AP | NETWORK_INFRA);
		break;
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_IBSS:
	case IEEE80211_M_AHDEMO:
		basic->conn_type = htole32(STA_TYPE_ADHOC | NETWORK_IBSS);
		break;
#endif
	case IEEE80211_M_MONITOR:
		panic("mt7921_mcu_sta_basic_tlv unexpected operation mode");
	}

	basic->aid = htole16(IEEE80211_AID(ni->ni_associd));
	memcpy(basic->peer_addr, ni->ni_macaddr, IEEE80211_ADDR_LEN);
	basic->qos = (ni->ni_flags & IEEE80211_NODE_QOS) != 0;
}

void
mt7921_mcu_add_sta_tlv(struct mbuf *m, uint16_t *tlvnum, struct mwx_softc *sc,
    struct ieee80211_node *ni, int add, int isnew)
{
	//struct ieee80211com *ic = &sc->sc_ic;
	struct sta_rec_ra_info *ra_info;
	struct sta_rec_state *state;
	struct sta_rec_phy *phy;
	uint16_t supp_rates;

#ifdef NOTYET
	/* sta rec ht */
	if (sta->deflink.ht_cap.ht_supported) {
		struct sta_rec_ht *ht;

		ht = mwx_append_tlv(m, tlvnum, STA_REC_HT, sizeof(*ht));
		ht->ht_cap = htole16(sta->deflink.ht_cap.cap);
	}

	/* sta rec vht */
	if (sta->deflink.vht_cap.vht_supported) {
		struct sta_rec_vht *vht;

		vht = mwx_append_tlv(m, tlvnum, STA_REC_VHT,
		    sizeof(*vht));
		vht->vht_cap = htole32(sta->deflink.vht_cap.cap);
		vht->vht_rx_mcs_map = sta->deflink.vht_cap.vht_mcs.rx_mcs_map;
		vht->vht_tx_mcs_map = sta->deflink.vht_cap.vht_mcs.tx_mcs_map;
	}

	/* sta rec uapsd */
	/* from function:
		if (vif->type != NL80211_IFTYPE_AP || !sta->wme)
			return;
	*/
	mt7921_mcu_sta_uapsd(m, tlvnum, vif, ni);
#endif

#ifdef NOTYET
	if (sta->deflink.ht_cap.ht_supported || sta->deflink.he_cap.has_he)
		mt76_connac_mcu_sta_amsdu_tlv(skb, sta, vif);

	/* sta rec he */
	if (sta->deflink.he_cap.has_he) {
		mt76_connac_mcu_sta_he_tlv(skb, sta);
		if (band == NL80211_BAND_6GHZ &&
		    sta_state == MT76_STA_INFO_STATE_ASSOC) {
			struct sta_rec_he_6g_capa *he_6g_capa;

			he_6g_capa = mwx_append_tlv(m, tlvnum,
			    STA_REC_HE_6G, sizeof(*he_6g_capa));
			he_6g_capa->capa = sta->deflink.he_6ghz_capa.capa;
		}
	}
#endif

	/* 802.11ax Wi-Fi 6 HE station records */
	if (ni != NULL && (ni->ni_flags & IEEE80211_NODE_HE))
		mwx_yy_sta_he_tlv(m, tlvnum, &sc->sc_ic, ni);

	phy = (struct sta_rec_phy *)mwx_append_tlv(m, tlvnum, STA_REC_PHY,
	    sizeof(*phy));
	/* XXX basic_rates: bitmap of basic rates, each bit stands for an
	 *      index into the rate table configured by the driver in
	 *      the current band.
	 */
	phy->basic_rate = htole16(0x0150); /* XXX */
	phy->phy_type = mt7921_get_phy_mode_v2(sc, ni);
#ifdef NOTYET
	phy->ampdu = FIELD_PREP(IEEE80211_HT_AMPDU_PARM_FACTOR,
	    sta->deflink.ht_cap.ampdu_factor) |
	    FIELD_PREP(IEEE80211_HT_AMPDU_PARM_DENSITY,
	    sta->deflink.ht_cap.ampdu_density);
#endif
	/*
	 * Keep phy->rcpi at 0xdc (matching Linux mt76). The MT7921 MCU firmware
	 * autonomously tracks RCPI from received frames in its WTBL hardware table.
	 * Overriding RCPI with low dynamic values during peer setup causes firmware
	 * rate collapse, tx starvation, and link drops at weak signal levels.
	 */
	phy->rcpi = 0xdc;

#ifdef HACK
	supp_rates = sta->deflink.supp_rates[band];
	if (band == NL80211_BAND_2GHZ)
		supp_rates = FIELD_PREP(RA_LEGACY_OFDM, supp_rates >> 4) |
		FIELD_PREP(RA_LEGACY_CCK, supp_rates & 0xf);
	else
		supp_rates = FIELD_PREP(RA_LEGACY_OFDM, supp_rates);
#else
	supp_rates = (ni && ni->ni_chan && IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) ?
	    (RA_LEGACY_OFDM | RA_LEGACY_CCK) : RA_LEGACY_OFDM;
#endif

	ra_info = (struct sta_rec_ra_info *)mwx_append_tlv(m, tlvnum,
	    STA_REC_RA, sizeof(*ra_info));
	ra_info->legacy = htole16(supp_rates);
#ifdef NOTYET
	if (sta->deflink.ht_cap.ht_supported)
		memcpy(ra_info->rx_mcs_bitmask,
			sta->deflink.ht_cap.mcs.rx_mask,
			HT_MCS_MASK_NUM);
#endif

	state = (struct sta_rec_state *)mwx_append_tlv(m, tlvnum,
	    STA_REC_STATE, sizeof(*state));
	state->state = /* XXX sta_state */ 0;
#ifdef NOTYET
	if (sta->deflink.vht_cap.vht_supported) {
		state->vht_opmode = sta->deflink.bandwidth;
		state->vht_opmode |= (sta->deflink.rx_nss - 1) <<
			IEEE80211_OPMODE_NOTIF_RX_NSS_SHIFT;
	}
#endif
}

int
mt7921_mcu_wtbl_generic_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct mwx_softc *sc, struct ieee80211_node *ni)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct wtbl_generic *generic;
	struct wtbl_rx *rx;

	generic = (struct wtbl_generic *)mwx_append_tlv(m, tlvnum,
	    WTBL_GENERIC, sizeof(*generic));

	if (ni) {
		generic->partial_aid = htole16(IEEE80211_AID(ni->ni_associd));
		memcpy(generic->peer_addr, ni->ni_macaddr, IEEE80211_ADDR_LEN);
		generic->muar_idx = sc->sc_vif.omac_idx;
		generic->qos = (ni->ni_flags & IEEE80211_NODE_QOS) != 0;
	} else {
		memset(generic->peer_addr, 0xff, IEEE80211_ADDR_LEN);
		generic->muar_idx = 0xe;
	}

	rx = (struct wtbl_rx *)mwx_append_tlv(m, tlvnum, WTBL_RX,
	    sizeof(*rx));
#ifndef IEEE80211_STA_ONLY
	rx->rca1 = ni ? ic->ic_opmode != IEEE80211_M_HOSTAP : 1;
#else
	rx->rca1 = 1;
#endif
	rx->rca2 = 1;
	rx->rv = 1;

	return sizeof(*generic) + sizeof(*rx);
}

int
mt7921_mcu_wtbl_hdr_trans_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct mwx_softc *sc, struct ieee80211_node *ni)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct wtbl_hdr_trans *htr;

	htr = (struct wtbl_hdr_trans *)mwx_append_tlv(m, tlvnum,
	    WTBL_HDR_TRANS, sizeof(*htr));

	/* no hdr decapsulation offload */
	htr->no_rx_trans = 1;

	if (ic->ic_opmode == IEEE80211_M_STA)
		htr->to_ds = 1;
	else
		htr->from_ds = 1;

	return sizeof(*htr);
}

int
mt7921_mcu_wtbl_ht_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct mwx_softc *sc, struct ieee80211_node *ni)
{
	struct wtbl_smps *smps;

	/* XXX lots missing here */

	smps = (struct wtbl_smps *)mwx_append_tlv(m, tlvnum, WTBL_SMPS,
	    sizeof(*smps));
	/* spatial multiplexing power save mode, off for now */
	//smps->smps = (sta->deflink.smps_mode == IEEE80211_SMPS_DYNAMIC);

	return sizeof(*smps);
}

int
mt7921_mac_sta_update(struct mwx_softc *sc, struct ieee80211_node *ni,
    int add, int isnew)
{
	struct mwx_node *mw = (struct mwx_node *)ni;
	struct mwx_vif *mvif = &sc->sc_vif;
	struct sta_rec_wtbl *wtbl;
	struct mbuf *m = NULL;
	uint16_t tlvnum = 0, wnum = 0;
	int wlen = 0;

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return ENOBUFS;

	if (ni != NULL)
		mt7921_mcu_add_basic_tlv(m, &tlvnum, sc, ni, add, isnew);

	if (ni != NULL && add)
		mt7921_mcu_add_sta_tlv(m, &tlvnum, sc, ni, add, isnew);

	wtbl = (struct sta_rec_wtbl *)mwx_append_tlv(m, &tlvnum,
	    STA_REC_WTBL, sizeof(*wtbl));
	wtbl->wlan_idx_lo = mw ? mw->wcid & 0xff : 0;
	wtbl->wlan_idx_hi = mw ? mw->wcid >> 8 : 0;
	wtbl->operation = WTBL_RESET_AND_SET;

	if (add) {
		wlen += mt7921_mcu_wtbl_generic_tlv(m, &wnum, sc, ni);
		wlen += mt7921_mcu_wtbl_hdr_trans_tlv(m, &wnum, sc, ni);

		if (ni)
			wlen += mt7921_mcu_wtbl_ht_tlv(m, &wnum, sc, ni);
	}

	wtbl->tlv_num = htole16(wnum);
	wtbl->len = htole16(le16toh(wtbl->len) + wlen);

	m = mwx_fill_sta_req_hdr(m, mvif, ni ? mvif->omac_idx : 0,
	    mw ? mw->wcid : 0, tlvnum);
	if (m == NULL)
		return ENOBUFS;

	{
		int rv = mwx_mcu_send_mbuf_wait(sc, MCU_UNI_CMD_STA_REC_UPDATE, m);
		MWX_DEV_LOG(sc, "sta_update add=%d new=%d wcid=%u peer=%s rv=%d\n",
		    add, isnew, mw ? mw->wcid : 0,
		    ni ? ether_sprintf(ni->ni_macaddr) : "-", rv);
		return rv;
	}
}

static int
mt7921_key_to_cipher_id(struct ieee80211_key *k)
{
	switch (k->k_cipher) {
	case IEEE80211_CIPHER_CCMP:
		return MCU_CIPHER_AES_CCMP;
	case IEEE80211_CIPHER_CCMP_256:
		return MCU_CIPHER_CCMP_256;
	case IEEE80211_CIPHER_GCMP:
		return MCU_CIPHER_GCMP;
	case IEEE80211_CIPHER_GCMP_256:
		return MCU_CIPHER_GCMP_256;
	case IEEE80211_CIPHER_TKIP:
		return MCU_CIPHER_TKIP;
	case IEEE80211_CIPHER_WEP40:
		return MCU_CIPHER_WEP40;
	case IEEE80211_CIPHER_WEP104:
		return MCU_CIPHER_WEP104;
	default:
		return MCU_CIPHER_NONE;
	}
}

void
mt7921_mcu_add_key_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct ieee80211_key *k, int add)
{
	struct sta_rec_sec *sec;
	struct sta_rec_sec_key *key;

	sec = (struct sta_rec_sec *)mwx_append_tlv(m, tlvnum, STA_REC_KEY,
	    sizeof(*sec));

	if (add) {
		sec->n_cipher = 1;
		sec->add = 0;	/* connac2 has inverted logic */
		sec->len = htole16(sizeof(*sec) + sizeof(*key));

		key = (struct sta_rec_sec_key *)mwx_append_len(m, sizeof(*key));
		key->cipher_id = mt7921_key_to_cipher_id(k);
		key->cipher_len = sizeof(*key);
		key->key_id = k->k_id;
		key->key_len = k->k_len;

		KASSERT(k->k_len <= sizeof(key->key));
		memcpy(key->key, k->k_key, k->k_len);

		if (key->cipher_id == MCU_CIPHER_TKIP &&
		    k->k_len == sizeof(key->key)) {
			/* Rx/Tx MIC keys are swapped. */
			memcpy(key->key + 16, k->k_key + 24, 8);
			memcpy(key->key + 24, k->k_key + 16, 8);
		}
	} else {
		sec->add = 1;
		sec->n_cipher = 0;
	}
}

int
mt7921_mcu_sta_key_update(struct mwx_softc *sc, struct ieee80211_node *ni,
    struct ieee80211_key *k, uint32_t expected_gen, uint32_t expected_key_gen)
{
	struct mwx_vif *mvif = &sc->sc_vif;
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mbuf *m;
	uint16_t tlvnum = 0, wcid = 0;
	uint8_t muar_idx = 0;

	if (ni == NULL) {
		ni = sc->sc_ic.ic_bss;
		mn = (struct mwx_node *)ni;
	}
	if (ni == NULL)
		return ENXIO;

	const int isGroup = (k->k_flags & IEEE80211_KEY_GROUP) != 0 ? 1 : 0;
	const unsigned kid = k->k_id & 7;
	if (expected_gen != sc->sc_assoc_gen ||
	    expected_key_gen != __atomic_load_n(&mn->key_gen[isGroup][kid], __ATOMIC_ACQUIRE) ||
	    sc->sc_stopping || sc->sc_detaching)
		return ECANCELED;

	if (isGroup) {
		wcid = mvif->vif_mn.wcid;
		muar_idx = 0x0e;
	} else {
		wcid = mn->wcid;
	}

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return ENOBUFS;

	DPRINTF("%s: %s: ni %p, k_id %d, k_flags %x k_cipher %d wcid %d\n",
	    DEVNAME(sc), "add key", ni, k->k_id, k->k_flags, k->k_cipher, wcid);
	MWX_DEV_LOG(sc,
	    "key add request id=%d flags=0x%x cipher=%d len=%d wcid=%u muar=%u ni=%p\n",
	    k->k_id, k->k_flags, k->k_cipher, k->k_len, wcid, muar_idx, ni);

	mt7921_mcu_add_key_tlv(m, &tlvnum, k, 1);
	m = mwx_fill_sta_req_hdr(m, mvif, muar_idx, wcid, tlvnum);
	if (m == NULL)
		return ENOBUFS;

	if (expected_gen != sc->sc_assoc_gen ||
	    expected_key_gen != __atomic_load_n(&mn->key_gen[isGroup][kid], __ATOMIC_ACQUIRE) ||
	    sc->sc_stopping || sc->sc_detaching) {
		m_freem(m);
		return ECANCELED;
	}

	return mwx_mcu_send_mbuf_wait(sc, MCU_UNI_CMD_STA_REC_UPDATE, m);
}

void
mt7921_mcu_sta_key_delete(struct mwx_softc *sc, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_vif *mvif = &sc->sc_vif;
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mbuf *m;
	uint16_t tlvnum = 0, wcid = 0;
	uint8_t muar_idx = 0;

	if (ni == NULL) {
		ni = sc->sc_ic.ic_bss;
		mn = (struct mwx_node *)ni;
	}
	if (ni == NULL)
		return;

	const int isGroup = (k->k_flags & IEEE80211_KEY_GROUP) != 0 ? 1 : 0;
	const unsigned kid = k->k_id & 7;
	/* Invalidate any queued/in-flight install for this key slot and revoke authorization immediately. */
	__atomic_add_fetch(&mn->key_gen[isGroup][kid], 1u, __ATOMIC_ACQ_REL);
	if (isGroup)
		mn->flags &= ~MWX_NODE_FLAG_HAVE_GROUP_KEY;
	else
		mn->flags &= ~MWX_NODE_FLAG_HAVE_PAIRWISE_KEY;
	ni->ni_port_valid = 0;

	if (isGroup) {
		wcid = mvif->vif_mn.wcid;
		muar_idx = 0x0e;
	} else {
		wcid = mn->wcid;
	}

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return;

	DPRINTF("%s: %s: ni %p, k_id %d, k_flags %x k_cipher %d wcid %d\n",
	    DEVNAME(sc), "delete key", ni, k->k_id, k->k_flags, k->k_cipher,
	    wcid);

	mt7921_mcu_add_key_tlv(m, &tlvnum, k, 0);
	m = mwx_fill_sta_req_hdr(m, mvif, muar_idx, wcid, tlvnum);
	if (m == NULL)
		return;

	int rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, NULL);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "key delete submit failed id=%d wcid=%u rv=%d\n",
		    k->k_id, wcid, rv);
	}
}

#undef free

bool
MtkMwx::mwx_match(IOPCIDevice *device)
{
	if (device == NULL) {
		MWX_LOG("probe skipped: null PCI device\n");
		return false;
	}
	uint16_t vendor = device->configRead16(kIOPCIConfigVendorID);
	uint16_t product = device->configRead16(kIOPCIConfigDeviceID);
	bool matched = pci_matchbyid(vendor, product, mwx_devices,
	    nitems(mwx_devices)) != 0;
	MWX_LOG("probe vendor=0x%04x product=0x%04x matched=%d\n",
	    vendor, product, matched);
	return matched;
}

bool
MtkMwx::attach(IOPCIDevice *device)
{
	MWX_LOG("HAL attach begin device=%p\n", (void *)device);
	IOMapper::checkForSystemMapper();
	device->setProperty("MtkDMAMapper", IOMapper::gSystem ? "system" : "none");
	device->setProperty("MtkDMARevision", "ring-map-1");
	if (com == NULL)
		com = (struct mwx_softc *)malloc(sizeof(*com), M_DEVBUF, M_WAITOK | M_ZERO);
	if (pci == NULL)
		pci = (struct pci_attach_args *)malloc(sizeof(*pci), M_DEVBUF, M_WAITOK | M_ZERO);
	if (com == NULL || pci == NULL) {
		MWX_LOG("HAL attach allocation failed com=%p pci=%p\n",
		    (void *)com, (void *)pci);
		releaseAll();
		return false;
	}
	if (com->sc_mcu_lock == NULL) {
		com->sc_mcu_lock = IOLockAlloc();
		if (com->sc_mcu_lock == NULL) {
			MWX_LOG("HAL attach failed to allocate sc_mcu_lock\n");
			releaseAll();
			return false;
		}
	}
	MWX_LOG("HAL attach allocated com=%p pci=%p\n",
	    (void *)com, (void *)pci);

	if (!taskq_init()) {
		releaseAll();
		return false;
	}
	taskQueueOwned = true;
	gMwxHal = this;
#if defined(MTK_AWDL_HAL)
	com->sc_awdl_controller = getController();
	if (com->sc_awdl_controller) {
		com->sc_awdl_controller->setProperty("MtkAwdlMcuTimeouts", com->sc_awdl_mcu_timeouts, 32);
		com->sc_awdl_controller->setProperty("MtkAwdlMcuLastTimeoutStep", "none");
	}
#endif
	pci->pa_tag = device;
	pci->workloop = getMainWorkLoop();
	pci->pa_id = ((pcireg_t)device->configRead16(kIOPCIConfigDeviceID) << 16) |
	    device->configRead16(kIOPCIConfigVendorID);
	strlcpy(com->sc_dev.dv_xname, "mwx0", sizeof(com->sc_dev.dv_xname));
	MWX_LOG("HAL attach pci_id=0x%08x workloop=%p\n",
	    pci->pa_id, (void *)pci->workloop);
	if (!mwx_attach(NULL, (struct device *)com, pci)) {
		MWX_LOG("HAL attach failed inside mwx_attach\n");
		detach(device);
		return false;
	}
	MWX_LOG("HAL attach complete\n");
	return true;
}

/* A warm restart may bypass mwx_stop(). Send the leave while the original
 * WCID and pairwise key still exist. Yield the gate between polls so the
 * TX-free interrupt can return the token. Never wait for an MCU command. */
struct mwx_shutdown_leave {
	MtkMwx *hal;
	uint64_t until;
	int token = -1;

	bool waiting(struct mwx_softc *sc)
	{
		if (!sc->sc_fw_loaded || sc->sc_suspended || !sc->sc_memh ||
		    !sc->sc_net_attached || !sc->sc_nswq || !sc->sc_txwi.mt_data ||
		    !sc->sc_txq.mq_data || mwx_now_us() >= until)
			return false;
		if (token >= 0)
			return unsigned(token) < sc->sc_txwi.mt_count &&
			    sc->sc_txwi.mt_data[token].mt_busy;

		auto *ic = &sc->sc_ic;
		auto *ni = ic->ic_bss;
		auto *ifp = &ic->ic_if;
		if (!(ifp->if_flags & IFF_RUNNING) || ic->ic_opmode != IEEE80211_M_STA ||
		    ic->ic_state != IEEE80211_S_RUN || !sc->sc_sta_added || !ni ||
		    ((ic->ic_flags & IEEE80211_F_RSNON) && !ni->ni_port_valid) ||
		    ((ni->ni_flags & IEEE80211_NODE_MFP) &&
		    !(ni->ni_flags & IEEE80211_NODE_TXMGMTPROT)))
			return false;
#if defined(MTK_AWDL_HAL)
		if (sc->sc_offchan.phase != Phase::Home)
			return true;
#endif
		if (taskq_is_running(sc->sc_nswq) || !mq_empty(&ic->ic_mgtq) ||
		    ifq_is_oactive(&ifp->if_snd) || !mwx_tx_has_room(sc, 1))
			return true;
		if (mwx_read(sc, MT_CONN_ON_LPCTL) & PCIE_LPCR_HOST_OWN_SYNC)
			return false;

		const auto slot = sc->sc_txq.mq_prod;
		const bool mgmtOnly = ic->ic_xflags & IEEE80211_F_TX_MGMT_ONLY;
		ic->ic_xflags |= IEEE80211_F_TX_MGMT_ONLY;
		const int rv = IEEE80211_SEND_MGMT(ic, ni,
		    IEEE80211_FC0_SUBTYPE_DEAUTH, IEEE80211_REASON_AUTH_LEAVE);
		if (!mgmtOnly)
			ic->ic_xflags &= ~IEEE80211_F_TX_MGMT_ONLY;
		if (!rv && sc->sc_txq.mq_prod != slot && sc->sc_txq.mq_data[slot].md_txwi)
			token = sc->sc_txq.mq_data[slot].md_txwi->mt_idx;
		MWX_DEV_LOG(sc, "shutdown: DEAUTH rv=%d queued=%d pmf=%d\n", rv,
		    token >= 0, !!(ni->ni_flags & IEEE80211_NODE_TXMGMTPROT));
		return token >= 0;
	}
};

void
MtkMwx::shutdownWiFi()
{
	auto *gate = getMainCommandGate();
	if (!gate)
		return;
	mwx_shutdown_leave leave{this, mwx_now_us() + 30000};
	do {
		const IOReturn rv = gate->attemptAction([](OSObject *, void *arg,
		    void *, void *, void *) -> IOReturn {
			auto *leave = static_cast<mwx_shutdown_leave *>(arg);
			auto *sc = leave->hal->com;
			if (!sc || !sc->sc_tag || sc->sc_detaching || sc->sc_resetting ||
			    sc->sc_stopping || sc->sc_dma_resetting || sc->sc_syspm_req != sc->sc_syspm_done)
				return kIOReturnSuccess;
			return leave->waiting(sc) ? kIOReturnBusy : kIOReturnSuccess;
		}, &leave);
		if (rv != kIOReturnCannotLock && rv != kIOReturnBusy)
			return;
		IOSleep(1);
	} while (mwx_now_us() < leave.until);
}

void
MtkMwx::detach(IOPCIDevice *device)
{
    MWX_LOG("HAL detach begin device=%p com=%p\n", (void *)device, (void *)com);
    if (com == NULL) {
        if (taskQueueOwned) { taskq_destroy(systq); taskQueueOwned = false; }
        releaseAll();
        return;
    }
    struct ifnet *ifp = &com->sc_ic.ic_if;
    com->sc_detaching = true;
#if defined(MTK_AWDL_HAL)
    (void)mwx_offchan_stop_barrier(com);
#endif
    timeout_del(&com->sc_amsdu_to);
    timeout_del(&com->sc_reset_to);
    timeout_del(&com->sc_dma_to);
    timeout_del(&com->sc_intr_to);
    if (com->sc_nswq) {
        taskq_set_idle_hook(com->sc_nswq, NULL, NULL);
        task_del(com->sc_nswq, &com->sc_fullreset_task);
        task_del(com->sc_nswq, &com->sc_syspm_task);
    }
    /* Keep interrupts alive while in-flight MCU requests finish. */
    taskq_quiesce(com->sc_nswq);
    if (taskQueueOwned) taskq_quiesce(systq);
    if (ifp->if_flags & IFF_RUNNING) {
        mwx_stop(ifp);
    }
#if defined(MTK_AWDL_HAL)
    else {
        (void)mwx_awdl_peer_shutdown(com, com->sc_fw_loaded && !com->sc_suspended, true, 3);
    }
#endif
    timeout_free(&com->sc_reset_to);
    timeout_free(&com->sc_dma_to);
    timeout_free(&com->sc_intr_to);
    /* No interrupt callback may access buffers during their destruction. */
    if (com->sc_ih) {
        pci_intr_disestablish(pci->pa_pc, com->sc_ih);
        com->sc_ih = NULL;
    }
    mwx_amsdu_purge(com);
#if defined(MTK_AWDL_HAL)
    mwx_awdl_amsdu_purge(com);
    for (auto &reorder : com->sc_awdl_reorder)
        reorder.clear([](const MtkAwdl::ReorderEntry<mbuf_t> &e) { mwx_awdl_rx_free_chain(e.packet); });
#endif
    timeout_free(&com->sc_amsdu_to);
    if (com->sc_memh) {
        mwx_write(com, MT_WFDMA0_HOST_INT_ENA, 0);
        mwx_dma_disable(com, 1);
#if defined(MTK_AWDL_HAL)
        if (com->sc_awdl_peer.bssMayExist && !com->sc_suspended) {
            const int error = mwx_ensure_drv_own(com, "AWDL detach");
            if (error || mwx_wfsys_reset(com) != 0)
                MWX_LOG("HAL detach: AWDL firmware reset failed\n");
        }
#endif
    }
    if (com->sc_net_attached) {
        ieee80211_ifdetach(ifp);
        com->sc_net_attached = false;
    }
    taskq_destroy(com->sc_nswq);
    com->sc_nswq = NULL;
    if (taskQueueOwned) { taskq_destroy(systq); taskQueueOwned = false; }
    mwx_txwi_free(com);
    mwx_dma_free(com);
    if (com->sc_memh) {
        bus_space_unmap(com->sc_st, com->sc_memh, com->sc_mems);
        com->sc_memh = 0;
    }
    releaseAll();
    MWX_LOG("HAL detach complete\n");
}

IOReturn
MtkMwx::enable(IONetworkInterface *interface)
{
	MWX_LOG("HAL enable begin interface=%p com=%p\n",
	    (void *)interface, (void *)com);
	if (com == NULL) {
		MWX_LOG("HAL enable failed: not attached\n");
		return kIOReturnNotAttached;
	}
	struct ifnet *ifp = &com->sc_ic.ic_if;
	if (ifp->if_flags & IFF_UP) {
		MWX_DEV_LOG(com, "HAL enable skipped: already up flags=0x%x\n",
		    ifp->if_flags);
		return kIOReturnSuccess;
	}
	ifp->if_flags |= IFF_UP;
	int rv = mwx_init(ifp);
	MWX_DEV_LOG(com, "HAL enable done mwx_init=%d flags=0x%x\n",
	    rv, ifp->if_flags);
	return rv == 0 ? kIOReturnSuccess : kIOReturnError;
}

IOReturn
MtkMwx::disable(IONetworkInterface *interface)
{
	MWX_LOG("HAL disable begin interface=%p com=%p\n",
	    (void *)interface, (void *)com);
	if (com == NULL)
		return kIOReturnSuccess;
	struct ifnet *ifp = &com->sc_ic.ic_if;
	if (!(ifp->if_flags & IFF_UP)) {
		MWX_DEV_LOG(com, "HAL disable skipped: already down flags=0x%x\n",
		    ifp->if_flags);
		return kIOReturnSuccess;
	}
	ifp->if_flags &= ~IFF_UP;
	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);
	MWX_DEV_LOG(com, "HAL disable complete flags=0x%x\n", ifp->if_flags);
	return kIOReturnSuccess;
}

struct ieee80211com *
MtkMwx::get80211Controller()
{
	if (com == NULL)
		com = (struct mwx_softc *)malloc(sizeof(*com), M_DEVBUF, M_WAITOK | M_ZERO);
	return com == NULL ? NULL : &com->sc_ic;
}

MtkDriverInfo *
MtkMwx::getDriverInfo()
{
	return this;
}

MtkDriverController *
MtkMwx::getDriverController()
{
	return this;
}

IOEthernetController *
MtkMwx::mwxController()
{
	return getController();
}

int
MtkMwx::mwxSleepNsec(void *ident, int priority, const char *wmesg,
    uint64_t timo)
{
	return MtkHalService::tsleep_nsec(ident, priority, wmesg, timo);
}

void
MtkMwx::mwxWakeup(void *ident)
{
	wakeupOn(ident);
}

const char *
MtkMwx::getFirmwareVersion()
{
	if (com == NULL)
		return "MT792x";
	if (com->sc_hwtype == MWX_HW_MT7922)
		return "MT7922";
	return com->sc_is_mt7920 ? "MT7920" : "MT7921";
}

int16_t
MtkMwx::getBSSNoise()
{
	/* Caller negates this magnitude to dBm; return a -95 dBm baseline floor. */
	return 95;
}

bool
MtkMwx::is5GBandSupport()
{
	return com != NULL && com->sc_capa.has_5ghz;
}

bool
MtkMwx::isMT7922()
{
	return com != NULL && com->sc_hwtype == MWX_HW_MT7922;
}

int
MtkMwx::getTxNSS()
{
	return (com != NULL && com->sc_capa.num_streams > 0) ? com->sc_capa.num_streams : 1;
}

const char *
MtkMwx::getFirmwareName()
{
	if (com == NULL || com->sc_hwtype == MWX_HW_MT7922)
		return MT7922_FIRMWARE_WM;
	if (com->sc_is_mt7920)
		return MT7920_FIRMWARE_WM;
	return MT7921_FIRMWARE_WM;
}

UInt32
MtkMwx::supportedFeatures()
{
	return kIONetworkFeatureMultiPages;
}

const char *
MtkMwx::getFirmwareCountryCode()
{
	static char alpha2[3] = "00";
	if (com != NULL && com->sc_alpha2[0] && com->sc_alpha2[1]) {
		alpha2[0] = com->sc_alpha2[0];
		alpha2[1] = com->sc_alpha2[1];
		alpha2[2] = '\0';
	} else {
		alpha2[0] = '0';
		alpha2[1] = '0';
		alpha2[2] = '\0';
	}
	return alpha2;
}

IOReturn
MtkMwx::setCountryCode(const char *cc)
{
	char normCc[3];
	if (com == NULL || !cc || !mtkNormalizeCountryCode(cc, strlen(cc), normCc))
		return kIOReturnBadArgument;

	if (com->sc_alpha2[0] == normCc[0] && com->sc_alpha2[1] == normCc[1])
		return kIOReturnSuccess;

	char prevAlpha2[4];
	memcpy(prevAlpha2, com->sc_alpha2, sizeof(prevAlpha2));
	com->sc_alpha2[0] = normCc[0];
	com->sc_alpha2[1] = normCc[1];
	com->sc_alpha2[2] = '\0';
	com->sc_alpha2[3] = '\0';

	if (com->sc_fw_loaded && !com->sc_resetting && !com->sc_suspended &&
	    (com->sc_ic.ic_if.if_flags & IFF_RUNNING)) {
		int rv = mt7921_mcu_set_channel_domain(com);
		if (rv == 0)
			rv = mt7921_mcu_set_rate_txpower(com);
		if (rv != 0) {
			memcpy(com->sc_alpha2, prevAlpha2, sizeof(prevAlpha2));
			MWX_DEV_LOG(com, "setCountryCode(%s) mcu update error=%d\n",
			    normCc, rv);
			return kIOReturnIOError;
		}
		MWX_DEV_LOG(com, "setCountryCode(%s) updated channel domain & txpower\n",
		    normCc);
	}
#if defined(MTK_AWDL_HAL)
	const bool ch149Ok = mtkcc::awdlAllowsChannel149(com->sc_alpha2) &&
	    com->sc_ic.ic_channels[149].ic_freq == 5745 &&
	    !(com->sc_ic.ic_channels[149].ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_PASSIVE));
	com->sc_offchan.disallowCh149 = !ch149Ok;
	if (!ch149Ok) {
		if (com->sc_offchan.phase != Phase::Home && com->sc_offchan.away == 149)
			mwx_offchan_cancel(com);
		if (com->sc_offchan.lastAwayChannel == 149)
			com->sc_offchan.lastAwayChannel = 0;
		if (com->sc_offchan.urgentChannel == 149)
			com->sc_offchan.urgentChannel = 0;
		if (com->sc_offchan.peer.channel == 149)
			com->sc_offchan.peer = {};
	}
#endif
#if defined(MTK_AWDL_HAL)
	if (com->sc_awdl_controller) {
		auto *loop = getMainWorkLoop();
		if (loop && loop->inGate())
			mtkAwdlChannelChanged(com->sc_awdl_controller);
	}
#endif
	return kIOReturnSuccess;
}

uint32_t
MtkMwx::getTxQueueSize()
{
	return 1024;
}

uint32_t
MtkMwx::getRxRateKbps()
{
	return mwx_rxr_last_kbps;
}

int
MtkMwx::getRxRateMcs()
{
	return mwx_rxr_last_mcs;
}

void
MtkMwx::clearScanningFlags()
{
	if (com)
		com->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
}

IOReturn
MtkMwx::setMulticastList(IOEthernetAddress *addr, int count)
{
	return kIOReturnSuccess;
}

#ifdef AIRPORT_WCL
IOReturn
MtkMwx::setScanHomeAwayTime(uint32_t timeMs)
{
	if (com == NULL)
		return kIOReturnNotReady;
	com->sc_ic.ic_wcl_scan_away_time_ms = timeMs;
	return kIOReturnSuccess;
}
#endif

void
MtkMwx::releaseAll()
{
	MWX_LOG("HAL releaseAll com=%p pci=%p\n", (void *)com, (void *)pci);
	if (com) {
		if (com->sc_mcu_lock) {
			IOLockFree(com->sc_mcu_lock);
			com->sc_mcu_lock = NULL;
		}
		mwx_free_mem(com);
		com = NULL;
	}
	if (pci) {
		mwx_free_mem(pci);
		pci = NULL;
	}
	if (gMwxHal == this)
		gMwxHal = NULL;
}

void
MtkMwx::free()
	{
		MWX_LOG("HAL free\n");
		releaseAll();
		MtkHalService::free();
	}

static int mwx_send_assoc_status(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len,
    uint32_t *firmwareStatus = nullptr)
{
    int seq, rv;
    uint32_t status = 0;
    rv = mwx_mcu_send_msg(sc, cmd, data, len, &seq);
    if (rv) return rv;
    rv = mwx_mcu_wait_resp_int(sc, cmd, seq, &status);
    if (!rv && firmwareStatus)
        *firmwareStatus = status;
    MWX_DEV_LOG(sc, "assoc_status cmd=%x transport=%d firmware=%u\n", cmd, rv, status);
    return rv ? rv : (status ? EIO : 0);
}

#if defined(MTK_AWDL_HAL)
static uint32_t
mwx_awdl_send_command(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len, const char *step, bool *rejected)
{
	int seq;
	uint32_t status = 0;
	int error = mwx_mcu_send_msg(sc, cmd, data, len, &seq);
	if (!error) {
		error = mwx_mcu_wait_resp_int(sc, cmd, seq, &status, false);
		if (error == ETIMEDOUT) {
			sc->sc_mcu_wait[seq].mcu_done = -1;
			sc->sc_awdl_late_seq = seq;
		}
	}
	sc->sc_awdl_waiting_retry = error == ETIMEDOUT;
	if (error == ETIMEDOUT) {
		sc->sc_awdl_peer_retry_us = mwx_now_us() + awdlPeerRetryUS;
		++sc->sc_awdl_mcu_timeouts;
		if (sc->sc_awdl_controller) {
			sc->sc_awdl_controller->setProperty("MtkAwdlMcuTimeouts", sc->sc_awdl_mcu_timeouts, 32);
			sc->sc_awdl_controller->setProperty("MtkAwdlMcuLastTimeoutStep", step);
		}
	}
	if (rejected) *rejected = !error && status != 0;
	return error ? uint32_t(error) : status;
}
#endif

/*
 * HE STA TLV construction (yy_he_*, mwx_yy_sta_he_tlv) adapted from YYavicWiFi
 * by yusufcanyavic (https://github.com/yusufcanyavic/YYavicWiFi, GPL-3.0-or-later).
 */
static inline uint8_t
yy_he_bits(uint8_t v, uint8_t mask)
{
	return mask ? (uint8_t)((v & mask) >> (__builtin_ffs(mask) - 1)) : 0;
}

static uint16_t
yy_he_mcs_and(uint16_t a, uint16_t b)
{
	uint16_t r = 0;
	int i;

	for (i = 0; i < 8; i++) {
		uint8_t x = (a >> (2 * i)) & 3, y = (b >> (2 * i)) & 3;
		r |= (uint16_t)((x == 3 || y == 3) ? 3 : (x < y ? x : y)) << (2 * i);
	}
	return r;
}

static void
mwx_fill_sta_he_caps(struct sta_rec_he *he, const uint8_t *mac, const uint8_t *phy)
{
	uint32_t cap = 0;
	if (mac[0] & IEEE80211_HE_MAC_CAP0_HTC_HE)
		cap |= STA_REC_HE_CAP_HTC;
	if (mac[2] & IEEE80211_HE_MAC_CAP2_BSR)
		cap |= STA_REC_HE_CAP_BSR;
	if (mac[3] & IEEE80211_HE_MAC_CAP3_OMI_CONTROL)
		cap |= STA_REC_HE_CAP_OM;
	if (mac[4] & IEEE80211_HE_MAC_CAP4_AMDSU_IN_AMPDU)
		cap |= STA_REC_HE_CAP_AMSDU_IN_AMPDU;
	if (mac[4] & IEEE80211_HE_MAC_CAP4_BQR)
		cap |= STA_REC_HE_CAP_BQR;
	if (phy[0] &
	    (IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_2G |
	     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_5G))
		cap |= STA_REC_HE_CAP_BW20_RU242_SUPPORT;
	if (phy[1] & IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD)
		cap |= STA_REC_HE_CAP_LDPC;
	if (phy[1] & IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US)
		cap |= STA_REC_HE_CAP_SU_PPDU_1LTF_8US_GI;
	if (phy[2] & IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US)
		cap |= STA_REC_HE_CAP_NDP_4LTF_3DOT2MS_GI;
	if (phy[2] & IEEE80211_HE_PHY_CAP2_STBC_TX_UNDER_80MHZ)
		cap |= STA_REC_HE_CAP_LE_EQ_80M_TX_STBC;
	if (phy[2] & IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ)
		cap |= STA_REC_HE_CAP_LE_EQ_80M_RX_STBC;
	if (phy[6] & IEEE80211_HE_PHY_CAP6_PARTIAL_BW_EXT_RANGE)
		cap |= STA_REC_HE_CAP_PARTIAL_BW_EXT_RANGE;
	if (phy[7] & IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI)
		cap |= STA_REC_HE_CAP_SU_MU_PPDU_4LTF_8US_GI;
	if (phy[7] & IEEE80211_HE_PHY_CAP7_STBC_TX_ABOVE_80MHZ)
		cap |= STA_REC_HE_CAP_GT_80M_TX_STBC;
	if (phy[7] & IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ)
		cap |= STA_REC_HE_CAP_GT_80M_RX_STBC;
	if (phy[8] & IEEE80211_HE_PHY_CAP8_HE_ER_SU_PPDU_4XLTF_AND_08_US_GI)
		cap |= STA_REC_HE_CAP_ER_SU_PPDU_4LTF_8US_GI;
	if (phy[8] & IEEE80211_HE_PHY_CAP8_HE_ER_SU_1XLTF_AND_08_US_GI)
		cap |= STA_REC_HE_CAP_ER_SU_PPDU_1LTF_8US_GI;
	if (phy[9] & IEEE80211_HE_PHY_CAP9_NON_TRIGGERED_CQI_FEEDBACK)
		cap |= STA_REC_HE_CAP_TRIG_CQI_FK;
	if (phy[9] & IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU)
		cap |= STA_REC_HE_CAP_TX_1024QAM_UNDER_RU242;
	if (phy[9] & IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU)
		cap |= STA_REC_HE_CAP_RX_1024QAM_UNDER_RU242;

	he->he_cap = htole32(cap);
	he->t_frame_dur = yy_he_bits(mac[1], IEEE80211_HE_MAC_CAP1_TF_MAC_PAD_DUR_MASK);
	he->max_ampdu_exp = yy_he_bits(mac[3], IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_MASK);
	he->bw_set = yy_he_bits(phy[0], IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_MASK);
	he->device_class = yy_he_bits(phy[1], IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A);
	he->punc_pream_rx = yy_he_bits(phy[1], IEEE80211_HE_PHY_CAP1_PREAMBLE_PUNC_RX_MASK);
	he->dcm_tx_mode = yy_he_bits(phy[3], IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_MASK);
	he->dcm_tx_max_nss = yy_he_bits(phy[3], IEEE80211_HE_PHY_CAP3_DCM_MAX_TX_NSS_2);
	he->dcm_rx_mode = yy_he_bits(phy[3], IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_MASK);
	he->dcm_rx_max_nss = yy_he_bits(phy[3], IEEE80211_HE_PHY_CAP3_DCM_MAX_RX_NSS_2);
	he->dcm_max_ru = yy_he_bits(phy[8], IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_MASK);
	he->pkt_ext = 2;
}

static void
mwx_yy_sta_he_tlv(struct mbuf *m, uint16_t *tlvnum, struct ieee80211com *ic,
    struct ieee80211_node *ni)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	const struct ieee80211_he_cap_elem *e = &ni->ni_he_cap_elem;
	struct sta_rec_he *he;
	struct sta_rec_he_v2 *he2;
	uint16_t mcs80;

	mcs80 = yy_he_mcs_and(le16toh(ni->ni_he_mcs_nss_supp.rx_mcs_80),
	    le16toh(ic->ic_he_mcs_nss_supp.tx_mcs_80));
	uint16_t mcs160 = ni->ni_chw == IEEE80211_CHAN_WIDTH_160 ?
	    yy_he_mcs_and(le16toh(ni->ni_he_mcs_nss_supp.rx_mcs_160),
	    le16toh(ic->ic_he_mcs_nss_supp.tx_mcs_160)) : 0;

	he = (struct sta_rec_he *)mwx_append_tlv(m, tlvnum, STA_REC_HE, sizeof(*he));
	mwx_fill_sta_he_caps(he, e->mac_cap_info, e->phy_cap_info);
	he->max_nss_mcs[CMD_HE_MCS_BW80] = htole16(mcs80);
	if (mcs160)
		he->max_nss_mcs[CMD_HE_MCS_BW160] = htole16(mcs160);

	he2 = (struct sta_rec_he_v2 *)mwx_append_tlv(m, tlvnum, STA_REC_HE_V2, sizeof(*he2));
	memcpy(he2->he_phy_cap, e->phy_cap_info, sizeof(he2->he_phy_cap));
	memcpy(he2->he_mac_cap, e->mac_cap_info, sizeof(he2->he_mac_cap));
	he2->max_nss_mcs[CMD_HE_MCS_BW80] = htole16(mcs80);
	if (mcs160)
		he2->max_nss_mcs[CMD_HE_MCS_BW160] = htole16(mcs160);
	he2->pkt_ext = IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US;

	MWX_DEV_LOG(sc, "assoc_peer HE cap=0x%06x mcs80=0x%04x mcs160=0x%04x (ap 0x%04x) bw_set=0x%x\n",
	    le32toh(he->he_cap), mcs80, mcs160, le16toh(ni->ni_he_mcs_nss_supp.rx_mcs_80), he->bw_set);
}

/* Publish the associated peer without resetting WTBL or key state. */
int mt7921_mcu_set_associated_peer(struct mwx_softc *sc)
{
    struct ieee80211_node *ni = sc->sc_ic.ic_bss;
    if (!ni || IEEE80211_AID(ni->ni_associd) == 0) return EINVAL;
    struct mbuf *m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
    if (!m) return ENOBUFS;
    uint16_t tlvnum = 0;
    mt7921_mcu_add_basic_tlv(m, &tlvnum, sc, ni, 1, 0);
    struct sta_rec_phy *phy = (struct sta_rec_phy *)mwx_append_tlv(m,
        &tlvnum, STA_REC_PHY, sizeof(*phy));
    phy->basic_rate = htole16(0x0150);
    phy->phy_type = mt7921_get_phy_mode_v2(sc, ni);
    phy->ampdu = (ni->ni_flags & IEEE80211_NODE_HT) ? (ni->ni_ampdu_param & 0x1f) : 0;
    /*
     * Keep phy->rcpi at 0xdc (matching Linux mt76). The MT7921 MCU firmware
     * autonomously tracks RCPI from received frames in its WTBL hardware table.
     * Clamping to 0xdc gives the firmware full rate margin even when operating far from the AP.
     */
    phy->rcpi = 0xdc;
    struct sta_rec_ra_info *ra = (struct sta_rec_ra_info *)mwx_append_tlv(m,
        &tlvnum, STA_REC_RA, sizeof(*ra));
    ra->legacy = htole16((ni->ni_chan && IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) ?
        (RA_LEGACY_OFDM | RA_LEGACY_CCK) : RA_LEGACY_OFDM);
    if (ni->ni_flags & IEEE80211_NODE_HT) {
        /* 802.11n: peer HT caps and RA MCS mask. */
        struct sta_rec_ht_v1 *ht = (struct sta_rec_ht_v1 *)mwx_append_tlv(m,
            &tlvnum, STA_REC_HT, sizeof(*ht));
        ht->ht_cap = htole16(ni->ni_htcaps);
        for (int i = 0; i < HT_MCS_MASK_NUM; i++)
            ra->rx_mcs_bitmask[i] = ni->ni_rxmcs[i] &
                (i < 2 ? sc->sc_ic.ic_sup_mcs[i] : 0);
        MWX_DEV_LOG(sc, "assoc_peer HT htcaps=0x%04x ampdu=0x%02x phy=0x%02x mcs=%02x%02x\n",
            ni->ni_htcaps, ni->ni_ampdu_param, phy->phy_type,
            ra->rx_mcs_bitmask[1], ra->rx_mcs_bitmask[0]);
    } else {
        MWX_DEV_LOG(sc, "assoc_peer legacy phy=0x%02x legacy_rates=0x%04x\n",
            phy->phy_type, le16toh(ra->legacy));
    }
    if ((ni->ni_flags & IEEE80211_NODE_HT) && sc->sc_tx_amsdu) {
        /* Hardware TX A-MSDU (Linux mt76_connac_mcu_sta_amsdu_tlv). */
        struct sta_rec_amsdu *amsdu = (struct sta_rec_amsdu *)mwx_append_tlv(m,
            &tlvnum, STA_REC_HW_AMSDU, sizeof(*amsdu));
        amsdu->max_amsdu_num = 8;
        amsdu->amsdu_en = 1;
        amsdu->max_mpdu_size = 0;	/* A-MSDUs up to 3839 bytes */
    }
    if (ni->ni_flags & IEEE80211_NODE_VHT) {
        struct sta_rec_vht_v1 *vht = (struct sta_rec_vht_v1 *)mwx_append_tlv(m,
            &tlvnum, STA_REC_VHT, sizeof(*vht));
        /* peer VHT capabilities */
        uint32_t vhtcap = ni->ni_vhtcaps;
        if (ni->ni_chw != IEEE80211_CHAN_WIDTH_160 &&
            !(vhtcap & IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_160MHZ))
            vhtcap &= ~IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_MASK;
        vht->vht_cap = htole32(vhtcap);
        vht->vht_rx_mcs_map = htole16(ni->ni_vht_mcsinfo.rx_mcs_map);
        vht->vht_tx_mcs_map = htole16(ni->ni_vht_mcsinfo.tx_mcs_map);
    }
    if (ni->ni_flags & IEEE80211_NODE_HE) {
        mwx_yy_sta_he_tlv(m, &tlvnum, &sc->sc_ic, ni);
    }
    struct sta_rec_state *state = (struct sta_rec_state *)mwx_append_tlv(m, &tlvnum, STA_REC_STATE, sizeof(*state));
    state->state = 2; /* MT76_STA_INFO_STATE_ASSOC: NONE=0, AUTH=1, ASSOC=2. */
    if (ni->ni_flags & (IEEE80211_NODE_VHT | IEEE80211_NODE_HE)) {
        /* bandwidth (0=20, 1=40, 2=80, 3=160) | (rx nss - 1) << 4 */
        uint8_t bw, center;
        mwx_node_chan_width(ni, &bw, &center);
        state->vht_opmode = (bw == CMD_CBW_160MHZ ? 3 :
            bw == CMD_CBW_80MHZ ? 2 :
            bw == CMD_CBW_40MHZ ? 1 : 0) |
            ((sc->sc_capa.num_streams > 1 ? 1 : 0) << 4);
        MWX_DEV_LOG(sc, "assoc_peer %s caps=0x%08x rxmcs=0x%04x txmcs=0x%04x chw=%d center=%u opmode=0x%02x\n",
            (ni->ni_flags & IEEE80211_NODE_HE) ? "HE" : "VHT",
            ni->ni_vhtcaps, ni->ni_vht_mcsinfo.rx_mcs_map,
            ni->ni_vht_mcsinfo.tx_mcs_map, ni->ni_chw, center,
            state->vht_opmode);
    }
    m = mwx_fill_sta_req_hdr(m, &sc->sc_vif, sc->sc_vif.omac_idx, ((struct mwx_node *)ni)->wcid, tlvnum);
    if (!m) return ENOBUFS;
    int seq, rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, &seq);
    uint32_t status = 0;
    if (!rv) rv = mwx_mcu_wait_resp_int(sc, MCU_UNI_CMD_STA_REC_UPDATE, seq, &status);
    MWX_DEV_LOG(sc, "assoc_peer aid=%u state=2 transport=%d firmware=%u\n", IEEE80211_AID(ni->ni_associd), rv, status);
    return rv ? rv : (status ? EIO : 0);
}

/*
 * WTBL_BA configuration adapted from YYavicWiFi@7cf5b938841505e1e7c8e92888784927ff79e862
 * Source/YYavicMtkWlan/YYavicMtkWlan/hal_mwx/MtkMwx.cpp::mwx_mcu_sta_ba
 * (GPL-3.0-or-later). Submission order and the per-direction fields are
 * checked against mt76_connac_mcu_sta_ba() / mt76_connac_mcu_wtbl_ba_tlv(),
 * which program the entry for both directions: ORIGINATOR when we are the
 * transmitter, RECIPIENT when we are the receiver of the block ack session.
 * Build the message and submit it asynchronously, as before.
 */
static struct mbuf *
mwx_alloc_wtbl_ba(struct mwx_softc *sc, struct ieee80211_node *ni,
    uint8_t tid, uint16_t ssn, uint16_t winsize, int enable, int tx)
{
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mbuf *m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	uint16_t outer = 0, inner = 0;
	if (m == NULL)
		return NULL;
	struct sta_rec_wtbl *wtbl = (struct sta_rec_wtbl *)mwx_append_tlv(m,
		&outer, STA_REC_WTBL, sizeof(*wtbl));
	wtbl->wlan_idx_lo = mn->wcid & 0xff;
	wtbl->wlan_idx_hi = mn->wcid >> 8;
	wtbl->operation = WTBL_SET;
	struct wtbl_ba *ba = (struct wtbl_ba *)mwx_append_tlv(m,
		&inner, WTBL_BA, sizeof(*ba));
	ba->tid = tid;
	if (tx) {
		ba->ba_type = MT_BA_TYPE_ORIGINATOR;
		ba->sn = enable ? htole16(ssn) : 0;
		ba->ba_en = enable ? 1 : 0;
		ba->ba_winsize = enable ? htole16(winsize) : 0;
	} else {
		/* Recipient: identify the peer and reset its scoreboard. */
		ba->ba_type = MT_BA_TYPE_RECIPIENT;
		memcpy(ba->peer_addr, ni->ni_macaddr, IEEE80211_ADDR_LEN);
		ba->rst_ba_tid = tid;
		ba->rst_ba_sel = 0;	/* RST_BA_MAC_TID_MATCH */
		ba->rst_ba_sb = 1;
		ba->ba_winsize = enable ? htole16(winsize) : 0;
	}
	wtbl->tlv_num = htole16(inner);
	wtbl->len = htole16(le16toh(wtbl->len) + sizeof(*ba));
	return mwx_fill_sta_req_hdr(m, &sc->sc_vif, sc->sc_vif.omac_idx,
		mn->wcid, outer);
}

/*
 * Block Ack session setup for both directions. The firmware must know about
 * an RX agreement to answer the AP's A-MPDUs with BlockAck (net80211
 * reorders in software), and about a TX agreement to aggregate at all.
 * Called from RX processing for the RX direction, so do not wait for the
 * MCU response here.
 */
static int
mwx_mcu_sta_ba(struct mwx_softc *sc, struct ieee80211_node *ni, uint8_t tid,
    uint16_t ssn, uint16_t winsize, int enable, int tx, int amsdu)
{
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct sta_rec_ba *ba;
	struct mbuf *m;
	uint16_t tlvnum = 0;

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return ENOBUFS;
	ba = (struct sta_rec_ba *)mwx_append_tlv(m, &tlvnum, STA_REC_BA,
	    sizeof(*ba));
	ba->tid = tid;
	ba->ba_type = tx ? MT_BA_TYPE_ORIGINATOR : MT_BA_TYPE_RECIPIENT;
	ba->amsdu = amsdu ? 1 : 0;
	ba->ba_en = enable ? (1U << tid) : 0;
	ba->ssn = htole16(ssn);
	ba->winsize = htole16(winsize);
	m = mwx_fill_sta_req_hdr(m, &sc->sc_vif, sc->sc_vif.omac_idx,
	    mn->wcid, tlvnum);
	if (m == NULL)
		return ENOBUFS;
	/*
	 * Program the hardware WTBL entry for both directions, as mt76 does,
	 * then submit the STA_REC_BA update. The WTBL message has to land
	 * first: without it the hardware never aggregated and the RX reorder
	 * window had no agreement on the hardware side.
	 * Keep the submission asynchronous (no response wait): this path also
	 * runs from RX processing.
	 */
	{
		struct mbuf *wtbl = mwx_alloc_wtbl_ba(sc, ni, tid, ssn, winsize,
		    enable, tx);
		int rv = wtbl == NULL ? ENOBUFS :
			mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, wtbl, NULL);
		if (rv != 0) {
#if MTK_PERF
			if (tx)
				mp_add(mp_tx_wtbl_ba_submit_fail);
#endif
			m_freem(m);
			return rv;
		}
#if MTK_PERF
		/*
		 * These counters stay TX-only: they are read as the TX aggregation
		 * submission rate, and RX sessions would inflate them.
		 */
		if (tx)
			mp_add(enable ? mp_tx_wtbl_ba_enable_submit :
			    mp_tx_wtbl_ba_disable_submit);
#endif
	}
#if MTK_PERF
	int rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, NULL);
	if (tx && rv != 0)
		mp_add(mp_tx_sta_ba_submit_fail);
	return rv;
#else
	return mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, NULL);
#endif
}

int
mwx_ampdu_rx_start(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct ieee80211_rx_ba *ba = &ni->ni_rx_ba[tid];
	int amsdu = (ba->ba_params & IEEE80211_ADDBA_AMSDU) ? 1 : 0;
	int rv;

	rv = mwx_mcu_sta_ba(sc, ni, tid, ba->ba_winstart, ba->ba_winsize, 1, 0, amsdu);
	MWX_DEV_LOG(sc, "rx BA start tid=%u ssn=%u win=%u amsdu=%d rv=%d\n", tid,
	    ba->ba_winstart, ba->ba_winsize, amsdu, rv);
	/* net80211 treats EBUSY as async-accepted (expecting a later accept/refuse callback). */
	if (rv == EBUSY)
		rv = ENOBUFS;
	return rv;
}

void
mwx_ampdu_rx_stop(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	int rv;

	rv = mwx_mcu_sta_ba(sc, ni, tid, 0, 0, 0, 0, 0);
	MWX_DEV_LOG(sc, "rx BA stop tid=%u rv=%d\n", tid, rv);
}

/*
 * TX Block Ack session (we are the originator): the firmware aggregates the
 * TID into A-MPDUs and syncs its hardware sequence number to the SSN we sent
 * in the ADDBA request.
 */
int
mwx_ampdu_tx_start(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (sc->sc_stopping || ni != ic->ic_bss || tid >= 8)
		return EOPNOTSUPP;
	sc->sc_txba_stop &= ~(1U << tid);
	sc->sc_txba_start |= 1U << tid;
	task_add(sc->sc_nswq, &sc->sc_ba_task);
	return EBUSY;
}

void
mwx_ampdu_tx_stop(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (sc->sc_stopping || ni != ic->ic_bss || tid >= 8 ||
	    ic->ic_state != IEEE80211_S_RUN)
		return;
	sc->sc_txba_start &= ~(1U << tid);
	sc->sc_txba_stop |= 1U << tid;
	task_add(sc->sc_nswq, &sc->sc_ba_task);
}

/* Program the firmware's WTBL TX BA record off the data path, then tell
 * net80211: accept on success, refuse otherwise. The MCU exchange must
 * not run synchronously inside ic_ampdu_tx_start: that call happens in
 * the TX output context, and a blocking wait there stalls the output
 * queue. net80211 keeps ba_state at IEEE80211_BA_REQUESTED while we
 * hold the response (it deleted the 1s ba_to timer before calling us),
 * and accept/refuse resolve the session. */
void
mwx_ba_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	uint8_t tid;
	int s = splnet();

	if (ni == NULL) {
		sc->sc_txba_start = sc->sc_txba_stop = 0;
		splx(s);
		return;
	}

	for (tid = 0; tid < 8; tid++) {
		uint8_t bit = 1U << tid;
		struct ieee80211_tx_ba *ba = &ni->ni_tx_ba[tid];
		int amsdu = (ba->ba_params & IEEE80211_ADDBA_AMSDU) ? 1 : 0;
		uint16_t win = ba->ba_winsize;
		int rv;

		if (win == 0 || win > 64)
			win = 64;

		if (sc->sc_txba_stop & bit) {
			sc->sc_txba_stop &= ~bit;
			if (ic->ic_state == IEEE80211_S_RUN) {
				rv = mwx_mcu_sta_ba(sc, ni, tid, 0, 0, 0, 1, 0);
				MWX_DEV_LOG(sc, "tx BA stop tid=%u rv=%d\n", tid, rv);
			}
		}
		if (sc->sc_txba_start & bit) {
			sc->sc_txba_start &= ~bit;
			if (ic->ic_state != IEEE80211_S_RUN)
				continue;
			rv = mwx_mcu_sta_ba(sc, ni, tid, ba->ba_winstart, win,
			    1, 1, amsdu);
			if (rv == 0) {
				ieee80211_addba_resp_accept(ic, ni, tid);
				MWX_DEV_LOG(sc, "tx BA start tid=%u ssn=%u "
				    "win=%u amsdu=%d ok\n", tid,
				    ba->ba_winstart, win, amsdu);
			} else {
				ieee80211_addba_resp_refuse(ic, ni, tid,
				    IEEE80211_STATUS_UNSPECIFIED);
				MWX_DEV_LOG(sc, "tx BA start tid=%u failed rv=%d\n",
				    tid, rv);
			}
		}
	}
	splx(s);
}

int
mt7921_mcu_set_associated_bss(struct mwx_softc *sc, int associated)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	struct mwx_vif *mvif = &sc->sc_vif;
	struct {
		uint8_t bss_idx;
		uint8_t pad[3];
		struct mt76_connac_bss_basic_tlv basic;
	} __packed bss = {};
	struct {
		uint8_t bss_idx;
		uint8_t pad[3];
		struct {
			uint16_t tag, len;
			uint8_t control_channel, center_chan, center_chan2, bw;
			uint8_t tx_streams, rx_streams, short_st, ht_op_info;
			uint8_t sco, band, pad[2];
		} __packed rlm;
	} __packed channel = {};
	int rv, is_2g;

	if (ic->ic_opmode != IEEE80211_M_STA)
		return 0;
	if (ni == NULL || ni->ni_chan == NULL ||
	    ni->ni_chan == IEEE80211_CHAN_ANYC)
		return EINVAL;
	uint8_t op_bw, op_center;
	mwx_node_chan_width(ni, &op_bw, &op_center);
	is_2g = IEEE80211_IS_CHAN_2GHZ(ni->ni_chan);
	bss.bss_idx = mvif->idx;
	bss.basic.tag = htole16(UNI_BSS_INFO_BASIC);
	bss.basic.len = htole16(sizeof(bss.basic));
	bss.basic.active = 1;
	bss.basic.omac_idx = mvif->omac_idx;
	bss.basic.hw_bss_idx = mvif->omac_idx > EXT_BSSID_START ?
	    HW_BSSID_0 : mvif->omac_idx;
	bss.basic.band_idx = mvif->band_idx;
	bss.basic.conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
	bss.basic.conn_state = associated ? 0 : 1;
	bss.basic.wmm_idx = mvif->wmm_idx;
	memcpy(bss.basic.bssid, ni->ni_bssid, ETHER_ADDR_LEN);
	bss.basic.bmc_tx_wlan_idx = htole16(mvif->vif_mn.wcid);
	bss.basic.sta_idx = htole16(mvif->vif_mn.wcid);
	bss.basic.bcn_interval = htole16(ni->ni_intval);
	bss.basic.dtim_period = ni->ni_dtimperiod;
	/* BSS phymode uses A/B/G bits; nonht_basic_phy uses PHY_TYPE bits. */
	bss.basic.phymode = is_2g ? ((1U << 1) | (1U << 2)) : (1U << 0);
	if (ni->ni_flags & IEEE80211_NODE_HT)
		bss.basic.phymode |= is_2g ? (1U << 3) /* GN */ :
		    (1U << 4) /* AN */;
	if (ni->ni_flags & IEEE80211_NODE_VHT)
		bss.basic.phymode |= (1U << 5); /* AC */
	if (ni->ni_flags & IEEE80211_NODE_HE)
		bss.basic.phymode |= is_2g ? (1U << 6) /* AX 2.4G */ : (1U << 7) /* AX 5G */;
	bss.basic.nonht_basic_phy = htole16(is_2g ?
	    PHY_TYPE_BIT_HR_DSSS | PHY_TYPE_BIT_ERP : PHY_TYPE_BIT_OFDM);
	rv = mwx_send_assoc_status(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &bss, sizeof(bss));
	MWX_DEV_LOG(sc, "associated BSS enable=%d channel=%u beacon=%u dtim=%u rv=%d\n",
	    associated, ieee80211_mhz2ieee(ni->ni_chan->ic_freq, 0), ni->ni_intval, ni->ni_dtimperiod, rv);
	if (rv != 0 || !associated)
		return rv;

	channel.bss_idx = mvif->idx;
	channel.rlm.tag = htole16(UNI_BSS_INFO_RLM);
	channel.rlm.len = htole16(sizeof(channel.rlm));
	channel.rlm.control_channel = ieee80211_mhz2ieee(ni->ni_chan->ic_freq, 0);
	channel.rlm.center_chan = op_center;
	channel.rlm.bw = op_bw;
	if (op_bw != CMD_CBW_20MHZ) {
		channel.rlm.ht_op_info = 4;	/* 40 MHz+ allowed */
		if (channel.rlm.control_channel < channel.rlm.center_chan)
			channel.rlm.sco = 1;	/* SCA */
		else if (channel.rlm.control_channel > channel.rlm.center_chan)
			channel.rlm.sco = 3;	/* SCB */
	}
	channel.rlm.tx_streams = sc->sc_capa.num_streams;
	channel.rlm.rx_streams = sc->sc_capa.antenna_mask;
	channel.rlm.short_st = 1;
	channel.rlm.band = is_2g ? 0 : 1;
	rv = mwx_send_assoc_status(sc, MCU_UNI_CMD_BSS_INFO_UPDATE,
	    &channel, sizeof(channel));
	MWX_DEV_LOG(sc, "associated BSS RLM channel=%u band=%u rv=%d\n",
	    channel.rlm.control_channel, channel.rlm.band, rv);
	if (rv != 0 || !(ni->ni_flags & IEEE80211_NODE_HE))
		return rv;

	{
		struct {
			uint8_t bss_idx;
			uint8_t pad[3];
			struct bss_info_uni_he he;
			struct bss_info_uni_bss_color color;
		} __packed hereq = {};
		uint32_t op = ni->ni_he_oper_params;

		hereq.bss_idx = mvif->idx;
		hereq.he.tag = htole16(UNI_BSS_INFO_HE_BASIC);
		hereq.he.len = htole16(sizeof(hereq.he));
		hereq.he.he_pe_duration = op & IEEE80211_HE_OPERATION_DFLT_PE_DURATION_MASK;
		if (hereq.he.he_pe_duration == 0)
			hereq.he.he_pe_duration = 4;
		hereq.he.he_rts_thres = htole16((op & IEEE80211_HE_OPERATION_RTS_THRESHOLD_MASK) >>
		    IEEE80211_HE_OPERATION_RTS_THRESHOLD_OFFSET);
		if (hereq.he.he_rts_thres == 0)
			hereq.he.he_rts_thres = htole16(1023);
		hereq.he.max_nss_mcs[CMD_HE_MCS_BW80] = ic->ic_he_mcs_nss_supp.tx_mcs_80;
		hereq.he.max_nss_mcs[CMD_HE_MCS_BW160] = ic->ic_he_mcs_nss_supp.tx_mcs_160;
		hereq.he.max_nss_mcs[CMD_HE_MCS_BW8080] = ic->ic_he_mcs_nss_supp.tx_mcs_80p80;
		hereq.color.tag = htole16(UNI_BSS_INFO_BSS_COLOR);
		hereq.color.len = htole16(sizeof(hereq.color));
		hereq.color.enable = (op & IEEE80211_HE_OPERATION_BSS_COLOR_DISABLED) == 0;
		hereq.color.bss_color = (op & IEEE80211_HE_OPERATION_BSS_COLOR_MASK) >>
		    IEEE80211_HE_OPERATION_BSS_COLOR_OFFSET;
		rv = mwx_send_assoc_status(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &hereq, sizeof(hereq));
		MWX_DEV_LOG(sc, "associated BSS HE oper=0x%08x pe=%u rts=%u color=%u/%u rv=%d\n",
		    op, hereq.he.he_pe_duration, le16toh(hereq.he.he_rts_thres),
		    hereq.color.enable, hereq.color.bss_color, rv);
	}
	return rv;
}

/*
 * System sleep. The M.2 card is powered off in S3, so the firmware, the
 * DMA ring registers and the MSI state are gone on wake. Leave the network
 * (deauth while the radio still works), mask interrupts and ignore the
 * hardware until resume().
 */
enum {
	MWX_SYSPM_STEP_NONE = 0,
	MWX_SYSPM_STEP_DRV_OWN = 1,
	MWX_SYSPM_STEP_HIF = 2,
	MWX_SYSPM_STEP_DMA_IDLE = 3,
	MWX_SYSPM_STEP_FW_OWN = 4,
	MWX_SYSPM_STEP_REINIT = 5,
	MWX_SYSPM_STEP_DONE = 6,
};

static int
mwx_mcu_set_hif_suspend(struct mwx_softc *sc, int suspend)
{
	struct {
		struct {
			uint8_t		hif_type;
			uint8_t		pad[3];
		} __packed hdr;
		struct {
			uint16_t	tag;
			uint16_t	len;
			uint8_t		suspend;
			uint8_t		pad[7];
		} __packed hif_suspend;
	} __packed req = {};

	req.hdr.hif_type = 2;
	req.hif_suspend.tag = htole16(0);
	req.hif_suspend.len = htole16(sizeof(req.hif_suspend));
	req.hif_suspend.suspend = suspend ? 1 : 0;
	return mwx_mcu_send_wait(sc, MCU_UNI_CMD_HIF_CTRL, &req, sizeof(req));
}

static IOReturn
mwx_syspm_quiesce_gated(OSObject *, void *arg, void *, void *, void *)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	int rv = mwx_poll(sc, MT_WFDMA0_GLO_CFG, 0,
	    MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
	if (rv != 0)
		sc->sc_syspm_dma_busy = mwx_read(sc, MT_WFDMA0_GLO_CFG) &
		    (MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY);
	mwx_clear(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0);
	mwx_barrier(sc);
	return kIOReturnSuccess;
}

static IOReturn
mwx_syspm_unquiesce_gated(OSObject *, void *arg, void *, void *, void *)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;

	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);
	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, sc->sc_intr_mask);
	mwx_set(sc, MT_MCU2HOST_SW_INT_ENA,
	    MT_MCU_CMD_WAKE_RX_PCIE | MT_MCU_CMD_STOP_DMA |
	    MT_MCU_CMD_STOP_DMA_FW_RELOAD);
	mwx_set(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
	mwx_barrier(sc);
	return kIOReturnSuccess;
}

static IOReturn
mwx_dma_reinit_gated(OSObject *, void *arg, void *, void *, void *)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	int rv = 0;
	if (!(mwx_read(sc, MT_WFDMA_DUMMY_CR) & MT_WFDMA_NEED_REINIT)) {
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
		mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0);
		rv = mwx_dma_reset(sc, 0);
	}
	return rv == 0 ? kIOReturnSuccess : kIOReturnIOError;
}

static int
mwx_dma_reinit_cond(struct mwx_softc *sc)
{
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;
	if (mwx_read(sc, MT_WFDMA_DUMMY_CR) & MT_WFDMA_NEED_REINIT)
		return 0;
	if (sc->sc_ic.ic_if.if_flags & IFF_RUNNING)
		return EBUSY;
	if (!ih || !ih->workloop || !sc->sc_txq.mq_map ||
	    !sc->sc_txmcuq.mq_map || !sc->sc_txfwdlq.mq_map ||
	    !sc->sc_rxq.mq_map || !sc->sc_rxmcuq.mq_map ||
	    !sc->sc_rxfwdlq.mq_map)
		return ENXIO;
	return ih->workloop->runAction(mwx_dma_reinit_gated, ih, sc) ==
	    kIOReturnSuccess ? 0 : EIO;
}

static int
mwx_syspm_run_gated(struct mwx_softc *sc, IOWorkLoop::Action action)
{
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;
	if (!ih || !ih->workloop)
		return ENXIO;
	return ih->workloop->runAction(action, ih, sc) ==
	    kIOReturnSuccess ? 0 : ETIMEDOUT;
}

static int
mwx_sys_suspend(struct mwx_softc *sc)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	int rv;

	if (!sc->sc_fw_loaded || sc->sc_sys_suspended || !sc->sc_memh)
		return 0;
	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_DRV_OWN;
	if ((rv = mwx_ensure_drv_own(sc, "sys_suspend")) != 0)
		return rv;
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_HIF;
	if ((rv = mwx_mcu_set_hif_suspend(sc, 1)) != 0)
		return rv;
	mwx_mcu_set_deep_sleep(sc, 1);
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_DMA_IDLE;
	sc->sc_suspended = 1;
	OSSynchronizeIO();
	(void)mwx_syspm_run_gated(sc, mwx_syspm_quiesce_gated);
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_FW_OWN;
	if ((rv = mwx_mcu_fw_pmctrl(sc)) != 0) {
		/* FW-own handoff failed: restore IRQ, DMA, and HIF state instead of committing suspend. */
		int uq = mwx_syspm_run_gated(sc, mwx_syspm_unquiesce_gated);
		sc->sc_suspended = 0;
		OSSynchronizeIO();
		(void)mwx_mcu_set_deep_sleep(sc, 0);
		int hr = mwx_mcu_set_hif_suspend(sc, 0);
		if (uq != 0 || hr != 0) {
			/* Keep sys_suspended set so the next wake triggers full firmware recovery. */
			sc->sc_sys_suspended = 1;
			OSSynchronizeIO();
			MWX_DEV_LOG(sc, "sys_suspend rollback failed uq=%d hif=%d\n", uq, hr);
		}
		return rv;
	}
	sc->sc_sys_suspended = 1;
	OSSynchronizeIO();
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_DONE;
	return 0;
}

static int
mwx_sys_resume_reload(struct mwx_softc *sc, const char *why)
{
	sc->sc_syspm_fw_reloads++;
	MWX_DEV_LOG(sc, "syspm: %s, reloading firmware misc=0x%08x\n",
	    why, mwx_read(sc, MT_CONN_ON_MISC));
	/* Keep sc_sys_suspended=1 until reload succeeds so a failed wake stays recoverable. */
	sc->sc_suspended = 0;
	OSSynchronizeIO();
	mwx_pci_disable_aspm(sc, sc->sc_tag);
	task_del(sc->sc_nswq, &sc->sc_reset_task);
	timeout_del(&sc->sc_reset_to);
	sc->sc_fw_loaded = 0;
	sc->sc_hard_reset = 1;
	mwx_fullreset_task(sc);
	if (!sc->sc_fw_loaded || sc->sc_dma_resetting ||
	    (mwx_read(sc, MT_CONN_ON_MISC) & MT_TOP_MISC2_FW_N9_RDY) !=
	    MT_TOP_MISC2_FW_N9_RDY) {
		sc->sc_suspended = 1;
		OSSynchronizeIO();
		MWX_DEV_LOG(sc, "syspm: reload failed fw=%d dma_rst=%d misc=0x%08x\n",
		    sc->sc_fw_loaded, sc->sc_dma_resetting, mwx_read(sc, MT_CONN_ON_MISC));
		return EIO;
	}
	sc->sc_sys_suspended = 0;
	OSSynchronizeIO();
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_DONE;
	return 0;
}

static int
mwx_sys_resume(struct mwx_softc *sc)
{
	int rv, rv2;

	if (!sc->sc_sys_suspended && !sc->sc_suspended)
		return 0;
	mwx_pci_disable_aspm(sc, sc->sc_tag);
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_DRV_OWN;
	rv = mwx_ensure_drv_own(sc, "sys_resume");
	if (rv == 0 && (mwx_read(sc, MT_CONN_ON_MISC) & MT_TOP_MISC2_FW_N9_RDY) !=
	    MT_TOP_MISC2_FW_N9_RDY) {
		return mwx_sys_resume_reload(sc, "firmware lost in S3 sleep");
	}
	if (rv == 0) {
		sc->sc_syspm_last_step = MWX_SYSPM_STEP_REINIT;
		if (!(mwx_read(sc, MT_WFDMA_DUMMY_CR) & MT_WFDMA_NEED_REINIT))
			sc->sc_syspm_dma_reinit++;
		rv = mwx_dma_reinit_cond(sc);
	}
	if (rv != 0)
		return mwx_sys_resume_reload(sc, "DMA reinit failed on wake");
	(void)mwx_syspm_run_gated(sc, mwx_syspm_unquiesce_gated);
	/* Keep sc_sys_suspended=1 until HIF resume ACK succeeds so concurrent wakes wait. */
	sc->sc_suspended = 0;
	OSSynchronizeIO();
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_HIF;
	rv2 = mwx_mcu_set_hif_suspend(sc, 0);
	if (rv2 != 0)
		return mwx_sys_resume_reload(sc, "HIF resume failed");
	sc->sc_sys_suspended = 0;
	OSSynchronizeIO();
	sc->sc_syspm_last_step = MWX_SYSPM_STEP_DONE;
	return 0;
}

void
mwx_syspm_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	SInt32 req = sc->sc_syspm_req;
	int rv;

	OSSynchronizeIO();
	if (sc->sc_detaching)
		rv = ENXIO;
	else if (sc->sc_syspm_want) {
		rv = mwx_sys_suspend(sc);
		sc->sc_syspm_suspends++;
	} else {
		rv = mwx_sys_resume(sc);
		sc->sc_syspm_resumes++;
	}
	if (rv != 0) {
		sc->sc_syspm_failures++;
		sc->sc_syspm_last_error = rv;
	}
	sc->sc_syspm_result = rv;
	OSSynchronizeIO();
	sc->sc_syspm_done = req;
}

static bool
mwx_syspm_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		int value = 1;
		PE_parse_boot_argn("amtk_syspm", &value, sizeof(value));
		enabled = value != 0;
	}
	return enabled != 0;
}

IOReturn
MtkMwx::systemPower(bool doSuspend)
{
	if (!com || com->sc_detaching || !com->sc_nswq)
		return kIOReturnNotAttached;
	if (!mwx_syspm_enabled()) {
		if (doSuspend)
			this->suspend();
		else
			this->resume();
		return kIOReturnSuccess;
	}
	if (!doSuspend && !com->sc_sys_suspended && !com->sc_suspended &&
	    com->sc_syspm_done == com->sc_syspm_req)
		return kIOReturnSuccess;
	const int8_t want = doSuspend ? 1 : 0;
	SInt32 requested;
	if (com->sc_syspm_done != com->sc_syspm_req && com->sc_syspm_want == want) {
		/* Share the in-flight transition result instead of racing a duplicate request. */
		requested = com->sc_syspm_req;
	} else {
		com->sc_syspm_want = want;
		OSSynchronizeIO();
		requested = OSIncrementAtomic(&com->sc_syspm_req) + 1;
		task_add(com->sc_nswq, &com->sc_syspm_task);
	}
	for (unsigned i = 0; i < 600; i++) {
		OSSynchronizeIO();
		if (com->sc_syspm_done == requested)
			return com->sc_syspm_result ? kIOReturnIOError : kIOReturnSuccess;
		mwxSleepNsec(com, 0, "mwx-syspm", MSEC_TO_NSEC(10));
		if (com->sc_detaching)
			return kIOReturnNotAttached;
	}
	return kIOReturnTimeout;
}

int
MtkMwx::resetBtSubsystem(uint32_t *devIdOut, uint32_t *btMiscOut,
                          uint32_t *rguWfOut, uint32_t *connV3Out)
{
	struct mwx_softc *sc = com;

	if (sc == NULL || !sc->sc_memh)
		return ENXIO;

	/*
	 * Same sequence as Linux drivers/bluetooth/btmtk.c for MT7921/MT7922,
	 * but reached through the PCIe CONN/HIF remap window instead of USB UHW
	 * control requests. This lets the Wi-Fi driver power-cycle BTSYS before
	 * the BT USB function has enumerated.
	 */
	static constexpr uint32_t kEpRstOpt      = 0x74011890;
	static constexpr uint32_t kEpRstInOut    = 0x00010001;
	static constexpr uint32_t kBtWdtStatus   = 0x740003A0;
	static constexpr uint32_t kBtSubsysRst   = 0x70002610;
	static constexpr uint32_t kUdmaIntStaBt  = 0x74000024;
	static constexpr uint32_t kUdmaIntStaBt1 = 0x74000308;
	static constexpr uint32_t kBtMisc        = 0x70002510;
	static constexpr uint32_t kBtRstDone     = 0x00000100;

	MWX_DEV_LOG(sc, "BT subsys reset start\n");

	/*
	 * btmtksdio_reset_setting() drives the BT reset pin through PINMUX_1
	 * bit 5 + BTSYS_RST_WITH_GPIO (bit 7). That path is only correct for
	 * the SDIO combo, where WiFi and BT share the bus and the BT reset is a
	 * board GPIO. On the USB combo the BT function resets internally; forcing
	 * the pin into GPIO mode disconnects that internal reset and routes it to
	 * an unconnected GPIO, which can hold the BT core permanently in reset and
	 * stops its USB PHY from ever driving D+. So keep the pure-register
	 * btmtk_usb path by default and only run the GPIO pulse when explicitly
	 * requested with -mtkbtgpioreset (e.g. for an SDIO-based board).
	 */
	int wantGpioReset = 0;
	if (PE_parse_boot_argn("-mtkbtgpioreset", &wantGpioReset, sizeof(wantGpioReset)) && wantGpioReset) {
		static constexpr uint32_t kPinmux1  = 0x70005054;
		static constexpr uint32_t kPinGpio  = 0x00000020;
		static constexpr uint32_t kGpioRst  = 0x00000080;
		uint32_t pinmux = mwx_read(sc, kPinmux1);
		mwx_write(sc, kPinmux1, pinmux | kPinGpio);
		uint32_t gpioRst = mwx_read(sc, kBtSubsysRst);
		mwx_write(sc, kBtSubsysRst, gpioRst | kGpioRst);
		IOSleep(50);
		mwx_write(sc, kBtSubsysRst, gpioRst & ~kGpioRst);
		IOSleep(50);
		MWX_DEV_LOG(sc, "BT GPIO reset pulse pinmux=0x%08x btsys=0x%08x\n",
		    pinmux, gpioRst);
	}

	mwx_write(sc, kEpRstOpt, kEpRstInOut);
	(void)mwx_read(sc, kBtWdtStatus);
	/*
	 * xHCI reports kPortStatAddressFailureCount (SET_ADDRESS/EP0 timeouts)
	 * on warm reboot: the BT core drives D+ but its USB device controller
	 * (EP0) never answers control transfers, so enumeration fails 8x and the
	 * port is disabled. The Linux MT7921 else-branch only pulses BTSYS_RST
	 * bit 0 (bus reset), which does not re-run the BT processor. The MT7922
	 * branch additionally sets bits 5|13 (whole-path / processor reset) and
	 * holds them. Try that stronger reset when -mtkbtreset7922 is set.
	 */
	int wantStrong = 0;
	const bool strongReset = PE_parse_boot_argn("-mtkbtreset7922", &wantStrong,
	    sizeof(wantStrong)) && wantStrong;
	const uint32_t rguSet   = strongReset ? 0x00002021U : 0x00000001U;
	const uint32_t rguClear = strongReset ? 0x00002020U : 0x00000000U;
	mwx_write(sc, kBtSubsysRst, rguSet);
	mwx_write(sc, kUdmaIntStaBt, 0xFF);
	(void)mwx_read(sc, kUdmaIntStaBt);
	mwx_write(sc, kUdmaIntStaBt1, 0xFF);
	(void)mwx_read(sc, kUdmaIntStaBt1);
	IOSleep(strongReset ? 100 : 20);
	mwx_write(sc, kBtSubsysRst, rguClear);
	(void)mwx_read(sc, kBtSubsysRst);
	MWX_DEV_LOG(sc, "BT subsys reset mode=%s set=0x%08x clr=0x%08x\n",
	    strongReset ? "strong7922" : "std", rguSet, rguClear);

	int rv = mwx_poll(sc, kBtMisc, kBtRstDone, kBtRstDone, 1000);
	/*
	 * MTK_BT_READ_DEV_ID (0x70010200) is the BT core's device ID register.
	 * A non-zero, non-0xffffffff value means the BT core is powered and its
	 * bus is reachable; 0 means the reset left it dead. Capture the readback
	 * (plus BT_MISC, BTSYS_RST, PINMUX, EP_RST_OPT, RGU, CONN V3) so the
	 * caller can publish it for after-the-fact diagnosis.
	 */
	uint32_t btDevId = mwx_read(sc, 0x70010200);
	uint32_t btMisc  = mwx_read(sc, kBtMisc);
	uint32_t btsysRst = mwx_read(sc, kBtSubsysRst);
	uint32_t pinmux0 = mwx_read(sc, 0x70005050);
	uint32_t pinmux1 = mwx_read(sc, 0x70005054);
	uint32_t epRstOpt = mwx_read(sc, kEpRstOpt);
	uint32_t rguWf    = mwx_read(sc, 0x70002600);
	uint32_t connV3   = mwx_read(sc, 0x70028610);
	if (devIdOut)
		*devIdOut = btDevId;
	if (btMiscOut)
		*btMiscOut = btMisc;
	if (rguWfOut)
		*rguWfOut = rguWf;
	if (connV3Out)
		*connV3Out = connV3;
	MWX_DEV_LOG(sc, "BT subsys reset done rv=%d misc=0x%08x bt_dev_id=0x%08x "
	    "btsys_rst=0x%08x pinmux0=0x%08x pinmux1=0x%08x ep_rst_opt=0x%08x "
	    "rgu_wf=0x%08x conn_v3=0x%08x\n",
	    rv, btMisc, btDevId, btsysRst, pinmux0, pinmux1, epRstOpt, rguWf, connV3);
	return rv;
}

void
MtkMwx::systemPowerStats(uint32_t out[9])
{
	memset(out, 0, sizeof(uint32_t) * 9);
	if (!com)
		return;
	out[0] = com->sc_syspm_suspends;
	out[1] = com->sc_syspm_resumes;
	out[2] = com->sc_syspm_failures;
	out[3] = (uint32_t)com->sc_syspm_last_error;
	out[4] = com->sc_syspm_last_step;
	out[5] = com->sc_syspm_dma_busy;
	out[6] = com->sc_syspm_dma_reinit;
	out[7] = (uint32_t)(com->sc_sys_suspended ? 1 : 0);
	out[8] = com->sc_syspm_fw_reloads;
}

void
MtkMwx::publishHealthDiagnostics()
{
	if (!com || !mwxController())
		return;
	mwxController()->setProperty("MTKWiFiDMAStalls", com->sc_dma_stalls, 32);
	mwxController()->setProperty("MTKWiFiFullResets", com->sc_full_resets, 32);
	mwxController()->setProperty("MTKWiFiFullResetLastReason", com->sc_fullreset_last_reason, 32);
	mwxController()->setProperty("MTKWiFiSEREvents", com->sc_ser_events, 32);
	mwxController()->setProperty("MTKWiFiRxIRQRescues", com->sc_rx_irq_rescues, 32);
	mwxController()->setProperty("MTKWiFiRxDeafResets", com->sc_rx_deaf_resets, 32);
	mwxController()->setProperty("MTKWiFiRxDeafScans", com->sc_rx_deaf_scans, 32);
	mwxController()->setProperty("MTKWiFiRxNormalPackets", com->sc_rx_pkt_normal, 32);
	mwxController()->setProperty("MTKWiFiRxNormalMCUPackets", com->sc_rx_pkt_normal_mcu, 32);
	mwxController()->setProperty("MTKWiFiRxFillFail", com->sc_rx_fill_fail, 32);
    if (com->sc_rx_fill_fail != com->sc_rx_published_drops) {
        const auto &d = com->sc_rx_drops;
        char detail[288];
        const auto known = d.hdrTrans + d.fcs + d.icv + d.shortFrame + d.band + d.amsduErr +
            d.maxLen + d.tkip + d.amsduNoQos + d.amsduShort + d.amsduSublen;
        snprintf(detail, sizeof(detail), "hdr-trans=%u fcs=%u icv=%u short=%u band=%u amsduErr=%u amsduErrU2m=%u "
                 "maxLen=%u tkip=%u amsduNoQos=%u amsduShort=%u amsduSublen=%u other=%u",
                 d.hdrTrans, d.fcs, d.icv, d.shortFrame, d.band, d.amsduErr, d.amsduErrU2m, d.maxLen, d.tkip,
                 d.amsduNoQos, d.amsduShort, d.amsduSublen, com->sc_rx_fill_fail - known);
        mwxController()->setProperty("MTKWiFiRxFillFailDetail", detail);
        com->sc_rx_published_drops = com->sc_rx_fill_fail;
    }
	mwxController()->setProperty("MTKWiFiMCUTimeouts", com->sc_mcu_timeouts, 32);
	mwxController()->setProperty("MTKWiFiLastMCUCmd", com->sc_last_mcu_cmd, 32);
	mwxController()->setProperty("MTKWiFiAutoResetEnabled",
	    (com->sc_knobs & MWX_KNOB_AUTORESET) != 0);
}

void
MtkMwx::suspend()
{
	struct mwx_softc *sc = com;
	struct ifnet *ifp;

	if (sc == NULL || sc->sc_suspended)
		return;
	ifp = &sc->sc_ic.ic_if;
	MWX_DEV_LOG(sc, "suspend flags=0x%x fw_loaded=%d\n", ifp->if_flags,
	    sc->sc_fw_loaded);
#if defined(MTK_AWDL_HAL)
	if (!mwx_offchan_stop_barrier(sc)) { sc->sc_offchan_suspend = true; return; }
#endif
	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);
	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	sc->sc_suspended = 1;
}

/*
 * System wake: take the chip back from the firmware (with the same WFSYS
 * reset / PCIe FLR fallback as attach), then reload the firmware through
 * the hard reset task (the DMA stall recovery path). An interface that was
 * up is brought up again by that task; one the front end took down (the
 * native Wi-Fi interface) is initialized when it is enabled again.
 */
void
MtkMwx::resume()
{
	struct mwx_softc *sc = com;

	if (sc == NULL || !sc->sc_suspended)
		return;
	MWX_DEV_LOG(sc, "resume lpctl=0x%08x\n", mwx_read(sc, MT_CONN_ON_LPCTL));
	mwx_ensure_drv_own(sc, "resume");
	mwx_pci_disable_aspm(sc, sc->sc_tag);
	mwx_set(sc, MT_MCU2HOST_SW_INT_ENA,
	    MT_MCU_CMD_WAKE_RX_PCIE | MT_MCU_CMD_STOP_DMA |
	    MT_MCU_CMD_STOP_DMA_FW_RELOAD);
	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);
	sc->sc_fw_loaded = 0;
	sc->sc_suspended = 0;
	sc->sc_hard_reset = 1;
	mwx_reset(sc);
	MWX_DEV_LOG(sc, "resume: firmware reload scheduled\n");
}

#if defined(MTK_AWDL_HAL)
// Peer MCU requests run off the packet submission path. The workloop gate
// protects the slot and TXWI accounting, and the busy flag spans MCU sleeps.
static bool
mwx_awdl_peer_radio_ready(struct mwx_softc *sc)
{
	return sc->sc_fw_loaded && sc->sc_memh && !sc->sc_suspended;
}

static bool
mwx_awdl_he_station(const MwxAwdlPeer::HeCapabilities &caps, uint8_t ch, MwxAwdlPeer::ChannelWidth width,
    uint8_t streams, uint16_t localTxMcs, MwxAwdlPeer::HeStation &records, uint8_t &fixedMcs)
{
	const bool twoStreams = streams >= 2;
	const uint16_t mcs = yy_he_mcs_and(caps.rxMcs, localTxMcs)
	    | (twoStreams ? 0xfff0 : 0xfffc);
	if ((mcs & 3) == 3) return false;
	auto &v1 = records.v1;
	auto &v2 = records.v2;
	v1.tag = htole16(STA_REC_HE);
	v1.len = htole16(sizeof(v1));
	v2.tag = htole16(STA_REC_HE_V2);
	v2.len = htole16(sizeof(v2));
	memcpy(v2.he_mac_cap, caps.mac, sizeof(v2.he_mac_cap));
	memcpy(v2.he_phy_cap, caps.phy, sizeof(v2.he_phy_cap));
	const uint8_t wideBit = ch >= 36 ? IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G :
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G;
	const uint8_t ru = ch >= 36 ? IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_5G :
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_2G;
	v2.he_phy_cap[0] &= ru | (width.code ? wideBit : 0);
	// Strip RX STBC <=80 MHz as well: Connac2 LMAC silently drops STBC TX rates on HW_BSSID_1.
	v2.he_phy_cap[2] &= ~IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ;
	v2.he_phy_cap[7] &= ~(IEEE80211_HE_PHY_CAP7_STBC_TX_ABOVE_80MHZ |
	    IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ);
	mwx_fill_sta_he_caps(&v1, v2.he_mac_cap, v2.he_phy_cap);
	v2.pkt_ext = v1.pkt_ext;
	v1.max_nss_mcs[0] = v2.max_nss_mcs[0] = htole16(mcs);
	for (unsigned i = 1; i < CMD_HE_MCS_BW_NUM; ++i)
		v1.max_nss_mcs[i] = v2.max_nss_mcs[i] = htole16(0xffff);
	const uint8_t bw = v2.he_phy_cap[0] & wideBit ? width.code : CMD_CBW_20MHZ;
	const uint8_t nss2 = (mcs >> 2) & 3;
	records.opmode = bw | (nss2 != 3 ? 0x10 : 0);
	fixedMcs = ch >= 36 && bw == width.code && (le32toh(v1.he_cap) & STA_REC_HE_CAP_LDPC) &&
	    (nss2 == 1 || nss2 == 2) ? (nss2 == 2 ? 11 : 9) : 0;
	return true;
}

static inline bool
mwx_read_wtbl_lmac(struct mwx_softc *sc, uint16_t wcid, uint32_t *out, unsigned count)
{
	if (!sc || !out || count == 0 || count > 32 || wcid >= 128 ||
	    !mwx_awdl_peer_radio_ready(sc) || sc->sc_detaching ||
	    sc->sc_resetting || sc->sc_hard_reset)
		return false;
	const uint32_t oldWducr = mwx_read(sc, MT_WTBLON_TOP_WDUCR);
	const bool changed = (oldWducr & MT_WTBLON_TOP_WDUCR_GROUP) != 0;
	if (changed)
		mwx_write(sc, MT_WTBLON_TOP_WDUCR, oldWducr & ~MT_WTBLON_TOP_WDUCR_GROUP);
	for (unsigned dw = 0; dw < count; ++dw) {
		const uint32_t addr = MT_WTBL_BASE | ((uint32_t(wcid) & 0x7fu) << 8) | (dw << 2);
		out[dw] = mwx_read(sc, addr);
	}
	if (changed)
		mwx_write(sc, MT_WTBLON_TOP_WDUCR, oldWducr);
	return true;
}

static inline bool
mwx_patch_wtbl_lmac(struct mwx_softc *sc, uint16_t wcid, uint8_t dw,
    uint32_t mask, uint32_t val, uint32_t &oldVal, uint32_t &newVal)
{
	if (!sc || wcid != MwxAwdlPeer::wcid || dw >= 32 || mask == 0 ||
	    !mwx_awdl_peer_radio_ready(sc) || sc->sc_detaching ||
	    sc->sc_resetting || sc->sc_hard_reset)
		return false;
	const uint32_t oldWducr = mwx_read(sc, MT_WTBLON_TOP_WDUCR);
	const bool changed = (oldWducr & MT_WTBLON_TOP_WDUCR_GROUP) != 0;
	if (changed)
		mwx_write(sc, MT_WTBLON_TOP_WDUCR, oldWducr & ~MT_WTBLON_TOP_WDUCR_GROUP);
	const uint32_t addr = MT_WTBL_BASE | ((uint32_t(wcid) & 0x7fu) << 8) | (uint32_t(dw) << 2);
	oldVal = mwx_read(sc, addr);
	const uint32_t target = (oldVal & ~mask) | (val & mask);
	mwx_write(sc, addr, target);
	newVal = mwx_read(sc, addr);
	if (changed)
		mwx_write(sc, MT_WTBLON_TOP_WDUCR, oldWducr);
	return true;
}

struct MwxAwdlPeerFirmware {
	struct mwx_softc *sc;

	bool canInstall(uint8_t channel) const {
		if (!channel || !mwx_awdl_peer_radio_ready(sc) || !sc->sc_awdl_dev_active ||
		    sc->sc_detaching || sc->sc_resetting || sc->sc_stopping || sc->sc_hard_reset ||
		    sc->sc_awdl_peer_quarantined || !sc->sc_awdl_want_dev ||
		    !(sc->sc_ic.ic_if.if_flags & IFF_RUNNING) ||
		    sc->sc_ns_state != sc->sc_ic.ic_state ||
		    (sc->sc_flags & (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN)) ||
		    sc->sc_offchan_bgscan)
			return false;
		if (sc->sc_offchan.phase == Phase::Home)
			return channel == sc->sc_awdl_tx_channel;
		return sc->sc_offchan.phase == Phase::Away && !sc->sc_offchan.cancelled &&
		    channel == sc->sc_offchan.away && mwx_now_us() + 5000ULL <= sc->sc_offchan.visitEnd;
	}

	uint32_t drain(uint32_t &inFlight) const {
		for (unsigned attempt = 0; inFlight && attempt < 25; ++attempt)
			tsleep_nsec(&inFlight, 0, "awdlpeerdrain", MSEC_TO_NSEC(10));
		return inFlight ? ETIMEDOUT : 0;
	}

	uint32_t station(const uint8_t *mac, uint8_t channel, MwxAwdlPeer::StationUpdate update, MwxAwdlPeer::ChannelWidth width = {}) const {
		if (!mwx_awdl_peer_radio_ready(sc))
			return EIO;
		uint8_t request[MwxAwdlPeer::staRequestMax];
		const size_t len = MwxAwdlPeer::buildStationRequest(request, mac, channel,
		    sc->sc_capa.num_streams >= 2, update, width, sc->sc_awdl_station_config);
		using MwxAwdlPeer::StationUpdate;
		const char *step = update == StationUpdate::Create ? "sta-create" :
		    update == StationUpdate::Associate ? "sta-associate" : "sta-remove";
		return mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, request, len, step);
	}

	void declineHe(const uint8_t *mac, uint8_t channel, const char *step, uint32_t error, bool once = false) const {
		auto &he = sc->sc_awdl_he;
		if (!he.fallback(mac, channel))
			IOLog("MTK AWDL: HE %s failed on channel %u (0x%x), using legacy peer profile\n",
			    step, channel, error);
		memcpy(he.fallbackMac, mac, sizeof(he.fallbackMac));
		he.fallbackChannel = channel;
		he.fallbackOnce = once;
	}

	uint32_t bss(const uint8_t *mac, uint8_t channel, bool enable) const {
		if (!mwx_awdl_peer_radio_ready(sc))
			return EIO;
		auto &he = sc->sc_awdl_he;
		he.active = he.ready = he.requested = false;
		he.fixedMcs = 0;
		const auto &cfg = sc->sc_awdl_station_config;
		const uint8_t *bssid = cfg.apRole ? sc->sc_awdl_mac : mac;
		const bool axChan = channel == sc->sc_awdl_tx_channel ||
		    (sc->sc_offchan.phase == Phase::Away && channel == sc->sc_offchan.away &&
		     sc->sc_offchan.normalSwitch && channel >= 36);
		const bool ax = enable && axChan &&
		    he.enabled && (sc->sc_ic.ic_caps & IEEE80211_C_HE) &&
		    !he.fallback(mac, channel);
		if (enable && he.fallbackOnce && he.fallback(mac, channel)) {
			he.fallbackChannel = 0;
			he.fallbackOnce = false;
		}
		auto request = MwxAwdlPeer::makeBssRequest(bssid, channel, sc->sc_vif.wmm_idx, enable, cfg, ax);
		bool rejected;
		const auto error = mwx_awdl_send_command(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &request, sizeof(request),
		    enable ? "bss-add" : "bss-remove", &rejected);
		if (ax && (rejected || error == ETIMEDOUT)) {
			declineHe(mac, channel, "basic", error, !rejected);
			if (rejected && canInstall(channel)) {
				request = MwxAwdlPeer::makeBssRequest(bssid, channel, sc->sc_vif.wmm_idx, true, cfg, false);
				return mwx_awdl_send_command(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &request, sizeof(request), "bss-add");
			}
		}
		he.requested = ax && !error;
		return error;
	}

	uint32_t applyRaFixed(uint8_t channel, MwxAwdlPeer::ChannelWidth width) const {
		if (!mwx_awdl_peer_radio_ready(sc))
			return EIO;
		const uint8_t mode = sc->sc_awdl_station_config.raFixed;
		if (!mode)
			return 0;
		auto req = MwxAwdlPeer::makeRaFixedRequest(channel,
		    sc->sc_capa.num_streams >= 2, width, mode);
		const uint32_t cmd = mode == 4 ? MCU_EXT_CMD_STA_REC_UPDATE : MCU_UNI_CMD_STA_REC_UPDATE;
		return mwx_awdl_send_command(sc, cmd, &req, sizeof(req), "sta-ra-fixed");
	}

	uint32_t rlm(uint8_t channel, MwxAwdlPeer::ChannelWidth width) const {
		if (!mwx_awdl_peer_radio_ready(sc))
			return EIO;
		auto request = MwxAwdlPeer::makeRlmRequest(channel,
		    sc->sc_capa.num_streams, sc->sc_capa.antenna_mask, width, sc->sc_awdl_station_config);
		auto error = mwx_awdl_send_command(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &request, sizeof(request), "bss-rlm");
		auto &he = sc->sc_awdl_he;
		if (error || !he.requested || !canInstall(channel)) return error;
		auto basic = MwxAwdlPeer::makeHeBss(sc->sc_ic.ic_he_mcs_nss_supp.tx_mcs_80);
		const char *step = "bss-he";
		bool rejected;
		error = mwx_awdl_send_command(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &basic, sizeof(basic), step, &rejected);
		if (!error && canInstall(channel)) {
			auto color = MwxAwdlPeer::makeHeColor();
			step = "bss-color";
			error = mwx_awdl_send_command(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &color, sizeof(color), step, &rejected);
			he.ready = !error;
		}
		if (error && (rejected || error == ETIMEDOUT)) {
			const auto *mac = sc->sc_awdl_peer.mac;
			declineHe(mac, channel, step, error, !rejected);
			if (rejected && canInstall(channel)) {
				error = bss(mac, channel, true);
				if (!error && canInstall(channel))
					error = mwx_awdl_send_command(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &request,
					    sizeof(request), "bss-rlm");
			}
		}
		return error;
	}
	// Update the associated WCID in place so existing BA sessions survive a late HE advertisement.
	void upgradeHe() const {
		auto &he = sc->sc_awdl_he;
		const auto &peer = sc->sc_awdl_peer;
		const auto ch = peer.channel;
		if (!he.enabled || !he.ready || he.active || !peer.active || !canInstall(ch) ||
		    !he.seen(peer.mac, ch) || he.fallback(peer.mac, ch))
			return;
		MwxAwdlPeer::HeStation records{};
		uint8_t fixedMcs;
		if (!mwx_awdl_he_station(he.caps, ch, peer.width, sc->sc_capa.num_streams,
		    le16toh(sc->sc_ic.ic_he_mcs_nss_supp.tx_mcs_80), records, fixedMcs)) return;
		uint8_t request[MwxAwdlPeer::staRequestMax];
		const size_t len = MwxAwdlPeer::buildStationRequest(request, peer.mac, ch, sc->sc_capa.num_streams >= 2,
		    MwxAwdlPeer::StationUpdate::Associate, peer.width, sc->sc_awdl_station_config, &records);
		bool rejected;
		const auto error = mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, request, len, "sta-he", &rejected);
		if (!peer.active || !canInstall(ch)) return;
		if (error) {
			if (rejected) {
				declineHe(peer.mac, ch, "station", error);
				(void)station(peer.mac, ch, MwxAwdlPeer::StationUpdate::Associate, peer.width);
			}
			return;
		}
		he.active = true;
		he.fixedMcs = fixedMcs;
		IOLog("MTK AWDL: peer WCID %u upgraded to Wi-Fi 6 HE (bw=%u fixedMcs=%u)\n",
		    unsigned(MwxAwdlPeer::wcid), unsigned(peer.width.mhz()), unsigned(fixedMcs));
	}

	uint32_t programBa(MwxAwdlPeer::TxBa &ba, bool enable, uint8_t activeChannel = 0) const {
		if (!mwx_awdl_peer_radio_ready(sc))
			return EIO;
		const uint8_t tid = &ba == &sc->sc_awdl_peer.llw.tx ? 7 : 0;
		auto wtbl = MwxAwdlPeer::makeWtblBa(ba.ssn, ba.window, enable, tid);
		auto sta = MwxAwdlPeer::makeStaBa(ba.ssn, ba.window, enable, tid, false, ba.amsdu);
		const auto wtblError = mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE,
		    &wtbl, sizeof(wtbl),
		    enable ? "tx-ba-wtbl-add" : "tx-ba-wtbl-remove");
		if (wtblError)
			return wtblError;
		const uint8_t checkChan = activeChannel ? activeChannel : sc->sc_awdl_peer.channel;
		if (enable && (!ba.accepted() || !sc->sc_awdl_peer.active ||
		    !canInstall(checkChan)))
			return ECANCELED;
		return mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, &sta, sizeof(sta),
		    enable ? "tx-ba-sta-add" : "tx-ba-sta-remove");
	}

	uint32_t clearBa(MwxAwdlPeer::TxBa &ba) const {
		const auto error = programBa(ba, false);
		if (!error) {
			ba.firmwareMayExist = false;
			if (ba.hardwareSequence) {
				ba.hardwareSequence = false;
				ba.nextSequence = (ba.nextSequence + MtkAwdl::baWindow) & 0xfff;
			}
		}
		return error;
	}

	uint32_t programRxBa(MwxAwdlPeer::RxBa &ba, const uint8_t *mac, bool enable, uint8_t activeChannel = 0) const {
		if (!mwx_awdl_peer_radio_ready(sc))
			return EIO;
		auto wtbl = MwxAwdlPeer::makeWtblBa(ba.ssn, ba.window, enable, ba.tid, mac);
		auto sta = MwxAwdlPeer::makeStaBa(ba.ssn, ba.window, enable, ba.tid, true);
		// Recipient WTBL_BA resets the peer/TID scoreboard. Disable STA
		// reception before resetting it during teardown.
		if (!enable) {
			const auto error = mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, &sta, sizeof(sta),
			    "rx-ba-sta-remove");
			if (error)
				return error;
			return mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, &wtbl, sizeof(wtbl),
			    "rx-ba-wtbl-remove");
		}
		const auto error = mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, &wtbl, sizeof(wtbl),
		    "rx-ba-wtbl-add");
		if (error) {
			if (error == 0xc00000bbU || error == EOPNOTSUPP) {
				// Explicit unsupported reply to the first command. No RX STA
				// agreement was installed and this WCID can still carry data.
				ba.firmwareMayExist = false;
				ba.unsupported = true;
			}
			return error;
		}
		const uint8_t checkChan = activeChannel ? activeChannel : sc->sc_awdl_peer.channel;
		if (ba.stopping || !sc->sc_awdl_peer.active || !canInstall(checkChan))
			return ECANCELED;
		return mwx_awdl_send_command(sc, MCU_UNI_CMD_STA_REC_UPDATE, &sta, sizeof(sta),
		    "rx-ba-sta-add");
	}

	void finishRxBa(uint8_t tid, uint8_t channel) const {
		auto *device = sc;
		sc->sc_awdl_reorder[tid].finish([device, channel](const MtkAwdl::ReorderEntry<mbuf_t> &entry) {
			mwx_awdl_rx_deliver(device, entry.packet, entry.channel ? entry.channel : channel, entry.rxTimeUS);
		});
	}

	uint32_t clearRxBa(MwxAwdlPeer::RxBa &ba, const uint8_t *mac) const {
		ba.active = false;
		mwx_awdl_amsdu_drop_tid(sc, ba.tid);
		sc->sc_awdl_reorder[ba.tid].clear([](const MtkAwdl::ReorderEntry<mbuf_t> &entry) {
			mwx_awdl_rx_free_chain(entry.packet);
		});
		const auto error = programRxBa(ba, mac, false);
		if (!error)
			ba.firmwareMayExist = false;
		return error;
	}

};

static void
mwx_awdl_peer_unlock(struct mwx_softc *sc)
{
	sc->sc_awdl_peer_busy = false;
	wakeup(&sc->sc_awdl_peer_busy);
}

static void
mwx_awdl_peer_error(struct mwx_softc *sc, MwxAwdlPeer::Failure failure)
{
	if (failure.step == MwxAwdlPeer::FailStep::BaRemove) {
		++sc->sc_awdl_completions.peerBaErrors;
		sc->sc_awdl_completions.peerBaLastError = failure.code;
	}
	++sc->sc_awdl_peer_errors;
	sc->sc_awdl_peer_retry_us = mwx_now_us() + awdlPeerRetryUS;
	const auto previous = sc->sc_awdl_peer_last_failure;
	if (previous.step != failure.step || previous.code != failure.code)
		IOLog("MTK AWDL: peer WCID %u step=%u err=%d\n",
		    unsigned(MwxAwdlPeer::wcid), unsigned(failure.step), int32_t(failure.code));
	sc->sc_awdl_peer_last_failure = failure;
}

static void
mwx_awdl_diag_observe_action(struct mwx_softc *sc, struct mbuf *m, uint8_t ch)
{
	auto &d = sc->sc_awdl_he_diag;
	++d.total;
	if (!ch || ch != sc->sc_awdl_tx_channel) {
		++d.chanMismatch;
		return;
	}
	if (mbuf_len(m) != mbuf_pkthdr_len(m) || mbuf_len(m) < 40) {
		++d.fragOrShort;
		return;
	}
	const uint8_t *frame = mtod(m, const uint8_t *);
	const size_t rawLen = mbuf_len(m);
	const uint8_t *mac = frame + 10;
	if (!MwxAwdlPeer::validPeerMac(mac) || !memcmp(mac, sc->sc_awdl_mac, 6))
		return;
	const auto &peer = sc->sc_awdl_peer;
	const bool isActivePeer = peer.active && peer.channel == ch && !memcmp(mac, peer.mac, 6);
	if (((peer.active || (sc->sc_awdl_peer_busy && peer.bssMayExist)) &&
	     (peer.channel != ch || memcmp(mac, peer.mac, 6))) ||
	    (sc->sc_awdl_peer_requested_channel && memcmp(mac, sc->sc_awdl_peer_requested, 6)))
		++d.peerFiltered;
	if (rawLen > MtkAwdl::maximumFrameLength)
		return;
	MwxAwdlPeer::HeCapabilities heTest{};
	if (MwxAwdlPeer::readHeCapabilities(frame, rawLen, heTest))
		++d.heFound;
	size_t len = rawLen;
	ItlAWDL::ActionFrame action{};
	auto pr = ItlAWDL::parseAction(frame, len, &action);
	if (pr != ItlAWDL::ParseResult::Valid) {
		if (len >= 44 && MtkAwdl::hasFcs(frame, len))
			len -= 4;
		len = ItlAWDL::trimZeroPadding(frame, len);
		pr = ItlAWDL::parseAction(frame, len, &action);
	}
	if (pr != ItlAWDL::ParseResult::Valid)
		++d.parseFail;
	else if (!action.hasSync)
		++d.noSync;

	const uint8_t ver = frame[29];
	const uint8_t sub = frame[30];
	bool hasTlv17 = false;
	uint16_t tlvCount = 0;

	// Walk TLVs cleanly, count TLV 17 / inner IE failures, and scan for Ext IE 255/35 anywhere.
	for (size_t off = 40; off + 3 <= len;) {
		const uint8_t t = frame[off];
		const size_t sz = ItlAWDL::read16(frame + off + 1);
		const uint8_t *p = frame + off + 3;
		if (sz > len - off - 3)
			break;
		++tlvCount;
		if (t == 17) {
			hasTlv17 = true;
			++d.tlv17Seen;
			bool badIe = false;
			for (size_t i = 0; i < sz;) {
				if (sz - i < 2 || p[i + 1] > sz - i - 2) {
					badIe = true;
					break;
				}
				i += 2 + p[i + 1];
			}
			if (badIe)
				++d.tlv17BadIe;
			const uint16_t score = uint16_t((isActivePeer ? 0x8000u : 0u) | (sz > 0x7fffu ? 0x7fffu : sz));
			if (score > d.tlv17Score) {
				d.tlv17Score = score;
				int pos = snprintf(d.tlv17, sizeof(d.tlv17),
				    "sub=%u ch=%u mac=%02x:%02x:%02x:%02x:%02x:%02x len=%zu badIe=%u hex=",
				    unsigned(sub), unsigned(ch), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
				    sz, unsigned(badIe));
				const size_t dumpBytes = sz < 64 ? sz : 64;
				for (size_t k = 0; k < dumpBytes && pos > 0 && size_t(pos) + 3 < sizeof(d.tlv17); ++k)
					pos += snprintf(d.tlv17 + pos, sizeof(d.tlv17) - size_t(pos), "%02x", p[k]);
			}
		} else if (t == 7 || t == 12 || t == 18) {
			uint16_t &scSlot = (t == 7) ? d.tlv7Score : (t == 12) ? d.tlv12Score : d.tlv18Score;
			char *dst = (t == 7) ? d.tlv7 : (t == 12) ? d.tlv12 : d.tlv18;
			const size_t dstCap = (t == 7) ? sizeof(d.tlv7) : (t == 12) ? sizeof(d.tlv12) : sizeof(d.tlv18);
			const uint16_t score = uint16_t((isActivePeer ? 0x8000u : 0u) | (sz > 0x7fffu ? 0x7fffu : sz));
			if (score > scSlot) {
				scSlot = score;
				int pos = snprintf(dst, dstCap, "len=%zu hex=", sz);
				const size_t maxBytes = (t == 7) ? 24 : 64;
				const size_t dumpBytes = sz < maxBytes ? sz : maxBytes;
				for (size_t k = 0; k < dumpBytes && pos > 0 && size_t(pos) + 3 < dstCap; ++k)
					pos += snprintf(dst + pos, dstCap - size_t(pos), "%02x", p[k]);
			}
		}
		if (d.ext35[0] == '\0') {
			for (size_t k = 0; k + 3 <= sz; ++k) {
				if (p[k] == 255 && p[k + 1] >= 22 && p[k + 2] == 35) {
					int pos = snprintf(d.ext35, sizeof(d.ext35),
					    "sub=%u tlv=%u tlvLen=%zu off=%zu ieLen=%u hex=",
					    unsigned(sub), unsigned(t), sz, k, unsigned(p[k + 1]));
					const size_t avail = sz - k;
					const size_t dumpBytes = avail < 32 ? avail : 32;
					for (size_t j = 0; j < dumpBytes && pos > 0 && size_t(pos) + 3 < sizeof(d.ext35); ++j)
						pos += snprintf(d.ext35 + pos, sizeof(d.ext35) - size_t(pos), "%02x", p[k + j]);
					break;
				}
			}
		}
		off += 3 + sz;
	}

	uint16_t &slotScore = (sub == 0) ? d.psfScore : d.mifScore;
	char *slotBuf = (sub == 0) ? d.psf : d.mif;
	constexpr size_t slotCap = sizeof(d.psf);
	const uint16_t score = uint16_t((isActivePeer ? 0x8000u : 0u) |
	    (hasTlv17 ? 0x4000u : 0u) | (len > 0x3fffu ? 0x3fffu : len));
	if (score > slotScore) {
		slotScore = score;
		int pos = snprintf(slotBuf, slotCap,
		    "sub=%u v=0x%02x ch=%u mac=%02x:%02x:%02x:%02x:%02x:%02x len=%zu/%zu sync=%u pr=%u n=%u tlvs=",
		    unsigned(sub), unsigned(ver), unsigned(ch),
		    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
		    rawLen, len, unsigned(action.hasSync), unsigned(pr), unsigned(tlvCount));
		for (size_t off = 40; off + 3 <= len && pos > 0 && size_t(pos) + 8 < slotCap;) {
			const uint8_t t = frame[off];
			const size_t sz = ItlAWDL::read16(frame + off + 1);
			if (sz > len - off - 3) {
				pos += snprintf(slotBuf + pos, slotCap - size_t(pos), "TRUNC(%u:%zu)", unsigned(t), sz);
				break;
			}
			pos += snprintf(slotBuf + pos, slotCap - size_t(pos), "%s%u:%zu",
			    off == 40 ? "" : ",", unsigned(t), sz);
			off += 3 + sz;
		}
	}
}

static void
mwx_awdl_observe_he(struct mwx_softc *sc, struct mbuf *m, uint8_t ch)
{
	if (!ch || ch != sc->sc_awdl_tx_channel || mbuf_len(m) != mbuf_pkthdr_len(m) || mbuf_len(m) < 40)
		return;
	auto &he = sc->sc_awdl_he;
	const auto &peer = sc->sc_awdl_peer;
	const uint8_t *frame = mtod(m, const uint8_t *);
	const uint8_t *mac = frame + 10;
	if (!MwxAwdlPeer::validPeerMac(mac) || !memcmp(mac, sc->sc_awdl_mac, 6)) return;
	if ((peer.active || (sc->sc_awdl_peer_busy && peer.bssMayExist)) &&
	    (peer.channel != ch || memcmp(mac, peer.mac, 6))) return;
	if (sc->sc_awdl_peer_requested_channel && memcmp(mac, sc->sc_awdl_peer_requested, 6)) return;
	if (!he.seen(mac, ch)) {
		MwxAwdlPeer::HeCapabilities caps{};
		if (!MwxAwdlPeer::readHeCapabilities(frame, mbuf_len(m), caps)) return;
		memcpy(he.observedMac, mac, 6);
		he.observedChannel = ch;
		he.caps = caps;
	}
	if (he.ready && !he.active && peer.matches(mac, ch) && !he.fallback(mac, ch) &&
	    !sc->sc_awdl_peer_busy && !mwx_awdl_retry_pending(sc)) {
		memcpy(sc->sc_awdl_peer_requested, mac, 6);
		sc->sc_awdl_peer_requested_channel = ch;
		task_add(sc->sc_nswq, &sc->sc_awdl_peer_task);
	}
}

static void
mwx_awdl_send_peer_delba(struct mwx_softc *sc, uint8_t targetChannel = 0)
{
	const auto &slot = sc->sc_awdl_peer;
	if (!sc->sc_awdl_dev_active || !slot.active || !mwx_awdl_peer_radio_ready(sc))
		return;
	const auto &visit = sc->sc_offchan;
	uint8_t delbaChan = 0;
	if (visit.phase == Phase::Away && !visit.cancelled)
		delbaChan = visit.away;
	else if (visit.phase != Phase::Home)
		return;
	auto *node = sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss ?
	    sc->sc_ic.ic_bss : &sc->sc_vif.vif_mn.ni;
	const auto now = mwx_now_us();
	for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid) {
		if (slot.rxBa[tid].active || slot.rxBa[tid].firmwareMayExist) {
			uint8_t delba[MtkAwdl::baDelbaLength];
			MtkAwdl::buildRecipientDelba(delba, sc->sc_awdl_mac, slot.mac, tid,
			    slot.rxBa[tid].pendingRequest.peerBssid);
			(void)mwx_awdl_ba_send(sc, node, delba, sizeof(delba), delbaChan);
			sc->sc_awdl_completions.baTrace.log(now, "RDELTX", tid, slot.channel, targetChannel);
		}
	}
	if (visit.phase==Phase::Home && sc->sc_awdl_tx_channel==slot.llw.channel &&
	    (slot.llw.tx.active() || slot.llw.tx.requested() || slot.llw.tx.sendDelba)) {
		uint8_t delba[MtkAwdl::baDelbaLength];
		MtkAwdl::buildDelba(delba,sc->sc_awdl_mac,slot.mac,7);
		if (!mwx_awdl_ba_send(sc,node,delba,sizeof(delba),delbaChan))
			++sc->sc_awdl_completions.llwBa.delTx;
	}
	if (slot.ba.active()) {
		uint8_t delba[MtkAwdl::baDelbaLength];
		MtkAwdl::buildDelba(delba, sc->sc_awdl_mac, slot.mac);
		(void)mwx_awdl_ba_send(sc, node, delba, sizeof(delba), delbaChan);
		sc->sc_awdl_completions.baTrace.log(now, "TDELTX", slot.channel, targetChannel);
	}
}

static void
mwx_awdl_request_peer(struct mwx_softc *sc, const uint8_t *mac, uint8_t channel)
{
	const uint8_t desiredWidth = channel == sc->sc_awdl_tx_channel ? sc->sc_awdl_width.code :
	    (sc->sc_offchan.phase == Phase::Away && channel == sc->sc_offchan.away && sc->sc_offchan.awayCenter) ?
	    sc->sc_offchan.awayWidth : uint8_t(CMD_CBW_20MHZ);
	if (!MwxAwdlPeer::validPeerMac(mac) || IEEE80211_ADDR_EQ(mac, sc->sc_awdl_mac) ||
	    sc->sc_awdl_peer.usableOnChannel(mac, channel, sc->sc_offchan.enabled,
	        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code, desiredWidth))
		return;
	MwxAwdlPeerFirmware firmware{sc};
	const uint64_t nowUS = mwx_now_us();
	if (sc->sc_offchan.phase == Phase::Away && nowUS + 15000ULL > sc->sc_offchan.visitEnd)
		return;
	if (sc->sc_offchan.hasOwner && !sc->sc_offchan.matchesOwner(mac))
		return;
	const bool samePeer = sc->sc_awdl_peer.matchesPeer(mac);
	const bool existingChannelLive =
	    sc->sc_offchan.sessionMode == MtkAwdl::SessionMode::OffChannelSession
	        ? (sc->sc_offchan.enabled && sc->sc_offchan.accepts(sc->sc_awdl_peer.channel))
	        : (sc->sc_awdl_peer.channel == sc->sc_awdl_tx_channel);
	if (sc->sc_awdl_peer_busy || !firmware.canInstall(channel) ||
	    (!samePeer && (sc->sc_awdl_peer.stickyForOtherPeer(channel, nowUS) ||
	                   (existingChannelLive && sc->sc_awdl_peer.hasRecentTraffic(nowUS)))) ||
	    nowUS < sc->sc_awdl_peer_retry_us)
		return;

	const auto *ap = sc->sc_ic.ic_state == IEEE80211_S_RUN ? sc->sc_ic.ic_bss : nullptr;
	const auto &vif = sc->sc_vif;
	const uint16_t apWcid = ap ? reinterpret_cast<const struct mwx_node *>(ap)->wcid : 0;
	const bool sameMac = ap && IEEE80211_ADDR_EQ(mac, ap->ni_macaddr);
	if (MwxAwdlPeer::slotConflict(vif.idx, vif.omac_idx, vif.vif_mn.wcid, apWcid) || sameMac) {
		const auto previous = sc->sc_awdl_peer_last_failure;
		if (previous.step != MwxAwdlPeer::FailStep::GuardConflict || previous.code != EBUSY)
			IOLog("MTK AWDL: peer guard bss=%u omac=%u vif_wcid=%u ap_wcid=%u same_mac=%u\n",
			    unsigned(vif.idx), unsigned(vif.omac_idx), unsigned(vif.vif_mn.wcid),
			    unsigned(apWcid), unsigned(sameMac));
		mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::GuardConflict, EBUSY});
		return;
	}
	memcpy(sc->sc_awdl_peer_requested, mac, IEEE80211_ADDR_LEN);
	sc->sc_awdl_peer_requested_channel = channel;
	if (sc->sc_offchan.phase == Phase::Away)
		wakeup(&sc->sc_offchan);
	else
		task_add(sc->sc_nswq, &sc->sc_awdl_peer_task);
}

static void
mwx_awdl_peer_task(void *arg)
{
	auto *sc = static_cast<struct mwx_softc *>(arg);
	auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
	if (!ih || !ih->workloop)
		return;
	ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
		auto *sc = static_cast<struct mwx_softc *>(arg);
		if (sc->sc_awdl_peer_busy || sc->sc_detaching || sc->sc_resetting || sc->sc_stopping ||
		    mwx_awdl_retry_pending(sc) || !mwx_awdl_peer_radio_ready(sc))
			return kIOReturnSuccess;
		const auto channel = sc->sc_awdl_peer_requested_channel;
		uint8_t mac[IEEE80211_ADDR_LEN];
		memcpy(mac, sc->sc_awdl_peer_requested, sizeof(mac));
		sc->sc_awdl_peer_requested_channel = 0;
		auto &slot = sc->sc_awdl_peer;
		// A queued sc_nswq callback can fire after mwx_offchan_service_awdl_peer already
		// consumed sc_awdl_peer_requested_channel; never tear down an active slot on channel 0.
		if (!channel && slot.active)
			return kIOReturnSuccess;
		MwxAwdlPeerFirmware firmware{sc};
		sc->sc_awdl_peer_busy = true;
		auto flushPendingRxBa = [&]() {
			auto &pendingRx = sc->sc_awdl_pending_rx_ba;
			if (pendingRx.valid &&
			    slot.usableOnChannel(pendingRx.mac, pendingRx.channel, sc->sc_offchan.enabled,
			        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code) &&
			    pendingRx.request.tid < MwxAwdlPeer::rxBaTids) {
				auto &session = slot.rxBa[pendingRx.request.tid];
				session.pendingRequest = pendingRx.request;
				session.pending = true;
				if (sc->sc_offchan.phase != Phase::Away)
					task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
			}
			pendingRx.valid = false;
		};
		const bool onAwayNormal5G = sc->sc_offchan.phase == Phase::Away &&
		    channel == sc->sc_offchan.away && sc->sc_offchan.normalSwitch && channel >= 36;
		const auto peerWidth = (channel == sc->sc_awdl_tx_channel) ? sc->sc_awdl_width :
		    (sc->sc_offchan.phase == Phase::Away && channel == sc->sc_offchan.away && sc->sc_offchan.awayCenter) ?
		    MwxAwdlPeer::ChannelWidth{sc->sc_offchan.awayWidth, sc->sc_offchan.awayCenter} :
		    MwxAwdlPeer::ChannelWidth{CMD_CBW_20MHZ, channel};
		if (channel && slot.usableOnChannel(mac, channel, sc->sc_offchan.enabled,
		    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code, peerWidth.code)) {
			if ((slot.channel == sc->sc_awdl_tx_channel && channel == sc->sc_awdl_tx_channel) || onAwayNormal5G)
				firmware.upgradeHe();
			flushPendingRxBa();
			mwx_awdl_peer_unlock(sc);
			return kIOReturnSuccess;
		}
		if (channel && sc->sc_offchan.enabled && slot.matchesPeer(mac) &&
		    (channel >= 36) == (slot.channel >= 36) && firmware.canInstall(channel)) {
			// Same peer operating across same-band channels or changing width:
			// update RLM + STA in-place so WTBL sequence numbers and BA agreements survive.
			const bool keepHe = (channel == sc->sc_awdl_tx_channel) || onAwayNormal5G;
			sc->sc_awdl_he.active = false;
			sc->sc_awdl_he.fixedMcs = 0;
			if (!keepHe)
				sc->sc_awdl_he.requested = sc->sc_awdl_he.ready = false;
			uint32_t err = firmware.rlm(channel, peerWidth);
			if (!err && !firmware.canInstall(channel)) {
				// Visit ended after BSS RLM was sent to firmware, before STA update.
				// Mark slot inactive so subsequent traffic goes through clean remove/replace
				// instead of treating a half-committed BSS/STA pair as usable.
				slot.active = false;
				mwx_awdl_peer_unlock(sc);
				return kIOReturnSuccess;
			}
			if (!err)
				err = firmware.station(mac, channel, MwxAwdlPeer::StationUpdate::Associate, peerWidth);
			if (!err) {
				slot.channel = channel;
				slot.width = peerWidth;
				sc->sc_awdl_completions.peerBw = peerWidth.mhz();
				if (keepHe) {
					if (sc->sc_awdl_he.observedChannel &&
					    (sc->sc_awdl_he.observedChannel >= 36) == (channel >= 36) &&
					    !memcmp(sc->sc_awdl_he.observedMac, mac, 6))
						sc->sc_awdl_he.observedChannel = channel;
					if (firmware.canInstall(channel))
						firmware.upgradeHe();
				}
				flushPendingRxBa();
				mwx_awdl_peer_unlock(sc);
				return kIOReturnSuccess;
			}
		}
		sc->sc_awdl_peer_wtbl_prera_valid = false;
		// Replacing or evicting WCID 14 clears firmware BA tables; explicitly notify the
		// previous peer with DELBA so it immediately re-establishes BA cleanly.
		if (slot.active) {
			if (channel && !slot.matchesPeer(mac)) {
				++sc->sc_awdl_completions.peerWcidEvicts;
				sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "PEVIC", slot.channel, channel);
			}
			mwx_awdl_send_peer_delba(sc, channel);
		}
		auto failure = slot.replace(firmware, mac, channel, peerWidth);
		if (failure.step == MwxAwdlPeer::FailStep::BssRlm && failure.code != ETIMEDOUT &&
		    slot.width.code != CMD_CBW_20MHZ && firmware.canInstall(channel)) {
			IOLog("MTK AWDL: wide RLM failed (0x%x); trying 20 MHz\n", failure.code);
			failure = slot.replace(firmware, mac, channel, {CMD_CBW_20MHZ, channel});
		}
		if (!failure && slot.active) {
			sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "PEER", channel, slot.width.mhz());
			if (channel == sc->sc_awdl_tx_channel || onAwayNormal5G)
				firmware.upgradeHe();
			flushPendingRxBa();
		}
		sc->sc_awdl_completions.peerBw = slot.active ? slot.width.mhz() : 20;
		if (slot.active && sc->sc_awdl_station_config.raFixed) {
			sc->sc_awdl_peer_wtbl_prera_valid = mwx_read_wtbl_lmac(sc,
			    MwxAwdlPeer::wcid, sc->sc_awdl_peer_wtbl_prera, 16);
			const auto raStatus = firmware.applyRaFixed(channel, slot.width);
			sc->sc_awdl_completions.peerRaFixedStatus = raStatus;
			IOLog("MTK AWDL: peer WCID %u RA fixed mode=%u bw=%u status=0x%x\n",
			    unsigned(MwxAwdlPeer::wcid), unsigned(sc->sc_awdl_station_config.raFixed),
			    unsigned(slot.width.mhz()), raStatus);
		}
		if (failure)
			mwx_awdl_peer_error(sc, failure);
		if (!slot.active && slot.bssMayExist && !sc->sc_resetting && failure.code != ETIMEDOUT) {
			if (const auto cleanup = slot.remove(firmware))
				mwx_awdl_peer_error(sc, cleanup);
		}
		mwx_awdl_peer_unlock(sc);
		return kIOReturnSuccess;
	}, ih, sc);
}

static int
mwx_awdl_peer_shutdown(struct mwx_softc *sc, bool firmwareReady, bool disableDevice, uint8_t reason)
{
	auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
	if (!ih || !ih->workloop)
		return sc->sc_awdl_peer.bssMayExist ? EIO : 0;
	struct Args {
		bool firmwareReady, disableDevice;
		uint8_t reason;
		int error;
	} args{firmwareReady, disableDevice, reason, 0};
	ih->workloop->runAction([](OSObject *, void *arg, void *options, void *, void *) -> IOReturn {
		auto *sc = static_cast<struct mwx_softc *>(arg);
		auto &args = *static_cast<Args *>(options);
		sc->sc_awdl_peer_requested_channel = 0;
		for (unsigned attempt = 0; sc->sc_awdl_peer_busy && attempt < 350; ++attempt)
			tsleep_nsec(&sc->sc_awdl_peer_busy, 0, "awdlpeerstop", MSEC_TO_NSEC(10));
		if (sc->sc_awdl_peer_busy) {
			args.error = ETIMEDOUT;
			mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::StaRemove, ETIMEDOUT});
			return kIOReturnSuccess;
		}
		sc->sc_awdl_peer_busy = true;
		sc->sc_awdl_peer_requested_channel = 0;
		auto &slot = sc->sc_awdl_peer;
		if (slot.active) {
			sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "PSHUT", args.reason, slot.channel);
			if (args.firmwareReady && !mwx_awdl_retry_pending(sc))
				mwx_awdl_send_peer_delba(sc, 0);
		}
		slot.active = false;
		slot.ba.stop(MtkAwdl::PeerBaState::Idle);
		slot.llw.tx.stop(MtkAwdl::PeerBaState::Idle);
		slot.stopRxBa();
		if (mwx_awdl_retry_pending(sc)) {
			args.error = EAGAIN;
			mwx_awdl_peer_unlock(sc);
			return kIOReturnSuccess;
		}
		const bool ready = args.firmwareReady && mwx_awdl_peer_radio_ready(sc);
		MwxAwdlPeerFirmware firmware{sc};
		if (!ready)
			for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid)
				firmware.finishRxBa(tid, slot.channel);
		using MwxAwdlPeer::FailStep;
		MwxAwdlPeer::Failure failure;
		if (slot.bssMayExist)
			failure = ready ? slot.remove(firmware) :
			    MwxAwdlPeer::Failure{slot.staMayExist ? FailStep::StaRemove : FailStep::BssRemove, EIO};
		if (!failure && args.disableDevice && sc->sc_awdl_dev_active) {
			const uint32_t error = ready ? mt7921_mcu_awdl_dev_update(sc, sc->sc_awdl_mac, 0) : EIO;
			if (error)
				failure = {FailStep::DevUpdate, error};
			else {
				sc->sc_awdl_dev_active = false;
				sc->sc_awdl_standalone_chan = 0;
				mwx_offchan_release_filter(sc);
			}
		}
		if (failure) {
			args.error = failure.code == ETIMEDOUT ? ETIMEDOUT : EIO;
			mwx_awdl_peer_error(sc, failure);
		}
		mwx_awdl_peer_unlock(sc);
		return kIOReturnSuccess;
	}, ih, sc, &args);
	return args.error;
}

static void
mwx_awdl_ba_error(struct mwx_softc *sc, uint32_t error, bool notify, bool retry)
{
	auto &ba = sc->sc_awdl_peer.ba;
	ba.stop(MtkAwdl::PeerBaState::Failed, notify);
	ba.retryAllowed = retry;
	if (retry) {
		// After exhausting quick retries on transient errors (e.g. discovery/off-channel
		// timeouts), back off to a longer cooldown instead of permanently disabling TX BA.
		const uint64_t delay = ba.attempts >= MwxAwdlPeer::TxBa::maxAttempts ?
		    MwxAwdlPeer::TxBa::cooldownRetryUS : MwxAwdlPeer::TxBa::retryUS;
		if (ba.attempts >= MwxAwdlPeer::TxBa::maxAttempts)
			ba.attempts = 0;
		ba.nextRequestUS = mwx_now_us() + delay;
	}
	auto &counts = sc->sc_awdl_completions;
	++counts.peerBaErrors;
	counts.peerBaLastError = error;
	counts.baTrace.log(mwx_now_us(), "TERR", error);
	IOLog("MTK AWDL: peer WCID %u TX BA error=0x%x\n", unsigned(MwxAwdlPeer::wcid), error);
}

static void
mwx_awdl_ba_expire(struct mwx_softc *sc, uint64_t now)
{
	if (sc->sc_awdl_peer.ba.expired(now))
		mwx_awdl_ba_error(sc, ETIMEDOUT, true, true);
}

static void
mwx_awdl_rx_ba_service(struct mwx_softc *sc, const MwxAwdlPeerFirmware &firmware, uint8_t tid)
{
	auto &peer = sc->sc_awdl_peer;
	auto &ba = peer.rxBa[tid];
	auto &reorder = sc->sc_awdl_reorder[tid];
	const auto deliver = [sc, &peer](const MtkAwdl::ReorderEntry<mbuf_t> &entry) {
		mwx_awdl_rx_deliver(sc, entry.packet, entry.channel ? entry.channel : peer.channel, entry.rxTimeUS);
	};
	const uint8_t curChan = sc->sc_offchan.phase == Phase::Home ? sc->sc_awdl_tx_channel :
	    (sc->sc_offchan.phase == Phase::Away && !sc->sc_offchan.cancelled ? sc->sc_offchan.away : 0);
	const bool dataAllowed = sc->sc_offchan.homeDataAllowed(curChan, sc->sc_awdl_tx_channel) ||
	    sc->sc_offchan.awayDataAllowed(curChan);
	const bool canUseActive = dataAllowed &&
	    peer.usableOnChannel(peer.mac, curChan, sc->sc_offchan.enabled,
	    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code);
	if (ba.stopping) {
		ba.responsePending = false;
		reorder.finish(deliver);
		const uint32_t error = ba.firmwareMayExist ? firmware.clearRxBa(ba, peer.mac) : 0;
		if (error) {
			mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::BaRemove, error});
			return;
		}
		ba.stopping = false;
	}
	if (!ba.pending && ba.responsePending && ba.active && canUseActive) {
		auto *node = sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss ?
		    sc->sc_ic.ic_bss : &sc->sc_vif.vif_mn.ni;
		MtkAwdl::BaRequest replyReq = ba.pendingRequest;
		replyReq.tid = ba.tid;
		replyReq.token = ba.token;
		replyReq.ssn = ba.ssn;
		replyReq.window = ba.window;
		uint8_t response[MtkAwdl::baRequestLength];
		MtkAwdl::buildBaResponse(response, sc->sc_awdl_mac, peer.mac, replyReq, 0);
		const uint8_t visitChannel = (curChan == sc->sc_awdl_tx_channel) ? 0 : curChan;
		if (mwx_awdl_ba_send(sc, node, response, sizeof(response), visitChannel) == 0) {
			ba.responsePending = false;
			++sc->sc_awdl_completions.peerBaRxRespSent;
			sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "RDEF", ba.tid, curChan);
		}
		return;
	}
	if (!ba.pending || !canUseActive || !firmware.canInstall(curChan))
		return;

	auto request = ba.pendingRequest;
	ba.pending = false;
	ba.responsePending = false;
	const bool wasActive = ba.active;
	constexpr uint16_t declined = 37;
	uint16_t status = declined;
	const bool rxBaAllowed = sc->sc_awdl_rx_ba_enabled &&
	    (sc->sc_offchan.phase == Phase::Home || sc->sc_awdl_offchan_rx_ba);
	if (rxBaAllowed && !ba.unsupported && request.immediate) {
		const bool existing = ba.matchesDuplicate(request, reorder.head, mwx_now_us());
		if (existing) {
			request.window = ba.window;
			status = 0;
		} else {
			if (ba.active) {
				++sc->sc_awdl_completions.peerBaRxReconfigs;
				reorder.finish(deliver);
			}
			uint32_t error = ba.firmwareMayExist ? firmware.clearRxBa(ba, peer.mac) : 0;
			if (error) {
				sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "RCLR", ba.tid, error);
				mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::BaRemove, error});
				ba.stopping = true;
				return;
			}
			if (ba.stopping || !peer.usableOnChannel(peer.mac, curChan, sc->sc_offchan.enabled,
			    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code) ||
			    !firmware.canInstall(curChan))
				return;
			ba.tid = request.tid;
			ba.ssn = request.ssn;
			ba.window = request.window;
			ba.token = request.token;
			ba.firmwareMayExist = true;
			error = firmware.programRxBa(ba, peer.mac, true, curChan);
			if (!error && !ba.stopping &&
			    peer.usableOnChannel(peer.mac, curChan, sc->sc_offchan.enabled,
			        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code) &&
			    firmware.canInstall(curChan)) {
				status = 0;
				ba.setupUS = mwx_now_us();
				reorder.resetSession(ba.ssn, ba.window, deliver);
			} else {
				if (error && error != ECANCELED) {
					sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "RERR", ba.tid, error);
					IOLog("MTK AWDL: RX BA setup tid=%u error=0x%x\n", ba.tid, error);
				}
				if (error == ETIMEDOUT) {
					ba.stopping = true;
					return;
				}
				const auto cleanup = !ba.firmwareMayExist ? 0 : sc->sc_resetting ? uint32_t(ECANCELED) :
				    firmware.clearRxBa(ba, peer.mac);
				if (cleanup) {
					mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::BaRemove, cleanup});
					ba.stopping = true;
					return;
				}
			}
		}
	}
	if (ba.stopping || !peer.usableOnChannel(peer.mac, curChan, sc->sc_offchan.enabled,
	    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code))
		return;
	if (status) {
		++sc->sc_awdl_completions.peerBaRxRejected;
		++sc->sc_awdl_completions.peerBaRxRejectResponder;
		sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "RDECL", request.tid, curChan);
	} else {
		if (!ba.active)
			IOLog("MTK AWDL: RX BA active tid=%u window=%u ssn=%u chan=%u\n",
			    ba.tid, ba.window, ba.ssn, unsigned(curChan));
		sc->sc_awdl_completions.baTrace.log(mwx_now_us(), wasActive ? "RRCFG" : "RACT",
		    ba.tid, ba.ssn, ba.token, curChan);
		ba.active = true;
		ba.resetRecovery();
	}
	auto *node = sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss ?
	    sc->sc_ic.ic_bss : &sc->sc_vif.vif_mn.ni;
	uint8_t response[MtkAwdl::baRequestLength];
	MtkAwdl::buildBaResponse(response, sc->sc_awdl_mac, peer.mac, request, status);
	const uint8_t visitChannel = (curChan == sc->sc_awdl_tx_channel) ? 0 : curChan;
	const int sendErr = mwx_awdl_ba_send(sc, node, response, sizeof(response), visitChannel);
	if (sendErr == 0 && !status) {
		++sc->sc_awdl_completions.peerBaRxRespSent;
	} else if (sendErr == EBUSY && !status) {
		ba.pendingRequest = request;
		ba.responsePending = true;
		sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "RDEFER", ba.tid, curChan);
	}
}

static void
mwx_awdl_rx_deliver(struct mwx_softc *sc, mbuf_t packet, uint8_t channel, uint64_t rxTimeUS)
{
	const bool batch = sc->sc_awdl_in_rx_batch;
	if (batch)
		sc->sc_awdl_rx_batch_dirty = true;
	while (packet != NULL) {
		mbuf_t next = mbuf_nextpkt(packet);
		mbuf_setnextpkt(packet, NULL);
		mtkAwdlObserveData(sc->sc_awdl_controller, packet, channel, batch, rxTimeUS);
		mbuf_freem(packet);
		packet = next;
	}
}

static void
mwx_awdl_rx_free_chain(mbuf_t packet)
{
	while (packet != NULL) {
		mbuf_t next = mbuf_nextpkt(packet);
		mbuf_setnextpkt(packet, NULL);
		mbuf_freem(packet);
		packet = next;
	}
}

static void
mwx_awdl_amsdu_drop_tid(struct mwx_softc *sc, uint8_t tid)
{
	if (tid >= MwxAwdlPeer::rxBaTids)
		return;
	auto &a = sc->sc_awdl_amsdu[tid];
	if (a.head != NULL)
		mwx_awdl_rx_free_chain(a.head);
	a = {};
}

static void
mwx_awdl_amsdu_drop_matching(struct mwx_softc *sc, const uint8_t *d, size_t plen)
{
	static const uint8_t awdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
	if (plen < 26 || d[0] != 0x88 || (d[1] & 3) != 0 ||
	    memcmp(d + 16, awdlBssid, sizeof(awdlBssid)) != 0)
		return;
	const uint8_t tid = d[24] & 0x0f;
	if (tid >= MwxAwdlPeer::rxBaTids)
		return;
	const uint16_t sn = uint16_t(d[22] | (uint16_t(d[23]) << 8)) >> 4;
	const auto &a = sc->sc_awdl_amsdu[tid];
	if (a.active && a.sn == sn && IEEE80211_ADDR_EQ(a.ta, d + 10))
		mwx_awdl_amsdu_drop_tid(sc, tid);
}

static void
mwx_awdl_amsdu_purge(struct mwx_softc *sc)
{
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;
	if (ih && ih->workloop) {
		ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
			auto *s = static_cast<struct mwx_softc *>(arg);
			for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid)
				mwx_awdl_amsdu_drop_tid(s, tid);
			return kIOReturnSuccess;
		}, ih, sc);
	} else {
		for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid)
			mwx_awdl_amsdu_drop_tid(sc, tid);
	}
}

static void
mwx_awdl_rx_ba_maybe_recover(struct mwx_softc *sc, uint8_t tid, uint8_t channel, bool fromBar,
                             bool forceDesync = false)
{
	if (!sc->sc_awdl_rx_ba_enabled || !sc->sc_awdl_dev_active || tid >= MwxAwdlPeer::rxBaTids)
		return;
	auto &peer = sc->sc_awdl_peer;
	if (!peer.active)
		return;
	const auto &visit = sc->sc_offchan;
	const bool onHome = visit.homeDataAllowed(channel, sc->sc_awdl_tx_channel);
	const bool onAway = visit.awayDataAllowed(channel);
	if (!onHome && !(onAway && sc->sc_awdl_offchan_rx_ba))
		return;
	auto &ba = peer.rxBa[tid];
	const uint64_t now = mwx_now_us();
	if (!ba.shouldSendRecoveryDelba(now, fromBar, forceDesync))
		return;
	auto *node = sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss ?
	    sc->sc_ic.ic_bss : &sc->sc_vif.vif_mn.ni;
	uint8_t delba[MtkAwdl::baDelbaLength];
	MtkAwdl::buildRecipientDelba(delba, sc->sc_awdl_mac, peer.mac, tid, ba.pendingRequest.peerBssid);
	if (mwx_awdl_ba_send(sc, node, delba, sizeof(delba), onAway ? channel : 0) == 0)
		sc->sc_awdl_completions.baTrace.log(now, "RDELH", tid, fromBar ? 1 : 0, channel);
}

static void
mwx_awdl_note_peer_rxv(struct mwx_softc *sc, uint8_t channel, bool onHome, bool onAway)
{
	if (!sc->sc_awdl_last_pkt_rxv0)
		return;
	auto &peer = sc->sc_awdl_peer;
	const uint32_t v0 = sc->sc_awdl_last_pkt_rxv0;
	sc->sc_awdl_peer_rxv0 = v0;
	++sc->sc_awdl_peer_rxv_samples;
	const uint32_t mode = MWX_PRXV_TX_MODE(v0);
	const uint32_t mBucket = mode >= MT_PHY_TYPE_HE_SU ? 3u :
	    mode == MT_PHY_TYPE_VHT ? 2u :
	    (mode == MT_PHY_TYPE_HT || mode == MT_PHY_TYPE_HT_GF) ? 1u : 0u;
	uint32_t nss = MWX_PRXV_NSTS(v0) + 1;
	if (mode == MT_PHY_TYPE_HT || mode == MT_PHY_TYPE_HT_GF)
		nss = (MWX_PRXV_TX_RATE(v0) >> 3) + 1;
	++sc->sc_awdl_peer_rxv_mode[mBucket];
	++sc->sc_awdl_peer_rxv_bw[MWX_PRXV_FRAME_MODE(v0) & 3u];
	++sc->sc_awdl_peer_rxv_nss[(nss - 1u) & 3u];
	// Hardware P-RXV confirms this peer transmits 802.11ax HE on AWDL (iOS 27
	// does not embed EID 255/35 in TLV 17). Synthesize clean RX-STBC-free HE
	// capabilities and upgrade WCID 14 in place on home or normal-switch 5 GHz away.
	auto &he = sc->sc_awdl_he;
	const bool heEligibleChan = onHome || (onAway && sc->sc_offchan.normalSwitch && channel >= 36);
	if (heEligibleChan &&
	    he.enabled && mode >= MT_PHY_TYPE_HE_SU && !he.fallback(peer.mac, channel)) {
		if (!he.seen(peer.mac, channel)) {
			MwxAwdlPeer::HeCapabilities caps{};
			caps.mac[0] = IEEE80211_HE_MAC_CAP0_HTC_HE;
			caps.mac[3] = IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_USE_VHT;
			caps.phy[0] = channel >= 36 ?
			    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G :
			    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G;
			caps.phy[1] = IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD |
			    IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US;
			caps.phy[7] = IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI;
			caps.phy[9] = IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US;
			caps.rxMcs = (nss >= 2 || sc->sc_capa.num_streams >= 2) ? 0xfffa : 0xfffe;
			memcpy(he.observedMac, peer.mac, 6);
			he.observedChannel = channel;
			he.caps = caps;
			IOLog("MTK AWDL: peer HE detected via P-RXV (raw=0x%08x ch=%u bw=%u nss=%u)\n",
			    v0, unsigned(channel), unsigned(MWX_PRXV_FRAME_MODE(v0) & 3u), unsigned(nss));
		}
		if ((peer.channel == channel || onHome) && he.ready && !he.active &&
		    !sc->sc_awdl_peer_busy && !mwx_awdl_retry_pending(sc)) {
			memcpy(sc->sc_awdl_peer_requested, peer.mac, 6);
			sc->sc_awdl_peer_requested_channel = channel;
			if (sc->sc_offchan.phase == Phase::Away)
				wakeup(&sc->sc_offchan);
			else
				task_add(sc->sc_nswq, &sc->sc_awdl_peer_task);
		}
	}
}

static void
mwx_awdl_rx_submit_reorder(struct mwx_softc *sc, uint8_t tid, uint16_t sn, uint8_t qosCtrl,
                           mbuf_t packet, uint8_t channel, uint64_t rxTimeUS)
{
	auto &diag = sc->sc_awdl_completions.rxBaDiag;
	using Entry = MtkAwdl::ReorderEntry<mbuf_t>;
	using Outcome = MtkAwdl::RxReorder<Entry>::ReceiveOutcome;
	const auto outcome = sc->sc_awdl_reorder[tid].receive(
	    Entry{packet, channel, rxTimeUS}, sn, rxTimeUS,
	    [sc](const Entry &e) { mwx_awdl_rx_deliver(sc, e.packet, e.channel, e.rxTimeUS); },
	    [sc](const Entry &e) {
		    ++sc->sc_awdl_completions.peerReorderDrops;
		    mwx_awdl_rx_free_chain(e.packet);
	    });
	if (outcome == Outcome::InOrder) ++diag.inOrder;
	else if (outcome == Outcome::Buffered) ++diag.outOfOrder;
	else if (outcome == Outcome::DropOld) ++diag.dropOld;
	else if (outcome == Outcome::DropDup) ++diag.dropDup;
	else if (outcome == Outcome::Desync) {
		++diag.dropOld;
		sc->sc_awdl_completions.baTrace.log(rxTimeUS, "RDSYN", tid, sn, channel);
		if (((qosCtrl >> 5) & 3) != 1)
			mwx_awdl_rx_ba_maybe_recover(sc, tid, channel, false, true);
		if (tid < MwxAwdlPeer::rxBaTids) {
			auto &session = sc->sc_awdl_peer.rxBa[tid];
			if (!session.pending) {
				mwx_awdl_amsdu_drop_tid(sc, tid);
				sc->sc_awdl_reorder[tid].finish([sc](const Entry &e) {
					mwx_awdl_rx_deliver(sc, e.packet, e.channel, e.rxTimeUS);
				});
				sc->sc_awdl_reorder[tid] = {};
				session.active = session.responsePending = false;
				if (session.firmwareMayExist) {
					session.stopping = true;
					if (sc->sc_offchan.phase == Phase::Away)
						wakeup(&sc->sc_offchan);
					else
						task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
				}
			}
		}
	}
}

static bool
mwx_awdl_amsdu_rx(struct mwx_softc *sc, mbuf_t m, const struct ieee80211_rxinfo *rxi)
{
	const uint8_t channel = uint8_t(rxi->rxi_chan);
	const bool onAway = sc->sc_offchan.phase == Phase::Away && channel == sc->sc_offchan.away;
	const bool onHome = (sc->sc_offchan.phase == Phase::Home || sc->sc_offchan.phase == Phase::Entering) &&
	    channel == sc->sc_awdl_tx_channel;
	if (!onAway && (!onHome || !mtk_awdl_diagnostics_enabled()))
		return false;
	static const uint8_t awdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
	auto *frame = mtod(m, uint8_t *);
	const size_t n = mbuf_len(m);
	if (n < 26 || frame[0] != 0x88 || (frame[1] & 3) || memcmp(frame + 16, awdlBssid, 6))
		return false;
	const uint8_t qosCtrl = frame[24];
	const uint8_t tid = qosCtrl & 0x0f;
	const uint16_t sn = ItlAWDL::read16(frame + 22) >> 4;
	const int fmt = (rxi->rxi_flags & MWX_RXI_AMSDU_MASK) >> MWX_RXI_AMSDU_SHIFT;
	uint8_t ta[6];
	memcpy(ta, frame + 10, 6);
	const size_t hdr = 26 + ((frame[1] & IEEE80211_FC1_ORDER) ? 4 : 0);
	const bool validSub = n >= hdr + 14 && !(frame[1] & 0x44) && !memcmp(ta, frame + hdr + 6, 6);
	const bool forLocal = validSub && !(frame[hdr] & 1) && !memcmp(frame + hdr, sc->sc_awdl_mac, 6);
	const uint64_t now = mwx_now_us();
	if (onAway)
		++sc->sc_offchan.rx;
	if (onHome && forLocal && sc->sc_offchan.enabled &&
	    (!sc->sc_offchan.hasOwner || sc->sc_offchan.matchesOwner(ta))) {
		sc->sc_offchan.noteHomeActivity(now);
		if (sc->sc_offchan.phase == Phase::Entering && !sc->sc_offchan.suppressHomeBusyBlock &&
		    sc->sc_offchan.sessionMode != MtkAwdl::SessionMode::OffChannelSession)
			mwx_offchan_cancel(sc);
	}
	auto &peer = sc->sc_awdl_peer;
	const bool homeAllowed = sc->sc_offchan.homeDataAllowed(channel, sc->sc_awdl_tx_channel);
	const bool awayAllowed = sc->sc_offchan.awayDataAllowed(channel);
	const uint8_t desiredWidth = onHome ? sc->sc_awdl_width.code :
	    (onAway && sc->sc_offchan.awayCenter ? sc->sc_offchan.awayWidth : uint8_t(CMD_CBW_20MHZ));
	if (forLocal && (homeAllowed || awayAllowed) &&
	    !peer.usableOnChannel(ta, channel, sc->sc_offchan.enabled,
	    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code, desiredWidth))
		mwx_awdl_request_peer(sc, ta, channel);
	const bool reorderActive = forLocal && peer.matchesPeer(ta) &&
	    tid < MwxAwdlPeer::rxBaTids && peer.rxBa[tid].active;
	if (forLocal && peer.matchesPeer(ta)) {
		peer.lastDataRxUS = now;
		++sc->sc_awdl_completions.rxBaDiag.rxAmsdu;
		mwx_awdl_note_peer_rxv(sc, channel, homeAllowed, awayAllowed);
		if (!reorderActive && tid < MwxAwdlPeer::rxBaTids && ((qosCtrl >> 5) & 3) != 1)
			mwx_awdl_rx_ba_maybe_recover(sc, tid, channel, false);
	}
	if (!validSub) {
		m_freem(m);
		if (tid < MwxAwdlPeer::rxBaTids && sc->sc_awdl_amsdu[tid].active &&
		    sc->sc_awdl_amsdu[tid].sn == sn && !memcmp(sc->sc_awdl_amsdu[tid].ta, ta, 6))
			mwx_awdl_amsdu_drop_tid(sc, tid);
		return true;
	}
	if (!(frame[hdr] & 1) && !forLocal) {
		m_freem(m);
		if (tid < MwxAwdlPeer::rxBaTids && sc->sc_awdl_amsdu[tid].active &&
		    sc->sc_awdl_amsdu[tid].sn == sn && !memcmp(sc->sc_awdl_amsdu[tid].ta, ta, 6))
			mwx_awdl_amsdu_drop_tid(sc, tid);
		return true;
	}
	if (onAway && forLocal) {
		++sc->sc_offchan.localDataRx;
		const bool wokeTx = sc->sc_offchan.noteAwayPeerRx(channel, ta);
		sc->sc_offchan.noteAwayData(channel, ta, now);
		if (wokeTx) mtkAwdlTxCompleted(sc->sc_awdl_controller);
	}
	memcpy(frame + 4, frame + hdr, 6);
	frame[0] = 0x08;
	frame[1] &= ~IEEE80211_FC1_ORDER;
	memmove(frame + hdr + 14 - 24, frame, 24);
	m_adj(m, hdr + 14 - 24);
	mbuf_setnextpkt(m, NULL);

	if (!reorderActive) {
		if (tid < MwxAwdlPeer::rxBaTids)
			mwx_awdl_amsdu_drop_tid(sc, tid);
		mwx_awdl_rx_deliver(sc, m, channel, now);
		return true;
	}

	/*
	 * Per-TID collector: only a complete FIRST..LAST A-MSDU may consume a BA SN.
	 * Incomplete or out-of-sequence chains are discarded without advancing head.
	 */
	auto &a = sc->sc_awdl_amsdu[tid];
	const bool sameMpdu = a.active && a.sn == sn && a.channel == channel &&
	    !memcmp(a.ta, ta, 6);
	if (fmt == MT_RXD4_FIRST_AMSDU_FRAME) {
		mwx_awdl_amsdu_drop_tid(sc, tid);
		a.head = a.tail = m;
		memcpy(a.ta, ta, 6);
		a.channel = channel;
		a.qosCtrl = qosCtrl;
		a.sn = sn;
		a.rxTimeUS = now;
		a.active = true;
	} else {
		if (!sameMpdu) {
			mwx_awdl_amsdu_drop_tid(sc, tid);
			m_freem(m);
			return true;
		}
		mbuf_setnextpkt(a.tail, m);
		a.tail = m;
		if (fmt == MT_RXD4_LAST_AMSDU_FRAME) {
			auto done = a;
			a = {};
			mwx_awdl_rx_submit_reorder(sc, tid, done.sn, done.qosCtrl,
			    done.head, done.channel, done.rxTimeUS);
		}
	}
	return true;
}

static void
mwx_awdl_rx_data(struct mwx_softc *sc, mbuf_t packet, uint8_t channel)
{
	auto &peer = sc->sc_awdl_peer;
	const auto *frame = mtod(packet, const uint8_t *);
	const uint64_t now = mwx_now_us();
	const bool forLocal = !(frame[1] & 0xc4) && !(frame[22] & 0xf) &&
	    !memcmp(frame + 4, sc->sc_awdl_mac, ETHER_ADDR_LEN);
	const bool onHome = sc->sc_offchan.homeDataAllowed(channel, sc->sc_awdl_tx_channel);
	const bool onAway = sc->sc_offchan.awayDataAllowed(channel);
	const uint8_t desiredWidth = onHome ? sc->sc_awdl_width.code :
	    (onAway && sc->sc_offchan.awayCenter ? sc->sc_offchan.awayWidth : uint8_t(CMD_CBW_20MHZ));
	if (forLocal && (onHome || onAway) &&
	    !peer.usableOnChannel(frame + 10, channel, sc->sc_offchan.enabled,
	    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code, desiredWidth))
		mwx_awdl_request_peer(sc, frame + 10, channel);
	const bool matchedPeer = forLocal && peer.matchesPeer(frame + 10);
	if (matchedPeer) {
		peer.lastDataRxUS = now;
		mwx_awdl_note_peer_rxv(sc, channel, onHome, onAway);
	}
	if (matchedPeer && frame[0] == 0x88 && mbuf_len(packet) >= 26) {
		const uint8_t qosCtrl = frame[24];
		const uint8_t tid = qosCtrl & 0x0f;
		const uint16_t sn = ItlAWDL::read16(frame + 22) >> 4;
		auto &diag = sc->sc_awdl_completions.rxBaDiag;
		++diag.rxQos;
		diag.lastSn = sn;
		if (tid < MwxAwdlPeer::rxBaTids && peer.rxBa[tid].active) {
			if (sc->sc_awdl_amsdu[tid].active && !memcmp(sc->sc_awdl_amsdu[tid].ta, frame + 10, 6))
				mwx_awdl_amsdu_drop_tid(sc, tid);
			mbuf_setnextpkt(packet, NULL);
			mwx_awdl_rx_submit_reorder(sc, tid, sn, qosCtrl, packet, channel, now);
			return;
		} else if (tid < MwxAwdlPeer::rxBaTids && ((qosCtrl >> 5) & 3) != 1) {
			mwx_awdl_rx_ba_maybe_recover(sc, tid, channel, false);
		}
	} else if (matchedPeer) {
		++sc->sc_awdl_completions.rxBaDiag.rxNonQos;
	}
	mwx_awdl_rx_deliver(sc, packet, channel, now);
}

static bool
mwx_awdl_rx_ba_bar(struct mwx_softc *sc, mbuf_t packet, uint8_t channel)
{
	const auto *frame = mtod(packet, const uint8_t *);
	auto &peer = sc->sc_awdl_peer;
	if (!peer.matchesPeer(frame + 10) || memcmp(frame + 4, sc->sc_awdl_mac, ETHER_ADDR_LEN))
		return false;
	uint8_t tid;
	uint16_t ssn;
	if (MtkAwdl::parseBar(frame, mbuf_len(packet), tid, ssn) && tid < MwxAwdlPeer::rxBaTids) {
		if (peer.rxBa[tid].active) {
			if (sc->sc_awdl_amsdu[tid].active && !memcmp(sc->sc_awdl_amsdu[tid].ta, frame + 10, 6))
				mwx_awdl_amsdu_drop_tid(sc, tid);
			++sc->sc_awdl_completions.rxBaDiag.rxBar;
			sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "BAR", tid, ssn, sc->sc_awdl_reorder[tid].head, channel);
			sc->sc_awdl_reorder[tid].bar(ssn, mwx_now_us(),
			    [sc](const MtkAwdl::ReorderEntry<mbuf_t> &e) {
				    mwx_awdl_rx_deliver(sc, e.packet, e.channel, e.rxTimeUS);
			    });
		} else {
			mwx_awdl_rx_ba_maybe_recover(sc, tid, channel, true);
		}
	}
	return true;
}

#include "MtkMwxLLWBa.inc"

static void
mwx_awdl_ba_task(void *arg)
{
	auto *sc = static_cast<struct mwx_softc *>(arg);
	auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
	if (!ih || !ih->workloop)
		return;
	ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
		auto *sc = static_cast<struct mwx_softc *>(arg);
		if (sc->sc_awdl_peer_busy || sc->sc_detaching || sc->sc_resetting || sc->sc_stopping ||
		    mwx_awdl_retry_pending(sc) || !mwx_awdl_peer_radio_ready(sc))
			return kIOReturnSuccess;
		auto &peer = sc->sc_awdl_peer;
		auto &ba = peer.ba;
		MwxAwdlPeerFirmware firmware{sc};
		mwx_awdl_ba_expire(sc, mwx_now_us());
		sc->sc_awdl_peer_busy = true;
		const uint8_t activeChan = sc->sc_offchan.phase == Phase::Home ? sc->sc_awdl_tx_channel :
		    (sc->sc_offchan.phase == Phase::Away && !sc->sc_offchan.cancelled ? sc->sc_offchan.away : 0);
		while (peer.active && ba.holdData() && peer.inFlight &&
		    peer.usableOnChannel(peer.mac, activeChan, sc->sc_offchan.enabled,
		        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code) &&
		    firmware.canInstall(activeChan) && !ba.expired(mwx_now_us()))
			tsleep_nsec(&peer.inFlight, 0, "awdlbadrain", MSEC_TO_NSEC(1));
		mwx_awdl_ba_expire(sc, mwx_now_us());
		const uint8_t postDrainChan = sc->sc_offchan.phase == Phase::Home ? sc->sc_awdl_tx_channel :
		    (sc->sc_offchan.phase == Phase::Away && !sc->sc_offchan.cancelled ? sc->sc_offchan.away : 0);
		if (peer.active && ba.holdData() && !peer.inFlight &&
		    peer.usableOnChannel(peer.mac, postDrainChan, sc->sc_offchan.enabled,
		        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code) &&
		    firmware.canInstall(postDrainChan)) {
			// From here non-QoS traffic can resume while MCU commands complete.
			ba.firmwareMayExist = true;
			const auto error = firmware.programBa(ba, true, postDrainChan);
			const uint8_t commitChan = sc->sc_offchan.phase == Phase::Home ? sc->sc_awdl_tx_channel :
			    (sc->sc_offchan.phase == Phase::Away && !sc->sc_offchan.cancelled ? sc->sc_offchan.away : 0);
			if (error && error != ECANCELED) {
				mwx_awdl_ba_error(sc, error, ba.requested(), error == ETIMEDOUT);
			} else if (!error && peer.active &&
			           peer.usableOnChannel(peer.mac, commitChan, sc->sc_offchan.enabled,
			               sc->sc_awdl_tx_channel, sc->sc_awdl_width.code) &&
			           ba.activate(error)) {
				sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "TACT", ba.ssn, ba.window, commitChan);
				IOLog("MTK AWDL: peer WCID %u TX BA active tid=0 window=%u ssn=%u\n",
				    unsigned(MwxAwdlPeer::wcid), unsigned(ba.window), unsigned(ba.ssn));
			} else if (ba.requested()) {
				mwx_awdl_ba_error(sc, ECANCELED, true, true);
			}
		}
		if (!ba.active() && ba.firmwareMayExist && !sc->sc_resetting && !mwx_awdl_retry_pending(sc)) {
			uint32_t error = firmware.drain(ba.inFlight);
			if (!error)
				error = firmware.clearBa(ba);
			if (error) {
				mwx_awdl_ba_error(sc, error, false, error == ETIMEDOUT);
				sc->sc_awdl_peer_retry_us = mwx_now_us() + awdlPeerRetryUS;
			}
		}
		for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids && peer.active &&
		    !sc->sc_resetting && !sc->sc_awdl_peer_quarantined && !mwx_awdl_retry_pending(sc); ++tid)
			mwx_awdl_rx_ba_service(sc, firmware, tid);
		mwx_llw_ba_service(sc,firmware);
		mwx_awdl_peer_unlock(sc);
		return kIOReturnSuccess;
	}, ih, sc);
}

static void
mwx_offchan_service_awdl_peer(struct mwx_softc *sc)
{
	auto &v = sc->sc_offchan;
	if (v.phase != Phase::Away || v.cancelled || !v.away)
		return;
	bool changed = false;
	if (sc->sc_awdl_peer_requested_channel == v.away &&
	    !sc->sc_awdl_peer_busy && !mwx_awdl_retry_pending(sc)) {
		const bool wasActive = sc->sc_awdl_peer.usableOnChannel(
		    sc->sc_awdl_peer.mac, v.away, v.enabled);
		task_del(sc->sc_nswq, &sc->sc_awdl_peer_task);
		mwx_awdl_peer_task(sc);
		changed |= !wasActive && sc->sc_awdl_peer.usableOnChannel(
		    sc->sc_awdl_peer.mac, v.away, v.enabled);
	}
	if (v.phase != Phase::Away || v.cancelled || !sc->sc_awdl_peer.active ||
	    sc->sc_awdl_peer_busy || mwx_awdl_retry_pending(sc)) {
		if (changed && v.phase == Phase::Away && !v.cancelled)
			mtkAwdlTxCompleted(sc->sc_awdl_controller);
		return;
	}
	auto &peer = sc->sc_awdl_peer;
	bool needsBa = peer.ba.holdData() ||
	    (!peer.ba.active() && !peer.ba.requested() && peer.ba.firmwareMayExist);
	for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid) {
		const auto &rx = peer.rxBa[tid];
		needsBa |= rx.pending || rx.stopping || rx.responsePending;
	}
	if (needsBa) {
		const bool wasBaActive = peer.ba.active();
		task_del(sc->sc_nswq, &sc->sc_awdl_ba_task);
		mwx_awdl_ba_task(sc);
		changed |= !wasBaActive && peer.ba.active();
	}
	if (changed && v.phase == Phase::Away && !v.cancelled)
		mtkAwdlTxCompleted(sc->sc_awdl_controller);
}

static bool
mwx_awdl_try_request_peer(struct mwx_softc *sc, const uint8_t *mac, uint8_t channel)
{
	mwx_awdl_request_peer(sc, mac, channel);
	const uint8_t desiredWidth = channel == sc->sc_awdl_tx_channel ? sc->sc_awdl_width.code :
	    (sc->sc_offchan.phase == Phase::Away && channel == sc->sc_offchan.away && sc->sc_offchan.awayCenter) ?
	    sc->sc_offchan.awayWidth : uint8_t(CMD_CBW_20MHZ);
	return sc->sc_awdl_peer.usableOnChannel(mac, channel, sc->sc_offchan.enabled,
	        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code, desiredWidth) ||
	    (sc->sc_awdl_peer_requested_channel == channel &&
	     IEEE80211_ADDR_EQ(mac, sc->sc_awdl_peer_requested)) ||
	    (sc->sc_awdl_peer_busy && sc->sc_awdl_peer.channel == channel &&
	     IEEE80211_ADDR_EQ(mac, sc->sc_awdl_peer.mac));
}

static bool
mwx_awdl_ba_rx(struct mwx_softc *sc, mbuf_t packet, uint8_t channel)
{
	uint8_t frame[MtkAwdl::baRequestLength];
	const size_t length = min(mbuf_pkthdr_len(packet), sizeof(frame));
	if (!sc->sc_awdl_dev_active || length < 25 ||
	    mbuf_copydata(packet, 0, length, frame) || frame[24] != MtkAwdl::baCategory)
		return false;

	auto &counts = sc->sc_awdl_completions;
	++counts.peerBaRxAny;
	if (memcmp(frame + 4, sc->sc_awdl_mac, ETHER_ADDR_LEN))
		return false;

	counts.llwNegotiation.observe(frame,length,mwx_now_us());
	const bool isRequest = length >= 26 && frame[25] == MtkAwdl::baRequest;
	counts.peerBaRxReq += isRequest;
	auto &visit = sc->sc_offchan;
	const bool onHome = visit.homeDataAllowed(channel, sc->sc_awdl_tx_channel);
	const bool onAway = visit.awayDataAllowed(channel);
	auto &peer = sc->sc_awdl_peer;
	const auto *source = frame + 10;
	if (!onHome && !onAway) {
		++counts.peerBaRxRejected;
		++counts.peerBaRxRejectFilter;
		return true;
	}
	if (onHome && visit.enabled && (!visit.hasOwner || visit.matchesOwner(source)))
		visit.noteHomeActivity(mwx_now_us(), false);
	const uint8_t desiredWidth = onHome ? sc->sc_awdl_width.code :
	    (onAway && visit.awayCenter ? visit.awayWidth : uint8_t(CMD_CBW_20MHZ));
	const bool peerReady = peer.usableOnChannel(source, channel, visit.enabled,
	    sc->sc_awdl_tx_channel, sc->sc_awdl_width.code, desiredWidth);
	if ((!peerReady || (onAway && !sc->sc_awdl_offchan_rx_ba)) && isRequest) {
		MtkAwdl::BaRequest request;
		constexpr uint8_t zero[ETHER_ADDR_LEN] = {};
		const bool bssidOk = !memcmp(frame + 16, MtkAwdl::awdlBssid, ETHER_ADDR_LEN) ||
		    (peerReady && !memcmp(frame + 16, peer.mac, ETHER_ADDR_LEN));
		const bool validReq = MtkAwdl::isBaActionTo(frame, length, sc->sc_awdl_mac) && bssidOk &&
		    !(source[0] & 1) && memcmp(source, zero, ETHER_ADDR_LEN) &&
		    memcmp(source, sc->sc_awdl_mac, ETHER_ADDR_LEN) &&
		    MtkAwdl::parseBaRequest(frame, length, request);
		if (!validReq) {
			++counts.peerBaRxRejected;
			++counts.peerBaRxRejectFilter;
			return true;
		}
		if (sc->sc_awdl_rx_ba_enabled &&
		    (!onAway || sc->sc_awdl_offchan_rx_ba) &&
		    request.immediate && request.tid < MwxAwdlPeer::rxBaTids &&
		    mwx_awdl_try_request_peer(sc, source, channel)) {
			counts.peerBaRxTidMask |= 1u << request.tid;
			counts.baTrace.log(mwx_now_us(), "RPEND", request.tid, request.ssn, request.token, channel);
			sc->sc_awdl_pending_rx_ba = {request, {}, channel, true};
			memcpy(sc->sc_awdl_pending_rx_ba.mac, source, ETHER_ADDR_LEN);
			return true;
		}
		if (onAway && (!sc->sc_awdl_rx_ba_enabled || !sc->sc_awdl_offchan_rx_ba)) {
			++counts.peerBaRxRejected;
			++counts.peerBaRxRejectResponder;
			auto *node = sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss ?
			    sc->sc_ic.ic_bss : &sc->sc_vif.vif_mn.ni;
			uint8_t decline[MtkAwdl::baRequestLength];
			MtkAwdl::buildBaResponse(decline, sc->sc_awdl_mac, source, request, IEEE80211_STATUS_REFUSED);
			if (!mwx_awdl_ba_send(sc, node, decline, sizeof(decline), channel))
				++counts.peerBaRxAwayDeclines;
			return true;
		}
	}
	MtkAwdl::BaResponse response;
	const bool hasResponse = MtkAwdl::parseBaResponse(frame, length, response);
	if (hasResponse && (response.parameters & MtkAwdl::baTidMask)!=(7u<<2))
		counts.peerBaRxLastStatus = response.status;

	if (!peerReady ||
	    !MtkAwdl::isPeerBaAction(frame, length, sc->sc_awdl_mac, peer.mac)) {
		++counts.peerBaRxRejected;
		++counts.peerBaRxRejectFilter;
		if (hasResponse)
			IOLog("MTK AWDL: ADDBA response rejected channel=%u BSSID=%02x:%02x:%02x:%02x:%02x:%02x\n",
			    channel, frame[16], frame[17], frame[18], frame[19], frame[20], frame[21]);
		return true;
	}

	auto &ba = peer.ba;
	const auto now = mwx_now_us();
	auto &llw = peer.llw;
	if (hasResponse && (response.parameters & MtkAwdl::baTidMask)==(7u<<2)) {
		if (onHome && llw.channel==channel && llw.response(response,now)) {
			counts.llwBa.status=response.status;
			if (llw.tx.accepted()) {
				++counts.llwBa.accepted;
				task_add(sc->sc_nswq,&sc->sc_awdl_ba_task);
			} else ++counts.llwBa.rejected;
		}
		return true;
	}
	if (length>=MtkAwdl::baDelbaLength && frame[25]==MtkAwdl::baDelba &&
	    (ItlAWDL::read16(frame+26)&0xf800)==0x7000) {
		if (llw.tx.active() || llw.tx.requested()) {
			llw.tx.onRecipientDelba(now);
			llw.confirmedUS=0;
			++counts.llwBa.delRx;
		}
		return true;
	}
	mwx_awdl_ba_expire(sc, now);
	MtkAwdl::BaRequest request;
	uint8_t rxTid = 0;
	uint16_t reason = 0;
	if (MtkAwdl::parseBaRequest(frame, length, request)) {
		counts.peerBaRxTidMask |= 1u << request.tid;
		if (request.tid >= MwxAwdlPeer::rxBaTids) {
			++counts.peerBaRxOtherTid;
			++counts.peerBaRxRejected;
			++counts.peerBaRxRejectFilter;
			return true;
		}
		auto &session = peer.rxBa[request.tid];
		session.pendingRequest = request;
		session.pending = true;
		counts.baTrace.log(now, "RREQ", request.tid, request.ssn, request.token, channel);
		if (visit.phase == Phase::Away)
			wakeup(&sc->sc_offchan);
		else
			task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
	} else if (MtkAwdl::parseOriginatorDelba(frame, length, rxTid) && rxTid < MwxAwdlPeer::rxBaTids &&
	    (peer.rxBa[rxTid].firmwareMayExist || peer.rxBa[rxTid].pending || peer.rxBa[rxTid].responsePending)) {
		auto &session = peer.rxBa[rxTid];
		session.active = session.pending = session.responsePending = false;
		session.stopping = true;
		counts.baTrace.log(now, "RDEL", rxTid, channel);
		if (visit.phase == Phase::Away)
			wakeup(&sc->sc_offchan);
		else
			task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
	} else if (hasResponse && ba.requested() && !ba.accepted() && response.token == ba.token &&
	    !(response.parameters & MtkAwdl::baTidMask)) {
		counts.baTrace.log(now, "TRESP", response.status, response.window(), response.token, channel);
		if (ba.accept(response, now, sc->sc_awdl_tx_amsdu)) {
			++counts.peerBaRespOk;
			if (visit.phase == Phase::Away)
				wakeup(&sc->sc_offchan);
			else
				task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
		} else if (response.status) {
			mwx_awdl_ba_error(sc, response.status, false);
		} else {
			++counts.peerBaRxRejected;
			++counts.peerBaRxRejectFilter;
		}
	} else if (MtkAwdl::parseRecipientDelba(frame, length, reason) &&
	    (ba.requested() || ba.active())) {
		ba.onRecipientDelba(now);
		++counts.peerBaDelba;
		counts.baTrace.log(now, "TDEL", reason, channel);
		IOLog("MTK AWDL: peer WCID %u TX BA DELBA reason=%u (re-arming)\n",
		    unsigned(MwxAwdlPeer::wcid), unsigned(reason));
		if (visit.phase == Phase::Away)
			wakeup(&sc->sc_offchan);
		else
			task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
	} else {
		++counts.peerBaRxRejected;
		++counts.peerBaRxRejectFilter;
	}
	return true;
}

static int
mwx_awdl_ba_send(struct mwx_softc *sc, struct ieee80211_node *node,
    const uint8_t *frame, size_t length, uint8_t visitChannel)
{
	const auto &visit = sc->sc_offchan;
	if (visitChannel) {
		if (visit.phase != Phase::Away || visit.away != visitChannel || visit.cancelled ||
		    !node || mwx_now_us() >= visit.visitEnd) return EBUSY;
	} else if (visit.phase != Phase::Home) {
		return EBUSY;
	}
	mbuf_t packet = nullptr;
	if (mbuf_getpacket(MBUF_DONTWAIT, &packet) || !packet)
		return ENOMEM;
	if (mbuf_maxlen(packet) < length) {
		mbuf_freem(packet);
		return ENOBUFS;
	}
	memcpy(mbuf_data(packet), frame, length);
	mbuf_setlen(packet, length);
	mbuf_pkthdr_setlen(packet, length);
	const bool llw = (length>=MtkAwdl::baRequestLength && frame[25]==MtkAwdl::baRequest && ((frame[27]>>2)&15)==7) ||
	    (length>=MtkAwdl::baDelbaLength && frame[25]==MtkAwdl::baDelba && (frame[27]&0xf8)==0x78);
	const auto tag = llw ? MwxAwdlTx::LlwAction :
	    frame[25] == MtkAwdl::baRequest ? MwxAwdlTx::BaRequest : MwxAwdlTx::BaAction;
	return mwx_tx(sc, packet, node, true, tag);
}

// The request reserves the next TID 0 sequence. The interface sends non-QoS
// data until the agreement commits or fails, leaving that sequence intact.
static bool
mwx_awdl_ba_hold_data(struct mwx_softc *sc, struct ieee80211_node *node, bool eligible, bool qos)
{
	if (!sc->sc_awdl_ba_enabled)
		return false;
	auto &peer = sc->sc_awdl_peer;
	auto &ba = peer.ba;
	const uint64_t now = mwx_now_us();
	mwx_awdl_ba_expire(sc, now);
	if (mwx_awdl_retry_pending(sc))
		return false;
	if (ba.requested()) {
		if (ba.holdData() && !sc->sc_awdl_peer_busy) {
			if (sc->sc_offchan.phase == Phase::Away)
				wakeup(&sc->sc_offchan);
			else
				task_add(sc->sc_nswq, &sc->sc_awdl_ba_task);
		}
		return qos || ba.holdData();
	}
	if (!eligible) {
		ba.prepareUntilUS = 0;
		return false;
	}
	const uint8_t curChan = sc->sc_offchan.phase == Phase::Home ? sc->sc_awdl_tx_channel :
	    (sc->sc_offchan.phase == Phase::Away && !sc->sc_offchan.cancelled ? sc->sc_offchan.away : 0);
	const uint8_t visitChannel = (!curChan || curChan == sc->sc_awdl_tx_channel) ? 0 : curChan;
	if (ba.sendDelba && !ba.firmwareMayExist) {
		uint8_t frame[MtkAwdl::baDelbaLength];
		MtkAwdl::buildDelba(frame, sc->sc_awdl_mac, peer.mac);
		ba.sendDelba = false;
		(void)mwx_awdl_ba_send(sc, node, frame, sizeof(frame), visitChannel);
		return false;
	}
	if (!ba.canRequest(now) || (!ba.attempts && ba.nextSequence < 4))
		return false;
	if (peer.inFlight) {
		if (!ba.prepareUntilUS)
			ba.prepareUntilUS = now + MwxAwdlPeer::TxBa::prepareUS;
		if (now < ba.prepareUntilUS)
			return true;
		ba.prepareUntilUS = 0;
		ba.nextRequestUS = now + MwxAwdlPeer::TxBa::prepareRetryUS;
		return false;
	}

	if (++sc->sc_awdl_ba_token == 0)
		++sc->sc_awdl_ba_token;
	ba.request(sc->sc_awdl_ba_token, now);
	uint8_t frame[MtkAwdl::baRequestLength];
	MtkAwdl::buildBaRequest(frame, sc->sc_awdl_mac, peer.mac, ba.token, ba.ssn,
	    sc->sc_awdl_tx_amsdu && !visitChannel && peer.channel >= 36);
	const int error = mwx_awdl_ba_send(sc, node, frame, sizeof(frame), visitChannel);
	if (error) {
		mwx_awdl_ba_error(sc, uint32_t(error), false, true);
		return false;
	}
	++sc->sc_awdl_completions.peerBaReqSent;
	sc->sc_awdl_completions.baTrace.log(now, "TREQ", ba.token, ba.ssn, curChan);
	return qos;
}

static MwxAwdlPeer::ChannelWidth
mwx_awdl_associated_width(struct mwx_softc *sc, struct ieee80211_node *node, uint8_t primary)
{
	const MwxAwdlPeer::ChannelWidth narrow{CMD_CBW_20MHZ, primary};
	if (sc->sc_awdl_max_bw <= 20 || sc->sc_awdl_radio_primary != primary || primary < 36)
		return narrow;
	if (sc->sc_awdl_standalone_chan && primary == sc->sc_awdl_standalone_chan)
		return MwxAwdlPeer::clampWidth(sc->sc_awdl_radio_width, primary, sc->sc_awdl_max_bw);
	if (!node || sc->sc_ic.ic_state != IEEE80211_S_RUN || !(node->ni_chan->ic_flags & IEEE80211_CHAN_5GHZ))
		return narrow;
	uint8_t code, center;
	mwx_node_chan_width(node, &code, &center);
	const auto assoc = MwxAwdlPeer::associatedWidth(primary, code, center);
	if (assoc.code == CMD_CBW_20MHZ || assoc != sc->sc_awdl_radio_width)
		return narrow;
	const auto width = MwxAwdlPeer::clampWidth(assoc, primary, sc->sc_awdl_max_bw);
	if (width.code == CMD_CBW_20MHZ)
		return narrow;

	const int edge = width.code == CMD_CBW_80MHZ ? 6 : 2;
	for (int sub = int(width.center) - edge; sub <= int(width.center) + edge; sub += 4) {
		if (sub < 36 || sub >= int(nitems(sc->sc_ic.ic_channels)))
			return narrow;
		const auto &channel = sc->sc_ic.ic_channels[sub];
		if (channel.ic_freq != 5000 + 5 * sub ||
		    (channel.ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_PASSIVE)))
			return narrow;
	}
	return width;
}

#include "MtkMwxOffchannel.inc"

uint8_t MtkMwx::getAwdlChannel(bool &allowed, uint8_t *visitHome, uint8_t *windowChannel)
{
	allowed = false;
	if (visitHome) *visitHome = 0;
	if (windowChannel) *windowChannel = 0;
	auto *sc = com;
	auto *loop = getMainWorkLoop();
	if (!sc || !loop || !loop->inGate())
		return 0;

	auto &ic = sc->sc_ic;
	auto *node = ic.ic_bss;
	uint8_t channel = 0;
	const bool hwReady = (sc->sc_hwtype == MWX_HW_MT7922 || sc->sc_hwtype == MWX_HW_MT7921) &&
	    sc->sc_fw_loaded && sc->sc_memh && !sc->sc_detaching && !sc->sc_suspended && !sc->sc_resetting;
	if (!hwReady)
		return 0;
	auto &v = sc->sc_offchan;
	if (v.phase == Phase::Recovery) return 0;
	if (visitHome) *visitHome = v.phase == Phase::Home ? 0 : v.home;
	if (windowChannel) *windowChannel = v.windowChannel();
	if (v.phase != Phase::Home) {
		allowed = v.phase == Phase::Away;
		return v.physical();
	}

	if (ic.ic_state == IEEE80211_S_RUN && (ic.ic_if.if_flags & IFF_RUNNING) &&
	    ic.ic_if.if_link_state == LINK_STATE_UP && node && node->ni_chan &&
	    node->ni_chan != IEEE80211_CHAN_ANYC) {
		sc->sc_awdl_standalone_chan = 0;
		const auto *associated = node->ni_chan;
		const unsigned index = ieee80211_chan2ieee(&ic, associated);
		const unsigned frequency = associated->ic_freq;
		if (index <= 255 && ((index <= 13 && frequency == 2407 + index * 5) ||
		                     (index >= 36 && frequency == 5000 + index * 5)))
			channel = uint8_t(index);
		sc->sc_awdl_assoc_channel = channel;
		allowed = ItlAWDL::fixedScheduleChannel(channel) &&
		    !(associated->ic_flags & (IEEE80211_CHAN_PASSIVE | IEEE80211_CHAN_DFS));
		if (allowed && sc->sc_awdl_dev_active) {
			constexpr uint32_t awdlRxBits = MT_WF_RFCR_DROP_OTHER_BSS |
			    MT_WF_RFCR_DROP_A3_BSSID | MT_WF_RFCR_DROP_A3_MAC |
			    MT_WF_RFCR_DROP_A2_BSSID | MT_WF_RFCR_DROP_MCAST |
			    MT_WF_RFCR_DROP_BCAST | MT_WF_RFCR_DROP_MCAST_FILTERED;
			const uint32_t curFilter = mwx_read(sc, MT_WF_RFCR(0));
			if (curFilter & awdlRxBits) {
				sc->sc_offchan_filter_bits |= curFilter & awdlRxBits;
				mwx_write(sc, MT_WF_RFCR(0), curFilter & ~awdlRxBits);
			}
		}
	} else {
		sc->sc_awdl_assoc_channel = 0;
		int standalone = 1;
		PE_parse_boot_argn("amtk_awdl_standalone", &standalone, sizeof(standalone));
		const bool busy = (sc->sc_flags & (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN)) ||
		    ic.ic_wcl_scan_active || ic.ic_wcl_scan_requested ||
		    ic.ic_state != IEEE80211_S_INIT || !(ic.ic_if.if_flags & IFF_RUNNING);
		uint8_t target = 0;
		if (standalone && !busy) {
			// Prefer 5 GHz social 149 (then 44) at up to 80 MHz for full-rate standalone AirDrop;
			// fall back to 2.4 GHz ch 6 only when neither 5 GHz social channel is regulatory-allowed.
			if (mwx_offchan_allowed(sc, 149)) target = 149;
			else if (mwx_offchan_allowed(sc, 44)) target = 44;
			else if (mwx_offchan_allowed(sc, 6)) target = 6;
		}
		if (target) {
			if (sc->sc_awdl_standalone_chan != target && !mwx_awdl_retry_pending(sc)) {
				ic.ic_ibss_chan = &ic.ic_channels[target];
				const uint32_t savedFilter = mwx_read(sc, MT_WF_RFCR(0));
				MwxOffchannel::Channel resolved{target, CMD_CBW_20MHZ, target};
				if (target >= 36)
					resolved = mwx_offchan_resolve_channel(sc, target, sc->sc_awdl_max_bw, false);
				int err = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH, true,
				    target, resolved.width, resolved.center);
				if (!err)
					err = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_CHANNEL_SWITCH, true,
					    target, resolved.width, resolved.center);
				if (err == 0) {
					constexpr uint32_t awdlRxBits = MT_WF_RFCR_DROP_OTHER_BSS |
					    MT_WF_RFCR_DROP_A3_BSSID | MT_WF_RFCR_DROP_A3_MAC |
					    MT_WF_RFCR_DROP_A2_BSSID | MT_WF_RFCR_DROP_MCAST |
					    MT_WF_RFCR_DROP_BCAST | MT_WF_RFCR_DROP_MCAST_FILTERED;
					sc->sc_offchan_filter_bits |= savedFilter & awdlRxBits;
					mwx_write(sc, MT_WF_RFCR(0), savedFilter & ~awdlRxBits);
					sc->sc_awdl_standalone_chan = target;
					sc->sc_awdl_radio_primary = target;
					sc->sc_awdl_radio_width = {resolved.width, resolved.center};
					mt7921_mac_set_timing(sc, target);
				}
			}
			if (sc->sc_awdl_standalone_chan == target) {
				channel = target;
				allowed = true;
			}
		} else {
			sc->sc_awdl_standalone_chan = 0;
		}
	}

	const uint8_t txChannel = allowed ? channel : 0;
	const auto width = mwx_awdl_associated_width(sc, node, txChannel);
	if (sc->sc_awdl_tx_channel != txChannel || sc->sc_awdl_width != width) {
		if (sc->sc_awdl_peer.active) {
			sc->sc_awdl_completions.baTrace.log(mwx_now_us(), "PCHW",
			    sc->sc_awdl_tx_channel, txChannel, sc->sc_awdl_width.mhz(), width.mhz());
			if (txChannel && sc->sc_awdl_tx_channel == txChannel)
				mwx_awdl_send_peer_delba(sc, txChannel);
		}
		if (sc->sc_awdl_tx_channel != txChannel)
			sc->sc_awdl_he.observedChannel = 0;
		sc->sc_awdl_tx_channel = txChannel;
		sc->sc_awdl_width = width;
		sc->sc_awdl_completions.peerBw = 20;
		sc->sc_awdl_peer.active = false;
		sc->sc_awdl_peer.ba.stop(MtkAwdl::PeerBaState::Idle);
		sc->sc_awdl_peer.llw.tx.stop(MtkAwdl::PeerBaState::Idle);
		sc->sc_awdl_peer.stopRxBa();
		MwxAwdlPeerFirmware firmware{sc};
		for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid)
			firmware.finishRxBa(tid, sc->sc_awdl_peer.channel);
		sc->sc_awdl_peer_requested_channel = 0;
		if (sc->sc_awdl_peer.bssMayExist || sc->sc_awdl_peer_busy)
			task_add(sc->sc_nswq, &sc->sc_awdl_peer_task);
		++sc->sc_awdl_channel_epoch;
		sc->sc_awdl_completions.unicastAcks = {};
		sc->sc_awdl_completions.awayAck = {};
		sc->sc_awdl_completions.verifiedCompletionLastUS = 0;
		sc->sc_awdl_completions.verifiedCompletionMaxUS = 0;
	}
	return channel;
}

IOReturn MtkMwx::transmitAwdlAnnouncement(const uint8_t *bytes, size_t length, MtkAwdl::TxKind kind,
                                          uint8_t expectedChannel, bool doorbell)
{
	bool allowed = false;
	const auto channel = getAwdlChannel(allowed);
	if (!allowed || channel != expectedChannel)
		return kIOReturnNotReady;
	auto *sc = com;
	if ((sc->sc_flags & (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN)) || !mwx_tx_has_room(sc, 4))
		return kIOReturnBusy;

	auto *node = (sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss) ?
	    sc->sc_ic.ic_bss : &sc->sc_vif.vif_mn.ni;
	if (!node || !bytes || length < 40 || length > 2048)
		return kIOReturnBadArgument;
	const bool eligible = kind == MtkAwdl::TxKind::DataBaEligible;
	const bool data = eligible || kind == MtkAwdl::TxKind::Data;
	if ((data || kind == MtkAwdl::TxKind::GroupData) && sc->sc_offchan.phase == Phase::Away &&
	    !sc->sc_offchan.canTransmitData(mwx_now_us()))
		return kIOReturnNotReady;
	if ((data || kind == MtkAwdl::TxKind::GroupData) && sc->sc_offchan.phase == Phase::Home &&
	    sc->sc_offchan.sessionMode == MtkAwdl::SessionMode::OffChannelSession &&
	    !sc->sc_offchan.allowHomeData)
		return kIOReturnNotReady;
	const bool qos = data && bytes[0] == 0x88;
	const bool llwData = data && MtkAwdl::isLLWData(bytes, length);
	const bool allowPeer = sc->sc_offchan.homeDataAllowed(channel, sc->sc_awdl_tx_channel) ||
	    sc->sc_offchan.awayDataAllowed(channel);
	if (data && allowPeer) {
		mwx_awdl_request_peer(sc, bytes + 4, channel);
		const bool dedicated = sc->sc_awdl_dev_active &&
		    sc->sc_awdl_peer.usableOnChannel(bytes + 4, channel, sc->sc_offchan.enabled,
		        sc->sc_awdl_tx_channel, sc->sc_awdl_width.code);
		const bool allowBaRequest = eligible && (sc->sc_offchan.phase == Phase::Home ||
		    mwx_now_us() + 20000ULL <= sc->sc_offchan.visitEnd);
		if ((qos && !dedicated) || (dedicated && !llwData && mwx_awdl_ba_hold_data(sc, node, allowBaRequest, qos)))
			return kIOReturnBusy;
	} else if (qos) {
		return kIOReturnBusy;
	}
	static constexpr MwxAwdlTx tags[] = {MwxAwdlTx::Sync, MwxAwdlTx::Service,
	    MwxAwdlTx::VerifiedService, MwxAwdlTx::Data, MwxAwdlTx::GroupData, MwxAwdlTx::Data,
	    MwxAwdlTx::UnicastMI};
	if (unsigned(kind) >= nitems(tags))
		return kIOReturnBadArgument;
	mbuf_t packet = nullptr;
	if (mbuf_getpacket(MBUF_DONTWAIT, &packet) || !packet)
		return kIOReturnNoMemory;
	if (length > mbuf_maxlen(packet)) {
		mbuf_freem(packet);
		return kIOReturnNoSpace;
	}
	auto *frame = static_cast<uint8_t *>(mbuf_data(packet));
	memcpy(frame, bytes, length);
	auto &ba = sc->sc_awdl_peer.ba;
	if (qos && !llwData)
		ItlAWDL::write16(frame + 22, ba.nextSequence << 4);
	mbuf_setlen(packet, length);
	mbuf_pkthdr_setlen(packet, length);
	if (mwx_tx(sc, packet, node, doorbell, tags[unsigned(kind)]) != 0)
		return kIOReturnIOError;
	if (llwData && qos && sc->sc_hwtype==MWX_HW_MT7922) {
		auto &llw = sc->sc_awdl_peer.llw;
		const auto &n = sc->sc_awdl_completions.llwNegotiation;
		const auto sn = ItlAWDL::read16(bytes+22)>>4;
		const auto now = mwx_now_us();
		const bool sampled = n.pending && n.expected==sn && now-n.requestedUS<500000 &&
		    sc->sc_offchan.phase==Phase::Home && channel==sc->sc_awdl_assoc_channel;
		if (!llw.tx.active()) {
			if (llw.channel!=channel) llw.run=0;
			llw.channel=channel;
		}
		llw.submitted(sn,now,sampled);
	}
	if (qos && !llwData && !ba.hardwareSequence)
		ba.submitted();
	return kIOReturnSuccess;
}

void MtkMwx::flushAwdlData()
{
	auto *loop = getMainWorkLoop();
	auto *sc = com;
	if (sc && loop && loop->inGate() && sc->sc_memh && !sc->sc_suspended && !sc->sc_resetting)
		mwx_write(sc, sc->sc_txq.mq_regbase + MT_DMA_CPU_IDX, sc->sc_txq.mq_prod);
}

bool MtkMwx::readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &counts)
{
	auto *loop = getMainWorkLoop();
	if (!com || !loop || !loop->inGate())
		return false;
	const auto now = mwx_now_us();
	const uint8_t curChan = com->sc_offchan.phase == Phase::Home ? com->sc_awdl_tx_channel :
	    (com->sc_offchan.phase == Phase::Away && !com->sc_offchan.cancelled ? com->sc_offchan.away : 0);
	mwx_awdl_ba_expire(com, now);
	auto &peer = com->sc_awdl_peer;
	const bool dataAllowed = com->sc_offchan.homeDataAllowed(curChan, com->sc_awdl_tx_channel) ||
	    com->sc_offchan.awayDataAllowed(curChan);
	for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid) {
		if (com->sc_awdl_amsdu[tid].active && now >= com->sc_awdl_amsdu[tid].rxTimeUS &&
		    now - com->sc_awdl_amsdu[tid].rxTimeUS >= 10000ULL)
			mwx_awdl_amsdu_drop_tid(com, tid);
	}
	if (peer.active) {
		bool needsRxBaService = false;
		const bool onPeerChan = dataAllowed &&
		    peer.usableOnChannel(peer.mac, curChan, com->sc_offchan.enabled,
		        com->sc_awdl_tx_channel, com->sc_awdl_width.code);
		mwx_llw_ba_poll(com,now,onPeerChan);
		for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid) {
			const auto &session = peer.rxBa[tid];
			if (session.active && com->sc_awdl_reorder[tid].expire(now, [this, &peer](const MtkAwdl::ReorderEntry<mbuf_t> &e) {
				    mwx_awdl_rx_deliver(com, e.packet, e.channel ? e.channel : peer.channel, e.rxTimeUS);
			    })) {
				++com->sc_awdl_completions.peerReorderTimeouts;
				++com->sc_awdl_completions.rxBaDiag.timeouts;
			}
			needsRxBaService |= session.stopping || session.pending || session.responsePending;
		}
		const bool needsTxBaCleanup = !peer.ba.active() && !peer.ba.requested() && peer.ba.firmwareMayExist;
		if ((needsRxBaService || needsTxBaCleanup) && onPeerChan &&
		    !com->sc_awdl_peer_busy && now >= com->sc_awdl_peer_retry_us) {
			if (com->sc_offchan.phase == Phase::Away)
				wakeup(&com->sc_offchan);
			else
				task_add(com->sc_nswq, &com->sc_awdl_ba_task);
		}
	}
	counts = com->sc_awdl_completions;
	counts.llwBa.state = uint8_t(peer.llw.tx.state);
	counts.llwBa.run = peer.llw.run;
	counts.llwBa.cleanup = peer.llw.cleanup();
	counts.llwBa.fallback = peer.active && (peer.llw.tx.requested() || peer.llw.cleanup() ||
	    (peer.llw.tx.active() && (com->sc_offchan.phase!=Phase::Home || curChan!=peer.llw.channel)));
	counts.peerWcid = MwxAwdlPeer::wcid;
	counts.peerWcidActive = dataAllowed && com->sc_awdl_dev_active &&
	    peer.usableOnChannel(peer.mac, curChan, com->sc_offchan.enabled,
	        com->sc_awdl_tx_channel, com->sc_awdl_width.code);
	counts.peerChannel = counts.peerWcidActive ? curChan : 0;
	counts.peerLastDataAckUS = counts.peerWcidActive ? peer.lastAckOnChannel(curChan) : 0;
	if (counts.peerWcidActive) {
		memcpy(counts.peerMac, peer.mac, sizeof(counts.peerMac));
		for (uint8_t tid = 0; tid < MwxAwdlPeer::rxBaTids; ++tid)
			if (peer.rxBa[tid].active)
				counts.peerBaRxActiveTidMask |= 1u << tid;
	}
	const auto &he = com->sc_awdl_he;
	counts.visitTxUntil = com->sc_offchan.txUntil();
	counts.visitTxNotBefore = com->sc_offchan.txNotBefore();
	counts.offchan = com->sc_offchan.enabled;
	counts.offchan2g = com->sc_offchan.twoGHz;
	counts.offchanRxOpen = com->sc_offchan.openUnicast;
	counts.offchanRxBa = com->sc_awdl_offchan_rx_ba;
	counts.offchanNormalSwitch = com->sc_offchan.normalSwitch;
	counts.ch149Allowed = mwx_offchan_allowed(com, 149);
	counts.ch44Allowed = mwx_offchan_allowed(com, 44);
	counts.ch6Allowed = mwx_offchan_allowed(com, 6);
	counts.rxBaDiag.head = com->sc_awdl_reorder[0].head;
	counts.rxBaDiag.queued = com->sc_awdl_reorder[0].queued;
	counts.visitsAvailable = counts.offchan &&
	    (com->sc_hwtype == MWX_HW_MT7922 || com->sc_hwtype == MWX_HW_MT7921) &&
	    !com->sc_offchan.paused && com->sc_offchan.home;
	counts.dwellMs = com->sc_offchan.dwellMs;
	counts.homeMs = com->sc_offchan.homeMs;
	counts.heEnabled = he.enabled;
	counts.bssHeReady = he.ready && peer.bssMayExist && com->sc_awdl_dev_active;
	counts.peerHeSeen = he.seen(peer.mac, peer.channel);
	counts.peerHeActive = counts.peerWcidActive && he.active;
	counts.peerFixedBa = com->sc_awdl_fixed_ba;
	counts.peerWtblProfile = uint8_t(com->sc_awdl_wtbl_profile);
	counts.peerMaxBw = com->sc_awdl_max_bw;
	counts.peerCapMask = com->sc_awdl_station_config.capMask;
	counts.peerMatchingSco = com->sc_awdl_station_config.matchingSco;
	counts.peerTwoStage = com->sc_awdl_station_config.twoStage;
	counts.peerBssConnected = com->sc_awdl_station_config.bssConnected;
	counts.peerApRole = com->sc_awdl_station_config.apRole;
	counts.peerRaFixed = com->sc_awdl_station_config.raFixed;
	counts.peerTuneGen = com->sc_awdl_tune_gen;
	counts.peerRxBaEnabled = com->sc_awdl_rx_ba_enabled;
	counts.peerBw = counts.peerWcidActive ? com->sc_awdl_peer.width.mhz() : 20;
	counts.radioBw = com->sc_awdl_width.mhz();
	counts.awayBw = com->sc_offchan.phase == Phase::Away ? com->sc_offchan.awayWidthMhz() : 20;
	counts.peerBaState = !com->sc_awdl_ba_enabled ? MtkAwdl::PeerBaState::Disabled :
	    counts.peerWcidActive ? com->sc_awdl_peer.ba.state : MtkAwdl::PeerBaState::Idle;
	counts.peerBaWinSize = counts.peerWcidActive ? com->sc_awdl_peer.ba.window : 0;
	counts.peerWcidErrors = com->sc_awdl_peer_errors;
	counts.peerWcidLastError = com->sc_awdl_peer_last_failure.code;
	counts.peerWcidFailStep = uint8_t(com->sc_awdl_peer_last_failure.step);
	counts.peerTxAmsdu = com->sc_awdl_tx_amsdu;
	counts.peerBaAmsdu = counts.peerWcidActive && com->sc_awdl_peer.ba.active() && com->sc_awdl_peer.ba.amsdu;
	return true;
}

IOReturn MtkMwx::setAwdlMacAddress(const uint8_t *mac, bool enable)
{
	auto *sc = com;
	auto *loop = getMainWorkLoop();
	if (!sc || !loop || !loop->inGate())
		return kIOReturnNotReady;
	if (enable && !MwxAwdlPeer::validPeerMac(mac))
		return kIOReturnBadArgument;
	if (sc->sc_offchan.phase != Phase::Home) {
		sc->sc_awdl_want_dev = enable;
		if (enable && !memcmp(sc->sc_awdl_mac, mac, ETHER_ADDR_LEN)) return kIOReturnSuccess;
		mwx_offchan_cancel(sc);
		return kIOReturnBusy;
	}
	sc->sc_awdl_want_dev = enable;
	if (!mwx_awdl_peer_radio_ready(sc) || sc->sc_detaching || sc->sc_resetting)
		return kIOReturnNotReady;

	if (enable && sc->sc_awdl_dev_active && memcmp(sc->sc_awdl_mac, mac, ETHER_ADDR_LEN) == 0)
		return kIOReturnSuccess;

	if (mwx_awdl_retry_pending(sc))
		return kIOReturnNotReady;
	if (mwx_awdl_peer_shutdown(sc, true, true, 4) != 0)
		return kIOReturnIOError;
	if (!enable) {
		sc->sc_awdl_he.observedChannel = 0;
		sc->sc_awdl_he.fallbackChannel = 0;
		memset(sc->sc_awdl_mac, 0, ETHER_ADDR_LEN);
		return kIOReturnSuccess;
	}
	if (!sc->sc_awdl_want_dev || !mwx_awdl_peer_radio_ready(sc) ||
	    sc->sc_resetting || sc->sc_detaching)
		return kIOReturnNotReady;

	sc->sc_awdl_peer_busy = true;
	memcpy(sc->sc_awdl_mac, mac, ETHER_ADDR_LEN);
	const auto error = mt7921_mcu_awdl_dev_update(sc, sc->sc_awdl_mac, 1);
	sc->sc_awdl_dev_active = !error;
	if (error)
		mwx_awdl_peer_error(sc, {MwxAwdlPeer::FailStep::DevUpdate, error});
	mwx_awdl_peer_unlock(sc);
	return error ? kIOReturnIOError : kIOReturnSuccess;
}

static void
mwx_awdl_reset_tune_stats(struct mwx_softc *sc)
{
	auto &counts = sc->sc_awdl_completions;
	counts.peerTxSampleRequests = 0;
	counts.peerTxStatus = {};
	counts.peerAggTxSent = 0;
	counts.peerAggTxFailed = 0;
	counts.peerAggTxAway = 0;
	counts.peerAggTxHome = 0;
	counts.peerNonAggTxSent = 0;
	counts.peerNonAggTxFailed = 0;
	counts.peerAggLastStatus = 0;
	counts.peerBaReqSent = 0;
	counts.peerBaReqAcked = 0;
	counts.peerBaReqFailed = 0;
	counts.peerBaRxRespAcked = 0;
	counts.peerBaRxRespFailed = 0;
	counts.peerReorderDrops = 0;
	counts.peerReorderTimeouts = 0;
	counts.rxBaDiag = {};
	counts.baTrace = {};
	counts.peerBaRespOk = 0;
	counts.peerBaDelba = 0;
	counts.peerBaErrors = 0;
	counts.peerBaLastError = 0;
	counts.peerWcidErrors = 0;
	counts.peerWcidEvicts = 0;
	counts.peerWcidLastError = 0;
	counts.peerWcidFailStep = 0;
	sc->sc_awdl_peer_errors = 0;
	sc->sc_awdl_peer_last_failure = {};
	sc->sc_awdl_txs_sampling = 0;
	sc->sc_awdl_rate_idx = 0;
	sc->sc_awdl_rate_acks = 0;
	sc->sc_awdl_rate_window = 0;
	sc->sc_awdl_rate_fails = 0;
	sc->sc_awdl_rate_consec_fails = 0;
	sc->sc_awdl_rate_hold = 0;
	counts.txRateIdx = 0;
	sc->sc_awdl_last_peer_txd_valid = false;
	sc->sc_awdl_peer_rxv0 = 0;
	sc->sc_awdl_peer_rxv_samples = 0;
	memset(sc->sc_awdl_peer_rxv_mode, 0, sizeof(sc->sc_awdl_peer_rxv_mode));
	memset(sc->sc_awdl_peer_rxv_bw, 0, sizeof(sc->sc_awdl_peer_rxv_bw));
	memset(sc->sc_awdl_peer_rxv_nss, 0, sizeof(sc->sc_awdl_peer_rxv_nss));
}

IOReturn MtkMwx::tuneAwdlPeer(const MtkAwdl::PeerTuneRequest &req)
{
	auto *sc = com;
	auto *loop = getMainWorkLoop();
	if (!sc || !loop || !loop->inGate() || sc->sc_detaching || sc->sc_resetting || sc->sc_suspended)
		return kIOReturnNotReady;

	const bool hasConfigChange = req.setHe || req.setTxAmsdu || req.setFixedBa || req.setMaxBw || req.setCapMask ||
	    req.setMatchingSco || req.setTwoStage || req.setBssConnected ||
	    req.setApRole || req.setRaFixed || req.setOffchanRxBa || req.setTxBa;

	auto &v = sc->sc_offchan;
	if (v.phase != Phase::Home && (hasConfigChange || req.setHe || req.setWtblPatch)) {
		mwx_offchan_cancel(sc);
		return kIOReturnBusy;
	}
	if (req.tunesVisits()) {
		if (req.setOffchan) {
			v.enabled = req.offchan;
			if (v.enabled) { v.paused = false; v.retryAfter = 0; v.homeSince = mwx_now_us(); }
			else if (v.phase == Phase::Home) mwx_offchan_release_filter(sc);
		}
		if (req.setOffchan2g) v.twoGHz = req.offchan2g;
		if (req.setOffchanRxOpen) v.openUnicast = req.offchanRxOpen;
		if (req.setOffchanNormalSwitch) v.normalSwitch = req.offchanNormalSwitch;
		if (req.dwellMs) { v.dwellMs = req.dwellMs; v.dwellTuned = true; }
		if (req.homeMs) { v.homeMs = req.homeMs; v.homeTuned = true; }
		mwx_offchan_cancel(sc);
		mwx_offchan_publish(sc);
		if (!hasConfigChange && !req.setHe && !req.setWtblPatch) return kIOReturnSuccess;
	}
	if (!hasConfigChange && !req.setWtblPatch && req.dumpWtbl) {
		if (req.resetStats)
			mwx_awdl_reset_tune_stats(sc);
		return kIOReturnSuccess;
	}

	if (!hasConfigChange && req.setWtblPatch) {
		if (!sc->sc_awdl_peer.active || sc->sc_awdl_peer_busy)
			return kIOReturnNotReady;
		uint32_t oldVal = 0, newVal = 0;
		if (!mwx_patch_wtbl_lmac(sc, MwxAwdlPeer::wcid, req.wtblDw,
		    req.wtblMask, req.wtblVal, oldVal, newVal))
			return kIOReturnIOError;
		sc->sc_awdl_wtbl_patch_valid = true;
		sc->sc_awdl_wtbl_patch_dw = req.wtblDw;
		sc->sc_awdl_wtbl_patch_old = oldVal;
		sc->sc_awdl_wtbl_patch_new = newVal;
		if (req.resetStats)
			mwx_awdl_reset_tune_stats(sc);
		IOLog("MTK AWDL: wtbl patch wcid=%u dw=%u old=0x%08x mask=0x%08x val=0x%08x -> new=0x%08x\n",
		    unsigned(MwxAwdlPeer::wcid), unsigned(req.wtblDw), oldVal,
		    req.wtblMask, req.wtblVal, newVal);
		return kIOReturnSuccess;
	}

	const bool prevActive = sc->sc_awdl_peer.active;
	const uint8_t prevChannel = sc->sc_awdl_peer.channel;
	uint8_t prevMac[IEEE80211_ADDR_LEN] = {};
	if (prevActive)
		memcpy(prevMac, sc->sc_awdl_peer.mac, sizeof(prevMac));

	// Safely tear down WCID 14 + BSS 1 + TX/RX BA (sending DELBA first) while keeping DEV_INFO and en0 untouched.
	if (mwx_awdl_peer_shutdown(sc, mwx_awdl_peer_radio_ready(sc), false, 5) != 0)
		return kIOReturnIOError;

	if (req.setHe)
		sc->sc_awdl_he.configure(req.he, sc->sc_ic.ic_caps & IEEE80211_C_HE);
	if (req.setTxAmsdu) {
		sc->sc_awdl_tx_amsdu = req.txAmsdu;
		sc->sc_awdl_station_config.txAmsdu = req.txAmsdu;
	}
	if (req.setFixedBa)
		sc->sc_awdl_fixed_ba = req.fixedBa;
	if (req.setMaxBw)
		sc->sc_awdl_max_bw = MwxAwdlPeer::sanitizeMaxBw(req.maxBw);
	if (req.setCapMask)
		sc->sc_awdl_station_config.capMask = req.capMask & MwxAwdlPeer::capMaskAll;
	if (req.setMatchingSco)
		sc->sc_awdl_station_config.matchingSco = req.matchingSco;
	if (req.setTwoStage)
		sc->sc_awdl_station_config.twoStage = req.twoStage;
	if (req.setBssConnected)
		sc->sc_awdl_station_config.bssConnected = req.bssConnected;
	if (req.setApRole)
		sc->sc_awdl_station_config.apRole = req.apRole;
	if (req.setRaFixed)
		sc->sc_awdl_station_config.raFixed = req.raFixed <= MwxAwdlPeer::raFixedMax ? req.raFixed : 0;
	if (req.setTxBa)
		sc->sc_awdl_ba_enabled = req.txBa;
	if (req.setOffchanRxBa)
		sc->sc_awdl_offchan_rx_ba = sc->sc_awdl_rx_ba_enabled && req.offchanRxBa;

	auto *node = (sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss) ? sc->sc_ic.ic_bss : nullptr;
	sc->sc_awdl_width = mwx_awdl_associated_width(sc, node, sc->sc_awdl_tx_channel);
	sc->sc_awdl_completions.peerBw = 20;
	sc->sc_awdl_completions.peerRaFixedStatus = 0;
	sc->sc_awdl_peer_retry_us = 0;

	if (req.resetStats)
		mwx_awdl_reset_tune_stats(sc);

	++sc->sc_awdl_tune_gen;
	const bool rebuild = prevActive && prevChannel && prevChannel == sc->sc_awdl_tx_channel &&
	    MwxAwdlPeer::validPeerMac(prevMac);
	IOLog("MTK AWDL: hot-tune gen=%u fixed_ba=%u max_bw=%u width=%u cap_mask=0x%02x sco=%u two_stage=%u bss_conn=%u ap_role=%u ra_fixed=%u rebuild=%u\n",
	    sc->sc_awdl_tune_gen, unsigned(sc->sc_awdl_fixed_ba), unsigned(sc->sc_awdl_max_bw),
	    unsigned(sc->sc_awdl_width.mhz()), unsigned(sc->sc_awdl_station_config.capMask),
	    unsigned(sc->sc_awdl_station_config.matchingSco),
	    unsigned(sc->sc_awdl_station_config.twoStage),
	    unsigned(sc->sc_awdl_station_config.bssConnected),
	    unsigned(sc->sc_awdl_station_config.apRole),
	    unsigned(sc->sc_awdl_station_config.raFixed), unsigned(rebuild));
	if (rebuild)
		mwx_awdl_request_peer(sc, prevMac, prevChannel);
	return kIOReturnSuccess;
}

bool MtkMwx::readAwdlWtblDiag(MtkAwdl::WtblDiag &diag)
{
	auto *sc = com;
	auto *loop = getMainWorkLoop();
	diag = {};
	if (!sc || !loop || !loop->inGate() || !mwx_awdl_peer_radio_ready(sc) ||
	    sc->sc_detaching || sc->sc_resetting || sc->sc_hard_reset)
		return false;

	const auto *ap = (sc->sc_ic.ic_state == IEEE80211_S_RUN) ? sc->sc_ic.ic_bss : nullptr;
	const uint16_t infraWcid = ap ? reinterpret_cast<const struct mwx_node *>(ap)->wcid : 0;
	diag.infraWcid = infraWcid;
	diag.peerWcid = MwxAwdlPeer::wcid;
	if (infraWcid > 0 && infraWcid < 128)
		diag.infraValid = mwx_read_wtbl_lmac(sc, infraWcid, diag.infraWtbl, 32);
	diag.peerValid = mwx_read_wtbl_lmac(sc, MwxAwdlPeer::wcid, diag.peerWtbl, 32);
	if (sc->sc_awdl_peer_wtbl_prera_valid) {
		memcpy(diag.peerPreRaWtbl, sc->sc_awdl_peer_wtbl_prera, sizeof(diag.peerPreRaWtbl));
		diag.preRaValid = true;
	}
	if (sc->sc_awdl_last_infra_txd_valid) {
		memcpy(diag.infraTxd, sc->sc_awdl_last_infra_txd, sizeof(diag.infraTxd));
		diag.infraTxdValid = true;
	}
	if (sc->sc_awdl_last_peer_txd_valid) {
		memcpy(diag.peerTxd, sc->sc_awdl_last_peer_txd, sizeof(diag.peerTxd));
		diag.peerTxdValid = true;
	}
	if (sc->sc_awdl_wtbl_patch_valid) {
		diag.patchValid = true;
		diag.patchDw = sc->sc_awdl_wtbl_patch_dw;
		diag.patchOld = sc->sc_awdl_wtbl_patch_old;
		diag.patchNew = sc->sc_awdl_wtbl_patch_new;
	}
	const auto &hd = sc->sc_awdl_he_diag;
	snprintf(diag.heCounters, sizeof(diag.heCounters),
	    "total=%u chanMis=%u frag=%u filt=%u parseFail=%u noSync=%u tlv17=%u badIe=%u heFound=%u",
	    hd.total, hd.chanMismatch, hd.fragOrShort, hd.peerFiltered,
	    hd.parseFail, hd.noSync, hd.tlv17Seen, hd.tlv17BadIe, hd.heFound);
	memcpy(diag.hePsf, hd.psf, sizeof(diag.hePsf));
	memcpy(diag.heMif, hd.mif, sizeof(diag.heMif));
	memcpy(diag.heTlv17, hd.tlv17, sizeof(diag.heTlv17));
	memcpy(diag.heExt35, hd.ext35, sizeof(diag.heExt35));
	memcpy(diag.peerTlv7, hd.tlv7, sizeof(diag.peerTlv7));
	memcpy(diag.peerTlv12, hd.tlv12, sizeof(diag.peerTlv12));
	memcpy(diag.peerTlv18, hd.tlv18, sizeof(diag.peerTlv18));
	if (sc->sc_awdl_peer_rxv_samples && sc->sc_awdl_peer_rxv0) {
		const uint32_t v0 = sc->sc_awdl_peer_rxv0;
		const uint32_t mode = MWX_PRXV_TX_MODE(v0);
		uint32_t idx = MWX_PRXV_TX_RATE(v0);
		uint32_t nss = MWX_PRXV_NSTS(v0) + 1;
		const uint32_t bwIdx = MWX_PRXV_FRAME_MODE(v0) & 3;
		static const unsigned bwMhz[4] = { 20, 40, 80, 160 };
		const uint32_t sgi = MWX_PRXV_SGI(v0);
		const uint32_t ldpc = MWX_PRXV_LDPC(v0);
		const uint32_t stbc = MWX_PRXV_STBC(v0);
		const char *modeName =
		    mode == MT_PHY_TYPE_CCK ? "CCK" :
		    mode == MT_PHY_TYPE_OFDM ? "OFDM" :
		    mode == MT_PHY_TYPE_HT ? "HT" :
		    mode == MT_PHY_TYPE_HT_GF ? "HT_GF" :
		    mode == MT_PHY_TYPE_VHT ? "VHT" :
		    mode == MT_PHY_TYPE_HE_SU ? "HE_SU" :
		    mode == MT_PHY_TYPE_HE_EXT_SU ? "HE_EXT" :
		    mode == MT_PHY_TYPE_HE_TB ? "HE_TB" :
		    mode == MT_PHY_TYPE_HE_MU ? "HE_MU" : "UNK";
		if (mode == MT_PHY_TYPE_HT || mode == MT_PHY_TYPE_HT_GF) {
			nss = (idx >> 3) + 1;
			idx &= 7;
		} else if (mode == MT_PHY_TYPE_VHT || mode >= MT_PHY_TYPE_HE_SU) {
			idx &= 0xf;
		}
		uint32_t phyMbps = 0;
		if (mode >= MT_PHY_TYPE_HE_SU && mode <= MT_PHY_TYPE_HE_MU && idx <= 11) {
			phyMbps = (mwx_he_rate[bwIdx][idx] * nss + 5) / 10;
		} else if (mode >= MT_PHY_TYPE_HT && mode <= MT_PHY_TYPE_VHT && idx <= 9) {
			uint32_t rate100k = mwx_vht_rate[bwIdx][idx] * nss;
			if (sgi)
				rate100k = rate100k * 10 / 9;
			phyMbps = (rate100k + 5) / 10;
		}
		const char *giName = mode >= MT_PHY_TYPE_HE_SU ?
		    (sgi == 0 ? "GI0.8" : sgi == 1 ? "GI1.6" : "GI3.2") :
		    (sgi ? "SGI" : "LGI");
		snprintf(diag.peerRxRate, sizeof(diag.peerRxRate),
		    "%s %uMHz %uSS MCS%u %s%s%s (~%uM) n=%u raw=0x%08x | mode(leg/ht/vht/he)=%u/%u/%u/%u bw(20/40/80)=%u/%u/%u nss(1/2)=%u/%u",
		    modeName, bwMhz[bwIdx], nss, idx, giName,
		    ldpc ? " LDPC" : "", stbc ? " STBC" : "",
		    phyMbps, sc->sc_awdl_peer_rxv_samples, v0,
		    sc->sc_awdl_peer_rxv_mode[0], sc->sc_awdl_peer_rxv_mode[1],
		    sc->sc_awdl_peer_rxv_mode[2], sc->sc_awdl_peer_rxv_mode[3],
		    sc->sc_awdl_peer_rxv_bw[0], sc->sc_awdl_peer_rxv_bw[1], sc->sc_awdl_peer_rxv_bw[2],
		    sc->sc_awdl_peer_rxv_nss[0], sc->sc_awdl_peer_rxv_nss[1]);
	} else {
		snprintf(diag.peerRxRate, sizeof(diag.peerRxRate), "none (samples=0)");
	}
	diag.diagGen = ++sc->sc_awdl_wtbl_diag_gen;
	diag.valid = diag.infraValid || diag.peerValid;
	return diag.valid;
}
#endif

void
MtkMwx::debugPoll()
{
	struct mwx_softc *sc = com;
	struct ieee80211com *ic;
	static uint32_t polls, last_intr_calls;
	static uint32_t last_txq_dma = 0xffffffff, last_mcu_dma = 0xffffffff;
	static uint32_t txq_stuck, mcu_stuck, last_reset_poll;
	static int stall_dumped;
	uint32_t sta, ena, lp, mcu;
	uint32_t tq_cpu, tq_dma, mq_cpu, mq_dma;
	int verbose;

	if (sc == NULL || !sc->sc_fw_loaded || sc->sc_resetting ||
	    sc->sc_suspended)
		return;
	ic = &sc->sc_ic;
	polls++;
#if MTK_PERF
	mp_set(mp_gauge_state, ic->ic_state);
	mp_set(mp_gauge_tx_full, sc->sc_tx_full_cnt);
	mp_set(mp_gauge_tx_ba_agreements, ic->ic_stats.is_ht_tx_ba_agreements);
	mp_set(mp_gauge_tx_free, mwx_dma_free_slots(&sc->sc_txq));
	mp_set(mp_gauge_txwi_free, sc->sc_txwi.mt_nfree);
	mp_set(mp_gauge_tx_oactive, ifq_is_oactive(&ic->ic_if.if_snd));
	mp_set(mp_gauge_ba_gap_timeout, ic->ic_stats.is_ht_rx_ba_window_gap_timeout);
	mp_set(mp_gauge_ba_lost, ic->ic_stats.is_ht_rx_ba_frame_lost);
	mp_set(mp_gauge_ba_below, ic->ic_stats.is_ht_rx_frame_below_ba_winstart);
	mp_set(mp_gauge_ba_above, ic->ic_stats.is_ht_rx_frame_above_ba_winend);
	mp_set(mp_gauge_tooshort, ic->ic_stats.is_rx_tooshort);
	mp_set(mp_gauge_decap, ic->ic_stats.is_rx_decap);
	mp_set(mp_gauge_nombuf, ic->ic_stats.is_rx_nombuf);
	mp_set(mp_gauge_rx_fill_fail, sc->sc_rx_fill_fail);
	mp_set(mp_gauge_amsdu_pending, sc->sc_amsdu_n);
#endif

	/*
	 * net80211 sends AUTH / ASSOC_REQ once and then waits the whole 5 s
	 * management timer before rescanning every channel. A single lost
	 * frame (seen on 2.4 GHz: AUTH answered, ASSOC response never came)
	 * thus cost ~20 s at boot. Retransmit like mac80211 does, once per
	 * poll, up to three times.
	 */
	{
		auto &retry = sc->sc_mgmt_retry;
		switch (retry.next(ic, sc->sc_assoc_gen)) {
		case mwx_mgmt_retry::Wait:
			break;
		case mwx_mgmt_retry::Send:
			MWX_DEV_LOG(sc, "mgmt retry %u type=0x%x seq=%u\n",
			    retry.attempts, retry.type, retry.seq);
			IEEE80211_SEND_MGMT(ic, ic->ic_bss, retry.type, retry.seq);
			break;
		case mwx_mgmt_retry::Exhausted:
			if (ic->ic_state == IEEE80211_S_AUTH && ic->ic_ft.phase == FT_AUTHENTICATING) {
				MWX_DEV_LOG(sc, "FT authentication timeout, restarting SAE\n");
				ieee80211_ft_rx_auth(ic, ic->ic_bss, NULL, 0, IEEE80211_STATUS_UNSPECIFIED);
				break;
			}
#ifdef AIRPORT_WCL
			/* Each successful retransmission rearms the management timer.
			 * The watchdog may never get to retire this candidate. */
			if (ieee80211_wcl_candidate_failed(ic, IEEE80211_STATUS_UNSPECIFIED))
				break;
#endif
			MWX_DEV_LOG(sc, "management retries exhausted in state %d\n", ic->ic_state);
			ieee80211_new_state(ic, IEEE80211_S_INIT, -1);
			break;
		}
	}

	sta = mwx_read(sc, MT_WFDMA0_HOST_INT_STA);
	ena = mwx_read(sc, MT_WFDMA0_HOST_INT_ENA);
	{
		uint64_t now_ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
		(void)mwx_traffic_active(sc, now_ns);
	}
	lp = mwx_read(sc, MT_CONN_ON_LPCTL);
	mcu = mwx_read(sc, MT_MCU_CMD);
	tq_cpu = mwx_read(sc, sc->sc_txq.mq_regbase + MT_DMA_CPU_IDX);
	tq_dma = mwx_read(sc, sc->sc_txq.mq_regbase + MT_DMA_DMA_IDX);
	mq_cpu = mwx_read(sc, sc->sc_txmcuq.mq_regbase + MT_DMA_CPU_IDX);
	mq_dma = mwx_read(sc, sc->sc_txmcuq.mq_regbase + MT_DMA_DMA_IDX);

	txq_stuck = (tq_cpu != tq_dma && tq_dma == last_txq_dma) ?
	    txq_stuck + 1 : 0;
	mcu_stuck = (mq_cpu != mq_dma && mq_dma == last_mcu_dma) ?
	    mcu_stuck + 1 : 0;
	last_txq_dma = tq_dma;
	last_mcu_dma = mq_dma;

	verbose = (sta & sc->sc_intr_mask) != 0 || polls % 30 == 0 ||
	    txq_stuck == 2 || mcu_stuck == 2;
	if (verbose) {
		struct ifnet *ifp = &ic->ic_if;
		char drops[160];
		size_t off = 0;
		int i;

		MWX_DEV_LOG(sc,
		    "poll state=%d chan=%u intr_calls=%u sta=0x%08x ena=0x%08x lpctl=0x%08x mcu_cmd=0x%08x\n",
		    ic->ic_state,
		    ic->ic_bss ? ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan) : 0,
		    mwx_intr_calls, sta, ena, lp, mcu);
		MWX_DEV_LOG(sc,
		    "poll txq cpu=%u dma=%u | txmcu cpu=%u dma=%u | rxq cpu=%u dma=%u cons=%u | rxmcu cpu=%u dma=%u cons=%u\n",
		    tq_cpu, tq_dma, mq_cpu, mq_dma,
		    mwx_read(sc, sc->sc_rxq.mq_regbase + MT_DMA_CPU_IDX),
		    mwx_read(sc, sc->sc_rxq.mq_regbase + MT_DMA_DMA_IDX),
		    sc->sc_rxq.mq_cons,
		    mwx_read(sc, sc->sc_rxmcuq.mq_regbase + MT_DMA_CPU_IDX),
		    mwx_read(sc, sc->sc_rxmcuq.mq_regbase + MT_DMA_DMA_IDX),
		    sc->sc_rxmcuq.mq_cons);
		drops[0] = 0;
		for (i = 0; i < MWX_RX_DROP_REASONS &&
		    mwx_rx_drop_name[i] != NULL && off < sizeof(drops) - 24; i++)
			off += snprintf(drops + off, sizeof(drops) - off,
			    "%s=%u ", mwx_rx_drop_name[i], mwx_rx_drop_cnt[i]);
		MWX_DEV_LOG(sc,
		    "stats rx_hwdec=%u rx_swdec=%u ipkts=%llu ierr=%llu opkts=%llu oerr=%llu hwdrop[%s] dup=%u wrongbss=%u wrongdir=%u notassoc=%u unenc=%u wepfail=%u decap=%u decryptcrc=%u ccmp_replay=%u ccmp_dec=%u tooshort=%u nombuf=%u ba_below=%u ba_above=%u\n",
		    mwx_rx_hwdec_cnt, mwx_rx_swdec_cnt,
		    (unsigned long long)(ifp->netStat ? ifp->netStat->inputPackets : 0),
		    (unsigned long long)(ifp->netStat ? ifp->netStat->inputErrors : 0),
		    (unsigned long long)(ifp->netStat ? ifp->netStat->outputPackets : 0),
		    (unsigned long long)(ifp->netStat ? ifp->netStat->outputErrors : 0), drops,
		    ic->ic_stats.is_rx_dup, ic->ic_stats.is_rx_wrongbss,
		    ic->ic_stats.is_rx_wrongdir, ic->ic_stats.is_rx_notassoc,
		    ic->ic_stats.is_rx_unencrypted, ic->ic_stats.is_rx_wepfail,
		    ic->ic_stats.is_rx_decap, ic->ic_stats.is_rx_decryptcrc,
		    ic->ic_stats.is_ccmp_replays, ic->ic_stats.is_ccmp_dec_errs,
		    ic->ic_stats.is_rx_tooshort, ic->ic_stats.is_rx_nombuf,
		    ic->ic_stats.is_ht_rx_frame_below_ba_winstart,
		    ic->ic_stats.is_ht_rx_frame_above_ba_winend);
	}
	if (verbose)
		MWX_DEV_LOG(sc,
		    "ba gap_timeout=%u frame_lost=%u slide=%u jump=%u below=%u bar_rx=%u rx_agreements=%u drv_ctl=%u drv_bar=%u\n",
		    ic->ic_stats.is_ht_rx_ba_window_gap_timeout,
		    ic->ic_stats.is_ht_rx_ba_frame_lost,
		    ic->ic_stats.is_ht_rx_ba_window_slide,
		    ic->ic_stats.is_ht_rx_ba_window_jump,
		    ic->ic_stats.is_ht_rx_frame_below_ba_winstart,
		    ieee80211_bar_rx_count,
		    ic->ic_stats.is_ht_rx_ba_agreements, mwx_rx_ctl_cnt,
		    mwx_rx_bar_cnt);
	if (verbose)
		MWX_DEV_LOG(sc,
		    "tx txwi_free=%u ring_free=%d full=%u oactive=%d tx_ba=%u amsdu=%d\n",
		    sc->sc_txwi.mt_nfree, mwx_dma_free_slots(&sc->sc_txq),
		    sc->sc_tx_full_cnt, ifq_is_oactive(&ic->ic_if.if_snd) ? 1 : 0,
		    ic->ic_stats.is_ht_tx_ba_agreements, sc->sc_tx_amsdu);
#if defined(MTK_AWDL_HAL)
	if (verbose && (sc->sc_awdl_dev_active ||
	    sc->sc_awdl_completions.sent || sc->sc_awdl_completions.failed ||
	    sc->sc_awdl_completions.dataSent || sc->sc_awdl_completions.dataFailed)) {
		const auto &ac = sc->sc_awdl_completions;
		MWX_DEV_LOG(sc,
		    "awdl chan=%u dev=%d sent=%u fail=%u svc=%u/%u ver=%u data=%u/%u ucast=%u last=%u rate=%u\n",
		    sc->sc_awdl_tx_channel, sc->sc_awdl_dev_active,
		    ac.sent, ac.failed, ac.serviceSent, ac.serviceFailed,
		    ac.verifiedServiceSent, ac.dataSent, ac.dataFailed,
		    ac.unicastReportedSent, ac.lastStatus, sc->sc_awdl_rate_idx);
	}
#endif
	if (verbose && mwx_rxr_total != 0) {
		MWX_DEV_LOG(sc,
		    "rxrate n=%u mode[cck=%u ofdm=%u ht=%u vht=%u he=%u] bw[20=%u 40=%u 80=%u 160=%u] nss[1=%u 2=%u] "
		    "mcs[0=%u 1=%u 2=%u 3=%u 4=%u 5=%u 6=%u 7=%u 8=%u 9=%u 10=%u 11=%u] sgi=%u stbc=%u ldpc=%u\n",
		    mwx_rxr_total, mwx_rxr_mode[0], mwx_rxr_mode[1],
		    mwx_rxr_mode[2] + mwx_rxr_mode[3], mwx_rxr_mode[4],
		    mwx_rxr_mode[8] + mwx_rxr_mode[9] + mwx_rxr_mode[10] +
		    mwx_rxr_mode[11],
		    mwx_rxr_bw[0], mwx_rxr_bw[1], mwx_rxr_bw[2], mwx_rxr_bw[3],
		    mwx_rxr_nss[0], mwx_rxr_nss[1],
		    mwx_rxr_mcs[0], mwx_rxr_mcs[1], mwx_rxr_mcs[2], mwx_rxr_mcs[3],
		    mwx_rxr_mcs[4], mwx_rxr_mcs[5], mwx_rxr_mcs[6], mwx_rxr_mcs[7],
		    mwx_rxr_mcs[8], mwx_rxr_mcs[9], mwx_rxr_mcs[10], mwx_rxr_mcs[11],
		    mwx_rxr_sgi, mwx_rxr_stbc, mwx_rxr_ldpc);
		/* per-interval histogram */
		memset(mwx_rxr_mode, 0, sizeof(mwx_rxr_mode));
		memset(mwx_rxr_bw, 0, sizeof(mwx_rxr_bw));
		memset(mwx_rxr_nss, 0, sizeof(mwx_rxr_nss));
		memset(mwx_rxr_mcs, 0, sizeof(mwx_rxr_mcs));
		mwx_rxr_sgi = mwx_rxr_stbc = mwx_rxr_ldpc = mwx_rxr_total = 0;
	}
	last_intr_calls = mwx_intr_calls;

	if (txq_stuck == 2 && !stall_dumped && tq_dma < sc->sc_txq.mq_count) {
		struct mwx_desc *d = &sc->sc_txq.mq_desc[tq_dma];
		struct mwx_txwi *mt = sc->sc_txq.mq_data[tq_dma].md_txwi;

		stall_dumped = 1;
		MWX_DEV_LOG(sc,
		    "TX STALL ring idx=%u desc buf0=0x%08x ctrl=0x%08x buf1=0x%08x info=0x%08x\n",
		    tq_dma, le32toh(d->buf0), le32toh(d->ctrl),
		    le32toh(d->buf1), le32toh(d->info));
		if (mt != NULL && mt->mt_desc != NULL) {
			struct mt76_txwi *t = mt->mt_desc;
			MWX_DEV_LOG(sc,
			    "TX STALL txwi idx=%u addr=0x%08x w=%08x %08x %08x %08x %08x %08x %08x %08x msdu=%04x ptr0=0x%08x/%04x/%04x/0x%08x ptr1=0x%08x/%04x/%04x/0x%08x\n",
			    mt->mt_idx, mt->mt_addr,
			    t->txwi[0], t->txwi[1], t->txwi[2], t->txwi[3],
			    t->txwi[4], t->txwi[5], t->txwi[6], t->txwi[7],
			    t->msdu_id[0],
			    t->ptr[0].buf0, t->ptr[0].len0, t->ptr[0].len1,
			    t->ptr[0].buf1,
			    t->ptr[1].buf0, t->ptr[1].len0, t->ptr[1].len1,
			    t->ptr[1].buf1);
		}
	}

	/*
	 * Auto recovery: if the TX data or MCU ring has not moved for 4
	 * seconds while work is pending, the WFDMA/firmware is wedged and
	 * only a WFSYS reset with firmware reload brings it back.
	 * Rate limited to once per 30 seconds.
	 */
	uint32_t stuck_limit = (sc->sc_flags &
	    (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN)) ? 10 : 4;
	if ((txq_stuck >= stuck_limit || mcu_stuck >= stuck_limit) &&
	    polls - last_reset_poll >= 30) {
		MWX_DEV_LOG(sc,
		    "DMA stall detected (txq_stuck=%u mcu_stuck=%u), hard reset\n",
		    txq_stuck, mcu_stuck);
		last_reset_poll = polls;
		txq_stuck = mcu_stuck = 0;
		last_txq_dma = last_mcu_dma = 0xffffffff;
		stall_dumped = 0;
		sc->sc_hard_reset = 1;
		mwx_reset(sc);
		return;
	}

	/* Recover from a lost MSI: process anything left pending. */
	if ((sta & sc->sc_intr_mask) != 0) {
		MWX_DEV_LOG(sc, "poll found pending intr 0x%08x, servicing\n",
		    sta & sc->sc_intr_mask);
		mwx_intr(sc);
	}
}
