#pragma once

#include <HAL/Awdl/AWDLVisitPlan.hpp>

namespace MwxOffchannel {

enum class Phase : uint8_t { Home, Entering, Away, Leaving, Recovery };

struct Channel {
    uint8_t primary, width, center;
};

struct Latency {
    uint32_t minimum, last, maximum;
    void record(uint64_t us) {
        last = uint32_t(us);
        if (!minimum || last < minimum) minimum = last;
        if (last > maximum) maximum = last;
    }
};

struct Visit {
    uint8_t channel;
    uint64_t end;
    uint16_t dwellMs, homeMs;
    bool active;
    bool aligned = false;
    uint8_t widthMhz = 20;
    uint64_t txStartUS = 0;
};

struct State {
    Phase phase;
    bool enabled, syncEnabled, twoGHz, disallowCh149, openUnicast, normalSwitch, paused, cancelled, dwellTuned, homeTuned;
    uint8_t urgentChannel, lastAwayChannel;
    uint64_t urgentUntil, lastAwayData, visitEnd, awaySince, latestReturn, visitEntryLeadUS, visitTxNotBefore;
    uint32_t managementVisit, awayMgmtInFlight;
    bool activeVisit, alignedVisit, discoveryBoost, lastSweepBoosted, visitPeerHeard;
    MtkAwdl::VisitPeerWindow peer;
    uint32_t sweepVisits, peerVisits;
    uint16_t visitDwellMs;
    // Leave time for the five-millisecond TX drain and a same-band radio move.
    static constexpr uint64_t returnMarginUS = 5000 + MtkAwdl::visitLeadUS;
    // Allow a full 6-slot peer burst (6 * 65.5 ms = 393 ms) plus ~20 ms entry/move overhead
    // without chopping the final slot mid-A-MPDU burst while staying under 500 ms AP DTIM margin.
    static constexpr uint64_t maxVisitUS = 450000;
    static constexpr uint64_t homeBusyGraceUS = 3000000;
    static constexpr uint64_t infraWindowUS = 100000;
    static constexpr uint32_t infraBusyBytes = 65536;
    static constexpr uint64_t infraBusyGraceUS = 2000000;
    uint16_t dwellMs, homeMs;
    uint8_t slots[16], home, away;
    uint8_t awayWidth, awayCenter;
    MtkAwdl::SessionMode sessionMode;
    uint8_t dataChannel, dataWidthMhz;
    bool allowHomeData;
    uint16_t minHomeGapMs;
    bool suppressHomeBusyBlock;
    uint8_t ownerMac[6], lastAwayMac[6];
    bool hasOwner;
    uint64_t homeSince, lastHomeData, homeBusyUntil, retryAfter, discoveryRetryAfter;
    uint64_t infraWindowStartUS, infraBusyUntil;
    uint32_t infraWindowBytes;
    uint8_t consecutivePmFails;
    uint32_t enters, returns, fails, pmFail, lastErr, rx, tx;
    uint32_t actionRx, localDataRx, dataAck, dataFailed;
    Latency enterTime, returnTime;

    bool matchesOwner(const uint8_t *mac) const {
        return hasOwner && mac && memcmp(ownerMac, mac, 6) == 0;
    }
    void setOwner(const uint8_t *mac) {
        if (mac ? matchesOwner(mac) : !hasOwner) return;
        visitPeerHeard = false;
        // Preserve the first unicast of a discovery handshake only for its sender.
        if (!mac || memcmp(lastAwayMac, mac, sizeof(lastAwayMac))) {
            lastAwayData = 0;
            lastAwayChannel = 0;
        }
        hasOwner = mac != nullptr;
        if (mac) memcpy(ownerMac, mac, sizeof(ownerMac));
        else memset(ownerMac, 0, sizeof(ownerMac));
    }
    uint8_t awayWidthMhz() const {
        if (phase != Phase::Away) return 20;
        if (awayWidth == 2) return 80;
        if (awayWidth == 1) return 40;
        return 20;
    }

