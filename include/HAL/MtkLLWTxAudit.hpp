#pragma once
#include "MtkAwdlData.hpp"

namespace MtkAwdl {
// Workloop-owned observations. None of these comparisons authorize a peer.
struct LLWTxAudit {
    unsigned owner=0, stale=0, both=0, shortFrame=0, source=0, destination=0, build=0, hal=0;
    unsigned busy=0, notReady=0, flushed=0, detached=0, lastError=0;
    uint64_t maxSkipUS=0;

    void age(uint64_t now, uint64_t queued) {
        if (now>=queued && now-queued>maxSkipUS) maxSkipUS=now-queued;
    }
    void discard(bool conflict, bool expired, uint64_t now, uint64_t queued) {
        if (conflict && expired) ++both;
        else if (conflict) ++owner;
        else ++stale;
        age(now,queued);
    }
    void failed(const uint8_t *eth, size_t n, const void *local, bool built,
                unsigned error, uint64_t now, uint64_t queued) {
        if (built) { ++hal; lastError=error; }
        else if (n<54) ++shortFrame;
        else if (memcmp(eth+6,local,6)) ++source;
        else {
            const uint8_t zero[6]{};
            if ((eth[0]&1) ? (eth[0]!=0x33 || eth[1]!=0x33) : !memcmp(eth,zero,6)) ++destination;
            else ++build;
        }
        age(now,queued);
    }
};
}
