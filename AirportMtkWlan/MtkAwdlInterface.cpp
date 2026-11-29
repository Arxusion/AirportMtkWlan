#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
// The Tahoe ABI and Skywalk registration sequence are adapted from
// ForbiddenItlwm (GPL-2.0), commit dc0f0bfe52b3318017e02c0b8ea7a84a40d7a61d.
#include "AirportItlwmV2.hpp"
#include "MtkAwdlInterface.hpp"
#include <Airport/macOS26/IO80211ManagementBuffer.h>
#include <Airport/macOS26/IOSkywalkPacketView.h>
#include <HAL/MtkAwdlActionFrame.hpp>
#include <HAL/MtkAwdlDiagnostics.hpp>
#include <libkern/sysctl.h>

OSDefineMetaClassAndStructors(MtkAWDLInterface, IO80211AWDLProtocol)

extern "C" {
OSObject *nativePeerManager(IO80211SkywalkInterface *) __asm__("__ZN23IO80211SkywalkInterface14getPeerManagerEv");
OSObject *nativeFindAwdlPeer(OSObject *, uint8_t *) __asm__("__ZN22IO80211AWDLPeerManager12findAWDLPeerEPh");
const uint8_t *nativeGetPeerMac(OSObject *) __asm__("__ZN11IO80211Peer13getMacAddressEv");
const char *nativeGetPeerHostname(OSObject *) __asm__("__ZN15IO80211AWDLPeer11getHostnameEv");
extern const uintptr_t nativeAwdlVtable[] __asm__("__ZTV19IO80211AWDLProtocol");
void nativeAwdlDestructor() __asm__("__ZN19IO80211AWDLProtocolD1Ev");
void nativeWakeFlags() __asm__("__ZN25IOSkywalkNetworkInterface21getSupportedWakeFlagsEPj");
void nativeInterfaceCCA() __asm__("__ZN23IO80211SkywalkInterface15setInterfaceCCAE18apple80211_channeli");
void nativeStatsDump() __asm__("__ZN23IO80211SkywalkInterface9statsDumpEv");
void nativeSyncDPSStats() __asm__("__ZN23IO80211SkywalkInterface12syncDPSStatsEP26apple82011_postMessage_dps");
void nativeVirtualReserved15() __asm__("__ZN23IO80211VirtualInterface34_RESERVEDIO80211VirtualInterface15Ev");
void nativePureVirtual() __asm__("___cxa_pure_virtual");
}

