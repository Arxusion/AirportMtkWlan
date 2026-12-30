# WPA3-Personal on MediaTek Wi-Fi clients

This document covers infrastructure mode on the MT7921 and MT7922 families. The protocol tests use software peers. A development build on an MT7922 running macOS Tahoe also joined a 5 GHz network with SAE Group 19, H2E, GCMP-256 unicast, CCMP-128 group traffic, BIP-CMAC-128 and PMF. Other hardware and cipher combinations still need testing.

## Choosing an authentication method

- SAE and FT-SAE use RSN AKM selectors 8 and 9. The client starts with Group 19 (P-256) and tries Groups 20 (P-384) and 21 (P-521) after an explicit group rejection.
- The driver supports Hunting and Pecking (40 iterations) and Hash-to-Element (H2E). It prefers H2E when the AP advertises it. An H2E-only membership selector or a configured password identifier requires H2E.
- The SAE exchange handles anti-clogging tokens, rejected groups, password identifiers and SAE-PK. SAE-PK verifies the AP's key, password fingerprint, modifier and signature. The signing curve may differ from the SAE group.
- On a transition network, the driver prefers SAE when macOS supplies a usable password and both endpoints support protected management frames (PMF). With only a WPA2 PMK, it can use PSK only when the network and the saved policy allow it. An explicit SAE request or an SAE exchange already in progress cannot fall back to PSK.

## Ciphers, key installation and roaming

| Area | Behavior |
| --- | --- |
| Data | The driver negotiates CCMP-128, CCMP-256, GCMP-128 and GCMP-256 separately for pairwise and group traffic. It installs data keys through the MCU and retains a software receive fallback. SAE excludes WEP and TKIP. |
| PMF (802.11w) | SAE requires PMF. A WPA3-only profile sets MFPC and MFPR in the association request. A transition profile sets MFPC and clears MFPR. WPA2 follows the AP's PMF requirements. |
| Robust management frames | Unicast frames use the pairwise key. Group frames use IGTK and BIP-CMAC or BIP-GMAC with 128- or 256-bit keys. The driver validates the management MIC element and replay counters, responds to SA Query requests and limits its own retries. |
| Four-way handshake | SAE uses the AKM-defined descriptor version (0) and AES-CMAC. The driver checks the key data, RSNE and RSNXE and tracks replay state across key updates. A PMF association must have PTK, GTK and IGTK ready before the controlled port opens. Late installation results from a previous association or key slot are ignored. |
| FT-SAE (802.11r) | The client supports initial association and over-the-air transitions. It checks the SSID, station address, mobility domain, target BSSID, negotiated suites and reassociation MIC before installing the target AP's keys. An FT authentication rejection or retry timeout can restart full SAE under the same AKM. |
| Transition Disable | An authenticated, encrypted message 3 can require WPA3-Personal for subsequent joins to that SSID. Recording an SAE-PK-only requirement also requires a completed SAE-PK exchange. Later indications can only tighten the policy. |

The cipher suffix is the data or management key size in bits. The SAE group selects the authentication curve. For the SAE and FT-SAE modes implemented here, the PMK is 32 bytes, the KCK and KEK are 16 bytes each, and the data key is 16 or 32 bytes.

This implementation excludes FT over DS, RIC, FT-PSK, FT-EAP, WPA3-Enterprise 192-bit, SAE Extended Key (AKMs 24 and 25), Beacon Protection, 6 GHz and MLO. The tests do not establish Wi-Fi Alliance certification.

## macOS integration

No extra boot argument is required. Setting `amtk_pmf=0` disables both PMF and SAE.

Tahoe uses a 21-byte capability vector. Offsets start at `capabilities[0]`, after the version field. When PMF is available, the driver preserves existing bits and sets byte 6 mask `0x01`, byte 9 mask `0x08` and byte 9 mask `0x10`. Tahoe uses the last flag when filtering both GCMP and some enterprise suites. The join path separately checks the actual RSNE and AKM. Sequoia retains its 19-byte layout and needs separate hardware verification.

WCL passes a 1–64 byte password as `keyCipher=10`. A 32-byte value of type 6 or 7 is a PMK. Legacy Apple80211 requests have a 32-byte key field. SimpleMtkWlan uses ClientKit's length fields and keeps the SAE password in its in-memory network profile for auto-join. Disconnect clears active credentials. Replacing or deleting a saved profile clears its stored credentials.

To disconnect and remove a saved profile by exact SSID, pass an `ioctl_nw_id` to `IOCTL_MASK | IOCTL_80211_DISASSOCIATE_NWID`. Set `version` to `IOCTL_VERSION` and `len` to the number of bytes in `nwid` (1–32). Zero bytes count toward the length. The legacy `IOCTL_80211_DISASSOCIATE` still accepts zero-padded or full-width text names. Ambiguous names return `kIOReturnBadArgument` before disconnecting. An empty legacy name only disconnects and never deletes a profile.

WCL accepts two optional controller dictionaries. Each key is the lowercase hexadecimal encoding of the raw SSID bytes, e.g. `4c6162` for `Lab`.

| Property | Value |
| --- | --- |
| `SAEPasswordIdentifiers` | Password identifier string, 1–254 bytes |
| `SAETransitionDisable` | Integer 1 requires SAE. Values 2 and 3 require SAE-PK. |

