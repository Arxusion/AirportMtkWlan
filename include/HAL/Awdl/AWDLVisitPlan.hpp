#pragma once

#include <stdint.h>
#include <string.h>
#include "AWDLSessionState.hpp"
#include "AWDLPeerSchedule.hpp"

namespace MtkAwdl {
constexpr uint64_t visitPeriodUS = 65536;
constexpr uint64_t visitLeadUS = 10000;
constexpr uint64_t visitTxMarginUS = 15000;
constexpr uint64_t peerTxHoldUS = 800000;
// Away-channel sync holdover: an iPhone in Idle/Low Power on ch 149 is often heard
// every 2.1-3.1 s across off-channel sweeps; crystal drift over 6 s is < 0.15 ms (< 1% AW).
constexpr uint64_t awayScheduleFreshUS = 6000000;
// Non-aliasing blind-search MIF cadence (21 ms = 1 AW + 4.616 ms): sweeps a full 16.384 ms
// AW in 4 steps (~63 ms) so blind away discovery cannot phase-lock in a peer's doze gap.
constexpr uint64_t awayBlindMifPeriodUS = 21000;
constexpr uint64_t awayAwStartWindowUS = 6000;
constexpr uint64_t awayRxReplyMinIntervalUS = 32000;
constexpr uint64_t awayRxReplyPendingWindowUS = 10000;

struct AwayMifTimingDecision {
    bool sendNow = true;
    bool aligned = false;
    bool rxReply = false;
    uint64_t deferUS = 0;
};

inline AwayMifTimingDecision evaluateAwayMifTiming(const ItlAWDL::PeerSchedule *schedule,
                                                   uint64_t nowUS,
                                                   bool airDropBoost,
                                                   bool rxReplyPending)
{
    const bool usable = schedule && schedule->timingUsable(nowUS, true, awayScheduleFreshUS) &&
        schedule->presentEntries() > 0;
    const uint64_t fallbackDelay = airDropBoost ? awayBlindMifPeriodUS : 225280ULL;
    auto nextAlignedDelay = [&]() -> uint64_t {
        if (!usable) return fallbackDelay;
        const uint64_t minStep = airDropBoost ? 26000ULL : 210000ULL;
        const uint64_t ahead = schedule->usUntilPresentAw(nowUS + minStep, true, awayScheduleFreshUS);
        return ahead ? (minStep + ahead) : fallbackDelay;
    };
    if (rxReplyPending)
        return {true, usable, true, nextAlignedDelay()};
    if (usable) {
        if (!schedule->inPresentAwStart(nowUS, awayAwStartWindowUS, true, awayScheduleFreshUS)) {
            const uint64_t delay = schedule->usUntilPresentAw(nowUS, true, awayScheduleFreshUS);
            if (delay && delay <= visitPeriodUS * 4)
                return {false, true, false, delay};
        }
        return {true, true, false, nextAlignedDelay()};
    }
    return {true, false, false, fallbackDelay};
}

inline bool visitSocialChannel(uint32_t channel, bool twoGHz, bool ch149Allowed = true)
{
    return (channel == 149 && ch149Allowed) || channel == 44 || (twoGHz && channel == 6);
}

constexpr uint64_t visitPeerFreshUS = sessionPeerFreshUS;

inline bool sequenceContainsChannel(const uint8_t (&channels)[16], uint8_t channel)
{
    return sequenceContains(channels, channel);
}

// Route unicast TX using the unified per-peer locality classifier:
// SameChannel peers ALWAYS route to home; OffChannel peers route to their social channel.
template <class Observations>
uint8_t peerTxChannel(const Observations &peers, const uint8_t *dst,
                      const MacRadioProfile &radio, uint8_t physical, uint64_t now,
                      const AwayProbeTracker *probe = nullptr)
{
    if (dst[0] & 1) return 0;
    const auto cls = classifyPeer(peers, dst, radio, now, probe);
    if (cls.isSameChannel())
        return radio.homeChannel;
    if (cls.isOffChannel()) {
        if (physical && physical != radio.homeChannel && radio.canVisitSocial(physical)) {
            for (const auto &peer : peers) {
                if (!peer.frames || peer.channel != physical || memcmp(peer.address, dst, 6)) continue;
                const auto heard = peer.lastFrameUS > peer.lastDataRxUS ? peer.lastFrameUS : peer.lastDataRxUS;
                if (heard && now >= heard && now - heard < sessionPeerEvidenceUS)
                    return physical;
            }
        }
        return cls.preferredChannel;
    }
    return 0;
}

template <class Observations>
uint8_t peerTxChannel(const Observations &peers, const uint8_t *dst, uint8_t home,
                      uint8_t physical, bool twoGHz, uint64_t now, bool homeAllowed = true)
{
    MacRadioProfile radio{};
    radio.homeChannel = home;
    radio.homeAllowed = homeAllowed;
    radio.offchanEnabled = true;
    radio.allow2GVisits = twoGHz;
    return peerTxChannel(peers, dst, radio, physical, now);
}

struct VisitTraffic {
    uint8_t address[6], channel;
    uint64_t timeUS;

