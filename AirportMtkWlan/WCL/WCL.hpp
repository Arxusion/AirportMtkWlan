//
//  WCL.hpp
//  AirportItlwm
//
//  Created by laobamac on 2026/10/1.
//  Copyright © 2026 laobamac. All rights reserved.
//

#ifndef AirportWCL_hpp
#define AirportWCL_hpp

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "WCLJoinCandidates.hpp"

namespace AirportWCL {

// Offsets are relative to Tahoe's 21-byte capability vector, after the version.
// Preserve the AWDL and directed-scan bits in byte 9.
inline void addTahoeSecurityCapabilities(uint8_t (&bits)[21], bool mfp) {
    if (mfp) {
        bits[6] |= 0x01; // Management frame protection
        bits[9] |= 0x08; // SAE
        // Tahoe couples GCMP-128/256 and Suite B in this capability.
        // AKMs are checked separately against the parsed RSNE before a join.
        bits[9] |= 0x10;
    }
}

enum class MacUpdate { Invalid, Unchanged, Busy, Change };
inline MacUpdate planMacUpdate(const uint8_t *current, const uint8_t *requested,
                               size_t length, bool initializing) {
    if (!current || !requested || length != 6 || (requested[0] & 1))
        return MacUpdate::Invalid;
    uint8_t bits = 0;
    for (unsigned i = 0; i < 6; ++i) bits |= requested[i];
    if (!bits) return MacUpdate::Invalid;
    if (memcmp(current, requested, 6) == 0) return MacUpdate::Unchanged;
    return initializing ? MacUpdate::Busy : MacUpdate::Change;
}

// Returns true when this is an internal MAC operation, not an adapter reset.
inline bool consumeMacReconfiguration(bool &pending, bool ready) {
    if (!pending) return false;
    if (ready) pending = false;
    return true;
}

struct HardwareAddress {
    uint32_t version;
    uint8_t address[6];
    uint8_t padding[2];
};
static_assert(sizeof(HardwareAddress) == 12, "HW_ADDR native wire size");
static_assert(offsetof(HardwareAddress, address) == 4, "HW_ADDR native address offset");
inline bool copyHardwareAddress(const uint8_t *address, HardwareAddress &out) {
    out = {};
    if (planMacUpdate(address, address, 6, false) == MacUpdate::Invalid) return false;
    out.version = 1;
    memcpy(out.address, address, 6);
    return true;
}

enum BeaconFlags : uint32_t {
    SSIDPresent = 1U << 1,
    RSSIValid = 1U << 14
};

enum Message : uint32_t {
    ResetInterface = 49,
    DriverAvailable = 55,
    Supplicant = 76, // APPLE80211_M_SUPPLICANT_EVENT
    ScanResult = 201,
    Deauth = 203,
    AssocComplete = 211,
    FirstBeacon = 212,
    ConnectComplete = 213,
    JoinAbortComplete = 214,
    LinkStatus = 216,
    LqmUpdate = 39,
    ScanDone = 237
};

struct SequoiaLqmUpdate {
    uint8_t rssiValid;          /* 0x00 */
    uint8_t reserved0[3];
    int32_t rssi;               /* 0x04 */
    uint8_t pad1;               /* 0x08 */
    uint8_t core0Rssi;          /* 0x09 */
    uint8_t core1Rssi;          /* 0x0a */
    uint8_t snrValid;           /* 0x0b */
    int16_t snr;                /* 0x0c */
    uint8_t noiseValid;         /* 0x0e */
    uint8_t pad2;               /* 0x0f */
    int16_t noise;              /* 0x10 */
    uint8_t reserved1[0x150 - 0x12];
};
static_assert(sizeof(SequoiaLqmUpdate) == 0x150, "Sequoia LQM size");
static_assert(offsetof(SequoiaLqmUpdate, rssi) == 4, "Sequoia LQM RSSI offset");
static_assert(offsetof(SequoiaLqmUpdate, snrValid) == 0x0b, "Sequoia LQM SNR valid offset");
static_assert(offsetof(SequoiaLqmUpdate, snr) == 0x0c, "Sequoia LQM SNR offset");
static_assert(offsetof(SequoiaLqmUpdate, noise) == 0x10, "Sequoia LQM noise offset");

// WCLNetManager::handleLqmUpdate & reportDataPathEvents consume this 0x1dc snapshot.
// Keeping snapshotValid + countersValid + beacon/RSSI/SNR/noise populated avoids
// 60 s <missed beacons timeout> disconnects and IOC_NOISE (0x66) failures on Tahoe.
struct LqmBeaconUpdate {
    uint8_t rssiValid;
    uint8_t pad0[3];
    int32_t rssi;
    uint8_t pad1;
    int8_t core0Rssi;
    int8_t core1Rssi;
    uint8_t snrValid;
    int16_t snr;
    uint8_t noiseValid;
    uint8_t pad2;
    int16_t noise;
    uint8_t reserved0[0x28 - 0x12];
    uint32_t receivedDelta;
    uint32_t scheduledDelta;
    uint8_t beaconValid;
    uint8_t reserved1[0x1d8 - 0x31];
    uint8_t snapshotValid;
    uint8_t countersValid;
    uint8_t tail[2];
};
static_assert(sizeof(LqmBeaconUpdate) == 0x1dc, "WCL LQM update size");
static_assert(offsetof(LqmBeaconUpdate, rssiValid) == 0x00, "WCL RSSI valid offset");
static_assert(offsetof(LqmBeaconUpdate, rssi) == 0x04, "WCL RSSI offset");
static_assert(offsetof(LqmBeaconUpdate, core0Rssi) == 0x09, "WCL core0 RSSI offset");
static_assert(offsetof(LqmBeaconUpdate, core1Rssi) == 0x0a, "WCL core1 RSSI offset");
static_assert(offsetof(LqmBeaconUpdate, snrValid) == 0x0b, "WCL SNR valid offset");
static_assert(offsetof(LqmBeaconUpdate, snr) == 0x0c, "WCL SNR offset");
static_assert(offsetof(LqmBeaconUpdate, noiseValid) == 0x0e, "WCL noise valid offset");
static_assert(offsetof(LqmBeaconUpdate, noise) == 0x10, "WCL noise offset");
static_assert(offsetof(LqmBeaconUpdate, receivedDelta) == 0x28, "WCL beacon delta offset");
static_assert(offsetof(LqmBeaconUpdate, scheduledDelta) == 0x2c, "WCL scheduled delta offset");
static_assert(offsetof(LqmBeaconUpdate, beaconValid) == 0x30, "WCL beacon valid offset");
static_assert(offsetof(LqmBeaconUpdate, snapshotValid) == 0x1d8, "WCL snapshot valid offset");
static_assert(offsetof(LqmBeaconUpdate, countersValid) == 0x1d9, "WCL counters valid offset");
inline int8_t clampCoreRssi(int32_t rssi)
{
    if (rssi < -127)
        return -127;
    if (rssi > 127)
        return 127;
    return static_cast<int8_t>(rssi);
}
inline bool makeBeaconUpdate(uint32_t receivedDelta, int32_t rssiDbm, int16_t noiseDbm,
    LqmBeaconUpdate &out)
{
    out = {};
    if (!receivedDelta)
        return false;
    int16_t snr = 0;
    if (noiseDbm < 0 && rssiDbm > noiseDbm) {
        int32_t diff = rssiDbm - noiseDbm;
        snr = static_cast<int16_t>(diff > 100 ? 100 : diff);
    }
    out.rssiValid = 1;
    out.rssi = rssiDbm;
    out.core0Rssi = clampCoreRssi(rssiDbm);
    out.core1Rssi = clampCoreRssi(rssiDbm);
    out.snrValid = noiseDbm < 0 ? 1 : 0;
    out.snr = snr;
    out.noiseValid = noiseDbm < 0 ? 1 : 0;
    out.noise = noiseDbm;
    out.receivedDelta = receivedDelta;
    out.scheduledDelta = receivedDelta;
    out.beaconValid = 1;
    out.snapshotValid = 1;
    out.countersValid = 1;
    return true;
}

struct DriverAvailability {
    uint32_t version;
    uint32_t reserved0;
    uint32_t available;
    uint32_t reserved1;
    uint32_t reason;
    uint32_t subReason;
    uint8_t reserved2[0xf8 - 24];
};

static_assert(sizeof(DriverAvailability) == 0xf8, "DriverAvailability size");

struct BeaconMetadata {
    uint32_t ieLength;
    uint16_t channelSpec;
    uint8_t ssid[32];
    uint8_t ssidLength;
    uint8_t channel;
    uint8_t reserved0;
    uint8_t bssid[6];
    uint8_t reserved1;
    int32_t rssi;
    int16_t noise;
    int16_t snr;
    uint16_t interval;
    uint16_t capability;
#if !defined(__IO80211_TARGET) || __IO80211_TARGET != __MAC_15_2
    uint32_t reserved2;
#endif
    uint32_t flags;
};

// Driver -> WCLJoinManager::authAssocCompleteEventHandler (apple80211_assoc_event).
// WCLJoinRequest::updateAuthAssocStatus matches the peer and conditionally
// consumes the auth pair before the assoc pair. The later 16-byte JoinDone
// is generated by WCLJoinManager itself for WCLNetManager.
struct AssociationEvent {
    uint16_t status;        // IEEE 802.11 status code
    uint16_t extendedCode;  // WCL extended result, if known
    uint8_t hasAuthStatus;
    uint8_t bssid[6];
    uint8_t reserved;
    struct DriverResult {
        int32_t status;
        int32_t reason;
    } auth, assoc;
};

struct ConnectionPeer {
    uint8_t bssid[6];
    uint16_t reserved;
    int32_t driverStatus;
    int32_t driverReason;
};

struct FirstBeaconEvent {
    uint16_t status;
    uint16_t reason;
    ConnectionPeer peer;
};

struct ConnectionEvent {
    uint16_t status;
    uint16_t reason;
    ConnectionPeer peers[JoinCandidates::capacity];
};

struct LinkStatusEvent {
    uint8_t bssid[6];
    uint8_t up;
    uint8_t inSleep;
    uint32_t reason;
    uint32_t reserved;
};
static_assert(sizeof(LinkStatusEvent) == 16, "LinkStatusEvent size");
static_assert(offsetof(LinkStatusEvent, up) == 6, "LinkStatusEvent up offset");

// Tahoe IO80211InfraInterface checks the result and distinguishes initial
// key installation from a rekey by reason. Leave optional metadata empty.
struct SupplicantEvent {
    uint32_t status;
    uint32_t reason;
    uint32_t result;
    uint32_t flags;
    uint8_t reserved[24];
};
static_assert(sizeof(SupplicantEvent) == 0x28, "SupplicantEvent size");
static_assert(offsetof(SupplicantEvent, reason) == 4, "SupplicantEvent reason offset");
static_assert(offsetof(SupplicantEvent, result) == 8, "SupplicantEvent result offset");

struct DeauthEvent {
    int32_t driverStatus;
    int32_t driverReason;
    uint16_t reason;
    uint8_t bssid[6];
    uint8_t disassociation;
    uint8_t reserved[3];
};

struct __attribute__((packed)) ChannelEntry {
    uint16_t channelSpec;
    uint8_t reserved[4];
    uint8_t channel;
    uint8_t flags;
};

struct __attribute__((packed)) ChannelInfo {
    ChannelEntry channels[400];
    uint16_t count;
    uint8_t country[3];
    uint8_t supports6GHz;
};

#if defined(__IO80211_TARGET) && __IO80211_TARGET == __MAC_15_2
static_assert(sizeof(BeaconMetadata) == 0x40, "Sequoia BeaconMetadata size");
static_assert(offsetof(BeaconMetadata, flags) == 0x3c, "Sequoia BeaconMetadata flags");
#else
static_assert(sizeof(BeaconMetadata) == 0x44, "BeaconMetadata size");
static_assert(offsetof(BeaconMetadata, flags) == 0x40, "BeaconMetadata flags");
#endif
static_assert(offsetof(BeaconMetadata, bssid) == 0x29, "BeaconMetadata BSSID");
static_assert(offsetof(BeaconMetadata, rssi) == 0x30, "BeaconMetadata RSSI");
static_assert(sizeof(AssociationEvent) == 0x1c, "apple80211_assoc_event size");
static_assert(offsetof(AssociationEvent, status) == 0, "AssocComplete IEEE status");
static_assert(offsetof(AssociationEvent, extendedCode) == 2, "AssocComplete extended code");
static_assert(offsetof(AssociationEvent, hasAuthStatus) == 4, "AssocComplete auth flag");
static_assert(offsetof(AssociationEvent, bssid) == 5, "AssocComplete BSSID");
static_assert(offsetof(AssociationEvent::DriverResult, reason) == 4, "AssocComplete driver reason");
static_assert(offsetof(AssociationEvent, auth) == 0x0c, "AssocComplete auth result");
static_assert(offsetof(AssociationEvent, assoc) == 0x14, "AssocComplete assoc result");
static_assert(sizeof(FirstBeaconEvent) == 0x14, "FirstBeaconEvent size");
static_assert(sizeof(ConnectionEvent) == 0xa4, "ConnectionEvent size");
static_assert(sizeof(DeauthEvent) == 0x14, "DeauthEvent size");
static_assert(sizeof(ChannelInfo) == 0xc86, "ChannelInfo size");

struct NativeChannelInfo {
    uint8_t reserved0[8];
    uint8_t country[4];
    uint16_t count;
    uint16_t channelSpec[400];
    uint8_t channel[400];
    uint8_t indoor[400];
    uint8_t dfs[400];
    uint8_t passive[400];
    uint8_t supports40MHz[400];
    uint8_t supports80MHz[400];
    uint8_t reserved1[2];
    uint32_t firmwareChannelSpec[400];
    uint32_t channelBitmap[400];
    uint8_t reserved2[0x2720 - 0x1910];
};
static_assert(sizeof(NativeChannelInfo) == 0x2720, "CHANNELS_INFO native size");
static_assert(offsetof(NativeChannelInfo, country) == 8, "CHANNELS_INFO country");
static_assert(offsetof(NativeChannelInfo, count) == 0xc, "CHANNELS_INFO count");
static_assert(offsetof(NativeChannelInfo, channelSpec) == 0xe, "CHANNELS_INFO chanspec");
static_assert(offsetof(NativeChannelInfo, channel) == 0x32e, "CHANNELS_INFO channel");
static_assert(offsetof(NativeChannelInfo, indoor) == 0x4be, "CHANNELS_INFO indoor");
static_assert(offsetof(NativeChannelInfo, dfs) == 0x64e, "CHANNELS_INFO DFS");
static_assert(offsetof(NativeChannelInfo, passive) == 0x7de, "CHANNELS_INFO passive");
static_assert(offsetof(NativeChannelInfo, supports40MHz) == 0x96e, "CHANNELS_INFO 40 MHz");
static_assert(offsetof(NativeChannelInfo, supports80MHz) == 0xafe, "CHANNELS_INFO 80 MHz");
static_assert(offsetof(NativeChannelInfo, firmwareChannelSpec) == 0xc90, "CHANNELS_INFO firmware chanspec");
static_assert(offsetof(NativeChannelInfo, channelBitmap) == 0x12d0, "CHANNELS_INFO bitmap");

inline bool appendChannel(NativeChannelInfo &info, unsigned channel, bool fiveGHz,
                          bool dfs, bool passive, bool supports40MHz, bool supports80MHz)
{
    if (!channel || channel > 255 || info.count >= 400)
        return false;
    unsigned index = info.count++;
    uint16_t spec = uint16_t(channel | (fiveGHz ? 0xd000 : 0x1000));
    info.channelSpec[index] = spec;
    info.firmwareChannelSpec[index] = spec;
    info.channel[index] = channel;
    info.dfs[index] = dfs;
    info.passive[index] = passive;
    info.supports40MHz[index] = supports40MHz;
    info.supports80MHz[index] = supports80MHz;
    info.channelBitmap[index] = 3U | (fiveGHz ? 4U : 0U) |
        (dfs ? 8U : 0U) | (passive ? 32U : 0U);
    return true;
}

struct TrafficCounters {
    uint64_t realtimeInfraTx;
    uint64_t realtimeInfraRx;
    uint64_t infraTx;
    uint64_t infraRx;
    uint64_t realtimeAwdlTx;
    uint64_t realtimeNanTx;
    uint64_t timestampNanoseconds;
};
static_assert(sizeof(TrafficCounters) == 0x38, "WCL_TRAFFIC_COUNTERS native size");
static_assert(offsetof(TrafficCounters, timestampNanoseconds) == 0x30, "WCL traffic timestamp");

inline TrafficCounters makeTrafficCounters(const uint64_t *tx, const uint64_t *rx,
                                           uint64_t timestampNanoseconds)
{
    TrafficCounters out = {};
    out.realtimeInfraTx = tx[2] + tx[3];
    out.realtimeInfraRx = rx[2] + rx[3];
    for (unsigned ac = 0; ac < 4; ++ac) {
        out.infraTx += tx[ac];
        out.infraRx += rx[ac];
    }
    out.timestampNanoseconds = timestampNanoseconds;
    return out;
}

struct ScanTiming {
    uint32_t maxOutTU;
    bool fragmented;
};

inline ScanTiming scanTiming(uint32_t awayMilliseconds, bool associated,
                             bool supportsFragmentation)
{
    if (!associated)
        return {0, false};
    if (!awayMilliseconds)
        return {120, false};
    uint64_t requested = uint64_t(awayMilliseconds) * 1000 / 1024;
    uint32_t minimum = supportsFragmentation ? 44 : 110;
    uint32_t maxOut = requested < minimum ? minimum :
        requested > 120 ? 120 : uint32_t(requested);
    return {maxOut, maxOut < 110};
}

inline uint16_t read16(const uint8_t *p) {
    return uint16_t(p[0]) | uint16_t(p[1]) << 8;
}

inline uint32_t read32(const uint8_t *p) {
    return uint32_t(read16(p)) | uint32_t(read16(p + 2)) << 16;
}

inline bool validIEs(const uint8_t *data, size_t length) {
    if (!data || length > 2048)
        return false;
    while (length) {
        if (length < 2 || size_t(data[1]) + 2 > length)
            return false;
        size_t next = size_t(data[1]) + 2;
        data += next;
        length -= next;
    }
    return true;
}

inline bool scanUsesProbes(bool requested, bool activeRequest) {
    return requested ? activeRequest : true;
}

inline bool probeChannel(bool active, bool passiveOnly, bool dfs) {
    return active && !passiveOnly && !dfs;
}

struct ScanSsidTargets {
    static constexpr unsigned kMaxTargets = 10;
    uint8_t count;
    uint8_t lengths[kMaxTargets];
    uint8_t ssids[kMaxTargets][32];
    bool wildcard;
};

inline bool appendScanSsid(ScanSsidTargets &out, const uint8_t *ssid, size_t len) {
    if (len > 32)
        return false;
    if (len == 0) {
        out.wildcard = true;
        return true;
    }
    for (unsigned i = 0; i < out.count; ++i) {
        if (out.lengths[i] == len && memcmp(out.ssids[i], ssid, len) == 0)
            return true;
    }
    if (out.count >= ScanSsidTargets::kMaxTargets)
        return false;
    uint8_t idx = out.count++;
    out.lengths[idx] = static_cast<uint8_t>(len);
    memcpy(out.ssids[idx], ssid, len);
    return true;
}

inline bool decodeScanSsidList(const uint8_t *p, size_t length, ScanSsidTargets &out) {
    out = {};
    if (!p || length < 0x40)
        return false;
    uint32_t legacyLen = read32(p + 0x1c);
    if (legacyLen > 32)
        return false;
    if (legacyLen > 0 && !appendScanSsid(out, p + 0x20, legacyLen))
        return false;

    static constexpr size_t kListCountOffset = 0x1318;
    static constexpr size_t kEntryBytes = 56;
    if (length > kListCountOffset) {
        if (length < kListCountOffset + 4)
            return false;
        uint32_t listCount = read32(p + kListCountOffset);
        if (listCount > ScanSsidTargets::kMaxTargets ||
            length < kListCountOffset + 4 + size_t(listCount) * kEntryBytes)
            return false;
        for (uint32_t i = 0; i < listCount; ++i) {
            const uint8_t *entry = p + kListCountOffset + 4 + size_t(i) * kEntryBytes;
            uint32_t ver = read32(entry);
            uint32_t len = read32(entry + 4);
            if ((ver != 1 && !(ver == 0 && len == 0)) || len > 32)
                return false;
            if (!appendScanSsid(out, entry + 8, len))
                return false;
        }
    }
    if (out.count == 0)
        out.wildcard = true;
    return true;
}

struct ScanRequest {
    uint32_t identifier;
    uint32_t type;
    uint8_t ssid[32];
    uint32_t ssidLength;
    uint8_t bssid[6];
    uint32_t channelCount;
    uint8_t channels[32];
    ScanSsidTargets targets;
};

inline bool scanChannelSelected(const uint8_t *channels, bool restricted, unsigned channel) {
    return !restricted || (channel < 256 && (channels[channel / 8] & (1U << (channel % 8))));
}

inline bool decodeScan(const void *buffer, size_t length, ScanRequest &out) {
    if (!buffer || length < 0x58)
        return false;
    const uint8_t *p = static_cast<const uint8_t *>(buffer);
    uint32_t count = read32(p + 0x54), ssidLength = read32(p + 0x1c);
    uint32_t type = read32(p + 0x40);
    if (count > 400 || ssidLength > 32 || type < 1 || type > 4 ||
        length < 0x58 + size_t(count) * 12)
        return false;
    out = {};
    out.identifier = read32(p);
    out.type = type;
    out.ssidLength = ssidLength;
    out.channelCount = count;
    memcpy(out.ssid, p + 0x20, ssidLength);
    memcpy(out.bssid, p + 0x14, 6);
    if (!decodeScanSsidList(p, length, out.targets))
        return false;
    // Native entries are apple80211_channel: version, channel, flags (12 bytes).
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *entry = p + 0x58 + size_t(i) * 12;
        uint32_t channel = read32(entry + 4), flags = read32(entry + 8);
        // Do not confuse 6 GHz channel numbers with overlapping 2.4 GHz ones.
        if (!channel || channel > 196 || (flags & 0x2000))
            continue;
        if (((flags & 0x8) && channel > 14) || ((flags & 0x10) && channel <= 14))
            continue;
        out.channels[channel / 8] |= 1U << (channel % 8);
    }
    return true;
}

