#pragma once
#include "MtkAwdlAnnouncement.hpp"

namespace MtkAwdl {

// IO80211 identifies completions by MAC, so each destination can have only
// one pending request. The HAL tracks a single TX-free serial across peers,
// which limits hardware submission to one unicast MI at a time.
struct UnicastMI {
    static constexpr unsigned capacity = 4;
    static constexpr uint64_t completionTimeoutUS = 1500000;
    enum class Phase : uint8_t { Free, Queued, Submitted };
    struct Frame {
        Phase phase;
        uint8_t mac[6];
        uint16_t length;
        uint64_t acceptedUS;
        uint32_t token;
        uint8_t body[masterIndicationMax];

        size_t build(const uint8_t *local, uint64_t now, uint8_t *out, size_t cap) const {
            size_t written = 0;
            if (phase != Phase::Queued || cap < 40u + length || !memcmp(local, mac, 6) ||
                ItlAWDL::buildTransportProbe(local, uint32_t(now), out, cap, &written)
                    != ItlAWDL::BuildResult::Ready) return 0;
            memcpy(out + 4, mac, 6);
            memcpy(out + written, body, length);
            return written + length;
        }
    };
    Frame frames[capacity]{};
    unsigned inFlight = capacity, next = 0, pending = 0;
    unsigned submitted = 0, ok = 0, noAck = 0, expired = 0, cancelled = 0;
    unsigned invalid = 0, refused = 0, failed = 0, lastError = 0;
    bool dirty = false;

    bool references(const uint8_t *mac) const {
        for (const auto &f : frames)
            if (f.phase != Phase::Free && !memcmp(f.mac, mac, 6)) return true;
        return false;
    }

    enum class Result { Accepted, Invalid, Busy };

    // The caller holds the peer manager gate. Validate the template bounds
    // and copy the TLVs verbatim so service-specific payloads stay opaque.
    Result capture(const uint8_t *mac, const void *provided, size_t n,
                   const uint8_t *owned, size_t ownedLength, uint64_t now) {
        dirty = true;
        if (!mac || !electionAddress(mac) || !owned || provided != owned ||
            !n || n != ownedLength || n > masterIndicationMax) {
            ++invalid;
            return Result::Invalid;
        }
        for (size_t pos = 0; pos < n;) {
            if (n - pos < 3) { ++invalid; return Result::Invalid; }
            const size_t size = 3u + ItlAWDL::read16(owned + pos + 1);
            if (size > n - pos) { ++invalid; return Result::Invalid; }
            pos += size;
        }
        if (!references(mac)) {
            for (auto &f : frames) {
                if (f.phase != Phase::Free) continue;
                memcpy(f.mac, mac, 6);
                memcpy(f.body, owned, n);
                f.length = uint16_t(n);
                f.acceptedUS = now;
                f.phase = Phase::Queued;
                ++pending;
                return Result::Accepted;
            }
        }
        ++refused;
        return Result::Busy;
    }

    template<class Eligible>
    Frame *ready(Eligible eligible) {
        if (inFlight != capacity) return nullptr;
        for (unsigned i = 0; i < capacity; ++i) {
            const unsigned slot = (next + i) % capacity;
            auto &f = frames[slot];
            if (f.phase == Phase::Queued && eligible(f.mac)) {
                next = (slot + 1) % capacity;
                return &f;
            }
        }
        return nullptr;
    }

    void sent(Frame &f, uint32_t serial) {
        f.phase = Phase::Submitted;
        f.token = serial;
        inFlight = unsigned(&f - frames);
        memset(f.body, 0, f.length);
        ++submitted;
        dirty = true;
    }

    void finish(Frame &f, bool success, uint8_t (&event)[7]) {
        memcpy(event, f.mac, 6);
        event[6] = success ? 0 : 0xda;
        if (f.phase == Phase::Submitted) inFlight = capacity;
        memset(&f, 0, sizeof(f));
        --pending;
        dirty = true;
    }

    bool completion(uint64_t now, const AnnouncementCompletions &counts, uint8_t (&event)[7]) {
        if (inFlight != capacity) {
            auto &f = frames[inFlight];
            if (counts.umiDone == f.token) {
                if (counts.umiStatus) ++noAck;
                else ++ok;
                finish(f, !counts.umiStatus, event);
                return true;
            }
        }
        for (auto &f : frames) {
            if (f.phase == Phase::Free) continue;
            if (now >= f.acceptedUS && now - f.acceptedUS < completionTimeoutUS) continue;
            ++expired;
            finish(f, false, event);
            return true;
        }
        return false;
    }

    void reset() {
        cancelled += pending;
        memset(frames, 0, sizeof(frames));
        inFlight = capacity;
        next = pending = 0;
        dirty = true;
    }
};
}
