#pragma once

#include <stdint.h>
#include <string.h>

namespace AirportWCL {

inline unsigned chanspecIndex(uint16_t channelSpec) {
    return channelSpec & 0xffU;
}

// A WCL request supplies an ordered list, not permission to join any AP
// advertising the same SSID. Only copy this non-secret state into net80211.
struct JoinCandidates {
    static constexpr unsigned capacity = 10;
    static_assert(capacity <= 16, "candidate rejection bitmap");
    struct Peer {
        uint8_t bssid[6];
        uint16_t channelSpec;
    };
    Peer peers[capacity];
    uint8_t count;
    uint8_t selected; // One-based, zero until net80211 actually picks a BSS.
    uint16_t rejected;
    bool hintsUsed;

    void append(const uint8_t *address, uint16_t spec) {
        if (count >= capacity || (address[0] & 1))
            return;
        static const uint8_t zero[6] = {};
        if (!memcmp(address, zero, sizeof(zero)))
            return;
        for (unsigned i = 0; i < count; ++i) {
            if (!memcmp(address, peers[i].bssid, sizeof(peers[i].bssid))) {
                if (!chanspecIndex(peers[i].channelSpec))
                    peers[i].channelSpec = spec;
                return;
            }
        }
        Peer &peer = peers[count++];
        memcpy(peer.bssid, address, sizeof(peer.bssid));
        peer.channelSpec = spec;
    }

    unsigned rank(const uint8_t *address) const {
        for (unsigned i = 0; i < count; ++i)
            if (!(rejected & (1u << i)) && !memcmp(address, peers[i].bssid, sizeof(peers[i].bssid)))
                return i;
        return capacity;
    }

    bool select(const uint8_t *address) {
        const unsigned i = rank(address);
        if (i == capacity)
            return false;
        selected = uint8_t(i + 1);
        return true;
    }

    bool current(const uint8_t *address) const {
        return selected && selected <= count && rank(address) == unsigned(selected - 1);
    }

    bool rejectCurrent() {
        if (!selected || selected > count) return false;
        rejected |= uint16_t(1u << (selected - 1));
        selected = 0;
        hintsUsed = false;
        return rejected != (1u << count) - 1;
    }

    // Narrow only the first sweep of each attempt, and only if every
    // remaining BSSID has a usable hint. A stale hint cannot pin the scan.
    template<class Usable>
    bool takeScanChannels(uint8_t (&mask)[32], Usable usable) {
        memset(mask, 0, sizeof(mask));
        if (!count || hintsUsed) return false;
        hintsUsed = true;
        bool any = false;
        for (unsigned i = 0; i < count; ++i) {
            if (rejected & (1u << i)) continue;
            const unsigned channel = chanspecIndex(peers[i].channelSpec);
            if (!channel || !usable(channel)) return false;
            mask[channel / 8] |= uint8_t(1u << (channel % 8));
            any = true;
        }
        return any;
    }
};

} // namespace AirportWCL
