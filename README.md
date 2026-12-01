# AirportMtkWlan

[![Release](https://img.shields.io/github/v/release/Arxusion/AirportMtkWlan)](https://github.com/Arxusion/AirportMtkWlan/releases)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-macOS%20Tahoe%20%7C%20Sequoia-lightgrey.svg)](https://apple.com/macos)

**Native AirPort & Skywalk Wi-Fi driver for MediaTek MT7921 / MT7921K (AMD RZ608) / MT7922 (AMD RZ616) PCIe cards on macOS.**

`AirportMtkWlan` is an open-source macOS kernel extension based on the OpenBSD `mwx(4)` driver and the `net80211` wireless stack. It integrates directly with Apple's `IO80211Family` and `IOSkywalkFamily` subsystems to provide a seamless, native Wi-Fi experience without requiring OpenCore Legacy Patcher (OCLP) root patches or system framework downgrades.

The repository builds two front-ends:
* **`AirportMtkWlan.kext` (Recommended)**: Drives the card as a genuine native AirPort interface on **macOS 26 Tahoe** and **macOS 15 Sequoia (15.2+)**. Features full support for the macOS Control Center Wi-Fi menu, System Settings, Keychain credentials, auto-join at boot, and private MAC addressing.
* **`SimpleMtkWlan.kext`**: Exposes the card as a virtual Ethernet interface (`enX`) managed via the [SimpleMTK](https://github.com/laobamac/SimpleMTKClient) menu-bar utility. Compatible with older macOS versions.

---

## Features & Implementation Status

| Capability | Status | Implementation Details |
|---|:---:|---|
| **PCIe Initialization & Firmware** | ✅ | Automated firmware staging in 4 KB DMA clusters; MSI interrupt registration |
| **Native macOS Wi-Fi UI** | ✅ | Direct binding to `IO80211SkywalkInterface` and `IO80211Controller` |
| **Channel Scanning** | ✅ | Concurrent 2.4 GHz and 5 GHz sweeps with fast background scan throttling |
| **WPA2-PSK & Enterprise** | ✅ | 4-way EAPOL handshake, PEAP/802.1X MSK & PMKSA caching, hardware CCMP |
| **WPA2 / WPA3 Transition Mode** | ✅ | Dynamic PMF/MFP negotiation and SAE-to-PSK fallback for mixed networks |
| **802.11n (HT20 / HT40)** | ✅ | MCS 0–15, Short Guard Interval (SGI), RX STBC, WMM QoS queuing |
| **802.11ac (VHT20 / 40 / 80)** | ✅ | 2×2 MIMO up to 867 Mbps PHY rate, VHT beamformee, HT LDPC |
| **Frame Aggregation** | ✅ | Hardware A-MPDU session management with TX A-MSDU subframe packing |
| **DMA Watchdog & Recovery** | ✅ | Automatic WFDMA stall detection, PCIe FLR reset, and firmware re-initialization |
| **Power Management (S3)** | ✅ | Clean hardware quiescing on sleep; full re-attach and firmware restore on wake |
| **Network Roaming** | ✅ | Band steering preferring 5 GHz when within 15 dBm RSSI of 2.4 GHz |
| **802.11ax (HE)** | ✅ | Wi-Fi 6 HE association, 256 BlockAck window, and A-MSDU reassembly enabled |
| **Apple Instant Hotspot** | ✅ | Native Apple Device (`0x0A`) & Hotspot (`0x0B`) Vendor IEs in 802.11 Association Requests |
| **Apple Continuity / AWDL** | 🧪 Beta (`v2.3.7-awdl-beta1`) | Native virtual `awdl0` (`IO80211AWDLProtocol` + HW OMAC `HW_BSSID_1`), bidirectional Wi-Fi 6 HE80 2SS + VHT80 fallback, HW TX A-MSDU (`3839B`), `WCID 14` A-MPDU, `fe80::%awdl0/64` NDP routing, and live `MtkAwdlTune` diagnostics (disabled in `v2.3.6` Wi-Fi Only) |
| **Bluetooth Companion** | ✅ | Unified `AirportMtkBtFw.kext` + `AirportMtkBtPatcher.kext` v2.3.7 (WMT/HCI handoff + Tahoe `SRS_7922` Continuity ExtAdv BLE + Enhanced Connections `STATUS 712` crash-loop fix; bundled in `v2.3.7-awdl-beta1` and `AirportMtkBt-v2.3.7.zip`, replaces `BlueToolFixup`) |

---

## Supported Hardware

| Wireless Card | PCI ID | macOS Target | Performance & Stability |
|---|---|---|---|
| **MediaTek MT7921K (AMD RZ608)** | `14c3:0608` | macOS 26 Tahoe / 15 Sequoia | Native Wi-Fi menu, Keychain auto-join, full VHT80 speeds |
| **MediaTek MT7921** | `14c3:7961` | macOS 26 Tahoe / 15 Sequoia | Verified operational on identical chip architecture |
| **MediaTek MT7922 (AMD RZ616)** | `14c3:0616` | macOS 26 Tahoe / 15 Sequoia | Native Wi-Fi menu and full 802.11ac support |
| **MediaTek MT7922** | `14c3:7922` | macOS 26 Tahoe / 15 Sequoia | Operational with standard channel widths |

> [!NOTE]
> - Ensure any vendor SSDT designed to disguise or disable non-Apple Wi-Fi cards (such as `SSDT-Disable_Network_*.aml`) is disabled in your OpenCore configuration. The device must present its native vendor ID `0x14C3`.
> - **Unsupported / Out-of-Scope Hardware**: USB MediaTek adapters such as **MT7921AU** (`0e8d:7961`) and different PCIe silicon such as **MediaTek MT7902 / MT7902LEN** are **not supported**. This driver exclusively targets PCIe MT7921 (`MT7921`/`MT7921K`/`RZ608`) and MT7922 (`MT7922`/`RZ616`) chipsets.

---

## Installation Guide (OpenCore)

### Option A: Graphical OpenCore Installer (Recommended)
Download **`AirportMtkWlan-WiFi-Installer-v2.3.6.zip`** (for daily Wi-Fi) or **`AirportMtkWlan-AWDL-Beta-Installer-v2.3.7.zip`** (All 3: Wi-Fi + Bluetooth + AWDL Beta) from [Releases](https://github.com/Arxusion/AirportMtkWlan/releases).
> [!TIP]
> **Two Release Tracks**:
> * Use the **Wi-Fi Only Stable Release (`v2.3.6`)** if you need fast, reliable daily Wi-Fi without experimental AWDL (AWDL is disabled and Bluetooth kexts are left untouched). Includes raw cacheable RX ring, TX/RX Block Ack throughput fixes, and A-MSDU RX subframe validation.
> * Use the separate **All 3 Beta Release (`v2.3.7-awdl-beta1`)** to test experimental AirDrop / Continuity / AWDL (requires OpenCore `DisableIoMapper`, macOS 15.2+ Sequoia or macOS 26 Tahoe). **`v2.3.7-awdl-beta1` bundles `AirportMtkBtFw.kext` and `AirportMtkBtPatcher.kext`** for native Continuity BLE discovery (replaces `BlueToolFixup.kext`, Intel/Broadcom BT kexts, and `-ibtcompatbeta`, and automatically injects `bt_pcie_srs=1 bt-transport-override=0`). Attach a redacted archive from **Grab Full Logs (Admin · Recommended)** / `sudo ./tools/mtk-grab-logs.sh` if any issue occurs.

- Launch `AirportMtkWlan Installer.app`
- Select your target OpenCore EFI partition (or click **Mount System EFI** / **Browse...** to locate `EFI/OC`)
- Choose your OS flavor (`macOS 26 Tahoe` or `macOS 15 Sequoia`, or `SimpleMtkWlan`)
- Click **Deploy Wi-Fi-Only Kext to EFI** (or **Deploy All 3 (Wi-Fi + BT + AWDL Beta) to EFI** in the All-3 Beta app) — the app installs the matching Wi-Fi kext (and Bluetooth suite in All-3 Beta while disabling conflicting BT kexts and adding required `bt_pcie_srs=1 bt-transport-override=0`), enables `DisableIoMapper`, backs up `config.plist`, and configures OpenCore automatically.

### Option B: Manual Installation

1. Download the release package matching your macOS version and track from [Releases](https://github.com/Arxusion/AirportMtkWlan/releases):
   * **Daily Wi-Fi (Recommended, `v2.3.6`)**: `AirportMtkWlan-Tahoe-WiFi-v2.3.6.zip` (**macOS 26 Tahoe**), `AirportMtkWlan-Sequoia-WiFi-v2.3.6.zip` (**macOS 15 Sequoia 15.2+**), or `SimpleMtkWlan-v2.3.6.zip` (**macOS 14 Sonoma / 13 Ventura or earlier** with [SimpleMTK](https://github.com/laobamac/SimpleMTKClient))
   * **All 3 Beta (`v2.3.7-awdl-beta1`)**: `AirportMtkWlan-Tahoe-AWDL-Beta-v2.3.7.zip` (**macOS 26 Tahoe**) or `AirportMtkWlan-Sequoia-AWDL-Beta-v2.3.7.zip` (**macOS 15 Sequoia 15.2+**), plus **`AirportMtkBt-v2.3.7.zip`** (`AirportMtkBtFw.kext` + `AirportMtkBtPatcher.kext` — load `Lilu.kext` before `AirportMtkBtPatcher.kext`, **disable/remove `BlueToolFixup.kext`**, and add **`bt_pcie_srs=1 bt-transport-override=0`** to `boot-args` on macOS Tahoe for native `SRS_7922` Continuity BLE advertising)
2. Extract and place the `.kext` bundles into your EFI directory: `EFI/OC/Kexts/`.
3. Add the kernel extension entry to your `config.plist` under `Kernel -> Add`:

#### For macOS 15 Sequoia:
```xml
<dict>
    <key>Arch</key>
    <string>x86_64</string>
    <key>BundlePath</key>
    <string>AirportMtkWlan.kext</string>
    <key>Comment</key>
    <string>MediaTek MT7921 / MT7922 Native Wi-Fi Driver (Sequoia)</string>
    <key>Enabled</key>
    <true/>
    <key>ExecutablePath</key>
    <string>Contents/MacOS/AirportMtkWlan</string>
    <key>MinKernel</key>
    <string>24.2.0</string>
    <key>MaxKernel</key>
    <string>24.99.99</string>
    <key>PlistPath</key>
    <string>Contents/Info.plist</string>
</dict>
```

#### For macOS 26 Tahoe:
```xml
<dict>
    <key>Arch</key>
    <string>x86_64</string>
    <key>BundlePath</key>
    <string>AirportMtkWlan.kext</string>
    <key>Comment</key>
    <string>MediaTek MT7921 / MT7922 Native Wi-Fi Driver (Tahoe)</string>
    <key>Enabled</key>
    <true/>
    <key>ExecutablePath</key>
    <string>Contents/MacOS/AirportMtkWlan</string>
    <key>MinKernel</key>
    <string>25.0.0</string>
    <key>MaxKernel</key>
    <string>25.99.99</string>
    <key>PlistPath</key>
    <string>Contents/Info.plist</string>
</dict>
```

> [!IMPORTANT]
> - **Enable `Kernel -> Quirks -> DisableIoMapper = true` in OpenCore**: The driver programs physical DMA rings directly and does not support AppleVTD IOMMU remapping. Leaving AppleVTD enabled can cause firmware/DMA stalls or Wi-Fi failures on Tahoe and Sequoia.
> - **AMD Ryzen Laptops & Power Management**: If your board drops PCIe link state on S3 wake or boot with NootedRed/iGPU quirks, ensure PCIe ASPM is disabled in BIOS/DeviceProperties for the Wi-Fi root port and avoid `-wegnoigpu` on AMD APU systems relying on NootedRed. Setting `amtk_syspm=1` is active by default and reloads firmware on power-loss wake (`amtk_syspm=0` disables it).
> - **Match your macOS kernel version**: Use the **Sequoia** build with `MinKernel = 24.2.0` / `MaxKernel = 24.99.99` on macOS 15.2+ and the **Tahoe** build with `MinKernel = 25.0.0` / `MaxKernel = 25.99.99` on macOS 26. Setting the wrong `MinKernel` prevents injection, and injecting the wrong OS build breaks `IO80211SkywalkInterface` vtables.
> - **Fixing OpenCore `Invalid Parameter` at boot**: Re-download the matching zip (do not rename/strip inside the `.kext` bundle), confirm `Arch = x86_64`, `ExecutablePath = Contents/MacOS/AirportMtkWlan`, `PlistPath = Contents/Info.plist`, and remove any old copies from `/Library/Extensions` or `EFI/OC/Kexts`.
> - **Do NOT** load `AirportMtkWlan.kext` and `SimpleMtkWlan.kext` simultaneously.

---

## Configuration & Tuning

### NVRAM Variables

Configuration properties can be set in OpenCore NVRAM (`7C436110-AB2A-4BBB-A880-FE41995C9F82`) as either `<string>` or `<data>` values (both `mtk-*` and `nmx-*` aliases are supported):

| Property | Values | Description |
|---|---|---|
| `mtk-wifi-band` / `nmx-wifi-band` | `5`, `2`, *unset* | `5` restricts the driver to 5 GHz channels and suppresses duplicate 2.4 GHz twin SSIDs; `2` restricts to 2.4 GHz; unset keeps both bands visible while preferring 5 GHz for dual-band roaming. |
| `mtk-wifi-cc` / `nmx-wifi-cc` | e.g. `CN`, `US`, `IN`, `DE`, `00` | Overrides the regulatory country code (`<string>` or ASCII `<data>`). When unset, 802.11d Country IEs from connected/scanned APs are resolved automatically (`mtkcc`). |

### Boot Arguments

Optional boot arguments can be added to `boot-args` in OpenCore:

* `mtk_cc=XX` — Overrides the 2-letter ISO country code.
* `amtk_pmf=0` — Disables automatic Protected Management Frames (PMF/MFP is enabled by default with Open System status 30 comeback retry for WPA3/mixed routers).
* `amtk_autoreset=0` — Disables automatic SER / deaf-RX / WFDMA stall recovery resets.
* `amtk_syspm=0` — Disables S3 sleep/wake power-loss firmware reload (`12s` ack budget).
* `-no160` — Restricts 802.11ac/ax to 80 MHz channel width (disables 160 MHz).
* `-novht` — Disables 802.11ac VHT capabilities (limits connection to 802.11n).
* `-noht40` — Restricts 802.11n to 20 MHz channel width.
* `-mtknoamsdu` — Disables hardware TX A-MSDU inside A-MPDU aggregation.
* `-mtknoawdl` — Disables virtual `awdl0` interface initialization even in the AWDL Beta build.
* `-mtkawdlforce` — *(AWDL Beta)* Allows AWDL arming on unverified Tahoe minor builds when vtable validation passes.
* `amtk_awdl_he=0|1` — *(AWDL Beta, default `1`)* Enables single-channel Wi-Fi 6 HE negotiation with automatic VHT fallback.
* `amtk_awdl_amsdu=0|1` — *(AWDL Beta, default `1`)* Enables 3839 B hardware TX A-MSDU inside AWDL A-MPDU frames.
* `amtk_awdl_ba=0|1` / `amtk_awdl_rx_ba=0|1` — *(AWDL Beta, default `1`)* Controls AWDL TX/RX Block Ack sessions on `WCID 14`.
* `amtk_awdl_bw=20|40|80` — *(AWDL Beta, default `80`)* Caps AWDL channel bandwidth (MHz).
* `amtk_awdl_ndp=0` — *(AWDL Beta)* Disables kernel `PF_ROUTE` `fe80::%awdl0/64` & permanent peer NDP neighbor injection.
* `amtk_awdl_rate=0` — *(AWDL Beta)* Disables adaptive AWDL unicast TX rate scaling (pins to 6 Mbps OFDM).
* `amtk_awdl_ht=0` — *(AWDL Beta)* Caps adaptive AWDL unicast TX rates at 54 Mbps OFDM (disables 5 GHz HT MCS7).
* `amtk_awdl_standalone=0` — *(AWDL Beta)* Disables unassociated / standalone AWDL TX & action RX on channel `6`.
* `bt_pcie_srs=1 bt-transport-override=0` — *(Bluetooth, required on macOS Tahoe)* Enables native `SRS_7922` extended BLE Continuity advertising over USB when using `AirportMtkBtFw` + `AirportMtkBtPatcher` (with `BlueToolFixup.kext` disabled). Automatically added by the All-3 Beta GUI Installer.
* `-mtkbtno7921srs` — *(Bluetooth)* Disables mapping non-BAM MT7921 USB IDs to Apple `SRS_7922` (falls back to third-party BCM mode).
* `-smbtcompatoff` — Disables `AirportMtkBtPatcher` hooks cleanly.
* `-mtkwlanoff` — Emergency safe-boot flag: parks the driver and halts initialization without panicking.

---

## Diagnostics, Log Grabber & Bug Reporting

When something fails to load, scan, toggle Wi-Fi, or connect, use the built-in diagnostic log grabber to capture every log needed for debugging in one automatically redacted `.tar.gz` archive:

* **From the GUI Installer (Recommended)**: Open **AirportMtkWlan Installer**, click **Boot Diagnostics**, choose **Grab Full Logs (Admin · Recommended)** (so `dmesg`, `wdutil`, previous-boot kernel logs, and your sanitized OpenCore config are included), then click **Open GitHub Issues** and drag the `.tar.gz` archive from your Desktop into your issue or reply.
* **From Terminal or Finder**:

```sh
# Full redacted diagnostic archive saved to Desktop:
sudo ./tools/mtk-grab-logs.sh
# Or double-click tools/Grab Logs.command in Finder

# Quick in-kernel MtkDebugLog ring buffer only (no root required):
./tools/mtklog.sh > mtk_debug.log
```

Captured archives automatically redact usernames, hostnames, serial numbers, UUIDs, `MLB`/`ROM`, Wi-Fi keys/passphrases, SSIDs, BSSID/MAC host bytes, and IP addresses before saving, while preserving `MtkDebugLog`, MediaTek PCI/USB IDs, `kmutil` & `/Library/Extensions` state, `airportd`/`kernel` logs, and sanitized OpenCore settings.

---

## Building from Source

Detailed build requirements, Xcode project instructions, and unit test details are documented in [DEVELOPMENT.md](DEVELOPMENT.md).

```sh
# Clone with submodules
git clone --recurse-submodules https://github.com/Arxusion/AirportMtkWlan.git
cd AirportMtkWlan

# Compile Release build for macOS 26 Tahoe
AIRPORT_OS=tahoe ./build-macos.sh Release AirportMtkWlan
```

---

## Upstream Credits & License

**AirportMtkWlan** (`AirportMtkWlan`, `AirportMtkBt`, and the OpenCore Graphical Installer) is developed and maintained by **[Aswini Soni (Arxusion)](https://github.com/Arxusion)** and distributed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**.

Upstream open-source foundations and license notices preserved in this repository:

* **[laobamac (王孝慈)](https://github.com/laobamac)** — Upstream `SimpleMtkWlan` (`GPL-3.0`) and Sequoia/Tahoe WCL Wi-Fi architecture.
* **[zxystd (钟先耀)](https://github.com/OpenIntelWireless/itlwm)** — Upstream `net80211` / `AirportItlwm` (`GPL-2.0` / `GPL-3.0`).
* **[pengubow](https://github.com/pengubow/SimpleMtkWlan)** & **[flxxxxddd](https://github.com/flxxxxddd/SimpleMtkWlan)** — Upstream MediaTek WCL bring-up work.
* **[yusufcanyavic](https://github.com/yusufcanyavic/YYavicWiFi)** (`GPL-3.0-or-later`) — 256-entry RX BlockAck reorder window, HE STA firmware TLV builder, and RX A-MSDU reassembly.
* **OpenBSD & Linux `mt76`** — Hardware register/programming reference and `mwx(4)` driver (`ISC` / `GPL-2.0`).
* **[Acidanthera](https://github.com/acidanthera)** — `MacKernelSDK` and `OpenCore` (`BSD-3-Clause`).

See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md) for complete terms and upstream source attributions. Individual files retain their original copyright and license notices, and embedded MediaTek firmware binaries remain under their respective vendor redistribution licenses.
