# Associated firmware context tests

Run from the repository root with Python 3 and clang++ (Apple Command Line Tools):

```sh
python3 tests/association/peer-test.py
python3 tests/association/bss-context-test.py
python3 tests/association/wcl-candidates-test.py
```

The tests extract the actual constructors and wire structures from the driver. Kernel allocation and MCU transport are mocked. ASan and UBSan check the host harness; this does not simulate the device or validate firmware behavior. Generated sources, executables and result files stay in this directory and are ignored by Git.

The WCL test uses a temporary directory. It exercises ordered BSSID selection across bands, one-shot channel hints, security filtering, authentication timeouts, association rejection and the final WCL notification. Candidates share one connection profile and one join deadline. A successful association pins the selected BSSID. Legacy requests with no BSSID retain normal scan selection.

The retry cases run the watchdog before the HAL retry switch on each tick. A successful simulated enqueue rearms the management timer. If the first AP stays silent, the second must receive an authentication and an association request. If both stay silent, WCL must get one failure for the last candidate. The tests also cover a full queue, a late refusal, comeback waits, single-AP joins and the FT authentication fallback.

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

## Warm restart with PMF

Run `python3 tests/sae/test-ft.py` for association response parsing, candidate selection, cancellation and early M1 delivery. The optional [hostapd test](../../docs/wpa3-sae.md) runs each exchange in both delivery orders. The AP and station communicate in memory. Run `python3 tests/lifecycle/test-timeout.py` and `python3 tests/lifecycle/test-wifi-shutdown.py` for timer failures and the bounded departure path.

For a hardware check, use a PMF network and keep the station address and BSSID stable across two warm restarts. Record the AP log before each restart and verify the loaded driver after boot.

1. Look for an AP-side departure before the next authentication. The driver can observe TX resource release, but only the AP or a capture can confirm receipt.
2. If the AP returns status 30 with a valid Association Comeback Time, compare the advertised TU value with the scheduled delay. The driver allows one extra TU for peers that require the full interval to expire, then rounds up to milliseconds. Expect one retry on the same candidate without another SAE exchange. Missing, malformed or excessive intervals and a second refusal follow normal failure handling.
3. Compare the `join RX` events for EAPOL and the association response. Use the 32-bit MAC timestamps only when both events report `group2=1`, accounting for wraparound. An early M1 should be deferred until RUN and then produce M2 without waiting for a retransmission. An in-order M1 should take the usual path.
4. Verify one successful WCL association result, key installation, `IO80211RSNDone` and Wi-Fi-bound DNS and HTTPS. Check that a cancelled attempt cannot resume when the same BSSID is selected again.