struct JoinRequest {
    uint32_t lowerAuth;
    uint32_t upperAuth;
    uint32_t ssidLength;
    uint8_t ssid[32];
    uint32_t keyLength;
    uint32_t keyCipher;
    uint16_t keyIndex;
    uint8_t key[64];
    uint8_t bssid[6];
    uint16_t channelSpec;
    uint16_t rsnLength;
    uint8_t rsn[257];
    uint16_t assocFlags;
    bool personalTransition; // original profile, before narrowing the AKM
    JoinCandidates candidates;
};

inline uint8_t instantHotspotFlag(uint16_t assocFlags) {
    return uint8_t((assocFlags & 2) | ((assocFlags >> 2) & 1));
}

inline bool validCipherKey(uint32_t cipher, uint32_t length, uint16_t flags,
                           uint16_t index, uint32_t rscLength) {
    // Native WCL accepts 32-byte PMK/PMKSA/MSK and 64-byte EAP MSK for enterprise.
    (void)flags; // PTK/GTK selectors do not apply to PMK material.
    (void)index;
    const bool validLen = (length == 32) || (cipher == 7 && length == 64);
    return (cipher == 6 || cipher == 7 || cipher == 9) && validLen && rscLength <= 8;
}

inline bool validRSNOverride(const uint8_t *ie, size_t length) {
    if (!ie || length > 257) return false;
    if (!length) return true;
    if (length < 4 || size_t(ie[1]) + 2 != length) return false;
    if (ie[0] == 48) return ie[2] == 1 && ie[3] == 0;
    return length >= 8 && ie[0] == 221 && ie[2] == 0 && ie[3] == 0x50 &&
        ie[4] == 0xf2 && ie[5] == 1 && ie[6] == 1 && ie[7] == 0;
}

