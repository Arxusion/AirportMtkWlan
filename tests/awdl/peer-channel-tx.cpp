#include <algorithm>
#include <cassert>
#include <vector>
#include <HAL/MtkAwdlAnnouncement.hpp>
#include <HAL/MtkLLWTxAudit.hpp>
#include <HAL/Awdl/AWDLPeerSchedule.hpp>
#include <HAL/Awdl/AWDLVisitPlan.hpp>

using std::min;
enum { kIOReturnSuccess, kIOReturnBusy, kIOReturnNotReady, kIOReturnBadArgument };
static uint64_t nowUS = 20000000;
static uint64_t clockUS() { return nowUS; }
static const uint8_t dst[] = {2,2,3,4,5,6};

struct AirportItlwm {
    MtkAwdl::AnnouncementCompletions counts{};
    uint8_t physical = 157;
    unsigned submitUS = 0, flushes = 0;
    int result = kIOReturnSuccess;
    bool allowAwayQos = false;
    std::vector<uint8_t> sent, lastFrame;
    std::vector<MtkAwdl::TxKind> kinds;
    bool readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &out) { out = counts; return true; }
    int transmitAwdlAnnouncement(const uint8_t *frame, size_t length, MtkAwdl::TxKind kind, uint8_t channel, bool) {
        if (physical == 149 && !allowAwayQos) assert(frame[0] == 0x08 && (kind == MtkAwdl::TxKind::Data || kind == MtkAwdl::TxKind::GroupData));
        if (physical == 149 && allowAwayQos) assert(frame[0] == 0x88);
        assert(channel == physical);
        if (result != kIOReturnSuccess) return result;
        lastFrame.assign(frame, frame + length);
        sent.push_back(channel);
        kinds.push_back(kind);
        nowUS += submitUS;
        return kIOReturnSuccess;
    }
    void flushAwdlData() { ++flushes; }
};

struct MtkAWDLInterface {
    struct Observation {
        uint8_t address[6], channel;
        unsigned frames;
        uint64_t lastFrameUS, lastScheduleUS, lastDataRxUS;
        ItlAWDL::PeerSyncInfo sync;
    };
    Observation observedPeers[8]{};
    struct Packet { bool lowLatency; uint16_t length; uint8_t bytes[120], heldForChannel; uint64_t queuedUS; };
    enum { dataCapacity = 32, kDataResumeLateUS = 4000 };
    Packet dataFrames[dataCapacity]{};
    unsigned dataHead{}, dataQueued{}, dataDoneCount{}, dataAckQueued{}, offchanTxHeld{}, offchanTxFlushed{};
    unsigned dataTxQueued{}, dataEct1Cleared{}, dataRejected{}, visitRequests{}, sparseHomePauses{};
    uint8_t activeChannel = 157, infraChannel = 157, urgentChannel{}, timingPeer[6]{};
    bool infraAllowed = true;
    MtkAwdl::SessionPlan currentSessionPlan{};
    MtkAwdl::AwayProbeTracker awayProbe{};
    MtkAwdl::VisitTraffic heldVisit{};
    uint64_t urgentUntil{}, nextNdpSyncUS = 1, requestedMac = 4;
    uint32_t offchanMdnsToggle = 0;
    uint16_t announcementSequence{};
    uint16_t llwSequence{};
    unsigned llwQueued{}, llwRadio{}, llwApple{}, llwTid7{}, llwSkipped{};
    bool llwMixed = false;
    MtkAwdl::LLWTxAudit llwAudit;
    MtkAwdl::LLWFlows llwFlows{};
    uint8_t announcementFrame[2048]{};
    bool visiting{}, dataPumpPending{}, txQueueBackpressured{}, ipv6Enabled = true;
    ItlAWDL::PeerWindowEvidence windowEvidence{};
    ItlAWDL::PeerSchedule peerSchedule{};
    ItlAWDL::PeerPauseState dataPause{};
    ItlAWDL::PeerDataProbe dataProbe{};
    MtkAwdl::RecentDataPeers dataActivity{};
    struct Timer { unsigned delay{}; void setTimeoutUS(unsigned us) { delay = us; } };
    Timer pump, announcement, *dataPump = &pump, *announcementTimer = &announcement;
    const uint8_t *queuedUnicastPeer() const;
    bool isInactive() const { return false; }
    bool autoTimingAllowed() const { return true; }
    void bindTimingPeer(const uint8_t *mac, uint64_t) { memcpy(timingPeer, mac, 6); }
    MtkAwdl::MacRadioProfile buildRadioProfile() const {
        MtkAwdl::MacRadioProfile r{};
        r.homeChannel = infraChannel;
        r.homeWidthMhz = infraChannel >= 36 ? 80 : 20;
        r.homeAllowed = infraAllowed;
        r.offchanEnabled = true;
        return r;
    }
    void setProperty(const char *, unsigned, unsigned) {}
    void refreshChannel(AirportItlwm *c) { activeChannel = c->physical; visiting = activeChannel != infraChannel; }
    void serviceVisitPlan(AirportItlwm *) { ++visitRequests; }
    void serviceData(AirportItlwm *, uint64_t);
    void scheduleDataPump(bool);
    void radioChanged(AirportItlwm *);
    void hear(unsigned i, uint8_t ch, uint64_t at) {
        observedPeers[i] = {{},ch,1,at,0,0,{}};
        memcpy(observedPeers[i].address, dst, 6);
    }
    void enqueue() {
        auto &p = dataFrames[(dataHead + dataQueued++) % dataCapacity];
        p = {}; p.length = 58; p.queuedUS = nowUS;
        memcpy(p.bytes, dst, 6); memcpy(p.bytes + 6, &requestedMac, 6);
        p.bytes[12] = 0x86; p.bytes[13] = 0xdd;
        auto ip = p.bytes + 14;
        ip[0] = 0x60; ip[5] = 4; ip[6] = 58; ip[7] = 64;
        ip[8] = ip[24] = 0xfe; ip[9] = ip[25] = 0x80; ip[40] = 128;
    }
};
#include "pump.inc"