    bool matches(const uint8_t *peer, uint8_t ch) const {
        return timeUS && channel == ch && !memcmp(address, peer, 6);
    }
};

struct VisitRun {
    uint64_t enterUS, endUS;
    uint64_t slotStartUS = 0;
};

inline uint64_t visitEntryLead(uint32_t lastEnterUS, uint8_t homeChannel, uint8_t targetChannel)
{
    const bool crossBand = homeChannel && targetChannel && ((homeChannel <= 14) != (targetChannel <= 14));
    uint64_t lead = crossBand ? 26000 : visitLeadUS;
    if (lastEnterUS) {
        const uint64_t measured = uint64_t(lastEnterUS) + 6000;
        if (measured > lead) lead = measured;
    }
    return lead > 35000 ? 35000 : lead;
}

struct VisitPeerWindow {
    uint64_t cyclePhaseUS, validUntilUS;
    uint32_t periodUS;
    uint16_t mask;
    uint8_t channel;
    uint16_t awayMask = 0;
    uint8_t widthMhz = 20;
    uint8_t channels[16] = {};
    uint8_t address[6] = {};

    unsigned slotCount() const {
        unsigned n = 0;
        for (unsigned m = mask; m; m &= m - 1) ++n;
        return n;
    }
    bool sparse() const { return slotCount() <= 3; }

    // cyclePhaseUS is the local clock modulo one peer cycle at the start of slot zero.
    VisitRun nextRun(uint64_t now, uint64_t lead = visitLeadUS) const {
        if (!mask || !periodUS || now >= validUntilUS) return {};
        const uint64_t look = now + lead;
        const uint64_t cycle = uint64_t(periodUS) * 16;
        const uint64_t curPhase = (now % cycle + cycle - cyclePhaseUS) % cycle;
        const unsigned curSlot = unsigned(curPhase / periodUS);
        const uint64_t phase = (look % cycle + cycle - cyclePhaseUS) % cycle;
        unsigned slot = unsigned(phase / periodUS);
        uint64_t end = look + periodUS - phase % periodUS;
        uint64_t enter = now;
        const bool alreadyOnChannel = (mask & (1u << curSlot)) != 0 &&
            (slot == curSlot || (lead < periodUS && slot == ((curSlot + 1) & 15)));
        uint64_t slotStart = alreadyOnChannel ? 0 : (look - phase % periodUS);
        while (!(mask & (1u << slot))) {
            enter = end - lead;
            slotStart = end;
            end += periodUS;
            slot = (slot + 1) & 15;
        }
        for (unsigned i = 1; i < 16 && (mask & (1u << ((slot + i) & 15))); ++i)
            end += periodUS;
        if (end > validUntilUS) end = validUntilUS;
        return enter < end ? VisitRun{enter, end, slotStart} : VisitRun{};
    }

