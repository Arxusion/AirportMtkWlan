## AirportMtkWlan v2.4.8 (Bluetooth `decmpfs` & UAF Panic Fixes, AirPods AAC-LC, AWDL `HomeOnly` RX Filter Fix & Boot Safety)

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> If you previously installed `SimpleMtkWlan.kext` (or `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`), **remove it completely** from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/` (plus `sudo kmutil clear-staging` if it was in `/Library/Extensions`).

### Overview
**`v2.4.8`** merges community fixes for `bluetoothd` APFS `decmpfs` page-dirtying crashes (**`PR #68`** by `@seaurching`) and Sequoia AirPods AAC-ELD silence (**`PR #66`** by `@meivenn`), fixes the `AirportMtkBtPatcher` USB reset/re-enumeration use-after-free kernel panic (**`#56`**), fixes missing AWDL multicast RX in the associated `HomeOnly` path (**`#65`**, verified by `@ZaydelJmz`), and makes the `v2.4.7` MT7921-specific `BTSYS_RST` / hardcoded xHCI `HS10` port-reset paths **opt-in** to prevent boot freezes and warm-reboot regressions on MT7922 and other motherboards (**`#41`**, **`#46`**, **`#55`**, **`#65`**).

### What's Fixed & New Since v2.4.7
1. **Keep `bluetoothd` Pages Code-Sign Valid & Stop Dirtying APFS `decmpfs` Pages (`PR #68` by `@seaurching`, `AirportMtkBtPatcher.cpp`)**:
   - Restores original bytes only when they actually differ and skips recording/restoring unmodified pages in the 16-entry `g_patchedPages` ring, preventing APFS `"compressed data hash mismatch"` → `SIGBUS` crash loops on `bluetoothd` and preserving real patch records across re-validation.
2. **Force AAC-LC Instead of Apple AAC-ELD for AirPods on Sequoia (`PR #66` by `@meivenn`, `AirportMtkBtPatcher.cpp`, `#51`)**:
   - Stops `bluetoothd` from picking the silent `AVDTP_CODEC_APPLE_AACELD` (`004C:8001`) vendor codec with AirPods on macOS 15 Sequoia (`< Tahoe`), restoring normal AirPods playback without 3-second auto-pause or ACL disconnects (`-mtkbtnoaaclc` disables).
3. **Fix `AirportMtkBtPatcher` `g_btPatchLogSvc` Use-After-Free Kernel Panic (`AirportMtkBtPatcher.cpp`, `#56`)**:
   - Allocates `g_btPatchLogLock` in `init()`, retains/releases `g_btPatchLogSvc` properly across swaps, clears it on `gIOTerminatedNotification` for `IOUSBHostDevice`, and checks `!isInactive()` before calling `setProperty("MtkBtPatcherLog", ...)`. Fixes the `CR2: 0x268` panic in `btPatchLog` ← `newHostDeviceRequest` after USB reset/re-enumeration.
4. **Clear `MT_WF_RFCR` AWDL RX Drop Bits in Associated `HomeOnly` Path (`SimpleMtkWlan/hal_mwx/MtkMwx.cpp`, `#65`)**:
   - Clears `awdlRxBits` when associated on an allowed AWDL channel with `sc->sc_awdl_dev_active` (recording original bits in `sc->sc_offchan_filter_bits` so `mwx_offchan_release_filter()` restores them on disable), fixing `MtkAwdlRxDataMulticast = 0` in `HomeOnly` mode.
5. **Make `resetBtSubsystem()` & Hardcoded xHCI `HS10` Port Reset Opt-In (`AirportMtkWlan/AirportItlwmV2.cpp`, `#41`, `#46`, `#55`, `#65`)**:
   - `v2.4.7` ran `MtkMwx::resetBtSubsystem()` during `start()` and again 15 s later alongside a hardcoded write to `AppleUSBXHCIPCI` BAR0 offset `0x490` (`HS10` / `0x14a00000`) whenever VIDs `0x0e8d`/`0x13d3` were absent — unsafe on arbitrary motherboards and non-MT7921 cards.
   - Both are now **opt-in** (`-mtkbtsubsysreset` and `-mtkbtportreset`), and Foxconn VID `0x0489` is also recognized in the `btPresent` check when opted in.

---

## AirportMtkWlan v2.4.7 (Sequoia AWDL & BT Discovery/Warm-Reboot Fixes, Opt-In `llw0` Continuity Camera & `apple80211_wme_ac` ABI Fix)

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> If you previously installed `SimpleMtkWlan.kext` (or `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`), **remove it completely** from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/` (plus `sudo kmutil clear-staging` if it was in `/Library/Extensions`).

### Overview
**`v2.4.7`** fixes the **`apple80211_wme_ac` C++ ABI regression** introduced in `v2.4.5`/`v2.4.6` across both Tahoe and Sequoia builds, integrates **`PR #61`** (`@seaurching`: MT7921 Sequoia `15.8.3`/`24H241` Bluetooth warm-reboot `WMT FUNC_CTRL=0` shutdown, `BTLEAdvFixup` extended advertising + `LE Extended Advertising Report` event-mask bit 12, `WF_RF_PIN_CTRL` shared-antenna routing, `IOGeneralMemoryDescriptor` panic fix, and opt-in `-mtkawdl=1` Sequoia AWDL/AirDrop) while preserving all Tahoe `bluetoothd` legacy-scan and S3-wake patches, and integrates **`PR #60`** (`@netsflex`: opt-in `-mtkllw` `llw0` companion interface with TID 7 Block Ack and unicast MI improvements).

### What's Fixed & New Since v2.4.6
1. **Fix `apple80211_wme_ac` C++ Symbol Mangling / Vtable ABI (`include/Airport/macOS15 & macOS26/IO80211SkywalkInterface.h`)**:
   - Restores `apple80211_wme_ac` from `typedef unsigned int` (which changed `recordOutputPacket`, `logTxPacket`, `logTxCompletionPacket`, `notifyQueueState`, and `getTxSubQueue` C++ mangled signatures to `j` / `Ejii` in `v2.4.5`–`v2.4.6`) to `enum apple80211_wme_ac : unsigned int`, matching Apple's `BootKernelExtensions.kc` (`17apple80211_wme_ac`) ABI on both macOS 15 Sequoia and macOS 26 Tahoe.
