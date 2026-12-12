#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace MtkAwdl {

constexpr uint64_t sessionPeerEvidenceUS = 15000000;
constexpr uint64_t sessionPeerFreshUS = 6000000;
constexpr uint64_t sessionHomeStickyUS = 5000000;
constexpr uint64_t sessionHomeGraceUS = 6000000;
constexpr uint64_t sessionHomeYieldUS = 1500000;
constexpr uint64_t sessionSparseHomeTrickleUS = 500000;
constexpr uint32_t sessionActiveHomeRx1s = 4;
constexpr uint32_t sessionSustainedDataRx1s = 16;
constexpr uint64_t awayProbeMinWindowUS = 1800000ULL;
constexpr uint64_t awayProbeMaxWindowUS = 3200000ULL;
constexpr uint64_t awayProbeVisitMinElapsedUS = 900000ULL;
constexpr uint32_t awayProbeMinVisits = 2;
constexpr uint32_t awayProbeMaxVisits = 3;

namespace detail {
template <class Observation>
inline auto recentDataRx1sImpl(const Observation &p, uint64_t now, int)
    -> decltype(p.recentDataRx1s(now)) {
    return p.recentDataRx1s(now);
}
template <class Observation>
inline uint32_t recentDataRx1sImpl(const Observation &, uint64_t, long) {
    return 0;
}
}  // namespace detail

template <class Observation>
inline uint32_t observationRecentDataRx1s(const Observation &p, uint64_t now) {
    return detail::recentDataRx1sImpl(p, now, 0);
}

enum class RadioBand : uint8_t { None, Band2G, Band5G };

inline RadioBand channelBand(uint8_t channel)
{
    if (channel >= 1 && channel <= 14) return RadioBand::Band2G;
    if (channel >= 36 && channel <= 177) return RadioBand::Band5G;
    return RadioBand::None;
}

inline const char *radioBandName(RadioBand band)
{
    switch (band) {
        case RadioBand::Band5G: return "5G";
        case RadioBand::Band2G: return "2G";
        default: return "none";
    }
}

inline uint8_t opClassWidthMhz(uint8_t opClass)
{
    if (opClass == 128) return 80;
    if (opClass == 129) return 160;
    if (opClass == 83 || opClass == 84 || opClass == 116 || opClass == 117 ||
        opClass == 126 || opClass == 127)
        return 40;
    return opClass ? 20 : 0;
}

inline bool isSocial5G(uint8_t channel) { return channel == 149 || channel == 44; }
inline bool isSocial2G(uint8_t channel) { return channel == 6; }

inline bool sequenceContains(const uint8_t (&channels)[16], uint8_t channel)
{
    if (!channel) return false;
    for (uint8_t ch : channels)
        if (ch == channel) return true;
    return false;
}

// Describes the local Mac radio's current association and regulatory capabilities.
struct MacRadioProfile {
    uint8_t homeChannel = 0;       // Associated primary channel (0 = standalone/unassociated)
    uint8_t homeWidthMhz = 20;     // Associated width: 20, 40, or 80
    bool homeAllowed = false;      // False on DFS / passive / unsupported home channel
    bool offchanEnabled = false;
    bool allow2GVisits = false;
    bool ch149Allowed = true;
    bool ch44Allowed = true;
    bool ch6Allowed = true;

    RadioBand band() const { return channelBand(homeChannel); }
    bool is5G() const { return band() == RadioBand::Band5G; }
    bool is2G() const { return band() == RadioBand::Band2G; }
    bool isStandalone() const { return homeChannel == 0; }

    // Home itself is the region's primary 5 GHz social channel (149 where allowed, else 44) ->
    // zero off-channel switching needed. On ch 44 in regions where ch 149 is allowed (CN/US),
    // Apple peers still anchor social discovery/data on ch 149, so allow off-channel visits.
    bool homeIs5GSocial() const {
        if (!homeAllowed) return false;
        const uint8_t primarySocial = preferredSocial5G();
        return primarySocial != 0 && homeChannel == primarySocial;
    }

    // Home is DFS/passive -> cannot run AWDL on home; all peers must use a social channel.
    bool homeRestricted() const {
        return homeChannel != 0 && !homeAllowed;
    }

    bool socialAllowed(uint8_t ch) const {
        if (ch == 149) return ch149Allowed;
        if (ch == 44) return ch44Allowed;
        if (ch == 6) return ch6Allowed;
        return false;
    }

    bool canVisitSocial(uint8_t ch) const {
        if (!offchanEnabled || !ch || ch == homeChannel) return false;
        if (ch == 6) return allow2GVisits && ch6Allowed;
        return socialAllowed(ch);
    }

    uint8_t preferredSocial5G() const {
        if (ch149Allowed) return 149;
        if (ch44Allowed) return 44;
        return 0;
    }
};

// Single source of truth for per-peer channel ownership.
enum class PeerLocality : uint8_t {
    Unknown,
    SameChannel,    // Reachable on Mac's allowed home channel -> NEVER serve data/BA on away visits
    OffChannel5G,   // Served off-channel on 5 GHz social (149 / 44)
    OffChannel2G    // Served off-channel on 2.4 GHz social (6)
};

inline const char *peerLocalityName(PeerLocality locality)
{
    switch (locality) {
        case PeerLocality::SameChannel: return "home";
        case PeerLocality::OffChannel5G: return "away5g";
        case PeerLocality::OffChannel2G: return "away2g";
        default: return "unknown";
    }
}

struct PeerClassification {
    PeerLocality locality = PeerLocality::Unknown;
    uint8_t preferredChannel = 0;
    uint8_t preferredWidthMhz = 20;
    bool dominantSocial = false;
    bool sparseHome = false;
    uint32_t homeDataRx1s = 0;

    bool isSameChannel() const { return locality == PeerLocality::SameChannel; }
    bool isOffChannel() const {
        return locality == PeerLocality::OffChannel5G || locality == PeerLocality::OffChannel2G;
    }
};

