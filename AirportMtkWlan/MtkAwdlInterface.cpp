#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
// The ABI and Skywalk registration sequence are adapted from
// ForbiddenItlwm (GPL-2.0), commit dc0f0bfe52b3318017e02c0b8ea7a84a40d7a61d.
#include "AirportItlwmV2.hpp"
#include "MtkAwdlInterface.hpp"
#include "MtkLLWInterface.hpp"
#include "MtkSequoiaAwdlRegistration.hpp"
#include <Airport/AWDLCompat.h>
#include <HAL/MtkAwdlActionFrame.hpp>
#include <HAL/Awdl/AWDLVisitPlan.hpp>
#include <HAL/MtkAwdlDiagnostics.hpp>
#include <libkern/sysctl.h>

OSDefineMetaClassAndStructors(MtkAWDLInterface, IO80211AWDLProtocol)

extern "C" {
OSObject *nativePeerManager(IO80211SkywalkInterface *) __asm__("__ZN23IO80211SkywalkInterface14getPeerManagerEv");
void nativeSetLastUnicastTxLinkActivity(OSObject *, uint64_t) __asm__("__ZN18IO80211PeerManager28setLastUnicastTxLinkActivityEy");
void nativeSetLastUnicastRxLinkActivity(OSObject *, uint64_t) __asm__("__ZN18IO80211PeerManager28setLastUnicastRxLinkActivityEy");
OSObject *nativeFindAwdlPeer(OSObject *, uint8_t *) __asm__("__ZN22IO80211AWDLPeerManager12findAWDLPeerEPh");
const uint8_t *nativeGetPeerMac(OSObject *) __asm__("__ZN11IO80211Peer13getMacAddressEv");
const char *nativeGetPeerHostname(OSObject *) __asm__("__ZN15IO80211AWDLPeer11getHostnameEv");
extern const uintptr_t nativeAwdlVtable[] __asm__("__ZTV19IO80211AWDLProtocol");
void nativeAwdlDestructor() __asm__("__ZN19IO80211AWDLProtocolD1Ev");
void nativeWakeFlags() __asm__("__ZN25IOSkywalkNetworkInterface21getSupportedWakeFlagsEPj");
void nativeInterfaceCCA() __asm__("__ZN23IO80211SkywalkInterface15setInterfaceCCAE18apple80211_channeli");
void nativeStatsDump() __asm__("__ZN23IO80211SkywalkInterface9statsDumpEv");
IOReturn nativeUpdateInterfaceDataStats(IO80211SkywalkInterface *, void *) __asm__("__ZN23IO80211SkywalkInterface24updateInterfaceDataStatsEP36apple80211_data_path_interface_stats");
void nativeSyncDPSStats() __asm__("__ZN23IO80211SkywalkInterface12syncDPSStatsEP26apple82011_postMessage_dps");
void nativeVirtualReserved15() __asm__("__ZN23IO80211VirtualInterface34_RESERVEDIO80211VirtualInterface15Ev");
void nativePureVirtual() __asm__("___cxa_pure_virtual");
}

bool mtkAwdlTahoeAbiMatches()
{
    int no_awdl = 0;
    if (PE_parse_boot_argn("-mtknoawdl", &no_awdl, sizeof(no_awdl)))
        return false;
    // Verify IO80211AWDLProtocol vtable slots against live kernel symbols. The
    // comparison is slide-invariant: both the table entries and the symbol
    // addresses come from the running kernel, so a wrong index simply fails
    // the check (AWDL stays disabled) instead of dereferencing garbage.
    char build[32] = {};
    size_t length = sizeof(build) - 1;
    (void)sysctlbyname("kern.osversion", build, &length, nullptr, 0);

    const auto *slots = nativeAwdlVtable + 2;
    const uintptr_t pure = reinterpret_cast<uintptr_t>(&nativePureVirtual);
#if __IO80211_TARGET == __MAC_26_0
    return slots[0] == reinterpret_cast<uintptr_t>(&nativeAwdlDestructor) &&
        slots[300] == reinterpret_cast<uintptr_t>(&nativeWakeFlags) &&
        slots[380] == reinterpret_cast<uintptr_t>(&nativeInterfaceCCA) &&
        slots[420] == reinterpret_cast<uintptr_t>(&nativeStatsDump) &&
        slots[453] == reinterpret_cast<uintptr_t>(&nativeUpdateInterfaceDataStats) &&
        slots[460] == reinterpret_cast<uintptr_t>(&nativeSyncDPSStats) &&
        slots[504] == reinterpret_cast<uintptr_t>(&nativeVirtualReserved15) &&
        slots[505] == pure && slots[567] == pure && !slots[568];
#else
    // 24H241 (Sequoia) IO80211AWDLProtocol vtable. Its tail differs from 25G,
    // so the slot indices are remapped here. Sequoia is explicitly opt-in: the
    // ABI must match AND the user must pass -mtkawdl, so a default boot never
    // publishes an untested awdl0.
    int allow_awdl = 0;
    if (!PE_parse_boot_argn("-mtkawdl", &allow_awdl, sizeof(allow_awdl)) || !allow_awdl)
        return false;
    return slots[0] == reinterpret_cast<uintptr_t>(&nativeAwdlDestructor) &&
        slots[299] == reinterpret_cast<uintptr_t>(&nativeWakeFlags) &&
        slots[380] == reinterpret_cast<uintptr_t>(&nativeInterfaceCCA) &&
        slots[420] == reinterpret_cast<uintptr_t>(&nativeStatsDump) &&
        slots[453] == reinterpret_cast<uintptr_t>(&nativeUpdateInterfaceDataStats) &&
        slots[499] == reinterpret_cast<uintptr_t>(&nativeVirtualReserved15) &&
        slots[500] == pure && slots[562] == pure && !slots[563];
#endif
}

IOReturn MtkAWDLInterface::record(const char *operation, IOReturn result)
{
    // Report the last return code per callback. Keep payloads private.
    char key[112];
    snprintf(key, sizeof(key), "MtkAwdlConfig.%s", operation);
    const auto code = static_cast<UInt32>(result);
    auto *previous = copyProperty(key);
    auto *number = OSDynamicCast(OSNumber, previous);
    const bool changed = !number || number->unsigned32BitValue() != code;
    OSSafeReleaseNULL(previous);
    if (changed) {
        setProperty(key, code, 32);
        const unsigned event = __atomic_add_fetch(&configurationChanges, 1, __ATOMIC_RELAXED);
        if (event <= 48) {
            char eventKey[40];
            char detail[152];
            snprintf(eventKey, sizeof(eventKey), "MtkAwdlCallback%02u", event);
            snprintf(detail, sizeof(detail), "%llu us %s result=0x%x",
                     static_cast<unsigned long long>(clockUS()), operation, code);
            setProperty(eventKey, detail);
        }
        IOLog("MTK AWDL: configuration callback #%u %s result=0x%x\n", event, operation, code);
    }
    return result;
}

bool MtkAWDLInterface::prepareConfiguration(const ieee80211com &ic, const MtkAwdl::PeerIdentity &peer)
{
    testPeer = peer;
    memcpy(timingPeer, peer.address, sizeof(timingPeer));
    configurationLock = IOLockAlloc();
    if (!configurationLock)
        return false;
    for (unsigned i = 1; i <= IEEE80211_CHAN_MAX; ++i) {
        if (ic.ic_channels[i].ic_freq)
            configuration.addSupportedChannel(i);
    }
    (void)neighbors.init("awdl0");
    return true;
}