2. **MT7921 Sequoia 15.8.3 (`24H241`) Bluetooth Warm-Reboot, Antenna Coex, BLE Discovery & Opt-In AWDL/AirDrop (`PR #61` by `@seaurching`, Issues #58, #59)**:
   - **Clean Warm-Reboot Shutdown (`AirportMtkBtFw.cpp`, `BtMtk.cpp`)**: Sends MediaTek WMT `FUNC_CTRL=0` disable in `systemWillShutdown()` before reboot/poweroff and triggers `subsystemReset()` + async `IOUSBHostDevice::reset()` (`BtReenumCtx`, bounded to 3 attempts, disable with `-mtkbtfwresetoff`) instead of retrying on stale USB handles across warm reboots.
   - **OS-Scoped `bluetoothd` Patches (`AirportMtkBtPatcher.cpp`)**: Applies `BTLEAdvFixup` extended advertising/scanning/connection patches + `HCI_LE_EVENT_MASK_EXT_ADV_REPORT` (bit 12) on Sequoia (`< Tahoe`), while keeping Tahoe's legacy-scan (`DisableExtScans` / `DisableScanEnhancements` / `DisableEnhancedConnections` / `V2`) and S3-wake (`3b`/`3c`/`3d`) patches intact on macOS 26 Tahoe (`-mtkbtextscan` disables scan forcing for HCI hex capture).
   - **Safe `IOGeneralMemoryDescriptor` Read & Opt-In 2M PHY (`AirportMtkBtPatcher.cpp`, `BtMtk.cpp`)**: Uses `IOBufferMemoryDescriptor::getBytesNoCopy()` when available and falls back to `prepare`/`readBytes`/`complete` for `IOGeneralMemoryDescriptor` without touching invalid `prepare()` state; adds `-mtkbt2mphy` opt-in (`1M` default for antenna-sharing coexistence).
   - **Shared 2.4 GHz RF Pin Mux (`SimpleMtkWlan/hal_mwx/MtkMwx.cpp`)**: Issues `WF_RF_PIN_CTRL(INIT)` gated on `chip_cap` bit 3 so shared 2.4 GHz antenna switches cleanly route BT RX/TX.
   - **Sequoia `15.8.3` Opt-In `awdl0` / AirDrop (`AirportMtkWlan/`, `include/Airport/macOS15/`)**: Enables bidirectional AirDrop on MT7921 (`24H241`, verified ~2.5 MB/s) explicitly when `-mtkawdl=1` is present in `boot-args`, keeping default Sequoia boots and `WIFI_ONLY` builds protected by the Issue `#45` rejection guard (`docs/awdl-sequoia-24H241.md`).
3. **Opt-In `llw0` Continuity Camera Companion Interface & AWDL Hardening (`PR #60` by `@netsflex`, `docs/llw0-camera.md`)**:
   - Registers an opt-in `llw0` companion interface on the AWDL workloop when `-mtkllw` is set, adding TID 7 Block Ack (`MtkMwxLLWBa.inc`), scoped IPv6 NDP reply matching (`MtkLLWSetup.hpp`), serialized `MtkAwdlPeerCache`, and tracked unicast MI transmissions (`MtkAwdlUnicastMI.hpp`) verified for wireless iPhone microphone capture on MT7922 Tahoe.

---

## AirportMtkWlan v2.4.6 (Automatic Bluetooth NVRAM Setup, AWDL RX BA Session Reset & Diagnostic Grabber Updates)

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> If you previously installed `SimpleMtkWlan.kext` (or `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`), **remove it completely** from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/` (plus `sudo kmutil clear-staging` if it was in `/Library/Extensions`).

### Overview
**`v2.4.6`** automates the required OpenCore Bluetooth NVRAM configuration (`bluetoothInternalControllerInfo` and `bluetoothExternalDongleFailed` under both `NVRAM -> Add` and `NVRAM -> Delete`) inside the Graphical Installer to resolve macOS Sequoia/Tahoe `bluetoothd` initialization loops (`#51`, `#58`, `#59`), cleans up `USBDeviceController::bulkWrite()` buffer ownership, resets AWDL RX Block Ack reorder session state cleanly across `ADDBA` setup/reconfiguration (`#55`), and expands `mtk-grab-logs.sh` with Bluetooth/`sharingd` diagnostics and `SIGPIPE`-safe USB detection.

### What's Fixed & New Since v2.4.5
1. **Installer Automated Bluetooth NVRAM Provisioning (`installer/Sources/EFIManager.swift`, Issues #51, #58, #59)**:
   - Automatically writes `bluetoothInternalControllerInfo` (`14` zero bytes, preserving any non-empty user value) and `bluetoothExternalDongleFailed` (`00`) under both `NVRAM -> Add` and `NVRAM -> Delete` for `7C436110-AB2A-4BBB-A880-FE41995C9F82` whenever deploying Full Suite Bluetooth kexts on macOS Sequoia or Tahoe.
   - Keeps Tahoe-specific `bt_pcie_srs=1 bt-transport-override=0` injection scoped to the macOS 26 Tahoe target while still stripping legacy `-ibtcompatbeta`.
   - Verified in `tests/bluetooth/test-installer-conflicts.py`.
2. **AWDL RX Block Ack Reorder Clean Session Reset (`include/HAL/MtkAwdlBa.hpp`, `SimpleMtkWlan/hal_mwx/MtkMwx.cpp`, Issue #55)**:
   - Adds `RxReorder::resetSession()` and invokes it whenever a new or reconfigured AWDL `ADDBA` agreement is installed (`mwx_awdl_rx_ba_service`), draining buffered entries and clearing stale `consecutiveDropOld`, `hasLastDropOldSn`, and `gapSince` timer state.
   - Verified in `tests/awdl/test-peer-wcid.py`.
3. **Bluetooth USB Memory Hygiene & Diagnostic Grabber Updates (`bluetooth/AirportMtkBtFw/USBDeviceController.cpp`, `tools/mtk-grab-logs.sh`, Issues #51, #55, #58, #59)**:
   - Fixes missing `buffer->release()` on the success path of `USBDeviceController::bulkWrite()`.
   - Eliminates `printf: write error: Broken pipe` in the `mtk-grab-logs.sh` USB IORegistry check (`case` pattern instead of `grep -q`), expands Foxconn/Lite-On/AMD USB BT IDs (`0489`/`04ca`/`13d3`/`35f5`) plus `FirmwareLoaded`/`fw_name` capture, logs Bluetooth NVRAM variable presence in `01-system-boot.txt`, and captures filtered `bluetoothd` / `sharingd` diagnostics in `06-wifi-userspace-logs.txt`.

---

## AirportMtkWlan v2.4.5 (Native 802.1X / WPA2-Enterprise Join, WCL Association Struct & Sequoia LQM Fixes)

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> If you previously installed `SimpleMtkWlan.kext` (or `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`), **remove it completely** from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/` (plus `sudo kmutil clear-staging` if it was in `/Library/Extensions`).

### Overview
**`v2.4.5`** fixes native **802.1X / WPA2-Enterprise** association completion, Sequoia `WCLNetManager::joinDone` payload sizing (`0x10` bytes), Sequoia LQM SNR/noise reporting, and Data Path Stall (DPS) TX packet accounting (`PR #57`), while keeping all `v2.4.4` Strategy B AWDL / AirDrop, MT7920, and Bluetooth S3 wake / USB panic fixes intact.

### What's Fixed & New Since v2.4.4
1. **Native 802.1X / WPA2-Enterprise & WCL Join Completion (`PR #57` by `@seaurching`, Issues #58, #19)**:
   - **`AssociationEvent` Exact `0x10`-Byte Layout (`AirportMtkWlan/WCL/WCL.hpp`, `WCL.cpp`)**: Fixes `IO80211SkywalkInterface::AssociationEvent` struct size (`0x10` bytes instead of `0x08`) required by `WCLNetManager::joinDone` on both macOS Sequoia and macOS Tahoe, preventing silent event drops during enterprise association.
   - **Sequoia `LqmUpdate` SNR/Noise Layout & `apple80211_wme_ac` Header Fix (`WCL.hpp`, `include/Airport/macOS15 & macOS26/IO80211SkywalkInterface.h`)**: Populates `snrValid` (`0x0b`), `snr` (`0x0c`), and `noise` (`0x10`) for accurate Sequoia signal-quality metrics and fixes the WME access-category typedef in both SDK headers.
   - **Reassoc & 802.1X Key Handling (`WCL.cpp`, `ieee80211_pae_input.c`)**: Handles `setWCL_REASSOC()` cleanly without corrupting EAPOL state, clears TX/pairwise keys via `installWCLKey()` when `len == 0`, completes `FirstBeacon` join notifications for authorized/enterprise links (`portAuthorized || ic->ic_wcl_enterprise`), and adds `EAPOL_KEY_DROP` diagnostics.
2. **Skywalk Link State, DPS TX Accounting & Clean Console Logs (`AirportItlwmV2.cpp`, `WCL.cpp`)**:
   - **Link & TX Progress Reporting**: Emits `APPLE80211_M_LINK_CHANGED` / `BSSID_CHANGED` / `SSID_CHANGED` in `setLinkStateGated()` and calls `recordOutputPacket()` in `outputStartGated()` to prevent false macOS Data Path Stall (DPS) detections.
   - **Gated WCL Debug Tracing (`-mtkwcldbg`)**: Silences high-volume WCL/802.1X debug logs in normal builds while allowing full trace output on demand via the `-mtkwcldbg` boot-arg.
   - **Regression Test Coverage (`tests/association/reassoc-rsn-test.py`)**: Covers RSN/reassociation and WCL join state invariants (53/53 test suite checks passing).
3. **Documentation Updates (`README.md`, Issue #58)**:
   - Documents `-mtkwcldbg` and standard Dortania Bluetooth NVRAM keys (`bluetoothInternalControllerInfo`, `bluetoothExternalDongleFailed`) under `7C436110-AB2A-4BBB-A880-FE41995C9F82`.

---

## AirportMtkWlan v2.4.4 (Multi-Channel AWDL Strategy B, MT7920 Support, BT S3 Wake & Async USB Panic Fix)

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> If you previously installed `SimpleMtkWlan.kext` (or `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`), **remove it completely** from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/` (plus `sudo kmutil clear-staging` if it was in `/Library/Extensions`).

### Overview
**`v2.4.4`** delivers multi-channel off-channel **Strategy B AWDL / AirDrop**, **MediaTek MT7920 (`14c3:7920`)** Wi-Fi + Bluetooth support, critical **Bluetooth panic and S3 sleep/wake fixes** (`#56`, `#53`, `#52`, `#51`), **`net80211` neighbor-frame / generation isolation** (`#45`), and deeper **PCIe D3hot->D0 recovery** (`#47`).

### What's Fixed & New Since v2.4.3
1. **Fix `IOUSBHostFamily` / `bluetoothd` Kernel Panic on USB Device Requests (`bluetooth/AirportMtkBtPatcher/AirportMtkBtPatcher.cpp`, `MtkBtIds.hpp`, Issue #56)**:
   - **`isTargetMtkBtHostDevice()` + `bRequest == 0` Filter**: `newHostDeviceRequest()` now strictly filters to known/remapped MediaTek Bluetooth `IOUSBHostDevice` instances and HCI class command requests (`request.bRequest == 0`), leaving unrelated USB audio DACs, hubs, and HID devices untouched.
   - **Pre-Dispatch Descriptor Completion & `gHciStateLock`**: Completes `IOMemoryDescriptor` immediately after `readBytes` *before* forwarding async `oldHostDeviceRequest(..., completion, ...)` transfers (preventing use-after-completion panics), eliminates shared unlocked global request descriptors/buffers, and guards `_randomAddressInit`, `gAdvHandles`, and `gExtAdvLogCount` under `gHciStateLock` (released before USB I/O).
   - **Regression Test Coverage (`tests/bluetooth/test-device-request.py`)**: Verifies target BT device matching, descriptor completion ordering, and locking invariants.
2. **Strategy B Multi-Channel Off-Channel AWDL & Skywalk Stability (`PR #54` by `@XiaoweiTSN`, Issues #55, #49, #46, #43, #41, #39, #36)**:
   - **Cross-Channel AWDL (`AWDLSessionState`, `AWDLVisitPlan`, `MtkMwxOffchannel`, `MtkAwdlInterface`)**: Implements probe-then-commit `AwayProbeTracker` (`Idle` -> `Probing` -> `ConfirmedAway` / `HomeFallback`), `DataMode` home/away airtime budgeting (`updateInterfaceDataStats`), bidirectional off-channel Block Ack, 4096-entry Skywalk TX packet pool cascade (`{4096, 2048, 1024, 512, 256}`), and failed channel-return recovery with separate WCID 14 home/away ACK tracking.
   - **`net80211` Neighbor-Frame & Scan/Assoc Isolation (`ieee80211_input.c`, Issue #45)**: Enforces `from_bss` validation plus `sc_assoc_gen`, `key_gen`, and `sc_scan_gen` guards across RX/BGSCAN paths alongside lifecycle/MCU/DMA/BA safety hardening (`57eb78f`), plus public-KPI `MtkAwdlNeighborManager` teardown (`thread_call_cancel` drain instead of private KPI `thread_call_cancel_wait`).
3. **Bluetooth S3 Wake, Warm-Reboot Reset Race & Tahoe `bluetoothd` Fixes (`PR #54` by `@XiaoweiTSN`, Issues #53, #52, #51)**:
   - **`AirportMtkBtFw` Lifecycle & `configNum == 0` Recovery (`AirportMtkBtFw.cpp`, `BtMtk.cpp`, `USBDeviceController.cpp`)**: Fixes `super::start` / `PMinit` ordering, `super::stop(provider)` cleanup, publishing IOReg properties before `close(this)`, `configNum == 0` interface configuration recovery, and `subsystemReset()` retry handling.
   - **Tahoe `bluetoothd` S3 Wake & Transport Bypass (`AirportMtkBtPatcher.cpp`, `tests/bluetooth/test-patcher-s3-wake.py`)**: Adds `3b`/`3c`/`3d` patches (`FindTransportType` `0x0b` NVRAM bypass for `#53` and `BTDeviceDestroy` clean restart for S3 zombie controllers) and USB interface child remapping.
4. **MediaTek MT7920 (`14c3:7920`) Wi-Fi + Bluetooth Support (`PR #50` by `@IceFire-Fox`)**:
   - Adds MT7920 PCIe ID (`14c3:7920`) and `CHIPID 0x7961` + `MT_HW_BOUND` detection using bundled `WIFI_*_MT7961_1a` (`mwx-mt7961_patch_mcu_1a_2_hdr`, `mwx-mt7961_ram_code_1a`) firmware blobs in `include/FwBinary.cpp`, plus Foxconn MT7920 USB BT IDs (`0489:e134`, `0489:e135`, `0489:e158`) mapped through `AirportMtkBtFw` / `AirportMtkBtPatcher`.
5. **PCIe `LPCTL` D3hot->D0 Recovery & Diagnostic Log Grabber (`SimpleMtkWlan/hal_mwx/MtkMwx.cpp`, `tools/mtk-grab-logs.sh`, Issues #47, #51, #53)**:
   - `mwx_ensure_drv_own()` adds `mwx_pci_d3_cycle()` (`D3hot->D0`) + `mwx_wfsys_reset()` escalation after FLR when `LPCTL` driver-own remains wedged, with `misc` and `wfsys_rv` logging.
   - `mtk-grab-logs.sh` adds `smbtp` to both the kernel log predicate and `dmesg` capture filter.

---

## AirportMtkWlan v2.4.3 (Fix Cold-Boot Wi-Fi + Bluetooth Firmware Semaphore Race & `cmd=0x10` Timeout)

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> If you previously installed `SimpleMtkWlan.kext` (or `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`), **remove it completely** from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/` (plus `sudo kmutil clear-staging` if it was in `/Library/Extensions`).

### Overview
**`v2.4.3`** resolves the cold-boot Wi-Fi initialization failure seen on MediaTek **MT7921 / MT7922** combo cards when running the Full Suite (`AirportMtkWlan` + `AirportMtkBtFw` + `AirportMtkBtPatcher`) on both macOS Tahoe (`#46`) and macOS Sequoia (`#47`, `PR #48`), where `mwx0` logged `command 10 timeout (seq=1)` / `preinit hardware init failed error=35` / `Skywalk interface init fail` and left Wi-Fi unable to turn on while Bluetooth worked.

### What's Fixed Since v2.4.2
1. **Cold-Boot Patch Semaphore Contention & `PATCH_IS_DL` Recovery (`SimpleMtkWlan/hal_mwx/MtkMwx.cpp`, PR #48 by `@kagaminehaku`, Issues #46, #47)**:
   - **`mwx_load_firmware()` EAGAIN Retry**: Retries `mwx_mcu_patch_sem_ctrl(sc, 1)` up to 10 times (200 ms interval, aborting immediately on `sc->sc_detaching`) when `AirportMtkBtFw` currently holds the shared chip ROM patch semaphore (`PATCH_NOT_DL_SEM_FAIL` / `EAGAIN`).
   - **`PATCH_IS_DL` (`-1`) Handling**: When `AirportMtkBtFw` has already downloaded the shared ROM patch, `mwx_load_firmware()` now skips ROM patch upload and jumps cleanly to WM firmware upload (`load_wm:`) without releasing an unheld semaphore.
   - **Non-Resetting Semaphore Wait & `mwx_preinit()` Recovery Retry**: `mwx_mcu_patch_sem_ctrl()` now passes `resetOnTimeout = false` to `mwx_mcu_wait_resp_int()` so transient semaphore contention never triggers an asynchronous `mwx_reset()` mid-attach, and `mwx_preinit()` retries `mwx_init_hardware(sc)` up to 3 attempts (250 ms interval) when a recovery DMA/WFSYS reset returns `EAGAIN`.
2. **Regression Test Coverage (`tests/lifecycle/test-firmware-semaphore.py`)**:
   - Host ASan/UBSan test verifying contention retries, `PATCH_IS_DL` skip-to-WM path without semaphore release or buffer leaks, 10-attempt exhaustion, non-resetting `ETIMEDOUT`, and immediate `sc_detaching` abort.

---

## AirportMtkWlan v2.4.2 (Hotfix: Fix Sequoia `wifip2pd` / `IOSkywalkNetworkInterface::getBSDInterface()` Kernel Panic)

### Overview
**`v2.4.2`** resolves the macOS 15.x Sequoia Full Suite kernel panic reported in `#45` (`Kernel-2026-12-03-104123.panic`: `CR2: 0x8`, `IOSkywalkNetworkInterface::getBSDInterface()` ~20 seconds after boot when `wifip2pd` initializes `awdl0`).

### What's Fixed Since v2.4.1
1. **Sequoia `WCL` Full-Suite AWDL Panic Guard (`AirportItlwmV2.cpp`, `AirportItlwmSkywalkInterface.cpp`, Issue #45)**:
   - Native `MtkAWDLInterface` (`IO80211AWDLProtocol`) is supported only on macOS 26 Tahoe (`__IO80211_TARGET == __MAC_26_0`).
   - Previously, Sequoia Full Suite builds (`AIRPORT_WCL=1`, `__IO80211_TARGET == __MAC_15_2`, `AWDL=1`) still advertised AWDL capabilities in `getCARD_CAPABILITIES` (`#elif !defined(MTK_WIFI_ONLY)`), accepted `setVIRTUAL_IF_CREATE`, and instantiated a pre-WCL `new IO80211VirtualInterface(&IO80211VirtualInterface::gMetaClass)` whose `IOSkywalkNetworkInterface::mExpansionData` (`+0xb8`) was `NULL`—panicking inside `IOSkywalkNetworkInterface::getBSDInterface()` when `wifip2pd` enabled the virtual interface.
   - `getCARD_CAPABILITIES`, `getAWDL_RSDB_CAPS`, `setVIRTUAL_IF_CREATE`, and `createVirtualInterface` now safely reject AWDL virtual interface creation on non-Tahoe `AIRPORT_WCL` builds, matching `Wi-Fi Only` behavior while preserving full Wi-Fi 6 + Bluetooth support on Sequoia.
2. **Regression Test Coverage (`tests/awdl/test-sequoia-awdl-guard.py`)**:
   - Verifies that non-Tahoe `AIRPORT_WCL` targets neither advertise AWDL capabilities nor allocate raw `IO80211VirtualInterface` instances.

---

## AirportMtkWlan v2.4.1 (Hotfix: Prevent Lilu Short-Jump Boot Panic with Legacy BT Patchers)

### Overview
**`v2.4.1`** resolves the macOS boot kernel panic reported right after `v2.4.0` when upgrading an OpenCore EFI that previously had **`MtkWirelessBT.kext`** (or another Lilu USB-routing Bluetooth patcher) enabled (`#46`).

### What's Fixed Since v2.4.0
1. **Installer Auto-Disables `MtkWirelessBT.kext` & Conflicting MediaTek Kexts (`installer/Sources/EFIManager.swift`, Issue #46)**:
   - Deploying the Full Suite now automatically disables `MtkWirelessBT.kext`, `MtkBtPatcher.kext`, `MtkBtFw.kext`, `SimpleMtkBtPatcher.kext`, `SimpleMtkBtFw.kext`, and `BrcmPatchRAM.kext` alongside `BlueToolFixup.kext` / Intel / Broadcom BT kexts (case-insensitively and across nested `Kexts/` subdirectories), and disables competing `MtkWireless*.kext` / `mtkwm.kext` Wi-Fi entries.
   - `/Library/Extensions` and `AuxKC` conflict scanning also covers `MtkWireless` / `MtkWirelessBT`.
2. **Panic-Proof Lilu Route Guard in `AirportMtkBtPatcher` (`bluetooth/AirportMtkBtPatcher/AirportMtkBtPatcher.cpp`, Issue #46)**:
   - `routeIfSafe()` now resolves each symbol first, skips routing with a clear syslog warning instead of triggering Lilu's `previous plugin had short jump type on a multiroute function` panic if an external plugin already wrote an `0xE9` jump at entry, and uses `routeMultipleLong` for `IOUSBHostDevice::deviceRequest` / `FindQueuedRequest` as well as `_cs_validate_page`.
3. **Diagnostic Grabber Coverage (`tools/mtk-grab-logs.sh`)**:
   - Inspects and hashes `Lilu.kext`, `MtkWireless.kext`, `MtkWirelessBT.kext`, and `BlueToolFixup.kext` inside OpenCore `Kexts/`.

---

## AirportMtkWlan v2.4.0 (Unified Production Release: Wi-Fi 6 + Bluetooth + AirDrop)

### Overview
**`v2.4.0`** graduates the **Full Suite (`Wi-Fi 6 + Bluetooth + AWDL/AirDrop`)** out of `-awdl-beta` alongside the standalone **Wi-Fi Only** build in one unified release:
- **`AirportMtkWlan.kext` v2.4.0** (macOS 26 Tahoe & macOS 15.2+ Sequoia native Wi-Fi 6 + `awdl0`, plus `SimpleMtkWlan.kext`)
- **`AirportMtkBtFw.kext` & `AirportMtkBtPatcher.kext` v2.4.0** (`SRS_7922` extended Continuity BLE advertising + `DisableEnhancedConnections` fix for `STATUS 712`)
- **Graphical OpenCore Installers v2.4.0** (`AirportMtkWlan-Installer-v2.4.0.zip` Full Suite & `AirportMtkWlan-WiFi-Installer-v2.4.0.zip` Wi-Fi Only)

### What's New Since v2.3.8 / v2.3.9-awdl-beta1
1. **Out-of-the-Box MT7921 (`14c3:7961` / `14c3:0608`) AirDrop & AWDL Fix (`MtkMwx.cpp`, Issue #39)**:
   - MT7921 cards previously dropped `WCID 14` hardware-aggregated TX frames (`0/138` ACK) when AWDL defaulted to HE80 + HW TX A-MSDU, whereas forcing VHT80 (`amtk_awdl_he=0 amtk_awdl_amsdu=0`) unlocked `7791/7834` AggTx (`99.45%` ACK), `TxRateIdx = 10`, Block Ack (`tx_ba=2`, `rx_agreements=1`), and bidirectional AirDrop (`Mac <-> iPad` and `Mac <-> iPhone`).
   - `mwx_init()` now defaults `amtk_awdl_he` and `amtk_awdl_amsdu` to `1` on **MT7922** and `0` on **MT7921** automatically (boot-arg overrides still supported).
2. **Diagnostic Log Redaction Hardening (`tools/mtk-grab-logs.sh`, Issue #33)**:
   - Redacts unquoted `ssid=`, `selbs=`, and `nwid=` network names emitted by `ieee80211_node_join_bss` / `ieee80211_node_choose_bss` / `ieee80211_match_bss` before `mac=`/`bssid=`/`chan=`, verified with automated regression tests in `tests/diagnostics/grab-logs-test.sh`.
3. **Unified Non-Beta Release & Installer Update (`InstallerApp.swift`, Issue #41)**:
   - Carries forward the asynchronous `EFIManager` / `kmutil` / `diskutil` Installer UI freeze fix, switches Full Suite updater checks cleanly to `/releases/latest` (`v2.4.0`), and packages both **Full Suite** (`AirportMtkWlan-Installer-v2.4.0.zip`) and **Wi-Fi Only** (`AirportMtkWlan-WiFi-Installer-v2.4.0.zip`) assets under one release.

### Known Behavior / Requirements
- **OpenCore & Bluetooth Continuity**: Keep `DisableIoMapper = true` enabled; with the Full Suite, keep `bt_pcie_srs=1 bt-transport-override=0` in NVRAM `boot-args` (auto-injected by the Installer) and disable/remove `BlueToolFixup.kext`.
- **Single-Channel AWDL**: `awdl0` operates on the active associated Wi-Fi channel (or ch 6 standalone when disassociated); same-network transfers work at full speed on both MT7921 and MT7922, whereas cross-network AirDrop peers camping on an unrelated RF channel remain outside single-channel scope for now.

---

## AirportMtkWlan v2.3.9-awdl-beta1 (All 3 Beta: Wi-Fi + Bluetooth + AWDL)

### Overview
**`v2.3.9-awdl-beta1`** is the updated **All 3 Beta** suite bundling:
- **`AirportMtkWlan.kext` v2.3.9** (macOS 26 Tahoe / macOS 15.2+ Sequoia Wi-Fi 6 + `awdl0` Beta, plus `SimpleMtkWlan.kext`)
- **`AirportMtkBtFw.kext` & `AirportMtkBtPatcher.kext` v2.3.9** (`SRS_7922` extended Continuity BLE advertising + `DisableEnhancedConnections` fix for Tahoe `STATUS 712`)
- **Fixed Graphical OpenCore Installer v2.3.9** (`AirportMtkWlan-AWDL-Beta-Installer-v2.3.9.zip`)

### What's New in v2.3.9-awdl-beta1
1. **Graphical Installer UI Freeze Fix (`InstallerApp.swift`, Issue #41)**:
   - Removed synchronous `/usr/bin/kmutil inspect` (`hasLibraryExtensionsConflict()`), `diskutil list -plist` (`scanDestinations()`), and `kmutil showloaded` / `ifconfig awdl0` calls from SwiftUI `var body` and the main UI thread. All conflict checks, EFI scans, and live status polling now run asynchronously with overlap guards so the installer stays responsive and never hangs in `"Auto-detecting EFI..."`.
2. **Real-World Validation & Status**:
   - **MT7922 / RZ616**: Bidirectional AirDrop (`Mac <-> iPhone`) verified on 5 GHz HE80 (**500 MB video in under 1 minute both ways** + working sleep/wake, `#43`; up to **693 Mbps TX / 579 Mbps RX** peak in HE80, `PR #44`).
   - **MT7921 / RZ608**: Daily Wi-Fi and Bluetooth are stable; 80 MHz `HE` AirDrop peer aggregation remains in active tuning under Beta (`#39`).
3. **Includes Everything From `v2.3.8` & `v2.3.7-awdl-beta1`**:
   - RX A-MSDU subframe length/LLC validation (`PR #42`), continuous `PeerWindowEvidence` warmup preservation (`55c1294`), `AuxKC`/`mtkwm` diagnostics, automatic `bt_pcie_srs=1 bt-transport-override=0` injection, and `DisableEnhancedConnections`.

> [!IMPORTANT]
> If you only need stable daily Wi-Fi without experimental AWDL or Bluetooth changes, install **`v2.3.8` (Wi-Fi Only Stable)** instead.

---

## AirportMtkWlan v2.3.8 (Wi-Fi Only Stable)

### Overview
**`v2.3.8`** is the updated daily-driver **Wi-Fi Only** release for **macOS 26 Tahoe**, **macOS 15.2+ Sequoia**, and legacy **SimpleMtkWlan** setups (`WIFI_ONLY=1`, AWDL disabled, Bluetooth untouched).

### What's New in v2.3.8
1. **Graphical Installer UI Freeze Fix (`InstallerApp.swift`, Issue #41)**:
   - Moved `hasLibraryExtensionsConflict()` (`/usr/bin/kmutil inspect`), `scanDestinations()` (`diskutil list -plist`), and `checkLoadedDriver()` (`kmutil showloaded`) cleanly onto background queues so the app never freezes at startup (`"Auto-detecting EFI..."`) or leaves sidebar buttons unresponsive.
2. **All `v2.3.6` Stability & Diagnostics Included**:
   - RX A-MSDU subframe length (`8..2304 B`) and LLC/SNAP (`0xaa 0xaa 0x03`) header validation (`PR #42` by `Giraffe12311`), plus `AuxKC` / `mtkwm` conflict detection in `EFIManager.swift` and `mtk-grab-logs.sh`.

---

## AirportMtkWlan v2.3.7-awdl-beta1 (All 3 Beta: Wi-Fi + Bluetooth + AWDL)

### Overview
**`v2.3.7-awdl-beta1`** is the updated **All 3 Beta** release bundling:
- **`AirportMtkWlan.kext` v2.3.7** (Tahoe/Sequoia Wi-Fi 6 + AWDL/AirDrop Beta, plus `SimpleMtkWlan.kext`)
- **`AirportMtkBtFw.kext` & `AirportMtkBtPatcher.kext` v2.3.7** (with `DisableEnhancedConnections` fix for Tahoe `STATUS 712` crash loops)
- **Updated Graphical OpenCore Installer v2.3.7** (`AirportMtkWlan-AWDL-Beta-Installer-v2.3.7.zip`), now automatically adding `bt_pcie_srs=1 bt-transport-override=0` to OpenCore NVRAM `boot-args` when deploying Bluetooth.

> [!IMPORTANT]
> **Tahoe Bluetooth Continuity Requirement**: Make sure `BlueToolFixup.kext` is disabled and `bt_pcie_srs=1 bt-transport-override=0` is present in OpenCore `boot-args` (applied automatically by the GUI Installer).
> If you only need stable daily Wi-Fi without experimental AWDL or Bluetooth changes, install **`v2.3.6` (Wi-Fi Only Stable)** instead.

### What's New in v2.3.7-awdl-beta1
1. **Bidirectional Wi-Fi 6 HE80 2SS + Hardware TX A-MSDU on AWDL** *(PR #44 by yuanshuai2017)*:
   - Advertises 80 MHz `OpClass 128` (`0x80`) in AWDL `TLV 18`, aligns `getVHT_CAPABILITY()` to Apple AWDL peers, returns `kIOReturnUnsupported` from `getHE_CAPABILITY()`, and upgrades `WCID 14` in-place to `HE-SU 80 MHz 2SS` upon hardware `P-RXV` verification.
   - Enables 3839 B hardware TX A-MSDU inside AWDL A-MPDU (`amtk_awdl_amsdu=1` by default; `amtk_awdl_amsdu=0` to opt out), synchronous `onTxCompleted()` data pump, batched AWDL RX delivery, and widened `TxBa` drain/commit windows.
2. **Bluetooth `STATUS 712` / `reason=654` Crash-Loop Fix (`AirportMtkBtPatcher` v2.3.7)** *(PR #44)*:
   - Patches `DisableEnhancedConnections` (`0x2043` / `0x2085`) in `bluetoothd` alongside `DisableExtScans` so LE connections use Legacy `LE Create Connection` (`0x200D`), preventing 10-second `bluetoothd` restarts on Wi-Fi switches while keeping native `SRS_7922` extended advertising sets enabled.
3. **RX A-MSDU Subframe Validation, AWDL Warmup Fix & Installer/Diagnostics Hardening**:
   - Includes all **`v2.3.6`** Wi-Fi RX A-MSDU length (`8..2304 B`) and LLC/SNAP (`0xaa 0xaa 0x03`) validation fixes (`PR #42` by `Giraffe12311`) plus automatic `bt_pcie_srs=1 bt-transport-override=0` injection in `EFIManager.swift`.
   - Preserves `PeerWindowEvidence` warmup samples across continuous `Update::Sequence` slot changes so `MtkAwdlDataPauses` converges faster when peers adjust slots.
   - Expands `EFIManager.swift` and `mtk-grab-logs.sh` to detect conflicting `com.mt76wm.mtkwm` (`mtkwm.kext`), `/Library/Extensions/*.kext`, and embedded `AuxiliaryKernelExtensions.kc` entries.

---

## AirportMtkWlan v2.3.6 (Wi-Fi Only Stable)

### Overview
**`v2.3.6`** is the updated daily-driver **Wi-Fi Only** release for **macOS 26 Tahoe**, **macOS 15.2+ Sequoia**, and legacy **SimpleMtkWlan** setups (`WIFI_ONLY=1`, AWDL disabled, Bluetooth untouched).

### What's New in v2.3.6
1. **RX A-MSDU Subframe Length & LLC/SNAP Validation (`mt7921_mac_fill_rx`)**:
   - Rejects malformed hardware-split A-MSDU subframes whose candidate offset produces an invalid MSDU length (`< 8` or `> 2304` bytes) or lacks the `0xaa 0xaa 0x03` LLC/SNAP header before trimming, preventing corrupt frames from reaching `net80211` (*PR #42 by Giraffe12311*, verified with host ASan/UBSan test `test_amsdu_sublen.py`).
2. **Installer & Diagnostics AuxKC Conflict Detection**:
   - Updated Graphical Installer (`EFIManager.swift`) and `mtk-grab-logs.sh` to catch conflicting `mtkwm` / `AirportMtkWlan` copies in `/Library/Extensions` or `AuxiliaryKernelExtensions.kc` plus boot-log collision lines.
3. **Credits & Release Notes Attribution**:
   - Integrates `PR #40` attribution in `CREDITS.md` and `dist/RELEASE_NOTES.md`.

---

## AirportMtkWlan v2.3.5-awdl-beta1 (All 3 Beta: Wi-Fi + Bluetooth + AWDL)

### Overview
**`v2.3.5-awdl-beta1`** is the unified **All 3 Beta** release bundling:
- **`AirportMtkWlan.kext` v2.3.5** (Wi-Fi 6 + AWDL/AirDrop Beta for macOS 26 Tahoe & macOS 15.2+ Sequoia, plus `SimpleMtkWlan.kext`)
- **`AirportMtkBtFw.kext` & `AirportMtkBtPatcher.kext` v2.3.5** (unified MediaTek MT7921/MT7922 Bluetooth firmware & Tahoe `SRS_7922` Continuity BLE patcher)
- **Updated Graphical OpenCore Installer v2.3.5** (`AirportMtkWlan-AWDL-Beta-Installer-v2.3.5.zip`)

> [!IMPORTANT]
> If you only want stable daily Wi-Fi without experimental AWDL or Bluetooth changes, install **`v2.3.4` (Wi-Fi Only Stable)** instead.

### What's New in v2.3.5-awdl-beta1
1. **AWDL Phase 2 Throughput, HE Fallback & Stability (macOS Tahoe)**:
   - Unlocks **VHT 80 MHz 2SS** hardware A-MPDU on `WCID 14` (`IEEE80211_HTCAP_SMPS_DIS`, RX STBC stripped, hardware TX/RX Block Ack).
   - Adds single-channel **Wi-Fi 6 HE** negotiation with automatic per-peer VHT fallback (`amtk_awdl_he=1`).
   - Fixes `getVHT_CAPABILITY()` 14-byte IEEE 802.11 VHT Capabilities IE output for `IO80211AWDLPeerManager` (`TLV 17`), adds zero-CRC fast RX parsing before software FCS fallback, throttles telemetry property writes, and adds reboot-free `MtkAwdlTune` runtime tuning.
2. **Bundled Unified Bluetooth (`AirportMtkBtFw` + `AirportMtkBtPatcher` v2.3.5)**:
   - Replaces legacy `SimpleMtkBt*` and conflicting third-party BT patchers; enables native Tahoe `SRS_7922` (`0x13D3:0x3568`) Continuity multi-set BLE advertising for AirDrop across MT7921 and MT7922 adapters.
3. **All v2.3.4 Wi-Fi Performance & State Fixes Included**:
   - Raw contiguous cacheable RX ring, cacheable TX/RX descriptor rings, TX/RX WTBL BA + open-network TX A-MPDU fixes, per-TID RX A-MSDU reassembly, and clean firmware peer removal on `AUTH`/`ASSOC -> SCAN` transitions.

---

## AirportMtkWlan v2.3.4 (Wi-Fi Only Stable)

### Overview
**`v2.3.4`** is the recommended daily-driver **Wi-Fi Only** release for **macOS 26 Tahoe**, **macOS 15.2+ Sequoia**, and legacy **SimpleMtkWlan** setups (`WIFI_ONLY=1`, AWDL disabled, Bluetooth untouched).

### What's New in v2.3.4
1. **Wi-Fi Throughput & Hardware Aggregation Fixes (`hal_mwx`, `net80211`)**:
   - **Downlink RX WTBL BA**: Programs firmware WTBL Block Ack records for RX BA sessions as well as TX (`mwx_mcu_sta_ba`), resolving throughput ceilings under heavy download traffic.
   - **Open Network TX A-MPDU**: Allows TX Block Ack session negotiation on open networks (`ieee80211_can_use_ampdu`).
   - **Raw Contiguous Cacheable RX Ring & Cacheable Descriptors**: Uses contiguous cacheable `x86_64` ring memory, descriptor-done checks, TX reserve, and per-TID RX A-MSDU reassembly (`mwx_amsdu_add`).
   - *Contributed by Giraffe12311 — PRs #30 / #31 / #34 / #35 / #37.*
2. **State Machine & Rate Diagnostics (`MtkMwx.cpp`)**:
   - Removes active firmware STA peer records when leaving `IEEE80211_S_AUTH` / `IEEE80211_S_ASSOC` down to `SCAN` or `INIT`, preventing stale peer state during scans.
   - Prints HE MCS 10/11 counts cleanly in `rxrate` debug telemetry.
3. **Graphical Installer Fixes (`AirportMtkWlan Installer.app`)**:
   - Uses native `CoreWLAN` telemetry on macOS Tahoe (replacing removed `/System/.../airport`), auto-mounts unmounted EFI partitions (no hardcoded `disk0s1`), and fixes numeric release version checks.

---

## AirportMtkWlan v2.2.3

### Overview
**AirportMtkWlan v2.2.3** is a critical bugfix and stability update addressing kernel panics on boot, concurrent descriptor double-frees, warm-reboot MCU hangs, and early-boot Bluetooth controller freezes across macOS Tahoe (macOS 26) and macOS Sequoia (macOS 15).

---

### What's New & Fixed in v2.2.3

1. **Kernel Panic Fix: `mwx_dma_tx_cleanup` Concurrency & Mbuf Double Free (Issue #23, Issue #17)**:
   - **Root Cause**: `mwx_dma_tx_cleanup()` was concurrently entered from both interrupt context (`mwx_intr` -> `mwx_dma_tx_done`) and firmware loader/MCU command threads (`mwx_mcu_send_firmware` / `mwx_mcu_send_msg`). Both paths unmapped and freed the same `md->md_mbuf`, triggering `panic: assertion failed: MEXT_REF(m) != 0 in uipc_mbuf.c` on RZ616/MT7922 and MT7921 systems.
   - **Fix**: Added atomic lock `mq_cleanup_busy` via `OSCompareAndSwap` ensuring mutual exclusion on TX queue cleanup. Atomically detached `md->md_mbuf = NULL` before DMA unmap and `m_freem(m)`.

2. **Warm Reboot & Deep Sleep LPCTL Recovery (Issue #17 Bug 5, Issue #21)**:
   - **Root Cause**: When warm rebooting from Windows, Linux, or previous macOS sessions, `PCIE_LPCR_HOST_OWN_SYNC` was already 0 (host owned), causing `mwx_ensure_drv_own()` to short-circuit while on-chip firmware remained in deep sleep, causing subsequent WFSYS reset and firmware commands to timeout with EIO.
   - **Fix**: On driver `attach()`, forced full firmware power control cycle (`mwx_mcu_fw_pmctrl()` -> `mwx_mcu_drv_pmctrl()`) to properly wake resident firmware on warm boots.

3. **Bluetooth Early Boot Hang on macOS Tahoe (`AirportMtkBtPatcher`, Issue #14)**:
   - **Root Cause**: Memory descriptor completion (`descriptor->complete(kIODirectionOut)`) was erroneously called *before* passing the descriptor to the underlying USB device request (`oldHostDeviceRequest`), resulting in an unmapped descriptor and deadlocking the host controller during early boot on Tahoe.
   - **Fix**: Kept descriptor mapping alive throughout the entire USB transaction lifecycle and added a bounded 2000ms timeout on random address requests.

4. **AirDrop / AWDL Compatibility Notice (Issue #22)**:
   - AirDrop virtual interface creation is guarded behind the `-mtkawdl` boot-arg. With the concurrency and warm reboot panics resolved in v2.2.3, AWDL can now be enabled safely without boot freezes.

---

## AirportMtkWlan v2.2.2

### Overview
**AirportMtkWlan v2.2.2** is a critical stability, compatibility, and high-throughput maintenance release for MediaTek MT7921 & MT7922 Wi-Fi & Bluetooth on macOS Tahoe (macOS 26) and macOS Sequoia (macOS 15).

This update resolves early-boot panics, silent MCU command deadlocks on warm boot, USB memory descriptor wiring panics on newer kernels, and unifies version parity across the driver suite, EFI deployments, and the graphical installer.

---

### What's New & Fixed in v2.2.2

1. **Bluetooth USB DMA Memory Descriptor Panic Fix (`AirportMtkBtPatcher`)**:
   - Resolved kernel panic on macOS Sequoia and Tahoe (`IOGMD: not wired for the IODMACommand @IOMemoryDescriptor.cpp:3537`) caused by un-wired DMA memory descriptor access during HCI host device requests (PR #18, fixes Issues #14, #15, #16).
   - Added automated descriptor preparation (`prepare(kIODirectionOut)`) and completion handling on newer kernels.

2. **Early Boot & MCU Synchronization Reliability (`hal_mwx`)**:
   - **Eliminated early boot deadlocks**: In `mwx_mcu_send_mbuf`, replaced sleep on unserviced command gate during driver attach with descriptor cleanup (`mwx_dma_tx_cleanup`) and calibrated micro-delays (fixes Issue #17).
   - **Resolved MCU response timeout race**: Replaced lost wakeup timeouts with authoritative `mcu_done` signaling and 10ms sliced polling in `mwx_mcu_wait_resp_int` / `mwx_mcu_wait_resp_msg`.
   - **Firmware Cluster Pressure Protection**: Reduced `MWX_FW_CHUNK_SIZE` to 2 KB cluster payload (`2048 - sizeof(struct mwx_mcu_txd)`), preventing early-boot mbuf exhaustion.
   - **Warm Reboot Firmware Download Fix**: Fixed `MT_CONN_ON_MISC` state evaluation so that unfinished loading states (`0x1`) do not falsely bypass firmware downloading.

3. **Skywalk Offload Capabilities & Safe AWDL Control (`AirportItlwmSkywalkInterface`)**:
   - Added native implementations for `getHT_CAPABILITY`, `getVHT_CAPABILITY`, `getHE_CAPABILITY`, and `getSIB_COEX_STATUS`.
   - Enforced safe virtual interface creation guarding (`-mtkawdl` / `-mtkrsdb`).
   - Enabled Wi-Fi 6 (802.11ax / HE) negotiation by default post hardware attach.

4. **Installer Usability & Version Synchronization**:
   - Updated tab navigation to clearly show **"Deploy to EFI (Unified Suite)"** and clarified quick-action buttons to address user installation navigation issues (Issue #19).
   - Aligned versions across all components: `AirportMtkWlan.kext` (v2.2.2), `SimpleMtkWlan.kext` (v2.2.2), `AirportMtkBtFw.kext` (v2.2.2), `AirportMtkBtPatcher.kext` (v2.2.2), and `AirportMtkWlan Installer.app` (v2.2.2).
   - Added linker symbol exports (`_kmod_info`, `__realmain`, `__antimain`) for Xcode and Command Line Tools builds.

---

## AirportMtkWlan v2.2.1

### Overview
**AirportMtkWlan v2.2.1** ("Best of the Best" Milestone) is a major architectural release delivering high-throughput AWDL/AirDrop support, native direct peer hardware A-MPDU burst reception, adaptive sliding sequence window reassembly, our own dedicated Bluetooth companion suite (**AirportMtkBt**), and a completely redesigned, light-themed unified deployment installer inspired by Null's Liberator design principles.

---

### What's New in v2.2.1

1. **Hardware-Accelerated AWDL RX Demultiplexing (`_mbuf.cpp`, `_if_ether.h`, `AirportItlwmV2.cpp`)**:
   - Integrated L2 packet dispatching directly within `_if_input` in the network layer. Inbound frames destined for the virtual `awdl0` MAC address or EtherType `0x88F0` (Apple Wireless Direct Link) are dispatched immediately to the virtual `awdl0` Skywalk interface rather than falling through to infrastructure `en0`.
   - Mirrored IPv6 link-local multicast (`33:33:...`) discovery frames to both `en0` and `awdl0` interfaces, ensuring instantaneous AirDrop and Bonjour peer discovery without dropping service records.

2. **Direct Peer Block Ack Negotiation for High-Speed A-MPDU Hardware Bursts (`ieee80211_input.c`)**:
   - Refined net80211 ADDBA (Add Block Ack Request) acceptance to recognize unassociated peer-to-peer relationships.
   - AirDrop/AWDL peers bypass infrastructure 4-way handshake requirements (`!ni->ni_port_valid`) and configure hardware Block Ack agreements (`mwx_mcu_sta_ba`) directly in the MediaTek MT7921/MT7922 hardware MAC, enabling full multi-megabyte/second burst throughput.

3. **Adaptive Modulo-4096 Sequence Sliding Window (`ieee80211_input.c`)**:
   - Replaced legacy 8-packet consecutive drop heuristic with 802.11-2016 standard circular sequence sliding (`new_winstart = (sn - ba_winsize + 1) & 0xfff`).
   - Completely eliminates stalled transfers and packet discards when AirDrop transfers exceed 10 MB.

4. **Apple Vendor SNAP OUI `00:17:F2` Decapsulation (`ieee80211_input.c`)**:
   - Enhanced `ieee80211_decap()` and `ieee80211_amsdu_decap()` to decode both RFC1042 LLC/SNAP headers (`00:00:00`) and Apple's proprietary vendor SNAP headers (`00:17:F2`), ensuring protocol integrity for AirDrop, Continuity, and Universal Control streams.

5. **Radio Priority Arbitration During AP Association (`WCL.cpp`)**:
   - Added automated radio state arbitration that temporarily suspends background AWDL scans during Wi-Fi join handshakes and restores them cleanly once association and 4-way key installation complete.

6. **Dedicated Native Bluetooth Companion Suite (`AirportMtkBt`)**:
   - Built and bundled 100% original companion drivers **`AirportMtkBtPatcher.kext`** and **`AirportMtkBtFw.kext`** under `com.arxusion.AirportMtkBt...`.
   - Provides out-of-the-box Bluetooth 5.2 support for MediaTek MT7921 and MT7922 USB Bluetooth endpoints (`0489:e0e2`, `0489:e0e4`, `0e8d:0608`, `13d3:3563`, `13d3:3564`, `13d3:3567`, `13d3:3568`, `13d3:3578`).

7. **Redesigned Light-Themed Unified Installer (`AirportMtkWlan Installer.app`)**:
   - Modern, clean light interface inspired by Null's Liberator design principles, styled strictly with Apple SF Pro typography.
   - Deploys Wi-Fi, Bluetooth, and AWDL all at once to your OpenCore EFI in a single click.
   - Real-time live execution logs stream directly into an embedded console window as files are copied and `config.plist` is patched.
   - Integrated live GitHub release update checker with asynchronous release verification and one-click download access.
   - Automated `config.plist` backup and one-click restoration utilities.

---

## AirportMtkWlan v2.2.0

### Overview
**AirportMtkWlan v2.2.0** brings native Apple Instant Hotspot support, router channel coexistence handshaking for Apple Continuity (AWDL), and default activation of the `awdl0` virtual interface.

---

### What's New in v2.2.0

1. **Native Apple Instant Hotspot Support (`ieee80211_output.c`, `AirportItlwmSkywalkInterface.cpp`)**:
   - Injected authentic Apple Device (`0x0A`) and Instant Hotspot (`0x0B`) Vendor Information Elements (IEs) directly into 802.11 Association Request frames when connecting to iOS Personal Hotspots.
   - Preserved candidate join flags from macOS Skywalk `setASSOCIATE()` into the 802.11 core controller.
   - Enabled WCL multi-SSID hotspot scan capability (bit 73) on macOS Tahoe in `AirportItlwmV2.cpp`, resolving discovery timeouts and handshake aborts.

2. **Router Channel Coexistence Handshake (`MtkMwx.cpp`)**:
   - Implemented automated Null Data power-save handshake (`mwx_send_null_pm`) transmitting IEEE 802.11 Null frames with `PM=1` to the home AP prior to channel switching, and `PM=0` upon return.
   - Configured `MT_TXD3_SW_POWER_MGMT` in the MediaTek hardware MAC transmission descriptor so router connections remain active during peer-to-peer operations.

3. **Out-of-the-Box AWDL Virtual Interface Activation (`AirportItlwmV2.cpp`, `AirportItlwmSkywalkInterface.cpp`)**:
   - Activated virtual `awdl0` interface creation by default for seamless Apple Continuity services without requiring manual `-mtkawdl` boot-args (override with `-mtknoawdl`).

4. **Unified MediaTek Wireless & Bluetooth Ecosystem**:
   - Bundled and documented companion MediaTek Bluetooth support using `SimpleMtkBtFw.kext` and `SimpleMtkBtPatcher.kext`.

---

## AirportMtkWlan v2.1.6

### Overview
**AirportMtkWlan v2.1.6** is a critical stability and performance release. It resolves system hard-freezes on AMD Ryzen platforms and permanent `lpctl=0x00000004` attach failures across warm reboots on PCIe riser cards without dedicated `PERST#` lines (#11). It also incorporates the v2.1.5 throughput engine overhaul, resolving the `< 40 Mbps` ceiling on MT7921/MT7922 hardware by enabling RX A-MSDU BlockAck agreements, uncapping RX batch processing to 512 frames, and eliminating edge-triggered MSI interrupt stranding.

---

### What's Fixed in v2.1.6

1. **Fix AMD Ryzen PCIe Root Port Deadlock & Section 5.4.1.3 ASPM Sequencing (`MtkMwx.cpp`)**:
   - Fixed ASPM link disable order to clear the Downstream Port (`parent`) before the Upstream Port (`ep`) per PCIe Base Specification Section 5.4.1.3.
   - Bypassed parent bridge ASPM modification entirely on AMD host bridges/root ports (`parent_vendor == 0x1022`). On AMD platforms, macOS lacks native PCIe power management control via ACPI `_OSC`; modifying root port registers corrupted the link state machine and deadlocked the PCIe bus as soon as traffic/DMA began (Issue #11).
   - Parent bridges now never have their L1SS extended capability registers modified directly, matching upstream Linux `mt76_pci_disable_aspm`.
   - Added new boot-args: `-mtkallowaspm` (keep ASPM intact), `-mtknoparentaspm` (skip parent bridge modification), and `-mtkforceparentaspm` (override AMD check if explicitly requested).

2. **Fix Warm-Boot Attach Failures & `lpctl=0x00000004` on Riser Cards (`MtkMwx.cpp`)**:
   - When running on M.2-to-PCIe riser cards without a dedicated `PERST#` line, standby power keeps the MT7922 active across soft/warm reboots.
   - In `mwx_ensure_drv_own()`, early-return if the driver already holds ownership (`(lpctl & PCIE_LPCR_HOST_OWN_SYNC) == 0`).
   - Removed premature `mwx_mcu_fw_pmctrl()` calls that surrendered chip ownership to firmware right before requesting driver ownership.
   - Increased `mwx_mcu_drv_pmctrl()` polling timeout from 50 ms to 500 ms (matching Linux `mt76_poll_msec`), allowing sufficient settling time for firmware/hardware power transitions without dropping into failed WFSYS reset/FLR loops.

3. **Gate AWDL & RSDB Multi-Channel Scheduling behind Boot-Args (`AirportItlwmSkywalkInterface.cpp`, `AirportItlwmV2.cpp`)**:
   - Prevented Skywalk and `wifip2pd` from forcibly initiating Real Simultaneous Dual Band (RSDB) and virtual `awdl0` multi-channel interfaces on single-MAC OpenBSD HALs.
   - Gated `rsdb` capability, SDB flags, and virtual interface creation behind `-mtkawdl` and `-mtkrsdb`.

---

## AirportMtkWlan v2.1.5

### Overview
**AirportMtkWlan v2.1.5** resolves the sustained `< 40 Mbps` bottleneck on MediaTek MT7921/MT7922 Wi-Fi hardware.

---

### What's Fixed in v2.1.5

1. **Enable RX A-MSDU in MCU BlockAck Agreement (`mwx_ampdu_rx_start`)**:
   - Programmed MCU BlockAck parameters to accept aggregated MSDUs inside A-MPDUs.
2. **Prevent Multi-Chunk A-MSDU Packet Drops (`mwx_amsdu_flush`)**:
   - Preserved chained mbufs using linear `mbuf_copyback` so large frame segments are delivered intact to the network stack.
3. **Uncapped RX Queue Drain Budget (`MtkMwx.cpp`)**:
   - Raised per-call RX processing budget to 512 frames (128x4) and up to 2048 descriptors per interrupt pass.
4. **Eliminate Edge-Triggered MSI Stranding (`mwx_intr`)**:
   - Re-triggered `interruptOccurred` when unconsumed work remained in the DMA ring after yielding the workloop.

---

## AirportMtkWlan v2.1.4

### Overview
**AirportMtkWlan v2.1.4** fixes the `< 40 Mbps` throughput ceiling and 15-second workloop starvation on AMD Ryzen / PCIe ASPM systems, removes per-packet TX MMIO doorbell stalls, preserves in-flight RX A-MSDU chains against unrelated management/control traffic (`ba_below` drops), and fixes Wi-Fi `Off -> On` HAL disable/reset recovery.

---

### What's Fixed in v2.1.4

1. **Disable PCIe ASPM (L0s/L1) & L1 PM Substates (L1.1/L1.2) (`MtkMwx.cpp`)**:
   - Added `mwx_pci_disable_aspm()` called during attach, post-FLR, and resume to clear L1SS `CTL1` (`0x0f`) and PCIe `LNKCTL` (`0x03`) on the downstream `MT7921`/`MT7922` endpoint first and its upstream root/switch bridge second (override via `-mtkallowaspm`).
2. **Eliminate `_fWorkloop` (`IO80211WorkQueue`) Starvation (`AirportItlwmV2.cpp`, `SimpleMtkWlan.cpp`, `MtkMwx.cpp`)**:
   - Switched `configureOutputPullModel` off `kIONetworkWorkLoopSynchronous` to the async pull thread (`0`), serializing each `<= 64`-packet burst once via `_fCommandGate->runAction(outputStartGated, ...)`.
   - Bounded `mwx_intr()` (`max_passes = 2`) and `mwx_dma_rx_done()` (`max_chunks = 2`) so the workloop yields `gateLock` promptly to WCL commands, output bursts, and watchdog timers.
3. **Batch TX MMIO Doorbells & Wake `oactive` on Ring Free (`MtkMwx.cpp`)**:
   - Updated `mwx_start()` / `mwx_dma_txwi_enqueue()` to defer `MT_DMA_CPU_IDX` writes to once per 16 frames (or burst end), and updated `mwx_dma_tx_done()` to invoke `mwx_tx_kick(sc)` when TX slots reopen under `oactive`.
4. **Prevent Premature RX A-MSDU Splits & Fix Wi-Fi `Off -> On` Recovery (`MtkMwx.cpp`)**:
   - Restricted non-AMSDU flushes in `mwx_rx()` to `IEEE80211_FC0_TYPE_DATA` frames from `sc_amsdu_ta` so neighbor beacons/control frames do not split A-MSDUs into `ba_below` drops.
   - Completed `Off -> On` HAL disable/reset recovery when firmware state must be reinitialized.

---

## AirportMtkWlan v2.1.3

### Overview
**AirportMtkWlan v2.1.3** resolves sustained throughput bottlenecks, 600–1200 ms loaded bufferbloat/latency spikes, spurious 1000 ms RX stalls, and BlockAck timer/workloop contention under heavy traffic on MediaTek `MT7921`, `MT7921K` (RZ608), and `MT7922` (RZ616) adapters (GitHub Issue `#2`).

---

### What's Fixed in v2.1.3

1. **Advertise Actual Hardware Spatial Streams Before Capability Registration (`MtkMwx.cpp`)**:
   - Extracted `mwx_update_stream_caps()` and called it both at attach and in `mwx_preinit()` once `sc_capa.num_streams` is loaded from MCU (`MT7921`), enabling 2x2 HT/VHT/HE MCS rates instead of being stuck at 1x1 (`mcs_map = 0xfffe`) when `sc_capa.num_streams` was initially `0`.
2. **Prevent Edge-Triggered MSI Interrupt Stranding (`MtkMwx.cpp`)**:
   - In `mwx_intr()`, flush `MT_WFDMA0_HOST_INT_ENA` write with readback and recheck `MT_WFDMA0_HOST_INT_STA & sc_intr_mask` before returning so interrupts arriving while masked are processed immediately rather than stalling up to 1000 ms until `watchdogAction`.
   - Capped `mwx_intr()` at 8 passes and scheduled a 1 ms `sc_intr_to` fallback timeout when still pending so the workloop yields cleanly.
3. **RX DMA Drain Snapshot & Batch Replenish (`MtkMwx.cpp`)**:
   - Removed the mid-loop `MT_DMA_DMA_IDX` re-read inside `mwx_dma_rx_dequeue()` and bounded RX drain + buffer replenishment (`mwx_queue_fill()` every `<= 64` frames, up to 256 frames per interrupt pass) while preserving multi-descriptor `MT_DMA_CTL_LAST_SEC0` chains.
4. **Suppress Active-Traffic Background Scans (`MtkMwx.cpp`)**:
   - Added `mwx_traffic_active()` (`>= 200 pps` in `IEEE80211_S_RUN`) so non-explicit-SSID background scans in `mwx_bgscan()` return `EBUSY` (replaying WCL cache cleanly) instead of pulling the radio off-channel during active transfers.
5. **Firmware WMM/EDCA Configuration & 1024-Slot TX Queue (`MtkMwx.cpp`)**:
   - Updated `mt7921_mcu_set_tx()` to set `.qos = 1` when `IEEE80211_F_QOS` is active and program `req.edca[{2,3,0,1}]` from `ic->ic_edca_ac[EDCA_AC_BE/BK/VI/VO]`, wired `ic->ic_updateedca = mwx_updateedca`, and increased `getTxQueueSize()` from `256` to `1024`.
6. **Throttle BlockAck Reorder Timeout Re-Arming (`ieee80211_input.c`, `ieee80211_node.h`)**:
   - Added `ba_to_last_ns` and `ieee80211_input_ba_rearm_timeout()` to rate-limit `timeout_add_usec(&ba->ba_to, ...)` resets to at most once every `250 ms` (or half of `ba_timeout_val`) per BlockAck RX window.

---

## AirportMtkWlan v1.5.2

### Overview
**AirportMtkWlan v1.5.2** brings Wi-Fi 6 (802.11ax / HE) association capabilities, 256-frame BlockAck window expansion, RX A-MSDU subframe reassembly, and Skywalk link quality metric (LQM) fixes for MediaTek MT7921 / MT7921K (AMD RZ608) and MT7922 (AMD RZ616) wireless chipsets on macOS 26 Tahoe and macOS 15 Sequoia.

---

### What's New in v1.5.2

- **Wi-Fi 6 (802.11ax / HE) Association & Capabilities:**
  - Integrated HE MAC / PHY capability information elements into association requests in `AirportItlwm` and MediaTek HAL (`hal_mwx`).
  - Enables clean association with Wi-Fi 6 APs without falling back prematurely or experiencing handshake disconnects.
- **RX BlockAck Window Scaled to 256:**
  - Increased `net80211` BlockAck reorder buffer from 64 to 256 frames for 802.11ax streams.
  - Eliminates packet drops, retransmission storms, and buffer starvation during sustained multi-hundred Mbps transfers.
- **Hardware RX A-MSDU Reassembly:**
  - Added native A-MSDU subframe unpacking in the packet receive path, delivering true gigabit-class local throughput without truncation.
- **Skywalk RSSI & LQM Metrics Fix:**
  - Fixed `getRSSI` header version formatting and eliminated zero-snapshot anomalies in `LqmBeaconUpdate` to provide smooth, accurate signal bars in macOS menu bar and Control Center.
- **Resolved TXWI Upload Throttling:**
  - Retained and verified the critical TXWI frame-type mask fix ensuring data frames are never misrouted at basic management rates (resolving the previous 1–2 Mbps upload cap).
- **AirportMtkWlan Installer v1.5.2:**
  - Updated native installer utility with automated EFI mounting, OpenCore kext injection, and live kernel extension status reporting.

---

### Package Contents

| Archive | Intended Operating System | Kernel Range |
|---|---|---|
| **`AirportMtkWlan-Tahoe-v1.5.2-RELEASE.zip`** | macOS 26 Tahoe | `25.0.0` - `25.99.99` |
| **`AirportMtkWlan-Sequoia-v1.5.2-RELEASE.zip`** | macOS 15 Sequoia (15.2+) | `24.2.0` - `24.99.99` |
| **`AirportMtkWlan-Installer-v1.5.2.zip`** | macOS 26 / 15 GUI Installer | `24.0.0`+ |
| **`SimpleMtkWlan-v1.5.2-RELEASE.zip`** | Any supported macOS version (Ethernet mode) | `*` |

---

## AirportMtkWlan v1.5.1

### Overview
**AirportMtkWlan** is an open-source native AirPort / Skywalk Wi-Fi kernel extension for **MediaTek MT7921, MT7921K (AMD RZ608), and MT7922 (AMD RZ616)** PCIe wireless adapters on macOS.

This release brings crucial association fixes for modern WPA2/WPA3 mixed access points, updated regulatory domain discovery, and production-ready distribution builds for macOS 26 Tahoe and macOS 15 Sequoia.

---

### What's New in v1.5.1

- **WPA2 / WPA3 Transition Mode Support:**
  - Resolved association failures on mixed WPA2/WPA3 networks and smartphone hotspots.
  - Relaxed strict Protected Management Frame (PMF / MFP) enforcement: client will not mandate MFPR/MFPC when operating in legacy WPA2 transition mode.
  - WCL (Wireless Control Layer) automatically translates SAE candidate targets to PSK for mixed-mode BSSIDs.
- **Regulatory Domain Discovery:**
  - Streamlined country code acquisition hierarchy (`mtk_cc` boot-arg > NVRAM `mtk-wifi-cc` > geolocation / 802.11d country IE > firmware domain).
  - Unlocked full 5 GHz channel tables across standard global regulatory domains.
- **Band Prioritization:**
  - Added configurable band selection knob via NVRAM (`mtk-wifi-band`).
  - Scans 5 GHz channels first by default and automatically de-duplicates overlapping 2.4 GHz twin BSSIDs when signal strength is comparable.
- **Production Build Architecture:**
  - Clean separation of Tahoe (macOS 26) and Sequoia (macOS 15.2+) IO80211 vtable ABI layers.
  - Strict compliance with public Darwin kernel KPIs (`com.apple.kpi.iokit`, `com.apple.kpi.libkern`, `com.apple.kpi.mach`).
  - Comprehensive unit test suite with ASan/UBSan stubs.

---

### Package Contents

| Archive | Intended Operating System | Kernel Range |
|---|---|---|
| **`AirportMtkWlan-Tahoe-v1.5.1-RELEASE.zip`** | macOS 26 Tahoe | `25.0.0` - `25.99.99` |
| **`AirportMtkWlan-Sequoia-v1.5.1-RELEASE.zip`** | macOS 15 Sequoia (15.2+) | `24.2.0` - `24.99.99` |
| **`SimpleMtkWlan-v1.5.1-RELEASE.zip`** | Any supported macOS version (Ethernet mode) | `*` |

---

### OpenCore Quick Setup

1. Copy `AirportMtkWlan.kext` matching your macOS version into `EFI/OC/Kexts/`.
2. Inject into `config.plist` under `Kernel -> Add` with the appropriate `MinKernel` / `MaxKernel`.
3. Set `Kernel -> Quirks -> DisableIoMapper` = `true`.
4. Ensure no conflicting Broadcom or Intel OCLP root patches or Skywalk blocks are applied.