// Detect when a peer in AirDrop Data Mode puts the overwhelming majority of its 16-slot
// schedule on a 5 GHz social channel (e.g. real iPhone 17 / iPad on ch 157 router advertising
// 149/80x11 + 157/80x4 + 6/20x1). Requires >= 8 social slots and strictly more than home so
// idle schedules (149x2, 157x6) and Share-Sheet bursts (149x5, 6x1) never false-trigger.
inline uint8_t dominantSocialChannel(const uint8_t (&channels)[16],
                                     const uint8_t (&opClasses)[16],
                                     const MacRadioProfile &radio,
                                     uint8_t *widthMhzOut = nullptr)
{
    if (widthMhzOut) *widthMhzOut = 20;
    if (!radio.offchanEnabled || radio.homeIs5GSocial())
        return 0;
    unsigned homeSlots = 0, ch149Slots = 0, ch44Slots = 0;
    uint8_t ch149Width = 20, ch44Width = 20;
    for (unsigned i = 0; i < 16; ++i) {
        const uint8_t ch = channels[i];
        if (!ch) continue;
        const uint8_t bw = opClassWidthMhz(opClasses[i]);
        if (radio.homeAllowed && ch == radio.homeChannel) {
            ++homeSlots;
        } else if (ch == 149 && radio.canVisitSocial(149)) {
            ++ch149Slots;
            if (bw > ch149Width) ch149Width = bw;
        } else if (ch == 44 && radio.canVisitSocial(44)) {
            ++ch44Slots;
            if (bw > ch44Width) ch44Width = bw;
        }
    }
    uint8_t bestCh = 0;
    unsigned bestSlots = 0;
    uint8_t bestWidth = 20;
    // On 2.4 GHz home (e.g. ch 6/20), both 149/80 and 44/80 require off-channel visits.
    // When a peer schedules abundant slots on both (e.g. S44-10: 44/80x8 + 149/80x7 + 6/20x1),
    // prefer the clean primary social channel 149 over AP-shared ch 44 to avoid AP contention.
    const bool preferPrimary149On2G = radio.is2G() && ch149Slots >= 6 && ch149Slots + 2 >= ch44Slots;
    if ((ch149Slots >= ch44Slots || preferPrimary149On2G) && ch149Slots > 0) {
        bestCh = 149;
        bestSlots = ch149Slots;
        bestWidth = ch149Width;
    } else if (ch44Slots > 0) {
        bestCh = 44;
        bestSlots = ch44Slots;
        bestWidth = ch44Width;
    }
    // On 5 GHz home (e.g. 157/80), require >= 8 social slots so idle/Share-Sheet bursts
    // (149x5) never leave a fast 80 MHz home. On 2.4 GHz home (e.g. ch 6/20), promote to
    // 5 GHz social (149/80) as soon as the peer allocates >= 4 social slots and more than
    // home (e.g. iPhone 17 advertising 149/80x7, 157/80x4, 6/20x5).
    const unsigned minSlots = radio.is2G() ? 4u : 8u;
    if (bestCh && bestSlots >= minSlots && bestSlots > homeSlots) {
        if (widthMhzOut) *widthMhzOut = bestWidth >= 80 ? 80 : bestWidth >= 40 ? 40 : 20;
        return bestCh;
    }
    return 0;
}

inline uint8_t advertisedChannelWidth(const uint8_t (&channels)[16],
                                      const uint8_t (&opClasses)[16],
                                      uint8_t targetChannel)
{
    uint8_t best = 20;
    for (unsigned i = 0; i < 16; ++i) {
        if (channels[i] != targetChannel) continue;
        const uint8_t bw = opClassWidthMhz(opClasses[i]);
        if (bw > best) best = bw;
    }
    return best >= 80 ? 80 : best >= 40 ? 40 : 20;
}

// Unified radio session state consumed by visit scheduling, announcements, TX routing, and BA admission.
// Discovery is 0 so zero-initialized state defaults cleanly to discovery.
enum class SessionMode : uint8_t {
    Discovery = 0,      // At home + low-impact social sweeps (minimal social slots advertised)
    HomeOnly,           // Home is 5G social (149/44) or off-channel disabled -> never leave home
    HomeSession,        // Active same-channel session on home -> 100% locked to home, all away visits paused
    OffChannelSession   // Active off-channel session -> aligned to off-channel peer, full away slots
};

inline const char *sessionModeName(SessionMode mode)
{
    switch (mode) {
        case SessionMode::HomeOnly: return "HomeOnly";
        case SessionMode::Discovery: return "Discovery";
        case SessionMode::HomeSession: return "HomeSession";
        case SessionMode::OffChannelSession: return "OffChannelSession";
        default: return "Unknown";
    }
}

enum class AwayTlv18Mode : uint8_t {
    MinimalSocialWithHome,  // Discovery: only slots 2 & 10 on away social channel, 14 slots on home
    MatchPeerWithHome,      // Idle off-channel peer: match its social slots, advertise home on rest
    FullAway                // Active OffChannelSession: all 16 slots on away channel
};

struct Tlv18Plan {
    bool valid = false;
    uint8_t channels[16] = {};
    uint8_t widthsMhz[16] = {};  // 0 = unavailable slot (chan=0, opClass=0)
};

struct SessionPolicy {
    SessionMode mode = SessionMode::Discovery;
    AwayTlv18Mode awayTlv18 = AwayTlv18Mode::MinimalSocialWithHome;
    uint8_t activeChannel = 0;
    uint8_t activeWidthMhz = 20;
    bool allowOffchanVisits = true;

    bool allowAwayForPeer(PeerLocality locality) const {
        return mode != SessionMode::HomeOnly && mode != SessionMode::HomeSession &&
            locality != PeerLocality::SameChannel;
    }
};

