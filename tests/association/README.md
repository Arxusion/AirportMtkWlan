# Associated firmware context tests

Run from the repository root with Python 3 and clang++ (Apple Command Line Tools):

```sh
python3 tests/association/peer-test.py
python3 tests/association/bss-context-test.py
python3 tests/association/wcl-candidates-test.py
```

The tests extract the actual constructors and wire structures from the driver. Kernel allocation and MCU transport are mocked. ASan and UBSan check the host harness; this does not simulate the device or validate firmware behavior. Generated sources, executables and result files stay in this directory and are ignored by Git.

The WCL test uses a temporary directory. It exercises ordered BSSID selection across bands, one-shot channel hints, security filtering, authentication timeouts, association rejection and the final WCL notification. Candidates share one connection profile and one join deadline. A successful association pins the selected BSSID. Legacy requests with no BSSID retain normal scan selection.

## WCL association completion

The test captures the bytes passed to `postMessage` for both Airport targets. Its expected byte array is independent of the driver declaration. The reference is the x86_64 Tahoe `IO80211Family` receiver and the matching `AppleBCMWLANJoinAdapter` sender. The original Sequoia import also used this event size. Compiling a target does not validate its running kernel.

| Offset | Field in driver event 211 |
| --- | --- |
| 0, 2 | Two 16-bit fields for IEEE status and WCL extended result |
| 4 | One-byte flag indicating an available authentication result |
| 5–10 | BSSID of the attempted peer |
| 11 | Zero alignment byte |
| 12, 16 | Authentication driver status and reason, two signed 32-bit fields |
| 20, 24 | Association driver status and reason, two signed 32-bit fields |

`WCLJoinManager::authAssocCompleteEventHandler` accepts a 28-byte `apple80211_assoc_event`. `WCLJoinRequest::updateAuthAssocStatus` matches the BSSID and consumes the optional authentication pair and the association pair. `WCLJoinManager::sendWCLJoinDone` later constructs a separate 16-byte message for `WCLNetManager::joinDone`. Keep those two contracts separate.

On hardware, check for the absence of the `authAssocCompleteEventHandler` length warning and inspect the candidate results in `populateJoinStatus`. A successful `ConnectComplete` alone can hide a dropped association event. For an encrypted network, also check the key completion event, `IO80211RSNDone` and traffic over the Wi-Fi interface.
