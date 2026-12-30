<!--
  CREDITS.md
  SimpleMtkWlan

  Created by laobamac (王孝慈) on 2026/5/17.
  Copyright © 2026 laobamac (王孝慈). All rights reserved.
-->

# Credits

SimpleMtkWlan is maintained by laobamac (王孝慈).

This repository contains code from several upstream projects and systems. Their
copyright notices and license headers are intentionally preserved in source
files.

## Major Sources

- Original macOS WLAN driver framework and compatibility layer by zxystd
  (钟先耀), released under the GNU General Public License terms present in the
  source files.
- OpenBSD `net80211`, PCI, crypto, and driver support code, including work by
  OpenBSD, NetBSD, FreeBSD, and individual contributors credited in the source
  headers.
- [BearSSL 0.6](https://bearssl.org/bearssl-0.6.tar.gz) by Thomas Pornin.
  The portable i31 arithmetic and NIST prime curve routines used for SAE are
  included with their MIT license in `mtk80211/openbsd/crypto/sae_i31.h`.
  The SAE-PK signature verifier also adapts the i31 ECDSA verification routine.
- The optional offline test peers use a separate user-supplied copy of
  [hostapd 2.11](https://w1.fi/releases/hostapd-2.11.tar.gz).
  The SAE-PK tests use the published example passwords and SSID from
  [hostap tests/hwsim/test_sae_pk.py](https://github.com/freebsd/freebsd-src/blob/f8262d7d8ac3000d0865826129738cd58a8fe1ab/tests/hwsim/test_sae_pk.py)
  (Copyright 2020 The Linux Foundation, BSD-3-Clause). The test AP signing
  keys stay in the external test tree. See the [hostap notice](tests/sae/hostap-NOTICE.txt).
- MediaTek MT792x/OpenBSD `if_mwx` related driver code and definitions,
  including credits retained in `SimpleMtkWlan/hal_mwx/MtkMwx.cpp` and
  `SimpleMtkWlan/hal_mwx/if_mwxreg.h`.
- Firmware blobs and firmware packaging support for MediaTek MT7921 and MT7922.
- `AirportMtkWlan/` and `include/Airport/`: AirportItlwm by zxystd (钟先耀) and
  the OpenIntelWireless contributors, with laobamac's Sequoia/Tahoe (WCL) native
  Wi-Fi work (https://github.com/laobamac/itlwm, GPL-2.0), adapted to this
  driver's HAL.
- The MediaTek adaptation of that front end (AirportMtkWlan) by pengubow
  (https://github.com/pengubow/SimpleMtkWlan): WCL scan/join hooks in the HAL
  and net80211, private Wi-Fi address, Infrastructure role property fix,
  passphrase joins, command-gate sleep, link rate reporting.
- MT7921/RZ608 bring-up, 802.11n/ac, Tahoe build of AirportMtkWlan and
  integration with this hardware layer: flxxxxddd
  (https://github.com/flxxxxddd/SimpleMtkWlan).
- Aswini Soni (Arxusion): WPA2/WPA3 transition mode association fixes, selective
  PMF/MFP negotiation for mixed APs, WCL authentication mapping, country code
  configuration improvements, release packaging, and stability optimizations.
- YYavicWiFi by yusufcanyavic (https://github.com/yusufcanyavic/YYavicWiFi,
  `GPL-3.0-or-later`): 256-entry RX BlockAck reorder window and 100 ms gap
  timeout (`ieee80211_node.h`), HE STA firmware TLV builder (`mwx_yy_sta_he_tlv`),
  and RX A-MSDU reassembly (`mwx_amsdu_*`).
- Community PRs & Clean C++ Root-Cause Integrations:
  - XiaoweiTSN (PR #25 / `chore/core-foundation-baseline`): macOS deployment target & build compatibility updates, 32-bit IOMMU DMA mapping safety, `_if_input` hot-path cleanup, and Tahoe AWDL ABI struct fixes.
  - SevenStar77777 / yuanshuai2017 (PR #27): lockless 3-state CAS descriptor cleanup, bgscan cancellation & scan-abort event notification, scan sequence masking, and association-defer state safety.
  - yuanshuai2017 (PR #28): Tahoe `IO80211AWDLProtocol` / HW OMAC bidirectional AWDL integration (for the separate AWDL Beta track).
  - netsflex (PR #29): `mwx_dma_rx_dequeue` cached `dm_mapsize` fix before `bus_dmamap_unload` (`v2.3.2` critical RX fix).
  - Giraffe12311 (PRs #30 / #31 / #34 / #35 / #37 / #42): RX-direction WTBL
    Block Ack programming (`mwx_alloc_wtbl_ba`), open-network TX A-MPDU aggregation
    (`ieee80211_can_use_ampdu` relaxation + deferred EBUSY WTBL BA handshake via
    `mwx_ba_task`), per-frame `MT_TXD3_BA_DISABLE` removal, raw contiguous
    cacheable RX data ring (8 KB slots, slot-spanning bounded record reassembly),
    cacheable descriptor/TXWI memory + `bus_dmamap_sync` ordering +
    `MT_DMA_CTL_DMA_DONE` dequeue guard + TXWI management-frame reserve,
    per-TID RX A-MSDU reassembly identity (`sc_amsdu_tid`), and RX A-MSDU
    subframe bounds (`8..2304 B`) & LLC/SNAP header validation, each with host
    ASan/UBSan tests.
  - yuanshuai2017 (PR #44): bidirectional Wi-Fi 6 HE80 2SS AWDL (`OpClass 128`, P-RXV HE upgrade), hardware TX A-MSDU (`3839B`) + direct TX pump, and `AirportMtkBtPatcher` `DisableEnhancedConnections` fix for Tahoe `STATUS 712` crash loops.
  - KagamineHaku (`kagaminehaku`, PR #48): cold-boot ROM patch semaphore contention retry (`EAGAIN`), `PATCH_IS_DL` (`-1`) skip-to-WM handling, non-resetting semaphore timeout (`resetOnTimeout = false`), and `mwx_preinit()` DMA/WFSYS recovery retry.
  - XiaoweiTSN (PR #54): Strategy B multi-channel off-channel AWDL session (`AwayProbeTracker`, 4096-entry Skywalk TX pool, DataMode airtime scheduling, bidirectional off-channel Block Ack, failed channel-return recovery & WCID 14 home/away ACK tracking), `net80211` `from_bss` / generation guards (`#45`), lifecycle/MCU/DMA hardening, and Tahoe Bluetooth S3 wake / `FindTransportType` / `BTDeviceDestroy` fixes (`#51`, `#53`).
  - IceFire-Fox (`IceFire-Fox`, PR #50): MediaTek MT7920 (`14c3:7920`) PCIe Wi-Fi (`WIFI_*_MT7961_1a`) and Foxconn Bluetooth (`0489:e134` / `e135` / `e158`) support.
  - seaurching (`seaurching`, PR #57): WCL 802.1X WPA2-Enterprise join & data-path liveness fixes (`0x10`-byte `AssociationEvent`, `FirstBeacon` / `APPLE80211_M_*` sync, `installWCLKey` PMK/MSK clear, `recordOutputPacket` ABI, Sequoia LQM offsets, `setWCL_REASSOC` / `getWCL_LOW_LATENCY_INFO_STATS` DPS fix, and `EAPOL_KEY_DROP` diagnostics).
  - yunssahn (Issue #22): AMD Ryzen / MT7922 diagnostic logs pinpointing attach ASPM ordering, PCIe FLR D0 + WFSYS reset recovery, `IOPCIEDeviceWrapper` workloop lifetime, and `mtk-grab-logs.sh` budget scheduling.
  - Arxusion (`AppleSunriseWLAN`) & `morluto/rea`: reverse-engineering validation
    of native macOS Sequoia/Tahoe Apple80211/IO80211AWDLProtocol vtables,
    standalone channel 6 AWDL TX, and live AWDL getters across MT7921 and MT7922.

## Current Project Work

- Project rename, packaging, and MT7921/MT7922-focused maintenance by laobamac
  (王孝慈).
- MediaTek MT7921/MT7922 attach, firmware load, DMA, scan, and TX/authentication path
  development continues in this repository.

## License Notes

The top-level project is distributed under GNU GPL v3 or later (`GPL-3.0-or-later`;
see `LICENSE`) to maintain compatibility with integrated `GPL-3.0-or-later`
contributions such as `YYavicWiFi`. Individual files may include more specific
GPL, BSD, OpenBSD, NetBSD, FreeBSD, or permissive license notices; those notices
remain authoritative for the corresponding files.
