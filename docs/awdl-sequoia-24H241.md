# MT7921 AWDL port — Sequoia 15.8.3 (24H241), Intel

Status: the AWDL ioctl ABI now matches Tahoe (the four records that the
macOS15 headers had over-differentiated use the same on-wire layout on
24H241), the companion/InfraInterface declarations are complete, and
`mtkAwdlTahoeAbiMatches()` is remapped to the 24H241 `IO80211AWDLProtocol`
vtable slots. Sequoia bring-up is explicit opt-in: the guard also requires
`-mtkawdl=1`, so a default boot never publishes an untested `awdl0`. The
non-Tahoe `createVirtualInterface` rejection guard (Issue #45) is intact for
the default `MTK_WIFI_ONLY` build. What remains is hardware validation — the
opt-in factory now compiles and links but has not been observed creating a
working `awdl0`.

## Observations

* `nm -arch x86_64 -m` on the system `awdl_d2d` bundle: `_WiFiAWDLD2DPluginInterface` is a data export. The two Objective-C class imports are `AWDLServiceDiscoveryConfiguration` and `WiFiP2PDNSServiceDiscoveryManager`, from WiFiPeerToPeer. Selectors include `startServiceDiscoveryWithConfiguration:` and `stopServiceDiscoveryWithConfiguration:`. This establishes the plugin's service-discovery dependencies, not the whole runtime chain.
* `otool -arch x86_64 -L /usr/libexec/sharingd` shows Sharing and Apple80211. `dyld_info -exports` on the in-cache images shows Sharing's `SFAirDropClient` discovery APIs; Apple80211 re-exports `Apple80211Get`, `Apple80211Set` and `Apple80211GetVirtualIfListCopy` from IO80211. No modification of these components was made.
* At inspection time `ioreg` showed AirportItlwm / AirportItlwmSkywalkInterface and en2. `ifconfig -l` had no awdl0. This is a snapshot, not a trace of an attempted transfer.
* Loaded IO80211Family UUID: `88C53C3E-FE15-3741-8380-F63C756EA1AA` (`kmutil showloaded`, same as `otool -l` on the kc-skywalk IO80211Family.bin). Unslid addresses below apply only to this image/collection.
* MetaClass constructors at `ffffff80022a5ace` and `ffffff80021367f6` register IO80211VirtualInterface under IO80211SkywalkInterface, and IO80211AWDLProtocol under IO80211VirtualInterface, each with size 0x120. Native virtual-interface init at `ffffff80022a60ac` calls the Skywalk superclass init and stores newly allocated private state at object offset 0x118. Do not allocate the legacy IOService-based wrapper.
* BootKC vtable symbols: IO80211AWDLProtocol `ffffff80023c5b60`, AppleBCMWLANProximityInterface `ffffff80017825d0`. Compare entries starting at each symbol + 16 (address point). Protocol-specific pure virtual entries at offsets 0xfa0 through 0x1190 map to named concrete methods in the proximity table. For example: getSSID +0xfa0, getAWDL_SYNC_ENABLED +0xfc8, setAWDL_SYNC_ENABLED +0x1090, setAWDL_RTG_PEER_STATS_CONFIG +0x1190. The get-sync wrapper at `ffffff80021f8ffc` checks the AWDL protocol metaclass. A BSD interface named awdl0 alone cannot satisfy this path.

## Reproduce compile-only checks

From the repository root, run `bash tests/awdl/check-sequoia-protocol-abi.sh` and `python3 tests/awdl/test-sequoia-awdl-guard.py`. The first compiles a separate x86_64 kernel translation unit using Xcode and MacKernelSDK; size assertions and generated call displacements check the declarations without loading or linking a kernel extension. It does not check ioctl payload sizes, queue ownership, firmware behavior, or data transfer. The second checks that production rejection guards remain intact.

## 24H241 Broadcom registration trace (offline)

Evidence: local BootKernelExtensions.kc x86_64 text disassembled at unslid addresses with Xcode llvm-objdump, resolved with kc-skywalk symbols and matching Skywalk pseudocode. These are static callsites, not observations of a running Broadcom adapter.

* `setVIRTUAL_IF_CREATE` calls `createProxInterface` at `ffffff8001608cb5`. Do not start at the similarly named Broadcom `createVirtualInterface(ether_addr*, uint)`; that short wrapper dispatches to the IO80211Controller implementation. `createProxInterface` takes the request MAC at +4 and the literal `awdl` to `withOptions` at `ffffff80015ee08d`.
* `withOptions` (`ffffff80016a5f42`) allocates a **0x130-byte concrete Broadcom subclass**, calls the AWDLProtocol constructor with the subclass metaclass, and dispatches the typed `init(core, mac, 6, name)` at vptr+0x11a0. Typed init first calls the concrete no-argument init, then the inherited typed virtual-interface init. On init failure the factory releases the object and returns null. Do not confuse concrete object size, abstract base size (0x120), and registration descriptor size.
* After `attach(core)` the factory initializes a zeroed **0x130-byte descriptor, version 1**, then explicitly invokes `start(core, &info)` at `ffffff80015ee1cd`. The IOService overload (`ffffff80016b9634`) instead passes null. This is not an equivalent registration path: `copyRegistrationInfo` rejects null. `createProxInterface` does not propagate the bool from the typed start on this path (`15ee1cd` -> `15ee208`, returns r14d). A successful ioctl is not proof of publication.
* Descriptor overrides (`ffffff80015ee0ec..15ee1b4`, plus `16b99eb..16b99f5`): +0x0c=3; +0x14=2; +0x24/+0x28=0x80; +0x30=`"awdl"` pointer; +0x38=0; +0x3c=u16 0x40; +0x40=4 or 6 (`IOPMResetPowerStateOnWake` property check); +0x48/+0x4c=0x594 (1428); +0x108..10d=MAC. **Not** the 1484 in the repo's Tahoe path. `copyRegistrationInfo` at `ffffff8002989fe4` independently consumes six MAC bytes at +0x108. The native caller extracts MAC bytes from RAX after vptr+0xcf0 (`getSelfMacAddr`); the macOS15 header's pointer return declaration cannot be used to dereference this result. Exact C++ return type is not established here.
* Typed start calls the parent start, then the bus's virtual `registerSkywalkInterface` with output locations for queues/pools. Native init initializes four TX submission queues' AC indexes (0..3) and count=4 at `ffffff80016a97e2`. `start` builds `[TX submission x N, TX completion, RX completion]` from private +0x408, +0x3f0 and +0x3f8 (confirmed with `getTxSubQueue`, `getTxCompQueue`, `getRxCompQueue`). At `ffffff80016b9a29` it calls the **queue-array overload** with count=N+2, pools from +0x430/+0x438 and options=0. Private +0x428 is handled separately on the workloop and is not appended to this array. The PCIe bus success path (`ffffff80014d9e6d..14d9e88`) fills both pool outputs from the same bus-private pointer, not two newly allocated private pools.
* Register success: `registerService(2)` then `setRunningState(false)` (`ffffff80016b9b11..16b9b24`). Register error: typed start removes previously added queue event sources; this is distinct from normal stop. Normal stop checks workloop context, can redispatch with `runActionBlock`, and disables/removes/releases queue resources before parent stop. Skywalk's Ethernet wrapper itself calls deregister on **copyRegistrationInfo failure**; after a successful copy it returns the result of network registration. The latter builds a queue set and logical link; do not infer that every failure stage has the same cleanup contract.

These observations describe Broadcom, not a proof that Skywalk requires exactly six queues or shared pools for all drivers. Remaining: determine which MTK-owned objects have references after partial network registration and how the MTK queue/service-class layout fits the Skywalk queue-set validation. Do not copy Broadcom private ivar offsets into the MTK class.

## MTK queue adapter (offline)

`MtkAwdlInterface.cpp` builds TX submission/completion then RX submission/completion. The four queue classes' `performCommand(0x10000)` handlers in `kc-skywalk/decompiled_IOSkywalkFamily.c.txt` (21595, 27716, 22594, 23583) report types 1, 2, 3, 4 respectively. One TX submission cannot cover four WMM service classes; the queue-array overload at 17927 uses flags 3 in that case. This is a candidate layout, not an observed registration. Distinct pools are supported; the network interface retains its references separately from the driver's. The queue-array overload releases its temporary queue set/logical link; that does not imply the copied Ethernet descriptor was discarded after downstream failure.

At 25316 the Ethernet registration wrapper propagates the full network status; zero means success. The macOS15 declaration now uses `IOReturn`, distinct from the boolean descriptor initializer at 25220. `MtkSequoiaAwdlRegistration.hpp` applies the AWDL overrides **after** native initialization and propagates that status unchanged. It borrows caller-owned queues/pools and deliberately does not decide whether to deregister on error. The host descriptor test exercises pre-registration rejection and downstream status propagation, not kernel resource teardown. The ABI test instantiates the same helper with the kernel declarations.

## Next bring-up gate

Both `AIRPORT_OS=sequoia AWDL=1` and `AIRPORT_OS=tahoe AWDL=1` build clean.
The Sequoia guard is remapped to the 24H241 vtable (destructor 0, wakeFlags
299, setCCA 380, statsDump 420, updateInterfaceDataStats 453, RESERVED15 499,
pure 500/562, null sentinel 563) and every referenced symbol is exported by
24H241, so the kext still loads. `initializeNetwork()` drives the native
1428-byte MTU registration through `MtkSequoiaAwdl::registerQueues()`.

To exercise it, build with `AWDL=1`, install the Sequoia kext, and add
`-mtkawdl=1` to the boot args (a bare `-mtkawdl` leaves the flag at zero, the
same convention as `-mtknoawdl`). Confirm `MtkAwdlStage` reaches
`registered`/`link-requested`, an `awdl0` appears, and infrastructure Wi-Fi
stays up. Then validate peer discovery, link-local IPv6 over AWDL, and a real
Finder transfer in both directions with matching hashes. Do not report success
from name publication or a stubbed ioctl alone; if the guard returns false the
build is safe but AWDL stays off.

## AirDrop throughput on MT7921 (15.8.3, 2026-12-18)

Measured end-to-end with a real Finder AirDrop transfer of an Ubuntu image
(1.49 GB) to an Apple peer, after the Sequoia HAL AWDL engine and the
`IO80211Buffer` direct-call ABI fix landed.

* Transfer window (from `sharingd` `SDAirDropReceiveService.transfers UPDATE`
  events): **12:51:08 -> 13:01:46**, 638 s.
* Average: **~2.4-2.5 MB/s (19-20 Mbps)**.
* Driver counters: `MtkAwdlOffchanStats` `localDataRx=1103971` packets,
  `dataAck=116827`, `dataFail=4451` (~3.8 %), `enters=1876`,
  `sweep=291`, `peerVis=1585`, `dwellMs=60 homeMs=250`.
* 1.10 M AWDL data frames x ~1480 B ~= 1.6 GB, consistent with the 1.49 GB
  file, so the BSD `awdl0` byte counters (which stay at 0 for Skywalk
  traffic) are not a usable speed source; the driver packet counters are.
* `en2` and `awdl0` BSD counters show the file payload does not traverse the
  BSD path; do not size AirDrop from `netstat -I awdl0`.

### Where the time goes

`MtkAwdlOffchanStats` reports the off-channel configuration
`dwellMs=60 homeMs=250` (19 % away airtime) and `PeerBaAmsdu=No`,
`PeerBaWinSize=0`. `MwxOffchannel::plan()` already switches to
`270 ms / 100 ms` (73 %) when the away-data boost is active; the measured
19-20 Mbps matches the un-boosted 60/250 cadence, so on this run the boost
was not latched for receive traffic. The link itself is 80 MHz
(`awayBw=80`), so the schedule, not the PHY rate, is the limiter.

### Tuning knobs

* `amtk_awdl_offchan_dwell_ms` / `amtk_awdl_offchan_home_ms` override the
  dwell/home pair (`dwellTuned`/`homeTuned`).
* `amtk_awdl_offchan_2g`, `amtk_awdl_offchan_normal_switch` control the
  2.4 GHz fallback and normal channel switch.
* For "both Wi-Fi and AirDrop" the target is Broadcom-like behaviour: keep
  the same-channel (infra) path fast when the infra channel is in the AWDL
  sequence, and only pay the off-channel duty cycle when a social-channel
  visit is required. The HAL now latches the away-data boost from any recent
  away RX/TX (not only an accepted social channel) so a receive transfer
  gets the 270/100 cadence.
