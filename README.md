# AirportMtkWlan

[![Release](https://img.shields.io/github/v/release/Arxusion/AirportMtkWlan?style=flat-square)](https://github.com/Arxusion/AirportMtkWlan/releases)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue?style=flat-square)](LICENSE)
[![macOS](https://img.shields.io/badge/macOS-26%20Tahoe%20%7C%2015%20Sequoia-black?style=flat-square)](https://www.apple.com/macos)
[![Hardware](https://img.shields.io/badge/MediaTek-MT7920%20%7C%20MT7921%20%7C%20MT7922-0f766e?style=flat-square)](#supported-hardware)

Native AirPort Wi-Fi 6 and Continuity drivers for **MediaTek MT7920**, **MT7921 / RZ608**, and **MT7922 / RZ616** PCIe wireless cards on macOS — no OpenCore Legacy Patcher (OCLP) root patches or system framework downgrades required.

Built on OpenBSD's `mwx(4)` hardware driver and `net80211` stack, `AirportMtkWlan` binds directly to Apple's `IO80211Family` and `IOSkywalkFamily` subsystems so Control Center Wi-Fi, System Settings, Keychain auto-join, Private Wi-Fi Address, and Instant Hotspot work just like an Apple card.

---

## Which Download Should You Pick?

`v2.4.8` ships two installers inside one unified [Latest Release](https://github.com/Arxusion/AirportMtkWlan/releases/latest):

| Track | Release Asset (`v2.4.8`) | What's Included | Best For |
|---|---|---|---|
| **Full Suite (Recommended)** | **`AirportMtkWlan-Installer-v2.4.8.zip`** | `AirportMtkWlan.kext` (Tahoe with `awdl0` / Sequoia Wi-Fi 6 + opt-in `-mtkawdl=1`), unified Bluetooth (`AirportMtkBtFw` + `AirportMtkBtPatcher`), `SimpleMtkWlan.kext`, and Graphical Installer | Full native Wi-Fi 6 + Bluetooth Continuity + bidirectional AirDrop / AirPlay |
| **Wi-Fi Only** | **`AirportMtkWlan-WiFi-Installer-v2.4.8.zip`** | `AirportMtkWlan.kext` (`WIFI_ONLY=1`, AWDL disabled), `SimpleMtkWlan.kext`, and Graphical Installer | Minimal daily Wi-Fi setup with zero AWDL overhead and untouched Bluetooth |

> [!CAUTION]
> **`AirportMtkWlan.kext` does NOT work alongside `SimpleMtkWlan.kext`.**
> Before booting `AirportMtkWlan.kext`, **completely remove `SimpleMtkWlan.kext`** (and legacy `SimpleMtkBtFw` / `SimpleMtkBtPatcher` / `MtkWireless*` / `mtkwm.kext`) from `EFI/OC/Kexts/`, disable or remove it in `EFI/OC/config.plist`, and remove any copy from `/Library/Extensions/` (then run `sudo kmutil clear-staging` if `/Library/Extensions/` had it). Running or leaving both kexts active breaks Wi-Fi attach and kext loading.

> [!TIP]
> **Verified AirDrop & AWDL status (`v2.4.8`)**:
> - **`v2.4.8` Highlights**: Fixes `bluetoothd` APFS `decmpfs` page-dirtying `SIGBUS` crash loops (`PR #68`), forces AAC-LC for AirPods on Sequoia (`PR #66`, `-mtkbtnoaaclc` disables), fixes `AirportMtkBtPatcher` USB reset/re-enumeration `g_btPatchLogSvc` use-after-free panic (`#56`), and clears `MT_WF_RFCR` AWDL RX drop bits in the associated `HomeOnly` path (`#65`).
> - **Strategy B Multi-Channel Off-Channel AWDL (`PR #54`) & Sequoia Bring-Up (`PR #61`)**: Supports cross-channel AirDrop and non-social 5 GHz AP channels (`149`/`157`/`161` etc.) on Tahoe by default, plus opt-in MT7921 Sequoia 15.8.3 (`24H241`) `awdl0` bidirectional AirDrop (~2.5 MB/s) when `-mtkawdl=1` is set (`docs/awdl-sequoia-24H241.md`).
> - **Opt-In Continuity Camera `llw0` (`PR #60`)**: Adds opt-in `llw0` companion interface (`-mtkllw`, TID 7 Block Ack & unicast MI tracking) for wireless iPhone microphone capture (`docs/llw0-camera.md`).
> - **MT7922 / RZ616 (`14c3:7922`, `14c3:0616`)**: HE80 + HW TX A-MSDU enabled by default — **693 Mbps TX / 579 Mbps RX** peak in iOS 27 testing (`PR #44`), **62.44 MB/s** (`PR #54`) and **500 MB `Mac ↔ iPhone` AirDrop transfers in under 1 minute both ways** with working sleep/wake (`#43`, `#54`).
> - **MT7921 / RZ608 (`14c3:7961`, `14c3:0608`) & MT7920 (`14c3:7920`)**: MT7921 automatically defaults AWDL to VHT80 2SS (`amtk_awdl_he=0`, `amtk_awdl_amsdu=0`) with zero boot-args needed (`#39`) — bidirectional AirDrop verified (`Mac ↔ iPhone` and `Mac ↔ iPad`). MT7920 (`14c3:7920`) + Foxconn BT (`0489:e134/e135/e158`) supported with `1a` firmware (`PR #50`).

---

## Supported Hardware

| Card / Module | PCI ID | Status | Notes |
|---|---|---|---|
| **MediaTek MT7920** | `14c3:7920` | ✅ Wi-Fi 6 + BT (`PR #50`) | Uses `1a` firmware blobs + Foxconn BT IDs `0489:e134/e135/e158` |
| **MediaTek MT7921K (AMD RZ608)** | `14c3:0608` | ✅ Wi-Fi 6 + BT + AirDrop | VHT80 AWDL auto-defaulted; full HE80 Wi-Fi 6 |
| **MediaTek MT7921** | `14c3:7961` | ✅ Wi-Fi 6 + BT + AirDrop | Bidirectional AirDrop verified (`Mac ↔ iPad` / `iPhone`, `#39`) |
| **MediaTek MT7922 (AMD RZ616)** | `14c3:0616` | ✅ Wi-Fi 6 + BT + AirDrop (HE80) | Confirmed fast AirDrop (`Mac ↔ iPhone`) on HE80 |
| **MediaTek MT7922** | `14c3:7922` | ✅ Wi-Fi 6 + BT + AirDrop (HE80) | Same silicon as RZ616 (`693 Mbps` peak, sleep/wake & multi-channel verified) |

**Out of scope / Not supported**: USB adapters (**MT7921AU**, `0e8d:7961`) and different PCIe silicon (**MT7902 / MT7902LEN**).

---

## What It Supports

* **Native AirPort Integration**: Works cleanly inside Control Center, System Settings, Keychain, and Location-aware Wi-Fi menus (`macOS 26 Tahoe` & `macOS 15.2+ Sequoia`). Legacy `SimpleMtkWlan.kext` (for macOS 13–14 with [SimpleMTK](https://github.com/laobamac/SimpleMTKClient)) is also included.
* **Wi-Fi 6** supports 2×2 MIMO `802.11ax` (HE) and `802.11ac` (VHT20/40/80) up to 867+ Mbps link rates, a 256-entry RX Block Ack reorder window, a cacheable RX ring and validated A-MSDU reassembly (`PR #42`).
* **Wi-Fi security** includes WPA2-PSK and 802.1X / PEAP. [WPA3-Personal](docs/wpa3-sae.md) supports SAE with mandatory PMF, H2E, SAE-PK, over-the-air FT-SAE and CCMP/GCMP at 128 and 256 bits. Transition mode prefers SAE when the system supplies a usable password and the AP supports PMF. An MT7922 development build joined a WPA3-Personal network on Tahoe. The full cipher matrix has been tested offline.
* **Self-Healing Hardware Layer**: Contiguous DMA staging, WFDMA stall & deaf-RX auto-recovery (`amtk_autoreset`), and clean S3 sleep/wake firmware restoration (`amtk_syspm`).
* **Bluetooth Continuity Suite** *(Full Suite / `AirportMtkBt`)*: Unified `AirportMtkBtFw.kext` + `AirportMtkBtPatcher.kext` with native Tahoe `SRS_7922` extended Continuity BLE advertising and the `DisableEnhancedConnections` fix for `STATUS 712` restarts.
* **Native `awdl0` / AirDrop** *(Full Suite)*: Native `IO80211AWDLProtocol` on hardware `HW_BSSID_1` with `OpClass 128` 80 MHz advertisement, HE80 2SS + HW TX A-MSDU (MT7922), out-of-the-box VHT80 2SS (MT7921), `WCID 14` A-MPDU, and `fe80::%awdl0/64` NDP routing.

---

## Installation

### Option A — Graphical OpenCore Installer (Recommended)

Download either **`AirportMtkWlan-Installer-v2.4.8.zip`** (Full Suite: Wi-Fi + Bluetooth + AWDL/AirDrop) or **`AirportMtkWlan-WiFi-Installer-v2.4.8.zip`** (Wi-Fi Only) from [Releases](https://github.com/Arxusion/AirportMtkWlan/releases).

1. Launch **`AirportMtkWlan Installer.app`**.
2. Pick your EFI partition (or click **Mount System EFI** / **Browse...** to point at `EFI/OC`).
3. Choose your macOS target (`macOS 26 Tahoe`, `macOS 15 Sequoia`, or `SimpleMtkWlan`).
4. Click **Deploy**, let it back up `config.plist`, verify `DisableIoMapper`, configure Bluetooth NVRAM keys (`bluetoothInternalControllerInfo` + `bluetoothExternalDongleFailed` in `Add`/`Delete`, plus `bt_pcie_srs=1 bt-transport-override=0` on Tahoe) in Full Suite, and reboot.

### Option B — Manual OpenCore Setup

1. Grab the matching zip for your macOS version from [Releases](https://github.com/Arxusion/AirportMtkWlan/releases) and copy the `.kext` bundles into `EFI/OC/Kexts/`.
   * If installing **Full Suite (`AirportMtkBt`)**, make sure **`Lilu.kext`** loads *before* `AirportMtkBtPatcher.kext`, **disable/remove `BlueToolFixup.kext` and any existing `MtkWirelessBT.kext` / third-party BT patcher**, add `bluetoothInternalControllerInfo` (14 zero bytes) + `bluetoothExternalDongleFailed` (`00`) to `NVRAM -> Add` and `NVRAM -> Delete` (`7C436110-AB2A-4BBB-A880-FE41995C9F82`), and on **macOS 26 Tahoe** add **`bt_pcie_srs=1 bt-transport-override=0`** to OpenCore NVRAM `boot-args`.
2. Add the matching `Kernel -> Add` entry to `config.plist`:

<details>
<summary><strong>macOS 26 Tahoe (Kernel 25.x)</strong></summary>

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

</details>

<details>
<summary><strong>macOS 15.2+ Sequoia (Kernel 24.2+)</strong></summary>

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

</details>

### Important OpenCore Checklist

> [!IMPORTANT]
> 1. **`Kernel -> Quirks -> DisableIoMapper = true`** is required — the card uses direct physical DMA rings without AppleVTD remapping.
> 2. **Match your macOS build**: Injecting the Sequoia kext on Tahoe (or vice versa) breaks `IO80211SkywalkInterface` vtables.
> 3. **Keep `/Library/Extensions` & `AuxKC` clean**: Never install Wi-Fi kexts into `/Library/Extensions` alongside OpenCore injection (and remove old `SimpleMtkWlan.kext` / `mtkwm` / conflicting copies).
> 4. **Remove `SimpleMtkWlan.kext` completely**: `AirportMtkWlan.kext` does **not** work alongside `SimpleMtkWlan.kext` — remove `SimpleMtkWlan.kext` from `EFI/OC/Kexts/`, `EFI/OC/config.plist`, and `/Library/Extensions/`, and disable any SSDT that hides `14C3` Wi-Fi devices (e.g. `SSDT-Disable_Network_*.aml`).
> 5. **AMD Ryzen Laptops**: Disable PCIe ASPM in BIOS/DeviceProperties for the Wi-Fi root port if wake drops the card, and do not add `-wegnoigpu` on APUs using NootedRed.

---

## Tuning & Configuration

### NVRAM Variables (`7C436110-AB2A-4BBB-A880-FE41995C9F82`)

Accepts either `<string>` or `<data>` (`mtk-*` and `nmx-*` prefixes both work):

| Property | Values | Effect |
|---|---|---|
| `mtk-wifi-band` | `5`, `2`, *unset* | `5` forces 5 GHz only (hides duplicate 2.4 GHz twin SSIDs); `2` forces 2.4 GHz; default keeps both while preferring 5 GHz |
| `mtk-wifi-cc` | `US`, `CN`, `IN`, `DE`, `00` | Locks regulatory country code (auto-resolved from AP 802.11d Country IEs when unset) |
| `bluetoothInternalControllerInfo` | `<data>AAAAAAAAAAAAAAAAAAA=</data>` (14 zero bytes) | Standard Dortania Bluetooth NVRAM stub (also add under `NVRAM -> Delete` for `7C436110-AB2A-4BBB-A880-FE41995C9F82`) |
| `bluetoothExternalDongleFailed` | `<data>AA==</data>` (`00`, 1 byte) | Clears macOS stuck external-dongle failure state (also add under `NVRAM -> Delete` for `7C436110-AB2A-4BBB-A880-FE41995C9F82`) |

### Boot Arguments

<details>
<summary><strong>Wi-Fi, Bluetooth & AWDL Boot Arguments Reference</strong></summary>

| Flag | Default | Purpose |
|---|---|---|
| `mtk_cc=XX` | auto | Overrides 2-letter regulatory country code |
| `amtk_pmf=0` | enabled | Disables automatic Protected Management Frames + Open System comeback retry |
| `amtk_autoreset=0` | enabled | Disables automatic SER / deaf-RX / WFDMA stall recovery resets |
| `amtk_syspm=0` | enabled | Disables S3 sleep/wake power-loss firmware reload (`12s` ack budget) |
| `-no160` / `-novht` / `-noht40` | off | Caps max channel width (`80 MHz`, `HT`, or `20 MHz`) |
| `-mtknoamsdu` | off | Disables hardware TX A-MSDU packing on Wi-Fi data |
| `-mtkwlanoff` | off | Emergency safe-boot flag that parks the driver cleanly without panicking |
| `-mtkwcldbg` | off | Enables verbose WCL / 802.1X / DPS association trace logging (silenced by default) |
| `bt_pcie_srs=1 bt-transport-override=0` | required on Tahoe | Enables native `SRS_7922` extended Continuity BLE advertising for `AirportMtkBt*` |
| `-mtkbtno7921srs` / `-smbtcompatoff` | off | Falls back non-BAM MT7921 BT to BCM mode / disables `AirportMtkBtPatcher` |
| `-mtkbt2mphy` | off | Opt-in LE 2M default connection PHY (`HCI_OP_LE_SET_DEFAULT_PHY`) |
| `-mtkbtnoaaclc` | off | Sequoia 15.8.3 (`24H241`): keeps Apple AAC-ELD for AirPods. By default `AirportMtkBtPatcher` makes `bluetoothd` use AAC-LC, because AirPods play no sound with AAC-ELD on MT79xx (pause after ~3 s) |
| `-mtkbtnoclkfix` | off | Sequoia 15.8.3 (`24H241`): keeps `bluetoothd`'s original `HCI_Read_Clock` check. By default `AirportMtkBtPatcher` makes it accept MT7921 replies (connection handle 0), otherwise AirPods stay silent on every playback after the first A2DP suspend |
| `-mtknoawdl` | off | Keeps `awdl0` disabled when running the Full Suite kext |
| `-mtkawdl=1` | off | Opt-in Sequoia 15.8.3 (`24H241`) native `awdl0` / AirDrop (`PR #61`) |
| `-mtkllw` | off | Opt-in `llw0` companion interface for Continuity Camera wireless mic (`PR #60`) |
| `-mtkawdlforce` | off | Arms `awdl0` on unverified Tahoe minor builds if vtable checks pass |
| `amtk_awdl_he=0\|1` | `1` (MT7922) / `0` (MT7921) | Enables single-channel HE80 negotiation with automatic VHT fallback |
| `amtk_awdl_amsdu=0\|1` | `1` (MT7922) / `0` (MT7921) | Enables `3839 B` HW TX A-MSDU inside AWDL A-MPDU frames |
| `amtk_awdl_ba=0\|1`, `amtk_awdl_rx_ba=0\|1` | `1` | Controls AWDL TX and RX Block Ack sessions on `WCID 14` |
| `amtk_awdl_bw=20\|40\|80` | `80` | Caps AWDL channel bandwidth (MHz) |
| `amtk_awdl_ndp=0`, `amtk_awdl_rate=0`, `amtk_awdl_ht=0`, `amtk_awdl_standalone=0` | off | Diagnostic isolation toggles for NDP routing, fixed 6/54 Mbps TX, and standalone ch 6 |

</details>

---

## Diagnostics & Bug Reports

If something fails to scan, connect, wake from sleep, or transfer over AirDrop, please attach a redacted diagnostic archive rather than cropped screenshots:

* **In the GUI Installer**: Open **Boot Diagnostics** → **Grab Full Logs (Admin · Recommended)** → attach the `.tar.gz` saved to Desktop to your GitHub issue.
* **In Terminal or Finder**:

```sh
sudo ./tools/mtk-grab-logs.sh        # Full redacted bundle -> Desktop
# or double-click tools/Grab Logs.command in Finder
./tools/mtklog.sh > mtk_debug.log    # Quick kernel MtkDebugLog dump (no sudo)
```

Secrets, passphrases, SSIDs, BSSID/MAC host bytes, IPs, serials, UUIDs, and local usernames are stripped automatically before the archive is written.

---

## Building from Source

Full build instructions and host unit tests live in [DEVELOPMENT.md](DEVELOPMENT.md).

```sh
git clone --recurse-submodules https://github.com/Arxusion/AirportMtkWlan.git
cd AirportMtkWlan

# Daily Wi-Fi build for macOS 26 Tahoe (use AIRPORT_OS=sequoia for 15.2+, AWDL=1 for Full Suite)
AIRPORT_OS=tahoe ./build-macos.sh Release AirportMtkWlan
```

---

## Credits & License

**AirportMtkWlan** (`AirportMtkWlan`, unified `AirportMtkBt`, and the OpenCore Graphical Installer) is developed and maintained by **[Aswini Soni (Arxusion)](https://github.com/Arxusion)** and licensed under **`GPL-3.0-or-later`**.

Standing on the shoulders of open-source work preserved in this repository:
* **[laobamac (王孝慈)](https://github.com/laobamac)** — Upstream `SimpleMtkWlan` and Sequoia/Tahoe WCL bring-up.
* **[zxystd (钟先耀)](https://github.com/OpenIntelWireless/itlwm)** — Upstream `net80211` / `AirportItlwm`.
* **[pengubow](https://github.com/pengubow/SimpleMtkWlan)** & **[flxxxxddd](https://github.com/flxxxxddd/SimpleMtkWlan)** — Upstream MediaTek WCL adaptations.
* **[yusufcanyavic](https://github.com/yusufcanyavic/YYavicWiFi)** — 256-entry RX BlockAck reorder window, HE STA TLVs, and RX A-MSDU reassembly (`GPL-3.0-or-later`).
* **Community contributors** — `seaurching` (802.1X/WCL enterprise & Sequoia `24H241` AWDL/AirDrop + warm-reboot BT fixes), `netsflex` (opt-in `llw0` Continuity Camera mic & unicast MI hardening), `Giraffe12311` (RX WTBL BA, raw cacheable RX ring, TX A-MPDU & A-MSDU validation), `yuanshuai2017` (HE80 AWDL, HW TX A-MSDU, BT `STATUS 712` fix), `XiaoweiTSN` (Strategy B multi-channel AWDL, Tahoe BT S3 wake & `bluetoothd` patches, lifecycle/DMA hardening), `IceFire-Fox` (MT7920 `14c3:7920` Wi-Fi + BT support), `kagaminehaku` (cold-boot ROM patch semaphore contention & `PATCH_IS_DL` attach recovery), `SevenStar77777`, `yunssahn`, and `prisolyc`.
* **OpenBSD & Linux `mt76`** (`mwx(4)`) and **[Acidanthera](https://github.com/acidanthera)** (`MacKernelSDK`, `OpenCore`).

See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md) for full details.