// Cipher 10 carries a passphrase. Ciphers 6 and 7 may carry a 32-byte PMK.
inline bool isPassphrase(const JoinRequest &j) {
    const bool isPwdCipher = (j.keyCipher == 10);
    if (j.keyLength < (isPwdCipher ? 1u : 8u) || j.keyLength > 63 ||
        (j.keyLength == 32 && (j.keyCipher == 6 || j.keyCipher == 7)))
        return false;
    for (uint32_t i = 0; i < j.keyLength; ++i)
        if (j.key[i] < 0x20 || j.key[i] > 0x7e)
            return false;
    return true;
}

// Only a raw password can start SAE. Treat the PWD payload as counted
// octets, including non-ASCII passwords. A PMK never becomes a password.
inline bool hasSAEPassword(const JoinRequest &j) {
    return j.keyCipher == 10 ? j.keyLength && j.keyLength <= sizeof(j.key) :
        isPassphrase(j);
}

// Keep the AP's RSNE intact. Once SAE is selected, remove every PSK option
// so a retry (including a deferred WCL request) cannot silently downgrade.
inline bool preparePersonalJoin(JoinRequest &j, bool rsn, bool offersSAE,
                                bool offersPSK, bool supportsPMF) {
    constexpr uint32_t sae = (1u << 12) | (1u << 13);
    constexpr uint32_t psk = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 10);
    if (!(j.upperAuth & (sae | psk))) return true;
    if (j.upperAuth & ~(sae | psk)) return false;
    const bool password = hasSAEPassword(j);
    if ((j.upperAuth & psk) && ((j.upperAuth & sae) || (rsn && offersSAE && offersPSK)))
        j.personalTransition = true;
    if (j.upperAuth & sae) {
        if (!password || (rsn && (!offersSAE || !supportsPMF))) return false;
        j.upperAuth &= ~psk;
    } else if (rsn && offersSAE && supportsPMF && password) {
        j.upperAuth = 1u << 12;
    } else if (rsn && !offersPSK) {
        return false;
    }
    return true;
}