// Single Source of Truth control-plane contract consumed by all executors:
// announcement builder (TLV 18), TX gate, off-channel scheduler, WCID 14, and BA admission.
// Pure Single-Track Strategy B: each session owns strictly one data channel — either home
// (HomeOnly/HomeSession/Discovery) or away (OffChannelSession with allowHomeData == false).
struct SessionPlan {
    SessionPolicy policy{};
    Tlv18Plan tlv18{};                // Unified 16-slot schedule advertised identically on home & away
    uint8_t dataChannel = 0;          // Primary data-plane channel
    uint8_t dataWidthMhz = 20;        // Primary data-plane width (20/40/80)
    bool allowHomeData = true;        // False in OffChannelSession and on DFS/restricted home
    bool allowAwayVisits = false;     // Mirrors policy.allowOffchanVisits
    uint16_t minHomeGapMs = 100;      // Minimum home gap between aligned visits
    bool suppressHomeBusyBlock = false;
    uint8_t ownerMac[6] = {};         // Active session peer MAC (HomeSession / OffChannelSession / active HomeOnly)
    bool hasOwner = false;            // True while an active session owns radio, timingPeer, and WCID 14

    bool matchesOwner(const uint8_t *mac) const {
        return hasOwner && mac && memcmp(ownerMac, mac, 6) == 0;
    }
};

enum class TxGateAction : uint8_t {
    SendNow = 0,
    HoldForChannel = 1
};

struct TxGateDecision {
    TxGateAction action = TxGateAction::SendNow;
    uint8_t targetChannel = 0;
};

// Bounded away-channel verification state ("probe-then-commit") for peers advertising a dominant
// 5 GHz social channel while live traffic is currently flowing on home. Prevents Tier 0
// self-blinding deadlocks (e.g. 5G ch 157/80 peer on 149/80x11 + 157/80x4) while preserving
// G2-1b/G2-9 HomeFallback protection when the advertised social channel stays silent.
enum class AwayProbeStatus : uint8_t {
    Idle = 0,
    Probing,
    ConfirmedAway,
    HomeFallback
};

inline const char *awayProbeStatusName(AwayProbeStatus status)
{
    switch (status) {
        case AwayProbeStatus::Probing: return "probing";
        case AwayProbeStatus::ConfirmedAway: return "away";
        case AwayProbeStatus::HomeFallback: return "home_fallback";
        default: return "idle";
    }
}

struct AwayProbeTracker {
    AwayProbeStatus status = AwayProbeStatus::Idle;
    uint8_t peerMac[6] = {};
    uint8_t targetChannel = 0;
    uint8_t homeChannel = 0;
    uint64_t startedUS = 0;
    uint64_t lastHomeTrafficUS = 0;
    uint32_t visitsObserved = 0;
    uint32_t probesStarted = 0;
    uint32_t probesConfirmedAway = 0;
    uint32_t probesFellBackHome = 0;
    bool wasVisitingTarget = false;

    void reset() {
        status = AwayProbeStatus::Idle;
        memset(peerMac, 0, sizeof(peerMac));
        targetChannel = 0;
        homeChannel = 0;
        startedUS = 0;
        lastHomeTrafficUS = 0;
        visitsObserved = 0;
        wasVisitingTarget = false;
    }

    bool matches(const uint8_t *mac, uint8_t target) const {
        return status != AwayProbeStatus::Idle && mac && target &&
            targetChannel == target && memcmp(peerMac, mac, 6) == 0;
    }

    bool matchesPeer(const uint8_t *mac) const {
        return status != AwayProbeStatus::Idle && mac && memcmp(peerMac, mac, 6) == 0;
    }

    bool isProbing(const uint8_t *mac, uint8_t target, uint64_t now) const {
        return status == AwayProbeStatus::Probing && matches(mac, target) &&
            now >= startedUS && now - startedUS < awayProbeMaxWindowUS;
    }

    uint64_t probeDeadlineUS(const uint8_t *mac, uint8_t target, uint64_t now) const {
        return isProbing(mac, target, now) ? (startedUS + awayProbeMaxWindowUS) : 0;
    }

    bool isHomeFallback(const uint8_t *mac, uint8_t target) const {
        return status == AwayProbeStatus::HomeFallback && matches(mac, target);
    }

    bool isConfirmedAway(const uint8_t *mac, uint8_t target) const {
        return status == AwayProbeStatus::ConfirmedAway && matches(mac, target);
    }

    bool hasRecentHomeTraffic(uint64_t now) const {
        return lastHomeTrafficUS && now >= lastHomeTrafficUS &&
            now - lastHomeTrafficUS < sessionPeerFreshUS;
    }

    bool noteAwayActivity(const uint8_t *mac, uint8_t channel) {
        if (!mac || (mac[0] & 1) || !channel || !matches(mac, channel))
            return false;
        if (status == AwayProbeStatus::ConfirmedAway)
            return false;
        if (status == AwayProbeStatus::Probing)
            ++probesConfirmedAway;
        status = AwayProbeStatus::ConfirmedAway;
        wasVisitingTarget = false;
        return true;
    }

    void noteRadioState(bool visiting, uint8_t activeChannel) {
        if (status != AwayProbeStatus::Probing) {
            wasVisitingTarget = false;
            return;
        }
        const bool onTarget = visiting && activeChannel == targetChannel;
        if (onTarget) {
            wasVisitingTarget = true;
        } else if (wasVisitingTarget) {
            wasVisitingTarget = false;
            ++visitsObserved;
        }
    }