    // While already on the peer's channel with active traffic, allow staying across
    // unspecified (0) extension slots until an explicitly different channel slot.
    VisitRun extendRun(uint64_t now) const {
        if (!mask || !periodUS || now >= validUntilUS) return {};
        const uint64_t cycle = uint64_t(periodUS) * 16;
        const uint64_t phase = (now % cycle + cycle - cyclePhaseUS) % cycle;
        const unsigned slot = unsigned(phase / periodUS);
        if (awayMask & (1u << slot)) return {};
        uint64_t end = now + periodUS - phase % periodUS;
        for (unsigned i = 1; i < 16 && !(awayMask & (1u << ((slot + i) & 15))); ++i)
            end += periodUS;
        if (end > validUntilUS) end = validUntilUS;
        return now < end ? VisitRun{now, end} : VisitRun{};
    }
};

struct VisitIntent {
    VisitPeerWindow peer{};
    uint64_t urgentUntil = 0;
    uint8_t urgentChannel = 0;
    bool discoveryBoost = false;
    SessionMode sessionMode = SessionMode::Discovery;
    uint8_t dataChannel = 0;
    uint8_t dataWidthMhz = 20;
    bool allowHomeData = true;
    uint16_t minHomeGapMs = 100;
    bool suppressHomeBusyBlock = false;
    uint8_t ownerMac[6] = {};
    bool hasOwner = false;
};

inline bool discoveryBoostActive(const uint8_t (&slots)[16], uint8_t infraChannel, bool twoGHz,
                                 bool hasAirDropPtr, bool hasAirDrop, bool ch149Allowed = true) {
    if (hasAirDropPtr || hasAirDrop) return true;
    unsigned socialSlots = 0;
    for (uint8_t ch : slots)
        if (ch != infraChannel && visitSocialChannel(ch, twoGHz, ch149Allowed))
            ++socialSlots;
    return socialSlots >= 4;
}

// Choose the winning fresh peer on an away visit channel for election and clock sync
// without touching home-channel peerSchedule calibration.
template <class Observation, size_t N>
const Observation *selectVisitAnnouncementPeer(const Observation (&peers)[N], uint8_t channel,
                                               const uint8_t *local, const VisitTraffic &ack,
                                               const VisitTraffic &held, uint64_t now,
                                               uint64_t staleUS) {
    if (!channel || !local) return nullptr;
    auto validElection = [&](const Observation &p) {
        const auto &e = p.election;
        if (!e.heardUS || now < e.heardUS || now - e.heardUS >= staleUS || !e.metric || e.hops >= 10)
            return false;
        if (!memcmp(e.master, local, 6) || !memcmp(e.peer, local, 6)) return false;
        for (unsigned i = 0; i < e.treeSize && i < 11; ++i)
            if (!memcmp(e.tree[i], local, 6)) return false;
        return true;
    };
    auto validSchedule = [&](const Observation &p) {
        return p.lastScheduleUS && now >= p.lastScheduleUS && now - p.lastScheduleUS < staleUS;
    };
    auto activeScore = [&](const Observation &p) -> uint64_t {
        uint64_t score = p.lastDataRxUS;
        if (ack.matches(p.address, channel) && ack.timeUS > score) score = ack.timeUS;
        if (held.matches(p.address, channel) && now >= held.timeUS &&
            now - held.timeUS < peerTxHoldUS && held.timeUS > score)
            score = held.timeUS;
        return score && now >= score && now - score < visitPeerFreshUS ? score : 0;
    };

    const Observation *best = nullptr;
    bool bestHasElection = false;
    bool bestHasSchedule = false;
    uint64_t bestActive = 0;
    for (const auto &p : peers) {
        if (!p.frames || p.channel != channel) continue;
        const bool hasElection = validElection(p);
        const bool hasSchedule = validSchedule(p);
        if (!hasElection && !hasSchedule) continue;
        const uint64_t active = activeScore(p);
        bool better = !best;
        if (!better && hasElection != bestHasElection) {
            better = hasElection;
        } else if (!better && hasElection) {
            const auto &a = p.election;
            const auto &b = best->election;
            if (a.metric != b.metric) {
                better = a.metric > b.metric;
            } else if (a.counter != b.counter) {
                better = a.counter > b.counter;
            } else {
                const int cmpMaster = memcmp(a.master, b.master, 6);
                if (cmpMaster != 0) {
                    better = cmpMaster > 0;
                } else if (a.hops != b.hops) {
                    better = a.hops < b.hops;
                } else if (hasSchedule != bestHasSchedule) {
                    better = hasSchedule;
                } else if ((active != 0) != (bestActive != 0)) {
                    better = active != 0;
                } else if (active != bestActive) {
                    better = active > bestActive;
                } else {
                    better = a.heardUS > b.heardUS;
                }
            }
        } else if (!better) {
            if ((active != 0) != (bestActive != 0)) better = active != 0;
            else if (active != bestActive) better = active > bestActive;
            else better = p.lastScheduleUS > best->lastScheduleUS;
        }
        if (better) {
            best = &p;
            bestHasElection = hasElection;
            bestHasSchedule = hasSchedule;
            bestActive = active;
        }
    }
    return best;
}

template <class Observations, class Observation>
bool peerReachableOnHome(const Observations &peers, const Observation &peer,
                         uint8_t home, uint64_t now, bool homeAllowed = true) {
    if (!home || !homeAllowed) return false;
    MacRadioProfile radio{};
    radio.homeChannel = home;
    radio.homeAllowed = homeAllowed;
    radio.offchanEnabled = true;
    radio.allow2GVisits = true;
    return classifyPeer(peers, peer.address, radio, now).isSameChannel();
}

constexpr uint64_t visitOwnerStickyUS = 1500000ULL;

template <class Observations>
VisitPeerWindow activeVisitPeer(const Observations &peers, const MacRadioProfile &radio,
                                const VisitTraffic &ack, const VisitTraffic &held, uint64_t now,
                                const uint8_t *preferredOwner = nullptr,
                                const AwayProbeTracker *probe = nullptr) {
    VisitPeerWindow best{};
    uint64_t latest = 0;
    uint64_t bestScheduleUS = 0;
    bool selectedStickyOwner = false;
    bool selectedHeld = false;
    bool selectedActiveData = false;
    for (const auto &p : peers) {
        if (!p.frames || !p.channel || !p.lastScheduleUS ||
            now < p.lastScheduleUS || now - p.lastScheduleUS >= sessionPeerEvidenceUS)
            continue;
        const auto cls = classifyPeer(peers, p.address, radio, now, probe);
        if (!cls.isOffChannel()) continue;
        const uint8_t target = cls.preferredChannel;
        if (!target || !radio.canVisitSocial(target)) continue;
        if (!cls.dominantSocial && p.channel != target && !sequenceContains(p.sync.channels, target))
            continue;

        const bool pending = held.matches(p.address, target) && now >= held.timeUS &&
            now - held.timeUS < peerTxHoldUS;
        // Per-(peer, channel) data evidence: home-channel RX must never renew an away session.
        uint64_t active = (p.channel == target) ? p.lastDataRxUS : 0;
        for (const auto &other : peers) {
            if (!other.frames || memcmp(other.address, p.address, 6)) continue;
            if (other.channel == target && other.lastDataRxUS > active)
                active = other.lastDataRxUS;
        }
        if (ack.matches(p.address, target) && ack.timeUS > active) active = ack.timeUS;
        uint64_t until = active ? active + visitPeerFreshUS : 0;
        const bool hasActiveData = until && now < until;
        const bool isStickyOwner = preferredOwner &&
            !memcmp(p.address, preferredOwner, 6) &&
            hasActiveData && now >= active && now - active < visitOwnerStickyUS;
        if (pending) {
            if (held.timeUS + peerTxHoldUS > until) until = held.timeUS + peerTxHoldUS;
            if (held.timeUS > active) active = held.timeUS;
        }
        // Bounded away verification probe: when a peer advertises a dominant 5 GHz social
        // channel while active on home, drive aligned away visits strictly within the
        // tracker's finite probe deadline instead of infinitely renewing on home traffic.
        const uint64_t probeUntil = (probe && cls.dominantSocial) ?
            probe->probeDeadlineUS(p.address, target, now) : 0;
        if (probeUntil > until) {
            until = probeUntil;
            if (probe->startedUS > active) active = probe->startedUS;
        }
        // Only follow off-channel (including dominant-social 149/80x11) peers that
        // actually have active away data or pending TX with this Mac. An active
        // OffChannelSession owner with recent traffic (<1.5 s) keeps ownership
        // against bystander bursts on the same social channel, while still handing
        // off promptly once idle.
        if (now >= until) continue;
        if (selectedStickyOwner && !isStickyOwner) continue;
        if (selectedStickyOwner == isStickyOwner) {
            if (selectedActiveData && !hasActiveData) continue;
            if (selectedActiveData == hasActiveData) {
                if (selectedHeld && !pending) continue;
                if (selectedHeld == pending &&
                    (active < latest || (active == latest && p.lastScheduleUS <= bestScheduleUS)))
                    continue;
            }
        }
        uint16_t mask = 0, awayMask = 0;
        for (unsigned i = 0; i < 16; ++i) {
            if (p.sync.channels[i] == target) mask |= uint16_t(1u << i);
            else if (p.sync.channels[i]) awayMask |= uint16_t(1u << i);
        }
        const uint32_t period = uint32_t(p.sync.awPeriodTU) * 4096;
        if (!mask || !period) continue;
        const uint64_t end = p.lastScheduleUS + uint64_t(p.sync.downCounterTU) * 1024;
        const unsigned next = (p.sync.awCounter / 4 + 1) & 15;
        const uint64_t cycle = uint64_t(period) * 16;
        const auto scheduleEnd = p.lastScheduleUS + sessionPeerEvidenceUS;
        const uint8_t widthMhz = advertisedChannelWidth(p.sync.channels, p.sync.opClasses, target);
        best = {(end % cycle + cycle - uint64_t(next) * period) % cycle,
                until < scheduleEnd ? until : scheduleEnd, period, mask, target, awayMask,
                widthMhz > cls.preferredWidthMhz ? widthMhz : cls.preferredWidthMhz, {}, {}};
        memcpy(best.channels, p.sync.channels, sizeof(best.channels));
        memcpy(best.address, p.address, sizeof(best.address));
        latest = active;
        bestScheduleUS = p.lastScheduleUS;
        selectedStickyOwner = isStickyOwner;
        selectedHeld = pending;
        selectedActiveData = hasActiveData;
    }
    return best;
}

template <class Observations>
VisitPeerWindow activeVisitPeer(const Observations &peers, uint8_t home, bool twoGHz,
                               const VisitTraffic &ack, const VisitTraffic &held, uint64_t now,
                               bool homeAllowed = true, const uint8_t *preferredOwner = nullptr,
                               const AwayProbeTracker *probe = nullptr) {
    MacRadioProfile radio{};
    radio.homeChannel = home;
    radio.homeAllowed = homeAllowed;
    radio.offchanEnabled = true;
    radio.allow2GVisits = twoGHz;
    return activeVisitPeer(peers, radio, ack, held, now, preferredOwner, probe);
}

inline bool holdPeerTx(uint8_t wanted, uint8_t physical,
                       uint64_t queuedAt, uint64_t now)
{
    return wanted && wanted != physical && now - queuedAt < peerTxHoldUS;
}
} // namespace MtkAwdl
