# Experimental LLW companion for AWDL

The optional `llw0` interface shares the AWDL radio and MAC address. Wireless iPhone microphone recording in QuickTime has been verified on an MT7922 running macOS Tahoe 26.7.3 (25G342, x86_64). Video capture and Sidecar remain unverified. During wireless video testing, AVConference failed to initialize the video negotiator with error 32033. A separate USB test also produced a black preview.

## Build and enable

```sh
AWDL=1 AIRPORT_OS=tahoe bash build-macos.sh Release AirportMtkWlan
bash tests/run-all.sh
```

Keep a bootable copy of the previous EFI. Install the resulting `AirportMtkWlan.kext` in the test EFI, keep AWDL enabled, add `-mtkllw` to the boot arguments and reboot. Remove the argument and reboot to disable the companion.

The peer control path requires an MT7922, build 25G342, the companion worker and the announcement timer. A separate boot argument, `-mtknoumi`, disables both logical peer caching and unicast MI handling while retaining the companion. The default transmit format is RFC 1042. The optional `amtk_llw_mixed=1` setting enables an alternate framing experiment for periodic probes.

## Data path

- The AWDL workloop serializes the shared queue. LLW can occupy up to 32 slots. A session ownership change can invalidate queued LLW traffic. When ordinary AWDL traffic is waiting, an LLW frame at the head of the queue expires after 100 ms.
- Eligible LLW UDP packets use the voice queue and TID 7 with separate sequence numbers and Block Ack state. Other packets use non-QoS framing. LLW completions do not train the bulk AWDL rate controller.
- Ordinary AWDL traffic takes precedence on receive. For Apple-encapsulated UDP replies with an IPv6 address starting with `fd`, the driver can match one of 16 recent LLW flows for up to 30 seconds. A probe reply may change its source port only when the MAC addresses, IPv6 endpoints and local port identify a unique flow.
- Changing or disabling a binding retires the old peer's flow matches. IO80211 controls service registrations separately. The LLW parameter callback tracks the binding without programming firmware parameters.

## Peer control

The logical cache holds 32 peers and up to 64 pending operations. Adding a peer leaves the hardware WCID selection unchanged. Operations 0 and 6 report an add or refresh, and operation 2 reports removal through event `0x33`. The workloop commits each change before notifying IO80211 so callbacks can safely submit another operation. Requests retain FIFO order per MAC. A deferred deletion leaves other peers eligible.

A queued or submitted unicast master indication (MI) holds a reference to its peer. For the bound peer, deletion also checks the manager's Ensemble UMI status during the interval before IO80211 submits the MI. This read uses a private, build-specific layout at offset `0x102ac` where 1 means WAIT. The status is shared across the manager and cannot distinguish concurrent services by itself. Verify the layout before extending support to other builds.

The driver validates the manager-owned template and TLV boundaries, then copies the payload under the controller gate. Event `0x45` identifies requests by MAC, so each destination can have one request pending. Up to four destinations may queue requests. A single firmware completion token limits submissions to one at a time. Transmission requires the same 5 GHz home channel and a compatible session owner. Only a matching successful TX-free completion reports success. The failure deadline is 1.5 seconds. Disabling AWDL sync or tearing down the interface cancels pending operations and clears cached state.

## Verification

```sh
ioreg -r -c MtkAWDLInterface -l -w0 | grep -E '"Mtk(LLW(Build|Audio|Setup|Rejects|Skips|Ba7|Negotiation)|Awdl(PeerControlEnabled|PeerCache|UnicastMI))" ='
netstat -ibn | grep -E '^(llw0|awdl0) .*<Link'
```

1. In QuickTime, start an audio-only recording with the iPhone microphone. Compare the counters before and during recording, then check playback. Repeat after reconnecting and after switching the iPhone between Macs.
2. Check that pending peer and MI operations drain. Cached peers can outlive a media session. `lastRegActive` describes only the most recent registration callback. `fwOK` counts firmware completions, while `delivered` counts packets passed to Skywalk.
3. For regression checks, compare bidirectional AirDrop transfers with LLW enabled and disabled. Verify file hashes and check Universal Control separately. Universal Control can work without increasing the LLW counters.

## Known issue with RDLink address resolution after a service update

On an earlier build, the same iPhone changed the SRV target and port of an existing RDLink instance. Eleven address lookups for the new target returned no observed AAAA result. Audio-only attempts timed out before RemoteCamera registration. When the old datapath ended, mDNSResponder logged an AAAA goodbye for the original target. A new instance subsequently resolved and audio resumed.

The cause remains open. Correlate the datapath events in wifip2pd with the SRV target in rapportd, the matching interface and name hash in mDNSResponder, and the stream state in ContinuityCaptureAgent. The old goodbye alone cannot establish whether the new record was published.

## References

- AirportItlwm [companion registration](https://github.com/minhnhan-tran/AirportItlwm/blob/bd8061d/AirportItlwm/AirportItlwmAWDLInterface.cpp) and [asynchronous peer completions](https://github.com/minhnhan-tran/AirportItlwm/blob/8ed69285c02692e20787c7014dc6013f1b682237/AirportItlwm/AirportItlwmAWDLInterface.cpp#L3332-L3366)
- WTLWireless [peer cache operations](https://github.com/watchthelight-labs/WTLWireless/blob/9558b3be4b588e388e472cdc496c23ced25e6f06/src/native/WTLWirelessAwdlIf.cpp#L1466-L1494), [unicast requests](https://github.com/watchthelight-labs/WTLWireless/blob/9558b3be4b588e388e472cdc496c23ced25e6f06/src/native/WTLWirelessAwdlIf.cpp#L1065-L1096) and [framing](https://github.com/watchthelight-labs/WTLWireless/blob/9558b3be4b588e388e472cdc496c23ced25e6f06/src/core/MtkNet.cpp#L2763-L2785)