    template <class Observations>
    void update(const Observations &peers, const MacRadioProfile &radio,
                const uint8_t *homeAckMac, uint64_t homeAckUS,
                const uint8_t *awayAckMac, uint8_t awayAckCh, uint64_t awayAckUS,
                const uint8_t *activeAwayOwner, bool visiting, uint8_t activeChannel,
                uint64_t now) {
        if (!radio.offchanEnabled || !radio.homeAllowed || !radio.homeChannel || radio.homeIs5GSocial()) {
            if (status != AwayProbeStatus::Idle)
                reset();
            return;
        }
        if (status != AwayProbeStatus::Idle && homeChannel != radio.homeChannel)
            reset();

        noteRadioState(visiting, activeChannel);

        auto freshUS = [&](uint64_t t, uint64_t limit) {
            return t && now >= t && now - t < limit;
        };

        auto inspectPeer = [&](const uint8_t *mac, uint8_t &domChOut,
                               uint64_t &homeTrafficOut, bool &awayFreshOut) {
            domChOut = 0;
            homeTrafficOut = 0;
            awayFreshOut = false;
            uint64_t newestSchedUS = 0;
            for (const auto &p : peers) {
                if (!p.frames || !p.channel || memcmp(p.address, mac, 6))
                    continue;
                if (p.channel == radio.homeChannel && freshUS(p.lastDataRxUS, sessionPeerFreshUS)) {
                    if (p.lastDataRxUS > homeTrafficOut)
                        homeTrafficOut = p.lastDataRxUS;
                }
                if (p.lastScheduleUS && freshUS(p.lastScheduleUS, sessionPeerFreshUS) &&
                    p.lastScheduleUS >= newestSchedUS) {
                    const uint8_t domCh = dominantSocialChannel(p.sync.channels, p.sync.opClasses, radio);
                    const bool hasHome = sequenceContains(p.sync.channels, radio.homeChannel);
                    if (p.lastScheduleUS > newestSchedUS || domCh || (!domChOut && hasHome)) {
                        newestSchedUS = p.lastScheduleUS;
                        domChOut = domCh;
                    }
                }
            }
            if (homeAckMac && !memcmp(homeAckMac, mac, 6) && freshUS(homeAckUS, sessionPeerFreshUS)) {
                if (homeAckUS > homeTrafficOut)
                    homeTrafficOut = homeAckUS;
            }
            if (!domChOut)
                return;
            for (const auto &p : peers) {
                if (!p.frames || p.channel != domChOut || memcmp(p.address, mac, 6))
                    continue;
                if (freshUS(p.lastDataRxUS, sessionPeerFreshUS)) {
                    awayFreshOut = true;
                    break;
                }
            }
            if (!awayFreshOut && awayAckMac && awayAckCh == domChOut &&
                !memcmp(awayAckMac, mac, 6) && freshUS(awayAckUS, sessionPeerFreshUS)) {
                awayFreshOut = true;
            }
        };

        if (status != AwayProbeStatus::Idle) {
            uint8_t domCh = 0;
            uint64_t homeTrafficUS = 0;
            bool awayFresh = false;
            inspectPeer(peerMac, domCh, homeTrafficUS, awayFresh);
            if (homeTrafficUS > lastHomeTrafficUS)
                lastHomeTrafficUS = homeTrafficUS;
            if (awayFresh && domCh == targetChannel)
                noteAwayActivity(peerMac, targetChannel);
            if (!domCh || domCh != targetChannel) {
                reset();
            } else if (status == AwayProbeStatus::Probing) {
                const uint64_t elapsed = now >= startedUS ? now - startedUS : 0;
                const bool homeStillLive = hasRecentHomeTraffic(now);
                const bool softDone = elapsed >= awayProbeMinWindowUS &&
                    visitsObserved >= awayProbeMinVisits;
                const bool visitCapDone = visitsObserved >= awayProbeMaxVisits &&
                    elapsed >= awayProbeVisitMinElapsedUS;
                const bool hardCapDone = elapsed >= awayProbeMaxWindowUS;
                if (!homeStillLive) {
                    reset();
                } else if (softDone || visitCapDone || hardCapDone) {
                    status = AwayProbeStatus::HomeFallback;
                    wasVisitingTarget = false;
                    ++probesFellBackHome;
                }
            } else if (status == AwayProbeStatus::HomeFallback) {
                if (!hasRecentHomeTraffic(now))
                    reset();
            } else if (status == AwayProbeStatus::ConfirmedAway) {
                if (!awayFresh)
                    reset();
            }
        }

        if (status != AwayProbeStatus::Idle)
            return;

        const uint8_t *bestMac = nullptr;
        uint8_t bestTarget = 0;
        uint64_t bestHomeUS = 0;
        for (const auto &p : peers) {
            if (!p.frames || !p.channel)
                continue;
            if (activeAwayOwner && memcmp(activeAwayOwner, p.address, 6) != 0)
                continue;
            if (bestMac && memcmp(bestMac, p.address, 6) == 0)
                continue;
            uint8_t domCh = 0;
            uint64_t homeTrafficUS = 0;
            bool awayFresh = false;
            inspectPeer(p.address, domCh, homeTrafficUS, awayFresh);
            if (!domCh || !radio.canVisitSocial(domCh) || awayFresh)
                continue;
            if (!freshUS(homeTrafficUS, sessionHomeYieldUS))
                continue;
            if (!bestMac || homeTrafficUS > bestHomeUS) {
                bestMac = p.address;
                bestTarget = domCh;
                bestHomeUS = homeTrafficUS;
            }
        }
        if (bestMac && bestTarget) {
            status = AwayProbeStatus::Probing;
            memcpy(peerMac, bestMac, 6);
            targetChannel = bestTarget;
            homeChannel = radio.homeChannel;
            startedUS = now;
            lastHomeTrafficUS = bestHomeUS;
            visitsObserved = 0;
            wasVisitingTarget = visiting && activeChannel == bestTarget;
            ++probesStarted;
        }
    }
};