    static uint16_t clamp(int value, int low, int high) {
        return uint16_t(value < low ? low : value > high ? high : value);
    }
    bool inVisit() const {
        return phase == Phase::Entering || phase == Phase::Away || phase == Phase::Leaving;
    }
    uint8_t physical() const {
        return phase == Phase::Home ? home : phase == Phase::Away ? away : 0;
    }
    bool foreignReceiver(uint8_t channel, const uint8_t *frame, size_t length, const uint8_t *local) const {
        return phase != Phase::Home && away && channel == away && length >= 10 &&
            !(frame[4] & 1) && memcmp(frame + 4, local, 6) != 0;
    }
    uint64_t txUntil() const {
        if (phase != Phase::Away || cancelled || visitEnd <= MtkAwdl::visitTxMarginUS)
            return 0;
        const uint64_t close = visitEnd - MtkAwdl::visitTxMarginUS;
        return visitTxNotBefore < close ? close : 0;
    }
    uint64_t txNotBefore() const {
        return phase == Phase::Away && !cancelled && !visitPeerHeard ? visitTxNotBefore : 0;
    }
    bool canTransmitData(uint64_t now) const {
        return now >= txNotBefore() && now < txUntil();
    }
    bool noteAwayPeerRx(uint8_t ch, const uint8_t *mac) {
        if (!mac || ch != away || (hasOwner && !matchesOwner(mac)) || !txNotBefore() || !txUntil())
            return false;
        visitPeerHeard = true;
        return true;
    }
    void clearManagement() {
        // A late TX_FREE from an earlier visit must not debit the current visit.
        if (++managementVisit == 0) ++managementVisit;
        awayMgmtInFlight = 0;
    }
    bool accepts(uint8_t ch) const {
        return ch != home && MtkAwdl::visitSocialChannel(ch, twoGHz, !disallowCh149);
    }
    uint8_t windowChannel() const {
        return phase == Phase::Entering ? away : phase == Phase::Leaving ? home : physical();
    }
    void noteAwayData(uint8_t ch, const uint8_t *mac, uint64_t now) {
        if (phase != Phase::Away || cancelled || ch != away || !mac || (hasOwner && !matchesOwner(mac)))
            return;
        memcpy(lastAwayMac, mac, sizeof(lastAwayMac));
        lastAwayChannel = ch;
        lastAwayData = now;
        const auto request = plan(now);
        if (request.channel == ch && request.active && request.end > visitEnd)
            applyPlan(request);
    }
    bool peerAligned(uint64_t now) const {
        return accepts(peer.channel) && peer.mask && now < peer.validUntilUS;
    }
    uint64_t entryLead(uint8_t target) const {
        return MtkAwdl::visitEntryLead(enterTime.last, home, target);
    }
    Visit plan(uint64_t now) const {
        if (peerAligned(now)) {
            const bool liveAwayTraffic = phase == Phase::Away && away == peer.channel && lastAwayChannel == away &&
                lastAwayData && now >= lastAwayData && now - lastAwayData < 200000;
            const bool stayActive = liveAwayTraffic && peer.sparse();
            const uint64_t lead = entryLead(peer.channel);
            auto run = peer.nextRun(now, phase == Phase::Away ? 0 : lead);
            // If we arrived on the away channel slightly ahead of the scheduled slot start
            // (because of entry lead), wait in place for it instead of cancelling the visit
            // even if enterTime.last just shrank below the lead used to enter. Also tolerate
            // small peer phase jitter during Phase::Entering so an in-flight pm1/move is not
            // self-cancelled mid-transition.
            const uint64_t arrivalLead = visitEntryLeadUS > lead ? visitEntryLeadUS : lead;
            if (away == peer.channel && run.endUS && run.enterUS > now) {
                const uint64_t enteringSlack =
                    (visitEntryLeadUS > lead ? visitEntryLeadUS - lead : 0) + 10000ULL;
                const uint64_t maxEarly = phase == Phase::Away ? arrivalLead :
                    (phase == Phase::Entering ?
                        (enteringSlack > arrivalLead ? arrivalLead : enteringSlack) : 0);
                if (maxEarly && run.enterUS - now <= maxEarly)
                    run.enterUS = now;
            }
            if (stayActive) {
                const auto extended = peer.extendRun(now);
                if (extended.endUS && (!run.endUS || run.enterUS > now || extended.endUS > run.endUS))
                    run = extended;
            }
            // Mid-sweep handshake protection: if a sparse peer just sent us unicast data on
            // this away channel (< 50 ms ago) during an unaligned Discovery sweep, hold the
            // visit briefly (~80 ms, capped by latestReturn) instead of cancelling immediately
            // when the peer's stale idle schedule says an awayMask slot is active.
            if (!alignedVisit && stayActive && now - lastAwayData < 50000 &&
                (!run.endUS || run.enterUS > now)) {
                run = {now, lastAwayData + 80000};
            }
            if (!run.endUS || run.enterUS > now) return {};
            const uint16_t gap = minHomeGapMs ? minHomeGapMs :
                (sessionMode == MtkAwdl::SessionMode::OffChannelSession ? 60 : 100);
            const uint8_t widthMhz = (peer.channel >= 36 && peer.widthMhz >= 40) ? peer.widthMhz : 20;
            return {peer.channel, run.endUS, dwellTuned ? dwellMs : uint16_t(maxVisitUS / 1000),
                    clamp(homeTuned ? homeMs : gap, gap, 2000), true, true, widthMhz, run.slotStartUS};
        }

        // Weight discovery by the host plan. Give a less frequent social channel
        // one turn in four without tying any visit to a local EAW boundary.
        const uint8_t social[] = {149, 44, 6};
        unsigned weight[3] = {};
        for (auto ch : slots) {
            for (unsigned i = 0; i < 3; ++i)
                if (ch == social[i] && accepts(ch)) ++weight[i];
        }
        unsigned primary = 0;
        for (unsigned i = 1; i < 3; ++i)
            if (weight[i] > weight[primary]) primary = i;
        if (!weight[primary]) return {};
        uint8_t target = social[primary];
        if ((sweepVisits & 3) == 3) {
            uint8_t others[2];
            unsigned count = 0;
            for (unsigned i = 0; i < 3; ++i)
                if (i != primary && weight[i]) others[count++] = social[i];
            if (count) target = others[(sweepVisits / 4) % count];
        }
        const bool urgent = accepts(urgentChannel) && now < urgentUntil;
        const bool sessionTarget = sessionMode == MtkAwdl::SessionMode::OffChannelSession &&
            accepts(dataChannel);
        const bool data = accepts(lastAwayChannel) && lastAwayData && now - lastAwayData < 2000000 &&
            (!sessionTarget || lastAwayChannel == dataChannel);
        // A receive transfer can run on a peer channel that is not one of the
        // social channels we accept for discovery (for example the infra
        // channel). Latch the away-data boost on any recent away RX/TX, or the
        // schedule stays at the 60/250 discovery cadence and caps AirDrop at
        // ~19 Mbps even though the radio is 80 MHz.
        const bool recentAwayData = lastAwayData && now - lastAwayData < 2000000;
        if (urgent) target = urgentChannel;
        else if (sessionTarget) target = dataChannel;
        else if (data) target = lastAwayChannel;
        else if (phase != Phase::Home && memchr(slots, away, sizeof(slots)) && accepts(away))
            target = away;

        const bool boost = discoveryBoost || urgent || data || sessionTarget || recentAwayData;
        const bool busyInfra = infraBusy(now);
        // Including two 9 ms moves, the boosted cadence covers the 3+2-slot discovery
        // sequence across all 32/32 phases in at most two visits while leaving ~60% for
        // home. When infrastructure Wi-Fi (en1) carries sustained bulk traffic (>= 64 KB/100 ms,
        // e.g. Same-LAN AirDrop over en1 or a large download) and there is no urgent or active
        // away AWDL traffic, back off discovery sweeps instead of stalling en1 every 250 ms:
        // - Idle Discovery (boost=0): 50 ms every 2500 ms (~2% airtime; passive Everyone peers still discoverable)
        // - Boosted Discovery (boost=1, no urgent/data): 120 ms every 1000 ms (~10% airtime)
        // - Urgent / live away data / peerAligned: full unthrottled AWDL cadence.
        // Tune 5 GHz sweeps to 80 MHz (clamped by mwx_offchan_resolve_channel) so
        // 20/40/80 MHz VHT/HE frames are all decoded without width-mismatch deafness.
        uint16_t dwell = dwellMs;
        uint16_t gap = homeMs;
        if (boost) {
            if (busyInfra && !urgent && !data && !recentAwayData) {
                if (!dwellTuned) dwell = 120;
                if (!homeTuned) gap = 1000;
            } else {
                if (!dwellTuned) dwell = 270;
                if (!homeTuned) gap = lastSweepBoosted && !urgent && !data && !recentAwayData ? 420 : 100;
            }
        } else if (busyInfra) {
            if (!dwellTuned) dwell = 50;
            if (!homeTuned) gap = 2500;
        }
        const uint8_t sweepWidth = target >= 36 ? 80 : 20;
        return {target, UINT64_MAX, dwell, gap, boost, false, sweepWidth};
    }
    // Data-plane channel gates:
    // - HomeOnly / HomeSession / Discovery serve WCID 14 + BA only on home.
    // - OffChannelSession serves away dataChannel, and shares home only when allowHomeData is true
    //   (same-band 5 GHz matching width where the peer also schedules home slots).
    bool homeDataAllowed(uint8_t channel, uint8_t homeTxChannel) const {
        return phase == Phase::Home && homeTxChannel && channel == homeTxChannel &&
            (sessionMode != MtkAwdl::SessionMode::OffChannelSession || allowHomeData);
    }
    bool awayDataAllowed(uint8_t channel) const {
        return phase == Phase::Away && !cancelled && away && channel == away &&
            sessionMode == MtkAwdl::SessionMode::OffChannelSession;
    }
    void noteHomeActivity(uint64_t now, bool data = true) {
        if (data) lastHomeData = now;
        const uint64_t until = now + homeBusyGraceUS;
        if (until > homeBusyUntil) homeBusyUntil = until;
    }
    void noteInfraData(uint32_t bytes, uint64_t now) {
        if (!enabled || !bytes) return;
        if (!infraWindowStartUS || now < infraWindowStartUS || now - infraWindowStartUS >= infraWindowUS) {
            infraWindowStartUS = now;
            infraWindowBytes = bytes;
        } else {
            infraWindowBytes += bytes;
        }
        if (infraWindowBytes >= infraBusyBytes) {
            const uint64_t until = now + infraBusyGraceUS;
            if (until > infraBusyUntil) infraBusyUntil = until;
        }
    }
    bool infraBusy(uint64_t now) const {
        return infraBusyUntil && now < infraBusyUntil;
    }
    bool due(uint64_t now, Visit &visit) const {
        if (phase != Phase::Home || !enabled || !syncEnabled || paused || !home || now < retryAfter ||
            sessionMode == MtkAwdl::SessionMode::HomeOnly ||
            sessionMode == MtkAwdl::SessionMode::HomeSession)
            return false;
        const bool suppressBusy = suppressHomeBusyBlock ||
            sessionMode == MtkAwdl::SessionMode::OffChannelSession;
        if (!suppressBusy &&
            ((lastHomeData && now - lastHomeData < 500000) ||
             (homeBusyUntil && now < homeBusyUntil)))
            return false;
        visit = plan(now);
        if (!visit.aligned && !visit.active && now < discoveryRetryAfter)
            return false;
        return visit.channel && now - homeSince >= uint64_t(visit.homeMs) * 1000 &&
            visit.end >= now + (visit.aligned ? 30000 : 20000);
    }