int main() {
    for (bool mixed : {false,true}) {
        AirportItlwm camera;
        MtkAWDLInterface stream;
        stream.llwMixed = mixed;
        camera.counts.peerWcidActive = true;
        camera.counts.peerChannel = 157;
        camera.counts.peerBaRxActiveTidMask = 1;
        memcpy(camera.counts.peerMac,dst,6);
        for (int i=0;i<12;++i) {
            camera.counts.peerLastDataAckUS = nowUS;
            stream.hear(0,157,nowUS);
            stream.bindTimingPeer(dst,nowUS);
            stream.enqueue();
            auto &p = stream.dataFrames[stream.dataHead];
            p.lowLatency = true;
            ++stream.llwQueued;
            p.length = 120;
            p.bytes[19] = p.bytes[59] = 66;
            p.bytes[20] = 17;
            p.bytes[22] = p.bytes[38] = 0xfd;
            p.bytes[54] = 10; p.bytes[56] = 11;
            stream.serviceData(&camera,nowUS);
            const auto &frame = camera.lastFrame;
            const bool apple = mixed && i >= 3 && i < 6;
            assert(camera.sent.size() == size_t(i + 1));
            assert(frame.size() == (apple ? 148u : 140u));
            assert(frame[0] == 0x88 && frame[24] == 7 && !memcmp(frame.data() + 4, dst, 6));
            assert(frame[32] == (apple ? 8 : 0x86));
            nowUS += 1000000;
        }
        assert(stream.llwApple==(mixed ? 3u : 0u) && stream.llwTid7==12);
        nowUS = 20000000;
    }
    {
        AirportItlwm camera;
        MtkAWDLInterface stream;
        stream.hear(0, 157, nowUS);
        stream.bindTimingPeer(dst, nowUS);
        stream.enqueue();
        stream.dataFrames[0].lowLatency = true;
        ++stream.llwQueued;
        stream.serviceData(&camera, nowUS);
        assert(camera.kinds.size() == 1 && camera.kinds[0] == MtkAwdl::TxKind::Data);
        assert(MtkAwdl::isLLWControl(stream.announcementFrame, 76));
        assert(stream.announcementSequence == 1 && !stream.llwQueued);
        camera.counts.peerWcidActive = true;
        camera.counts.peerChannel = 157;
        camera.counts.peerLastDataAckUS = nowUS;
        camera.counts.peerBaRxActiveTidMask = 1;
        memcpy(camera.counts.peerMac, dst, 6);
        stream.llwSequence = 4095;
        auto media = [&] {
            stream.enqueue();
            auto &p = stream.dataFrames[stream.dataHead];
            p.length = 62;
            p.lowLatency = true;
            ++stream.llwQueued;
            p.bytes[19] = 8; p.bytes[20] = 17;
            p.bytes[22] = p.bytes[38] = 0xfd;
            p.bytes[54] = 10; p.bytes[56] = 11; p.bytes[59] = 8;
        };
        for (int seq : {4095, 0}) {
            media();
            stream.serviceData(&camera, nowUS);
            auto f = stream.announcementFrame;
            assert(f[0] == 0x88 && f[24] == 7 && (ItlAWDL::read16(f+22) >> 4) == seq);
            assert(MtkAwdl::isLLWControl(f, 82) && camera.kinds.back() == MtkAwdl::TxKind::Data);
            assert(stream.announcementSequence == 1 && !stream.llwQueued);
        }
        media();
        stream.dataFrames[stream.dataHead].queuedUS -= 100000;
        stream.enqueue();
        stream.serviceData(&camera, nowUS);
        assert(!stream.dataQueued && !stream.llwQueued && camera.sent.size() == 4);
        assert(stream.announcementFrame[0] == 0x88 && stream.announcementFrame[24] == 0);
        assert(stream.announcementSequence == 2 && !MtkAwdl::isLLWData(stream.announcementFrame,86));
        media();
        assert(stream.llwAudit.stale==1 && stream.llwAudit.maxSkipUS==100000);
        for (int result : {kIOReturnBusy,kIOReturnNotReady,kIOReturnBadArgument}) {
            camera.result=result;
            stream.serviceData(&camera,nowUS);
        }
        assert(stream.llwAudit.busy==1 && stream.llwAudit.notReady==1);
        assert(stream.llwAudit.hal==1 && stream.llwSkipped==2 && !stream.llwQueued);
        camera.result=kIOReturnSuccess;
        media();
        stream.currentSessionPlan.hasOwner = true;
        stream.currentSessionPlan.ownerMac[0] = 8;
        stream.serviceData(&camera, nowUS);
        assert(!stream.dataQueued && !stream.llwQueued && camera.sent.size() == 4);
        assert(stream.llwAudit.owner==1 && stream.llwSkipped==3);
        media();
        stream.dataFrames[stream.dataHead].queuedUS -= 100000;
        stream.enqueue();
        stream.serviceData(&camera,nowUS);
        assert(stream.llwAudit.both==1 && stream.llwSkipped==4);
    }
    AirportItlwm radio;
    radio.counts.visitTxUntil = UINT64_MAX;
    radio.counts.visitsAvailable = true;
    MtkAWDLInterface iface;
    auto pump = [&] { iface.dataPumpPending = false; iface.serviceData(&radio, nowUS); };
    auto move = [&](uint8_t ch) { radio.physical = ch; iface.radioChanged(&radio); };
    iface.hear(0, 149, nowUS);
    iface.hear(1, 157, nowUS - 15000000);
    iface.enqueue(); pump(); pump();
    assert(iface.dataQueued == 1 && radio.sent.empty() && iface.visitRequests == 1);
    assert(iface.offchanTxHeld == 1 && iface.urgentChannel == 149);
    move(0); assert(!iface.dataPumpPending);
    iface.dataProbe.lastTxUS = nowUS;
    move(149); assert(iface.dataPumpPending && iface.pump.delay == 1);
    pump();
    assert(!iface.dataQueued && radio.sent.back() == 149 && iface.offchanTxFlushed == 1);
    nowUS += ItlAWDL::PeerDataProbe::intervalUS;
    iface.hear(1, 157, nowUS);
    move(157); iface.enqueue(); pump();
    assert(!iface.dataQueued && radio.sent.back() == 157 && iface.offchanTxHeld == 1);
    iface.hear(0, 149, nowUS - 15000000);
    move(149); iface.enqueue(); pump();
    assert(iface.dataQueued == 1 && iface.offchanTxHeld == 2 && !iface.urgentChannel);
    move(157); assert(iface.dataPumpPending); pump();
    assert(!iface.dataQueued && radio.sent.back() == 157 && iface.offchanTxFlushed == 2);
    iface.hear(0, 149, nowUS);
    iface.hear(1, 157, nowUS - 15000000);
    iface.enqueue(); pump(); nowUS += 799999; pump();
    assert(iface.dataQueued == 1);
    ++nowUS; pump(); assert(!iface.dataQueued && radio.sent.back() == 157);
    iface.enqueue(); pump(); assert(iface.dataQueued == 1);
    radio.counts.visitsAvailable = false; nowUS += 20000; pump();
    assert(!iface.dataQueued && iface.offchanTxFlushed == 2);
    // Freshly queued away traffic can fill the non-aggregated window without a probe tick.
    radio.counts.visitsAvailable = true;
    radio.counts.peerWcidActive = true;
    radio.counts.peerBaState = MtkAwdl::PeerBaState::Active;
    radio.counts.peerBw = 80;
    memcpy(radio.counts.peerMac, dst, 6);
    move(149);
    for (int rate : {0, 6, 10}) {
        const unsigned limit = rate >= 6 ? 16 : 8;
        radio.counts.txRateIdx = rate;
        radio.counts.dataInFlight = 0;
        iface.dataProbe.lastTxUS = nowUS;
        const auto before = radio.sent.size();
        for (unsigned i = 0; i <= limit; ++i) iface.enqueue();
        pump();
        assert(radio.sent.size() == before + limit && iface.dataQueued == 1);
        radio.counts.dataInFlight = limit;
        pump(); assert(iface.dataQueued == 1);
        --radio.counts.dataInFlight;
        pump(); assert(!iface.dataQueued);
    }
    // The first submission crosses the cutoff. Keep its successor queued across the return.
    radio.counts.dataInFlight = 0;
    radio.submitUS = 1;
    radio.counts.visitTxUntil = nowUS + 1;
    const auto sent = radio.sent.size();
    const auto flushes = radio.flushes;
    iface.enqueue(); iface.enqueue(); pump();
    assert(nowUS == radio.counts.visitTxUntil && radio.sent.size() == sent + 1);
    assert(iface.dataQueued == 1 && radio.flushes == flushes + 1);
    pump(); ++nowUS; pump(); move(0); pump(); move(157); pump();
    assert(iface.dataQueued == 1 && radio.sent.size() == sent + 1);
    move(149); radio.counts.visitTxUntil = nowUS + 100000; pump();
    assert(!iface.dataQueued && radio.sent.size() == sent + 2 && radio.sent.back() == 149);
    iface.hear(0, 6, nowUS);
    assert(!MtkAwdl::peerTxChannel(iface.observedPeers, dst, 157, 157, false, nowUS));
    assert(MtkAwdl::peerTxChannel(iface.observedPeers, dst, 157, 157, true, nowUS) == 6);
    // Fresh home-channel evidence wins over a temporary away visit on 149.
    iface.hear(0, 149, nowUS);
    iface.hear(1, 157, nowUS - 500000);
    assert(MtkAwdl::peerTxChannel(iface.observedPeers, dst, 157, 149, false, nowUS) == 157);
    // Once home evidence ages past sessionHomeStickyUS (5 s), away channel takes over.
    iface.hear(1, 157, nowUS - MtkAwdl::sessionHomeStickyUS);
    assert(MtkAwdl::peerTxChannel(iface.observedPeers, dst, 157, 149, false, nowUS) == 149);
    // Even without recent home frames, a peer whose fresh 149 schedule advertises home 157 routes to 157.
    iface.observedPeers[0].lastScheduleUS = nowUS;
    iface.observedPeers[0].sync.channels[0] = 157;
    assert(MtkAwdl::peerTxChannel(iface.observedPeers, dst, 157, 149, false, nowUS) == 157);
    // On a DFS/disallowed home channel (homeAllowed=false), the same peer routes to social 149.
    assert(MtkAwdl::peerTxChannel(iface.observedPeers, dst, 157, 149, false, nowUS, false) == 149);
    iface.observedPeers[0].lastScheduleUS = 0;
    iface.observedPeers[0].sync = {};
    iface.hear(1, 157, nowUS - 15000000);

    // Off-channel WCID 14 installed on channel 149 uses QoS + BA window (48, or 16 near visitTxUntil).
    radio.allowAwayQos = true;
    radio.submitUS = 0;
    radio.counts.peerWcidActive = true;
    radio.counts.peerChannel = 149;
    radio.counts.peerBw = 20;
    radio.counts.peerBaWinSize = 64;
    radio.counts.peerBaState = MtkAwdl::PeerBaState::Idle;
    radio.counts.peerLastDataAckUS = nowUS;
    radio.counts.visitTxUntil = nowUS + 80000;
    iface.hear(0, 149, nowUS);
    move(149);
    radio.kinds.clear();
    iface.enqueue();
    pump();
    assert(!iface.dataQueued && radio.kinds.size() == 1 &&
           radio.kinds.back() == MtkAwdl::TxKind::DataBaEligible);

    radio.counts.peerBaState = MtkAwdl::PeerBaState::Active;
    radio.counts.dataInFlight = 0;
    const auto beforeBa = radio.sent.size();
    for (unsigned i = 0; i < 50; ++i) iface.enqueue();
    pump();
    assert(radio.sent.size() == beforeBa + 48 && iface.dataQueued == 2);
    // Taper in-flight limit to 16 in the final 10 ms before visitTxUntil.
    iface.dataQueued = 0;
    radio.counts.visitTxUntil = nowUS + 8000;
    const auto beforeTaper = radio.sent.size();
    for (unsigned i = 0; i < 20; ++i) iface.enqueue();
    pump();
    assert(radio.sent.size() == beforeTaper + 16 && iface.dataQueued == 4);

    // On 2.4 GHz home (ch 1), IPv6 multicast (33:33:...) must be held for observed 5 GHz social
    // peer (ch 149) with urgentChannel=149 so mDNS/NDP resolves instead of failing with NWError -65553.
    iface.dataQueued = 0;
    iface.urgentChannel = 0;
    iface.urgentUntil = 0;
    iface.infraChannel = 1;
    radio.physical = 1;
    iface.refreshChannel(&radio);
    radio.allowAwayQos = false;
    radio.counts.peerWcidActive = false;
    radio.counts.dataInFlight = 0;
    radio.counts.visitTxUntil = nowUS + 80000;
    iface.hear(0, 149, nowUS);
    iface.observedPeers[1] = {};
    {
        auto &m = iface.dataFrames[(iface.dataHead + iface.dataQueued++) % MtkAWDLInterface::dataCapacity];
        m = {}; m.length = 58; m.queuedUS = nowUS;
        m.bytes[0] = 0x33; m.bytes[1] = 0x33; m.bytes[2] = 0x00; m.bytes[3] = 0x00; m.bytes[4] = 0x00; m.bytes[5] = 0xfb;
        memcpy(m.bytes + 6, &iface.requestedMac, 6);
        m.bytes[12] = 0x86; m.bytes[13] = 0xdd;
        auto ip = m.bytes + 14;
        ip[0] = 0x60; ip[5] = 4; ip[6] = 58; ip[7] = 255;
        ip[8] = 0xfe; ip[9] = 0x80; ip[24] = 0xff; ip[25] = 0x02; ip[40] = 128;
    }
    const auto visBeforeMcast = iface.visitRequests;
    const auto sentBeforeMcast = radio.sent.size();
    pump();
    assert(iface.dataQueued == 1 && radio.sent.size() == sentBeforeMcast);
    assert(iface.urgentChannel == 149 && iface.visitRequests == visBeforeMcast + 1);
    // When radio enters 149, multicast flushes cleanly on 149.
    move(149);
    pump();
    assert(!iface.dataQueued && radio.sent.size() == sentBeforeMcast + 1 &&
           radio.sent.back() == 149 && radio.kinds.back() == MtkAwdl::TxKind::GroupData);

    // On non-social 5 GHz home (157) in Discovery:
    // 1) mDNS multicast alternates between home (157, odd) and social 149 (even) so both same-AP and cross-AP peers see us.
    // 2) Solicited-Node NS (33:33:ff:XX:YY:ZZ) immediately refreshes stale peer into dataActivity + nextNdpSyncUS=0.
    iface.infraChannel = 157;
    radio.physical = 157;
    iface.refreshChannel(&radio);
    iface.currentSessionPlan = {};
    iface.offchanMdnsToggle = 0;
    iface.urgentChannel = 0;
    iface.urgentUntil = 0;
    iface.dataQueued = 0;
    auto pushMcast = [&](uint8_t b2, uint8_t b3, uint8_t b4, uint8_t b5) {
        auto &m = iface.dataFrames[(iface.dataHead + iface.dataQueued++) % MtkAWDLInterface::dataCapacity];
        m = {}; m.length = 58; m.queuedUS = nowUS;
        m.bytes[0] = 0x33; m.bytes[1] = 0x33; m.bytes[2] = b2; m.bytes[3] = b3; m.bytes[4] = b4; m.bytes[5] = b5;
        memcpy(m.bytes + 6, &iface.requestedMac, 6);
        m.bytes[12] = 0x86; m.bytes[13] = 0xdd;
        auto ip = m.bytes + 14;
        ip[0] = 0x60; ip[5] = 4; ip[6] = 58; ip[7] = 255;
        ip[8] = 0xfe; ip[9] = 0x80; ip[24] = 0xff; ip[25] = 0x02; ip[40] = 128;
    };
    nowUS += ItlAWDL::PeerDataProbe::intervalUS;
    const auto sentBefore5gMdns = radio.sent.size();
    pushMcast(0x00, 0x00, 0x00, 0xfb);
    pump(); // 1st mDNS (odd) -> sent immediately on 157
    assert(!iface.dataQueued && radio.sent.size() == sentBefore5gMdns + 1 && radio.sent.back() == 157);
    pushMcast(0x00, 0x00, 0x00, 0xfb);
    pump(); // 2nd mDNS (even) -> held for 149 with urgentChannel=149
    assert(iface.dataQueued == 1 && iface.urgentChannel == 149);
    move(149); pump();
    assert(!iface.dataQueued && radio.sent.back() == 149);
    // Solicited-Node NS matching stale peer dst (last 3 bytes 4,5,6) immediately revives NDP sync!
    move(157);
    iface.hear(0, 149, nowUS - 200000000ULL); // stale (200s old)
    iface.dataActivity = {};
    iface.nextNdpSyncUS = 999999;
    pushMcast(0xff, dst[3], dst[4], dst[5]);
    pump();
    assert(iface.nextNdpSyncUS == 0 && iface.dataActivity.recent(dst, nowUS));

    // Flushing a held unicast packet on ch 149 keeps heldVisit alive for a 300 ms handoff bridge
    // so serviceVisitPlan() does not flap AWAY -> DISC -> AWAY in the ~4 ms before TX_FREE awayAck.
    iface.dataQueued = 0;
    iface.urgentChannel = 0;
    iface.urgentUntil = 0;
    iface.heldVisit = {};
    iface.observedPeers[0] = {};
    iface.observedPeers[1] = {};
    radio.allowAwayQos = false;
    radio.counts.peerWcidActive = false;
    radio.counts.dataInFlight = 0;
    radio.counts.visitTxUntil = UINT64_MAX;
    move(157);
    iface.hear(0, 149, nowUS);
    iface.observedPeers[0].lastScheduleUS = nowUS;
    iface.observedPeers[0].sync.awPeriodTU = 16;
    iface.observedPeers[0].sync.channels[2] = 149;
    iface.observedPeers[0].sync.opClasses[2] = 128;
    iface.enqueue();
    pump();
    assert(iface.dataQueued == 1 && iface.urgentChannel == 149);
    memcpy(iface.heldVisit.address, dst, 6);
    iface.heldVisit.channel = 149;
    iface.heldVisit.timeUS = nowUS;
    nowUS += 50000;
    move(149);
    pump();
    assert(!iface.dataQueued && radio.sent.back() == 149);
    // 4 ms after flush (before awayAck arrives): activeVisitPeer must still stay on 149.
    const auto bridgeStart = nowUS;
    assert(iface.heldVisit.matches(dst, 149));
    auto bridgedPeer = MtkAwdl::activeVisitPeer(
        iface.observedPeers, iface.buildRadioProfile(), MtkAwdl::VisitTraffic{},
        iface.heldVisit, bridgeStart + 4000);
    assert(bridgedPeer.mask != 0 && bridgedPeer.channel == 149);
    // 299 ms after flush: still bridged; 300 ms after flush without ACK: cleanly expired.
    bridgedPeer = MtkAwdl::activeVisitPeer(
        iface.observedPeers, iface.buildRadioProfile(), MtkAwdl::VisitTraffic{},
        iface.heldVisit, bridgeStart + 299999);
    assert(bridgedPeer.mask != 0 && bridgedPeer.channel == 149);
    bridgedPeer = MtkAwdl::activeVisitPeer(
        iface.observedPeers, iface.buildRadioProfile(), MtkAwdl::VisitTraffic{},
        iface.heldVisit, bridgeStart + 300000);
    assert(bridgedPeer.mask == 0);
    // If the peer moves back to home (157) while bridged, unholding on home clears heldVisit immediately.
    nowUS = bridgeStart + 10000;
    move(157);
    iface.hear(1, 157, nowUS);
    iface.enqueue();
    pump();
    assert(!iface.dataQueued && radio.sent.back() == 157 && iface.heldVisit.timeUS == 0);

    // Non-owner home packet must NOT spin-block in serviceData() when timingPeer is locked to another owner.
    const uint8_t otherOwner[6] = {0x02, 9, 9, 9, 9, 9};
    iface.currentSessionPlan = MtkAwdl::buildSessionPlan(
        iface.buildRadioProfile(), true, false, 0, false, 80, nullptr, otherOwner);
    assert(iface.currentSessionPlan.hasOwner);
    memcpy(iface.timingPeer, otherOwner, 6);
    iface.dataActivity.note(dst, nowUS);
    iface.enqueue();
    pump();
    assert(!iface.dataQueued && radio.sent.back() == 157);
    assert(memcmp(iface.timingPeer, otherOwner, 6) == 0);

    // Early away-channel arrival (visitTxNotBefore > now) holds TX without dropping frames,
    // schedules dataPump for the remaining wait, releases on boundary or early peer RX,
    // and channelChanged resets any pending long wait back to 1 us.
    iface.currentSessionPlan = {};
    iface.dataQueued = 0;
    iface.observedPeers[0] = {};
    iface.observedPeers[1] = {};
    iface.hear(0, 149, nowUS);
    radio.allowAwayQos = true;
    radio.counts.peerWcidActive = true;
    radio.counts.peerChannel = 149;
    radio.counts.peerBaState = MtkAwdl::PeerBaState::Active;
    radio.counts.peerBaWinSize = 64;
    radio.counts.peerBw = 80;
    memcpy(radio.counts.peerMac, dst, 6);
    radio.counts.dataInFlight = 0;
    radio.counts.visitTxUntil = nowUS + 200000;
    radio.counts.visitTxNotBefore = nowUS + 12000;
    move(149);
    const auto sentBeforeEarlyHold = radio.sent.size();
    iface.enqueue();
    pump();
    assert(iface.dataQueued == 1 && radio.sent.size() == sentBeforeEarlyHold);
    assert(iface.dataPumpPending && iface.pump.delay == 12000);
    nowUS += 11999;
    pump();
    assert(iface.dataQueued == 1 && radio.sent.size() == sentBeforeEarlyHold);
    assert(iface.dataPumpPending && iface.pump.delay == 100);
    ++nowUS;
    pump();
    assert(!iface.dataQueued && radio.sent.size() == sentBeforeEarlyHold + 1 && radio.sent.back() == 149);
    // Early peer RX clears visitTxNotBefore and releases queued TX immediately.
    radio.counts.visitTxNotBefore = nowUS + 12000;
    iface.enqueue();
    pump();
    assert(iface.dataQueued == 1 && iface.dataPumpPending && iface.pump.delay == 12000);
    // Returning home while dataPumpPending holds a 12 ms delay resets timer to 1 us.
    move(157);
    assert(iface.dataPumpPending && iface.pump.delay == 1);
    move(149);
    radio.counts.visitTxNotBefore = 0;
    pump();
    assert(!iface.dataQueued && radio.sent.back() == 149);
}