// Classify a single peer MAC across all recent observations on home and social channels.
// Requires observation fields: address[6], channel, frames, lastFrameUS, lastScheduleUS, lastDataRxUS, sync.channels[16], sync.opClasses[16].
template <class Observations>
PeerClassification classifyPeer(const Observations &peers, const uint8_t *mac,
                                const MacRadioProfile &radio, uint64_t now,
                                const AwayProbeTracker *probe = nullptr)
{
    if (!mac || (mac[0] & 1))
        return {};

    const bool homeUsable = radio.homeAllowed && radio.homeChannel != 0;
    const bool homeIsSecondarySocial5G = homeUsable && isSocial5G(radio.homeChannel) && !radio.homeIs5GSocial();
    const uint8_t primarySocial5G = radio.preferredSocial5G();
    uint64_t freshHomeDataUS = 0;
    uint32_t homeDataRx1s = 0;
    uint64_t freshAway5GDataUS = 0;
    uint8_t freshAway5GDataCh = 0;
    uint8_t freshAway5GDataBw = 20;
    uint32_t ch149DataRx1s = 0;
    uint32_t ch44DataRx1s = 0;
    uint32_t bestSustainedAway5GRx1s = 0;
    uint8_t bestSustainedAway5GCh = 0;
    uint8_t bestSustainedAway5GBw = 20;
    uint64_t homeFrameUS = 0;
    uint64_t homeScheduleUS = 0;
    uint64_t newestFreshSchedUS = 0;
    bool newestFreshSchedHasHome = false;
    unsigned newestFreshHomeSlots = 0;
    unsigned newestFreshPrimarySocialSlots = 0;
    uint8_t newestFreshPrimarySocialBw = 20;
    uint8_t newestFreshDominantCh = 0;
    uint8_t newestFreshDominantBw = 20;
    uint8_t bestAway5G = 0;
    uint8_t bestAway5GBw = 20;
    uint64_t bestAway5GUS = 0;
    uint8_t bestAway2G = 0;
    uint64_t bestAway2GUS = 0;

    for (const auto &p : peers) {
        if (!p.frames || !p.channel || memcmp(p.address, mac, 6))
            continue;
        uint64_t heard = p.lastFrameUS > p.lastDataRxUS ? p.lastFrameUS : p.lastDataRxUS;
        if (p.lastScheduleUS > heard) heard = p.lastScheduleUS;
        if (!heard || now < heard || now - heard >= sessionPeerEvidenceUS)
            continue;

        if (homeUsable && p.channel == radio.homeChannel) {
            if (heard > homeFrameUS) homeFrameUS = heard;
            if (p.lastDataRxUS && now >= p.lastDataRxUS &&
                now - p.lastDataRxUS < sessionPeerFreshUS) {
                if (p.lastDataRxUS > freshHomeDataUS)
                    freshHomeDataUS = p.lastDataRxUS;
                const uint32_t rate = observationRecentDataRx1s(p, now);
                if (rate > homeDataRx1s)
                    homeDataRx1s = rate;
            }
            if (p.lastScheduleUS && now >= p.lastScheduleUS &&
                now - p.lastScheduleUS < sessionPeerEvidenceUS &&
                p.lastScheduleUS > homeScheduleUS)
                homeScheduleUS = p.lastScheduleUS;
        } else if (isSocial5G(uint8_t(p.channel)) && radio.socialAllowed(uint8_t(p.channel))) {
            const uint8_t bw = advertisedChannelWidth(p.sync.channels, p.sync.opClasses, uint8_t(p.channel));
            if (heard >= bestAway5GUS) {
                bestAway5GUS = heard;
                bestAway5G = uint8_t(p.channel);
                bestAway5GBw = bw;
            }
            if (p.lastDataRxUS && now >= p.lastDataRxUS &&
                now - p.lastDataRxUS < sessionPeerFreshUS) {
                if (p.lastDataRxUS >= freshAway5GDataUS) {
                    freshAway5GDataUS = p.lastDataRxUS;
                    freshAway5GDataCh = uint8_t(p.channel);
                    freshAway5GDataBw = bw;
                }
                const uint32_t rate = observationRecentDataRx1s(p, now);
                if (p.channel == 149 && rate > ch149DataRx1s) ch149DataRx1s = rate;
                if (p.channel == 44 && rate > ch44DataRx1s) ch44DataRx1s = rate;
                if (rate > bestSustainedAway5GRx1s) {
                    bestSustainedAway5GRx1s = rate;
                    bestSustainedAway5GCh = uint8_t(p.channel);
                    bestSustainedAway5GBw = bw;
                }
            }
        } else if (isSocial2G(uint8_t(p.channel))) {
            if (heard >= bestAway2GUS) {
                bestAway2GUS = heard;
                bestAway2G = uint8_t(p.channel);
            }
        }

        if (p.lastScheduleUS && now >= p.lastScheduleUS &&
            now - p.lastScheduleUS < sessionPeerFreshUS &&
            p.lastScheduleUS >= newestFreshSchedUS) {
            unsigned homeSlots = 0;
            unsigned primarySocialSlots = 0;
            uint8_t primarySocialBw = 20;
            for (unsigned i = 0; i < 16; ++i) {
                const uint8_t ch = p.sync.channels[i];
                if (!ch) continue;
                if (homeUsable && ch == radio.homeChannel) {
                    ++homeSlots;
                } else if (primarySocial5G && ch == primarySocial5G) {
                    ++primarySocialSlots;
                    const uint8_t bw = opClassWidthMhz(p.sync.opClasses[i]);
                    if (bw > primarySocialBw) primarySocialBw = bw;
                }
            }
            const bool hasHome = homeSlots > 0;
            uint8_t domBw = 20;
            const uint8_t domCh = dominantSocialChannel(p.sync.channels, p.sync.opClasses, radio, &domBw);
            if (p.lastScheduleUS > newestFreshSchedUS || domCh || (!newestFreshDominantCh && hasHome)) {
                newestFreshSchedUS = p.lastScheduleUS;
                newestFreshSchedHasHome = hasHome;
                newestFreshHomeSlots = homeSlots;
                newestFreshPrimarySocialSlots = primarySocialSlots;
                newestFreshPrimarySocialBw = primarySocialBw;
                newestFreshDominantCh = domCh;
                newestFreshDominantBw = domCh ? domBw : 20;
            }
        }
    }

    const uint8_t homeBw = radio.homeWidthMhz >= 40 ? radio.homeWidthMhz : 20;
    const bool sparseHome = homeIsSecondarySocial5G && newestFreshSchedUS &&
        newestFreshHomeSlots <= 1 && newestFreshPrimarySocialSlots > newestFreshHomeSlots;

    const bool dominantSocialAvailable = newestFreshSchedUS && newestFreshDominantCh != 0;
    const bool probeHomeFallback = probe && dominantSocialAvailable &&
        probe->isHomeFallback(mac, newestFreshDominantCh);
    const bool allowHomeSustainedOverride = !dominantSocialAvailable || !probe || probeHomeFallback;

    // Tier 0: Sustained live data-plane reality overrides advertised schedule when the peer
    // is actively streaming bulk unicast data on a physical channel while the advertised
    // social channel carries zero traffic (e.g. G2-1b/G2-9 ch 6 stream vs 149/80x15 TLV 18).
    // When an AwayProbeTracker is supplied and the peer advertises a dominant 5 GHz social
    // channel, wait for a bounded away probe to conclude HomeFallback before locking
    // HomeSession, preventing self-blinding deadlocks where visits=0 prevents ever hearing ch 149.
    const bool homeDataOverrideReady =
        (freshHomeDataUS && homeDataRx1s >= sessionSustainedDataRx1s) ||
        (probeHomeFallback && (freshHomeDataUS || probe->hasRecentHomeTraffic(now)));
    if (homeUsable && !freshAway5GDataUS && allowHomeSustainedOverride && homeDataOverrideReady) {
        return {PeerLocality::SameChannel, radio.homeChannel, homeBw, false, sparseHome, homeDataRx1s};
    }
    if (newestFreshSchedUS && newestFreshDominantCh &&
        bestSustainedAway5GCh && bestSustainedAway5GCh != newestFreshDominantCh &&
        bestSustainedAway5GRx1s >= sessionSustainedDataRx1s) {
        const uint32_t domRate = newestFreshDominantCh == 149 ? ch149DataRx1s :
            newestFreshDominantCh == 44 ? ch44DataRx1s : 0;
        if (!domRate && (!radio.offchanEnabled || radio.canVisitSocial(bestSustainedAway5GCh))) {
            uint8_t bw = bestSustainedAway5GBw;
            if (bw == 20 && bestAway5G == bestSustainedAway5GCh && bestAway5GBw > 20)
                bw = bestAway5GBw;
            return {PeerLocality::OffChannel5G, bestSustainedAway5GCh, bw, false, sparseHome, homeDataRx1s};
        }
    }

    // Tier 1: Explicit dominant social-channel schedule (e.g. 149/80x11 on 5G, or >=4 on 2.4G).
    if (newestFreshSchedUS && newestFreshDominantCh) {
        return {PeerLocality::OffChannel5G, newestFreshDominantCh, newestFreshDominantBw, true, sparseHome, homeDataRx1s};
    }

    // Tier 2: Live unicast Data-plane channel. Whichever channel most recently carried real
    // unicast Data wins cleanly over passive idle Action stickiness.
    // On secondary social ch 44:
    // - Once a peer whose schedule favors primary social 149 has fresh 149 data, a stray
    //   frame/ACK/RST on ch 44 must not flip it back into SameChannel(44).
    // - A sparse Low-Power peer (<=1 ch 44 slot, >ch 44 slots on 149) sending only trickle
    //   keepalives (drx1s < sessionActiveHomeRx1s, age >= 500 ms) must not stay trapped in
    //   SameChannel(44) after the immediate reply window expires.
    const bool secondarySocialAwayPref = homeIsSecondarySocial5G &&
        freshAway5GDataUS && freshAway5GDataCh == primarySocial5G &&
        newestFreshSchedUS && newestFreshPrimarySocialSlots > newestFreshHomeSlots &&
        (!radio.offchanEnabled || radio.canVisitSocial(primarySocial5G));
    const bool sparseHomeStaleTrickle = sparseHome && !freshAway5GDataUS &&
        homeDataRx1s < sessionActiveHomeRx1s &&
        freshHomeDataUS && now >= freshHomeDataUS &&
        now - freshHomeDataUS >= sessionSparseHomeTrickleUS &&
        primarySocial5G && (!radio.offchanEnabled || radio.canVisitSocial(primarySocial5G));
    if (freshHomeDataUS || freshAway5GDataUS) {
        if (homeUsable && freshHomeDataUS >= freshAway5GDataUS &&
            !secondarySocialAwayPref && !sparseHomeStaleTrickle)
            return {PeerLocality::SameChannel, radio.homeChannel, homeBw, false, sparseHome, homeDataRx1s};
        if (freshAway5GDataCh &&
            (!radio.offchanEnabled || radio.canVisitSocial(freshAway5GDataCh) ||
             freshAway5GDataCh == radio.homeChannel)) {
            uint8_t bw = freshAway5GDataBw;
            if (bw == 20 && bestAway5G == freshAway5GDataCh && bestAway5GBw > 20)
                bw = bestAway5GBw;
            return {PeerLocality::OffChannel5G, freshAway5GDataCh, bw, false, sparseHome, homeDataRx1s};
        }
    }

    // Tier 3: Idle topology fallback (no fresh unicast data).
    // When home is a secondary 5 GHz social channel (e.g. ch 44 in CN/US where ch 149 is
    // primary social), unassociated / other-AP Apple devices still visit ch 44 on slot 0 in
    // Low Power (44/80x1, 149/80x2, 6/20x1) and abandon ch 44 completely in Discovery/Data
    // (149/80x5+, 44x0). Genuine same-AP peers on ch 44 advertise >= 2 home slots (e.g. 44/80x5).
    if (sparseHome && primarySocial5G && (!radio.offchanEnabled || radio.canVisitSocial(primarySocial5G))) {
        const uint8_t bw = newestFreshPrimarySocialBw >= 80 ? 80 :
            newestFreshPrimarySocialBw >= 40 ? 40 : 20;
        return {PeerLocality::OffChannel5G, primarySocial5G, bw, false, sparseHome, homeDataRx1s};
    }
    if (homeUsable) {
        // Real iPhone 17 Share-Sheet bursts briefly advertise 149/80x5,6/20x1 on 149 without
        // listing homeChannel even while still associated on homeChannel. Hold SameChannel
        // until homeChannel has actually been silent for sessionHomeStickyUS (5 s).
        if (homeFrameUS && now >= homeFrameUS && now - homeFrameUS < sessionHomeStickyUS)
            return {PeerLocality::SameChannel, radio.homeChannel, homeBw, false, sparseHome, homeDataRx1s};
        if (newestFreshSchedUS && newestFreshSchedHasHome)
            return {PeerLocality::SameChannel, radio.homeChannel, homeBw, false, sparseHome, homeDataRx1s};
    }

    if (bestAway5G && (!radio.offchanEnabled || radio.canVisitSocial(bestAway5G) ||
                       bestAway5G == radio.homeChannel)) {
        return {PeerLocality::OffChannel5G, bestAway5G, bestAway5GBw, false, sparseHome, homeDataRx1s};
    }
    if (bestAway2G && radio.allow2GVisits && radio.canVisitSocial(bestAway2G)) {
        return {PeerLocality::OffChannel2G, bestAway2G, 20, false, sparseHome, homeDataRx1s};
    }
    if (homeUsable && homeFrameUS) {
        return {PeerLocality::SameChannel, radio.homeChannel, homeBw, false, sparseHome, homeDataRx1s};
    }
    if (bestAway5G)
        return {PeerLocality::OffChannel5G, bestAway5G, bestAway5GBw, false, sparseHome, homeDataRx1s};
    return {};
}