Keep passwords out of these dictionaries. The driver stores up to 64 learned policies in memory. A full table rejects a new policy without evicting an existing one. Learned policies do not persist across reloads or reboots. Use the static dictionary for a persistent requirement.

## Reproducing the tests

Run the regression suite from the repository root. The individual commands below run selected tests in isolation.

```sh
bash tests/run-all.sh
python3 tests/sae/test-sae.py
python3 tests/sae/test-ft.py
python3 tests/sae/test-ciphers.py
python3 tests/sae/test-mwx-security.py
python3 tests/sae/test-wcl-rsn-done.py
python3 tests/association/wcl-candidates-test.py
```

The optional interoperability test builds a local peer from [hostapd 2.11](https://w1.fi/releases/hostapd-2.11.tar.gz) with Clang and OpenSSL 3. Set [HWSIM_SAE_PK](https://github.com/freebsd/freebsd-src/blob/f8262d7d8ac3000d0865826129738cd58a8fe1ab/tests/hwsim/test_sae_pk.py) to include the published SAE-PK examples. The test exchanges messages locally without using a wireless interface or reading saved networks.

```sh
HOSTAP_SRC=/path/to/hostapd-2.11 \
HWSIM_SAE_PK=/path/to/tests/hwsim/test_sae_pk.py \
OPENSSL_PREFIX="$(brew --prefix openssl@3)" \
bash tests/sae/run-hostap.sh
```

| Test | Coverage |
| --- | --- |
| SAE | IEEE 802.11-2020 Annex J.10 and 21 peer exchanges covering all three groups, H&P, H2E, identifiers, tokens, group rejection and 12 SAE-PK combinations |
| End-to-end exchanges | Four pairwise ciphers × four group ciphers × four BIP suites × FT on/off × H2E advertised/absent × WPA3-only/transition mode yields 512 cases. Twelve additional cases exercise SAE-PK. Each case runs a join, a four-way handshake and a group rekey. Of these, 262 continue to a second AP using FT-SAE. |
| Failure handling | Dropped Commit, Confirm and FT authentication requests, truncated frames, replay, duplicate KDEs, invalid MICs, missing or invalid IGTK, inconsistent RSNXE, stale key installation results, allocation failures and repeated cleanup |
| Byte-level references | `cipher-reference.py.inc` uses Python cryptography to produce digests for 160 frame samples. `ft-reference.py.inc` generates FT and EAPOL fixtures independently. Regenerate in a scratch copy because the scripts replace local fixture files. |

The harness uses the driver protocol code with substitutes for mbufs, transmit queues, timers and firmware callbacks. Hardware testing is still needed for descriptor metadata, radio timing, roaming decisions and the credentials actually supplied by macOS.

## Checking a device

1. Confirm the loaded kext UUID. Start with WPA3-only, CCMP-128, BIP-CMAC-128 and required PMF. Verify DHCP, DNS and HTTPS over the Wi-Fi interface even if Ethernet is the default route.
2. Keep the AP fixed while testing H&P, H2E-only, transition mode and WPA2-only. Check the selected AKM, reconnects, incorrect-password recovery and sleep/wake on both bands.
3. Vary one cipher at a time. Compare station and AP status. Check broadcast ARP, DHCP and a GTK/IGTK update. If firmware strips the IV, inspect `PMF RX` for `group1` and `pn_valid`.
4. Exercise SA Query and protected disconnects, including unicast and group management frames. Check FT roaming between two APs in one mobility domain and full authentication when the domain changes.
5. Use a separate test network to verify SAE-PK, password identifiers and Transition Disable. Recheck WPA2, 802.1X and AWDL.

The `WPA3 selected` log uses suite selector values. Data values 4, 8, 9 and 10 indicate CCMP-128, GCMP-128, GCMP-256 and CCMP-256. Management values 6, 11, 12 and 13 indicate BIP-CMAC-128, BIP-GMAC-128, BIP-GMAC-256 and BIP-CMAC-256.

On a full SAE join, look for `SAE Confirm verified`, `4way msg3: sent msg 4/4`, `key add complete port valid` and working traffic. A successful FT transition can reuse mobility-domain keys. The first beacon can precede the handshake. On Tahoe, expect one initial `reportWCLKeysIfReady` per encrypted association and then `IO80211RSNDone=Yes`. Check that a failed handshake or disconnect leaves the property at `No`.

For an IGTK rejection, `4way msg3`, `group msg1` or `FT reassoc` identifies the stage. The expected KDE length is 28 bytes for a 128-bit management key or 44 bytes for a 256-bit key. The diagnostic reports the negotiated management cipher and key ID without key material. A short element may report `kid=0` when the ID cannot be read safely.

See [WCL association tests](../tests/association/README.md) for the event layout and [CREDITS.md](../CREDITS.md) for third-party code and licenses. Protocol references include IEEE 802.11-2020, the [Wi-Fi Alliance WPA3 Specification v3.4](https://device.report/m/e25f59d0ecfe79a756e2baf504b39205b01de76ee96b32154a6700cbd6998047.pdf) sections 2, 4, 6 and 8, and the [hostap SAE implementation](https://android.googlesource.com/platform/external/wpa_supplicant_8/+/master/src/common/sae.c).