enum class LegacyAuth { Invalid, Open, Wep, Personal, Enterprise };
inline const char *legacyAuthName(LegacyAuth auth) {
    switch (auth) {
        case LegacyAuth::Open: return "open";
        case LegacyAuth::Wep: return "WEP";
        case LegacyAuth::Personal: return "personal";
        case LegacyAuth::Enterprise: return "enterprise";
        default: return "invalid";
    }
}

inline LegacyAuth classifyLegacyAuth(const JoinRequest &j) {
    // Values from apple80211_authtype/cipher_type, used by the WCL association request.
    if (!validRSNOverride(j.rsn, j.rsnLength)) return LegacyAuth::Invalid;
    if (j.lowerAuth != 1) return LegacyAuth::Invalid;
    uint32_t upper = j.upperAuth;
    if (upper & ((1u << 12) | (1u << 13))) {
        if ((upper & ~((1u << 12) | (1u << 13))) || !hasSAEPassword(j))
            return LegacyAuth::Invalid;
        return LegacyAuth::Personal;
    }
    if (upper & (1u << 4)) {
        upper &= ~(1u << 4);
        upper |= (1u << 3);
    }
    if (upper & (1u << 7)) {
        upper &= ~(1u << 7);
        upper |= (1u << 2); // APPLE80211_AUTHTYPE_WPA2
    }
    if (upper & ((1u << 14) | (1u << 15))) {
        upper &= ~((1u << 14) | (1u << 15));
        upper |= (1u << 2) | (1u << 11); // APPLE80211_AUTHTYPE_WPA2 | SHA256_8021X
    }
    if (!upper) {
        if (!j.keyLength) return LegacyAuth::Open;
        if (j.keyIndex < 4 && ((j.keyLength == 5 && j.keyCipher == 1) ||
                              (j.keyLength == 13 && j.keyCipher == 2)))
            return LegacyAuth::Wep;
        return LegacyAuth::Invalid;
    }
    const uint32_t personal = (1u << 1) | (1u << 3) | (1u << 10);
    const uint32_t enterprise = (1u << 0) | (1u << 2) | (1u << 11);
    if (upper & ~(personal | enterprise)) return LegacyAuth::Invalid;
    if ((upper & personal) && (upper & enterprise)) return LegacyAuth::Invalid;
    if (upper & personal)
        return (j.keyLength == 32 && (j.keyCipher == 6 || j.keyCipher == 7)) ||
            (j.keyLength >= 8 && isPassphrase(j)) ?
            LegacyAuth::Personal : LegacyAuth::Invalid;
    if (upper & enterprise)
        return (!j.keyLength || (j.keyLength == 32 && (j.keyCipher == 6 || j.keyCipher == 7)) ||
                (j.keyLength == 64 && j.keyCipher == 7)) ?
            LegacyAuth::Enterprise : LegacyAuth::Invalid;
    return LegacyAuth::Invalid;
}