    void applyPlan(Visit request) {
        activeVisit = request.active;
        alignedVisit = request.aligned;
        visitTxNotBefore = request.aligned && request.txStartUS > 1000ULL ? request.txStartUS - 1000ULL : 0;
        visitDwellMs = request.dwellMs;
        visitEnd = request.end < latestReturn ? request.end : latestReturn;
        if (phase == Phase::Away) {
            const auto dwellEnd = awaySince + uint64_t(request.dwellMs) * 1000;
            if (dwellEnd < visitEnd) visitEnd = dwellEnd;
        }
    }

    // The caller holds the workloop gate on the state-queue worker. Each wait releases it.
    template<class Radio>
    void visit(Radio &radio, Channel base, Visit request, Channel visitOverride = {}) {
        const auto target = request.channel;
        const Channel visitChannel = visitOverride.primary ? visitOverride : Channel{target, 0, target};
        visitEntryLeadUS = entryLead(target);
        visitPeerHeard = false;
        latestReturn = radio.now() + maxVisitUS - returnMarginUS;
        applyPlan(request);
        cancelled = false;
        clearManagement();
        away = target;
        awayWidth = visitChannel.width;
        awayCenter = visitChannel.center;
        phase = Phase::Entering;
        radio.changed();
        uint64_t retryUS = 25000;
        bool pmSent = false;
        bool pmFailed = false;
        bool moved = false;
        int error = radio.drain();
        if (!error && !cancelled) {
            error = radio.pm1(pmSent);
            if (error) {
                if (!cancelled) {
                    ++pmFail;
                    pmFailed = true;
                } else {
                    error = 0;
                }
            } else {
                consecutivePmFails = 0;
            }
        }
        if (!error && !cancelled && radio.now() < visitEnd) {
            moved = true;
            const uint32_t filter = radio.filter();
            const bool crossBand = (base.primary <= 14) != (target <= 14);
            uint64_t start = radio.now();
            retryUS = 500000;
            error = radio.move(visitChannel, crossBand);
            const bool willDwell = !error && !cancelled && radio.now() < visitEnd;
            radio.restore(filter, target, willDwell);
            enterTime.record(radio.now() - start);
            if (!error) ++enters;
            if (willDwell && radio.now() < visitEnd) {
                phase = Phase::Away;
                lastSweepBoosted = activeVisit && !alignedVisit;
                if (alignedVisit) ++peerVisits;
                else ++sweepVisits;
                awaySince = radio.now();
                if (visitTxNotBefore <= awaySince) visitTxNotBefore = 0;
                const uint64_t dwellEnd = awaySince + uint64_t(visitDwellMs) * 1000;
                if (dwellEnd < visitEnd) visitEnd = dwellEnd;
                radio.changed();
                while (!cancelled && radio.now() < visitEnd) {
                    radio.servicePeer();
                    if (cancelled || radio.now() >= visitEnd) break;
                    radio.sleepUntil(visitEnd);
                }
                radio.waitPeerIdle();
            }
            // A timed-out switch may still complete in firmware. Restore home even then.
            visitTxNotBefore = 0;
            phase = Phase::Leaving;
            radio.changed();
            (void)radio.drain();
            radio.closeVisitRx();
            start = radio.now();
            bool returned = false;
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                int back = radio.move(base, crossBand);
                radio.restore(filter, base.primary);
                if (!back) { ++returns; returned = true; break; }
                ++fails;
                lastErr = uint32_t(back);
                paused = true;
            }
            returnTime.record(radio.now() - start);
            if (!returned) {
                phase = Phase::Recovery;
                away = awayWidth = awayCenter = 0;
                radio.changed();
                return;
            }
        }
        const auto finished = radio.now();
        if (moved) homeSince = finished;
        if (error) {
            ++fails;
            if (!paused) lastErr = uint32_t(error);
            if (pmFailed && !cancelled) {
                if (consecutivePmFails < 6) ++consecutivePmFails;
                if (alignedVisit || activeVisit) {
                    const unsigned shift = consecutivePmFails > 3 ? 3 : consecutivePmFails - 1;
                    retryUS = 80000ULL << shift;
                    retryAfter = finished + retryUS;
                } else {
                    if (infraBusy(finished)) {
                        retryUS = 1000000ULL;
                    } else {
                        const unsigned shift = consecutivePmFails > 2 ? 2 : consecutivePmFails - 1;
                        retryUS = 250000ULL << shift;
                    }
                    // Discovery PM1 backoff must not block subsequent aligned/urgent AirDrop visits.
                    discoveryRetryAfter = finished + retryUS;
                    retryAfter = finished + 25000ULL;
                }
            } else {
                retryAfter = finished + retryUS;
            }
        } else if (!cancelled) {
            consecutivePmFails = 0;
        }
        visitTxNotBefore = 0;
        phase = Phase::Home;
        away = 0;
        awayWidth = 0;
        awayCenter = 0;
        if (pmSent) radio.pm0();
        radio.resume();
        radio.changed();
    }
};
} // namespace MwxOffchannel