// Compute the unified radio session policy from radio profile and active traffic signals.
inline SessionPolicy evaluateSessionPolicy(const MacRadioProfile &radio,
                                           bool homeSessionActive,
                                           bool awaySessionActive,
                                           uint8_t awayTargetChannel,
                                           bool awayIdlePeerOnly,
                                           uint8_t awayTargetWidthMhz = 20)
{
    SessionPolicy policy{};
    const uint8_t homeBw = radio.homeWidthMhz >= 40 ? radio.homeWidthMhz : 20;
    if (!radio.offchanEnabled || radio.homeIs5GSocial() || radio.isStandalone()) {
        policy.mode = SessionMode::HomeOnly;
        policy.awayTlv18 = AwayTlv18Mode::MinimalSocialWithHome;
        policy.activeChannel = radio.homeChannel;
        policy.activeWidthMhz = homeBw;
        policy.allowOffchanVisits = false;
        return policy;
    }
    if (radio.homeAllowed && homeSessionActive) {
        policy.mode = SessionMode::HomeSession;
        policy.awayTlv18 = AwayTlv18Mode::MinimalSocialWithHome;
        policy.activeChannel = radio.homeChannel;
        policy.activeWidthMhz = homeBw;
        policy.allowOffchanVisits = false;
        return policy;
    }
    if (awaySessionActive && radio.canVisitSocial(awayTargetChannel)) {
        policy.mode = SessionMode::OffChannelSession;
        policy.awayTlv18 = AwayTlv18Mode::FullAway;
        policy.activeChannel = awayTargetChannel;
        policy.activeWidthMhz = awayTargetChannel >= 36 ?
            (awayTargetWidthMhz >= 80 ? 80 : awayTargetWidthMhz >= 40 ? 40 : 20) : 20;
        policy.allowOffchanVisits = true;
        return policy;
    }
    policy.mode = SessionMode::Discovery;
    policy.awayTlv18 = awayIdlePeerOnly ? AwayTlv18Mode::MatchPeerWithHome
                                        : AwayTlv18Mode::MinimalSocialWithHome;
    policy.activeChannel = radio.homeAllowed ? radio.homeChannel : radio.preferredSocial5G();
    policy.activeWidthMhz = radio.homeAllowed ? homeBw : 20;
    policy.allowOffchanVisits = true;
    return policy;
}