// apple80211_assoc_data and modern WCL requests have different key capacities.
// A zero BSSID in the legacy format asks the scan to select the peer.
template<class LegacyRequest>
inline bool decodeLegacyJoin(const LegacyRequest &a, JoinRequest &out) {
    if (!a.ad_ssid_len || a.ad_ssid_len > sizeof(a.ad_ssid) || a.ad_ssid_len > sizeof(out.ssid) ||
        a.ad_key.key_len > sizeof(a.ad_key.key) || a.ad_key.key_len > sizeof(out.key) ||
        a.ad_rsn_ie_len > sizeof(out.rsn) || (a.ad_bssid.octet[0] & 1))
        return false;
    out = {};
    out.lowerAuth = a.ad_auth_lower;
    out.upperAuth = a.ad_auth_upper;
    out.ssidLength = a.ad_ssid_len;
    memcpy(out.ssid, a.ad_ssid, out.ssidLength);
    out.keyLength = a.ad_key.key_len;
    out.keyCipher = a.ad_key.key_cipher_type;
    out.keyIndex = a.ad_key.key_index;
    memcpy(out.key, a.ad_key.key, out.keyLength);
    memcpy(out.bssid, a.ad_bssid.octet, sizeof(out.bssid));
    out.rsnLength = a.ad_rsn_ie_len;
    memcpy(out.rsn, a.ad_rsn_ie, out.rsnLength);
    out.assocFlags = a.ad_flags;
    return true;
}