IOReturn MtkAWDLInterface::getSSID(apple80211_ssid_data *data)
{
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->ssid_len = 4;
    memcpy(data->ssid_bytes, "AWDL", 4);
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::getCHANNEL(apple80211_channel_data *data)
{
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->channel.version = APPLE80211_VERSION;
    const uint8_t ch = activeChannel ? activeChannel :
        (visiting && transitionChannel) ? transitionChannel :
        currentSessionPlan.dataChannel ? currentSessionPlan.dataChannel :
        infraChannel ? infraChannel : 6;
    data->channel.channel = ch;
    data->channel.flags = APPLE80211_C_FLAG_20MHZ |
        ((ch <= 14) ? APPLE80211_C_FLAG_2GHZ : APPLE80211_C_FLAG_5GHZ);
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::getBSSID(apple80211_bssid_data *data)
{
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    apple80211_awdl_bssid awdlBssid = {};
    if (configurationLock) {
        IOLockLock(configurationLock);
        const bool has = (configuration.bssid.read(&awdlBssid) == kIOReturnSuccess);
        IOLockUnlock(configurationLock);
        if (has) {
            memcpy(data->bssid.octet, awdlBssid.bssid, ETHER_ADDR_LEN);
            return record(__func__, kIOReturnSuccess);
        }
    }
    static constexpr uint8_t kDefaultAwdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
    memcpy(data->bssid.octet, kDefaultAwdlBssid, ETHER_ADDR_LEN);
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::getSTATE(apple80211_state_data *data)
{
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->state = (activeChannel || visiting || ipv6Enabled) ? IEEE80211_S_RUN : IEEE80211_S_INIT;
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::getPEER_CACHE_MAXIMUM_SIZE(apple80211_peer_cache_maximum_size *data)
{
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->max_peers = MtkAwdl::PeerCache::capacity;
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::setAWDL_BSSID(apple80211_awdl_bssid *data)
{
    return configure(__func__, [&] { return configuration.bssid.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_ELECTION_PARAMS(apple80211_awdl_election_params *data)
{
    return configure(__func__, [&] { return configuration.electionParams.read(data); });
}

IOReturn MtkAWDLInterface::setAWDL_ELECTION_PARAMS(apple80211_awdl_election_params *data)
{
    return configure(__func__, [&] { return configuration.electionParams.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode *data)
{
    return configure(__func__, [&] { return configuration.readAfTxMode(data); });
}

IOReturn MtkAWDLInterface::setAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode *data)
{
    return configure(__func__, [&] { return configuration.setAfTxMode(data); });
}

IOReturn MtkAWDLInterface::getAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode *data)
{
    return configure(__func__, [&] { return configuration.readPresenceMode(data); });
}

IOReturn MtkAWDLInterface::setAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode *data)
{
    return configure(__func__, [&] { return configuration.setPresenceMode(data); });
}

IOReturn MtkAWDLInterface::getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter *data)
{
    return configure(__func__, [&] { return configuration.readExtensionParams(data); });
}

IOReturn MtkAWDLInterface::setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter *data)
{
    return configure(__func__, [&] { return configuration.setExtensionParams(data); });
}

IOReturn MtkAWDLInterface::getLLW_PARAMS(apple80211_llw_params *data)
{
    if (!llwLock || !llwParamsABI) return record(__func__);
    if (!data) return record(__func__, kIOReturnBadArgument);
    return configure(__func__, [&] {
        llwSetup.get(data);
        return kIOReturnSuccess;
    });
}

static const uint8_t *peerManagerState(MtkAWDLInterface *interface)
{
    const auto *manager = nativePeerManager(interface);
    if (!manager || strcmp(manager->getMetaClass()->getClassName(), "IO80211AWDLPeerManager") != 0)
        return nullptr;
    const uint8_t *state = nullptr;
    memcpy(&state, reinterpret_cast<const uint8_t *>(manager) + 0x20, sizeof(state));
    return state;
}

IOReturn MtkAWDLInterface::setLLW_PARAMS(apple80211_llw_params *data)
{
    if (!llwLock) return record(__func__);
    if (!data) return record(__func__, kIOReturnBadArgument);
    if (!llwParamsABI) return record(__func__, kIOReturnSuccess);
    return configure(__func__, [&] {
        llwSetup.set(data);
        // Retire only the old binding's flow matches. IO80211 may keep
        // the peer cached while another service still uses it.
        if (peerControlEnabled && workLoop && workLoop->inGate()) {
            const bool enabled = llwSetup.enabled && MtkAwdl::electionAddress(llwSetup.paramPeer);
            if (!enabled || memcmp(llwBinding, llwSetup.paramPeer, 6)) {
                if (MtkAwdl::electionAddress(llwBinding)) {
                    llwFlows.forgetPeer(llwBinding);
                }
                if (enabled) memcpy(llwBinding, llwSetup.paramPeer, 6);
                else memset(llwBinding, 0, sizeof(llwBinding));
            }
        }
        return kIOReturnSuccess;
    });
}

IOReturn MtkAWDLInterface::setAWDL_PEER_TRAFFIC_REGISTRATION(apple80211_awdl_peer_traffic_registration *data)
{
    return configure(__func__, [&] {
        const auto result = configuration.setTraffic(data);
        if (llwLock && result == kIOReturnSuccess)
            llwSetup.traffic(data->active != 0);
        return result;
    });
}

IOReturn MtkAWDLInterface::setPEER_CACHE_CONTROL(apple80211_peer_cache_control *data)
{
    return configure(__func__, [&] {
        if (!peerControlEnabled) return configuration.peerCache.set(data);
        if (!workLoop || !workLoop->inGate()) return kIOReturnNotReady;
        if (!data || data->version > APPLE80211_VERSION) return kIOReturnBadArgument;
        if (!MtkAwdl::PeerCache::supported(data->operation))
            return configuration.peerCache.set(data);
        if (!MtkAwdl::electionAddress(data->peer)) return kIOReturnBadArgument;
        return peerCache.enqueue(data->operation, data->peer) ?
            kIOReturnSuccess : kIOReturnNoResources;
    });
}

IOReturn MtkAWDLInterface::getAWDL_AF_SECONDARY_PAYLOAD_CAPABILITIES(apple80211_awdl_cap *data)
{
    if (!data) return record(__func__, kIOReturnBadArgument);
    *data = {APPLE80211_VERSION, 0};
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::setP2P_COEX_PROTECTION(apple80211_p2p_coex_protection *data)
{
    // Accept the coexistence hint without programming a hardware policy.
    return record(__func__, data ? kIOReturnSuccess : kIOReturnBadArgument);
}

IOReturn MtkAWDLInterface::getAWDL_ELECTION_ID(apple80211_awdl_election_id *data)
{
    return configure(__func__, [&] { return configuration.electionId.read(data); });
}

IOReturn MtkAWDLInterface::setAWDL_ELECTION_ID(apple80211_awdl_election_id *data)
{
    return configure(__func__, [&] { return configuration.electionId.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_ELECTION_METRIC(apple80211_awdl_election_metric *data)
{
    return configure(__func__, [&] { return configuration.electionMetric.read(data); });
}

IOReturn MtkAWDLInterface::setAWDL_ELECTION_METRIC(apple80211_awdl_election_metric *data)
{
    return configure(__func__, [&] { return configuration.electionMetric.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel *data)
{
    return configure(__func__, [&] { return configuration.readMasterChannel(data); });
}

IOReturn MtkAWDLInterface::setAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel *data)
{
    return configure(__func__, [&] {
        const IOReturn result = configuration.setMasterChannel(data);
        if (result == kIOReturnSuccess)
            setProperty("MtkAwdlMasterChannel", data->master_channel, 32);
        return result;
    });
}

IOReturn MtkAWDLInterface::getAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel *data)
{
    return configure(__func__, [&] { return configuration.readSecondaryMasterChannel(data); });
}

IOReturn MtkAWDLInterface::setAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel *data)
{
    return configure(__func__, [&] {
        const IOReturn result = configuration.setSecondaryMasterChannel(data);
        if (result == kIOReturnSuccess)
            setProperty("MtkAwdlSecondaryMasterChannel", data->secondary_master_channel, 32);
        return result;
    });
}

IOReturn MtkAWDLInterface::getAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds *data)
{
    return configure(__func__, [&] { return configuration.electionRssiThresholds.read(data); });
}

IOReturn MtkAWDLInterface::setAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds *data)
{
    // Copy the declared record only. Native internal callers may supply
    // additional fields outside this declaration.
    return configure(__func__, [&] { return configuration.electionRssiThresholds.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_MIN_RATE(apple80211_awdl_min_rate *data)
{
    return configure(__func__, [&] { return configuration.minRate.read(data); });
}

IOReturn MtkAWDLInterface::setAWDL_MIN_RATE(apple80211_awdl_min_rate *data)
{
    return configure(__func__, [&] { return configuration.minRate.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_SYNC_STATE(apple80211_awdl_sync_state *data)
{
    return configure(__func__, [&] { return configuration.readSyncState(data); });
}

IOReturn MtkAWDLInterface::setAWDL_SYNC_STATE(apple80211_awdl_sync_state *data)
{
    return configure(__func__, [&] {
        const IOReturn result = configuration.setSyncState(data);
        if (result == kIOReturnSuccess)
            setProperty("MtkAwdlSyncStateRequested", data->state, 32);
        return result;
    });
}

IOReturn MtkAWDLInterface::getAWDL_SYNC_PARAMS(apple80211_awdl_sync_params *data)
{
    return configure(__func__, [&] { return configuration.syncParams.read(data); });
}

IOReturn MtkAWDLInterface::setAWDL_SYNC_PARAMS(apple80211_awdl_sync_params *data)
{
    return configure(__func__, [&] { return configuration.syncParams.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled *data)
{
    return configure(__func__, [&] {
        const IOReturn result = configuration.readSyncEnabled(data);
        if (result == kIOReturnSuccess)
            setProperty("MtkAwdlSyncReadbackEnabled", data->enabled != 0);
        return result;
    });
}

IOReturn MtkAWDLInterface::setAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled *data)
{
    return configure(__func__, [&] {
        setProperty("MtkAwdlSyncEnableCalls", ++syncEnableCalls, 32);
        if (data)
            setProperty("MtkAwdlSyncEnableLastValue", data->enabled, 32);
        const IOReturn result = configuration.setSyncEnabled(data);
        if (result == kIOReturnSuccess) {
            if (!data->enabled) {
                llwSetup.reset();
                ++syncDisableGeneration;
                if (peerControlEnabled && workLoop && workLoop->inGate()) resetPeerControl();
                masterIndicationLength = 0;
                masterIndicationHasAirDropPtr = false;
                masterIndicationHasAirDrop = false;
                setProperty("MtkAwdlMIAirDropPTR", UInt64(0), 32);
                setProperty("MtkAwdlMIServiceRecordStatus", "sync disabled");
                setProperty("MtkAwdlMIServicesCurrent", UInt64(0), 32);
                setProperty("MtkAwdlMIAirDrop", false);
            }
            setProperty("MtkAwdlSyncRequested", data->enabled != 0);
        }
        return result;
    });
}

IOReturn MtkAWDLInterface::getAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(
    apple80211_awdl_sync_channel_sequence *data)
{
    return configure(__func__, [&] { return configuration.readSequence(data); });
}

IOReturn MtkAWDLInterface::setAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(
    apple80211_awdl_sync_channel_sequence *data)
{
    bool wakePlan = false;
    const IOReturn result = configure(__func__, [&] {
        const bool wasBoost = MtkAwdl::discoveryBoostActive(
            visitSlots, infraChannel, lastCompletions.offchan2g,
            masterIndicationHasAirDropPtr, masterIndicationHasAirDrop,
            lastCompletions.ch149Allowed);
        const IOReturn rv = configuration.setSequence(data);
        if (rv == kIOReturnSuccess) {
            for (unsigned s = 0; s < sizeof(visitSlots); ++s) {
                const auto ch = data->length ? data->seqs[s % data->length].channel : 0;
                visitSlots[s] = ch <= 165 ? uint8_t(ch) : 0;
            }
            const bool nowBoost = MtkAwdl::discoveryBoostActive(
                visitSlots, infraChannel, lastCompletions.offchan2g,
                masterIndicationHasAirDropPtr, masterIndicationHasAirDrop,
                lastCompletions.ch149Allowed);
            wakePlan = !wasBoost && nowBoost;
            setProperty("MtkAwdlSequenceLength", data->length, 32);
        }
        return rv;
    });
    if (wakePlan && announcementTimer && workLoop && workLoop->inGate())
        announcementTimer->setTimeoutUS(1);
    return result;
}

IOReturn MtkAWDLInterface::setAWDL_SYNC_FRAME_TEMPLATE(apple80211_awdl_sync_frame_template *data)
{
    return configure(__func__, [&] {
        const IOReturn result = configuration.setFrameTemplate(data);
        if (result == kIOReturnSuccess) {
            const uint32_t tplLen = configuration.frameTemplateLength();
            setProperty("MtkAwdlTemplateBytes", tplLen, 32);
            const uint8_t *tpl = configuration.frameTemplate();
            char tlvs[192] = {};
            char tlv7[64] = {};
            char tlv12[160] = {};
            char tlv17[224] = {};
            auto dumpTlv = [](char *dst, size_t dstCap, const uint8_t *val, size_t sz, size_t maxBytes) {
                int hp = snprintf(dst, dstCap, "len=%zu hex=", sz);
                const size_t dump = sz < maxBytes ? sz : maxBytes;
                for (size_t k = 0; k < dump && hp > 0 && size_t(hp) + 3 < dstCap; ++k)
                    hp += snprintf(dst + hp, dstCap - size_t(hp), "%02x", val[k]);
            };
            int pos = 0;
            for (size_t off = 0; tpl && off + 3 <= tplLen;) {
                const uint8_t t = tpl[off];
                const size_t sz = ItlAWDL::read16(tpl + off + 1);
                if (sz > tplLen - off - 3)
                    break;
                if (pos >= 0 && size_t(pos) + 10 < sizeof(tlvs))
                    pos += snprintf(tlvs + pos, sizeof(tlvs) - size_t(pos), "%s%u:%zu",
                        off == 0 ? "" : ",", unsigned(t), sz);
                if (t == 7 && tlv7[0] == '\0')
                    dumpTlv(tlv7, sizeof(tlv7), tpl + off + 3, sz, 24);
                else if (t == 12 && tlv12[0] == '\0')
                    dumpTlv(tlv12, sizeof(tlv12), tpl + off + 3, sz, 64);
                else if (t == 17 && tlv17[0] == '\0')
                    dumpTlv(tlv17, sizeof(tlv17), tpl + off + 3, sz, 64);
                off += 3 + sz;
            }
            setProperty("MtkAwdlTemplateTlvs", tlvs);
            if (tlv7[0] != '\0')
                setProperty("MtkAwdlTemplateTlv7", tlv7);
            if (tlv12[0] != '\0')
                setProperty("MtkAwdlTemplateTlv12", tlv12);
            if (tlv17[0] != '\0')
                setProperty("MtkAwdlTemplateTlv17", tlv17);
        }
        return result;
    });
}

IOReturn MtkAWDLInterface::setAWDL_OOB_REQUEST(apple80211_awdl_oob_request *request)
{
    if (!peerControlEnabled || !request || !MtkAwdl::electionAddress(request->peer))
        return record(__func__);
    if (!workLoop || !workLoop->inGate()) return record(__func__, kIOReturnNotReady);
    return configure(__func__, [&] {
        // Copy the peer manager's template under the gate. IO80211 may
        // reuse the request buffer as soon as this callback returns.
        const auto *state = peerManagerState(this);
        if (!state) return kIOReturnNotReady;
        uint32_t length = 0;
        memcpy(&length, state + 0x2808, sizeof(length));
        const auto result = unicastMI.capture(request->peer, request->payload, request->data_len,
                                              state + 0x2358, length, clockUS());
        if (result == MtkAwdl::UnicastMI::Result::Busy) return kIOReturnBusy;
        return result == MtkAwdl::UnicastMI::Result::Accepted ?
            kIOReturnSuccess : kIOReturnBadArgument;
    });
}

IOReturn MtkAWDLInterface::setAWDL_OOB_AUTO_REQUEST(apple80211_awdl_oob_request *request)
{
    // The controller gate protects the template while we validate and copy it.
    bool wakePlan = false;
    const IOReturn result = configure(__func__, [&] {
        setProperty("MtkAwdlMIRequests", ++masterIndicationRequests, 32);
        auto reject = [this](const char *reason, IOReturn code) {
            setProperty("MtkAwdlMILastRejection", reason);
            return code;
        };
        if (!workLoop || !workLoop->inGate())
            return reject("outside shared gate", kIOReturnNotReady);
        if (!request)
            return reject("missing request", kIOReturnBadArgument);

        // updatePrimaryPayloadMI stores the template at +0x2358 and its length
        // at +0x2808. Match both against the request before reading the
        // manager-owned buffer. Never dereference the supplied pointer.
        const auto *state = peerManagerState(this);
        if (!state)
            return reject("peer manager state unavailable", kIOReturnNotReady);
        const auto *ownedTemplate = state + 0x2358;
        uint32_t ownedLength = 0;
        memcpy(&ownedLength, state + 0x2808, sizeof(ownedLength));
        const uint8_t *supplied = nullptr;
        memcpy(&supplied, reinterpret_cast<const uint8_t *>(request) + 0x30, sizeof(supplied));
        const uint16_t length = request->data_len;
        if (supplied != ownedTemplate || length != ownedLength || !length ||
            length > sizeof(masterIndication))
            return reject("request does not match primary template", kIOReturnBadArgument);

        memcpy(masterIndicationSnapshot, ownedTemplate, length);
        MtkAwdl::ServiceSummary services;
        if (!MtkAwdl::inspectMasterIndication(masterIndicationSnapshot, length, services))
            return reject("invalid primary template", kIOReturnBadArgument);

        const bool changed = length != masterIndicationLength ||
            memcmp(masterIndication, masterIndicationSnapshot, length) != 0;
        const bool wasAirDrop = masterIndicationHasAirDropPtr || masterIndicationHasAirDrop;
        memcpy(masterIndication, masterIndicationSnapshot, length);
        masterIndicationLength = length;
        masterIndicationHasAirDropPtr = services.airDropPtrs != 0;
        masterIndicationHasAirDrop = services.airDrop;
        wakePlan = !wasAirDrop && (masterIndicationHasAirDropPtr || masterIndicationHasAirDrop);
        if (changed) {
            setProperty("MtkAwdlMIAirDropPTR", services.airDropPtrs, 32);
            setProperty("MtkAwdlMIAirDropOtherTypes", services.airDropOtherTypes, 32);
            setProperty("MtkAwdlMIAirDropBadLengths", services.airDropBadLengths, 32);
            setProperty("MtkAwdlMIAirDropBadTargets", services.airDropBadTargets, 32);
            setProperty("MtkAwdlMIAirDropShortTargets", services.airDropShortTargets, 32);
            setProperty("MtkAwdlMIAirDropCorroborated", services.airDropCorroborated, 32);
            setProperty("MtkAwdlMIAirDropTargetBytes", services.airDropTargetBytes, 32);
            setProperty("MtkAwdlMIAirDropTargetLabelBytes", services.airDropTargetLabelBytes, 32);
            setProperty("MtkAwdlMIAirDropOtherHints", services.airDropOtherHints, 32);
            setProperty("MtkAwdlMIServiceUnknownLayouts", services.serviceUnknownLayouts, 32);
            const char *status = services.airDropPtrs ? "AirDrop PTR decoded" :
                services.airDropBadLengths || services.airDropBadTargets ? "AirDrop PTR rejected" :
                services.airDropOtherHints || services.serviceUnknownLayouts ? "unresolved service record" :
                services.airDropOtherTypes ? "AirDrop owner with other DNS type" : "no AirDrop PTR recognized";
            setProperty("MtkAwdlMIServiceRecordStatus", status);
        }
        serviceRecordsReceived += services.records;
        setProperty("MtkAwdlMIAccepted", ++masterIndicationAccepted, 32);
        setProperty("MtkAwdlMIServicesReceived", serviceRecordsReceived, 64);
        if (changed) {
            setProperty("MtkAwdlMIBytes", length, 32);
            setProperty("MtkAwdlMIServicesCurrent", services.records, 32);
            setProperty("MtkAwdlMIAirDrop", services.airDrop);
            char tlvDesc[128] = {};
            if (!services.airDrop || !services.airDropPtrs) {
                size_t used = 0;
                for (size_t off = 0; off + 3 <= length && used + 12 < sizeof(tlvDesc);) {
                    const uint8_t t = masterIndicationSnapshot[off];
                    const size_t bl = size_t(masterIndicationSnapshot[off + 1]) |
                        (size_t(masterIndicationSnapshot[off + 2]) << 8);
                    if (bl > length - off - 3)
                        break;
                    if (t == 35 && bl == 2 && used + 20 < sizeof(tlvDesc))
                        used += size_t(snprintf(tlvDesc + used, sizeof(tlvDesc) - used,
                            "%s35:2(%02x,%02x)", used ? "," : "",
                            masterIndicationSnapshot[off + 3], masterIndicationSnapshot[off + 4]));
                    else
                        used += size_t(snprintf(tlvDesc + used, sizeof(tlvDesc) - used,
                            "%s%u:%u", used ? "," : "", t, unsigned(bl)));
                    off += 3 + bl;
                }
            }
            IOLog("MTK AWDL: native MI bytes=%u serviceTLVs=%u airDrop=%u airDropPtrs=%u badLen=%u badTgt=%u hints=%u unk=%u%s%s%s\n",
                  length, services.records, unsigned(services.airDrop), services.airDropPtrs,
                  services.airDropBadLengths, services.airDropBadTargets,
                  services.airDropOtherHints, services.serviceUnknownLayouts,
                  tlvDesc[0] ? " tlvs=[" : "", tlvDesc, tlvDesc[0] ? "]" : "");
        }
        return kIOReturnSuccess;
    });
    if (wakePlan && announcementTimer && workLoop && workLoop->inGate())
        announcementTimer->setTimeoutUS(1);
    return result;
}

IOReturn MtkAWDLInterface::setMacAddress(ether_addr &address)
{
    // wifip2pd can continue with its requested address. Keep it local to this
    // virtual interface and leave the infrastructure MAC and radio untouched.
    uint64_t raw = 0;
    memcpy(&raw, &address, sizeof(address));
    if (!raw || (address.octet[0] & 1))
        return record("setMacAddress", kIOReturnBadArgument);
    __atomic_store_n(&requestedMac, raw, __ATOMIC_RELAXED);
    return record("setMacAddress", kIOReturnSuccess);
}

namespace {
// Tahoe's management input expects the peer address, channel and RSSI at
// these offsets. Match the native layout used by ForbiddenItlwm.
struct AwdlManagementMetadata {
    uint8_t peer[6];
    uint8_t reserved[6];
    uint32_t version;
    uint32_t channel;
    uint32_t channelFlags;
    uint8_t reservedBeforeRssi[20];
    int32_t rssi;
    uint8_t reservedAfterRssi[24];
};
static_assert(sizeof(AwdlManagementMetadata) == 72, "Tahoe AWDL management metadata size");
static_assert(__builtin_offsetof(AwdlManagementMetadata, version) == 12, "Tahoe AWDL channel offset");
static_assert(__builtin_offsetof(AwdlManagementMetadata, rssi) == 0x2c, "Tahoe AWDL RSSI offset");
}

IOReturn MtkAWDLInterface::submitAction(IO80211Controller *controller, mbuf_t packet,
                                       uint32_t channel, int32_t rssi)
{
    if (!nativeStarted || !workLoop || !workLoop->inGate()) {
        ++rxActionBeforeNativeReady;
        return kIOReturnNotReady;
    }

    apple80211_awdl_sync_enabled request = {};
    IOLockLock(configurationLock);
    configuration.readSyncEnabled(&request);
    IOLockUnlock(configurationLock);
    if (!request.enabled) {
        ++rxActionWhileSyncOff;
        return kIOReturnNotReady;
    }
    if (!packet || !channel || channel > IEEE80211_CHAN_MAX) {
        if (!packet) ++rxRejectMbuf;
        else ++rxRejectChan;
        return kIOReturnBadArgument;
    }
    const size_t totalLen = mbuf_pkthdr_len(packet);
    const uint8_t *frame = nullptr;
    if (!mbuf_next(packet) && mbuf_len(packet) == totalLen) {
        frame = static_cast<const uint8_t *>(mbuf_data(packet));
    } else if (totalLen >= MtkAwdl::minimumFrameLength && totalLen <= sizeof(rxActionLinear) &&
               mbuf_copydata(packet, 0, totalLen, rxActionLinear) == 0) {
        frame = rxActionLinear;
        ++rxActionLinearized;
    } else {
        ++rxRejectMbuf;
        char diag[192];
        snprintf(diag, sizeof(diag),
            "mbuf=%u chan=%u rssi=%u hdr=%u bssid=%u sig=%u sub=%u tlv=%u nosync=%u lin=%u last=mbuf(ch=%u rssi=%d len=%zu mlen=%zu next=%u)",
            rxRejectMbuf, rxRejectChan, rxRejectRssi, rxRejectHdr, rxRejectBssid,
            rxRejectSig, rxRejectSub, rxRejectTlv, rxRejectNoSync, rxActionLinearized,
            channel, rssi, totalLen, size_t(mbuf_len(packet)), unsigned(mbuf_next(packet) != nullptr));
        setProperty("MtkAwdlRxRejectDiag", diag);
        return kIOReturnBadArgument;
    }
    if (rssi >= 0 || rssi <= -128) {
        ++rxRejectRssi;
        if (rxRejectRssi <= 8 || !(rxRejectRssi % 16)) {
            char diag[192];
            const uint8_t *sa = totalLen >= 16 ? frame + 10 : nullptr;
            snprintf(diag, sizeof(diag),
                "mbuf=%u chan=%u rssi=%u hdr=%u bssid=%u sig=%u sub=%u tlv=%u nosync=%u lin=%u last=rssi(ch=%u rssi=%d len=%zu sa=%02x:%02x:%02x:%02x:%02x:%02x)",
                rxRejectMbuf, rxRejectChan, rxRejectRssi, rxRejectHdr, rxRejectBssid,
                rxRejectSig, rxRejectSub, rxRejectTlv, rxRejectNoSync, rxActionLinearized,
                channel, rssi, totalLen,
                sa ? sa[0] : 0, sa ? sa[1] : 0, sa ? sa[2] : 0,
                sa ? sa[3] : 0, sa ? sa[4] : 0, sa ? sa[5] : 0);
            setProperty("MtkAwdlRxRejectDiag", diag);
        }
        return kIOReturnBadArgument;
    }

    MtkAwdl::ActionRejectReason reason = MtkAwdl::ActionRejectReason::None;
    size_t failOff = 0;
    const size_t length = MtkAwdl::actionFrameLength(frame, totalLen, &reason, &failOff);
    if (!length) {
        const char *rname = "other";
        switch (reason) {
            case MtkAwdl::ActionRejectReason::BadHeader: ++rxRejectHdr; rname = "hdr"; break;
            case MtkAwdl::ActionRejectReason::BadBssid: ++rxRejectBssid; rname = "bssid"; break;
            case MtkAwdl::ActionRejectReason::BadActionSig: ++rxRejectSig; rname = "sig"; break;
            case MtkAwdl::ActionRejectReason::BadSubtype: ++rxRejectSub; rname = "sub"; break;
            case MtkAwdl::ActionRejectReason::BadTlv: ++rxRejectTlv; rname = "tlv"; break;
            case MtkAwdl::ActionRejectReason::NoSync: ++rxRejectNoSync; rname = "nosync"; break;
            default: ++rxRejectOther; break;
        }
        const unsigned totalBad = rxRejectHdr + rxRejectBssid + rxRejectSig + rxRejectSub +
            rxRejectTlv + rxRejectNoSync + rxRejectOther;
        if (totalBad <= 8 || !(totalBad % 16)) {
            char diag[224];
            const uint8_t *sa = totalLen >= 16 ? frame + 10 : nullptr;
            const uint8_t fc0 = totalLen >= 1 ? frame[0] : 0;
            const uint8_t fc1 = totalLen >= 2 ? frame[1] : 0;
            const uint8_t ver = totalLen >= 30 ? frame[29] : 0;
            const uint8_t sub = totalLen >= 31 ? frame[30] : 0;
            const uint8_t b0 = failOff < totalLen ? frame[failOff] : 0;
            const uint8_t b1 = failOff + 1 < totalLen ? frame[failOff + 1] : 0;
            const uint8_t b2 = failOff + 2 < totalLen ? frame[failOff + 2] : 0;
            snprintf(diag, sizeof(diag),
                "mbuf=%u chan=%u rssi=%u hdr=%u bssid=%u sig=%u sub=%u tlv=%u nosync=%u lin=%u last=%s(ch=%u rssi=%d len=%zu off=%zu b=%02x%02x%02x fc=%02x%02x v=%02x s=%02x sa=%02x:%02x:%02x:%02x:%02x:%02x)",
                rxRejectMbuf, rxRejectChan, rxRejectRssi, rxRejectHdr, rxRejectBssid,
                rxRejectSig, rxRejectSub, rxRejectTlv, rxRejectNoSync, rxActionLinearized,
                rname, channel, rssi, totalLen, failOff, b0, b1, b2, fc0, fc1, ver, sub,
                sa ? sa[0] : 0, sa ? sa[1] : 0, sa ? sa[2] : 0,
                sa ? sa[3] : 0, sa ? sa[4] : 0, sa ? sa[5] : 0);
            setProperty("MtkAwdlRxRejectDiag", diag);
        }
        return kIOReturnBadArgument;
    }

    observePeerTiming(frame, length, channel, rssi, clockUS());
    return submitNativeAction(controller, frame, length, channel, rssi);
}

IOReturn MtkAWDLInterface::submitNativeAction(IO80211Controller *controller, const uint8_t *frame,
                                            size_t length, uint32_t channel, int32_t rssi)
{
    auto *pool = itlGetMgmtFramePool(controller);
    // A third-party controller may not have Apple's controller glue set up, in
    // which case getMgmtFramePool() returns a garbage pointer; dispatching
    // getBuffer() on it panics. Kernel pointers live at 0xffffff80_00000000
    // and up, so anything below (or misaligned) is not a usable pool.
    if (!pool || reinterpret_cast<uintptr_t>(pool) < 0xffffff8000000000ULL)
        return kIOReturnNoResources;
    auto *buffer = pool->getBuffer();
    if (!buffer || (reinterpret_cast<uintptr_t>(buffer) & 0xF))
        return kIOReturnNoResources;
    auto *body = buffer->getBytesNoCopy();
    const size_t bodyLength = length - MtkAwdl::actionHeaderLength;
    if (!body || bodyLength > buffer->getCapacity()) {
        buffer->returnBuffer();
        return kIOReturnNoSpace;
    }
    memcpy(body, frame + MtkAwdl::actionHeaderLength, bodyLength);
    buffer->setLength(bodyLength);

    AwdlManagementMetadata metadata = {};
    memcpy(metadata.peer, frame + 10, sizeof(metadata.peer));
    metadata.version = APPLE80211_VERSION;
    metadata.channel = channel;
    metadata.channelFlags = channel <= 14 ? APPLE80211_C_FLAG_2GHZ : APPLE80211_C_FLAG_5GHZ;
    metadata.rssi = rssi;
    // The native handler consumes the buffer lease on every path.
    itlSubmitMgmtFrame(this, buffer, 12, &metadata, sizeof(metadata));
    return kIOReturnSuccess;
}

void MtkAWDLInterface::serviceNativeKeepalives(AirportItlwm *controller, uint64_t now,
                                               const MtkAwdl::UnicastAcks &acks)
{
    if (!activeChannel || !nativeStarted || !configurationLock)
        return;

    for (auto &entry : observedPeers) {
        const bool relevantChannel = entry.channel == activeChannel ||
            (entry.channel && entry.channel != infraChannel &&
             MtkAwdl::visitSocialChannel(entry.channel, lastCompletions.offchan2g));
        if (!relevantChannel || !entry.lastActionLength ||
            !MtkAwdl::nativeKeepaliveDue(now, entry.lastFrameUS, entry.lastKeepaliveUS,
                                         acks.lastActive(entry.address), entry.lastDataRxUS))
            continue;

        apple80211_awdl_sync_enabled sync = {};
        IOLockLock(configurationLock);
        configuration.readSyncEnabled(&sync);
        IOLockUnlock(configurationLock);
        if (!sync.enabled)
            return;

        uint8_t frame[MtkAwdl::nativeKeepaliveActionMax];
        if (!MtkAwdl::refreshNativeAction(entry.lastAction, entry.lastActionLength,
                now - entry.lastActionRxUS, entry.keepaliveSeq, frame, sizeof(frame)))
            continue;
        // The cached Action is only for native peer aging. Driver timing uses radio RX.
        if (submitNativeAction(controller, frame, entry.lastActionLength, entry.channel,
                               entry.lastActionRssi) == kIOReturnSuccess) {
            entry.keepaliveSeq = ItlAWDL::read16(frame + 22) >> 4;
            entry.lastKeepaliveUS = now;
            setProperty("MtkAwdlNativeKeepalives", ++nativeKeepalives, 32);
        }
    }
}

void MtkAWDLInterface::observeAction(IO80211Controller *controller, mbuf_t packet,
                                     uint32_t channel, int32_t rssi)
{
    const unsigned sample = ++rxActionCandidates;
    const IOReturn result = submitAction(controller, packet, channel, rssi);
    if (result == kIOReturnSuccess)
        ++rxActionSubmitted;
    else
        ++rxActionRejected;
    // Keep a bounded amount of logging on the receive path.
    if (sample <= 8 || !(sample % 64)) {
        setProperty("MtkAwdlRxCandidates", rxActionCandidates, 32);
        setProperty("MtkAwdlRxSubmitted", rxActionSubmitted, 32);
        setProperty("MtkAwdlRxRejected", rxActionRejected, 32);
        setProperty("MtkAwdlRxBeforeNativeReady", rxActionBeforeNativeReady, 32);
        setProperty("MtkAwdlRxWhileSyncOff", rxActionWhileSyncOff, 32);
        setProperty("MtkAwdlRxChannel", channel, 32);
        setProperty("MtkAwdlRxLastResult", static_cast<UInt32>(result), 32);
    }
    if (sample <= 8 || !(sample & (sample - 1))) {
        IOLog("MTK AWDL: action RX candidates=%u submitted=%u rejected=%u channel=%u rssi=%d result=0x%x\n",
              rxActionCandidates, rxActionSubmitted, rxActionRejected, channel, rssi,
              static_cast<UInt32>(result));
    }
}

uint64_t MtkAWDLInterface::clockUS()
{
    uint64_t nowNS = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &nowNS);
    return nowNS / 1000;
}

void MtkAWDLInterface::publishTimingPeer()
{
    char peerAddress[18];
    snprintf(peerAddress, sizeof(peerAddress), "%02x:%02x:%02x:%02x:%02x:%02x",
             timingPeer[0], timingPeer[1], timingPeer[2], timingPeer[3], timingPeer[4], timingPeer[5]);
    setProperty("MtkAwdlTimingPeer", peerAddress);
}

MtkAWDLInterface::PeerObservation &MtkAWDLInterface::recordPeer(
    const uint8_t *frame, size_t length, uint32_t channel, int32_t rssi, uint64_t now, bool &hasSchedule)
{
    const auto *source = frame + 10;
    auto peerHeardUS = [](const PeerObservation &p) {
        return p.lastFrameUS > p.lastDataRxUS ? p.lastFrameUS : p.lastDataRxUS;
    };
    PeerObservation *entry = &observedPeers[0];
    for (auto &candidate : observedPeers) {
        if (candidate.frames && candidate.channel == channel &&
            !memcmp(candidate.address, source, sizeof(candidate.address))) {
            entry = &candidate;
            break;
        }
        if (peerHeardUS(candidate) < peerHeardUS(*entry))
            entry = &candidate;
    }
    if (!entry->frames || entry->channel != channel ||
        memcmp(entry->address, source, sizeof(entry->address))) {
        *entry = PeerObservation{};
        memcpy(entry->address, source, sizeof(entry->address));
        entry->channel = channel;
    }
    ++entry->frames;
    entry->lastFrameUS = now;
    if (activeChannel && channel == activeChannel) {
        entry->lastActionLength = 0;
        if (length <= sizeof(entry->lastAction)) {
            memcpy(entry->lastAction, frame, length);
            entry->lastActionLength = length;
            entry->lastActionRxUS = now;
            entry->lastActionRssi = rssi;
            entry->keepaliveSeq = ItlAWDL::read16(frame + 22) >> 4;
        }
    }
    const auto arpa = MtkAwdl::inspectArpaName(frame, length, testPeer.hostname);
    if (arpa != MtkAwdl::ArpaName::Absent && arpa >= entry->arpa)
        entry->arpa = arpa;
    ItlAWDL::PeerSyncInfo sync;
    hasSchedule = ItlAWDL::peerSyncFromAction(frame, length, &sync);
    if (hasSchedule) {
        ++entry->schedules;
        entry->sync = sync;
        entry->lastScheduleUS = now;
    }
    MtkAwdl::PeerElection election;
    if (MtkAwdl::parsePeerElection(frame, length, now, election)) {
        const auto &previous = entry->election;
        // A v1-only frame cannot update a recently observed v2 root counter.
        if (election.hasCounter || !previous.hasCounter ||
            now - previous.heardUS >= ItlAWDL::kPeerScheduleStaleUS ||
            memcmp(election.master, previous.master, sizeof(election.master)))
            entry->election = election;
    }
    return *entry;
}

bool MtkAWDLInterface::autoTimingAllowed() const
{
    constexpr uint8_t zero[6] = {};
    return !testPeer.hostname[0] && !memcmp(testPeer.address, zero, sizeof(zero));
}

const uint8_t *MtkAWDLInterface::queuedUnicastPeer() const
{
    if (!dataQueued)
        return nullptr;
    const auto &slot = dataFrames[dataHead];
    const auto *mac = slot.bytes;
    constexpr uint8_t zero[6] = {};
    const auto own = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    return slot.length >= 54 && !(mac[0] & 1) && memcmp(mac, zero, 6) &&
        memcmp(mac, &own, 6) && !memcmp(mac + 6, &own, 6) ? mac : nullptr;
}

void MtkAWDLInterface::bindTimingPeer(const uint8_t *mac, uint64_t now)
{
    if (!autoTimingAllowed() || !memcmp(timingPeer, mac, sizeof(timingPeer)))
        return;
    memcpy(timingPeer, mac, sizeof(timingPeer));
    timingPeerBoundUS = now;
    peerSchedule.reset();
    windowEvidence = {};
    dataPause = {};
    dataProbe = {};
    windowStatePublished = false;
    targetFrames = targetSchedules = 0;
    setProperty("MtkAwdlAutoTimingPeer", true);
    publishTimingPeer();
    removeProperty("MtkAwdlWindowPeerSequence");
    setProperty("MtkAwdlWindowRxSamples", UInt64(0), 32);
    setProperty("MtkAwdlWindowRxMatches", UInt64(0), 32);
    setProperty("MtkAwdlWindowSlotOffset", UInt64(0), 32);
    setProperty("MtkAwdlDataPauses", UInt64(0), 32);
    setProperty("MtkAwdlDataForcedResumes", UInt64(0), 32);
    setProperty("MtkAwdlDataHeldBack", UInt64(0), 32);
    int homeIdx = -1;
    int crossIdx = -1;
    for (int i = 0; i < int(sizeof(observedPeers) / sizeof(observedPeers[0])); ++i) {
        const auto &entry = observedPeers[i];
        if (!entry.frames || memcmp(entry.address, mac, 6) ||
            !entry.lastScheduleUS || now < entry.lastScheduleUS ||
            now - entry.lastScheduleUS >= ItlAWDL::kPeerCrossChannelStaleUS)
            continue;
        if (entry.channel == activeChannel) {
            if (homeIdx < 0 || entry.lastScheduleUS > observedPeers[homeIdx].lastScheduleUS)
                homeIdx = i;
        } else {
            if (crossIdx < 0 || entry.lastScheduleUS > observedPeers[crossIdx].lastScheduleUS)
                crossIdx = i;
        }
    }
    const int chosenIdx = homeIdx >= 0 ? homeIdx : crossIdx;
    if (chosenIdx >= 0) {
        const auto &chosen = observedPeers[chosenIdx];
        if (homeIdx >= 0) {
            targetFrames = chosen.frames;
            targetSchedules = chosen.schedules;
            dataProbe.lastRxUS = chosen.lastFrameUS;
        }
        noteSchedule(chosen.sync, chosen.lastScheduleUS, homeIdx >= 0);
    }
    setProperty("MtkAwdlTargetFrames", targetFrames, 32);
    setProperty("MtkAwdlTargetSchedules", targetSchedules, 32);
    publishWindowState(now);
}

void MtkAWDLInterface::reviewPeers(uint64_t now)
{
    if (!nativeStarted || !workLoop || !workLoop->inGate() || now < nextPeerReviewUS)
        return;
    nextPeerReviewUS = now + 500000;
    auto *manager = nativePeerManager(this);
    if (!manager || strcmp(manager->getMetaClass()->getClassName(), "IO80211AWDLPeerManager"))
        manager = nullptr;

    constexpr uint8_t zero[6] = {};
    PeerObservation *matched = nullptr;
    PeerObservation *latest = nullptr;
    uint64_t currentSync = timingPeerBoundUS;
    unsigned matches = 0;
    unsigned index = 0;
    for (auto &entry : observedPeers) {
        unsigned slot = index++;
        if (!entry.frames)
            continue;
        if (entry.channel == activeChannel && entry.lastScheduleUS) {
            if (!memcmp(entry.address, timingPeer, 6) && entry.lastScheduleUS > currentSync)
                currentSync = entry.lastScheduleUS;
            if (now >= entry.lastScheduleUS && now - entry.lastScheduleUS < ItlAWDL::kPeerScheduleStaleUS &&
                (!latest || latest->lastScheduleUS < entry.lastScheduleUS))
                latest = &entry;
        }
        const auto heard = entry.lastFrameUS > entry.lastDataRxUS ? entry.lastFrameUS : entry.lastDataRxUS;
        const auto age = heard && now >= heard ? now - heard : 0;
        const bool fresh = age < ItlAWDL::kPeerScheduleStaleUS;
        auto *peer = manager && fresh ? nativeFindAwdlPeer(manager, entry.address) : nullptr;
        const auto *nativeAddress = peer ? nativeGetPeerMac(peer) : nullptr;
        const bool sameAddress = nativeAddress && !memcmp(nativeAddress, entry.address, sizeof(entry.address));
        const char *name = sameAddress ? nativeGetPeerHostname(peer) : nullptr;
        const bool nameMatched = name && MtkAwdl::matchNativeHostname(name, testPeer.hostname);
        if (nameMatched && entry.channel == activeChannel && entry.lastScheduleUS &&
            now - entry.lastScheduleUS < ItlAWDL::kPeerScheduleStaleUS) {
            matched = &entry;
            ++matches;
        }
        char key[32], seqBuf[64], text[288];
        const auto radio = buildRadioProfile();
        const auto cls = MtkAwdl::classifyPeer(observedPeers, entry.address, radio, now, &awayProbe);
        MtkAwdl::formatPeerSequenceSummary(entry.sync.channels, entry.sync.opClasses, seqBuf, sizeof(seqBuf));
        snprintf(key, sizeof(key), "MtkAwdlPeerCandidate%u", slot);
        snprintf(text, sizeof(text),
                 "%02x:%02x:%02x:%02x:%02x:%02x chan=%u cls=%s frames=%u sync=%u drx=%u drx1s=%u seq=%s arpa=%u native=%s age_ms=%llu",
                 entry.address[0], entry.address[1], entry.address[2], entry.address[3], entry.address[4],
                 entry.address[5], entry.channel, MtkAwdl::peerLocalityName(cls.locality),
                 entry.frames, entry.schedules, entry.dataRxFrames, entry.recentDataRx1s(now),
                 seqBuf, unsigned(entry.arpa),
                 nameMatched ? "matched" : name && *name ? "different-name" :
                 sameAddress ? "unnamed" : fresh ? "not-found" : "stale",
                 static_cast<unsigned long long>(age / 1000));
        setProperty(key, text);
    }

    if (autoTimingAllowed() && !currentSessionPlan.hasOwner && latest && !queuedUnicastPeer() &&
        MtkAwdl::idleTimingPeerExpired(now, currentSync, latest->lastScheduleUS)) {
        bool transferring = false;
        for (const auto &entry : dataActivity.entries)
            transferring |= entry.recent(now, 1000000);
        if (!transferring)
            bindTimingPeer(latest->address, now);
    }

    if (matches != 1 || !testPeer.hostname[0] || memcmp(timingPeer, zero, sizeof(timingPeer)))
        return;
    memcpy(timingPeer, matched->address, sizeof(timingPeer));
    targetFrames = matched->frames;
    targetSchedules = matched->schedules;
    noteSchedule(matched->sync, matched->lastScheduleUS);
    setProperty("MtkAwdlPeerNameMatched", true);
    setProperty("MtkAwdlNativePeerMatched", true);
    setProperty("MtkAwdlTargetFrames", targetFrames, 32);
    setProperty("MtkAwdlTargetSchedules", targetSchedules, 32);
    setProperty("MtkAwdlTargetRxChannel", activeChannel, 32);
    publishTimingPeer();
}

void MtkAWDLInterface::observePeerTiming(const uint8_t *frame, size_t length, uint32_t channel,
                                        int32_t rssi, uint64_t now)
{
    const uint64_t own = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    constexpr uint8_t zero[6] = {};
    const auto *source = frame + 10;
    if ((source[0] & 1) || !memcmp(source, &own, 6) || !memcmp(source, zero, 6))
        return;
    bool hasSchedule = false;
    const auto &entry = recordPeer(frame, length, channel, rssi, now, hasSchedule);
    if (entry.frames == 1 && ipv6Enabled) {
        nextNdpSyncUS = 0;
        if (announcementTimer)
            announcementTimer->setTimeoutUS(500);
    }
    // Keep discovery observations from the visit independent of home-channel calibration.
    if (visiting) {
        if (activeChannel && channel == activeChannel && hasSchedule) {
            // A peer just transmitted an AWDL Action frame on our active visit channel, so it is
            // physically awake on this channel right now. Reply promptly with a clock-synchronized
            // MIF regardless of idle home/away classification, decoupled from timed entry MIFs.
            const bool needRxReply = !visitLastRxReplyUS ||
                now < visitLastRxReplyUS ||
                now - visitLastRxReplyUS >= MtkAwdl::awayRxReplyMinIntervalUS;
            if (needRxReply) {
                visitLastRxReplyUS = now;
                visitRxReplyPendingUS = now;
                if (!visitAnnouncedSynced && announcements.psf > now)
                    announcements.psf = now;
                if (announcements.mi > now)
                    announcements.mi = now;
                if (announcementTimer)
                    announcementTimer->setTimeoutUS(300);
            }
        }
        // AWDL AW counter & 16-slot schedule are global across channels: keep timingPeer's
        // home-channel clock anchor continuous across away visits without adding home samples.
        if (hasSchedule && infraChannel && infraAllowed &&
            memcmp(timingPeer, zero, sizeof(timingPeer)) != 0 &&
            !memcmp(source, timingPeer, sizeof(timingPeer))) {
            noteSchedule(entry.sync, now, false);
        }
        return;
    }
    if (timingPeerLockedBySession(source))
        return;
    if (!memcmp(timingPeer, zero, sizeof(timingPeer))) {
        if (autoTimingAllowed() && activeChannel && channel == activeChannel && hasSchedule)
            bindTimingPeer(source, now);
        return;
    }
    if (memcmp(source, timingPeer, sizeof(timingPeer))) {
        if (autoTimingAllowed() &&
            ItlAWDL::shouldSwitchAutoTimingPeer(peerSchedule, entry.sync, activeChannel, now, hasSchedule)) {
            bindTimingPeer(source, now);
        }
        return;
    }
    ++targetFrames;
    if (targetFrames <= 4 || !(targetFrames % 8)) {
        setProperty("MtkAwdlTargetFrames", targetFrames, 32);
        setProperty("MtkAwdlTargetRxChannel", channel, 32);
    }
    if (!activeChannel || channel != activeChannel)
        return;
    dataProbe.lastRxUS = now;
    if (!hasSchedule)
        return;
    ++targetSchedules;
    if (targetSchedules <= 4 || !(targetSchedules % 8))
        setProperty("MtkAwdlTargetSchedules", targetSchedules, 32);
    noteSchedule(entry.sync, now);
}

void MtkAWDLInterface::noteSchedule(const ItlAWDL::PeerSyncInfo &sync, uint64_t now, bool onHomeChannel)
{
    using Update = ItlAWDL::PeerSchedule::Update;
    const uint8_t targetChannel = onHomeChannel ? activeChannel : infraChannel;
    if (!targetChannel)
        return;
    uint64_t into = 0;
    const bool hadAnchor = peerSchedule.fresh(now, ItlAWDL::kPeerCrossChannelStaleUS) && peerSchedule.eawUS;
    const uint32_t prior = hadAnchor ? peerSchedule.eawAt(now, &into) : 0;
    const auto update = peerSchedule.note(sync, now, targetChannel, ItlAWDL::kPeerCrossChannelStaleUS);
    const bool reanchored = update != Update::Stable;
    if (reanchored) {
        const bool continuousSequence = update == Update::Sequence && peerSchedule.known();
        if (windowEvidence.reanchor(continuousSequence)) {
            ++sequencesPreserved;
            if (dataPause.paused)
                dataPause.refreshLimit(now, peerSchedule.pauseLimitDataUS(now, 0, kDataResumeLateUS));
        }
        ++scheduleEpochs;
        scheduleGaps += update == Update::Gap;
        phaseReanchors += update == Update::Phase;
        char sequence[80] = {};
        size_t used = 0;
        for (const auto channel : sync.channels)
            used += snprintf(sequence + used, sizeof(sequence) - used, "%s%u", used ? "," : "", channel);
        setProperty("MtkAwdlWindowPeerSequence", sequence);
    } else if (onHomeChannel && hadAnchor && into >= ItlAWDL::kPeerEdgeUS &&
               peerSchedule.eawUS - into >= ItlAWDL::kPeerEdgeUS) {
        const bool wasKnown = peerSchedule.known();
        const auto oldOffset = peerSchedule.entryOffset();
        const bool previousMatch = wasKnown && !peerSchedule.awayForData(prior);
        peerSchedule.notePeerEntry(prior, into);
        if (wasKnown != peerSchedule.known() || oldOffset != peerSchedule.entryOffset())
            windowEvidence = {};
        else if (wasKnown)
            windowEvidence.add(previousMatch);
    }
    if (reanchored || (onHomeChannel && (targetSchedules <= 8 || !(targetSchedules % 8)))) {
        setProperty("MtkAwdlWindowRxSamples", UInt64(windowEvidence.samples), 32);
        setProperty("MtkAwdlWindowRxMatches", windowEvidence.matches(), 32);
        setProperty("MtkAwdlWindowChannelSlots", peerSchedule.presentEntries(), 32);
        setProperty("MtkAwdlWindowSeqChanges", peerSchedule.sequenceChanges, 32);
        setProperty("MtkAwdlWindowSeqPreserved", sequencesPreserved, 32);
        setProperty("MtkAwdlWindowEpochs", scheduleEpochs, 32);
        setProperty("MtkAwdlWindowGapReanchors", scheduleGaps, 32);
        setProperty("MtkAwdlWindowPhaseReanchors", phaseReanchors, 32);
        setProperty("MtkAwdlWindowOffsetRefutations", peerSchedule.refutations, 32);
        setProperty("MtkAwdlWindowOffsetCalibrations", peerSchedule.calibrations, 32);
        setProperty("MtkAwdlWindowSlotOffset", UInt64(peerSchedule.entryOffset()), 32);
        setProperty("MtkAwdlWindowPeerAW", UInt64(sync.awCounter), 32);
        setProperty("MtkAwdlWindowPeerDownTU", UInt64(sync.downCounterTU), 32);
        setProperty("MtkAwdlWindowHostRxUS", now, 64);
        char phase[20];
        snprintf(phase, sizeof(phase), "%d us", peerSchedule.phaseErrorUS);
        setProperty("MtkAwdlWindowPhaseError", phase);
    }
}

MtkAWDLInterface::WindowState MtkAWDLInterface::windowState(uint64_t now) const
{
    if (visiting || !peerSchedule.valid)
        return WindowState::NoSchedule;
    if (!peerSchedule.fresh(now, ItlAWDL::kPeerCrossChannelStaleUS))
        return WindowState::Stale;
    if (!peerSchedule.presentEntries())
        return WindowState::NoSlots;
    if (!peerSchedule.known())
        return WindowState::OffsetUnknown;
    if (windowEvidence.samples < 8)
        return WindowState::Collecting;
    if (!windowEvidence.reliable())
        return WindowState::LowAgreement;
    return peerSchedule.inPresentAwStart(now, 4500, false, ItlAWDL::kPeerCrossChannelStaleUS)
        ? WindowState::Eligible : WindowState::Waiting;
}

void MtkAWDLInterface::publishWindowState(uint64_t now)
{
    const auto state = windowState(now);
    // Keep the reason stable across crossings between eligible/not-yet-due slots.
    const auto reason = state == WindowState::Eligible ? WindowState::Waiting : state;
    if (windowStatePublished && reason == lastWindowState)
        return;
    windowStatePublished = true;
    lastWindowState = reason;
    const char *labels[] = {"no schedule", "stale schedule", "no slots on this channel",
        "offset unresolved", "collecting samples", "low agreement", "window tracking", "window tracking"};
    setProperty("MtkAwdlWindowState", labels[unsigned(reason)]);
    IOLog("MTK AWDL: window state=%s agreement=%u/%u epochs=%u phaseReanchors=%u\n",
        labels[unsigned(reason)], windowEvidence.matches(), windowEvidence.samples,
        scheduleEpochs, phaseReanchors);
}

void MtkAWDLInterface::radioChanged(AirportItlwm *controller)
{
    refreshChannel(controller);
    if (activeChannel) scheduleDataPump(true);
    if (announcementTimer) announcementTimer->setTimeoutUS(1);
}

void MtkAWDLInterface::refreshChannel(AirportItlwm *controller)
{
    bool allowed = false;
    uint8_t home = 0;
    const uint8_t channel = controller->getAwdlChannel(allowed, &home, &transitionChannel);
    if (home || (visiting && channel == infraChannel)) {
        if (home && !visiting) homeAnnouncements = announcements;
        if (!home) announcements = homeAnnouncements;
        visiting = home != 0;
        const uint8_t next = allowed ? channel : 0;
        if (activeChannel != next) {
            activeChannel = next;
            setProperty("MtkAwdlActiveChannel", next, 32);
            if (visiting && next) {
                announcements = {};
                dataPause = {};
                visitLastSyncedAnnounceUS = 0;
                visitLastRxReplyUS = 0;
                visitRxReplyPendingUS = 0;
                visitAnnouncedSynced = false;
            }
        }
        awayProbe.noteRadioState(visiting, activeChannel);
        return;
    }
    visiting = false;
    infraAllowed = allowed;
    const bool infraChanged = infraChannel != channel;
    if (infraChanged) {
        infraChannel = channel;
        setProperty("MtkAwdlInfraChannel", channel, 32);
    }
    const uint8_t next = allowed ? channel : 0;
    if (next == activeChannel && !infraChanged)
        return;

    activeChannel = next;
    currentSessionPlan = {};
    currentSessionPolicy = {};
    awayProbe.reset();
    publishAwayProbeState();
    for (auto &entry : observedPeers)
        entry = PeerObservation{};
    for (unsigned slot = 0; slot < peerObservationLimit; ++slot) {
        char key[32];
        snprintf(key, sizeof(key), "MtkAwdlPeerCandidate%u", slot);
        removeProperty(key);
    }
    nextPeerReviewUS = 0;
    setProperty("MtkAwdlNativePeerMatched", false);
    peerSchedule.reset();
    dataPause = {};
    dataProbe = {};
    targetFrames = targetSchedules = 0;
    windowEvidence = {};
    scheduleEpochs = scheduleGaps = phaseReanchors = sequencesPreserved = 0;
    setProperty("MtkAwdlWindowSeqPreserved", sequencesPreserved, 32);
    memset(timingPeer, 0, sizeof(timingPeer));
    removeProperty("MtkAwdlTimingPeer");
    removeProperty("MtkAwdlAutoTimingPeer");
    setProperty("MtkAwdlPeerNameMatched", false);
    setProperty("MtkAwdlTargetFrames", UInt64(0), 32);
    removeProperty("MtkAwdlTargetRxChannel");
    verifiedAnnouncementsQueued = 0;
    MtkAwdl::AnnouncementCompletions counts;
    if (controller->readAwdlAnnouncementCompletions(counts))
        peerFirmwareBaseline = counts.verifiedServiceSent;
    announcements = {};
    setProperty("MtkAwdlActiveChannel", next, 32);
    removeProperty("MtkAwdlWindowPeerSequence");
    setProperty("MtkAwdlWindowRxSamples", UInt64(0), 32);
    setProperty("MtkAwdlWindowRxMatches", UInt64(0), 32);
    setProperty("MtkAwdlWindowChannelSlots", UInt64(0), 32);
    setProperty("MtkAwdlTargetSchedules", UInt64(0), 32);
    setProperty("MtkAwdlWindowAirDropPTRQueued", UInt64(0), 32);
    setProperty("MtkAwdlWindowAirDropPTRFirmwareSent", UInt64(0), 32);
    setProperty("MtkAwdlWindowCompletionLastUS", UInt64(0), 32);
    setProperty("MtkAwdlWindowCompletionMaxUS", UInt64(0), 32);
    IOLog("MTK AWDL: associated primary channel=%u, AWDL transmit channel=%u\n", channel, next);
}

void MtkAWDLInterface::postAwEnd()
{
    if (!openAwEndUS) return;
    struct AwEnd { uint32_t reserved, endTsfBE, flags, beacons, tail[6]; } event{};
    static_assert(APPLE80211_M_AWDL_AVAILABILITY_WINDOW_EXTENSIONS_END == 43 && sizeof(event) == 40 &&
        __builtin_offsetof(AwEnd, beacons) == 12, "Tahoe AW end layout");
    event.endTsfBE = htonl(uint32_t(openAwEndUS));
    event.beacons = uint32_t(infraElapsedUS / 102400);
    openAwEndUS = 0;
    setProperty("MtkAwdlAwEndPosted", ++awEndPosted, 32);
    postMessage(APPLE80211_M_AWDL_AVAILABILITY_WINDOW_EXTENSIONS_END, &event, sizeof(event), true);
}

bool MtkAWDLInterface::didTerminate(IOService *provider, IOOptionBits options, bool *defer)
{
    if (workLoop && awWindowTimer && provider && defer) {
        struct Request { IOService *provider; IOOptionBits options; bool *defer; } request{provider, options, defer};
        workLoop->runAction([](OSObject *owner, void *arg, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<MtkAWDLInterface *>(owner);
            auto &r = *static_cast<Request *>(arg);
            self->windowStopping = true;
            if (auto *controller = OSDynamicCast(AirportItlwm, r.provider))
                controller->serviceAwdlSlots(nullptr);
            if (self->endProvider == r.provider) {
                *r.defer = true;
                return kIOReturnSuccess;
            }
            if (!self->openAwEndUS) return kIOReturnSuccess;
            if (!self->workLoop->onThread()) {
                self->postAwEnd();
            } else if (!self->endProvider && self->awWindowTimer->setTimeoutUS(0) == kIOReturnSuccess) {
                self->retain();
                r.provider->retain();
                self->endProvider = r.provider;
                self->endOptions = r.options;
                *r.defer = true;
            }
            return kIOReturnSuccess;
        }, this, &request);
        if (*defer) return true;
    }
    return IO80211AWDLProtocol::didTerminate(provider, options, defer);
}

void MtkAWDLInterface::dispatchAwWindow(OSObject *owner, IOTimerEventSource *source)
{
    auto *self = static_cast<MtkAWDLInterface *>(owner);
    if (self->endProvider && source == self->awWindowTimer && self->workLoop &&
        self->workLoop->inGate() && !self->workLoop->onThread()) {
        auto *provider = self->endProvider;
        self->endProvider = nullptr;
        self->postAwEnd();
        bool defer = false;
        self->IO80211AWDLProtocol::didTerminate(provider, self->endOptions, &defer);
        provider->release();
        self->release();
        return;
    }
    if (self->windowStopping || !self->nativeStarted || self->isInactive() ||
        source != self->awWindowTimer || !self->workLoop || !self->workLoop->inGate() ||
        self->workLoop->onThread()) return;
    constexpr uint64_t period = MtkAwdl::visitPeriodUS;
    constexpr uint64_t minimumInterval = period - 10240;
    const uint64_t now = clockUS();
    const uint64_t start = now - now % period;
    const uint64_t nextBoundary = start + period;
    const uint64_t lead = nextBoundary - MtkAwdl::visitLeadUS;
    const bool leadTick = now >= lead;
    source->setTimeoutUS(unsigned((leadTick ? nextBoundary : lead) - now));
    if (self->infraChannel && self->lastWindowSampleUS)
        self->infraElapsedUS += now - self->lastWindowSampleUS;
    self->lastWindowSampleUS = now;
    if (!self->configurationLock || !IOLockTryLock(self->configurationLock)) {
        source->setTimeoutUS(1000);
        return;
    }
    apple80211_awdl_sync_enabled enabled{};
    apple80211_awdl_sync_state sync{};
    apple80211_awdl_election_params election{};
    self->configuration.readSyncEnabled(&enabled);
    self->configuration.readSyncState(&sync);
    self->configuration.electionParams.read(&election);
    const auto generation = self->syncDisableGeneration;
    uint8_t slots[sizeof(self->visitSlots)];
    if (leadTick) memcpy(slots, self->visitSlots, sizeof(slots));
    const bool boost = MtkAwdl::discoveryBoostActive(
        self->visitSlots, self->infraChannel, self->lastCompletions.offchan2g,
        self->masterIndicationHasAirDropPtr, self->masterIndicationHasAirDrop);
    IOLockUnlock(self->configurationLock);
    if (leadTick) {
        if (auto *controller = OSDynamicCast(AirportItlwm, self->getProvider()))
            self->submitVisitPlan(controller, enabled.enabled ? slots : nullptr, boost, now);
    }
    const uint8_t channel = self->activeChannel ? self->activeChannel :
        self->visiting ? self->transitionChannel : 0;
    const bool ready = enabled.enabled && self->hardwareMacActive && channel;
    if (self->openAwEndUS && (!ready || now >= self->openAwEndUS ||
                              generation != self->observedDisableGeneration))
        self->postAwEnd();
    self->observedDisableGeneration = generation;
    if (!ready || self->windowStopping || !self->nativeStarted || self->isInactive()) return;
    if (leadTick) return;
    if (self->awStartPosted && start == self->lastAwStartUS) return;
    if (self->awStartPosted && now - self->lastAwPostUS < minimumInterval) {
        source->setTimeoutUS(unsigned(self->lastAwPostUS + minimumInterval - now));
        return;
    }
    const uint16_t number = uint16_t((start / period) * 4);
    struct AwStart {
        uint32_t number, state;
        uint8_t master[6], topMaster[6];
        uint32_t startTsfBE;
        apple80211_channel channel;
    } event = {};
    // 24H241 numbers this event 42; 25G332 numbers it 41. The record layout
    // is identical on both.
    static_assert((APPLE80211_M_AWDL_AVAILABILITY_WINDOW_START == 42 ||
        APPLE80211_M_AWDL_AVAILABILITY_WINDOW_START == 41) && sizeof(AwStart) == 36 &&
        __builtin_offsetof(AwStart, topMaster) == 14 && __builtin_offsetof(AwStart, startTsfBE) == 20 &&
        __builtin_offsetof(AwStart, channel) == 24, "AWDL availability-window-start event layout");
    constexpr uint8_t zero[6] = {};
    auto valid = [&](const uint8_t *mac) { return !(mac[0] & 1) && memcmp(mac, zero, 6); };
    const auto *local = reinterpret_cast<const uint8_t *>(&self->appliedHardwareMac);
    memcpy(event.master, valid(sync.address) ? sync.address : local, 6);
    memcpy(event.topMaster, valid(election.top_master) ? election.top_master : event.master, 6);
    event.number = number;
    event.state = 2;
    event.channel.version = APPLE80211_VERSION;
    event.channel.channel = channel;
    event.channel.flags = APPLE80211_C_FLAG_20MHZ |
        (channel <= 14 ? APPLE80211_C_FLAG_2GHZ : APPLE80211_C_FLAG_5GHZ);
    event.startTsfBE = htonl(uint32_t(start));
    self->openAwEndUS = start + period;
    self->lastAwStartUS = start;
    self->setProperty("MtkAwdlAwStartPosted", ++self->awStartPosted, 32);
    self->retain();
    self->lastAwPostUS = clockUS();
    self->postMessage(APPLE80211_M_AWDL_AVAILABILITY_WINDOW_START, &event, sizeof(event), true);
    self->release();
}

void MtkAWDLInterface::announcementTimerFired(OSObject *owner, IOTimerEventSource *timer)
{
    auto *interface = static_cast<MtkAWDLInterface *>(owner);
    if (interface->isInactive())
        return;
    auto *controller = OSDynamicCast(AirportItlwm, interface->getProvider());
    auto now = clockUS();
    if (controller && mtk_awdl_diagnostics_enabled()) {
        interface->refreshChannel(controller);
        interface->publishCompletions(controller);
        interface->syncIPv6State(controller);
        interface->syncHardwareMac(controller);
        interface->reviewPeers(now);
        interface->publishWindowState(now);
        now = clockUS();
        interface->syncInterfaceDataStats(now);
        interface->syncNeighbors(now);
        interface->drainDataCompletions();
        now = clockUS();
        if (interface->activeChannel) {
            if (interface->announcements.due(false, now))
                interface->sendAnnouncement(controller, now, false);
            if (interface->announcements.due(true, now))
                interface->sendAnnouncement(controller, now, true);
        }
        if (interface->ipv6Enabled) {
            interface->serviceData(controller, now);
            interface->drainDataCompletions();
            interface->resumeTxQueueIfNeeded();
        }
    }
    uint64_t delayUS = 20000;
    if (interface->nextPeerVisitUS > now && interface->nextPeerVisitUS - now < delayUS)
        delayUS = interface->nextPeerVisitUS - now;
    const uint64_t deadlines[] = {interface->announcements.psf, interface->announcements.mi};
    for (uint64_t due : deadlines)
        if (due > now && due - now < delayUS)
            delayUS = due - now;
    if (interface->windowEvidence.reliable() &&
        (interface->ipv6Enabled || interface->announcements.due(true, now))) {
        const auto next = interface->peerSchedule.usUntilPresentAw(
            now, false, ItlAWDL::kPeerCrossChannelStaleUS);
        if (next && next < delayUS)
            delayUS = next;
    } else if (interface->ipv6Enabled && interface->dataPause.paused &&
               interface->peerSchedule.timingUsable(now, false, ItlAWDL::kPeerCrossChannelStaleUS)) {
        const auto next = interface->peerSchedule.usUntilPresentAw(
            now, false, ItlAWDL::kPeerCrossChannelStaleUS);
        if (next && next < delayUS)
            delayUS = next;
    }
    if (interface->ipv6Enabled) {
        if ((interface->dataQueued && !interface->dataPause.paused) || interface->dataDoneCount ||
            interface->txQueueBackpressured)
            delayUS = min(delayUS, 300ULL);
        else if (delayUS > 2000)
            delayUS = 2000;
    }
    timer->setTimeoutUS(unsigned(delayUS < 300 ? 300 : delayUS));
}

void MtkAWDLInterface::sendAnnouncement(AirportItlwm *controller, uint64_t nowUS, bool useMI)
{
    if (!configurationLock)
        return;
    const uint64_t address = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    uint8_t source[6];
    memcpy(source, &address, sizeof(source));

    size_t length = 0;
    MtkAwdl::ServiceSummary services;
    apple80211_awdl_sync_enabled request = {};
    IOLockLock(configurationLock);
    configuration.readSyncEnabled(&request);
    // In OffChannelSession with allowHomeData == false (Strategy B AwayOnly, 2.4G->5G, or DFS),
    // keep home gaps 100% silent for infra Wi-Fi instead of transmitting contradictory PSF/MIF
    // frames whose TLV 18 marks home slots unavailable (0).
    if (!visiting && currentSessionPlan.policy.mode == MtkAwdl::SessionMode::OffChannelSession &&
        !currentSessionPlan.allowHomeData) {
        announcements.defer(useMI, nowUS, 50000);
        IOLockUnlock(configurationLock);
        return;
    }

    const auto state = windowState(nowUS);
    const bool inWindow = state == WindowState::Eligible;
    if (useMI && masterIndicationLength && state == WindowState::Waiting) {
        const auto delay = peerSchedule.usUntilPresentAw(nowUS, false, ItlAWDL::kPeerCrossChannelStaleUS);
        announcements.defer(true, nowUS, delay ? delay : 2000);
        if (++windowDeferred <= 4 || !(windowDeferred % 16))
            setProperty("MtkAwdlWindowDeferred", windowDeferred, 32);
        IOLockUnlock(configurationLock);
        return;
    }
    const auto *nativeTemplate = useMI ? masterIndication : configuration.frameTemplate();
    const size_t nativeLength = useMI ? masterIndicationLength : configuration.frameTemplateLength();
    if (!announcementEpochUS)
        announcementEpochUS = nowUS;
    MtkAwdl::AnnouncementTiming timing;
    timing.localEpochUS = announcementEpochUS;
    const uint8_t homeWidthMhz = lastCompletions.radioBw >= 40 ? lastCompletions.radioBw : 20;
    const uint8_t awayWidthMhz = lastCompletions.awayBw >= 40 ? lastCompletions.awayBw : 20;
    timing.channelWidthMhz = visiting ? awayWidthMhz : homeWidthMhz;
    const bool awayAirDropBoost = visiting &&
        MtkAwdl::discoveryBoostActive(visitSlots, infraChannel, lastCompletions.offchan2g,
                                      masterIndicationHasAirDropPtr, masterIndicationHasAirDrop);
    MtkAwdl::AwayMifTimingDecision awayMifTiming{};
    if (visiting) {
        timing.maxPeerAgeUS = MtkAwdl::awayScheduleFreshUS;
        const PeerObservation *awayPeer = nullptr;
        if (currentSessionPlan.policy.mode == MtkAwdl::SessionMode::OffChannelSession &&
            currentSessionPlan.hasOwner) {
            // Keep away announcements clock-locked to the active session owner instead of
            // letting an unrelated bystander on the same social channel hijack our election sync.
            const PeerObservation *ownerOnChan = nullptr;
            const PeerObservation *ownerGlobal = nullptr;
            for (const auto &entry : observedPeers) {
                if (!entry.frames || !currentSessionPlan.matchesOwner(entry.address))
                    continue;
                const bool freshSched = entry.lastScheduleUS && nowUS >= entry.lastScheduleUS &&
                    nowUS - entry.lastScheduleUS < MtkAwdl::awayScheduleFreshUS;
                const bool freshElec = entry.election.heardUS && nowUS >= entry.election.heardUS &&
                    nowUS - entry.election.heardUS < MtkAwdl::awayScheduleFreshUS;
                if (!freshSched && !freshElec)
                    continue;
                if (entry.channel == activeChannel) {
                    if (!ownerOnChan || entry.lastScheduleUS > ownerOnChan->lastScheduleUS)
                        ownerOnChan = &entry;
                } else if (freshSched && MtkAwdl::sequenceContains(entry.sync.channels, activeChannel)) {
                    if (!ownerGlobal || entry.lastScheduleUS > ownerGlobal->lastScheduleUS)
                        ownerGlobal = &entry;
                }
            }
            awayPeer = ownerOnChan ? ownerOnChan : ownerGlobal;
        }
        if (!awayPeer) {
            awayPeer = MtkAwdl::selectVisitAnnouncementPeer(
                observedPeers, activeChannel, source, lastCompletions.awayAck, heldVisit,
                nowUS, MtkAwdl::awayScheduleFreshUS);
        }
        if (!awayPeer && currentSessionPlan.policy.mode == MtkAwdl::SessionMode::OffChannelSession) {
            // We may arrive on the away social channel (e.g. 149) immediately after hearing
            // a dominant-social schedule on home (e.g. 157), before the first away Action RX.
            // Reuse that peer's global AWDL election & AW clock so our very first away PSF/MIF
            // is already synchronized with the peer's master and TSF phase.
            for (const auto &entry : observedPeers) {
                if (!entry.frames || !entry.lastScheduleUS ||
                    nowUS < entry.lastScheduleUS ||
                    nowUS - entry.lastScheduleUS >= MtkAwdl::awayScheduleFreshUS ||
                    !MtkAwdl::sequenceContains(entry.sync.channels, activeChannel))
                    continue;
                if (!awayPeer || entry.lastScheduleUS > awayPeer->lastScheduleUS)
                    awayPeer = &entry;
            }
        }
        if (awayPeer) {
            if (awayPeer->election.heardUS && nowUS >= awayPeer->election.heardUS &&
                nowUS - awayPeer->election.heardUS < MtkAwdl::awayScheduleFreshUS)
                timing.peer = &awayPeer->election;
            if (awayPeer->lastScheduleUS && nowUS >= awayPeer->lastScheduleUS &&
                nowUS - awayPeer->lastScheduleUS < MtkAwdl::awayScheduleFreshUS) {
                visitSchedule.assumeZero = true;
                visitSchedule.reset();
                visitSchedule.note(awayPeer->sync, awayPeer->lastScheduleUS, activeChannel);
                timing.clock = &visitSchedule;
                timing.sync = &awayPeer->sync;
            }
        }
        if (useMI && masterIndicationLength) {
            const bool rxReplyPending = visitRxReplyPendingUS &&
                nowUS >= visitRxReplyPendingUS &&
                nowUS - visitRxReplyPendingUS < MtkAwdl::awayRxReplyPendingWindowUS;
            awayMifTiming = MtkAwdl::evaluateAwayMifTiming(
                timing.clock, nowUS, awayAirDropBoost, rxReplyPending);
            if (!awayMifTiming.sendNow) {
                announcements.defer(true, nowUS, awayMifTiming.deferUS ? awayMifTiming.deferUS : 2000);
                if (++awayDeferredMif <= 8 || !(awayDeferredMif % 16))
                    setProperty("MtkAwdlAwayMifDeferred", awayDeferredMif, 32);
                IOLockUnlock(configurationLock);
                return;
            }
        }
        if (currentSessionPlan.tlv18.valid) {
            timing.tlv18 = &currentSessionPlan.tlv18;
        } else {
            const auto awayMode = currentSessionPlan.policy.awayTlv18;
            if (infraAllowed && infraChannel && infraChannel != activeChannel &&
                awayMode != MtkAwdl::AwayTlv18Mode::FullAway) {
                timing.homeChannel = infraChannel;
                timing.homeWidthMhz = homeWidthMhz;
                timing.awayTlv18 = awayMode;
            } else {
                timing.awayTlv18 = MtkAwdl::AwayTlv18Mode::FullAway;
            }
        }
    } else {
        const PeerObservation *latestSync = nullptr;
        for (const auto &entry : observedPeers) {
            if (!entry.frames || memcmp(entry.address, timingPeer, sizeof(timingPeer)))
                continue;
            if (entry.election.heardUS && (!timing.peer || entry.election.heardUS > timing.peer->heardUS))
                timing.peer = &entry.election;
            if (!entry.lastScheduleUS)
                continue;
            if (!latestSync || entry.lastScheduleUS > latestSync->lastScheduleUS)
                latestSync = &entry;
            if (entry.channel == activeChannel && entry.lastScheduleUS == peerSchedule.heardUS) {
                timing.clock = &peerSchedule;
                timing.sync = &entry.sync;
            }
        }
        if (!timing.sync && latestSync)
            timing.sync = &latestSync->sync;
        if ((!timing.clock || !timing.clock->fresh(nowUS)) && latestSync &&
            latestSync->lastScheduleUS && nowUS >= latestSync->lastScheduleUS &&
            nowUS - latestSync->lastScheduleUS < ItlAWDL::kPeerScheduleStaleUS) {
            // AWDL AW counter & TSF phase are global across channels; if the freshest
            // sync from timingPeer arrived on an away channel (e.g. 149), use it on home
            // so we never broadcast an unsynchronized local AW clock while following its master.
            visitSchedule.reset();
            visitSchedule.note(latestSync->sync, latestSync->lastScheduleUS, activeChannel);
            timing.clock = &visitSchedule;
            timing.sync = &latestSync->sync;
        }
        if (currentSessionPlan.tlv18.valid) {
            timing.tlv18 = &currentSessionPlan.tlv18;
        } else if (currentSessionPlan.policy.mode == MtkAwdl::SessionMode::Discovery) {
            const auto radio = buildRadioProfile();
            const uint8_t social5G = radio.preferredSocial5G();
            if (radio.homeAllowed && !radio.homeIs5GSocial() &&
                radio.offchanEnabled && radio.canVisitSocial(social5G)) {
                const uint8_t advertisedAwayWidth = lastCompletions.offchanNormalSwitch ?
                    (lastCompletions.peerMaxBw >= 80 ? 80 : lastCompletions.peerMaxBw >= 40 ? 40 : 20) : 20;
                timing.homeChannel = infraChannel;
                timing.homeWidthMhz = homeWidthMhz;
                timing.awayChannel = social5G;
                timing.awayWidthMhz = advertisedAwayWidth > awayWidthMhz ? advertisedAwayWidth : awayWidthMhz;
                timing.awayTlv18 = MtkAwdl::AwayTlv18Mode::MinimalSocialWithHome;
            }
        }
    }
    MtkAwdl::AdvertisedElection advertised;
    const bool ready = request.enabled && nativeLength;
    const bool built = ready && MtkAwdl::buildAnnouncement(source, activeChannel, announcementSequence, nowUS,
        nativeTemplate, nativeLength, announcementTLVs,
        sizeof(announcementTLVs), announcementFrame, sizeof(announcementFrame), &length, &services,
        useMI, timing, &advertised);
    IOLockUnlock(configurationLock);
    if (built && useMI && inWindow &&
        !peerSchedule.inPresentAwStart(clockUS(), 4500, false, ItlAWDL::kPeerCrossChannelStaleUS)) {
        announcements.defer(true, nowUS, 2000);
        if (++lateWindowBuilds <= 4 || !(lateWindowBuilds % 8))
            setProperty("MtkAwdlWindowHostLate", lateWindowBuilds, 32);
        return;
    }
    if (!ready) {
        announcements.attempted(useMI, nowUS, false);
        return;
    }

    const bool advertisesService = services.advertisesService();
    const bool verified = useMI && inWindow && services.airDropPtrs;
    const auto kind = verified ? MtkAwdl::TxKind::VerifiedService :
        advertisesService ? MtkAwdl::TxKind::Service : MtkAwdl::TxKind::Sync;
    const IOReturn result = built ? controller->transmitAwdlAnnouncement(
        announcementFrame, length, kind, activeChannel) : kIOReturnBadArgument;
    announcements.attempted(useMI, nowUS, result == kIOReturnBusy);
    if (result == kIOReturnSuccess && visiting && useMI) {
        if (awayMifTiming.deferUS)
            announcements.defer(true, nowUS, awayMifTiming.deferUS);
        if (awayMifTiming.rxReply) {
            visitRxReplyPendingUS = 0;
            if (++awayRxReplyMif <= 8 || !(awayRxReplyMif % 16))
                setProperty("MtkAwdlAwayRxReplyMif", awayRxReplyMif, 32);
        } else if (awayMifTiming.aligned) {
            if (++awayAlignedMif <= 8 || !(awayAlignedMif % 16))
                setProperty("MtkAwdlAwayAlignedMif", awayAlignedMif, 32);
        }
    }
    if (result == kIOReturnSuccess && visiting && timing.clock) {
        visitLastSyncedAnnounceUS = nowUS;
        visitAnnouncedSynced = true;
    }
    const uint32_t attempt = ++announcementAttempts;
    if (result == kIOReturnSuccess) {
        ++announcementsQueued;
        if (!advertisedElectionPublished || advertised.following != lastAdvertisedElection.following ||
            advertised.counter != lastAdvertisedElection.counter || advertised.hops != lastAdvertisedElection.hops ||
            memcmp(advertised.master, lastAdvertisedElection.master, sizeof(advertised.master))) {
            setProperty("MtkAwdlFollowingMaster", advertised.following);
            setProperty("MtkAwdlAdvertisedMetric", MtkAwdl::electionMetric, 32);
            setProperty("MtkAwdlAdvertisedRlfc", advertised.counter, 32);
            setProperty("MtkAwdlAdvertisedHopCount", advertised.hops, 32);
            lastAdvertisedElection = advertised;
            advertisedElectionPublished = true;
        }
        serviceAnnouncementsQueued += advertisesService;
        serviceRecordsQueued += services.records;
        auto &sent = useMI ? miSent : psfSent;
        setProperty(useMI ? "MtkAwdlMiSent" : "MtkAwdlPsfSent", ++sent, 32);
        setProperty(useMI ? "MtkAwdlMiLastEnqueueUS" : "MtkAwdlPsfLastEnqueueUS", clockUS(), 64);
        ++announcementSequence;
        if (verified)
            setProperty("MtkAwdlWindowAirDropPTRQueued", ++verifiedAnnouncementsQueued, 32);
        else if (useMI && services.airDropPtrs &&
                 (++untimedServiceQueued <= 4 || !(untimedServiceQueued % 8)))
            setProperty("MtkAwdlWindowUntimedPTRQueued", untimedServiceQueued, 32);
    }
    if (attempt <= 4 || !(attempt % 8) ||
        (result == kIOReturnSuccess && advertisesService && serviceAnnouncementsQueued == 1)) {
        setProperty("MtkAwdlTxAttempts", attempt, 32);
        setProperty("MtkAwdlTxQueued", announcementsQueued, 32);
        setProperty("MtkAwdlTxServiceQueued", serviceAnnouncementsQueued, 32);
        setProperty("MtkAwdlTxServiceRecordsQueued", serviceRecordsQueued, 32);
        setProperty("MtkAwdlTxLastResult", static_cast<UInt32>(result), 32);
    }
    if (attempt <= 4 || !(attempt & (attempt - 1)))
        IOLog("MTK AWDL: announcement channel=%u attempts=%u queued=%u serviceFrames=%u serviceTLVs=%u result=0x%x\n",
              activeChannel, attempt, announcementsQueued, serviceAnnouncementsQueued, serviceRecordsQueued,
              static_cast<UInt32>(result));
}

void MtkAWDLInterface::publishLLWSetup(const MtkAwdl::AnnouncementCompletions &counts)
{
    const auto now = clockUS();
    if (now - llwSetupPollUS < 500000 || !configurationLock || !IOLockTryLock(configurationLock))
        return;
    llwSetupPollUS = now;
    const auto &ba = counts.llwNegotiation;
    const auto &b = counts.llwBa;
    const uint32_t events = b.sent + b.accepted + b.rejected + b.timeout + b.activated +
        b.delRx + b.delTx + b.failed + b.actionOK + b.actionFail + b.aggregated +
        llwSetup.revision + ba.requests + ba.reports + ba.req7 + ba.resp7 + ba.del7;
    const auto state = b.state | (b.cleanup ? 0x80 : 0);
    if (llwSetupPublished == events && llwSetupActive == counts.peerBaRxActiveTidMask &&
        llwBaPublished == state) {
        IOLockUnlock(configurationLock);
        return;
    }
    llwSetupPublished = events;
    llwBaPublished = state;
    llwSetupActive = counts.peerBaRxActiveTidMask;
    const auto snapshot = llwSetup;
    IOLockUnlock(configurationLock);
    char text[512];
    snprintf(text, sizeof(text), "abi=%u get=%u set=%u enabled=%u reg=%u lastRegActive=%u",
        unsigned(llwParamsABI), snapshot.gets, snapshot.sets, unsigned(snapshot.enabled),
        snapshot.registrations, unsigned(snapshot.lastRegActive));
    setProperty("MtkLLWSetup",text);
    snprintf(text,sizeof(text),
        "txsAsk=%u txs=%u err=%u match=%u lateOrMismatch=%u expected=%u last=%u req7=%u resp7=%u del7=%u rxActive=0x%x "
        "askMs=%llu matchMs=%llu actionMs=%llu",
        ba.requests,ba.reports,ba.errors,ba.matched,ba.late,unsigned(ba.expected),unsigned(ba.last),
        ba.req7,ba.resp7,ba.del7,unsigned(counts.peerBaRxActiveTidMask),
        static_cast<unsigned long long>(ba.requestedUS/1000),static_cast<unsigned long long>(ba.matchedUS/1000),
        static_cast<unsigned long long>(ba.actionUS/1000));
    setProperty("MtkLLWNegotiation",text);
    snprintf(text,sizeof(text),
        "state=%u run=%u cleanup=%u sent=%u token=%u ssn=%u accepted=%u rejected=%u status=%u timeout=%u active=%u "
        "win=%u delRx=%u delTx=%u actionOK=%u actionFail=%u agg=%u failed=%u lastError=0x%x",
        unsigned(b.state),unsigned(b.run),unsigned(b.cleanup),b.sent,unsigned(b.token),unsigned(b.ssn),b.accepted,b.rejected,unsigned(b.status),
        b.timeout,b.activated,unsigned(b.window),b.delRx,b.delTx,b.actionOK,b.actionFail,b.aggregated,b.failed,b.lastError);
    setProperty("MtkLLWBa7",text);
}

void MtkAWDLInterface::resetPeerControl()
{
    peerCache.reset();
    unicastMI.reset();
    memset(llwBinding, 0, sizeof(llwBinding));
}

// The workloop serializes completions. Report them outside the configuration
// lock because IO80211 can issue another request synchronously.
void MtkAWDLInterface::servicePeerControl(AirportItlwm *controller,
                                          const MtkAwdl::AnnouncementCompletions &counts)
{
    auto &tx = unicastMI;
    if (windowStopping || (!peerCache.depth && !tx.pending && !tx.dirty && !peerCache.dirty))
        return;
    const auto now = clockUS();
    uint8_t status[7], event[0x1d0];
    if (tx.pending && tx.completion(now, counts, status)) {
        IO80211SkywalkInterface::reportDataPathEvents(0x45, status, sizeof(status), false);
    } else if (tx.pending && ipv6Enabled && hardwareMacActive && !visiting &&
               activeChannel >= 36 && activeChannel == infraChannel &&
               appliedHardwareMac == __atomic_load_n(&requestedMac, __ATOMIC_RELAXED) &&
               (currentSessionPlan.policy.mode != MtkAwdl::SessionMode::OffChannelSession ||
                currentSessionPlan.allowHomeData)) {
        auto *frame = tx.ready([&](const uint8_t *mac) {
            return !currentSessionPlan.hasOwner || currentSessionPlan.matchesOwner(mac);
        });
        if (frame) {
            const auto n = frame->build(reinterpret_cast<const uint8_t *>(&appliedHardwareMac),
                                        now, announcementFrame, sizeof(announcementFrame));
            const auto result = n ? controller->transmitAwdlAnnouncement(announcementFrame, n,
                MtkAwdl::TxKind::UnicastMI, activeChannel) : kIOReturnBadArgument;
            if (result == kIOReturnSuccess) tx.sent(*frame, counts.umiIssued + 1);
            else if (result != kIOReturnBusy && result != kIOReturnNotReady) {
                tx.lastError = uint32_t(result);
                ++tx.failed;
                tx.finish(*frame, false, status);
                IO80211SkywalkInterface::reportDataPathEvents(0x45, status, sizeof(status), false);
            }
        }
    }

    // getEnsembleUMIStatus can enter WAIT (1) before the unicast MI request
    // reaches the driver. This state belongs to the manager, so use it to
    // defer deletion only for the peer bound to LLW.
    if (peerCache.depth && peerCache.pop(event, [&](const uint8_t *mac) {
        if (tx.references(mac)) return true;
        if (memcmp(mac, llwBinding, 6)) return false;
        const auto *state = peerManagerState(this);
        uint32_t transaction = 0;
        if (state) memcpy(&transaction, state + 0x102ac, sizeof(transaction));
        return transaction == 1;
    })) {
        IO80211SkywalkInterface::reportDataPathEvents(0x33, event, sizeof(event), false);
    }

    char text[256];
    if (peerCache.dirty) {
        peerCache.dirty = false;
        snprintf(text, sizeof(text),
            "live=%u pending=%u add=%u del=%u refused=%u cancelled=%u",
            peerCache.live, peerCache.depth, peerCache.adds, peerCache.removes,
            peerCache.refused, peerCache.cancelled);
        setProperty("MtkAwdlPeerCache", text);
    }
    if (tx.dirty) {
        tx.dirty = false;
        snprintf(text, sizeof(text),
            "pending=%u submitted=%u ok=%u noAck=%u timeout=%u cancelled=%u "
            "invalid=%u refused=%u failed=%u lastError=0x%x",
            tx.pending, tx.submitted, tx.ok, tx.noAck, tx.expired, tx.cancelled,
            tx.invalid, tx.refused, tx.failed, tx.lastError);
        setProperty("MtkAwdlUnicastMI", text);
    }
}

void MtkAWDLInterface::publishCompletions(AirportItlwm *controller)
{
    MtkAwdl::AnnouncementCompletions counts;
    if (!controller->readAwdlAnnouncementCompletions(counts))
        return;
    if (peerControlEnabled) servicePeerControl(controller, counts);
    if (llwLock) publishLLWSetup(counts);
    if (llw) {
        const uint32_t events = llw->tx + llw->dropped + llw->rx + llwRadio + llwSkipped +
            counts.llwSent + counts.llwFailed + llwUnmatched + llwAudit.busy + llwAudit.notReady +
            llwAudit.flushed + llwAudit.detached;
        if (events != llwPublishedEvents) {
            const auto now = clockUS();
            if (now - llwPublishedUS >= 500000) {
                char stats[384];
                snprintf(stats, sizeof(stats),
                    "queued=%u txDrop=%u radio=%u appleTx=%u tid7=%u skipped=%u fwOK=%u fwFail=%u "
                    "snapRx=%u appleRx=%u unmatched=%u ht=%u delivered=%u rxDrop=%u",
                    llw->tx, llw->txDrop, llwRadio, llwApple, llwTid7, llwSkipped,
                    counts.llwSent, counts.llwFailed, llwSnapRx, llwAppleRx, llwUnmatched,
                    llwHT, llw->rx, llw->rxDrop);
                setProperty("MtkLLWAudio", stats);
                const auto &r = llw->rejects;
                snprintf(stats,sizeof(stats),
                    "total=%u detached=%u disabled=%u storage=%u full=%u shared=%u buffer=%u bounds=%u owner=%u type=%u ip=%u",
                    llw->txDrop,r.detached,r.disabled,r.storage,r.full,r.shared,r.buffer,r.bounds,r.owner,r.type,r.ip);
                setProperty("MtkLLWRejects",stats);
                const auto &d = llwAudit;
                snprintf(stats,sizeof(stats),
                    "total=%u owner=%u stale=%u both=%u short=%u source=%u destination=%u build=%u hal=%u "
                    "lastHal=0x%x maxUs=%llu busy=%u notReady=%u flushed=%u detached=%u",
                    llwSkipped,d.owner,d.stale,d.both,d.shortFrame,d.source,d.destination,d.build,d.hal,
                    d.lastError,static_cast<unsigned long long>(d.maxSkipUS),d.busy,d.notReady,d.flushed,d.detached);
                setProperty("MtkLLWSkips",stats);
                llwPublishedEvents = events;
                llwPublishedUS = now;
            }
        }
    }
    if (counts.peerWcidActive) {
        dataActivity.note(counts.peerMac, counts.peerLastDataAckUS);
        if (!visiting && !queuedUnicastPeer() && !timingPeerLockedBySession(counts.peerMac) &&
            (!lastCompletions.peerWcidActive ||
             memcmp(lastCompletions.peerMac, counts.peerMac, sizeof(counts.peerMac))))
            bindTimingPeer(counts.peerMac, clockUS());
    }
    serviceNativeKeepalives(controller, clockUS(), counts.unicastAcks);
    lastCompletions.awayAck = counts.awayAck;
    lastCompletions.offchan = counts.offchan;
    lastCompletions.offchan2g = counts.offchan2g;
    lastCompletions.visitsAvailable = counts.visitsAvailable;
    const bool regChanged = lastCompletions.ch149Allowed != counts.ch149Allowed ||
        lastCompletions.ch44Allowed != counts.ch44Allowed ||
        lastCompletions.ch6Allowed != counts.ch6Allowed;
    lastCompletions.ch149Allowed = counts.ch149Allowed;
    lastCompletions.ch44Allowed = counts.ch44Allowed;
    lastCompletions.ch6Allowed = counts.ch6Allowed;
    lastCompletions.radioBw = counts.radioBw;
    lastCompletions.awayBw = counts.awayBw;
    if (regChanged)
        serviceVisitPlan(controller);
    if (dataRxSeen != publishedDataRxSeen) {
        publishedDataRxSeen = dataRxSeen;
        setProperty("MtkAwdlIPv6RadioRx", dataRxSeen, 32);
        setProperty("MtkAwdlRxDataUnicast", dataRxUnicast, 32);
        setProperty("MtkAwdlRxDataMulticast", dataRxMulticast, 32);
    }
    if (dataRxDelivered != publishedDataRxDelivered) {
        publishedDataRxDelivered = dataRxDelivered;
        setProperty("MtkAwdlIPv6SkywalkDelivered", dataRxDelivered, 32);
    }
    if (dataOffered != publishedDataOffered) {
        publishedDataOffered = dataOffered;
        setProperty("MtkAwdlIPv6SkywalkAccepted", dataOffered, 32);
    }
    if (dataTxQueued != publishedDataTxQueued) {
        publishedDataTxQueued = dataTxQueued;
        setProperty("MtkAwdlIPv6RadioQueued", dataTxQueued, 32);
        setProperty("MtkAwdlIPv6UnicastQueued", dataAckQueued, 32);
    }
    if ((counts.sent == lastCompletions.sent && counts.failed == lastCompletions.failed &&
         counts.dataSent == lastCompletions.dataSent && counts.dataFailed == lastCompletions.dataFailed &&
         counts.txRateIdx == lastCompletions.txRateIdx &&
         counts.peerWcid == lastCompletions.peerWcid &&
         counts.peerWcidActive == lastCompletions.peerWcidActive &&
         counts.peerChannel == lastCompletions.peerChannel &&
         counts.peerTxAmsdu == lastCompletions.peerTxAmsdu &&
         counts.peerBaAmsdu == lastCompletions.peerBaAmsdu &&
         !memcmp(counts.peerMac, lastCompletions.peerMac, sizeof(counts.peerMac)) &&
         counts.peerWcidErrors == lastCompletions.peerWcidErrors &&
         counts.peerWcidEvicts == lastCompletions.peerWcidEvicts &&
         counts.peerWcidLastError == lastCompletions.peerWcidLastError &&
         counts.peerWcidFailStep == lastCompletions.peerWcidFailStep &&
         counts.peerBaState == lastCompletions.peerBaState &&
         counts.peerBaWinSize == lastCompletions.peerBaWinSize &&
         counts.peerBaReqSent == lastCompletions.peerBaReqSent &&
         counts.peerBaReqAcked == lastCompletions.peerBaReqAcked &&
         counts.peerBaReqFailed == lastCompletions.peerBaReqFailed &&
         counts.peerBaRxAny == lastCompletions.peerBaRxAny &&
         counts.peerBaRxRespSent == lastCompletions.peerBaRxRespSent &&
         counts.peerBaRxRespAcked == lastCompletions.peerBaRxRespAcked &&
         counts.peerBaRxRespFailed == lastCompletions.peerBaRxRespFailed &&
         counts.peerBaRxReq == lastCompletions.peerBaRxReq &&
         counts.peerTxStatus == lastCompletions.peerTxStatus &&
         counts.unicastLastFailStatus == lastCompletions.unicastLastFailStatus &&
         counts.peerTxSampleRequests == lastCompletions.peerTxSampleRequests &&
         counts.peerAggTxSent == lastCompletions.peerAggTxSent &&
         counts.peerAggTxFailed == lastCompletions.peerAggTxFailed &&
         counts.peerAggTxAway == lastCompletions.peerAggTxAway &&
         counts.peerAggTxHome == lastCompletions.peerAggTxHome &&
         counts.peerNonAggTxSent == lastCompletions.peerNonAggTxSent &&
         counts.peerNonAggTxFailed == lastCompletions.peerNonAggTxFailed &&
         counts.peerAggLastStatus == lastCompletions.peerAggLastStatus &&
         counts.bgScanDeferred == lastCompletions.bgScanDeferred &&
         counts.peerWtblProfile == lastCompletions.peerWtblProfile &&
         counts.peerMaxBw == lastCompletions.peerMaxBw &&
         counts.peerCapMask == lastCompletions.peerCapMask &&
         counts.peerMatchingSco == lastCompletions.peerMatchingSco &&
         counts.peerTwoStage == lastCompletions.peerTwoStage &&
         counts.peerBssConnected == lastCompletions.peerBssConnected &&
         counts.peerApRole == lastCompletions.peerApRole &&
         counts.peerRaFixed == lastCompletions.peerRaFixed &&
         counts.peerRaFixedStatus == lastCompletions.peerRaFixedStatus &&
         counts.peerTuneGen == lastCompletions.peerTuneGen &&
         counts.peerBaRxRejectFilter == lastCompletions.peerBaRxRejectFilter &&
         counts.peerBaRxRejectResponder == lastCompletions.peerBaRxRejectResponder &&
         counts.peerBaRxAwayDeclines == lastCompletions.peerBaRxAwayDeclines &&
         counts.peerReorderDrops == lastCompletions.peerReorderDrops &&
         counts.peerReorderTimeouts == lastCompletions.peerReorderTimeouts &&
         counts.offchanRxBa == lastCompletions.offchanRxBa &&
         counts.offchanNormalSwitch == lastCompletions.offchanNormalSwitch &&
         counts.rxBaDiag == lastCompletions.rxBaDiag &&
         counts.baTrace == lastCompletions.baTrace &&
         counts.bssHeReady == lastCompletions.bssHeReady &&
         counts.peerHeSeen == lastCompletions.peerHeSeen &&
         counts.peerHeActive == lastCompletions.peerHeActive &&
         counts.peerFixedBa == lastCompletions.peerFixedBa &&
         counts.peerRxBaEnabled == lastCompletions.peerRxBaEnabled &&
         counts.peerBaRxTidMask == lastCompletions.peerBaRxTidMask &&
         counts.peerBaRxActiveTidMask == lastCompletions.peerBaRxActiveTidMask &&
         counts.peerBaRxReconfigs == lastCompletions.peerBaRxReconfigs &&
         counts.peerBaRxOtherTid == lastCompletions.peerBaRxOtherTid &&
         counts.peerBw == lastCompletions.peerBw &&
         counts.radioBw == lastCompletions.radioBw &&
         counts.peerBaRxRejected == lastCompletions.peerBaRxRejected &&
         counts.peerBaRxLastStatus == lastCompletions.peerBaRxLastStatus &&
         counts.peerBaRespOk == lastCompletions.peerBaRespOk &&
         counts.peerBaDelba == lastCompletions.peerBaDelba &&
         counts.peerBaErrors == lastCompletions.peerBaErrors &&
         counts.peerBaLastError == lastCompletions.peerBaLastError))
        return;
    setProperty("MtkAwdlTxFirmwareSent", counts.sent, 32);
    setProperty("MtkAwdlTxFirmwareFailed", counts.failed, 32);
    setProperty("MtkAwdlTxFirmwareServiceSent", counts.serviceSent, 32);
    setProperty("MtkAwdlTxFirmwareServiceFailed", counts.serviceFailed, 32);
    setProperty("MtkAwdlTxFirmwareLastStatus", counts.lastStatus, 32);
    setProperty("MtkAwdlWindowAirDropPTRFirmwareSent", counts.verifiedServiceSent - peerFirmwareBaseline, 32);
    setProperty("MtkAwdlWindowCompletionLastUS", counts.verifiedCompletionLastUS, 32);
    setProperty("MtkAwdlWindowCompletionMaxUS", counts.verifiedCompletionMaxUS, 32);
    setProperty("MtkAwdlIPv6FirmwareSent", counts.dataSent, 32);
    setProperty("MtkAwdlIPv6UnicastFirmwareSent", counts.unicastReportedSent, 32);
    setProperty("MtkAwdlIPv6UnicastFirmwareFailed", counts.unicastReportedFailed, 32);
    setProperty("MtkAwdlIPv6UnicastLastStatus", counts.unicastLastFailStatus, 32);
    setProperty("MtkAwdlPeerTxSampleRequests", counts.peerTxSampleRequests, 32);
    setProperty("MtkAwdlPeerTxRawTxs", counts.peerTxStatus.raw, 32);
    setProperty("MtkAwdlPeerTxRawLastWcid", counts.peerTxStatus.lastRawWcid, 32);
    setProperty("MtkAwdlPeerTxRawLastPid", counts.peerTxStatus.lastRawPid, 32);
    setProperty("MtkAwdlPeerAggTxSent", counts.peerAggTxSent, 32);
    setProperty("MtkAwdlPeerAggTxFailed", counts.peerAggTxFailed, 32);
    setProperty("MtkAwdlPeerAggTxAway", counts.peerAggTxAway, 32);
    setProperty("MtkAwdlPeerAggTxHome", counts.peerAggTxHome, 32);
    setProperty("MtkAwdlPeerNonAggTxSent", counts.peerNonAggTxSent, 32);
    setProperty("MtkAwdlPeerNonAggTxFailed", counts.peerNonAggTxFailed, 32);
    setProperty("MtkAwdlPeerAggLastStatus", counts.peerAggLastStatus, 32);
    setProperty("MtkAwdlBgScanDeferred", counts.bgScanDeferred, 32);
    setProperty("MtkAwdlBssHeReady", counts.bssHeReady);
    setProperty("MtkAwdlPeerHeSeen", counts.peerHeSeen);
    setProperty("MtkAwdlPeerHeActive", counts.peerHeActive);
    setProperty("MtkAwdlPeerWtblProfile", counts.peerWtblProfile, 32);
    setProperty("MtkAwdlPeerMaxBw", counts.peerMaxBw, 32);
    setProperty("MtkAwdlPeerCapMask", counts.peerCapMask, 32);
    setProperty("MtkAwdlPeerMatchingSco", counts.peerMatchingSco);
    setProperty("MtkAwdlPeerTwoStage", counts.peerTwoStage);
    setProperty("MtkAwdlPeerBssConnected", counts.peerBssConnected);
    setProperty("MtkAwdlPeerApRole", counts.peerApRole);
    setProperty("MtkAwdlPeerRaFixed", counts.peerRaFixed, 32);
    setProperty("MtkAwdlPeerRaFixedStatus", UInt64(counts.peerRaFixedStatus), 64);
    setProperty("MtkAwdlPeerTuneGeneration", counts.peerTuneGen, 32);
    setProperty("MtkAwdlPeerBaRxRejectFilter", counts.peerBaRxRejectFilter, 32);
    setProperty("MtkAwdlPeerBaRxRejectResponder", counts.peerBaRxRejectResponder, 32);
    setProperty("MtkAwdlPeerBaRxAwayDeclines", counts.peerBaRxAwayDeclines, 32);
    setProperty("MtkAwdlOffchanRxBa", counts.offchanRxBa);
    setProperty("MtkAwdlOffchanNormalSwitch", counts.offchanNormalSwitch);
    setProperty("MtkAwdlPeerReorderDrops", counts.peerReorderDrops, 32);
    setProperty("MtkAwdlPeerReorderTimeouts", counts.peerReorderTimeouts, 32);
    {
        char rxBaSummary[192];
        const auto &d = counts.rxBaDiag;
        snprintf(rxBaSummary, sizeof(rxBaSummary),
            "qos=%u nonqos=%u amsdu=%u bar=%u in=%u ooo=%u old=%u dup=%u to=%u sn=%u head=%u q=%u",
            d.rxQos, d.rxNonQos, d.rxAmsdu, d.rxBar, d.inOrder, d.outOfOrder,
            d.dropOld, d.dropDup, d.timeouts, unsigned(d.lastSn), unsigned(d.head), unsigned(d.queued));
        setProperty("MtkAwdlRxBaStats", rxBaSummary);
    }
    if (counts.baTrace.gen != lastCompletions.baTrace.gen || !lastCompletions.baTrace.gen)
        setProperty("MtkAwdlBaTrace", counts.baTrace.text);
    setProperty("MtkAwdlIPv6FirmwareFailed", counts.dataFailed, 32);
    setProperty("MtkAwdlTxRateIdx", counts.txRateIdx, 32);
    setProperty("MtkAwdlPeerWcid", counts.peerWcid, 32);
    setProperty("MtkAwdlPeerWcidActive", counts.peerWcidActive);
    setProperty("MtkAwdlPeerChannel", counts.peerChannel, 32);
    setProperty("MtkAwdlPeerWcidErrors", counts.peerWcidErrors, 32);
    setProperty("MtkAwdlPeerWcidEvicts", counts.peerWcidEvicts, 32);
    {
        char peerMacStr[24];
        if (counts.peerWcidActive) {
            snprintf(peerMacStr, sizeof(peerMacStr), "%02x:%02x:%02x:%02x:%02x:%02x",
                     counts.peerMac[0], counts.peerMac[1], counts.peerMac[2],
                     counts.peerMac[3], counts.peerMac[4], counts.peerMac[5]);
            setProperty("MtkAwdlPeerWcidMac", peerMacStr);
        } else {
            setProperty("MtkAwdlPeerWcidMac", "none");
        }
    }
    setProperty("MtkAwdlPeerWcidLastError", UInt64(counts.peerWcidLastError), 64);
    setProperty("MtkAwdlPeerWcidFailStep", counts.peerWcidFailStep, 32);
    static const char *const baStates[] = {"idle", "requested", "active", "failed", "disabled"};
    setProperty("MtkAwdlPeerBaState", baStates[unsigned(counts.peerBaState)]);
    setProperty("MtkAwdlPeerBaWinSize", counts.peerBaWinSize, 32);
    setProperty("MtkAwdlPeerTxAmsdu", counts.peerTxAmsdu);
    setProperty("MtkAwdlPeerBaAmsdu", counts.peerBaAmsdu);
    setProperty("MtkAwdlPeerBaReqSent", counts.peerBaReqSent, 32);
    setProperty("MtkAwdlPeerBaReqAcked", counts.peerBaReqAcked, 32);
    setProperty("MtkAwdlPeerBaReqFailed", counts.peerBaReqFailed, 32);
    setProperty("MtkAwdlPeerBaRxAny", counts.peerBaRxAny, 32);
    setProperty("MtkAwdlPeerBaRxRespSent", counts.peerBaRxRespSent, 32);
    setProperty("MtkAwdlPeerBaRxRespAcked", counts.peerBaRxRespAcked, 32);
    setProperty("MtkAwdlPeerBaRxRespFailed", counts.peerBaRxRespFailed, 32);
    setProperty("MtkAwdlPeerBaRxReq", counts.peerBaRxReq, 32);
    setProperty("MtkAwdlPeerTxSampleBw", counts.peerTxStatus.bw, 32);
    setProperty("MtkAwdlPeerTxSampleRate", counts.peerTxStatus.rate, 32);
    setProperty("MtkAwdlPeerTxBaErrorSamples", counts.peerTxStatus.baErrors, 32);
    setProperty("MtkAwdlPeerTxAmpduSamples", counts.peerTxStatus.ampdu, 32);
    setProperty("MtkAwdlPeerTxSamples", counts.peerTxStatus.samples, 32);
    setProperty("MtkAwdlPeerFixedBa", counts.peerFixedBa);
    setProperty("MtkAwdlPeerRxBaEnabled", counts.peerRxBaEnabled);
    setProperty("MtkAwdlPeerBaRxTidMask", counts.peerBaRxTidMask, 32);
    setProperty("MtkAwdlPeerBaRxActiveTidMask", counts.peerBaRxActiveTidMask, 32);
    setProperty("MtkAwdlPeerBaRxReconfigs", counts.peerBaRxReconfigs, 32);
    setProperty("MtkAwdlPeerBaRxOtherTid", counts.peerBaRxOtherTid, 32);
    setProperty("MtkAwdlPeerBw", counts.peerBw, 32);
    setProperty("MtkAwdlPeerBaRxRejected", counts.peerBaRxRejected, 32);
    setProperty("MtkAwdlPeerBaRxLastStatus", counts.peerBaRxLastStatus, 32);
    setProperty("MtkAwdlPeerBaRespOk", counts.peerBaRespOk, 32);
    setProperty("MtkAwdlPeerBaDelba", counts.peerBaDelba, 32);
    setProperty("MtkAwdlPeerBaErrors", counts.peerBaErrors, 32);
    setProperty("MtkAwdlPeerBaLastError", UInt64(counts.peerBaLastError), 64);
    if (!lastCompletions.serviceSent && counts.serviceSent)
        IOLog("MTK AWDL: firmware reported first service announcement sent\n");
    lastCompletions = counts;
}

void MtkAWDLInterface::syncHardwareMac(AirportItlwm *controller)
{
    if (!controller || !nativeStarted || !workLoop || !workLoop->inGate())
        return;
    if (visiting) return;
    const bool radioUsable = activeChannel != 0 ||
        (infraChannel != 0 && !infraAllowed && lastCompletions.visitsAvailable);
    if (!radioUsable || !ipv6Enabled) {
        if (hardwareMacActive && controller->setAwdlMacAddress(nullptr, false) == kIOReturnSuccess) {
            hardwareMacActive = false;
            appliedHardwareMac = 0;
            setProperty("MtkAwdlDevActive", false);
        }
        return;
    }
    const uint64_t want = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    if (!want || (hardwareMacActive && appliedHardwareMac == want))
        return;
    uint8_t mac[6];
    memcpy(mac, &want, sizeof(mac));
    const IOReturn result = controller->setAwdlMacAddress(mac, true);
    setProperty("MtkAwdlDevUpdateResult", static_cast<UInt32>(result), 32);
    if (result == kIOReturnSuccess) {
        appliedHardwareMac = want;
        hardwareMacActive = true;
    } else {
        hardwareMacActive = false;
    }
    setProperty("MtkAwdlDevActive", hardwareMacActive);
}

MtkAwdl::MacRadioProfile MtkAWDLInterface::buildRadioProfile() const
{
    MtkAwdl::MacRadioProfile radio{};
    radio.homeChannel = infraChannel;
    radio.homeWidthMhz = lastCompletions.radioBw >= 40 ? lastCompletions.radioBw : 20;
    radio.homeAllowed = infraAllowed;
    radio.offchanEnabled = lastCompletions.offchan;
    radio.allow2GVisits = lastCompletions.offchan2g;
    radio.ch149Allowed = lastCompletions.ch149Allowed;
    radio.ch44Allowed = lastCompletions.ch44Allowed;
    radio.ch6Allowed = lastCompletions.ch6Allowed;
    return radio;
}

void MtkAWDLInterface::updateSessionState(const MtkAwdl::MacRadioProfile &radio,
                                          const MtkAwdl::SessionPlan &plan,
                                          uint64_t now)
{
    const auto &policy = plan.policy;
    const uint8_t social5G = radio.preferredSocial5G();
    const bool ownerSame = publishedHasOwner == plan.hasOwner &&
        (!plan.hasOwner || memcmp(publishedSessionOwner, plan.ownerMac, 6) == 0);
    if (sessionStatePublished &&
        publishedSessionMode == policy.mode &&
        publishedSessionChannel == policy.activeChannel &&
        publishedSessionWidth == policy.activeWidthMhz &&
        publishedSocial5G == social5G &&
        publishedAllowHomeData == plan.allowHomeData &&
        ownerSame)
        return;
    const auto prevMode = publishedSessionMode;
    const bool modeChanged = !sessionStatePublished || prevMode != policy.mode ||
        publishedSessionChannel != policy.activeChannel ||
        publishedSessionWidth != policy.activeWidthMhz;
    publishedSessionMode = policy.mode;
    publishedSessionChannel = policy.activeChannel;
    publishedSessionWidth = policy.activeWidthMhz;
    publishedSocial5G = social5G;
    publishedAllowHomeData = plan.allowHomeData;
    publishedHasOwner = plan.hasOwner;
    if (plan.hasOwner)
        memcpy(publishedSessionOwner, plan.ownerMac, 6);
    else
        memset(publishedSessionOwner, 0, sizeof(publishedSessionOwner));
    sessionStatePublished = true;
    char ownerBuf[24];
    if (plan.hasOwner) {
        snprintf(ownerBuf, sizeof(ownerBuf), "%02x:%02x:%02x:%02x:%02x:%02x",
                 plan.ownerMac[0], plan.ownerMac[1], plan.ownerMac[2],
                 plan.ownerMac[3], plan.ownerMac[4], plan.ownerMac[5]);
    } else {
        snprintf(ownerBuf, sizeof(ownerBuf), "none");
    }
    char state[224];
    snprintf(state, sizeof(state),
             "mode=%s ch=%u/%u homeData=%u home=%u/%u(%s) allowed=%u visits=%u soc5g=%u owner=%s",
             MtkAwdl::sessionModeName(policy.mode),
             unsigned(policy.activeChannel), unsigned(policy.activeWidthMhz),
             unsigned(plan.allowHomeData),
             unsigned(radio.homeChannel), unsigned(radio.homeWidthMhz),
             MtkAwdl::radioBandName(radio.band()), unsigned(radio.homeAllowed),
             unsigned(policy.allowOffchanVisits), unsigned(social5G), ownerBuf);
    setProperty("MtkAwdlSessionState", state);
    if (modeChanged) {
        const char *tag = policy.mode == MtkAwdl::SessionMode::HomeSession ? "HOME" :
            policy.mode == MtkAwdl::SessionMode::OffChannelSession ? "AWAY" :
            policy.mode == MtkAwdl::SessionMode::HomeOnly ? "ONLY" : "DISC";
        sessionTrace.log(now, tag, policy.activeChannel, policy.activeWidthMhz,
                         unsigned(plan.allowHomeData));
        setProperty("MtkAwdlSessionTrace", sessionTrace.text);
    }
}

void MtkAWDLInterface::publishAwayProbeState()
{
    const uint32_t events = awayProbe.probesStarted + awayProbe.probesConfirmedAway +
        awayProbe.probesFellBackHome + awayProbe.visitsObserved;
    if (awayProbePublished &&
        publishedAwayProbeStatus == awayProbe.status &&
        publishedAwayProbeCh == awayProbe.targetChannel &&
        publishedAwayProbeEvents == events)
        return;
    awayProbePublished = true;
    publishedAwayProbeStatus = awayProbe.status;
    publishedAwayProbeCh = awayProbe.targetChannel;
    publishedAwayProbeEvents = events;
    char peerBuf[24];
    if (awayProbe.status != MtkAwdl::AwayProbeStatus::Idle) {
        snprintf(peerBuf, sizeof(peerBuf), "%02x:%02x:%02x:%02x:%02x:%02x",
                 awayProbe.peerMac[0], awayProbe.peerMac[1], awayProbe.peerMac[2],
                 awayProbe.peerMac[3], awayProbe.peerMac[4], awayProbe.peerMac[5]);
    } else {
        snprintf(peerBuf, sizeof(peerBuf), "none");
    }
    char buf[160];
    snprintf(buf, sizeof(buf),
             "status=%s ch=%u peer=%s visits=%u started=%u away=%u fallback=%u",
             MtkAwdl::awayProbeStatusName(awayProbe.status),
             unsigned(awayProbe.targetChannel), peerBuf,
             awayProbe.visitsObserved, awayProbe.probesStarted,
             awayProbe.probesConfirmedAway, awayProbe.probesFellBackHome);
    setProperty("MtkAwdlAwayProbe", buf);
}

void MtkAWDLInterface::noteHomePreempt(uint8_t source, const uint8_t *mac, uint64_t ageUS,
                                       uint8_t awayCh, uint64_t now)
{
    const bool newEpisode = !sessionStatePublished ||
        publishedSessionMode != MtkAwdl::SessionMode::HomeSession;
    if (!newEpisode && lastHomeLockDiagUS && now >= lastHomeLockDiagUS &&
        now - lastHomeLockDiagUS < 250000ULL)
        return;
    lastHomeLockDiagUS = now;
    if (newEpisode)
        ++homeLockEpisodes;
    if (source == 1) ++homeLockByAck;
    else if (source == 2) ++homeLockByRx;
    else if (source == 3) ++homeLockByTxq;
    uint32_t drx = 0, drx1s = 0;
    if (mac) {
        for (const auto &entry : observedPeers) {
            if (entry.frames && entry.channel == infraChannel && !memcmp(entry.address, mac, 6)) {
                drx = entry.dataRxFrames;
                drx1s = entry.recentDataRx1s(now);
                break;
            }
        }
    }
    const char *srcName = source == 1 ? "ack" : source == 2 ? "rx" : source == 3 ? "txq" : "none";
    char buf[192];
    if (mac) {
        snprintf(buf, sizeof(buf),
                 "episodes=%u ack=%u rx=%u txq=%u last=%02x:%02x:%02x:%02x:%02x:%02x src=%s drx=%u drx1s=%u ageMs=%llu awayCh=%u",
                 homeLockEpisodes, homeLockByAck, homeLockByRx, homeLockByTxq,
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 srcName, drx, drx1s,
                 static_cast<unsigned long long>(ageUS / 1000), unsigned(awayCh));
    } else {
        snprintf(buf, sizeof(buf),
                 "episodes=%u ack=%u rx=%u txq=%u src=%s ageMs=%llu awayCh=%u",
                 homeLockEpisodes, homeLockByAck, homeLockByRx, homeLockByTxq,
                 srcName, static_cast<unsigned long long>(ageUS / 1000), unsigned(awayCh));
    }
    setProperty("MtkAwdlHomeLockDiag", buf);
}

void MtkAWDLInterface::submitVisitPlan(AirportItlwm *controller, const uint8_t *slots, bool boost, uint64_t now)
{
    nextPeerVisitUS = 0;
    if (!slots) {
        heldVisit = {};
        awayProbe.reset();
        publishAwayProbeState();
        controller->serviceAwdlSlots(nullptr);
        return;
    }
    if (urgentChannel && now < urgentUntil && dataQueued) {
        const auto &head = dataFrames[dataHead];
        if (head.heldForChannel == urgentChannel) {
            memcpy(heldVisit.address, head.bytes, sizeof(heldVisit.address));
            heldVisit.channel = urgentChannel;
            heldVisit.timeUS = head.queuedUS;
        }
    }
    const auto radio = buildRadioProfile();
    const uint8_t *preferredAwayOwner =
        (currentSessionPlan.policy.mode == MtkAwdl::SessionMode::OffChannelSession &&
         currentSessionPlan.hasOwner) ? currentSessionPlan.ownerMac : nullptr;
    const uint8_t *homeAckMac = (radio.homeAllowed && lastCompletions.peerWcidActive &&
        lastCompletions.peerChannel == infraChannel) ? lastCompletions.peerMac : nullptr;
    awayProbe.update(observedPeers, radio, homeAckMac, lastCompletions.peerLastDataAckUS,
                     lastCompletions.awayAck.address, lastCompletions.awayAck.channel,
                     lastCompletions.awayAck.timeUS, preferredAwayOwner, visiting,
                     activeChannel, now);
    MtkAwdl::VisitIntent intent{};
    bool homeSessionRecent = false;
    bool homeSessionLive = false;
    bool awayIdlePeerOnly = false;
    bool sawSparseHomeTrickle = false;
    bool hasHomeOwner = false;
    uint8_t homeOwnerMac[6] = {};
    uint32_t homeOwnerRate = 0;
    uint64_t homeOwnerAgeUS = UINT64_MAX;
    uint8_t homeLockSrc = 0;
    uint8_t homeLockMac[6] = {};
    uint64_t homeLockAgeUS = 0;
    const bool urgentAwayPending = urgentChannel && now < urgentUntil;
    // When an explicit held packet is waiting for an away channel, only let actively
    // transferring home traffic (<250 ms) block the visit; idle home keepalives must not
    // starve an outgoing AirDrop Accept/mDNS reply to an off-channel peer.
    const uint64_t homeYieldWindowUS = urgentAwayPending ? 250000ULL : MtkAwdl::sessionHomeYieldUS;
    auto considerHomeOwner = [&](const uint8_t *mac, uint32_t rate, uint64_t age) {
        if (!mac) return;
        const bool candActive = rate >= MtkAwdl::sessionActiveHomeRx1s;
        const bool curActive = homeOwnerRate >= MtkAwdl::sessionActiveHomeRx1s;
        if (!hasHomeOwner ||
            (candActive && !curActive) ||
            (candActive == curActive && (rate > homeOwnerRate || (rate == homeOwnerRate && age < homeOwnerAgeUS)))) {
            memcpy(homeOwnerMac, mac, 6);
            hasHomeOwner = true;
            homeOwnerRate = rate;
            homeOwnerAgeUS = age;
        }
    };
    if (radio.homeAllowed && lastCompletions.peerWcidActive &&
        lastCompletions.peerChannel == infraChannel &&
        lastCompletions.peerLastDataAckUS && now >= lastCompletions.peerLastDataAckUS &&
        now - lastCompletions.peerLastDataAckUS < MtkAwdl::sessionHomeGraceUS) {
        const auto cls = MtkAwdl::classifyPeer(observedPeers, lastCompletions.peerMac, radio, now, &awayProbe);
        const bool sparseTrickle = cls.sparseHome && cls.homeDataRx1s < MtkAwdl::sessionActiveHomeRx1s;
        if (cls.isSameChannel() && !sparseTrickle) {
            const uint64_t age = now - lastCompletions.peerLastDataAckUS;
            homeSessionRecent = true;
            considerHomeOwner(lastCompletions.peerMac, cls.homeDataRx1s, age);
            if (age < homeYieldWindowUS) {
                homeSessionLive = true;
                homeLockSrc = 1;
                memcpy(homeLockMac, lastCompletions.peerMac, sizeof(homeLockMac));
                homeLockAgeUS = age;
            }
        } else if (sparseTrickle) {
            sawSparseHomeTrickle = true;
        }
    }
    for (const auto &entry : observedPeers) {
        if (!entry.frames || !entry.channel)
            continue;
        const auto cls = MtkAwdl::classifyPeer(observedPeers, entry.address, radio, now, &awayProbe);
        if (radio.homeAllowed && entry.channel == infraChannel &&
            entry.lastDataRxUS && now >= entry.lastDataRxUS &&
            now - entry.lastDataRxUS < MtkAwdl::sessionHomeGraceUS) {
            const uint32_t rx1s = MtkAwdl::observationRecentDataRx1s(entry, now);
            const bool sparseTrickle = cls.sparseHome && rx1s < MtkAwdl::sessionActiveHomeRx1s;
            if (cls.isSameChannel() && !sparseTrickle) {
                const uint64_t age = now - entry.lastDataRxUS;
                homeSessionRecent = true;
                considerHomeOwner(entry.address, rx1s, age);
                if (age < homeYieldWindowUS) {
                    if (!homeLockSrc || age < homeLockAgeUS) {
                        homeLockSrc = 2;
                        memcpy(homeLockMac, entry.address, sizeof(homeLockMac));
                        homeLockAgeUS = age;
                    }
                    homeSessionLive = true;
                }
            } else if (sparseTrickle) {
                sawSparseHomeTrickle = true;
            }
        }
        if (cls.isOffChannel())
            awayIdlePeerOnly = true;
    }
    if (!homeSessionLive && radio.homeAllowed && !visiting && dataQueued) {
        if (const auto *dst = queuedUnicastPeer()) {
            const auto cls = MtkAwdl::classifyPeer(observedPeers, dst, radio, now, &awayProbe);
            const bool sparseTrickle = cls.sparseHome && cls.homeDataRx1s < MtkAwdl::sessionActiveHomeRx1s;
            if (cls.isSameChannel() && !sparseTrickle) {
                homeSessionRecent = homeSessionLive = true;
                considerHomeOwner(dst, cls.homeDataRx1s, 0);
                homeLockSrc = 3;
                memcpy(homeLockMac, dst, sizeof(homeLockMac));
                homeLockAgeUS = 0;
            } else if (sparseTrickle) {
                sawSparseHomeTrickle = true;
            }
        }
    }
    const auto peer = MtkAwdl::activeVisitPeer(observedPeers, radio,
                                               lastCompletions.awayAck, heldVisit, now,
                                               preferredAwayOwner, &awayProbe);
    if (peer.mask) {
        const auto lead = MtkAwdl::visitEntryLead(0, infraChannel, peer.channel);
        nextPeerVisitUS = peer.nextRun(now, lead).enterUS;
    }
    const bool urgentIsUnicast = urgentChannel && now < urgentUntil &&
        (!dataQueued || !(dataFrames[dataHead].bytes[0] & 1));
    const bool awaySessionActive = peer.mask != 0 || urgentIsUnicast;
    const bool homeSessionActive = awaySessionActive ? homeSessionLive : homeSessionRecent;
    const uint8_t awayTarget = peer.mask ? peer.channel : (urgentIsUnicast ? urgentChannel : 0);
    const uint8_t awayTargetWidth = peer.mask ? peer.widthMhz : 20;
    const uint8_t *awayPeerSync = peer.mask ? peer.channels : nullptr;
    if (!awayPeerSync && awaySessionActive && awayTarget && heldVisit.channel == awayTarget) {
        uint64_t bestUS = 0;
        for (const auto &entry : observedPeers) {
            if (!entry.frames || !entry.lastScheduleUS ||
                memcmp(entry.address, heldVisit.address, 6) ||
                now < entry.lastScheduleUS ||
                now - entry.lastScheduleUS >= MtkAwdl::sessionPeerFreshUS ||
                !MtkAwdl::sequenceContains(entry.sync.channels, awayTarget))
                continue;
            if (entry.lastScheduleUS > bestUS) {
                bestUS = entry.lastScheduleUS;
                awayPeerSync = entry.sync.channels;
            }
        }
    }
    const uint8_t *awayOwnerMac = peer.mask ? peer.address :
        (urgentIsUnicast && heldVisit.channel == awayTarget ? heldVisit.address :
         (urgentIsUnicast ? queuedUnicastPeer() : nullptr));
    const uint8_t *sessionOwner = homeSessionActive ? (hasHomeOwner ? homeOwnerMac : nullptr) :
        (awaySessionActive ? awayOwnerMac : nullptr);
    currentSessionPlan = MtkAwdl::buildSessionPlan(
        radio, homeSessionActive, awaySessionActive, awayTarget, awayIdlePeerOnly,
        awayTargetWidth, awayPeerSync, sessionOwner);
    // When home has no genuine session (only sparse low-power trickle keepalives) or an urgent
    // away frame is waiting, keep HAL's homeBusyUntil from secretly suppressing social visits.
    if (currentSessionPlan.policy.mode == MtkAwdl::SessionMode::Discovery &&
        !homeSessionRecent && (sawSparseHomeTrickle || urgentAwayPending))
        currentSessionPlan.suppressHomeBusyBlock = true;
    currentSessionPolicy = currentSessionPlan.policy;
    if (currentSessionPlan.hasOwner && autoTimingAllowed() &&
        memcmp(timingPeer, currentSessionPlan.ownerMac, sizeof(timingPeer)) != 0)
        bindTimingPeer(currentSessionPlan.ownerMac, now);
    if (radio.homeAllowed && homeSessionActive && awaySessionActive && homeLockSrc)
        noteHomePreempt(homeLockSrc, homeLockMac, homeLockAgeUS, awayTarget, now);
    intent.peer = peer;
    intent.urgentUntil = urgentUntil;
    intent.urgentChannel = urgentChannel;
    intent.discoveryBoost = boost;
    intent.sessionMode = currentSessionPlan.policy.mode;
    intent.dataChannel = currentSessionPlan.dataChannel;
    intent.dataWidthMhz = currentSessionPlan.dataWidthMhz;
    intent.allowHomeData = currentSessionPlan.allowHomeData;
    intent.minHomeGapMs = currentSessionPlan.minHomeGapMs;
    intent.suppressHomeBusyBlock = currentSessionPlan.suppressHomeBusyBlock;
    intent.hasOwner = currentSessionPlan.hasOwner;
    if (currentSessionPlan.hasOwner)
        memcpy(intent.ownerMac, currentSessionPlan.ownerMac, sizeof(intent.ownerMac));
    updateSessionState(radio, currentSessionPlan, now);
    publishAwayProbeState();
    controller->serviceAwdlSlots(slots, &intent);
}

bool MtkAWDLInterface::serviceVisitPlan(AirportItlwm *controller)
{
    apple80211_awdl_sync_enabled request = {};
    IOLockLock(configurationLock);
    configuration.readSyncEnabled(&request);
    uint8_t slots[sizeof(visitSlots)];
    memcpy(slots, visitSlots, sizeof(slots));
    const bool boost = MtkAwdl::discoveryBoostActive(
        slots, infraChannel, lastCompletions.offchan2g,
        masterIndicationHasAirDropPtr, masterIndicationHasAirDrop,
        lastCompletions.ch149Allowed);
    IOLockUnlock(configurationLock);
    submitVisitPlan(controller, request.enabled && !windowStopping ? slots : nullptr, boost, clockUS());
    return request.enabled;
}

void MtkAWDLInterface::syncIPv6State(AirportItlwm *controller)
{
    if (!controller || !nativeStarted || !configurationLock || !workLoop || !workLoop->inGate())
        return;
    const bool enabled = serviceVisitPlan(controller);
    const bool radioUsable = activeChannel != 0 || visiting ||
        (infraChannel != 0 && !infraAllowed && lastCompletions.visitsAvailable);
    const bool want = dataLinkGrace.shouldRun(radioUsable, enabled, ipv6Enabled, clockUS());
    if (want && !ipv6Enabled) {
        if (!dataFrames)
            dataFrames = static_cast<DataFrame *>(IOMalloc(sizeof(DataFrame) * dataCapacity));
        if (!dataFrames)
            return;
        ipv6Enabled = true;
        txQueueBackpressured = false;
        nextNdpSyncUS = 0;
        for (auto *q : queues)
            if (q)
                q->enable();
        setProperty("MtkAwdlIPv6Enabled", true);
        setProperty("MtkAwdlAutoIPv6", true);
        setProperty("MtkAwdlQueuesEnabled", true);
        setRunningState(true);
        reportLinkStatus(3, 0x80);
        (void)itlReportLinkQuality(this, 100);
        (void)itlReportDataBandwidths(this, 300000000ULL, 300000000ULL, 150000000ULL, 150000000ULL);
        if (queues[0])
            (void)itlTxRequestDequeue(queues[0], nullptr, 1);
        IOLog("MTK AWDL: enabled Skywalk queues and IPv6 data plane on channel=%u\n", activeChannel);
    } else if (!want && ipv6Enabled) {
        ipv6Enabled = false;
        txQueueBackpressured = false;
        dataActivity = {};
        dataPause = {};
        dataRejected += dataQueued;
        dataQueued = 0;
        llwAudit.flushed += llwQueued;
        llwQueued = 0;
        llwFlows.clear();
        urgentChannel = 0;
        urgentUntil = 0;
        heldVisit = {};
        awayProbe.reset();
        publishAwayProbeState();
        drainDataCompletions();
        for (auto *q : queues)
            if (q)
                q->disable();
        reportLinkStatus(1, 0);
        (void)itlReportLinkQuality(this, 0);
        setRunningState(false);
        setProperty("MtkAwdlDataLinkDowns", ++dataLinkDowns, 32);
        setProperty("MtkAwdlDataLinkDownReason", enabled ? "radio unavailable" : "sync disabled");
        IOLog("MTK AWDL: IPv6 link down channel=%u sync=%u\n", activeChannel, enabled);
        setProperty("MtkAwdlIPv6Enabled", false);
        setProperty("MtkAwdlQueuesEnabled", false);
    }
}

IOReturn MtkAWDLInterface::enableIPv6(AirportItlwm *controller)
{
    if (!nativeStarted || !workLoop || !workLoop->inGate() || isInactive())
        return kIOReturnNotReady;
    refreshChannel(controller);
    if (!activeChannel)
        return kIOReturnNotReady;
    if (ipv6Enabled)
        return kIOReturnSuccess;
    if (!dataFrames)
        dataFrames = static_cast<DataFrame *>(IOMalloc(sizeof(DataFrame) * dataCapacity));
    if (!dataFrames)
        return kIOReturnNoMemory;

    ipv6Enabled = true;
    txQueueBackpressured = false;
    for (auto *q : queues)
        if (q)
            q->enable();
    setProperty("MtkAwdlIPv6Enabled", true);
    setProperty("MtkAwdlQueuesEnabled", true);
    setRunningState(true);
    reportLinkStatus(3, 0x80);
    (void)itlReportLinkQuality(this, 100);
    (void)itlReportDataBandwidths(this, 300000000ULL, 300000000ULL, 150000000ULL, 150000000ULL);
    if (queues[0])
        (void)itlTxRequestDequeue(queues[0], nullptr, 1);
    syncHardwareMac(controller);
    nextNdpSyncUS = 0;
    syncNeighbors(clockUS());
    return kIOReturnSuccess;
}

void MtkAWDLInterface::syncInterfaceDataStats(uint64_t nowUS)
{
    if (!nativeStarted || !workLoop || !workLoop->inGate() || isInactive())
        return;
    if (lastInterfaceStatsSyncUS && nowUS >= lastInterfaceStatsSyncUS &&
        nowUS - lastInterfaceStatsSyncUS < 100000ULL)
        return;
    const uint64_t txUcast = lastCompletions.unicastReportedSent;
    const uint64_t txMcast = dataTxQueued > dataAckQueued ? uint64_t(dataTxQueued - dataAckQueued) : 0;
    const uint64_t rxUcast = dataRxDeliveredUnicast;
    const uint64_t rxMcast = dataRxMulticast;
    if (txQueueStalls != publishedTxQueueStalls) {
        publishedTxQueueStalls = txQueueStalls;
        setProperty("MtkAwdlTxQueueStalls", publishedTxQueueStalls, 32);
    }
    if (txQueueWakeups != publishedTxQueueWakeups) {
        publishedTxQueueWakeups = txQueueWakeups;
        setProperty("MtkAwdlTxQueueWakeups", publishedTxQueueWakeups, 32);
    }
    if (txUcast == reportedTxUnicast && txMcast == reportedTxMulticast &&
        rxUcast == reportedRxUnicast && rxMcast == reportedRxMulticast)
        return;
    struct AwdlInterfaceDataStats {
        uint32_t version;
        uint32_t reserved0;
        uint64_t txUnicast;
        uint64_t txMulticast;
        uint64_t rxUnicast;
        uint64_t rxMulticast;
        uint8_t tail[0x680 - 0x28];
    };
    static_assert(sizeof(AwdlInterfaceDataStats) == sizeof(interfaceDataStatsBuf) &&
        __builtin_offsetof(AwdlInterfaceDataStats, txUnicast) == 0x08 &&
        __builtin_offsetof(AwdlInterfaceDataStats, txMulticast) == 0x10 &&
        __builtin_offsetof(AwdlInterfaceDataStats, rxUnicast) == 0x18 &&
        __builtin_offsetof(AwdlInterfaceDataStats, rxMulticast) == 0x20,
        "Tahoe apple80211_data_path_interface_stats layout");
    memset(interfaceDataStatsBuf, 0, sizeof(interfaceDataStatsBuf));
    auto *stats = reinterpret_cast<AwdlInterfaceDataStats *>(interfaceDataStatsBuf);
    stats->version = APPLE80211_VERSION;
    stats->txUnicast = txUcast;
    stats->txMulticast = txMcast;
    stats->rxUnicast = rxUcast;
    stats->rxMulticast = rxMcast;
    (void)nativeUpdateInterfaceDataStats(this, stats);
    // Keep IO80211AWDLPeerManager::monitorAWDLState link-activity timestamps
    // fresh while unicast traffic flows over our Skywalk data path; otherwise
    // monitorAWDLState sees tx_idle_time/rx_idle_time grow monotonically and
    // disables awdl0 once Bonjour discovery stops (~36 s into a transfer).
    if (txUcast > reportedTxUnicast || rxUcast > reportedRxUnicast) {
        auto *manager = nativePeerManager(this);
        if (manager && strcmp(manager->getMetaClass()->getClassName(), "IO80211AWDLPeerManager") == 0) {
            const uint64_t absNow = mach_absolute_time();
            if (txUcast > reportedTxUnicast)
                nativeSetLastUnicastTxLinkActivity(manager, absNow);
            if (rxUcast > reportedRxUnicast)
                nativeSetLastUnicastRxLinkActivity(manager, absNow);
        }
    }
    reportedTxUnicast = txUcast;
    reportedTxMulticast = txMcast;
    reportedRxUnicast = rxUcast;
    reportedRxMulticast = rxMcast;
    lastInterfaceStatsSyncUS = nowUS;
}

void MtkAWDLInterface::syncNeighbors(uint64_t nowUS)
{
    if (!nativeStarted || (!ipv6Enabled && nextNdpSyncUS == UINT64_MAX))
        return;
    if (ipv6Enabled && nowUS < nextNdpSyncUS)
        return;
    uint16_t dataPeers = 0;

    uint8_t macs[MtkAwdlNdp::kMaxPeers][6] = {};
    size_t count = 0;
    constexpr uint8_t zero[6] = {};

    const auto addPeer = [&](const uint8_t *mac, bool activeData) {
        for (size_t i = 0; i < count; ++i)
            if (!memcmp(macs[i], mac, 6))
                return;
        if (count < MtkAwdlNdp::kMaxPeers) {
            if (activeData)
                dataPeers |= 1u << count;
            memcpy(macs[count++], mac, 6);
        }
    };
    if (ipv6Enabled) {
        for (const auto &peer : dataActivity.entries)
            if (peer.recent(nowUS, MtkAwdl::RecentDataPeers::routeGraceUS))
                addPeer(peer.mac, true);
        if (memcmp(timingPeer, zero, sizeof(timingPeer)))
            addPeer(timingPeer, false);
        for (const auto &entry : observedPeers)
            if (entry.frames && nowUS >= entry.lastFrameUS &&
                nowUS - entry.lastFrameUS < ItlAWDL::kPeerScheduleStaleUS)
                addPeer(entry.address, false);
    }

    nextNdpSyncUS = ipv6Enabled ? nowUS + 1000000ULL : UINT64_MAX;
    neighbors.updateDesiredState(ipv6Enabled, nowUS * 1000ULL, macs, count, dataPeers);
    const auto st = neighbors.snapshotStats();
    setProperty("MtkAwdlNdpEnabled", st.enabled);
    setProperty("MtkAwdlNdpRouteOwned", st.routeOwned);
    setProperty("MtkAwdlNdpNeighbors", st.activeNeighbors, 32);
    setProperty("MtkAwdlNdpRouteAdds", st.routeAdds, 32);
    setProperty("MtkAwdlNdpNeighborAdds", st.neighborAdds, 32);
    setProperty("MtkAwdlNdpReasserts", st.reasserts, 32);
    setProperty("MtkAwdlNdpErrors", st.errors, 32);
}

UInt32 MtkAWDLInterface::acceptTransmit(OSObject *owner, IOSkywalkTxSubmissionQueue *,
                                      IOSkywalkPacket *const *packets, UInt32 count, void *)
{
    auto *self = static_cast<MtkAWDLInterface *>(owner);
    if (!self->workLoop || !self->workLoop->inGate() || !packets)
        return 0;
    if (!self->ipv6Enabled) {
        self->txQueueBackpressured = true;
        return 0;
    }
    unsigned accepted = 0;
    const auto now = clockUS();
    for (; accepted < count && self->dataDoneCount + self->dataCompletingCount < dataDoneCapacity &&
           self->dataQueued < dataCapacity; ++accepted) {
        if (!packets[accepted])
            break;
        auto *packet = reinterpret_cast<ItlSkywalkPacketView *>(packets[accepted]);
        const auto length = packet->getDataLength();
        const auto offset = itlPacketGetDataOffset(packet);
        const auto *base = reinterpret_cast<const uint8_t *>(packet->getDataVirtualAddress());
        const bool valid = packet->getPacketBufferCount() == 1 && base && offset < 2048 &&
            length <= 2048U - offset && length >= 54 && length <= MtkAwdl::ethernetMax;
        if (valid) {
            auto &slot = self->dataFrames[(self->dataHead + self->dataQueued) % dataCapacity];
            slot.lowLatency = false;
            slot.queuedUS = now;
            slot.heldForChannel = 0;
            slot.length = uint16_t(length);
            memcpy(slot.bytes, base + offset, length);
            ++self->dataQueued;
        } else {
            ++self->dataRejected;
        }
        self->dataDone[self->dataDoneCount++] = packets[accepted];
    }
    if (accepted) {
        self->dataOffered += accepted;
        if (self->dataOffered <= 4 || (self->dataOffered / 64 != (self->dataOffered - accepted) / 64))
            self->setProperty("MtkAwdlIPv6SkywalkAccepted", self->dataOffered, 32);
        // When the 1 us dataPump timer is available, return from acceptTransmit()
        // immediately so dataPumpFired() can call drainDataCompletions() and
        // release Skywalk txPool packets BEFORE serviceData() runs HAL/DMA TX.
        if (!self->dataPump && !self->dataPumping && self->activeChannel && self->dataQueued &&
            !self->dataPause.paused) {
            if (auto *controller = OSDynamicCast(AirportItlwm, self->getProvider())) {
                self->dataPumping = true;
                self->serviceData(controller, clockUS());
                self->dataPumping = false;
            }
        }
        self->scheduleDataPump();
    }
    if (accepted < count) {
        if (!self->txQueueBackpressured) {
            self->txQueueBackpressured = true;
            ++self->txQueueStalls;
            if (self->txQueueStalls <= 8 || !(self->txQueueStalls % 32)) {
                self->publishedTxQueueStalls = self->txQueueStalls;
                self->setProperty("MtkAwdlTxQueueStalls", self->txQueueStalls, 32);
            }
        }
        self->scheduleDataPump();
    }
    return accepted;
}

void MtkAWDLInterface::resumeTxQueueIfNeeded()
{
    if (!ipv6Enabled || !txQueueBackpressured || !queues[0] || isInactive())
        return;
    if (dataQueued >= dataCapacity || dataDoneCount + dataCompletingCount >= dataDoneCapacity)
        return;
    txQueueBackpressured = false;
    if (itlTxRequestDequeue(queues[0], nullptr, 1) == kIOReturnSuccess) {
        ++txQueueWakeups;
        if (txQueueWakeups <= 8 || !(txQueueWakeups % 32)) {
            publishedTxQueueWakeups = txQueueWakeups;
            setProperty("MtkAwdlTxQueueWakeups", txQueueWakeups, 32);
        }
    } else {
        txQueueBackpressured = true;
    }
}

void MtkAWDLInterface::scheduleDataPump(bool channelChanged)
{
    if (!ipv6Enabled || (!dataDoneCount && !txQueueBackpressured &&
        (!activeChannel || !dataQueued || (dataPause.paused && !channelChanged))) ||
        isInactive())
        return;
    if (!dataPump) {
        if (announcementTimer)
            announcementTimer->setTimeoutUS(300);
    } else if (!dataPumpPending || channelChanged) {
        dataPumpPending = true;
        dataPump->setTimeoutUS(1);
    }
}

void MtkAWDLInterface::onTxCompleted(AirportItlwm *controller)
{
    if (!controller || !ipv6Enabled || isInactive() || dataPumping ||
        !workLoop || !workLoop->inGate()) {
        scheduleDataPump();
        return;
    }
    if (!dataDoneCount && !txQueueBackpressured && (!activeChannel || !dataQueued || dataPause.paused))
        return;
    dataPumping = true;
    drainDataCompletions();
    serviceData(controller, clockUS());
    resumeTxQueueIfNeeded();
    drainDataCompletions();
    dataPumping = false;
}

void MtkAWDLInterface::dataPumpFired(OSObject *owner, IOTimerEventSource *)
{
    auto *self = static_cast<MtkAWDLInterface *>(owner);
    self->dataPumpPending = false;
    if (!self->ipv6Enabled || self->isInactive() || self->dataPumping)
        return;
    // Return copied Skywalk packets after the submission callback unwinds.
    self->dataPumping = true;
    self->drainDataCompletions();
    if (auto *controller = OSDynamicCast(AirportItlwm, self->getProvider()))
        self->serviceData(controller, clockUS());
    self->resumeTxQueueIfNeeded();
    self->drainDataCompletions();
    self->dataPumping = false;
}

void MtkAWDLInterface::drainDataCompletions()
{
    for (unsigned pass = 0; pass < 4 && dataDoneCount && !dataCompletingCount; ++pass) {
        IOSkywalkPacket *completed[dataDoneCapacity];
        const unsigned count = dataDoneCount;
        memcpy(completed, dataDone, count * sizeof(*completed));
        dataCompletingCount = count;
        dataDoneCount = 0;
        const auto result = itlTxComplete(queues[1], reinterpret_cast<void *const *>(completed), count, 0);
        dataCompletingCount = 0;
        if (result != kIOReturnSuccess) {
            // Keep any submissions accepted synchronously by the completion call.
            memmove(dataDone + count, dataDone, dataDoneCount * sizeof(*dataDone));
            memcpy(dataDone, completed, count * sizeof(*dataDone));
            dataDoneCount += count;
            setProperty("MtkAwdlIPv6SkywalkCompletionError", uint32_t(result), 32);
            break;
        }
    }
}

void MtkAWDLInterface::serviceData(AirportItlwm *controller, uint64_t now)
{
    if (!activeChannel || !dataQueued)
        return;

    MtkAwdl::AnnouncementCompletions counts;
    const bool haveCounts = controller->readAwdlAnnouncementCompletions(counts);
    auto currentRadio = [&]() {
        auto radio = buildRadioProfile();
        if (haveCounts) {
            radio.ch149Allowed = counts.ch149Allowed;
            radio.ch44Allowed = counts.ch44Allowed;
            radio.ch6Allowed = counts.ch6Allowed;
        }
        return radio;
    };
    now = clockUS();
    uint8_t cachedDst[6] = {};
    uint8_t preferred = 0;
    auto holdHead = [&]() {
        // A session can change owners after LLW enqueue. Bound head-of-line
        // blocking when stale media would delay ordinary AWDL traffic.
        while (dataQueued && dataFrames[dataHead].lowLatency) {
            const auto &p = dataFrames[dataHead];
            const bool conflict = currentSessionPlan.hasOwner && !currentSessionPlan.matchesOwner(p.bytes);
            const bool stale = dataQueued > llwQueued && now >= p.queuedUS && now - p.queuedUS >= 100000;
            if (!conflict && !stale) break;
            llwAudit.discard(conflict,stale,now,p.queuedUS);
            dataHead = (dataHead + 1) % dataCapacity;
            --dataQueued;
            --llwQueued;
            ++llwSkipped;
            urgentChannel = 0;
            urgentUntil = 0;
        }
        if (!dataQueued) return true;
        auto &head = dataFrames[dataHead];
        if (!counts.visitsAvailable) return false;
        const bool holdWindowOpen = now - head.queuedUS < MtkAwdl::peerTxHoldUS;
        if (head.bytes[0] & 1) {
            // Fast-path NDP Solicited-Node Multicast (33:33:ff:XX:YY:ZZ): if we have EVER
            // observed an AWDL peer matching the trailing 3 MAC bytes, immediately refresh its
            // permanent NDP neighbor entry so macOS does not stall in (incomplete) -> NWError 50.
            const bool isSolicitedNode = head.bytes[0] == 0x33 && head.bytes[1] == 0x33 && head.bytes[2] == 0xff;
            const bool isMdns = head.bytes[0] == 0x33 && head.bytes[1] == 0x33 &&
                head.bytes[2] == 0x00 && head.bytes[3] == 0x00 && head.bytes[4] == 0x00 && head.bytes[5] == 0xfb;
            const auto radio = currentRadio();
            uint8_t nsTarget = 0;
            if (isSolicitedNode) {
                for (const auto &entry : observedPeers) {
                    if (!entry.frames || memcmp(entry.address + 3, head.bytes + 3, 3))
                        continue;
                    if (!dataActivity.recent(entry.address, now)) {
                        dataActivity.note(entry.address, now);
                        nextNdpSyncUS = 0;
                        if (announcementTimer)
                            announcementTimer->setTimeoutUS(500);
                    }
                    const auto cls = MtkAwdl::classifyPeer(observedPeers, entry.address, radio, now, &awayProbe);
                    if (cls.locality == MtkAwdl::PeerLocality::OffChannel5G &&
                        radio.canVisitSocial(cls.preferredChannel))
                        nsTarget = cls.preferredChannel;
                    break;
                }
            }
            if (visiting || !infraChannel || !holdWindowOpen)
                return false;
            uint8_t target = 0;
            if (head.heldForChannel && head.heldForChannel != activeChannel &&
                radio.canVisitSocial(head.heldForChannel)) {
                target = head.heldForChannel;
            } else if (infraChannel <= 14) {
                // On 2.4 GHz home (e.g. ch 1/6), IPv6 multicast (mDNS/NDP) sent on home never reaches
                // 5 GHz social-channel peers (ch 149/44), causing NWError -65553 resolve timeouts.
                uint64_t newestUS = 0;
                for (const auto &entry : observedPeers) {
                    if (!entry.frames || !entry.channel) continue;
                    const auto cls = MtkAwdl::classifyPeer(observedPeers, entry.address, radio, now, &awayProbe);
                    if (cls.locality != MtkAwdl::PeerLocality::OffChannel5G ||
                        !radio.canVisitSocial(cls.preferredChannel))
                        continue;
                    const uint64_t heard = entry.lastFrameUS > entry.lastScheduleUS ?
                        entry.lastFrameUS : entry.lastScheduleUS;
                    if (heard && now >= heard && now - heard < MtkAwdl::sessionPeerEvidenceUS &&
                        heard >= newestUS) {
                        newestUS = heard;
                        target = cls.preferredChannel;
                    }
                }
            } else if (!radio.homeIs5GSocial() &&
                       currentSessionPlan.policy.mode == MtkAwdl::SessionMode::Discovery) {
                // On non-social 5 GHz home (e.g. 157/44/36) in Discovery:
                // - Route Solicited-Node NS for an off-channel peer to its 5 GHz social channel.
                // - Alternate mDNS queries between home and primary social 5 GHz (149) so both
                //   same-AP peers and cross-AP / Everyone-mode peers discover this Mac.
                if (nsTarget) {
                    target = nsTarget;
                } else if (isMdns && (offchanMdnsToggle & 1u) == 1u) {
                    const uint8_t social = radio.preferredSocial5G();
                    if (radio.canVisitSocial(social))
                        target = social;
                }
            }
            if (!target) return false;
            if (!head.heldForChannel)
                setProperty("MtkAwdlOffchanTxHeld", ++offchanTxHeld, 32);
            head.heldForChannel = target;
            if (urgentChannel != target || urgentUntil != head.queuedUS + MtkAwdl::peerTxHoldUS) {
                urgentChannel = target;
                urgentUntil = head.queuedUS + MtkAwdl::peerTxHoldUS;
                serviceVisitPlan(controller);
            }
            return true;
        }
        if (memcmp(cachedDst, head.bytes, sizeof(cachedDst))) {
            auto radio = currentRadio();
            radio.offchanEnabled = true;
            radio.allow2GVisits = counts.offchan2g;
            preferred = MtkAwdl::peerTxChannel(observedPeers, head.bytes, radio, activeChannel, now, &awayProbe);
            memcpy(cachedDst, head.bytes, sizeof(cachedDst));
        }
        bool peerOnHomeNow = false;
        bool peerOnAwayNow = false;
        if (!visiting && activeChannel == infraChannel) {
            if (!memcmp(head.bytes, timingPeer, sizeof(timingPeer)) &&
                windowEvidence.reliable() && peerSchedule.timingUsable(now, false)) {
                peerOnHomeNow = !peerSchedule.shouldPauseData(now, 6000ULL, kDataResumeLateUS);
            } else {
                for (const auto &entry : observedPeers) {
                    if (entry.frames && entry.channel == infraChannel &&
                        !memcmp(entry.address, head.bytes, sizeof(entry.address)) &&
                        entry.lastDataRxUS && now >= entry.lastDataRxUS &&
                        now - entry.lastDataRxUS < 40000ULL) {
                        peerOnHomeNow = true;
                        break;
                    }
                }
            }
        } else if (visiting && activeChannel) {
            for (const auto &entry : observedPeers) {
                if (entry.frames && entry.channel == activeChannel &&
                    !memcmp(entry.address, head.bytes, sizeof(entry.address)) &&
                    entry.lastDataRxUS && now >= entry.lastDataRxUS &&
                    now - entry.lastDataRxUS < 60000ULL) {
                    peerOnAwayNow = true;
                    break;
                }
            }
        }
        const auto decision = MtkAwdl::evaluateTxGate(
            currentSessionPlan, counts.visitsAvailable, visiting, activeChannel,
            infraChannel, preferred, peerOnHomeNow, holdWindowOpen, peerOnAwayNow);
        if (decision.action != MtkAwdl::TxGateAction::HoldForChannel || !decision.targetChannel)
            return false;
        if (!head.heldForChannel)
            setProperty("MtkAwdlOffchanTxHeld", ++offchanTxHeld, 32);
        head.heldForChannel = decision.targetChannel;
        if (decision.targetChannel != infraChannel &&
            (urgentChannel != decision.targetChannel ||
             urgentUntil != head.queuedUS + MtkAwdl::peerTxHoldUS)) {
            urgentChannel = decision.targetChannel;
            urgentUntil = head.queuedUS + MtkAwdl::peerTxHoldUS;
            serviceVisitPlan(controller);
        }
        return true;
    };
    if (holdHead()) return;
    urgentChannel = 0;
    urgentUntil = 0;
    if (heldVisit.timeUS) {
        const auto &head = dataFrames[dataHead];
        const bool expired = now < heldVisit.timeUS || now - heldVisit.timeUS >= MtkAwdl::peerTxHoldUS;
        const bool multicastHeld = (heldVisit.address[0] & 1) != 0;
        const bool samePeerOnHome = !visiting && !(head.bytes[0] & 1) &&
            !memcmp(head.bytes, heldVisit.address, sizeof(heldVisit.address));
        const bool awayMismatch = visiting && activeChannel && heldVisit.channel != activeChannel;
        if (!counts.visitsAvailable || expired || multicastHeld || samePeerOnHome || awayMismatch)
            heldVisit = {};
    }
    if (!visiting) {
        if (const auto *destination = queuedUnicastPeer()) {
            if (!currentSessionPlan.hasOwner || currentSessionPlan.matchesOwner(destination))
                bindTimingPeer(destination, now);
        }
    }
    if (haveCounts && counts.peerWcidActive)
        dataActivity.note(counts.peerMac, counts.peerLastDataAckUS);
    uint32_t inFlight = haveCounts ? counts.dataInFlight : 0;
    const uint8_t rateIdx = haveCounts ? counts.txRateIdx : 0;
    const bool peerOnActiveChannel = haveCounts && counts.peerWcidActive &&
        counts.peerChannel == activeChannel;
    const bool activeBa = peerOnActiveChannel &&
        counts.peerBaState == MtkAwdl::PeerBaState::Active &&
        (!counts.peerFixedBa || rateIdx >= 6);
    const bool wideBa = (!visiting || counts.offchanNormalSwitch) && activeBa &&
        (!counts.peerFixedBa || rateIdx >= 7) && counts.peerBw > 20;
    const bool fast80Ba = wideBa && counts.peerBw == 80 && !counts.peerFixedBa;
    const bool amsduBa = activeBa && counts.peerBaAmsdu && !counts.peerFixedBa;
    const uint64_t estPktUS = fast80Ba ? (amsduBa ? 14ULL : 15ULL) :
        wideBa ? (counts.peerBw == 80 ? 180ULL : 120ULL) :
        activeBa ? (amsduBa ? 55ULL : 75ULL) :
        (rateIdx == 0) ? 2500ULL : (rateIdx <= 2) ? 1200ULL : (rateIdx <= 5) ? 600ULL : 350ULL;
    const uint32_t maxInFlight = (rateIdx >= 6) ? 16u : 8u;
    const uint64_t baseEarlyUS = fast80Ba ? (amsduBa ? 1800ULL : 1200ULL) : 6000ULL;
    const uint64_t resumeLateUS = fast80Ba ? 600ULL : kDataResumeLateUS;

    constexpr uint8_t zero[6] = {};
    const uint8_t *headDst = queuedUnicastPeer();
    const bool matchesTimingPeer = !visiting && headDst &&
        memcmp(timingPeer, zero, sizeof(timingPeer)) != 0 &&
        !memcmp(headDst, timingPeer, sizeof(timingPeer));
    bool recentHomePeerActivity = false;
    if (matchesTimingPeer && infraChannel) {
        if (haveCounts && counts.peerWcidActive && counts.peerChannel == infraChannel &&
            !memcmp(counts.peerMac, timingPeer, sizeof(timingPeer)) &&
            counts.peerLastDataAckUS && now >= counts.peerLastDataAckUS &&
            now - counts.peerLastDataAckUS < 150000ULL) {
            recentHomePeerActivity = true;
        }
        if (!recentHomePeerActivity) {
            const bool activeHomeOwner =
                currentSessionPlan.policy.mode == MtkAwdl::SessionMode::HomeSession &&
                currentSessionPlan.matchesOwner(timingPeer);
            for (const auto &entry : observedPeers) {
                if (entry.frames && entry.channel == infraChannel &&
                    !memcmp(entry.address, timingPeer, sizeof(entry.address)) &&
                    entry.lastDataRxUS && now >= entry.lastDataRxUS &&
                    (now - entry.lastDataRxUS < 150000ULL ||
                     (activeHomeOwner &&
                      MtkAwdl::observationRecentDataRx1s(entry, now) >= MtkAwdl::sessionActiveHomeRx1s))) {
                    recentHomePeerActivity = true;
                    break;
                }
            }
        }
    }
    const bool timingActive = !visiting && windowEvidence.reliable() &&
        peerSchedule.timingUsable(now, false);
    const uint64_t earlyUS = baseEarlyUS + uint64_t(inFlight + 1) * estPktUS;
    // Pause TX whenever sparse Low-Power home schedule or calibrated peer timing shows
    // the peer is off our channel/dozing, or the TX FIFO would not drain before it leaves.
    const auto homePause = !visiting ? ItlAWDL::evaluateHomeDataPause(
        peerSchedule, windowEvidence.reliable(), matchesTimingPeer, recentHomePeerActivity,
        now, earlyUS, resumeLateUS) : ItlAWDL::HomeDataPauseDecision{};
    const bool wantPause = homePause.pause;
    const int pauseEdge = dataPause.step(wantPause, now, homePause.limitUS);
    if (pauseEdge > 0 && homePause.sparse) {
        if (++sparseHomePauses <= 8 || !(sparseHomePauses % 16))
            setProperty("MtkAwdlSparseHomePauses", sparseHomePauses, 32);
    }
    if (pauseEdge != 0 && (dataPause.pauses <= 8 || !(dataPause.pauses % 16) || dataPause.forcedResumes)) {
        setProperty("MtkAwdlDataPauses", dataPause.pauses, 32);
        setProperty("MtkAwdlDataForcedResumes", dataPause.forcedResumes, 32);
    }
    if (dataPause.paused) {
        ++dataPause.framesHeldBack;
        if (dataPause.framesHeldBack <= 8 || !(dataPause.framesHeldBack % 64))
            setProperty("MtkAwdlDataHeldBack", dataPause.framesHeldBack, 32);
        return;
    }
    // A timed-out schedule can still predict "away" here. Let the bounded
    // probe burst through instead of immediately blocking it a second time.
    const bool probingAfterPause = dataPause.probeAfterTimeout(wantPause, now);
    const bool unknownTiming = !visiting && !timingActive && !homePause.sparse &&
        memcmp(timingPeer, zero, sizeof(timingPeer)) != 0;
    const uint64_t usUntilAway = timingActive && !probingAfterPause ? peerSchedule.usUntilAway(now) : UINT64_MAX;
    uint64_t awayHeardUS = 0;
    if (visiting && peerOnActiveChannel) {
        if (counts.awayAck.matches(counts.peerMac, activeChannel))
            awayHeardUS = counts.awayAck.timeUS;
        if (counts.peerLastDataAckUS > awayHeardUS)
            awayHeardUS = counts.peerLastDataAckUS;
        for (const auto &entry : observedPeers) {
            if (!entry.frames || entry.channel != activeChannel ||
                memcmp(entry.address, counts.peerMac, sizeof(counts.peerMac)))
                continue;
            const uint64_t heard = entry.lastFrameUS > entry.lastDataRxUS ?
                entry.lastFrameUS : entry.lastDataRxUS;
            if (heard > awayHeardUS)
                awayHeardUS = heard;
        }
    }
    const bool peerPresent = visiting ?
        (haveCounts && counts.visitTxUntil > now + 5000ULL) :
        (homePause.sparse && !homePause.pause) ?
            true :
        timingActive ?
            (!wantPause && peerSchedule.presentInEntry(peerSchedule.eawAt(now, nullptr))) :
            (peerOnActiveChannel && counts.peerLastDataAckUS &&
             now >= counts.peerLastDataAckUS && now - counts.peerLastDataAckUS <= 20000ULL);
    const bool baWindow = MtkAwdl::baRequestWindow(peerPresent, now,
        visiting ? awayHeardUS : dataProbe.lastRxUS);
    const uint64_t address = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    const bool probeCanRefill = haveCounts && dataProbe.canRefill(now);
    const unsigned budget = fast80Ba ? (amsduBa ? 256u : 128u) :
        activeBa ? (amsduBa ? 96u : 64u) : 48u;
    unsigned processed = 0;
    MtkAwdl::DataTxBatch batch;
    while (dataQueued && processed++ < budget) {
        const uint64_t loopNow = clockUS();
        if (visiting && loopNow >= counts.visitTxUntil)
            break;
        if (visiting && haveCounts && counts.visitTxNotBefore > loopNow) {
            if (dataPump && !dataPumpPending) {
                const uint64_t waitUS = min(counts.visitTxNotBefore - loopNow, 35000ULL);
                dataPumpPending = true;
                dataPump->setTimeoutUS(unsigned(waitUS < 100 ? 100 : waitUS));
            }
            break;
        }
        if (usUntilAway != UINT64_MAX &&
            usUntilAway <= baseEarlyUS + uint64_t(inFlight + 1) * estPktUS)
            break;
        if (!visiting && autoTimingAllowed()) {
            const auto *destination = queuedUnicastPeer();
            if (destination && memcmp(destination, timingPeer, 6) &&
                (!currentSessionPlan.hasOwner || currentSessionPlan.matchesOwner(destination)))
                break;  // Rebind and recalculate the window at the next pump.
        }
        if (holdHead()) break;
        const auto &slot = dataFrames[dataHead];
        const auto *ethernet = slot.bytes;
        const bool group = ethernet[0] & 1;
        const bool matchedHold = slot.heldForChannel == activeChannel;
        const bool probing = probingAfterPause || (unknownTiming && !matchedHold && !dataActivity.recent(ethernet, now));
        if (probing && !probeCanRefill)
            break;
        const bool dedicated = !group && peerOnActiveChannel &&
            !memcmp(ethernet, counts.peerMac, sizeof(counts.peerMac));
        const bool qos = dedicated && counts.peerBaState != MtkAwdl::PeerBaState::Requested &&
            counts.peerBaState != MtkAwdl::PeerBaState::Failed;
        const bool baEligible = !slot.lowLatency && dedicated && baWindow &&
            (visiting || !memcmp(ethernet, timingPeer, sizeof(timingPeer)));
        const auto kind = group ? MtkAwdl::TxKind::GroupData :
            baEligible ? MtkAwdl::TxKind::DataBaEligible : MtkAwdl::TxKind::Data;
        const bool aggregate = !slot.lowLatency && qos && counts.peerBaState == MtkAwdl::PeerBaState::Active &&
            (!counts.peerFixedBa || rateIdx >= 6);
        const unsigned baseAggWindow = fast80Ba ?
            (amsduBa ? min(256u, unsigned(counts.peerBaWinSize) * 4u) :
                       min(128u, unsigned(counts.peerBaWinSize) * 2u)) :
            wideBa ?
                (amsduBa ? min(128u, unsigned(counts.peerBaWinSize) * 2u) :
                           min(64u, unsigned(counts.peerBaWinSize))) :
                (amsduBa ? min(96u, unsigned(counts.peerBaWinSize) * 2u) :
                           min(48u, unsigned(counts.peerBaWinSize)));
        const unsigned maxAggregateInFlight = (visiting && counts.visitTxUntil <= loopNow + 10000ULL) ?
            min(16u, baseAggWindow) : baseAggWindow;
        const auto inFlightLimit = probing ? ItlAWDL::PeerDataProbe::maxInFlight :
            (aggregate ? maxAggregateInFlight : maxInFlight);
        if (haveCounts && inFlight >= inFlightLimit)
            break;
        size_t length = 0;
        bool clearedEct1 = false;
        // Use the peer's QoS capability while keeping TID 7 sequence numbers and BA state separate.
        const bool llwQos = slot.lowLatency && qos && !counts.llwBa.fallback && slot.length >= 62 && ethernet[20] == 17 &&
            (counts.peerBaState == MtkAwdl::PeerBaState::Active || counts.peerBaRxActiveTidMask);
        const bool appleProbe = slot.lowLatency && llwMixed && llwFlows.tryApple(ethernet, slot.length, loopNow);
        const bool valid = slot.length >= 54 && !memcmp(ethernet + 6, &address, 6) &&
            (group ? ethernet[0] == 0x33 && ethernet[1] == 0x33 :
                memcmp(ethernet, zero, sizeof(zero)) != 0) &&
            MtkAwdl::buildData(ethernet, slot.length, llwQos ? llwSequence : announcementSequence,
                announcementFrame, sizeof(announcementFrame), length, slot.lowLatency ? llwQos : qos,
                &clearedEct1, slot.lowLatency, appleProbe);
        const auto result = valid ? controller->transmitAwdlAnnouncement(
            announcementFrame, length, kind, activeChannel, batch.doorbell())
            : kIOReturnBadArgument;
        if (result == kIOReturnBusy || result == kIOReturnNotReady) {
            if (slot.lowLatency) {
                if (result == kIOReturnBusy) ++llwAudit.busy;
                else ++llwAudit.notReady;
            }
            break;
        }
        if (result == kIOReturnSuccess) {
            if (group && ethernet[0] == 0x33 && ethernet[1] == 0x33 &&
                ethernet[2] == 0x00 && ethernet[3] == 0x00 && ethernet[4] == 0x00 && ethernet[5] == 0xfb)
                ++offchanMdnsToggle;
            if (matchedHold)
                setProperty("MtkAwdlOffchanTxFlushed", ++offchanTxFlushed, 32);
            if (visiting && activeChannel && !group &&
                (matchedHold || heldVisit.matches(ethernet, activeChannel))) {
                // Keep a 300 ms post-flush handoff bridge so serviceVisitPlan() does not
                // flap AWAY -> DISC -> AWAY during the ~4 ms before firmware TX_FREE sets awayAck.
                constexpr uint64_t kHeldFlushBridgeUS = 300000ULL;
                constexpr uint64_t kHeldBridgeBackdateUS = MtkAwdl::peerTxHoldUS - kHeldFlushBridgeUS;
                memcpy(heldVisit.address, ethernet, sizeof(heldVisit.address));
                heldVisit.channel = activeChannel;
                heldVisit.timeUS = loopNow > kHeldBridgeBackdateUS ? loopNow - kHeldBridgeBackdateUS : 1;
            }
            if (clearedEct1) {
                ++dataEct1Cleared;
                if (dataEct1Cleared <= 16 || !(dataEct1Cleared % 16))
                    setProperty("MtkAwdlEct1Cleared", dataEct1Cleared, 32);
            }
            if (probing)
                dataProbe.lastTxUS = now;
            batch.submitted();
            if (slot.lowLatency) {
                llwFlows.note(ethernet, slot.length, loopNow, appleProbe);
                ++llwRadio;
                llwApple += appleProbe;
                llwTid7 += llwQos;
            }
            if (llwQos) ++llwSequence;
            else ++announcementSequence;
            ++dataTxQueued;
            ++inFlight;
            dataAckQueued += !group;
            if (dataTxQueued <= 8 || !(dataTxQueued % 64)) {
                setProperty("MtkAwdlIPv6RadioQueued", dataTxQueued, 32);
                setProperty("MtkAwdlIPv6UnicastQueued", dataAckQueued, 32);
            }
        } else {
            ++dataRejected;
            setProperty("MtkAwdlIPv6TxRejected", dataRejected, 32);
        }
        if (slot.lowLatency) {
            --llwQueued;
            if (result != kIOReturnSuccess) {
                llwAudit.failed(ethernet,slot.length,&address,valid,uint32_t(result),loopNow,slot.queuedUS);
                ++llwSkipped;
            }
        }
        dataHead = (dataHead + 1) % dataCapacity;
        --dataQueued;
    }
    if (batch.pending)
        controller->flushAwdlData();
}

void MtkAWDLInterface::flushRxBatch()
{
    if (!rxBatchCount)
        return;
    const unsigned count = rxBatchCount;
    rxBatchCount = 0;
    auto *pool = reinterpret_cast<ItlSkywalkPoolView *>(rxPool);
    IOReturn result = queues[3] ?
        itlRxEnqueue(queues[3], reinterpret_cast<ItlSkywalkPacketView *const *>(rxBatch), count, 0) :
        kIOReturnNotReady;
    if (result == kIOReturnSuccess) {
        const uint32_t prev = dataRxDelivered;
        dataRxDelivered += count;
        for (unsigned i = 0; i < count; ++i)
            dataRxDeliveredUnicast += rxBatchUnicast[i];
        if (prev == 0)
            IOLog("MTK AWDL: first IPv6 packet delivered to awdl0 (batch=%u)\n", count);
        if (dataRxDelivered <= 8 || (dataRxDelivered / 512 != prev / 512))
            setProperty("MtkAwdlIPv6SkywalkDelivered", dataRxDelivered, 32);
        return;
    }
    unsigned delivered = 0;
    for (unsigned i = 0; i < count; ++i) {
        auto *p = reinterpret_cast<ItlSkywalkPacketView *>(rxBatch[i]);
        if (!p)
            continue;
        if (queues[3] && count > 1 && itlRxEnqueue(queues[3], &p, 1, 0) == kIOReturnSuccess) {
            ++delivered;
            dataRxDeliveredUnicast += rxBatchUnicast[i];
            continue;
        }
        p->setDataLength(0);
        if (queues[2])
            p->completeWithQueue(queues[2], 0, 0);
        if (pool)
            pool->deallocatePacket(p);
    }
    if (delivered) {
        const uint32_t prev = dataRxDelivered;
        dataRxDelivered += delivered;
        if (dataRxDelivered <= 8 || (dataRxDelivered / 512 != prev / 512))
            setProperty("MtkAwdlIPv6SkywalkDelivered", dataRxDelivered, 32);
    }
    if (delivered < count) {
        setProperty("MtkAwdlIPv6RxError", uint32_t(result), 32);
        setProperty("MtkAwdlRxErrorStage", "enq");
    }
}

void MtkAWDLInterface::observeData(mbuf_t mbuf, uint32_t channel, bool batch, uint64_t rxTimeUS)
{
    if (!mbuf)
        return;
    const size_t length = mbuf_pkthdr_len(mbuf);
    if (length < 76 || length > 1600)
        return;
    uint8_t linear[1600];
    const uint8_t *frame = nullptr;
    if (!mbuf_next(mbuf) && mbuf_len(mbuf) == length) {
        frame = static_cast<const uint8_t *>(mbuf_data(mbuf));
    } else if (mbuf_copydata(mbuf, 0, length, linear) == 0) {
        frame = linear;
    }
    if (!frame)
        return;
    const uint64_t address = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    if (!memcmp(frame + 10, &address, 6))
        return;

    const auto seen = ++dataRxSeen;
    if (frame[4] & 1)
        ++dataRxMulticast;
    else
        ++dataRxUnicast;
    if (seen <= 8 || !(seen % 64)) {
        setProperty("MtkAwdlIPv6RadioRx", seen, 32);
        setProperty("MtkAwdlRxDataUnicast", dataRxUnicast, 32);
        setProperty("MtkAwdlRxDataMulticast", dataRxMulticast, 32);
    }
    const bool validRxChannel = channel && (channel == activeChannel || channel == infraChannel ||
        (lastCompletions.offchan && MtkAwdl::visitSocialChannel(channel, lastCompletions.offchan2g)));
    if (!ipv6Enabled || !validRxChannel) {
        return;
    }

    // MT7922 strips FCS in hardware; avoid running bit-by-bit CRC-32 on every RX data packet.
    ItlAWDL::DataFrameView view;
    bool lowLatency = false;
    auto parseRes = ItlAWDL::parseDataFrame(frame, length, false, &view, llw ? &lowLatency : nullptr);
    if (parseRes != ItlAWDL::ParseResult::Valid && MtkAwdl::hasFcs(frame, length))
        parseRes = ItlAWDL::parseDataFrame(frame, length, true, &view, llw ? &lowLatency : nullptr);
    const bool parsed = parseRes == ItlAWDL::ParseResult::Valid;
    const bool ordinary = parsed && !lowLatency && MtkAwdl::localTraffic(view.ip.bytes, view.ip.length);
    const bool snap = lowLatency;
    if (parsed && !ordinary && llw && !memcmp(view.destination, &address, 6) &&
        MtkAwdl::LLWFlows::candidate(view.ip.bytes, view.ip.length)) {
        const bool match = llwFlows.matches(view, rxTimeUS ? rxTimeUS : clockUS(), true);
        if (!snap && !match) ++llwUnmatched;
        lowLatency = snap || match;
    }
    if (!ordinary && !(parsed && lowLatency && MtkAwdl::llwTraffic(view.ip.bytes, view.ip.length))) {
        if (++dataRxParseFail <= 8 || !(dataRxParseFail % 64))
            setProperty("MtkAwdlRxDataParseFail", dataRxParseFail, 32);
        return;
    }
    const auto *destination = view.destination;
    if (destination[0] & 1) {
        if (destination[0] != 0x33 || destination[1] != 0x33 || view.ip.bytes[24] != 0xff ||
            memcmp(destination + 2, view.ip.bytes + 36, 4))
            return;
    } else if (memcmp(destination, &address, 6)) {
        return;
    }

    // LLW traffic must not rebind the AWDL timing peer or refresh AirDrop routes.
    if (lowLatency) {
        if (llw) {
            if (snap) ++llwSnapRx;
            else ++llwAppleRx;
            if (frame[1] & 0x80) ++llwHT;
            llw->receive(view);
        }
        return;
    }

    const bool fromTimingPeer = !memcmp(view.source, timingPeer, sizeof(timingPeer));
    const auto rxUS = rxTimeUS ? rxTimeUS : clockUS();
    if (fromTimingPeer && channel == activeChannel && rxUS > dataProbe.lastRxUS)
        dataProbe.lastRxUS = rxUS;
    if (!(destination[0] & 1)) {
        if (!visiting && !timingPeerLockedBySession(view.source))
            bindTimingPeer(view.source, rxUS);
        const bool wasRecent = dataActivity.recent(view.source, rxUS);
        dataActivity.note(view.source, rxUS);
        if (!wasRecent) {
            nextNdpSyncUS = 0;
            if (announcementTimer)
                announcementTimer->setTimeoutUS(500);
        }
        PeerObservation *dataSlot = nullptr;
        PeerObservation *oldestSlot = &observedPeers[0];
        auto slotHeardUS = [](const PeerObservation &p) {
            return p.lastFrameUS > p.lastDataRxUS ? p.lastFrameUS : p.lastDataRxUS;
        };
        for (auto &entry : observedPeers) {
            if (entry.frames && entry.channel == channel && !memcmp(entry.address, view.source, 6)) {
                dataSlot = &entry;
                break;
            }
            if (!entry.frames || slotHeardUS(entry) < slotHeardUS(*oldestSlot))
                oldestSlot = &entry;
        }
        if (!dataSlot && channel) {
            // Even before an Action frame is seen on this channel, record the peer's active
            // RX channel so reply TX routes back on the exact channel where the peer reached us.
            *oldestSlot = PeerObservation{};
            memcpy(oldestSlot->address, view.source, 6);
            oldestSlot->channel = channel;
            oldestSlot->frames = 1;
            dataSlot = oldestSlot;
        }
        if (dataSlot)
            dataSlot->noteDataRx(rxUS);
        const uint32_t rxRate1s = dataSlot ? dataSlot->recentDataRx1s(rxUS) : 0;
        const bool probeConfirmed = channel && channel != infraChannel &&
            awayProbe.noteAwayActivity(view.source, uint8_t(channel));
        const bool awayPromote = channel && channel != infraChannel &&
            (currentSessionPlan.policy.mode == MtkAwdl::SessionMode::Discovery || probeConfirmed);
        const bool homeDataOverride = channel && channel == infraChannel &&
            currentSessionPlan.policy.mode == MtkAwdl::SessionMode::OffChannelSession &&
            rxRate1s == MtkAwdl::sessionSustainedDataRx1s;
        const bool ownerHandoff = rxRate1s == MtkAwdl::sessionActiveHomeRx1s &&
            currentSessionPlan.hasOwner && !currentSessionPlan.matchesOwner(view.source);
        if (awayPromote || homeDataOverride || ownerHandoff) {
            // Synchronously update SessionPlan before handing the packet up to macOS TCP so
            // immediate replies and ADDBA see the updated channel/owner policy.
            if (auto *controller = OSDynamicCast(AirportItlwm, getProvider()))
                serviceVisitPlan(controller);
        }
    }

    auto *pool = reinterpret_cast<ItlSkywalkPoolView *>(rxPool);
    ItlSkywalkPacketView *packet = nullptr;
    IOReturn result = pool->allocatePacket(1, &packet, 1);
    if (result != kIOReturnSuccess || !packet) {
        setProperty("MtkAwdlIPv6RxError", uint32_t(result), 32);
        setProperty("MtkAwdlRxErrorStage", "alloc");
        return;
    }

    const char *errorStage = "prep";
    result = packet->prepareWithQueue(queues[2], 0, 0);
    const bool prepared = result == kIOReturnSuccess;
    if (prepared) {
        errorStage = "meta";
        const unsigned wanted = 14 + unsigned(view.ip.length);
        result = itlPacketSetHeadroom(packet, 0);
        if (result == kIOReturnSuccess)
            result = itlPacketSetLinkHeaderLength(packet, 14);
        if (result == kIOReturnSuccess)
            result = packet->setDataLength(wanted);
        if (result == kIOReturnSuccess) {
            auto *out = reinterpret_cast<uint8_t *>(packet->getDataVirtualAddress());
            const unsigned offset = itlPacketGetDataOffset(packet);
            size_t written = 0;
            if (!out || packet->getPacketBufferCount() != 1 || packet->getDataLength() != wanted ||
                offset > 2048 - wanted || ItlAWDL::copyDataEthernet(view, out + offset,
                2048 - offset, &written) != ItlAWDL::BuildResult::Ready || written != wanted)
                result = kIOReturnBadArgument;
        }
        if (result == kIOReturnSuccess) {
            rxBatchUnicast[rxBatchCount] = !(destination[0] & 1);
            rxBatch[rxBatchCount++] = reinterpret_cast<IOSkywalkPacket *>(packet);
            if (!batch || rxBatchCount >= rxBatchCapacity)
                flushRxBatch();
            return;
        }
        packet->setDataLength(0);
        packet->completeWithQueue(queues[2], 0, 0);
    }
    pool->deallocatePacket(packet);
    setProperty("MtkAwdlIPv6RxError", uint32_t(result), 32);
    setProperty("MtkAwdlRxErrorStage", errorStage);
}

UInt32 MtkAWDLInterface::deferReceive(OSObject *, IOSkywalkRxSubmissionQueue *,
                                    IOSkywalkPacket *const *, UInt32, void *)
{
    return 0;
}

void MtkAWDLInterface::releaseNetwork()
{
    stopLLW();
    if (dataPump) {
        dataPump->disable();
        dataPump->cancelTimeout();
        workLoop->removeEventSource(dataPump);
        OSSafeReleaseNULL(dataPump);
    }
    if (announcementTimer) {
        announcementTimer->disable();
        announcementTimer->cancelTimeout();
        workLoop->removeEventSource(announcementTimer);
        OSSafeReleaseNULL(announcementTimer);
    }
    if (awWindowTimer) {
        workLoop->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<MtkAWDLInterface *>(owner);
            if (!self->workLoop->onThread()) self->postAwEnd();
            return kIOReturnSuccess;
        }, this);
        awWindowTimer->disable();
        awWindowTimer->cancelTimeout();
        workLoop->removeEventSource(awWindowTimer);
        OSSafeReleaseNULL(awWindowTimer);
    }
    neighbors.destroy();
    if (workLoop) {
        workLoop->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<MtkAWDLInterface *>(owner);
            self->peerControlEnabled = false;
            self->resetPeerControl();
            self->flushRxBatch();
            if (auto *controller = OSDynamicCast(AirportItlwm, self->getProvider()))
                controller->setAwdlMacAddress(nullptr, false);
            self->hardwareMacActive = false;
            self->appliedHardwareMac = 0;
            return kIOReturnSuccess;
        }, this);
    }
    if (workLoop && dataFrames) {
        workLoop->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<MtkAWDLInterface *>(owner);
            self->ipv6Enabled = false;
            self->queues[0]->disable();
            self->drainDataCompletions();
            if (self->dataDoneCount)
                self->setProperty("MtkAwdlIPv6SkywalkPendingAtStop", self->dataDoneCount, 32);
            return kIOReturnSuccess;
        }, this);
        IOFree(dataFrames, sizeof(DataFrame) * dataCapacity);
        dataFrames = nullptr;
    }
    if (registrationAttempted) {
        registrationAttempted = false;
        deregisterEthernetInterface(0);
    }
    while (queuesAdded) {
        auto *queue = queues[--queuesAdded];
        queue->disable();
        workLoop->removeEventSource(queue);
    }
    for (auto &queue : queues)
        OSSafeReleaseNULL(queue);
    OSSafeReleaseNULL(txPool);
    OSSafeReleaseNULL(rxPool);
    OSSafeReleaseNULL(workLoop);
}

void MtkAWDLInterface::stop(IOService *provider)
{
    const bool started = nativeStarted;
    nativeStarted = false;
    releaseNetwork();
    if (started)
        IO80211AWDLProtocol::stop(provider);
}

void MtkAWDLInterface::free()
{
    if (nativeStarted)
        stop(getProvider());
    else
        releaseNetwork();
    if (configurationLock) {
        IOLockFree(configurationLock);
        configurationLock = nullptr;
    }
    if (llwLock) IOLockFree(llwLock);
    IO80211AWDLProtocol::free();
}

IOReturn MtkAWDLInterface::initializeNetwork(IO80211Controller *controller,
                                            IOWorkLoop *sharedWorkLoop,
                                            const ether_addr &address)
{
    if (!controller || !sharedWorkLoop || nativeStarted)
        return kIOReturnBadArgument;

    auto stage = [this, controller](const char *name) {
        setProperty("MtkAwdlStage", name);
        controller->setProperty("MtkAwdlStage", name);
        IOLog("MTK AWDL: %s\n", name);
    };
    auto fail = [this, controller](IOReturn error) {
        stop(controller);
        return error;
    };

    uint64_t initialMac = 0;
    memcpy(&initialMac, &address, sizeof(address));
    uint64_t unsetMac = 0;
    __atomic_compare_exchange_n(&requestedMac, &unsetMac, initialMac, false,
        __ATOMIC_RELAXED, __ATOMIC_RELAXED);

    if (testPeer.hostname[0])
        setProperty("MtkAwdlPeerNameMatched", false);
    else
        publishTimingPeer();
    setProperty("MtkAwdlNativePeerMatched", false);
    setProperty("MtkAwdlTargetFrames", UInt64(0), 32);
    setProperty("MtkAwdlTargetSchedules", UInt64(0), 32);
    setProperty("MtkAwdlMIServiceRecordStatus", "waiting for native template");
    setProperty("MtkAwdlInfraChannel", UInt64(0), 32);
    setProperty("MtkAwdlActiveChannel", UInt64(0), 32);
    setProperty("MtkAwdlRadioSyncActive", false);
    setProperty("MtkAwdlNativeKeepalives", UInt64(0), 32);
    setProperty("MtkAwdlAdvertisedSocialChannel", UInt64(0), 32);
    setProperty("MtkAwdlSyncEnableCalls", UInt64(0), 32);
    setProperty("MtkAwdlMIRequests", UInt64(0), 32);
    setProperty("MtkAwdlMIAccepted", UInt64(0), 32);
    setProperty("MtkAwdlMIServicesReceived", UInt64(0), 64);
    setProperty("MtkAwdlWindowSeqPreserved", UInt64(0), 32);
    setProperty("MtkAwdlIPv6UnicastFirmwareFailed", UInt64(0), 32);
    setProperty("MtkAwdlPeerWcid", UInt64(0), 32);
    setProperty("MtkAwdlPeerWcidActive", false);
    setProperty("MtkAwdlPeerWcidErrors", UInt64(0), 32);
    setProperty("MtkAwdlPeerWcidEvicts", UInt64(0), 32);
    setProperty("MtkAwdlPeerWcidMac", "none");
    setProperty("MtkAwdlPeerWcidLastError", UInt64(0), 64);
    setProperty("MtkAwdlPeerWcidFailStep", UInt64(0), 32);
    setProperty("MtkAwdlPeerAggTxSent", UInt64(0), 32);
    setProperty("MtkAwdlPeerAggTxFailed", UInt64(0), 32);
    setProperty("MtkAwdlPeerAggLastStatus", UInt64(0), 32);
    setProperty("MtkAwdlBgScanDeferred", UInt64(0), 32);
    setProperty("MtkAwdlPeerWtblProfile", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRxRejectFilter", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRxRejectResponder", UInt64(0), 32);
    setProperty("MtkAwdlPsfSent", UInt64(0), 32);
    setProperty("MtkAwdlMiSent", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxRawTxs", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxRawLastWcid", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxRawLastPid", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaState", "idle");
    setProperty("MtkAwdlPeerBaWinSize", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaReqSent", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaReqAcked", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaReqFailed", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRxAny", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRxRespSent", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRxReq", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxSampleBw", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxSampleRate", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxBaErrorSamples", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxAmpduSamples", UInt64(0), 32);
    setProperty("MtkAwdlPeerTxSamples", UInt64(0), 32);
    setProperty("MtkAwdlPeerBw", UInt64(20), 32);
    setProperty("MtkAwdlPeerBaRxRejected", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRxLastStatus", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaRespOk", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaDelba", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaErrors", UInt64(0), 32);
    setProperty("MtkAwdlPeerBaLastError", UInt64(0), 64);
    setProperty("MtkAwdlTxFirmwareSent", UInt64(0), 32);
    setProperty("MtkAwdlTxFirmwareFailed", UInt64(0), 32);
    setProperty("MtkAwdlTxFirmwareServiceSent", UInt64(0), 32);
    setProperty("MtkAwdlTxFirmwareServiceFailed", UInt64(0), 32);
    setProperty("MtkAwdlWindowAirDropPTRFirmwareSent", UInt64(0), 32);
    int enabled = 0;
    if (PE_parse_boot_argn("-mtkllw", &enabled, sizeof(enabled))) {
        char build[32] = {};
        size_t length = sizeof(build)-1;
        llwParamsABI = !sysctlbyname("kern.osversion",build,&length,nullptr,0) && !strcmp(build,"25G342");
        int mixed = 0;
        PE_parse_boot_argn("amtk_llw_mixed",&mixed,sizeof(mixed));
        llwMixed = mixed == 1;
        setProperty("MtkLLWBuild", "peer-cache-v1-clean");
        llwLock = IOLockAlloc();
        if (llwLock)
            llwCall = thread_call_allocate_with_options(llwWorker, this, THREAD_CALL_PRIORITY_KERNEL,
                THREAD_CALL_OPTIONS_ONCE);
        setProperty("MtkLLWStatus", llwCall ? "waiting for companion request" : "worker failed");
    }
    stage("starting");
    if (!IO80211AWDLProtocol::start(controller))
        return kIOReturnError;
    nativeStarted = true;
    peerSchedule.assumeZero = true;
    workLoop = sharedWorkLoop;
    workLoop->retain();

    stage("allocating-pools");
    // Sequoia (XNU 11417) refuses quantum-pool metadata for a network interface
    // (kern_nexus_controller_alloc_net_provider_instance -> EINVAL), so awdl0 is
    // never attached. Type 1 makes a packet pool, as Apple's own drivers use;
    // Tahoe keeps the type 0 every Tahoe test ran with.
#if __IO80211_TARGET == __MAC_15_2
    const UInt32 poolType = 1;
#else
    const UInt32 poolType = 0;
#endif
    auto createPool = [&](const char *name, const uint32_t *sizes, size_t sizeCount,
                          uint32_t &allocatedCount) -> IOSkywalkPacketBufferPool * {
        for (size_t i = 0; i < sizeCount; ++i) {
            const uint32_t count = sizes[i];
            const IOSkywalkPacketBufferPool::PoolOptions opts = {count, count, 2048, 1, 4096, 0, 0};
            if (auto *pool = IOSkywalkPacketBufferPool::withName(name, this, poolType, &opts)) {
                allocatedCount = count;
                return pool;
            }
        }
        allocatedCount = 0;
        return nullptr;
    };
    // FQ_CODEL on awdl0 (300 Mbps bandwidth report, MTU 1484) sizes its queue to 1488 packets.
    // Keep TX pool well above FQ_CODEL(1488) + queues[0](128) + dataDone(120) +
    // queues[1](128) + multi-CPU skmem_cache magazines (~256-512) so FQ_CODEL backpressure
    // always engages before skc.kmd.mtk-awdl-tx runs dry (avoiding permanent nw_socket
    // "Link is flow controlled" stalls under reverse AirDrop bursts).
    constexpr uint32_t kTxPoolSizes[] = {4096, 2048, 1024, 512, 256};
    constexpr uint32_t kRxPoolSizes[] = {1024, 512, 256};
    uint32_t txPoolCount = 0, rxPoolCount = 0;
    txPool = createPool("mtk-awdl-tx", kTxPoolSizes, sizeof(kTxPoolSizes) / sizeof(kTxPoolSizes[0]), txPoolCount);
    rxPool = createPool("mtk-awdl-rx", kRxPoolSizes, sizeof(kRxPoolSizes) / sizeof(kRxPoolSizes[0]), rxPoolCount);
    if (!txPool || !rxPool)
        return fail(kIOReturnNoMemory);
    setProperty("MtkAwdlTxPoolPackets", txPoolCount, 32);
    setProperty("MtkAwdlRxPoolPackets", rxPoolCount, 32);
    IOLog("MTK AWDL: allocated Skywalk pools tx=%u rx=%u\n", txPoolCount, rxPoolCount);

    stage("allocating-queues");
    queues[0] = itlMakeTxSubmission(txPool, 128, 0, this, acceptTransmit, nullptr, 0);
    queues[1] = itlMakeTxCompletion(txPool, 128, 0, this, nullptr, nullptr, 0);
    queues[2] = itlMakeRxSubmission(rxPool, 128, 1, 0, this, deferReceive, nullptr, 0);
    queues[3] = itlMakeRxCompletion(rxPool, 128, 0, this, nullptr, nullptr, 0);
    for (auto *queue : queues) {
        if (!queue)
            return fail(kIOReturnNoMemory);
    }
    stage("adding-queues");
    for (auto *queue : queues) {
        const IOReturn result = workLoop->addEventSource(queue);
        if (result != kIOReturnSuccess)
            return fail(result);
        queue->disable();
        ++queuesAdded;
    }

    IOSkywalkPacketQueue *networkQueues[4];
    for (unsigned i = 0; i < 4; ++i)
        networkQueues[i] = reinterpret_cast<IOSkywalkPacketQueue *>(queues[i]);
    stage("registering");
    registrationAttempted = true;
    const uint64_t registeredMac = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
#if __IO80211_TARGET == __MAC_26_0
    // Native Tahoe AWDL Skywalk registration layout, as used by ForbiddenItlwm.
    RegistrationInfo info = {};
    if (!initRegistrationInfo(&info, 1, sizeof(info)))
        return fail(kIOReturnBadArgument);
    auto put32 = [&info](size_t offset, UInt32 value) {
        memcpy(info.bytes + offset, &value, sizeof(value));
    };
    put32(0x0c, 3);
    put32(0x14, 2);
    put32(0x24, 0x80);
    put32(0x28, 0x80);
    const char *prefix = "awdl";
    memcpy(info.bytes + 0x30, &prefix, sizeof(prefix));
    put32(0x38, 0);
    const UInt16 headroom = 0x40;
    memcpy(info.bytes + 0x3c, &headroom, sizeof(headroom));
    put32(0x40, 4);
    put32(0x48, 1484);
    put32(0x4c, 1484);
    memcpy(info.bytes + 0x108, &registeredMac, sizeof(address));
    const IOReturn result = registerEthernetInterface(&info, networkQueues, 4, txPool, rxPool, 0);
#else
    // 24H241 uses a 1428-byte MTU (not Tahoe's 1484) and the InfraInterface
    // queue-array overload; MtkSequoiaAwdlRegistration encodes that layout.
    uint8_t registrationMac[6];
    memcpy(registrationMac, &registeredMac, sizeof(registrationMac));
    const IOReturn result = MtkSequoiaAwdl::registerQueues(*this, networkQueues, txPool, rxPool,
        registrationMac, MtkSequoiaAwdl::RegistrationFlags::normal);
#endif
    if (result != kIOReturnSuccess)
        return fail(result);

    if (auto *airport = OSDynamicCast(AirportItlwm, controller)) {
        airport->readAwdlAnnouncementCompletions(lastCompletions);
        setProperty("MtkAwdlBssHeReady", lastCompletions.bssHeReady);
        setProperty("MtkAwdlPeerHeSeen", lastCompletions.peerHeSeen);
        setProperty("MtkAwdlPeerHeActive", lastCompletions.peerHeActive);
        setProperty("MtkAwdlPeerWtblProfile", lastCompletions.peerWtblProfile, 32);
        peerFirmwareBaseline = lastCompletions.verifiedServiceSent;
    }
    setRunningState(false);
    setProperty("MtkAwdlOffchanTxHeld", offchanTxHeld, 32);
    setProperty("MtkAwdlOffchanTxFlushed", offchanTxFlushed, 32);
    setProperty("MtkAwdlAwStartPosted", awStartPosted, 32);
    setProperty("MtkAwdlAwEndPosted", awEndPosted, 32);
    awWindowTimer = IOTimerEventSource::timerEventSource(kIOTimerEventSourceOptionsPriorityKernel,
        this, dispatchAwWindow);
    if (awWindowTimer && workLoop->addEventSource(awWindowTimer) == kIOReturnSuccess)
        awWindowTimer->setTimeoutUS(1);
    else
        OSSafeReleaseNULL(awWindowTimer);
    announcementTimer = IOTimerEventSource::timerEventSource(this, announcementTimerFired);
    if (announcementTimer && workLoop->addEventSource(announcementTimer) == kIOReturnSuccess) {
        announcementTimer->setTimeoutMS(113);
        setProperty("MtkAwdlTxTimer", true);
    } else {
        OSSafeReleaseNULL(announcementTimer);
        setProperty("MtkAwdlTxTimer", false);
    }
    // The announcement timer delivers asynchronous peer and MI completions.
    if (llwLock) {
        auto *airport = OSDynamicCast(AirportItlwm, controller);
        int disable = 0;
        peerControlEnabled = llwParamsABI && llwCall && announcementTimer && airport &&
            airport->isMT7922() && !PE_parse_boot_argn("-mtknoumi", &disable, sizeof(disable));
        setProperty("MtkAwdlPeerControlEnabled", peerControlEnabled);
    }
    dataPump = IOTimerEventSource::timerEventSource(this, dataPumpFired);
    if (dataPump && workLoop->addEventSource(dataPump) != kIOReturnSuccess)
        OSSafeReleaseNULL(dataPump);
    setProperty("MtkAwdlDataFastPump", dataPump != nullptr);
    setProperty("MtkAwdlDataLinkDowns", UInt64(0), 32);
    setProperty("MtkAwdlTxQueueStalls", UInt64(0), 32);
    setProperty("MtkAwdlTxQueueWakeups", UInt64(0), 32);
    setProperty("MtkAwdlEct1Cleared", UInt64(0), 32);
    if (llwLock) {
        IOLockLock(llwLock);
        llwReady = true;
        if (wantLLW && llwCall) thread_call_enter(llwCall);
        IOLockUnlock(llwLock);
    }
    stage("registered");
    registerService();
    return kIOReturnSuccess;
}
#endif
