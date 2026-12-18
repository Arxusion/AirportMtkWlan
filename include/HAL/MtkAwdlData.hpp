// AWDL IPv6 transport framing. Framing follows ForbiddenItlwm
// (GPL-2.0); this layer does not own Skywalk packets or radio descriptors.
#pragma once
#include "Awdl/AWDLDataFrame.hpp"

namespace MtkAwdl {

template <size_t Capacity>
struct DataPeerActivity {
    static constexpr uint64_t probeGraceUS = 150000;
    static constexpr uint64_t routeGraceUS = 10000000;
    struct Entry {
        uint8_t mac[6] = {};
        uint64_t lastActiveDataUS = 0;

        bool recent(uint64_t now, uint64_t limit) const {
            return lastActiveDataUS && now >= lastActiveDataUS && now - lastActiveDataUS < limit;
        }
    } entries[Capacity];

    void note(const uint8_t *mac, uint64_t timestamp) {
        constexpr uint8_t zero[6] = {};
        if (!timestamp || (mac[0] & 1) || !memcmp(mac, zero, 6))
            return;
        auto *oldest = &entries[0];
        for (auto &peer : entries) {
            if (peer.lastActiveDataUS && !memcmp(mac, peer.mac, 6)) {
                if (timestamp > peer.lastActiveDataUS)
                    peer.lastActiveDataUS = timestamp;
                return;
            }
            if (peer.lastActiveDataUS < oldest->lastActiveDataUS)
                oldest = &peer;
        }
        if (timestamp > oldest->lastActiveDataUS) {
            memcpy(oldest->mac, mac, 6);
            oldest->lastActiveDataUS = timestamp;
        }
    }

    uint64_t lastActive(const uint8_t *mac) const {
        for (const auto &peer : entries)
            if (peer.lastActiveDataUS && !memcmp(mac, peer.mac, 6))
                return peer.lastActiveDataUS;
        return 0;
    }

    bool recent(const uint8_t *mac, uint64_t now) const {
        for (const auto &peer : entries)
            if (peer.recent(now, probeGraceUS) && !memcmp(mac, peer.mac, 6))
                return true;
        return false;
    }
};

using RecentDataPeers = DataPeerActivity<2>;

// Preserve the Skywalk link across a brief radio interruption. The channel
// gate still blocks RF submission while there is no permitted channel.
struct DataLinkGrace {
    static constexpr uint64_t durationUS = 1000000;
    uint64_t unavailableSinceUS = 0;

    bool shouldRun(bool channel, bool syncEnabled, bool running, uint64_t now) {
        if (channel || !syncEnabled || !running)
            unavailableSinceUS = 0;
        else if (!unavailableSinceUS)
            unavailableSinceUS = now;
        return syncEnabled && (channel || (running && now >= unavailableSinceUS &&
            now - unavailableSinceUS < durationUS));
    }
};

constexpr size_t ethernetMax = 1514;

inline bool linkLocal(const uint8_t *ip)
{
    return ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80;
}

// The experimental link carries only directly connected IPv6, with either a
// link-local unicast destination or interface/link-local multicast.
inline bool localTraffic(const uint8_t *ip, size_t length)
{
    return ItlAWDL::validIPv6Payload(ip, length) && linkLocal(ip + 8) &&
        (linkLocal(ip + 24) || (ip[24] == 0xff && (ip[25] & 15) <= 2));
}

inline bool llwTraffic(const uint8_t *ip, size_t length)
{
    if (!ItlAWDL::validIPv6Payload(ip, length))
        return false;
    auto local = [](const uint8_t *a) { return linkLocal(a) || (a[0] & 0xfe) == 0xfc; };
    return local(ip + 8) && (local(ip + 24) || (ip[24] == 0xff && (ip[25] & 15) <= 2));
}

inline bool finalizeChecksum(uint8_t *ip, size_t total, bool allowULA = false)
{
    if (!(allowULA ? llwTraffic(ip, total) : localTraffic(ip, total)))
        return false;
    const size_t length = total - 40;
    uint8_t *const payload = ip + 40;
    size_t field;
    switch (ip[6]) {
    case 6:
        if (length < 20 || (payload[12] >> 4) < 5 || size_t(payload[12] >> 4) * 4 > length)
            return false;
        field = 16;
        break;
    case 17:
        if (length < 8 || ((size_t(payload[4]) << 8) | payload[5]) != length)
            return false;
        field = 6;
        break;
    case 58:
        if (length < 4)
            return false;
        field = 2;
        break;
    default:
        return false;
    }

    payload[field] = payload[field + 1] = 0;
    uint32_t sum = uint32_t(length) + ip[6];
    for (size_t i = 8; i < 40; i += 2)
        sum += (uint32_t(ip[i]) << 8) | ip[i + 1];
    for (size_t i = 0; i < length; i += 2)
        sum += (uint32_t(payload[i]) << 8) | (i + 1 < length ? payload[i + 1] : 0);
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    const uint16_t check = uint16_t(~sum);
    const uint16_t wire = !check && ip[6] == 17 ? 0xffff : check;
    payload[field] = uint8_t(wire >> 8);
    payload[field + 1] = uint8_t(wire);
    return true;
}

// Direct AWDL transmission lacks kernel tx_time pacing. Clear ECT(1) to
// prevent the QUIC pacer from advancing send timestamps into the future
// and delaying loss recovery.
inline bool clearL4sEct1(uint8_t *ip, size_t total)
{
    if (!ip || total < 40 || (ip[0] >> 4) != 6 || (ip[1] & 0x30) != 0x10)
        return false;
    ip[1] &= static_cast<uint8_t>(~0x30u);
    return true;
}

// First failed predicate, in submission order. Only inspect the Ethernet
// header after validating both the virtual address and the packet bounds.
struct LLWRejects {
    uint32_t detached=0, disabled=0, storage=0, full=0, shared=0;
    uint32_t buffer=0, bounds=0, owner=0, type=0, ip=0;
    template<class OwnerMatch>
    bool accept(bool attached, bool enabled, bool allocated, bool llwRoom, bool sharedRoom,
                const uint8_t *base, unsigned off, unsigned len, OwnerMatch matches) {
        if (!attached) ++detached;
        else if (!enabled) ++disabled;
        else if (!allocated) ++storage;
        else if (!llwRoom) ++full;
        else if (!sharedRoom) ++shared;
        else if (!base) ++buffer;
        else if (len<54 || len>ethernetMax || off>2048-len) ++bounds;
        else if (!matches(base+off)) ++owner;
        else if (base[off+12]!=0x86 || base[off+13]!=0xdd) ++type;
        else if (!llwTraffic(base+off+14,len-14)) ++ip;
        else return true;
        return false;
    }
};

// The shared workloop owns this bounded table. Only consider Apple-encapsulated
// replies that ordinary AWDL would reject. A port alone cannot identify a peer.
struct LLWFlows {
    static constexpr uint64_t lifetimeUS = 30000000;
    struct Entry {
        uint64_t sent;
        uint8_t probes;
        bool answered, apple;
        uint8_t peer[6], local[6], addresses[32], ports[4];
    } entries[16] = {};
    unsigned next = 0;