// Build the complete immutable SessionPlan contract for all 5 radio topologies:
// T1 (5G social), T2 (5G non-social), T3 (5G DFS), T4 (2.4G), T5 (standalone).
inline SessionPlan buildSessionPlan(const MacRadioProfile &radio,
                                    bool homeSessionActive,
                                    bool awaySessionActive,
                                    uint8_t awayTargetChannel,
                                    bool awayIdlePeerOnly,
                                    uint8_t awayTargetWidthMhz = 20,
                                    const uint8_t *peerSyncChannels = nullptr,
                                    const uint8_t *ownerMac = nullptr)
{
    SessionPlan plan{};
    plan.policy = evaluateSessionPolicy(radio, homeSessionActive, awaySessionActive,
                                        awayTargetChannel, awayIdlePeerOnly, awayTargetWidthMhz);
    plan.dataChannel = plan.policy.activeChannel;
    plan.dataWidthMhz = plan.policy.activeWidthMhz;
    plan.allowAwayVisits = plan.policy.allowOffchanVisits;
    constexpr uint8_t zeroMac[6] = {};
    if (ownerMac && !(ownerMac[0] & 1) && memcmp(ownerMac, zeroMac, 6) != 0 &&
        (plan.policy.mode == SessionMode::HomeSession ||
         plan.policy.mode == SessionMode::OffChannelSession ||
         (plan.policy.mode == SessionMode::HomeOnly && homeSessionActive))) {
        memcpy(plan.ownerMac, ownerMac, 6);
        plan.hasOwner = true;
    }

    if (plan.policy.mode == SessionMode::HomeOnly || plan.policy.mode == SessionMode::HomeSession) {
        plan.allowHomeData = radio.homeAllowed;
        plan.minHomeGapMs = 250;
        plan.suppressHomeBusyBlock = false;
        return plan;
    }

    if (plan.policy.mode == SessionMode::OffChannelSession) {
        // Share home slots ONLY when home is same-band 5 GHz with identical width (e.g. 157/80 + 149/80)
        // AND the active off-channel peer explicitly schedules home slots. This lets WCID 14 + BA stay
        // hot across both channels with zero MCU churn and eliminates 130-196 ms home-gap QUIC ACK stalls.
        // DFS, 2.4 GHz, width mismatch, Wi-Fi-off, and different-router peers remain strictly away-only.
        const uint8_t homeBw = radio.homeWidthMhz >= 40 ? radio.homeWidthMhz : 20;
        plan.minHomeGapMs = 60;
        plan.suppressHomeBusyBlock = true;
        bool peerHasAway = false;
        unsigned peerHomeSlots = 0;
        bool peerHasOther = false;
        if (peerSyncChannels) {
            for (unsigned i = 0; i < 16; ++i) {
                const uint8_t ch = peerSyncChannels[i];
                if (!ch) continue;
                if (ch == plan.dataChannel) peerHasAway = true;
                else {
                    peerHasOther = true;
                    if (radio.homeAllowed && radio.homeChannel && ch == radio.homeChannel)
                        ++peerHomeSlots;
                }
            }
        }
        const bool homeIsSecondarySocial5G = radio.homeAllowed &&
            isSocial5G(radio.homeChannel) && !radio.homeIs5GSocial();
        const bool sameBand5G = radio.homeAllowed && radio.is5G() && plan.dataChannel >= 36 &&
            homeBw == plan.dataWidthMhz;
        // Share home slots only on non-social 5 GHz home (e.g. 157/80 + 149/80) where a same-AP
        // peer's home slots carry QUIC ACKs across home gaps. On secondary social ch 44, keep
        // OffChannelSession(149) strictly away-only so sporadic ch 44 traffic cannot poison home
        // state or trigger 4-6 s HomeSession blackouts between DISCOVER, ASK, and Accept.
        plan.allowHomeData = sameBand5G && !homeIsSecondarySocial5G && peerHomeSlots >= 2;

        plan.tlv18.valid = true;
        if (radio.homeAllowed && peerHasAway && peerHasOther) {
            for (unsigned i = 0; i < 16; ++i) {
                const uint8_t ch = peerSyncChannels[i];
                if (ch == plan.dataChannel || (!ch && !plan.allowHomeData)) {
                    plan.tlv18.channels[i] = plan.dataChannel;
                    plan.tlv18.widthsMhz[i] = plan.dataWidthMhz;
                } else if (plan.allowHomeData && ch == radio.homeChannel) {
                    plan.tlv18.channels[i] = radio.homeChannel;
                    plan.tlv18.widthsMhz[i] = homeBw;
                }
            }
            plan.policy.awayTlv18 = AwayTlv18Mode::MatchPeerWithHome;
        } else {
            // Pure off-channel peer (e.g. Wi-Fi off) or DFS home: full away slots.
            for (unsigned i = 0; i < 16; ++i) {
                plan.tlv18.channels[i] = plan.dataChannel;
                plan.tlv18.widthsMhz[i] = plan.dataWidthMhz;
            }
            plan.policy.awayTlv18 = AwayTlv18Mode::FullAway;
        }
        return plan;
    }

    // Discovery mode: home data allowed whenever home itself is allowed (false on DFS).
    plan.allowHomeData = radio.homeAllowed;
    plan.minHomeGapMs = 100;
    plan.suppressHomeBusyBlock = false;
    return plan;
}

