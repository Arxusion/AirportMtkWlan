"""Verify unified AWDL session state machine across 5G, 2.4G, DFS, standalone, and multi-peer scenarios."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
test = r"""
#include <cassert>
#include <cstring>
#include <initializer_list>
#include <HAL/Awdl/AWDLPeerSchedule.hpp>
#include <HAL/Awdl/AWDLSessionState.hpp>
#include <HAL/Awdl/AWDLVisitPlan.hpp>
#include <HAL/MtkAwdlBa.hpp>

using namespace MtkAwdl;

struct Obs {
    uint8_t address[6]{};
    uint32_t channel = 0;
    uint32_t frames = 0;
    uint64_t lastFrameUS = 0;
    uint64_t lastScheduleUS = 0;
    uint64_t lastDataRxUS = 0;
    uint32_t drx1s = 0;
    ItlAWDL::PeerSyncInfo sync{};
    uint32_t recentDataRx1s(uint64_t) const { return drx1s; }
};

static const uint8_t iphone[6] = {0x22, 0x20, 0xff, 0xcd, 0xe0, 0xfa};
static const uint8_t ipad[6] = {0x3e, 0xb3, 0xc9, 0x3c, 0x8f, 0x0b};
static const uint8_t localMac[6] = {0x5e, 0xee, 0xfd, 0x5d, 0x87, 0x5f};