    void clear() {
        for (auto &e : entries) e.sent = 0;
        next = 0;
    }

    void forgetPeer(const uint8_t *peer) {
        for (auto &e : entries)
            if (e.sent && !memcmp(e.peer,peer,6)) e={};
    }

    static bool candidate(const uint8_t *ip, size_t n) {
        return n >= 48 && ip[6] == 17 && ip[24] != 0xff &&
            (ip[8] == 0xfd || ip[24] == 0xfd) && llwTraffic(ip, n) &&
            ((size_t(ip[44]) << 8) | ip[45]) == n - 40 &&
            (ip[40] || ip[41]) && (ip[42] || ip[43]);
    }

    static bool micProbe(const uint8_t *eth, size_t length) {
        return length == 120 && !(eth[0] & 1) && eth[12] == 0x86 && eth[13] == 0xdd &&
            eth[22] == 0xfd && eth[38] == 0xfd && candidate(eth+14, length-14);
    }

    Entry *lookup(const uint8_t *eth) {
        for (auto &e : entries)
            if (e.sent && !memcmp(e.peer, eth, 6) && !memcmp(e.local, eth+6, 6) &&
                !memcmp(e.addresses, eth+22, 32) && !memcmp(e.ports, eth+54, 4))
                return &e;
        return nullptr;
    }

    // Try alternate framing only for periodic probes on an existing flow.
    // Once a reply arrives, retain the framing that elicited it.
    bool tryApple(const uint8_t *eth, size_t length, uint64_t now) {
        if (!micProbe(eth, length)) return false;
        auto *e = lookup(eth);
        if (!e || now < e->sent || now - e->sent >= lifetimeUS) return false;
        if (e->answered) return e->apple;
        return e->probes >= 3 && e->probes < 6 && now-e->sent >= 500000 && now-e->sent <= 2000000;
    }

    void note(const uint8_t *eth, size_t length, uint64_t now, bool apple = false) {
        if (length < 62 || (eth[0] & 1) || !candidate(eth + 14, length - 14)) return;
        auto *e = lookup(eth);
        if (!e) {
            e = &entries[next++ % 16];
            e->sent = 0;
            memcpy(e->peer, eth, 6);
            memcpy(e->local, eth+6, 6);
            memcpy(e->addresses, eth+22, 32);
            memcpy(e->ports, eth+54, 4);
        }
        const auto gap = now - e->sent;
        if (!e->sent || gap >= lifetimeUS) {
            e->answered = false;
            e->probes = 0;
        }
        if (!e->answered) {
            if (gap < 500000 || gap > 2000000) e->probes = 0;
            if (micProbe(eth, length)) {
                if (e->probes < 6) ++e->probes;
            } else e->probes = 0;
            e->apple = apple;
        }
        e->sent = now;
    }