bool mtkAwdlTahoeAbiMatches()
{
    int no_awdl = 0;
    if (PE_parse_boot_argn("-mtknoawdl", &no_awdl, sizeof(no_awdl)))
        return false;
    // Verify all 9 IO80211AWDLProtocol vtable slots against live kernel symbols across Tahoe builds.
    char build[32] = {};
    size_t length = sizeof(build) - 1;
    (void)sysctlbyname("kern.osversion", build, &length, nullptr, 0);

    const auto *slots = nativeAwdlVtable + 2;
    const uintptr_t pure = reinterpret_cast<uintptr_t>(&nativePureVirtual);
    return slots[0] == reinterpret_cast<uintptr_t>(&nativeAwdlDestructor) &&
        slots[300] == reinterpret_cast<uintptr_t>(&nativeWakeFlags) &&
        slots[380] == reinterpret_cast<uintptr_t>(&nativeInterfaceCCA) &&
        slots[420] == reinterpret_cast<uintptr_t>(&nativeStatsDump) &&
        slots[460] == reinterpret_cast<uintptr_t>(&nativeSyncDPSStats) &&
        slots[504] == reinterpret_cast<uintptr_t>(&nativeVirtualReserved15) &&
        slots[505] == pure && slots[567] == pure && !slots[568];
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
    const uint8_t ch = activeChannel ? activeChannel : 6;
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
    data->state = activeChannel ? IEEE80211_S_RUN : IEEE80211_S_INIT;
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::getPEER_CACHE_MAXIMUM_SIZE(apple80211_peer_cache_maximum_size *data)
{
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->max_peers = 32;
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

IOReturn MtkAWDLInterface::setAWDL_PEER_TRAFFIC_REGISTRATION(apple80211_awdl_peer_traffic_registration *data)
{
    return configure(__func__, [&] { return configuration.setTraffic(data); });
}

IOReturn MtkAWDLInterface::setPEER_CACHE_CONTROL(apple80211_peer_cache_control *data)
{
    return configure(__func__, [&] { return configuration.peerCache.set(data); });
}

IOReturn MtkAWDLInterface::getAWDL_AF_SECONDARY_PAYLOAD_CAPABILITIES(apple80211_awdl_cap *data)
{
    if (!data) return record(__func__, kIOReturnBadArgument);
    *data = {APPLE80211_VERSION, 0};
    return record(__func__, kIOReturnSuccess);
}

IOReturn MtkAWDLInterface::setP2P_COEX_PROTECTION(apple80211_p2p_coex_protection *data)
{
    // 25G332 AppleBCMWLANProximityInterface only programs this hint on two Broadcom chip IDs.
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
                ++syncDisableGeneration;
                masterIndicationLength = 0;
                masterIndicationHasAirDropPtr = false;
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
    return configure(__func__, [&] {
        const IOReturn result = configuration.setSequence(data);
        if (result == kIOReturnSuccess)
            setProperty("MtkAwdlSequenceLength", data->length, 32);
        return result;
    });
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

IOReturn MtkAWDLInterface::setAWDL_OOB_AUTO_REQUEST(apple80211_awdl_oob_request *request)
{
    // Registration is already restricted to the audited 25G342 Tahoe ABI.
    // The callback runs synchronously under the controller's command gate.
    return configure(__func__, [&] {
        setProperty("MtkAwdlMIRequests", ++masterIndicationRequests, 32);
        auto reject = [this](const char *reason, IOReturn code) {
            setProperty("MtkAwdlMILastRejection", reason);
            return code;
        };
        if (!workLoop || !workLoop->inGate())
            return reject("outside shared gate", kIOReturnNotReady);
        if (!request)
            return reject("missing request", kIOReturnBadArgument);

        const auto *manager = nativePeerManager(this);
        if (!manager || strcmp(manager->getMetaClass()->getClassName(), "IO80211AWDLPeerManager") != 0)
            return reject("peer manager unavailable", kIOReturnNotReady);

        // Only accept the primary template owned by this interface's peer
        // manager. Never read through the address supplied in the request.
        // 25G342 updatePrimaryPayloadMI builds into state+0x2358 (1200 bytes),
        // stores its length at +0x2808 and passes pointer and length at +0x30/+0x28.
        const uint8_t *state = nullptr;
        memcpy(&state, reinterpret_cast<const uint8_t *>(manager) + 0x20, sizeof(state));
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
        memcpy(masterIndication, masterIndicationSnapshot, length);
        masterIndicationLength = length;
        masterIndicationHasAirDropPtr = services.airDropPtrs != 0;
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
    if (!packet || mbuf_next(packet) || mbuf_len(packet) != mbuf_pkthdr_len(packet) ||
        !channel || channel > IEEE80211_CHAN_MAX || rssi >= 0 || rssi <= -128)
        return kIOReturnBadArgument;

    const auto *frame = static_cast<const uint8_t *>(mbuf_data(packet));
    const size_t length = MtkAwdl::actionFrameLength(frame, mbuf_len(packet));
    if (!length)
        return kIOReturnBadArgument;

    observePeerTiming(frame, length, channel, rssi, clockUS());
    return submitNativeAction(controller, frame, length, channel, rssi);
}

IOReturn MtkAWDLInterface::submitNativeAction(IO80211Controller *controller, const uint8_t *frame,
                                            size_t length, uint32_t channel, int32_t rssi)
{
    auto *pool = itlGetMgmtFramePool(controller);
    auto *buffer = pool ? pool->getBuffer() : nullptr;
    if (!buffer)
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
        if (entry.channel != activeChannel || !entry.lastActionLength ||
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
    if (sample <= 8 || !(sample & (sample - 1))) {
        setProperty("MtkAwdlRxCandidates", rxActionCandidates, 32);
        setProperty("MtkAwdlRxSubmitted", rxActionSubmitted, 32);
        setProperty("MtkAwdlRxRejected", rxActionRejected, 32);
        setProperty("MtkAwdlRxBeforeNativeReady", rxActionBeforeNativeReady, 32);
        setProperty("MtkAwdlRxWhileSyncOff", rxActionWhileSyncOff, 32);
        setProperty("MtkAwdlRxChannel", channel, 32);
        setProperty("MtkAwdlRxLastResult", static_cast<UInt32>(result), 32);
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
    PeerObservation *entry = &observedPeers[0];
    for (auto &candidate : observedPeers) {
        if (candidate.frames && candidate.channel == channel &&
            !memcmp(candidate.address, source, sizeof(candidate.address))) {
            entry = &candidate;
            break;
        }
        if (candidate.lastFrameUS < entry->lastFrameUS)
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
    for (const auto &entry : observedPeers) {
        if (entry.channel == activeChannel && !memcmp(entry.address, mac, 6) &&
            entry.lastScheduleUS && now >= entry.lastScheduleUS &&
            now - entry.lastScheduleUS < ItlAWDL::kPeerScheduleStaleUS) {
            targetFrames = entry.frames;
            targetSchedules = entry.schedules;
            dataProbe.lastRxUS = entry.lastFrameUS;
            noteSchedule(entry.sync, entry.lastScheduleUS);
            break;
        }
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
        const auto age = now - entry.lastFrameUS;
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
        char key[32], text[160];
        snprintf(key, sizeof(key), "MtkAwdlPeerCandidate%u", slot);
        snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x chan=%u frames=%u sync=%u arpa=%u native=%s age_ms=%llu",
                 entry.address[0], entry.address[1], entry.address[2], entry.address[3], entry.address[4],
                 entry.address[5], entry.channel, entry.frames, entry.schedules, unsigned(entry.arpa),
                 nameMatched ? "matched" : name && *name ? "different-name" :
                 sameAddress ? "unnamed" : fresh ? "not-found" : "stale",
                 static_cast<unsigned long long>(age / 1000));
        setProperty(key, text);
    }

    if (autoTimingAllowed() && latest && !queuedUnicastPeer() &&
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

void MtkAWDLInterface::noteSchedule(const ItlAWDL::PeerSyncInfo &sync, uint64_t now)
{
    using Update = ItlAWDL::PeerSchedule::Update;
    uint64_t into = 0;
    const bool hadAnchor = peerSchedule.fresh(now) && peerSchedule.eawUS;
    const uint32_t prior = hadAnchor ? peerSchedule.eawAt(now, &into) : 0;
    const auto update = peerSchedule.note(sync, now, activeChannel);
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
    } else if (hadAnchor && into >= ItlAWDL::kPeerEdgeUS && peerSchedule.eawUS - into >= ItlAWDL::kPeerEdgeUS) {
        const bool wasKnown = peerSchedule.known();
        const auto oldOffset = peerSchedule.entryOffset();
        const bool previousMatch = wasKnown && !peerSchedule.awayForData(prior);
        peerSchedule.notePeerEntry(prior, into);
        if (wasKnown != peerSchedule.known() || oldOffset != peerSchedule.entryOffset())
            windowEvidence = {};
        else if (wasKnown)
            windowEvidence.add(previousMatch);
    }
    if (reanchored || targetSchedules <= 8 || !(targetSchedules % 8)) {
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
    if (!peerSchedule.valid)
        return WindowState::NoSchedule;
    if (!peerSchedule.fresh(now))
        return WindowState::Stale;
    if (!peerSchedule.presentEntries())
        return WindowState::NoSlots;
    if (!peerSchedule.known())
        return WindowState::OffsetUnknown;
    if (windowEvidence.samples < 8)
        return WindowState::Collecting;
    if (!windowEvidence.reliable())
        return WindowState::LowAgreement;
    return peerSchedule.inPresentAwStart(now, 4500) ? WindowState::Eligible : WindowState::Waiting;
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

void MtkAWDLInterface::refreshChannel(AirportItlwm *controller)
{
    bool allowed = false;
    const uint8_t channel = controller->getAwdlChannel(allowed);
    if (infraChannel != channel) {
        infraChannel = channel;
        setProperty("MtkAwdlInfraChannel", channel, 32);
    }
    const uint8_t next = allowed ? channel : 0;
    if (next == activeChannel)
        return;

    activeChannel = next;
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
    constexpr uint64_t period = 65536;
    constexpr uint64_t minimumInterval = period - 10240;
    const uint64_t now = clockUS();
    const uint64_t start = now - now % period;
    source->setTimeoutUS(unsigned(start + period - now));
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
    IOLockUnlock(self->configurationLock);
    const bool ready = enabled.enabled && self->activeChannel && self->hardwareMacActive;
    if (self->openAwEndUS && (!ready || now >= self->openAwEndUS ||
                              generation != self->observedDisableGeneration))
        self->postAwEnd();
    self->observedDisableGeneration = generation;
    if (!ready || self->windowStopping || !self->nativeStarted || self->isInactive()) return;
    if (self->awStartPosted && start == self->lastAwStartUS) return;
    if (self->awStartPosted && now - self->lastAwPostUS < minimumInterval) {
        source->setTimeoutUS(unsigned(self->lastAwPostUS + minimumInterval - now));
        return;
    }
    const uint8_t channel = self->activeChannel;
    const uint16_t number = uint16_t((start / period) * 4);
    struct AwStart {
        uint32_t number, state;
        uint8_t master[6], topMaster[6];
        uint32_t startTsfBE;
        apple80211_channel channel;
    } event = {};
    static_assert(APPLE80211_M_AWDL_AVAILABILITY_WINDOW_START == 41 && sizeof(AwStart) == 36 &&
        __builtin_offsetof(AwStart, topMaster) == 14 && __builtin_offsetof(AwStart, startTsfBE) == 20 &&
        __builtin_offsetof(AwStart, channel) == 24, "25G332 AW start event layout");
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
        interface->syncIPv6State(controller);
        interface->syncHardwareMac(controller);
        interface->reviewPeers(now);
        interface->publishWindowState(now);
        interface->publishCompletions(controller);
        now = clockUS();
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
    const uint64_t deadlines[] = {interface->announcements.psf, interface->announcements.mi};
    for (uint64_t due : deadlines)
        if (due > now && due - now < delayUS)
            delayUS = due - now;
    if (interface->windowEvidence.reliable() &&
        (interface->ipv6Enabled || interface->announcements.due(true, now))) {
        const auto next = interface->peerSchedule.usUntilPresentAw(now);
        if (next && next < delayUS)
            delayUS = next;
    }
    if (interface->ipv6Enabled) {
        if ((interface->dataQueued && !interface->dataPause.paused) || interface->dataDoneCount)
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

    const auto state = windowState(nowUS);
    const bool inWindow = state == WindowState::Eligible;
    if (useMI && masterIndicationLength && state == WindowState::Waiting) {
        const auto delay = peerSchedule.usUntilPresentAw(nowUS);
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
    timing.channelWidthMhz = lastCompletions.radioBw >= 40 ? lastCompletions.radioBw : 20;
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
    MtkAwdl::AdvertisedElection advertised;
    const bool ready = request.enabled && nativeLength;
    const bool built = ready && MtkAwdl::buildAnnouncement(source, activeChannel, announcementSequence, nowUS,
        nativeTemplate, nativeLength, announcementTLVs,
        sizeof(announcementTLVs), announcementFrame, sizeof(announcementFrame), &length, &services,
        useMI, timing, &advertised);
    IOLockUnlock(configurationLock);
    if (built && useMI && inWindow && !peerSchedule.inPresentAwStart(clockUS(), 4500)) {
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

void MtkAWDLInterface::publishCompletions(AirportItlwm *controller)
{
    MtkAwdl::AnnouncementCompletions counts;
    if (!controller->readAwdlAnnouncementCompletions(counts))
        return;
    if (counts.peerWcidActive) {
        dataActivity.note(counts.peerMac, counts.peerLastDataAckUS);
        if (!queuedUnicastPeer() && (!lastCompletions.peerWcidActive ||
            memcmp(lastCompletions.peerMac, counts.peerMac, sizeof(counts.peerMac))))
            bindTimingPeer(counts.peerMac, clockUS());
    }
    serviceNativeKeepalives(controller, clockUS(), counts.unicastAcks);
    if ((counts.sent == lastCompletions.sent && counts.failed == lastCompletions.failed &&
         counts.dataSent == lastCompletions.dataSent && counts.dataFailed == lastCompletions.dataFailed &&
         counts.txRateIdx == lastCompletions.txRateIdx &&
         counts.peerWcid == lastCompletions.peerWcid &&
         counts.peerWcidActive == lastCompletions.peerWcidActive &&
         !memcmp(counts.peerMac, lastCompletions.peerMac, sizeof(counts.peerMac)) &&
         counts.peerWcidErrors == lastCompletions.peerWcidErrors &&
         counts.peerWcidLastError == lastCompletions.peerWcidLastError &&
         counts.peerWcidFailStep == lastCompletions.peerWcidFailStep &&
         counts.peerBaState == lastCompletions.peerBaState &&
         counts.peerBaWinSize == lastCompletions.peerBaWinSize &&
         counts.peerBaReqSent == lastCompletions.peerBaReqSent &&
         counts.peerBaReqAcked == lastCompletions.peerBaReqAcked &&
         counts.peerBaReqFailed == lastCompletions.peerBaReqFailed &&
         counts.peerBaRxAny == lastCompletions.peerBaRxAny &&
         counts.peerBaRxRespSent == lastCompletions.peerBaRxRespSent &&
         counts.peerBaRxReq == lastCompletions.peerBaRxReq &&
         counts.peerTxStatus == lastCompletions.peerTxStatus &&
         counts.unicastLastFailStatus == lastCompletions.unicastLastFailStatus &&
         counts.peerTxSampleRequests == lastCompletions.peerTxSampleRequests &&
         counts.peerAggTxSent == lastCompletions.peerAggTxSent &&
         counts.peerAggTxFailed == lastCompletions.peerAggTxFailed &&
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
    setProperty("MtkAwdlIPv6FirmwareFailed", counts.dataFailed, 32);
    setProperty("MtkAwdlTxRateIdx", counts.txRateIdx, 32);
    setProperty("MtkAwdlPeerWcid", counts.peerWcid, 32);
    setProperty("MtkAwdlPeerWcidActive", counts.peerWcidActive);
    setProperty("MtkAwdlPeerWcidErrors", counts.peerWcidErrors, 32);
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
    if (!activeChannel || !ipv6Enabled) {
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

void MtkAWDLInterface::syncIPv6State(AirportItlwm *controller)
{
    if (!controller || !nativeStarted || !configurationLock || !workLoop || !workLoop->inGate())
        return;
    apple80211_awdl_sync_enabled request = {};
    IOLockLock(configurationLock);
    configuration.readSyncEnabled(&request);
    IOLockUnlock(configurationLock);
    const bool want = dataLinkGrace.shouldRun(activeChannel != 0, request.enabled != 0,
                                             ipv6Enabled, clockUS());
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
        drainDataCompletions();
        for (auto *q : queues)
            if (q)
                q->disable();
        reportLinkStatus(1, 0);
        (void)itlReportLinkQuality(this, 0);
        setRunningState(false);
        setProperty("MtkAwdlDataLinkDowns", ++dataLinkDowns, 32);
        setProperty("MtkAwdlDataLinkDownReason", request.enabled ? "radio unavailable" : "sync disabled");
        IOLog("MTK AWDL: IPv6 link down channel=%u sync=%u\n", activeChannel, request.enabled);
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
        if (self->dataOffered <= 4 || (self->dataOffered / 512 != (self->dataOffered - accepted) / 512))
            self->setProperty("MtkAwdlIPv6SkywalkAccepted", self->dataOffered, 32);
        if (!self->dataPumping && self->activeChannel && self->dataQueued && !self->dataPause.paused) {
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
            if (self->txQueueStalls <= 8 || !(self->txQueueStalls % 512))
                self->setProperty("MtkAwdlTxQueueStalls", self->txQueueStalls, 32);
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
        if (txQueueWakeups <= 8 || !(txQueueWakeups % 512))
            setProperty("MtkAwdlTxQueueWakeups", txQueueWakeups, 32);
    } else {
        txQueueBackpressured = true;
    }
}

void MtkAWDLInterface::scheduleDataPump()
{
    if (!ipv6Enabled || (!dataDoneCount && (!activeChannel || !dataQueued || dataPause.paused)) ||
        isInactive())
        return;
    if (!dataPump) {
        if (announcementTimer)
            announcementTimer->setTimeoutUS(300);
    } else if (!dataPumpPending) {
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
    if (!dataDoneCount && (!activeChannel || !dataQueued || dataPause.paused))
        return;
    dataPumping = true;
    drainDataCompletions();
    serviceData(controller, clockUS());
    resumeTxQueueIfNeeded();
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
    self->dataPumping = false;
}

void MtkAWDLInterface::drainDataCompletions()
{
    if (!dataDoneCount || dataCompletingCount)
        return;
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
    }
}

void MtkAWDLInterface::serviceData(AirportItlwm *controller, uint64_t now)
{
    if (!activeChannel || !dataQueued)
        return;

    MtkAwdl::AnnouncementCompletions counts;
    const bool haveCounts = controller->readAwdlAnnouncementCompletions(counts);
    now = clockUS();
    if (const auto *destination = queuedUnicastPeer())
        bindTimingPeer(destination, now);
    if (haveCounts && counts.peerWcidActive)
        dataActivity.note(counts.peerMac, counts.peerLastDataAckUS);
    uint32_t inFlight = haveCounts ? counts.dataInFlight : 0;
    const uint8_t rateIdx = haveCounts ? counts.txRateIdx : 0;
    const bool wideBa = counts.peerBaState == MtkAwdl::PeerBaState::Active &&
        (!counts.peerFixedBa || rateIdx >= 7) && counts.peerBw > 20;
    const bool fast80Ba = wideBa && counts.peerBw == 80 && !counts.peerFixedBa;
    const bool amsdu80Ba = fast80Ba && counts.peerBaAmsdu;
    const uint64_t estPktUS = amsdu80Ba ? 14ULL : fast80Ba ? 15ULL : wideBa ? (counts.peerBw == 80 ? 180ULL : 250ULL) : (rateIdx == 0) ? 2500ULL :
        (rateIdx <= 2) ? 1200ULL : (rateIdx <= 5) ? 600ULL : 350ULL;
    const uint32_t maxInFlight = (rateIdx >= 6) ? 16u : 8u;
    const uint64_t baseEarlyUS = amsdu80Ba ? 1800ULL : fast80Ba ? 1200ULL : 6000ULL;
    const uint64_t resumeLateUS = fast80Ba ? 600ULL : kDataResumeLateUS;

    constexpr uint8_t zero[6] = {};
    const bool timingActive = windowEvidence.reliable() && peerSchedule.timingUsable(now, false);
    const uint64_t earlyUS = baseEarlyUS + uint64_t(inFlight + 1) * estPktUS;
    // Pause TX whenever reliable peer timing shows the peer is off our channel or
    // the hardware TX FIFO would not drain before the peer leaves.
    const bool wantPause = timingActive &&
        peerSchedule.shouldPauseData(now, earlyUS, resumeLateUS);
    const int pauseEdge = dataPause.step(wantPause, now,
        peerSchedule.pauseLimitDataUS(now, earlyUS, resumeLateUS));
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
    const bool unknownTiming = !timingActive && memcmp(timingPeer, zero, sizeof(timingPeer)) != 0;
    const uint64_t usUntilAway = timingActive && !probingAfterPause ? peerSchedule.usUntilAway(now) : UINT64_MAX;
    const bool peerPresent = timingActive ?
        (!wantPause && peerSchedule.presentInEntry(peerSchedule.eawAt(now, nullptr))) :
        (haveCounts && counts.peerWcidActive && counts.peerLastDataAckUS &&
         now >= counts.peerLastDataAckUS && now - counts.peerLastDataAckUS <= 20000ULL);
    const bool baWindow = MtkAwdl::baRequestWindow(peerPresent, now, dataProbe.lastRxUS);
    const uint64_t address = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    const bool probeCanRefill = haveCounts && dataProbe.canRefill(now);
    const unsigned budget = amsdu80Ba ? 256u : fast80Ba ? 128u : 48u;
    unsigned processed = 0;
    MtkAwdl::DataTxBatch batch;
    while (dataQueued && processed++ < budget) {
        if (usUntilAway != UINT64_MAX &&
            usUntilAway <= baseEarlyUS + uint64_t(inFlight + 1) * estPktUS)
            break;
        if (autoTimingAllowed()) {
            const auto *destination = queuedUnicastPeer();
            if (destination && memcmp(destination, timingPeer, 6))
                break;  // Rebind and recalculate the window at the next pump.
        }
        const auto &slot = dataFrames[dataHead];
        const auto *ethernet = slot.bytes;
        const bool group = ethernet[0] & 1;
        const bool probing = probingAfterPause || (unknownTiming && !dataActivity.recent(ethernet, now));
        if (probing && !probeCanRefill)
            break;
        const bool dedicated = !group && haveCounts && counts.peerWcidActive &&
            !memcmp(ethernet, counts.peerMac, sizeof(counts.peerMac));
        const bool qos = dedicated && counts.peerBaState != MtkAwdl::PeerBaState::Requested &&
            counts.peerBaState != MtkAwdl::PeerBaState::Failed;
        const bool baEligible = dedicated && baWindow && !memcmp(ethernet, timingPeer, sizeof(timingPeer));
        const auto kind = group ? MtkAwdl::TxKind::GroupData :
            baEligible ? MtkAwdl::TxKind::DataBaEligible : MtkAwdl::TxKind::Data;
        const bool aggregate = qos && counts.peerBaState == MtkAwdl::PeerBaState::Active &&
            (!counts.peerFixedBa || rateIdx >= 6);
        const auto maxAggregateInFlight = amsdu80Ba ?
            min(256u, unsigned(counts.peerBaWinSize) * 4u) :
            fast80Ba ?
            min(128u, unsigned(counts.peerBaWinSize) * 2u) :
            min(32u, unsigned(counts.peerBaWinSize));
        const auto inFlightLimit = probing ? ItlAWDL::PeerDataProbe::maxInFlight :
            (aggregate ? maxAggregateInFlight : maxInFlight);
        if (haveCounts && inFlight >= inFlightLimit)
            break;
        size_t length = 0;
        bool clearedEct1 = false;
        const bool valid = slot.length >= 54 && !memcmp(ethernet + 6, &address, 6) &&
            (group ? ethernet[0] == 0x33 && ethernet[1] == 0x33 :
                memcmp(ethernet, zero, sizeof(zero)) != 0) &&
            MtkAwdl::buildData(ethernet, slot.length, announcementSequence,
                announcementFrame, sizeof(announcementFrame), length, qos, &clearedEct1);
        const auto result = valid ? controller->transmitAwdlAnnouncement(
            announcementFrame, length, kind, activeChannel, batch.doorbell())
            : kIOReturnBadArgument;
        if (result == kIOReturnBusy || result == kIOReturnNotReady)
            break;
        if (result == kIOReturnSuccess) {
            if (clearedEct1) {
                ++dataEct1Cleared;
                if (dataEct1Cleared <= 16 || !(dataEct1Cleared % 16))
                    setProperty("MtkAwdlEct1Cleared", dataEct1Cleared, 32);
            }
            if (probing)
                dataProbe.lastTxUS = now;
            batch.submitted();
            ++announcementSequence;
            ++dataTxQueued;
            ++inFlight;
            dataAckQueued += !group;
            if (dataTxQueued <= 8 || !(dataTxQueued % 512)) {
                setProperty("MtkAwdlIPv6RadioQueued", dataTxQueued, 32);
                setProperty("MtkAwdlIPv6UnicastQueued", dataAckQueued, 32);
            }
        } else {
            ++dataRejected;
            setProperty("MtkAwdlIPv6TxRejected", dataRejected, 32);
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

void MtkAWDLInterface::observeData(mbuf_t mbuf, uint32_t channel, bool batch)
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
    if (seen <= 8 || !(seen % 512)) {
        setProperty("MtkAwdlIPv6RadioRx", seen, 32);
        setProperty("MtkAwdlRxDataUnicast", dataRxUnicast, 32);
        setProperty("MtkAwdlRxDataMulticast", dataRxMulticast, 32);
    }
    if (!ipv6Enabled || !activeChannel || channel != activeChannel)
        return;

    // MT7922 strips FCS in hardware; avoid running bit-by-bit CRC-32 on every RX data packet.
    ItlAWDL::DataFrameView view;
    auto parseRes = ItlAWDL::parseDataFrame(frame, length, false, &view);
    if (parseRes != ItlAWDL::ParseResult::Valid && MtkAwdl::hasFcs(frame, length))
        parseRes = ItlAWDL::parseDataFrame(frame, length, true, &view);
    if (parseRes != ItlAWDL::ParseResult::Valid ||
        !MtkAwdl::localTraffic(view.ip.bytes, view.ip.length)) {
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

    const bool fromTimingPeer = !memcmp(view.source, timingPeer, sizeof(timingPeer));
    const auto rxUS = clockUS();
    if (fromTimingPeer)
        dataProbe.lastRxUS = rxUS;
    if (!(destination[0] & 1) && (fromTimingPeer ||
        (lastCompletions.peerWcidActive && !memcmp(view.source, lastCompletions.peerMac, 6))))
        dataActivity.note(view.source, rxUS);

    if (!(destination[0] & 1)) {
        for (auto &entry : observedPeers) {
            if (entry.channel == channel && !memcmp(entry.address, view.source, 6)) {
                entry.lastDataRxUS = rxUS;
                break;
            }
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
    stage("starting");
    if (!IO80211AWDLProtocol::start(controller))
        return kIOReturnError;
    nativeStarted = true;
    peerSchedule.assumeZero = true;
    workLoop = sharedWorkLoop;
    workLoop->retain();

    stage("allocating-pools");
    const IOSkywalkPacketBufferPool::PoolOptions options = {256, 256, 2048, 1, 4096, 0, 0};
    txPool = IOSkywalkPacketBufferPool::withName("mtk-awdl-tx", this, 0, &options);
    rxPool = IOSkywalkPacketBufferPool::withName("mtk-awdl-rx", this, 0, &options);
    if (!txPool || !rxPool)
        return fail(kIOReturnNoMemory);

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

    RegistrationInfo info = {};
    if (!initRegistrationInfo(&info, 1, sizeof(info)))
        return fail(kIOReturnBadArgument);
    // Native Tahoe AWDL Skywalk registration layout, as used by ForbiddenItlwm.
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
    const uint64_t registeredMac = __atomic_load_n(&requestedMac, __ATOMIC_RELAXED);
    memcpy(info.bytes + 0x108, &registeredMac, sizeof(address));

    IOSkywalkPacketQueue *networkQueues[4];
    for (unsigned i = 0; i < 4; ++i)
        networkQueues[i] = reinterpret_cast<IOSkywalkPacketQueue *>(queues[i]);
    stage("registering");
    registrationAttempted = true;
    const IOReturn result = registerEthernetInterface(&info, networkQueues, 4, txPool, rxPool, 0);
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
    dataPump = IOTimerEventSource::timerEventSource(this, dataPumpFired);
    if (dataPump && workLoop->addEventSource(dataPump) != kIOReturnSuccess)
        OSSafeReleaseNULL(dataPump);
    setProperty("MtkAwdlDataFastPump", dataPump != nullptr);
    setProperty("MtkAwdlDataLinkDowns", UInt64(0), 32);
    setProperty("MtkAwdlTxQueueStalls", UInt64(0), 32);
    setProperty("MtkAwdlTxQueueWakeups", UInt64(0), 32);
    setProperty("MtkAwdlEct1Cleared", UInt64(0), 32);
    stage("registered");
    registerService();
    return kIOReturnSuccess;
}
#endif