int main() {
    constexpr uint64_t now = 50000000;

    // 1. Mac on primary 5 GHz social channel (149 when allowed; 44 only when 149 is disallowed) -> HomeOnly.
    //    On ch 44 in regions where ch 149 is allowed (CN/US), peers still use ch 149 -> allow off-channel visits!
    {
        MacRadioProfile r{};
        r.homeChannel = 149; r.homeWidthMhz = 80; r.homeAllowed = true; r.offchanEnabled = true;
        assert(r.is5G() && r.homeIs5GSocial());
        const auto pol = evaluateSessionPolicy(r, false, true, 44, true);
        assert(pol.mode == SessionMode::HomeOnly && !pol.allowOffchanVisits && pol.activeChannel == 149);

        MacRadioProfile r44Cn{};
        r44Cn.homeChannel = 44; r44Cn.homeWidthMhz = 80; r44Cn.homeAllowed = true;
        r44Cn.offchanEnabled = true; r44Cn.ch149Allowed = true; r44Cn.ch44Allowed = true;
        assert(r44Cn.is5G() && !r44Cn.homeIs5GSocial());
        const auto pol44Cn = evaluateSessionPolicy(r44Cn, false, true, 149, true, 80);
        assert(pol44Cn.mode == SessionMode::OffChannelSession && pol44Cn.allowOffchanVisits && pol44Cn.activeChannel == 149);

        MacRadioProfile r44Eu = r44Cn;
        r44Eu.ch149Allowed = false;
        assert(r44Eu.homeIs5GSocial());
        const auto pol44Eu = evaluateSessionPolicy(r44Eu, false, true, 149, true, 80);
        assert(pol44Eu.mode == SessionMode::HomeOnly && !pol44Eu.allowOffchanVisits && pol44Eu.activeChannel == 44);

        // 2.4 GHz home (ch 6/20) + iPhone 17 advertising 149/80x7, 157/80x4, 6/20x5 ->
        // must promote to OffChannel5G (149/80) instead of trapping transfer on slow 2.4 GHz ch 6!
        MacRadioProfile r6{};
        r6.homeChannel = 6; r6.homeWidthMhz = 20; r6.homeAllowed = true; r6.offchanEnabled = true;
        Obs p6[1]{};
        memcpy(p6[0].address, iphone, 6);
        p6[0].channel = 6; p6[0].frames = 50;
        p6[0].lastFrameUS = p6[0].lastScheduleUS = p6[0].lastDataRxUS = now;
        for (int s : {0, 1, 2, 3, 9, 10, 11}) { p6[0].sync.channels[s] = 149; p6[0].sync.opClasses[s] = 128; }
        for (int s : {4, 5, 12, 13}) { p6[0].sync.channels[s] = 157; p6[0].sync.opClasses[s] = 128; }
        for (int s : {6, 7, 8, 14, 15}) { p6[0].sync.channels[s] = 6; p6[0].sync.opClasses[s] = 81; }
        const auto cls6 = classifyPeer(p6, iphone, r6, now);
        assert(cls6.locality == PeerLocality::OffChannel5G && cls6.preferredChannel == 149 &&
               cls6.preferredWidthMhz == 80 && cls6.dominantSocial);
    }

    // 2. Mac on 5 GHz non-social (157) + same-channel iPhone heard FIRST on 149 with 157 in TLV 18.
    {
        MacRadioProfile r{};
        r.homeChannel = 157; r.homeWidthMhz = 80; r.homeAllowed = true; r.offchanEnabled = true;
        Obs peers[4]{};
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 149; peers[0].frames = 1;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].sync.channels[0] = 157; peers[0].sync.opClasses[0] = 128;
        peers[0].sync.channels[2] = 149; peers[0].sync.opClasses[2] = 124;
        peers[0].sync.channels[8] = 6;   peers[0].sync.opClasses[8] = 81;
        peers[0].sync.channels[10] = 149; peers[0].sync.opClasses[10] = 124;

        const auto cls = classifyPeer(peers, iphone, r, now);
        assert(cls.locality == PeerLocality::SameChannel && cls.preferredChannel == 157);
        const auto disc = evaluateSessionPolicy(r, false, false, 0, false);
        assert(disc.mode == SessionMode::Discovery && disc.awayTlv18 == AwayTlv18Mode::MinimalSocialWithHome);
        assert(!disc.allowAwayForPeer(cls.locality));
        const auto home = evaluateSessionPolicy(r, true, true, 149, true);
        assert(home.mode == SessionMode::HomeSession && !home.allowOffchanVisits && home.activeChannel == 157);

        // Sequence probe summary formatting.
        char summary[64];
        formatPeerSequenceSummary(peers[0].sync.channels, peers[0].sync.opClasses, summary, sizeof(summary));
        assert(!strcmp(summary, "157/80x1,149/20x2,6/20x1"));
    }

    // 3. Mac on 5 GHz non-social (157) + off-channel iPhone (Wi-Fi off or ch 36).
    {
        MacRadioProfile r{};
        r.homeChannel = 157; r.homeWidthMhz = 80; r.homeAllowed = true; r.offchanEnabled = true;
        Obs peers[4]{};
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 149; peers[0].frames = 5;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].sync.channels[0] = 36;
        peers[0].sync.channels[2] = 149;
        peers[0].sync.channels[10] = 149;

        const auto cls = classifyPeer(peers, iphone, r, now);
        assert(cls.locality == PeerLocality::OffChannel5G && cls.preferredChannel == 149);
        const auto idle = evaluateSessionPolicy(r, false, false, 0, true);
        assert(idle.mode == SessionMode::Discovery && idle.awayTlv18 == AwayTlv18Mode::MatchPeerWithHome);
        assert(idle.allowAwayForPeer(cls.locality));
        const auto active = evaluateSessionPolicy(r, false, true, 149, true);
        assert(active.mode == SessionMode::OffChannelSession && active.awayTlv18 == AwayTlv18Mode::FullAway);
        assert(active.allowOffchanVisits && active.activeChannel == 149);
    }

    // 4. Mac on 5 GHz DFS channel (52, homeAllowed=false) -> even a peer advertising 52 routes to 149.
    {
        MacRadioProfile r{};
        r.homeChannel = 52; r.homeWidthMhz = 80; r.homeAllowed = false; r.offchanEnabled = true;
        assert(r.homeRestricted());
        Obs peers[4]{};
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 149; peers[0].frames = 5;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].sync.channels[0] = 52;
        peers[0].sync.channels[2] = 149;

        const auto cls = classifyPeer(peers, iphone, r, now);
        assert(cls.locality == PeerLocality::OffChannel5G && cls.preferredChannel == 149);
        const auto pol = evaluateSessionPolicy(r, true, true, 149, true);
        assert(pol.mode == SessionMode::OffChannelSession && pol.allowOffchanVisits && pol.activeChannel == 149);
    }

    // 5. Mac on 2.4 GHz (ch 1 or ch 6) + same-channel 2.4G iPhone vs 5G/disconnected iPhone.
    {
        MacRadioProfile r{};
        r.homeChannel = 1; r.homeWidthMhz = 20; r.homeAllowed = true; r.offchanEnabled = true;
        assert(r.is2G());
        Obs peers[4]{};
        // Same-channel 2.4G iPhone advertises ch 1 in TLV 18.
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 149; peers[0].frames = 2;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].sync.channels[0] = 1; peers[0].sync.channels[2] = 149;
        assert(classifyPeer(peers, iphone, r, now).locality == PeerLocality::SameChannel);

        // Off-channel iPad on 5G (no ch 1 in TLV 18) -> OffChannel5G (cross-band to 149).
        memcpy(peers[1].address, ipad, 6);
        peers[1].channel = 149; peers[1].frames = 2;
        peers[1].lastFrameUS = peers[1].lastScheduleUS = now;
        peers[1].sync.channels[0] = 149; peers[1].sync.channels[2] = 149;
        const auto ipadCls = classifyPeer(peers, ipad, r, now);
        assert(ipadCls.locality == PeerLocality::OffChannel5G && ipadCls.preferredChannel == 149);
    }

    // 6. Standalone Mac (no Wi-Fi associated, homeChannel=0) -> HomeOnly (no off-channel visits).
    {
        MacRadioProfile r{};
        r.homeChannel = 0; r.offchanEnabled = true;
        assert(r.isStandalone());
        const auto pol = evaluateSessionPolicy(r, false, false, 0, false);
        assert(pol.mode == SessionMode::HomeOnly && !pol.allowOffchanVisits);
    }

    // 7. Multi-peer coexistence & mid-session Wi-Fi toggle (SameChannel -> OffChannel5G -> SameChannel).
    {
        MacRadioProfile r{};
        r.homeChannel = 157; r.homeWidthMhz = 40; r.homeAllowed = true; r.offchanEnabled = true;
        Obs peers[4]{};
        // Idle iPad on 149 only.
        memcpy(peers[0].address, ipad, 6);
        peers[0].channel = 149; peers[0].frames = 10;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].sync.channels[2] = 149;
        // iPhone heard on 157 and 149.
        memcpy(peers[1].address, iphone, 6);
        peers[1].channel = 157; peers[1].frames = 20;
        peers[1].lastFrameUS = peers[1].lastScheduleUS = now - 500000;
        peers[1].sync.channels[0] = 157;
        memcpy(peers[2].address, iphone, 6);
        peers[2].channel = 149; peers[2].frames = 5;
        peers[2].lastFrameUS = peers[2].lastScheduleUS = now - 400000;
        peers[2].sync.channels[0] = 157; peers[2].sync.channels[2] = 149;

        assert(classifyPeer(peers, ipad, r, now).locality == PeerLocality::OffChannel5G);
        assert(classifyPeer(peers, iphone, r, now).locality == PeerLocality::SameChannel);

        // Real iPhone 17 Share-Sheet burst (149/80x5, 6/20x1) while still heard on 157 < 5s ago
        // MUST keep SameChannel instead of flapping into AWAY 149!
        peers[2].lastFrameUS = peers[2].lastScheduleUS = now;
        peers[2].sync.channels[0] = 149;
        assert(classifyPeer(peers, iphone, r, now).locality == PeerLocality::SameChannel);

        // Once home 157 has been silent for >= sessionHomeStickyUS (5 s) (user actually turned off Wi-Fi),
        // the peer cleanly transitions to OffChannel5G.
        const uint64_t afterWifiOff = now + sessionHomeStickyUS;
        peers[2].lastFrameUS = peers[2].lastScheduleUS = afterWifiOff;
        assert(classifyPeer(peers, iphone, r, afterWifiOff).locality == PeerLocality::OffChannel5G);

        // User turns Wi-Fi back ON -> newer schedule restores 157 -> immediately transitions back to SameChannel.
        peers[2].lastFrameUS = peers[2].lastScheduleUS = afterWifiOff + 100000;
        peers[2].sync.channels[0] = 157;
        assert(classifyPeer(peers, iphone, r, afterWifiOff + 100000).locality == PeerLocality::SameChannel);
    }

    // 8. Recipient DELBA builder check (initiator bit = 0, TID encoded in bits 15..12).
    {
        uint8_t delba[baDelbaLength];
        buildRecipientDelba(delba, localMac, iphone, 0);
        uint16_t reason = 0;
        assert(isPeerBaAction(delba, sizeof(delba), iphone, localMac));
        assert(parseRecipientDelba(delba, sizeof(delba), reason) && reason == 37);
        uint8_t tid = 99;
        assert(!parseOriginatorDelba(delba, sizeof(delba), tid));
        buildRecipientDelba(delba, localMac, iphone, 3, true);
        assert(!memcmp(delba + 16, iphone, 6));
        assert((ItlAWDL::read16(delba + 26) >> 12) == 3 && !(ItlAWDL::read16(delba + 26) & delbaInitiator));
    }

    // 9. Dominant-social following on non-social 5 GHz (157/80):
    //    idle (157/80x6, 149/80x2) -> Share-Sheet burst (149/80x5, 6/20x1) -> Data Mode (149/80x11, 157/80x4, 6/20x1) -> idle.
    {
        MacRadioProfile r{};
        r.homeChannel = 157; r.homeWidthMhz = 80; r.homeAllowed = true; r.offchanEnabled = true;
        Obs peers[4]{};
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 157; peers[0].frames = 20;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].sync.awPeriodTU = 16; peers[0].sync.downCounterTU = 64;
        // Idle schedule: 157/80x6, 149/80x2 -> SameChannel.
        for (int s : {0, 1, 2, 8, 9, 10}) { peers[0].sync.channels[s] = 157; peers[0].sync.opClasses[s] = 128; }
        for (int s : {3, 11}) { peers[0].sync.channels[s] = 149; peers[0].sync.opClasses[s] = 128; }
        auto cls = classifyPeer(peers, iphone, r, now);
        assert(cls.isSameChannel() && !cls.dominantSocial && cls.preferredChannel == 157);
        assert(!activeVisitPeer(peers, 157, false, {}, {}, now, true).mask);

        // Share-Sheet burst (5 slots on 149, 1 slot on 6) heard on 149 while 157 was just heard -> stays SameChannel!
        memcpy(peers[1].address, iphone, 6);
        peers[1].channel = 149; peers[1].frames = 4;
        peers[1].lastFrameUS = peers[1].lastScheduleUS = now + 100000;
        peers[1].sync.awPeriodTU = 16; peers[1].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 9, 10}) { peers[1].sync.channels[s] = 149; peers[1].sync.opClasses[s] = 128; }
        peers[1].sync.channels[8] = 6; peers[1].sync.opClasses[8] = 81;
        cls = classifyPeer(peers, iphone, r, now + 100000);
        assert(cls.isSameChannel() && !cls.dominantSocial);

        // AirDrop Data Mode (149/80x11, 157/80x4, 6/20x1) heard on 157 -> immediately promotes to OffChannel5G 149/80!
        const uint64_t tData = now + 200000;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = tData;
        peers[0].lastDataRxUS = tData; // Even with recent home RX, dominant social takes priority!
        memset(peers[0].sync.channels, 0, sizeof(peers[0].sync.channels));
        memset(peers[0].sync.opClasses, 0, sizeof(peers[0].sync.opClasses));
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            peers[0].sync.channels[s] = 149; peers[0].sync.opClasses[s] = 128;
        }
        for (int s : {6, 7, 14, 15}) {
            peers[0].sync.channels[s] = 157; peers[0].sync.opClasses[s] = 128;
        }
        peers[0].sync.channels[8] = 6; peers[0].sync.opClasses[8] = 81;
        cls = classifyPeer(peers, iphone, r, tData);
        assert(cls.locality == PeerLocality::OffChannel5G && cls.dominantSocial);
        assert(cls.preferredChannel == 149 && cls.preferredWidthMhz == 80);
        assert(peerTxChannel(peers, iphone, 157, 157, false, tData, true) == 149);
        // Home-channel RX alone must not renew an off-channel session without away RX/ACK or held TX.
        assert(!activeVisitPeer(peers, 157, false, {}, {}, tData, true).mask);
        VisitTraffic held149{};
        memcpy(held149.address, iphone, 6);
        held149.channel = 149; held149.timeUS = tData;
        const auto win = activeVisitPeer(peers, 157, false, {}, held149, tData, true);
        assert(win.channel == 149 && win.widthMhz == 80 && win.slotCount() == 11);
        const auto pol = evaluateSessionPolicy(r, false, true, win.channel, true, win.widthMhz);
        assert(pol.mode == SessionMode::OffChannelSession && pol.activeChannel == 149 && pol.activeWidthMhz == 80);

        // On a 149/80 router, even a peer advertising 44/80x11 stays HomeOnly.
        MacRadioProfile r149{};
        r149.homeChannel = 149; r149.homeWidthMhz = 80; r149.homeAllowed = true; r149.offchanEnabled = true;
        assert(evaluateSessionPolicy(r149, false, true, 44, true, 80).mode == SessionMode::HomeOnly);

        // Return to idle schedule (157/80x6, 149/80x2) -> immediately drops back to SameChannel!
        const uint64_t tIdle = tData + 100000;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = tIdle;
        memset(peers[0].sync.channels, 0, sizeof(peers[0].sync.channels));
        memset(peers[0].sync.opClasses, 0, sizeof(peers[0].sync.opClasses));
        for (int s : {0, 1, 2, 8, 9, 10}) { peers[0].sync.channels[s] = 157; peers[0].sync.opClasses[s] = 128; }
        for (int s : {3, 11}) { peers[0].sync.channels[s] = 149; peers[0].sync.opClasses[s] = 128; }
        cls = classifyPeer(peers, iphone, r, tIdle);
        assert(cls.isSameChannel() && !cls.dominantSocial && cls.preferredChannel == 157);
    }

    // 10. 2.4 GHz home (ch 6) + peer entering Data Mode (149/80x11, 6/20x4) -> cross-band OffChannel5G 149/80!
    {
        MacRadioProfile r2g{};
        r2g.homeChannel = 6; r2g.homeWidthMhz = 20; r2g.homeAllowed = true; r2g.offchanEnabled = true;
        Obs peers[2]{};
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 6; peers[0].frames = 10;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = peers[0].lastDataRxUS = now;
        peers[0].sync.awPeriodTU = 16; peers[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            peers[0].sync.channels[s] = 149; peers[0].sync.opClasses[s] = 128;
        }
        for (int s : {6, 7, 14, 15}) {
            peers[0].sync.channels[s] = 6; peers[0].sync.opClasses[s] = 81;
        }
        const auto cls = classifyPeer(peers, iphone, r2g, now);
        assert(cls.locality == PeerLocality::OffChannel5G && cls.dominantSocial);
        assert(cls.preferredChannel == 149 && cls.preferredWidthMhz == 80);
        // G2-1b / G2-9 regression: ch 6 home RX alone must NOT infinitely renew a ch 149 session.
        assert(!activeVisitPeer(peers, 6, false, {}, {}, now, true).mask);
        // Once outgoing TX is held for ch 149 (or real ch 149 RX/ACK arrives), promotion succeeds.
        VisitTraffic held2g{};
        memcpy(held2g.address, iphone, 6);
        held2g.channel = 149; held2g.timeUS = now;
        const auto win = activeVisitPeer(peers, 6, false, {}, held2g, now, true);
        assert(win.channel == 149 && win.widthMhz == 80 && win.slotCount() == 11);

        // G2-9 / G2-5a regression: sustained active away data on peer A (149) must beat
        // a single held TX frame to a different idle peer B (44).
        Obs duo[2]{};
        memcpy(duo[0].address, iphone, 6);
        duo[0].channel = 149; duo[0].frames = 20;
        duo[0].lastFrameUS = duo[0].lastScheduleUS = duo[0].lastDataRxUS = now - 50000;
        duo[0].sync.awPeriodTU = 16; duo[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            duo[0].sync.channels[s] = 149; duo[0].sync.opClasses[s] = 128;
        }
        memcpy(duo[1].address, ipad, 6);
        duo[1].channel = 44; duo[1].frames = 5;
        duo[1].lastFrameUS = duo[1].lastScheduleUS = now;
        duo[1].sync.awPeriodTU = 16; duo[1].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 8, 9, 10}) {
            duo[1].sync.channels[s] = 44; duo[1].sync.opClasses[s] = 128;
        }
        VisitTraffic strayHeld44{};
        memcpy(strayHeld44.address, ipad, 6);
        strayHeld44.channel = 44; strayHeld44.timeUS = now;
        const auto chosen = activeVisitPeer(duo, 6, false, {}, strayHeld44, now, true);
        assert(chosen.channel == 149 && chosen.slotCount() == 11);
    }

    // 11. Complete SessionPlan + evaluateTxGate matrix across T1..T5.
    {
        uint8_t peer149And157[16]{};
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) peer149And157[s] = 149;
        for (int s : {6, 7, 14, 15}) peer149And157[s] = 157;
        peer149And157[8] = 6;

        // T2 (157/80) + OffChannelSession(149/80) with same-router peer:
        // Same-band matching 80 MHz width -> allowHomeData=true, TLV 18 = 149/80 + 157/80 + 0/0 on ch 6 slot!
        MacRadioProfile r157{};
        r157.homeChannel = 157; r157.homeWidthMhz = 80; r157.homeAllowed = true; r157.offchanEnabled = true;
        const auto planShared = buildSessionPlan(r157, false, true, 149, true, 80, peer149And157);
        assert(planShared.policy.mode == SessionMode::OffChannelSession);
        assert(planShared.dataChannel == 149 && planShared.dataWidthMhz == 80 && planShared.allowHomeData);
        assert(planShared.tlv18.valid && planShared.minHomeGapMs == 60 && planShared.suppressHomeBusyBlock);
        for (unsigned i = 0; i < 16; ++i) {
            const uint8_t ch = peer149And157[i];
            const uint8_t wantCh = (ch == 149 || ch == 157) ? ch : 0;
            assert(planShared.tlv18.channels[i] == wantCh);
            assert(planShared.tlv18.widthsMhz[i] == (wantCh ? 80 : 0));
        }
        // Shared home TX gate on 157: SendNow when peerOnHomeNow=true, HoldForChannel(149) when peerOnHomeNow=false.
        assert(evaluateTxGate(planShared, true, false, 157, 157, 149, true, true).action == TxGateAction::SendNow);
        const auto holdAway = evaluateTxGate(planShared, true, false, 157, 157, 149, false, true);
        assert(holdAway.action == TxGateAction::HoldForChannel && holdAway.targetChannel == 149);
        assert(evaluateTxGate(planShared, true, true, 149, 157, 149, false, true).action == TxGateAction::SendNow);

        // T2 (157/40 width mismatch vs 149/80): strictly away-only (allowHomeData=false, gaps=0/0, always hold on home).
        MacRadioProfile r157_40 = r157;
        r157_40.homeWidthMhz = 40;
        const auto planMismatch = buildSessionPlan(r157_40, false, true, 149, true, 80, peer149And157);
        assert(!planMismatch.allowHomeData && planMismatch.tlv18.valid && planMismatch.tlv18.channels[6] == 0);
        const auto holdMismatch = evaluateTxGate(planMismatch, true, false, 157, 157, 149, true, false);
        assert(holdMismatch.action == TxGateAction::HoldForChannel && holdMismatch.targetChannel == 149);

        // HomeSession on 157/80: allowHomeData=true, visits=0, TX sends immediately on 157.
        const auto planHome = buildSessionPlan(r157, true, false, 0, false, 20, nullptr);
        assert(planHome.policy.mode == SessionMode::HomeSession && planHome.allowHomeData && !planHome.allowAwayVisits);
        assert(evaluateTxGate(planHome, true, false, 157, 157, 157, false, true).action == TxGateAction::SendNow);

        // T2 (157/80) + pure Wi-Fi-Off peer (149/80 + 0 extension slots, no other channels): FullAway 149/80x16.
        uint8_t peerWifiOff[16]{};
        for (int s : {0, 1, 2, 3, 4}) peerWifiOff[s] = 149;
        const auto planWifiOff = buildSessionPlan(r157, false, true, 149, true, 80, peerWifiOff);
        assert(!planWifiOff.allowHomeData && planWifiOff.tlv18.valid && planWifiOff.tlv18.channels[6] == 149);

        // T3 (DFS 52/80, homeAllowed=false): allowHomeData=false, FullAway 149/80x16.
        MacRadioProfile rDfs{};
        rDfs.homeChannel = 52; rDfs.homeWidthMhz = 80; rDfs.homeAllowed = false; rDfs.offchanEnabled = true;
        uint8_t peerDfs[16]{};
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) peerDfs[s] = 149;
        const auto planDfs = buildSessionPlan(rDfs, false, true, 149, true, 80, peerDfs);
        assert(!planDfs.allowHomeData && planDfs.tlv18.valid && planDfs.tlv18.channels[6] == 149);

        // T4 (2.4 GHz ch 6/20 -> 149/80 cross-band): allowHomeData=false, gaps=0/0.
        MacRadioProfile r2g{};
        r2g.homeChannel = 6; r2g.homeWidthMhz = 20; r2g.homeAllowed = true; r2g.offchanEnabled = true;
        uint8_t peer2g[16]{};
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) peer2g[s] = 149;
        for (int s : {6, 7, 14, 15}) peer2g[s] = 6;
        const auto plan2g = buildSessionPlan(r2g, false, true, 149, true, 80, peer2g);
        assert(!plan2g.allowHomeData && plan2g.tlv18.valid && plan2g.tlv18.channels[0] == 149 &&
               plan2g.tlv18.channels[6] == 0);

        // T1 (149/80 social home) & T5 (standalone 149/80): HomeOnly, 0 visits, allowHomeData=true.
        MacRadioProfile r149{};
        r149.homeChannel = 149; r149.homeWidthMhz = 80; r149.homeAllowed = true; r149.offchanEnabled = true;
        const auto plan149 = buildSessionPlan(r149, false, true, 44, true, 80, peer149And157);
        assert(plan149.policy.mode == SessionMode::HomeOnly && !plan149.allowAwayVisits && plan149.allowHomeData);

        // 12. Multi-peer isolation: activeVisitPeer carries the selected peer's own 16-slot channels
        //     so a newer idle home peer (iPad 157x6,149x2) never contaminates an active off-channel iPhone (149x15+6x1).
        Obs multi[2]{};
        memcpy(multi[0].address, iphone, 6);
        multi[0].channel = 149; multi[0].frames = 30;
        multi[0].lastFrameUS = multi[0].lastScheduleUS = multi[0].lastDataRxUS = now;
        multi[0].sync.awPeriodTU = 16; multi[0].sync.downCounterTU = 64;
        for (int s = 0; s < 16; ++s) {
            multi[0].sync.channels[s] = (s == 8) ? 6 : 149;
            multi[0].sync.opClasses[s] = (s == 8) ? 81 : 128;
        }
        memcpy(multi[1].address, ipad, 6);
        multi[1].channel = 157; multi[1].frames = 10;
        multi[1].lastFrameUS = multi[1].lastScheduleUS = now + 10000; // Fresher than iPhone!
        multi[1].sync.awPeriodTU = 16; multi[1].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 8, 9, 10}) { multi[1].sync.channels[s] = 157; multi[1].sync.opClasses[s] = 128; }
        for (int s : {3, 11}) { multi[1].sync.channels[s] = 149; multi[1].sync.opClasses[s] = 128; }

        const auto selectedWin = activeVisitPeer(multi, 157, false, {}, {}, now + 10000, true);
        assert(selectedWin.channel == 149 && selectedWin.slotCount() == 15);
        assert(selectedWin.channels[0] == 149 && selectedWin.channels[6] == 149 && selectedWin.channels[8] == 6);
        const auto isolatedPlan = buildSessionPlan(r157, false, true, selectedWin.channel, true,
                                                   selectedWin.widthMhz, selectedWin.channels);
        assert(!isolatedPlan.allowHomeData && isolatedPlan.tlv18.channels[6] == 149 && isolatedPlan.tlv18.channels[8] == 0);

        // 13. Bystander dominant-social peer (149/80x11, ZERO traffic with this Mac) must NEVER
        //     trigger activeVisitPeer / hijack the radio.
        Obs bystander[2]{};
        memcpy(bystander[0].address, iphone, 6);
        bystander[0].channel = 157; bystander[0].frames = 40;
        bystander[0].lastFrameUS = bystander[0].lastScheduleUS = now;
        bystander[0].lastDataRxUS = 0; // Zero traffic with us!
        bystander[0].sync.awPeriodTU = 16; bystander[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            bystander[0].sync.channels[s] = 149; bystander[0].sync.opClasses[s] = 128;
        }
        for (int s : {6, 7, 14, 15}) {
            bystander[0].sync.channels[s] = 157; bystander[0].sync.opClasses[s] = 128;
        }
        bystander[0].sync.channels[8] = 6; bystander[0].sync.opClasses[8] = 81;
        assert(!activeVisitPeer(bystander, 157, false, {}, {}, now, true).mask);
        // Home-channel RX alone must not renew an away session; held TX or real away RX promotes immediately.
        bystander[0].lastDataRxUS = now;
        assert(!activeVisitPeer(bystander, 157, false, {}, {}, now, true).mask);
        VisitTraffic heldBystander{};
        memcpy(heldBystander.address, iphone, 6);
        heldBystander.channel = 149; heldBystander.timeUS = now;
        assert(activeVisitPeer(bystander, 157, false, {}, heldBystander, now, true).channel == 149);

        // 14. Secondary social ch 44 discrimination + live unicast Data-plane channel priority:
        //     - Genuine same-AP peer on ch 44 (44/80x5, 149/80x4, 6/20x1) stays SameChannel (44/80).
        //     - Unassociated / cellular Low-Power peer (44/80x1, 149/80x2, 6/20x1) classifies
        //       immediately as OffChannel5G (149/80), stays idle without traffic, promotes to
        //       OffChannelSession with allowHomeData=false & expanded 149/80 extension slots upon
        //       data arrival, and holds through the 6s human-tap grace.
        //     - Live unicast Data on ch 44 still wins SameChannel (44/80) via Tier 2.
        MacRadioProfile r44{};
        r44.homeChannel = 44; r44.homeWidthMhz = 80; r44.homeAllowed = true; r44.offchanEnabled = true;

        // Genuine same-AP ch 44 peer (e.g. iPhone 17 on ly123_5G ch 44) stays SameChannel.
        Obs sameAp44[1]{};
        memcpy(sameAp44[0].address, ipad, 6);
        sameAp44[0].channel = 44; sameAp44[0].frames = 30;
        sameAp44[0].lastFrameUS = sameAp44[0].lastScheduleUS = now - 500000ULL;
        sameAp44[0].sync.awPeriodTU = 16; sameAp44[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 4, 8, 12}) { sameAp44[0].sync.channels[s] = 44; sameAp44[0].sync.opClasses[s] = 128; }
        for (int s : {2, 3, 10, 11}) { sameAp44[0].sync.channels[s] = 149; sameAp44[0].sync.opClasses[s] = 128; }
        sameAp44[0].sync.channels[6] = 6; sameAp44[0].sync.opClasses[6] = 81;
        assert(classifyPeer(sameAp44, ipad, r44, now).locality == PeerLocality::SameChannel);

        Obs lp[2]{};
        memcpy(lp[0].address, iphone, 6);
        lp[0].channel = 44; lp[0].frames = 20;
        lp[0].lastFrameUS = lp[0].lastScheduleUS = now - 2000000ULL; // 2s old idle slot-0 Action
        lp[0].sync.awPeriodTU = 16; lp[0].sync.downCounterTU = 64;
        lp[0].sync.channels[0] = 44; lp[0].sync.opClasses[0] = 128;
        lp[0].sync.channels[2] = 149; lp[0].sync.opClasses[2] = 128;
        lp[0].sync.channels[8] = 6; lp[0].sync.opClasses[8] = 81;
        lp[0].sync.channels[10] = 149; lp[0].sync.opClasses[10] = 128;
        memcpy(lp[1].address, iphone, 6);
        lp[1].channel = 149; lp[1].frames = 20;
        lp[1].lastFrameUS = lp[1].lastScheduleUS = now - 4000000ULL; // 4s old schedule on 149
        lp[1].sync = lp[0].sync;
        // Idle (no data): unassociated 44x1/149x2 peer classifies as OffChannel5G(149/80)
        // immediately, while activeVisitPeer stays empty (zero traffic -> never hijacks radio).
        const auto clsIdleLp = classifyPeer(lp, iphone, r44, now);
        assert(clsIdleLp.locality == PeerLocality::OffChannel5G && clsIdleLp.preferredChannel == 149 &&
               clsIdleLp.preferredWidthMhz == 80);
        assert(!activeVisitPeer(lp, 44, false, {}, {}, now, true).mask);
        // Peer knocks with TCP SYN / ClientHello on ch 149: activates OffChannelSession on 149/80
        // with allowHomeData=false (only 1 home slot < 2) and 149/80 across extension slots!
        lp[1].lastDataRxUS = now - 5000ULL;
        const auto clsKnock = classifyPeer(lp, iphone, r44, now);
        assert(clsKnock.locality == PeerLocality::OffChannel5G && clsKnock.preferredChannel == 149 &&
               clsKnock.preferredWidthMhz == 80);
        const auto winKnock = activeVisitPeer(lp, 44, false, {}, {}, now, true);
        assert(winKnock.channel == 149 && winKnock.mask != 0);
        const auto planLp = buildSessionPlan(r44, false, true, winKnock.channel, true,
                                             winKnock.widthMhz, winKnock.channels);
        assert(planLp.policy.mode == SessionMode::OffChannelSession && !planLp.allowHomeData);
        assert(planLp.tlv18.valid && planLp.tlv18.channels[0] == 0 && planLp.tlv18.channels[8] == 0);
        assert(planLp.tlv18.channels[1] == 149 && planLp.tlv18.widthsMhz[1] == 80 &&
               planLp.tlv18.channels[2] == 149 && planLp.tlv18.channels[5] == 149);
        // 6s away grace keeps OffChannelSession hot across 4.5s human tap latency after DISCOVER.
        assert(activeVisitPeer(lp, 44, false, {}, {}, now + 4500000ULL, true).channel == 149);
        // On secondary social ch 44, even if an active 149 peer temporarily advertises >= 2 ch 44
        // slots (e.g. 149/80x11 + 44/80x4), keep OffChannelSession strictly away-only (allowHomeData=false).
        uint8_t peer149And44[16]{};
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) peer149And44[s] = 149;
        for (int s : {6, 7, 14, 15}) peer149And44[s] = 44;
        peer149And44[8] = 6;
        const auto plan44AwayOnly = buildSessionPlan(r44, false, true, 149, true, 80, peer149And44);
        assert(plan44AwayOnly.policy.mode == SessionMode::OffChannelSession && !plan44AwayOnly.allowHomeData);
        // Physical-channel immediacy: while visiting 149 with peerOnAwayNow=true, never hold for 44.
        const auto planDisc = buildSessionPlan(r44, false, false, 0, true, 20, nullptr);
        assert(evaluateTxGate(planDisc, true, true, 149, 44, 44, false, true, true).action == TxGateAction::SendNow);
        // A stray ch 44 frame while 149 data is fresh and peer still favors 149 (149x2 > 44x1)
        // must NOT hijack OffChannel5G(149) back into SameChannel(44) / HomeSession blackout!
        lp[0].lastDataRxUS = now;
        const auto clsNoHijack = classifyPeer(lp, iphone, r44, now);
        assert(clsNoHijack.locality == PeerLocality::OffChannel5G && clsNoHijack.preferredChannel == 149);
        // Once peer genuinely uses ch 44 without active 149 data (pure ch 44 session), Tier 2 wins SameChannel(44).
        lp[1].lastDataRxUS = 0;
        const auto clsHome = classifyPeer(lp, iphone, r44, now);
        assert(clsHome.locality == PeerLocality::SameChannel && clsHome.preferredChannel == 44);
    }

    // 15. Non-CN regulatory domains (ETSI DE/GB/EU and Japan JP: ch149Allowed=false, ch44 primary social).
    {
        // 15a. Associated on ch 36/80 in DE/JP: primary social is 44; stale ch 149 observation
        //      is ignored and never leaks out of classifyPeer / peerTxChannel / activeVisitPeer.
        MacRadioProfile r36Eu{};
        r36Eu.homeChannel = 36; r36Eu.homeWidthMhz = 80; r36Eu.homeAllowed = true;
        r36Eu.offchanEnabled = true; r36Eu.ch149Allowed = false; r36Eu.ch44Allowed = true;
        assert(r36Eu.preferredSocial5G() == 44 && !r36Eu.homeIs5GSocial());
        assert(!r36Eu.canVisitSocial(149) && r36Eu.canVisitSocial(44));

        Obs stale149[2]{};
        memcpy(stale149[0].address, iphone, 6);
        stale149[0].channel = 149; stale149[0].frames = 5;
        stale149[0].lastFrameUS = stale149[0].lastScheduleUS = stale149[0].lastDataRxUS = now;
        stale149[0].sync.awPeriodTU = 16; stale149[0].sync.downCounterTU = 64;
        for (int s = 0; s < 16; ++s) { stale149[0].sync.channels[s] = 149; stale149[0].sync.opClasses[s] = 128; }
        assert(classifyPeer(stale149, iphone, r36Eu, now).locality == PeerLocality::Unknown);
        assert(peerTxChannel(stale149, iphone, r36Eu, 36, now) == 0);
        assert(!activeVisitPeer(stale149, r36Eu, {}, {}, now).mask);

        // Once the peer is heard on ch 44/80, classifyPeer / peerTxChannel / activeVisitPeer all target 44/80.
        memcpy(stale149[1].address, iphone, 6);
        stale149[1].channel = 44; stale149[1].frames = 4;
        stale149[1].lastFrameUS = stale149[1].lastScheduleUS = stale149[1].lastDataRxUS = now;
        stale149[1].sync.awPeriodTU = 16; stale149[1].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 8, 9, 10, 11}) { stale149[1].sync.channels[s] = 44; stale149[1].sync.opClasses[s] = 128; }
        const auto clsEu = classifyPeer(stale149, iphone, r36Eu, now);
        assert(clsEu.locality == PeerLocality::OffChannel5G && clsEu.preferredChannel == 44 &&
               clsEu.preferredWidthMhz == 80);
        assert(peerTxChannel(stale149, iphone, r36Eu, 36, now) == 44);
        const auto winEu = activeVisitPeer(stale149, r36Eu, {}, {}, now);
        assert(winEu.channel == 44 && winEu.widthMhz == 80 && winEu.mask != 0);
        const auto planEu = buildSessionPlan(r36Eu, false, true, winEu.channel, true,
                                             winEu.widthMhz, winEu.channels);
        assert(planEu.policy.mode == SessionMode::OffChannelSession && planEu.dataChannel == 44 &&
               planEu.dataWidthMhz == 80);

        // 15b. Associated on ch 52/80 (DFS) in DE/JP: homeAllowed=false -> Discovery defaults to ch 44.
        MacRadioProfile r52Eu = r36Eu;
        r52Eu.homeChannel = 52; r52Eu.homeAllowed = false;
        const auto discDfsEu = buildSessionPlan(r52Eu, false, false, 0, false);
        assert(discDfsEu.policy.mode == SessionMode::Discovery && discDfsEu.policy.activeChannel == 44 &&
               !discDfsEu.allowHomeData);

        // 15c. Associated on 2.4 GHz ch 6/20 in DE/JP: peer advertising 44/80x7, 36/80x4, 6/20x5
        //      auto-promotes to OffChannel5G(44/80).
        MacRadioProfile r6Eu = r36Eu;
        r6Eu.homeChannel = 6; r6Eu.homeWidthMhz = 20; r6Eu.homeAllowed = true;
        Obs p6Eu[1]{};
        memcpy(p6Eu[0].address, ipad, 6);
        p6Eu[0].channel = 6; p6Eu[0].frames = 30;
        p6Eu[0].lastFrameUS = p6Eu[0].lastScheduleUS = p6Eu[0].lastDataRxUS = now;
        p6Eu[0].sync.awPeriodTU = 16; p6Eu[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 9, 10, 11}) { p6Eu[0].sync.channels[s] = 44; p6Eu[0].sync.opClasses[s] = 128; }
        for (int s : {4, 5, 12, 13}) { p6Eu[0].sync.channels[s] = 36; p6Eu[0].sync.opClasses[s] = 128; }
        for (int s : {6, 7, 8, 14, 15}) { p6Eu[0].sync.channels[s] = 6; p6Eu[0].sync.opClasses[s] = 81; }
        const auto cls6Eu = classifyPeer(p6Eu, ipad, r6Eu, now);
        assert(cls6Eu.locality == PeerLocality::OffChannel5G && cls6Eu.preferredChannel == 44 &&
               cls6Eu.preferredWidthMhz == 80 && cls6Eu.dominantSocial);
        assert(peerTxChannel(p6Eu, ipad, r6Eu, 6, now) == 44);
        assert(!activeVisitPeer(p6Eu, r6Eu, {}, {}, now).mask);
        VisitTraffic held44Eu{};
        memcpy(held44Eu.address, ipad, 6);
        held44Eu.channel = 44; held44Eu.timeUS = now;
        assert(activeVisitPeer(p6Eu, r6Eu, {}, held44Eu, now).channel == 44);

        // 15d. discoveryBoostActive ignores disallowed ch 149 slots in DE/JP, boosts on ch 44 slots.
        uint8_t only149[16]{};
        uint8_t only44[16]{};
        for (int i = 0; i < 6; ++i) { only149[i] = 149; only44[i] = 44; }
        assert(discoveryBoostActive(only149, 36, false, false, false, true));
        assert(!discoveryBoostActive(only149, 36, false, false, false, false));
        assert(discoveryBoostActive(only44, 36, false, false, false, false));
    }

    // 16. G2-1b / G2-9 data-plane reality beats advertised schedule:
    //     Peer on 2.4 GHz ch 6 advertises S6-07 (149/80x15, 6/20x1) while streaming sustained
    //     unicast data (drx1s=50) on ch 6 with zero ch 149 data -> must stay SameChannel(6)
    //     so ch 6 ADDBA is never rejected. Once real ch 149 data arrives, promotes to 149/80.
    {
        MacRadioProfile r6{};
        r6.homeChannel = 6; r6.homeWidthMhz = 20; r6.homeAllowed = true; r6.offchanEnabled = true;
        Obs split[2]{};
        memcpy(split[0].address, iphone, 6);
        split[0].channel = 6; split[0].frames = 200;
        split[0].lastFrameUS = split[0].lastScheduleUS = split[0].lastDataRxUS = now;
        split[0].drx1s = 50;
        for (int s = 0; s < 16; ++s) {
            split[0].sync.channels[s] = (s == 8) ? 6 : 149;
            split[0].sync.opClasses[s] = (s == 8) ? 81 : 128;
        }
        const auto clsLive6 = classifyPeer(split, iphone, r6, now);
        assert(clsLive6.locality == PeerLocality::SameChannel && clsLive6.preferredChannel == 6 &&
               !clsLive6.dominantSocial && clsLive6.homeDataRx1s == 50);

        // Once ch 149 actually starts receiving data, dominant 149/80 takes over immediately.
        memcpy(split[1].address, iphone, 6);
        split[1].channel = 149; split[1].frames = 5;
        split[1].lastFrameUS = split[1].lastScheduleUS = split[1].lastDataRxUS = now + 10000;
        split[1].drx1s = 4;
        split[1].sync = split[0].sync;
        const auto clsMoved149 = classifyPeer(split, iphone, r6, now + 10000);
        assert(clsMoved149.locality == PeerLocality::OffChannel5G && clsMoved149.preferredChannel == 149);
    }

    // 17. S44-10 (44/80x8, 149/80x7, 6/20x1) split by home band:
    //     - On 5G ch 44 home: stays SameChannel(44/80) (zero off-channel switch overhead).
    //     - On 2.4G ch 6 home (CN/US): prefers clean primary social 149/80 over AP-shared 44/80.
    //     - On 2.4G ch 6 home (EU/JP, ch149Allowed=false): selects 44/80.
    //     - On 2.4G ch 6 home when peer actually streams sustained data on 44/80 (drx1s=40, 149=0):
    //       follows live 44/80 data plane.
    {
        Obs s4410[2]{};
        memcpy(s4410[0].address, iphone, 6);
        s4410[0].channel = 6; s4410[0].frames = 40;
        s4410[0].lastFrameUS = s4410[0].lastScheduleUS = now;
        for (int s : {0, 1, 2, 3, 8, 9, 10, 11}) { s4410[0].sync.channels[s] = 44; s4410[0].sync.opClasses[s] = 128; }
        for (int s : {4, 5, 6, 7, 12, 13, 14}) { s4410[0].sync.channels[s] = 149; s4410[0].sync.opClasses[s] = 128; }
        s4410[0].sync.channels[15] = 6; s4410[0].sync.opClasses[15] = 81;

        MacRadioProfile r44{};
        r44.homeChannel = 44; r44.homeWidthMhz = 80; r44.homeAllowed = true; r44.offchanEnabled = true;
        Obs s4410On44[1] = {s4410[0]};
        s4410On44[0].channel = 44;
        const auto cls5g = classifyPeer(s4410On44, iphone, r44, now);
        assert(cls5g.locality == PeerLocality::SameChannel && cls5g.preferredChannel == 44 && !cls5g.sparseHome);

        MacRadioProfile r6Cn{};
        r6Cn.homeChannel = 6; r6Cn.homeWidthMhz = 20; r6Cn.homeAllowed = true; r6Cn.offchanEnabled = true;
        const auto cls2gCn = classifyPeer(s4410, iphone, r6Cn, now);
        assert(cls2gCn.locality == PeerLocality::OffChannel5G && cls2gCn.preferredChannel == 149 &&
               cls2gCn.preferredWidthMhz == 80 && cls2gCn.dominantSocial);

        MacRadioProfile r6Eu = r6Cn;
        r6Eu.ch149Allowed = false;
        const auto cls2gEu = classifyPeer(s4410, iphone, r6Eu, now);
        assert(cls2gEu.locality == PeerLocality::OffChannel5G && cls2gEu.preferredChannel == 44 &&
               cls2gEu.preferredWidthMhz == 80);

        memcpy(s4410[1].address, iphone, 6);
        s4410[1].channel = 44; s4410[1].frames = 80;
        s4410[1].lastFrameUS = s4410[1].lastScheduleUS = s4410[1].lastDataRxUS = now;
        s4410[1].drx1s = 40;
        s4410[1].sync = s4410[0].sync;
        const auto cls2gLive44 = classifyPeer(s4410, iphone, r6Cn, now);
        assert(cls2gLive44.locality == PeerLocality::OffChannel5G && cls2gLive44.preferredChannel == 44 &&
               !cls2gLive44.dominantSocial);
    }

    // 18. Secondary social ch 44 sparse Low-Power trickle (S44-04: 149/80x4, 44/80x1, 6/20x1):
    //     - Immediate reply (<500 ms, drx1s=1): SameChannel(44) with sparseHome=true.
    //     - Stale trickle (>=500 ms, drx1s=1): OffChannel5G(149/80) so HomeSession never locks 24 s.
    //     - Active home stream (>=500 ms, drx1s=10): stays SameChannel(44).
    {
        MacRadioProfile r44{};
        r44.homeChannel = 44; r44.homeWidthMhz = 80; r44.homeAllowed = true; r44.offchanEnabled = true;
        Obs s4404[1]{};
        memcpy(s4404[0].address, iphone, 6);
        s4404[0].channel = 44; s4404[0].frames = 10;
        s4404[0].lastFrameUS = s4404[0].lastScheduleUS = now;
        s4404[0].lastDataRxUS = now - 100000ULL;
        s4404[0].drx1s = 1;
        for (int s : {2, 3, 10, 11}) { s4404[0].sync.channels[s] = 149; s4404[0].sync.opClasses[s] = 128; }
        s4404[0].sync.channels[0] = 44; s4404[0].sync.opClasses[0] = 128;
        s4404[0].sync.channels[8] = 6; s4404[0].sync.opClasses[8] = 81;

        const auto clsImm = classifyPeer(s4404, iphone, r44, now);
        assert(clsImm.locality == PeerLocality::SameChannel && clsImm.sparseHome);

        s4404[0].lastDataRxUS = now - 600000ULL;
        const auto clsTrickle = classifyPeer(s4404, iphone, r44, now);
        assert(clsTrickle.locality == PeerLocality::OffChannel5G && clsTrickle.preferredChannel == 149 &&
               clsTrickle.sparseHome);

        s4404[0].drx1s = 10;
        const auto clsActive = classifyPeer(s4404, iphone, r44, now);
        assert(clsActive.locality == PeerLocality::SameChannel && clsActive.homeDataRx1s == 10);
    }

    // 19. Unified SessionPlan ownerMac & VisitPeerWindow::address isolation.
    {
        MacRadioProfile r6{};
        r6.homeChannel = 6; r6.homeWidthMhz = 20; r6.homeAllowed = true; r6.offchanEnabled = true;
        Obs peers[2]{};
        memcpy(peers[0].address, iphone, 6);
        peers[0].channel = 149; peers[0].frames = 30;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = peers[0].lastDataRxUS = now;
        peers[0].sync.awPeriodTU = 16; peers[0].sync.downCounterTU = 64;
        for (int s = 0; s < 16; ++s) { peers[0].sync.channels[s] = (s == 8) ? 6 : 149; peers[0].sync.opClasses[s] = (s == 8) ? 81 : 128; }
        memcpy(peers[1].address, ipad, 6);
        peers[1].channel = 44; peers[1].frames = 10;
        peers[1].lastFrameUS = peers[1].lastScheduleUS = now;
        peers[1].sync.awPeriodTU = 16; peers[1].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 8, 9, 10}) { peers[1].sync.channels[s] = 44; peers[1].sync.opClasses[s] = 128; }

        const auto win = activeVisitPeer(peers, r6, {}, {}, now);
        assert(win.channel == 149 && memcmp(win.address, iphone, 6) == 0);
        const auto awayPlan = buildSessionPlan(r6, false, true, win.channel, true, win.widthMhz, win.channels, win.address);
        assert(awayPlan.hasOwner && awayPlan.matchesOwner(iphone) && !awayPlan.matchesOwner(ipad));
        const auto homePlan = buildSessionPlan(r6, true, false, 0, false, 20, nullptr, ipad);
        assert(homePlan.hasOwner && homePlan.matchesOwner(ipad) && !homePlan.matchesOwner(iphone));
        const auto discPlan = buildSessionPlan(r6, false, false, 0, true, 20, nullptr, iphone);
        assert(!discPlan.hasOwner && !discPlan.matchesOwner(iphone));
        MacRadioProfile r149{};
        r149.homeChannel = 149; r149.homeWidthMhz = 80; r149.homeAllowed = true; r149.offchanEnabled = true;
        const auto activeOnly = buildSessionPlan(r149, true, false, 0, false, 20, nullptr, iphone);
        assert(activeOnly.policy.mode == SessionMode::HomeOnly && activeOnly.hasOwner && activeOnly.matchesOwner(iphone));
        const auto idleOnly = buildSessionPlan(r149, false, false, 0, false, 20, nullptr, iphone);
        assert(idleOnly.policy.mode == SessionMode::HomeOnly && !idleOnly.hasOwner);
    }

    // 23. Sticky OffChannelSession owner resists bystander ch 149 bursts while active (<1.5 s),
    //     then hands off cleanly once idle (>=1.5 s).
    {
        MacRadioProfile r44{};
        r44.homeChannel = 44; r44.homeWidthMhz = 80; r44.homeAllowed = true; r44.offchanEnabled = true;
        const uint8_t uploader[6] = {0x7e, 0x1c, 0x41, 0x57, 0x7c, 0xfa};
        const uint8_t bystander[6] = {0x3a, 0xfe, 0xd5, 0x0a, 0xc7, 0x35};
        Obs peers[2]{};
        // Active uploader on S44-11 (149/80x11, 44/80x4, 6/20x1).
        memcpy(peers[0].address, uploader, 6);
        peers[0].channel = 149; peers[0].frames = 120;
        peers[0].lastFrameUS = peers[0].lastScheduleUS = now;
        peers[0].lastDataRxUS = now - 200000ULL; // 200 ms ago (e.g. during brief home gap)
        peers[0].sync.awPeriodTU = 16; peers[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            peers[0].sync.channels[s] = 149; peers[0].sync.opClasses[s] = 128;
        }
        for (int s : {6, 7, 14, 15}) { peers[0].sync.channels[s] = 44; peers[0].sync.opClasses[s] = 128; }
        peers[0].sync.channels[8] = 6; peers[0].sync.opClasses[8] = 81;

        // Bystander sends a fresher burst on 149 with a shorter 4-slot 149 schedule.
        memcpy(peers[1].address, bystander, 6);
        peers[1].channel = 149; peers[1].frames = 500;
        peers[1].lastFrameUS = peers[1].lastScheduleUS = now;
        peers[1].lastDataRxUS = now - 10000ULL; // 10 ms ago (fresher than uploader!)
        peers[1].sync.awPeriodTU = 16; peers[1].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 9, 10, 11, 12, 13, 14}) {
            peers[1].sync.channels[s] = 149; peers[1].sync.opClasses[s] = 128;
        }
        VisitTraffic bystanderHeld{};
        memcpy(bystanderHeld.address, bystander, 6);
        bystanderHeld.channel = 149;
        bystanderHeld.timeUS = now - 5000ULL;

        // With preferredOwner=uploader, uploader retains ownership despite bystander's newer RX + held TX.
        const auto kept = activeVisitPeer(peers, r44, {}, bystanderHeld, now, uploader);
        assert(kept.channel == 149 && memcmp(kept.address, uploader, 6) == 0);

        // Once uploader has been idle for >= visitOwnerStickyUS (1.5 s), bystander cleanly takes over.
        peers[0].lastDataRxUS = now - visitOwnerStickyUS;
        const auto handedOff = activeVisitPeer(peers, r44, {}, {}, now, uploader);
        assert(handedOff.channel == 149 && memcmp(handedOff.address, bystander, 6) == 0);
    }

    // 24. Probe-Then-Commit state machine: breaks Tier 0 self-blinding deadlock on non-social 5 GHz
    //     (e.g. ch 157/80 with 149/80x11 + 157/80x4) and 2.4 GHz (ch 1/6), while preserving G2-1b/G2-9
    //     HomeFallback when the advertised social channel stays silent across bounded visits.
    {
        // 24a. 5G ch 157/80 real iPhone (149/80x11 + 157/80x4 + 6/20x1) streaming on 157 first
        //      (drx1s=60): previously deadlocked in HomeSession(157, visits=0). With AwayProbeTracker,
        //      enters Probing(149) -> OffChannelSession(149/80, allowHomeData=true) -> Visit #1 hears
        //      ch 149 RX -> ConfirmedAway.
        MacRadioProfile r157{};
        r157.homeChannel = 157; r157.homeWidthMhz = 80; r157.homeAllowed = true; r157.offchanEnabled = true;
        Obs p157[2]{};
        memcpy(p157[0].address, iphone, 6);
        p157[0].channel = 157; p157[0].frames = 80;
        p157[0].lastFrameUS = p157[0].lastScheduleUS = p157[0].lastDataRxUS = now;
        p157[0].drx1s = 60;
        p157[0].sync.awPeriodTU = 16; p157[0].sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            p157[0].sync.channels[s] = 149; p157[0].sync.opClasses[s] = 128;
        }
        for (int s : {6, 7, 14, 15}) {
            p157[0].sync.channels[s] = 157; p157[0].sync.opClasses[s] = 128;
        }
        p157[0].sync.channels[8] = 6; p157[0].sync.opClasses[8] = 81;

        AwayProbeTracker probe{};
        probe.update(p157, r157, nullptr, 0, nullptr, 0, 0, nullptr, false, 157, now);
        assert(probe.status == AwayProbeStatus::Probing && probe.targetChannel == 149 &&
               probe.probesStarted == 1);
        const auto clsProbe = classifyPeer(p157, iphone, r157, now, &probe);
        assert(clsProbe.locality == PeerLocality::OffChannel5G && clsProbe.preferredChannel == 149 &&
               clsProbe.preferredWidthMhz == 80 && clsProbe.dominantSocial);
        assert(peerTxChannel(p157, iphone, r157, 157, now, &probe) == 149);
        const auto winProbe = activeVisitPeer(p157, r157, {}, {}, now, nullptr, &probe);
        assert(winProbe.channel == 149 && winProbe.widthMhz == 80 && winProbe.slotCount() == 11 &&
               winProbe.validUntilUS <= now + awayProbeMaxWindowUS);
        const auto planProbe = buildSessionPlan(r157, false, true, winProbe.channel, true,
                                                winProbe.widthMhz, winProbe.channels, winProbe.address);
        assert(planProbe.policy.mode == SessionMode::OffChannelSession &&
               planProbe.dataChannel == 149 && planProbe.allowHomeData && planProbe.allowAwayVisits);

        // Visit #1 reaches 149 and hears real iPhone data -> ConfirmedAway!
        const uint64_t tAway = now + 250000ULL;
        memcpy(p157[1].address, iphone, 6);
        p157[1].channel = 149; p157[1].frames = 10;
        p157[1].lastFrameUS = p157[1].lastScheduleUS = p157[1].lastDataRxUS = tAway;
        p157[1].drx1s = 40;
        p157[1].sync = p157[0].sync;
        assert(probe.noteAwayActivity(iphone, 149));
        assert(probe.status == AwayProbeStatus::ConfirmedAway && probe.probesConfirmedAway == 1);
        probe.update(p157, r157, nullptr, 0, nullptr, 0, 0, iphone, true, 149, tAway);
        assert(probe.status == AwayProbeStatus::ConfirmedAway);
        const auto clsConfirmed = classifyPeer(p157, iphone, r157, tAway, &probe);
        assert(clsConfirmed.locality == PeerLocality::OffChannel5G && clsConfirmed.preferredChannel == 149);

        // Reverse AirDrop (Mac -> iPhone on 157): home TX ACK alone triggers Probing(149) too.
        AwayProbeTracker revProbe{};
        Obs p157Rev[1] = {p157[0]};
        p157Rev[0].lastDataRxUS = 0; p157Rev[0].drx1s = 0;
        revProbe.update(p157Rev, r157, iphone, now, nullptr, 0, 0, nullptr, false, 157, now);
        assert(revProbe.status == AwayProbeStatus::Probing && revProbe.targetChannel == 149);
        assert(activeVisitPeer(p157Rev, r157, {}, {}, now, nullptr, &revProbe).channel == 149);

        // 24b. G2-1b / G2-9 liar on 2.4 GHz ch 6 (advertises 149/80x15 + 6/20x1 while streaming
        //      drx1s=50 strictly on ch 6, ZERO packets on 149): runs bounded visits, transitions to
        //      HomeFallback, locks HomeSession(6/20, visits=0), stays stable across sustained stream,
        //      and resets cleanly to Idle once home goes idle for >= 6 s.
        MacRadioProfile r6{};
        r6.homeChannel = 6; r6.homeWidthMhz = 20; r6.homeAllowed = true; r6.offchanEnabled = true;
        Obs liar[2]{};
        memcpy(liar[0].address, iphone, 6);
        liar[0].channel = 6; liar[0].frames = 200;
        liar[0].lastFrameUS = liar[0].lastScheduleUS = liar[0].lastDataRxUS = now;
        liar[0].drx1s = 50;
        liar[0].sync.awPeriodTU = 16; liar[0].sync.downCounterTU = 64;
        for (int s = 0; s < 16; ++s) {
            liar[0].sync.channels[s] = (s == 8) ? 6 : 149;
            liar[0].sync.opClasses[s] = (s == 8) ? 81 : 128;
        }
        AwayProbeTracker liarProbe{};
        liarProbe.update(liar, r6, nullptr, 0, nullptr, 0, 0, nullptr, false, 6, now);
        assert(liarProbe.status == AwayProbeStatus::Probing && liarProbe.targetChannel == 149);
        assert(classifyPeer(liar, iphone, r6, now, &liarProbe).locality == PeerLocality::OffChannel5G);
        assert(activeVisitPeer(liar, r6, {}, {}, now, nullptr, &liarProbe).channel == 149);

        // Simulate 2 completed quiet visits to ch 149 over 1.85 s while ch 6 keeps streaming.
        liarProbe.noteRadioState(true, 149);
        liarProbe.noteRadioState(false, 6);
        liarProbe.noteRadioState(true, 149);
        liarProbe.noteRadioState(false, 6);
        const uint64_t tFallback = now + awayProbeMinWindowUS + 50000ULL;
        liar[0].lastFrameUS = liar[0].lastScheduleUS = liar[0].lastDataRxUS = tFallback;
        liarProbe.update(liar, r6, nullptr, 0, nullptr, 0, 0, nullptr, false, 6, tFallback);
        assert(liarProbe.status == AwayProbeStatus::HomeFallback && liarProbe.probesFellBackHome == 1);
        const auto clsFallback = classifyPeer(liar, iphone, r6, tFallback, &liarProbe);
        assert(clsFallback.locality == PeerLocality::SameChannel && clsFallback.preferredChannel == 6 &&
               !clsFallback.dominantSocial);
        assert(!activeVisitPeer(liar, r6, {}, {}, tFallback, nullptr, &liarProbe).mask);

        // Stays in HomeFallback without periodic re-probe hiccups while home transfer continues.
        const uint64_t tStillStreaming = tFallback + 12000000ULL;
        liar[0].lastFrameUS = liar[0].lastScheduleUS = liar[0].lastDataRxUS = tStillStreaming;
        liarProbe.update(liar, r6, nullptr, 0, nullptr, 0, 0, nullptr, false, 6, tStillStreaming);
        assert(liarProbe.status == AwayProbeStatus::HomeFallback && liarProbe.probesStarted == 1);

        // Once home goes idle for >= sessionPeerFreshUS (6 s), HomeFallback resets cleanly to Idle.
        const uint64_t tIdleAfter = tStillStreaming + sessionPeerFreshUS + 100000ULL;
        liar[0].lastFrameUS = liar[0].lastScheduleUS = tIdleAfter;
        liarProbe.update(liar, r6, nullptr, 0, nullptr, 0, 0, nullptr, false, 6, tIdleAfter);
        assert(liarProbe.status == AwayProbeStatus::Idle);

        // 24c. Idle bystander with dominant 149/80x11 schedule and ZERO home/away traffic
        //      must NEVER start a probe or hijack the radio.
        Obs quiet[1] = {p157[0]};
        quiet[0].lastDataRxUS = 0; quiet[0].drx1s = 0;
        AwayProbeTracker quietProbe{};
        quietProbe.update(quiet, r157, nullptr, 0, nullptr, 0, 0, nullptr, false, 157, now);
        assert(quietProbe.status == AwayProbeStatus::Idle && quietProbe.probesStarted == 0);
        assert(!activeVisitPeer(quiet, r157, {}, {}, now, nullptr, &quietProbe).mask);

        // 24d. Active OffChannelSession owned by peer A blocks peer B from starting a home probe.
        AwayProbeTracker blockedProbe{};
        blockedProbe.update(p157, r157, nullptr, 0, nullptr, 0, 0, ipad, false, 157, now);
        assert(blockedProbe.status == AwayProbeStatus::Idle && blockedProbe.probesStarted == 0);

        // 24e. Home ch 44 with genuine same-AP peer (44/80x8 + 149/80x7 -> dominantSocial=0)
        //      never starts a probe.
        MacRadioProfile r44{};
        r44.homeChannel = 44; r44.homeWidthMhz = 80; r44.homeAllowed = true; r44.offchanEnabled = true;
        Obs same44[1]{};
        memcpy(same44[0].address, iphone, 6);
        same44[0].channel = 44; same44[0].frames = 80;
        same44[0].lastFrameUS = same44[0].lastScheduleUS = same44[0].lastDataRxUS = now;
        same44[0].drx1s = 60;
        for (int s : {0, 1, 2, 3, 8, 9, 10, 11}) { same44[0].sync.channels[s] = 44; same44[0].sync.opClasses[s] = 128; }
        for (int s : {4, 5, 6, 7, 12, 13, 14}) { same44[0].sync.channels[s] = 149; same44[0].sync.opClasses[s] = 128; }
        same44[0].sync.channels[15] = 6; same44[0].sync.opClasses[15] = 81;
        AwayProbeTracker probe44{};
        probe44.update(same44, r44, nullptr, 0, nullptr, 0, 0, nullptr, false, 44, now);
        assert(probe44.status == AwayProbeStatus::Idle && probe44.probesStarted == 0);
        assert(classifyPeer(same44, iphone, r44, now, &probe44).locality == PeerLocality::SameChannel);

        // 24f. Hard wall-time cap (3.2 s) resolves Probing -> HomeFallback even if PM1 delayed visits.
        liar[0].lastFrameUS = liar[0].lastScheduleUS = liar[0].lastDataRxUS = now;
        AwayProbeTracker capProbe{};
        capProbe.update(liar, r6, nullptr, 0, nullptr, 0, 0, nullptr, false, 6, now);
        assert(capProbe.status == AwayProbeStatus::Probing);
        const uint64_t tCap = now + awayProbeMaxWindowUS;
        liar[0].lastFrameUS = liar[0].lastScheduleUS = tCap;
        capProbe.update(liar, r6, nullptr, 0, nullptr, 0, 0, nullptr, false, 6, tCap);
        assert(capProbe.status == AwayProbeStatus::HomeFallback && capProbe.probesFellBackHome == 1);
    }
}
"""
with tempfile.TemporaryDirectory(prefix="mtk-awdl-session-") as directory:
    source = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    source.write_text(test)
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(root / "include"),
                    str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