    bool matches(const ItlAWDL::DataFrameView &v, uint64_t now, bool allowPortChange = false) {
        const auto *ip = v.ip.bytes;
        if ((v.destination[0] & 1) || !candidate(ip, v.ip.length)) return false;
        Entry *alternate = nullptr;
        bool ambiguous = false;
        for (auto &e : entries) {
            if (!e.sent || now < e.sent || now - e.sent >= lifetimeUS ||
                memcmp(e.peer, v.source, 6) || memcmp(e.local, v.destination, 6) ||
                memcmp(e.ports, ip+42, 2) || memcmp(e.addresses, ip+24, 16) ||
                memcmp(e.addresses+16, ip+8, 16)) continue;
            if (!memcmp(e.ports+2, ip+40, 2)) {
                e.answered = true;
                return true;
            }
            if (alternate) ambiguous = true;
            alternate = &e;
        }
        if (!allowPortChange || ambiguous || !alternate || !alternate->probes) return false;
        alternate->answered = true;
        return true;
    }
};

// Only host-built LLW data carries a bare RFC 1042 IPv6 EtherType.
// AWDL uses Apple SNAP, optionally preceded by a length (never 0x86dd).
inline bool isLLWData(const uint8_t *frame, size_t length)
{
    if (length < 72) return false;
    const unsigned h = frame[0] == 0x88 ? 26 : 24;
    if (frame[0] != 0x08 && !(frame[0] == 0x88 && frame[24] == 7 && !frame[25])) return false;
    if (length < h + 48) return false;
    if (ItlAWDL::hasOuterDataHeader(frame + h, length - h))
        return frame[h+6] == 0x86 && frame[h+7] == 0xdd;
    // The normal AWDL builder never emits ULA traffic.
    if (length != h + 16 + 106 || frame[h+24] != 0xfd || frame[h+40] != 0xfd) return false;
    ItlAWDL::IPv6PayloadView view;
    return ItlAWDL::parseIPv6DataPayload(frame+h, length-h, &view) == ItlAWDL::ParseResult::Valid &&
        LLWFlows::candidate(view.bytes, view.length);
}

inline bool isLLWControl(const uint8_t *frame, size_t length)
{
    return length <= 256 && isLLWData(frame, length);
}

inline bool buildData(const uint8_t *ethernet, size_t length, uint16_t sequence,
                      uint8_t *output, size_t capacity, size_t &written,
                      bool qos = false, bool *clearedEct1 = nullptr, bool llw = false, bool appleProbe = false)
{
    constexpr uint8_t bssid[] = {0, 0x25, 0, 0xff, 0x94, 0x73};
    if (clearedEct1)
        *clearedEct1 = false;
    if (length < 54 || length > ethernetMax)
        return false;
    qos = qos && !(ethernet[0] & 1);
    const size_t headerLength = qos ? 26 : 24;
    if (appleProbe && (!llw || !LLWFlows::micProbe(ethernet, length))) return false;
    if (capacity < headerLength + (llw && !appleProbe ? 8 : 16) + (length - 14) ||
        ethernet[12] != 0x86 || ethernet[13] != 0xdd)
        return false;
    size_t payloadLength = 0;
    if (llw && !appleProbe) {
        const uint8_t snap[] = {0xaa,0xaa,3,0,0,0,0x86,0xdd};
        auto *body = output + headerLength;
        for (size_t i = 0; i < sizeof(snap); ++i) body[i] = snap[i];
        for (size_t i = 14; i < length; ++i) body[8+i-14] = ethernet[i];
        payloadLength = 8 + length - 14;
        if (!finalizeChecksum(body + 8, length - 14, true))
            return false;
    } else {
        if (ItlAWDL::buildIPv6DataPayload(ethernet + 14, length - 14, sequence,
                output + headerLength, capacity - headerLength, &payloadLength) != ItlAWDL::BuildResult::Ready ||
            !finalizeChecksum(output + headerLength + 16, payloadLength - 16, appleProbe))
            return false;
        const bool cleared = !appleProbe && clearL4sEct1(output + headerLength + 16, payloadLength - 16);
        if (clearedEct1)
            *clearedEct1 = cleared;
    }
    for (size_t i = 0; i < headerLength; ++i)
        output[i] = 0;
    output[0] = qos ? 0x88 : 0x08;
    if (llw && qos) output[24] = 7;
    for (size_t i = 0; i < 6; ++i) {
        output[4 + i] = ethernet[i];
        output[10 + i] = ethernet[6 + i];
        output[16 + i] = bssid[i];
    }
    ItlAWDL::write16(output + 22, uint16_t((sequence & 4095) << 4));
    written = headerLength + payloadLength;
    return true;
}
}