// WCLJoinRequest::addAssocCandidates appends 18-byte records. The native
// request has more data after the array; only consume this bounded prefix.
struct JoinCandidateRecord {
    uint8_t attributes[4];
    uint8_t bssid[6];
    uint8_t reserved[6];
    uint8_t channelSpec[2];
};
static_assert(sizeof(JoinCandidateRecord) == 18, "WCL association candidate stride");
constexpr size_t joinPeersOffset = 0x218;
constexpr size_t joinPrefixSize = joinPeersOffset + JoinCandidates::capacity * sizeof(JoinCandidateRecord);
static_assert(joinPrefixSize == 0x2cc, "WCL association prefix");

inline bool decodeJoin(const void *buffer, size_t length, JoinRequest &out) {
    out = {};
    if (!buffer || length < joinPeersOffset)
        return false;
    const uint8_t *p = static_cast<const uint8_t *>(buffer);
    uint32_t count = read32(p + 0x214), ssidLength = read32(p + 0x1c);
    uint32_t keyLength = read32(p + 0x44);
    uint16_t rsnLength = read16(p + 0xd4);
    if (!count || count > JoinCandidates::capacity || !ssidLength || ssidLength > sizeof(out.ssid) ||
        keyLength > sizeof(out.key) || rsnLength > sizeof(out.rsn) ||
        count > (length - joinPeersOffset) / sizeof(JoinCandidateRecord))
        return false;
    for (unsigned i = 0; i < count; ++i) {
        JoinCandidateRecord peer;
        memcpy(&peer, p + joinPeersOffset + i * sizeof(peer), sizeof(peer));
        out.candidates.append(peer.bssid, read16(peer.channelSpec));
    }
    if (!out.candidates.count)
        return false;
    out.lowerAuth = read32(p + 0x10);
    out.upperAuth = read32(p + 0x14);
    out.ssidLength = ssidLength;
    memcpy(out.ssid, p + 0x20, ssidLength);
    out.keyLength = keyLength;
    out.keyCipher = read32(p + 0x48);
    out.keyIndex = read16(p + 0x4e);
    memcpy(out.key, p + 0x50, keyLength);
    memcpy(out.bssid, out.candidates.peers[0].bssid, sizeof(out.bssid));
    out.channelSpec = out.candidates.peers[0].channelSpec;
    out.rsnLength = rsnLength;
    memcpy(out.rsn, p + 0xd6, rsnLength);
    out.assocFlags = read16(p + 0x1e0);
    return true;
}

}
#endif