// Unified TX routing gate combining SessionPlan policy, active radio channel, and peer schedule.
inline TxGateDecision evaluateTxGate(const SessionPlan &plan,
                                     bool visitsAvailable,
                                     bool visiting,
                                     uint8_t activeChannel,
                                     uint8_t homeChannel,
                                     uint8_t preferredPeerChannel,
                                     bool peerOnHomeNow,
                                     bool holdWindowOpen,
                                     bool peerOnAwayNow = false)
{
    if (!visitsAvailable || !activeChannel)
        return {TxGateAction::SendNow, activeChannel};

    // Physical-channel immediacy: if we are currently on an away channel and the peer just
    // sent us unicast Data here, answer immediately instead of holding the reply for home.
    if (visiting && peerOnAwayNow)
        return {TxGateAction::SendNow, activeChannel};

    // During OffChannelSession on home:
    // - If allowHomeData is true (same-band 5 GHz matching width + peer schedules home) and
    //   the peer is on home right now, send immediately so QUIC ACKs/data do not stall across
    //   130-196 ms home gaps. Otherwise hold until entering dataChannel.
    if (!visiting && activeChannel == homeChannel &&
        plan.policy.mode == SessionMode::OffChannelSession &&
        plan.dataChannel && plan.dataChannel != activeChannel) {
        if (plan.allowHomeData && peerOnHomeNow)
            return {TxGateAction::SendNow, activeChannel};
        return {TxGateAction::HoldForChannel, plan.dataChannel};
    }

    if (!visiting && activeChannel == homeChannel && plan.allowHomeData && peerOnHomeNow)
        return {TxGateAction::SendNow, activeChannel};

    if (preferredPeerChannel && preferredPeerChannel != activeChannel && holdWindowOpen)
        return {TxGateAction::HoldForChannel, preferredPeerChannel};

    return {TxGateAction::SendNow, activeChannel};
}

// Format a compact per-peer channel sequence summary (e.g. "157/40x1,149/20x2,6/20x1") for ioreg probes.
inline void formatPeerSequenceSummary(const uint8_t (&channels)[16],
                                      const uint8_t (&opClasses)[16],
                                      char *out, size_t capacity)
{
    if (!out || !capacity) return;
    out[0] = '\0';
    uint8_t seenCh[8] = {};
    uint8_t seenBw[8] = {};
    uint8_t seenCnt[8] = {};
    unsigned unique = 0;

    for (unsigned i = 0; i < 16; ++i) {
        const uint8_t ch = channels[i];
        if (!ch) continue;
        const uint8_t bw = opClassWidthMhz(opClasses[i]);
        unsigned found = unique;
        for (unsigned j = 0; j < unique; ++j) {
            if (seenCh[j] == ch && seenBw[j] == bw) {
                found = j;
                break;
            }
        }
        if (found < unique) {
            ++seenCnt[found];
        } else if (unique < 8) {
            seenCh[unique] = ch;
            seenBw[unique] = bw;
            seenCnt[unique] = 1;
            ++unique;
        }
    }
    if (!unique) {
        if (capacity >= 5) memcpy(out, "none", 5);
        return;
    }

    char *p = out;
    char *end = out + capacity - 1;
    auto putChar = [&](char c) { if (p < end) *p++ = c; };
    auto putU32 = [&](uint32_t v) {
        char tmp[12];
        unsigned n = 0;
        do { tmp[n++] = char('0' + (v % 10)); v /= 10; } while (v && n < sizeof(tmp));
        while (n && p < end) *p++ = tmp[--n];
    };
    for (unsigned j = 0; j < unique; ++j) {
        if (j) putChar(',');
        putU32(seenCh[j]);
        if (seenBw[j]) {
            putChar('/');
            putU32(seenBw[j]);
        }
        putChar('x');
        putU32(seenCnt[j]);
    }
    *p = '\0';
}

}  // namespace MtkAwdl
