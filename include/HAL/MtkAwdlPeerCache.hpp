#pragma once
#include "MtkAwdlAnnouncement.hpp"

namespace MtkAwdl {

// IO80211 can cache multiple peers independently of the radio's active WCID.
// The AWDL workloop commits each change before notifying IO80211 because
// a callback can immediately enqueue another request for the same MAC.
struct PeerCache {
    static constexpr unsigned capacity = 32;
    static constexpr unsigned queueCapacity = 2 * capacity;
    struct Entry {
        uint8_t mac[6];
        bool cached;
        uint8_t pending;
    };
    struct Request { uint8_t slot, completion; };
    Entry entries[capacity]{};
    Request queue[queueCapacity]{};
    unsigned depth = 0, live = 0, adds = 0, removes = 0, refused = 0, cancelled = 0;
    bool dirty = false;

    static bool supported(unsigned op) { return op == 0 || op == 6 || op == 2; }

    bool enqueue(unsigned op, const uint8_t *mac) {
        dirty = true;
        if (!supported(op) || !mac || !electionAddress(mac) || depth == queueCapacity) {
            ++refused;
            return false;
        }
        unsigned slot = capacity;
        for (unsigned i = 0; i < capacity; ++i) {
            const auto &entry = entries[i];
            if (!entry.cached && !entry.pending) {
                if (slot == capacity) slot = i;
            } else if (!memcmp(entry.mac, mac, 6)) {
                slot = i;
                break;
            }
        }
        // Pending completions still reference their slots, even after a peer leaves the cache.
        if (slot == capacity) { ++refused; return false; }
        auto &entry = entries[slot];
        memcpy(entry.mac, mac, 6);
        ++entry.pending;
        // IO80211 expects completion 1 for add or refresh and 3 for removal.
        queue[depth++] = {uint8_t(slot), uint8_t(op == 2 ? 3 : 1)};
        return true;
    }

    // Skip a deferred removal and all later requests for that MAC. Other
    // peers can progress while each peer retains its own FIFO ordering.
    template<class Referenced>
    bool pop(uint8_t (&event)[0x1d0], Referenced referenced) {
        uint32_t blocked = 0;
        for (unsigned i = 0; i < depth; ++i) {
            const Request request = queue[i];
            const uint32_t bit = 1u << request.slot;
            if (blocked & bit) continue;
            auto &entry = entries[request.slot];
            if (request.completion == 3 && referenced(entry.mac)) {
                blocked |= bit;
                continue;
            }
            memset(event, 0, sizeof(event));
            event[0] = 1;
            event[4] = request.completion;
            memcpy(event + 8, entry.mac, 6);
            const bool add = request.completion == 1;
            if (add) {
                ++adds;
                if (!entry.cached) ++live;
            } else {
                ++removes;
                if (entry.cached) --live;
            }
            entry.cached = add;
            --entry.pending;
            if (!entry.cached && !entry.pending) entry = {};
            --depth;
            if (i < depth) memmove(queue + i, queue + i + 1, (depth - i) * sizeof(Request));
            queue[depth] = {};
            dirty = true;
            return true;
        }
        return false;
    }

    void reset() {
        cancelled += depth;
        depth = live = 0;
        memset(entries, 0, sizeof(entries));
        memset(queue, 0, sizeof(queue));
        dirty = true;
    }
};
}
