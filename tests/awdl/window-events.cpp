#include <arpa/inet.h>
#include <cassert>
#include <cstring>
#include <vector>
#include <HAL/Awdl/AWDLVisitPlan.hpp>
#include <HAL/Awdl/AWDLPeerSchedule.hpp>
#include <cstdint>

using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnNotReady, kIOReturnBadArgument };
enum { APPLE80211_VERSION = 1, APPLE80211_M_AWDL_AVAILABILITY_WINDOW_START = 41, APPLE80211_M_AWDL_AVAILABILITY_WINDOW_EXTENSIONS_END = 43,
       APPLE80211_C_FLAG_2GHZ = 8, APPLE80211_C_FLAG_5GHZ = 16, APPLE80211_C_FLAG_20MHZ = 2,
       APPLE80211_C_FLAG_40MHZ = 4, APPLE80211_C_FLAG_80MHZ = 0x400 };
struct apple80211_channel { uint32_t version, channel, flags; };
struct apple80211_awdl_election_params { uint8_t top_master[6]; };
struct apple80211_awdl_sync_state { uint8_t address[6]; };
struct apple80211_awdl_sync_enabled { bool enabled; };
static unsigned locks;
static void IOLockLock(void *) { assert(!locks++); }
static void IOLockUnlock(void *) { assert(locks-- == 1); }

struct OSObject {
    virtual ~OSObject() = default;
    unsigned references = 1;
    void retain() { ++references; }
    void release() { assert(references > 1); --references; }
};
static uint64_t fakeNow;
static uint64_t clockUS() { return fakeNow; }
static bool IOLockTryLock(void *) {
    if (locks) return false;
    ++locks; return true;
}
using IOService = OSObject;
struct AirportItlwm : IOService {
    uint64_t servicedAt{};
    MtkAwdl::VisitIntent intent{};
    bool sync = false;
    void serviceAwdlSlots(const uint8_t *slots, const MtkAwdl::VisitIntent *plan = nullptr) {
        assert(!locks);
        servicedAt = clockUS();
        sync = slots != nullptr;
        intent = plan ? *plan : MtkAwdl::VisitIntent{};
    }
};
#define OSDynamicCast(t,o) dynamic_cast<t *>(o)
using IOOptionBits = unsigned;
struct IO80211AWDLProtocol : OSObject {
    unsigned terminations = 0;
    bool didTerminate(IOService *, IOOptionBits options, bool *defer) {
        assert(!*defer && options == 7);
        ++terminations;
        return true;
    }
};
struct Loop {
    IOReturn runAction(IOReturn (*fn)(OSObject *,void *,void *,void *,void *),OSObject *owner,void *arg) {
        return fn(owner,arg,nullptr,nullptr,nullptr);
    }
    bool gated = true, irq = false;
    bool inGate() const { return gated; }
    bool onThread() const { return irq; }
};
struct IOTimerEventSource {
    unsigned arms = 0, delay = 0;
    IOReturn result = kIOReturnSuccess;
    IOReturn setTimeoutUS(unsigned us) { delay = us; ++arms; return result; }
};
struct MtkAWDLInterface : IO80211AWDLProtocol {
    bool inactive = false;
    bool isInactive() const { return inactive; }
    IOTimerEventSource timer, *awWindowTimer = &timer;
    void postAwEnd();
    bool masterIndicationHasAirDropPtr = true;
    bool masterIndicationHasAirDrop = false;
    void submitVisitPlan(AirportItlwm *, const uint8_t *, bool, uint64_t);
    bool serviceVisitPlan(AirportItlwm *);
    uint64_t nextPeerVisitUS = 0;
    MtkAwdl::VisitTraffic heldVisit{};
    struct {
        MtkAwdl::VisitTraffic awayAck;
        bool offchan = true, offchan2g = false, peerWcidActive = false;
        bool ch149Allowed = true, ch44Allowed = true, ch6Allowed = true;
        uint8_t radioBw = 80, peerChannel = 0;
        uint8_t peerMac[6]{};
        uint64_t peerLastDataAckUS = 0;
    } lastCompletions{};
    struct { uint8_t bytes[6], heldForChannel; uint64_t queuedUS; } dataFrames[1]{};
    unsigned dataHead = 0, dataQueued = 0;
    struct PeerObs {
        uint32_t frames, channel;
        uint8_t address[6];
        uint64_t lastFrameUS, lastDataRxUS, lastScheduleUS;
        uint32_t drx1s = 0;
        ItlAWDL::PeerSyncInfo sync;
        uint32_t recentDataRx1s(uint64_t) const { return drx1s; }
    } observedPeers[2]{};
    bool infraAllowed = true;
    MtkAwdl::SessionPolicy currentSessionPolicy{};
    MtkAwdl::SessionPlan currentSessionPlan{};
    MtkAwdl::AwayProbeTracker awayProbe{};
    MtkAwdl::MacRadioProfile buildRadioProfile() const {
        MtkAwdl::MacRadioProfile r{};
        r.homeChannel = infraChannel;
        r.homeWidthMhz = lastCompletions.radioBw >= 40 ? lastCompletions.radioBw : 20;
        r.homeAllowed = infraAllowed;
        r.offchanEnabled = lastCompletions.offchan;
        r.allow2GVisits = lastCompletions.offchan2g;
        r.ch149Allowed = lastCompletions.ch149Allowed;
        r.ch44Allowed = lastCompletions.ch44Allowed;
        r.ch6Allowed = lastCompletions.ch6Allowed;
        return r;
    }
    void updateSessionState(const MtkAwdl::MacRadioProfile &, const MtkAwdl::SessionPlan &, uint64_t) {}
    void publishAwayProbeState() {}
    void noteHomePreempt(uint8_t, const uint8_t *, uint64_t, uint8_t, uint64_t) {}
    const uint8_t *queuedUnicastPeer() const { return nullptr; }
    uint8_t timingPeer[6]{};
    bool autoTimingAllowed() const { return true; }
    void bindTimingPeer(const uint8_t *mac, uint64_t) { memcpy(timingPeer, mac, sizeof(timingPeer)); }
    bool windowStopping = false, visiting = false;
    IOService *endProvider = nullptr;
    IOOptionBits endOptions = 0;
    bool didTerminate(IOService *, IOOptionBits, bool *);
    uint32_t syncDisableGeneration = 0, observedDisableGeneration = 0;
    uint64_t lastWindowSampleUS = 0;
    uint64_t openAwEndUS = 0, lastAwPostUS = 0, infraElapsedUS = 0;
    unsigned awEndPosted = 0;
    std::vector<unsigned> ids;
    uint8_t endPayload[40]{};
    uint8_t payload[36] = {};
    void postMessage(unsigned id, const void *bytes, size_t size, bool native) {
        assert(!locks && workLoop->inGate() && !workLoop->onThread() && native);
        assert((id == 41 && size == 36) || (id == 43 && size == 40));
        ids.push_back(id);
        memcpy(id == 41 ? payload : endPayload, bytes, size);
    }
    struct Config {
        apple80211_awdl_sync_state sync = {{2,1,2,3,4,5}};
        struct Election {
            apple80211_awdl_election_params value = {{2,6,7,8,9,10}};
            void read(apple80211_awdl_election_params *p) { assert(locks); *p = value; }
        } electionParams;
        void readSyncState(apple80211_awdl_sync_state *p) { assert(locks); *p = sync; }
        bool enabled = true;
        void readSyncEnabled(apple80211_awdl_sync_enabled *p) { assert(locks); p->enabled = enabled; }
    } configuration;
    Loop loop, *workLoop = &loop;
    void *configurationLock = this;
    bool hardwareMacActive = false, nativeStarted = true;
    uint8_t infraChannel = 0, activeChannel = 149, transitionChannel = 0;
    uint8_t visitSlots[16]{}, urgentChannel = 0;
    uint64_t urgentUntil = 0;
    AirportItlwm controller;
    IOService *getProvider() { return &controller; }
    uint64_t appliedHardwareMac = 2, lastAwStartUS = 0;
    unsigned awStartPosted = 0;
    void setProperty(const char *, unsigned, unsigned) {}
    static void dispatchAwWindow(OSObject *, IOTimerEventSource *);
};
#include "callbacks.inc"

static void visitIntent() {
    MtkAWDLInterface i;
    i.infraChannel = 157;
    i.visitSlots[2] = 149;
    fakeNow = 1200000;
    for (unsigned n = 0; n < 2; ++n) {
        auto &p = i.observedPeers[n];
        p.address[5] = uint8_t(n + 1);
        p.channel = 149; p.frames = 1; p.lastScheduleUS = fakeNow;
        p.sync.awPeriodTU = 16; p.sync.downCounterTU = 64;
        p.sync.channels[n] = 149;
    }
    auto submit = [&]() { return i.serviceVisitPlan(&i.controller); };
    assert(submit() && i.controller.sync && i.controller.intent.discoveryBoost && !i.controller.intent.peer.mask);
    i.masterIndicationHasAirDropPtr = false;
    i.urgentChannel = i.dataFrames[0].heldForChannel = 149;
    i.dataFrames[0].bytes[5] = 2;
    i.dataQueued = 1; i.dataFrames[0].queuedUS = fakeNow;
    i.urgentUntil = fakeNow + MtkAwdl::peerTxHoldUS;
    assert(submit() && !i.controller.intent.discoveryBoost && i.controller.intent.peer.mask == 2);
    assert(i.nextPeerVisitUS == fakeNow + 65536 - MtkAwdl::visitLeadUS);
    i.dataQueued = 0; i.urgentChannel = 0; ++fakeNow;
    assert(submit() && i.controller.intent.peer.mask == 2);
    fakeNow = i.urgentUntil;
    assert(submit() && !i.controller.intent.peer.mask);
    i.lastCompletions.awayAck = {{0,0,0,0,0,2},149,fakeNow};
    assert(submit() && i.controller.intent.peer.mask == 2);
    assert(i.controller.intent.hasOwner && i.controller.intent.ownerMac[5] == 2);
    assert(i.timingPeer[5] == 2);
    // Secondary social ch 44 sparse Low-Power trickle (S44-04: 149x4, 44x1, 6x1) with drx1s=0
    // must NOT lock HomeSession(visits=0) and must set suppressHomeBusyBlock in Discovery.
    {
        MtkAWDLInterface s44;
        s44.infraChannel = 44;
        s44.activeChannel = 44;
        s44.visitSlots[2] = 149;
        fakeNow = 5000000;
        auto &p = s44.observedPeers[0];
        p.address[5] = 0xfa;
        p.channel = 44; p.frames = 10;
        p.lastFrameUS = p.lastScheduleUS = fakeNow;
        p.lastDataRxUS = fakeNow - 100000; // <500ms immediate trickle, drx1s=0
        p.sync.awPeriodTU = 16; p.sync.downCounterTU = 64;
        p.sync.channels[0] = 44; p.sync.opClasses[0] = 128;
        p.sync.channels[2] = p.sync.channels[3] = p.sync.channels[10] = p.sync.channels[11] = 149;
        p.sync.opClasses[2] = p.sync.opClasses[3] = p.sync.opClasses[10] = p.sync.opClasses[11] = 128;
        p.sync.channels[8] = 6; p.sync.opClasses[8] = 81;
        assert(s44.serviceVisitPlan(&s44.controller));
        assert(s44.controller.intent.sessionMode == MtkAwdl::SessionMode::Discovery);
        assert(s44.controller.intent.suppressHomeBusyBlock);
        assert(!s44.controller.intent.hasOwner);
    }
    // Real submitVisitPlan() Probe-Then-Commit integration on non-social 5 GHz ch 157/80:
    // 1. Peer streaming on 157 (drx1s=40) enters Data Mode (149/80x11 + 157/80x4 + 6/20x1):
    //    must immediately enter Probing -> OffChannelSession(149/80, allowHomeData=true, visits=1),
    //    NOT deadlock in HomeSession(157, visits=0).
    // 2. If 149 stays completely silent across >=2 visits & 1.8 s, must fall back cleanly to
    //    HomeFallback -> HomeSession(157/80, visits=0).
    {
        MtkAWDLInterface p157;
        p157.infraChannel = p157.activeChannel = 157;
        p157.infraAllowed = true;
        p157.lastCompletions.radioBw = 80;
        p157.visitSlots[2] = p157.visitSlots[10] = 149;
        fakeNow = 50000000ULL;
        auto &p = p157.observedPeers[0];
        const uint8_t peerMac[6] = {0x7a, 0x18, 0x30, 0xa0, 0xa5, 0xcc};
        memcpy(p.address, peerMac, 6);
        p.channel = 157; p.frames = 120;
        p.lastFrameUS = p.lastScheduleUS = p.lastDataRxUS = fakeNow;
        p.drx1s = 40;
        p.sync.awPeriodTU = 16; p.sync.downCounterTU = 64;
        for (int s : {0, 1, 2, 3, 4, 5, 9, 10, 11, 12, 13}) {
            p.sync.channels[s] = 149; p.sync.opClasses[s] = 128;
        }
        for (int s : {6, 7, 14, 15}) {
            p.sync.channels[s] = 157; p.sync.opClasses[s] = 128;
        }
        p.sync.channels[8] = 6; p.sync.opClasses[8] = 81;

        assert(p157.serviceVisitPlan(&p157.controller));
        assert(p157.awayProbe.status == MtkAwdl::AwayProbeStatus::Probing);
        assert(p157.controller.intent.sessionMode == MtkAwdl::SessionMode::OffChannelSession);
        assert(p157.controller.intent.dataChannel == 149 && p157.controller.intent.dataWidthMhz == 80);
        assert(p157.controller.intent.allowHomeData && p157.controller.intent.peer.channel == 149);
        assert(p157.controller.intent.hasOwner && !memcmp(p157.controller.intent.ownerMac, peerMac, 6));

        // Simulate 2 quiet visits to 149 over 1.85 s while 157 keeps streaming -> HomeFallback -> HomeSession(157).
        p157.visiting = true; p157.activeChannel = 149;
        p157.awayProbe.noteRadioState(true, 149);
        p157.visiting = false; p157.activeChannel = 157;
        p157.awayProbe.noteRadioState(false, 157);
        p157.visiting = true; p157.activeChannel = 149;
        p157.awayProbe.noteRadioState(true, 149);
        p157.visiting = false; p157.activeChannel = 157;
        p157.awayProbe.noteRadioState(false, 157);
        fakeNow += MtkAwdl::awayProbeMinWindowUS + 50000ULL;
        p.lastFrameUS = p.lastScheduleUS = p.lastDataRxUS = fakeNow;
        assert(p157.serviceVisitPlan(&p157.controller));
        assert(p157.awayProbe.status == MtkAwdl::AwayProbeStatus::HomeFallback);
        assert(p157.controller.intent.sessionMode == MtkAwdl::SessionMode::HomeSession);
        assert(p157.controller.intent.dataChannel == 157 && !p157.controller.intent.peer.mask);
        assert(!p157.currentSessionPlan.allowAwayVisits);
    }
    // TLV 35 AirDrop availability or active discovery/data channel sequence (>=4 social slots) also boosts discovery.
    i.masterIndicationHasAirDrop = true;
    assert(submit() && i.controller.intent.discoveryBoost);
    i.masterIndicationHasAirDrop = false;
    assert(submit() && !i.controller.intent.discoveryBoost);
    i.visitSlots[0] = i.visitSlots[1] = i.visitSlots[9] = 149; // 4 total social slots (0,1,2,9)
    assert(submit() && i.controller.intent.discoveryBoost);
    i.visitSlots[0] = i.visitSlots[1] = i.visitSlots[9] = 0;
    assert(submit() && !i.controller.intent.discoveryBoost);
    i.configuration.enabled = false;
    assert(!submit() && !i.controller.sync && !i.nextPeerVisitUS && !i.heldVisit.timeUS);
}

int main() {
    visitIntent();
    MtkAWDLInterface i;
    const uint64_t first = 16383ULL * 65536;
    auto tick = [&](uint64_t t) { fakeNow = t; i.dispatchAwWindow(&i, &i.timer); };
    tick(first); assert(i.ids.empty());
    i.hardwareMacActive = true;
    IOLockLock(&i); tick(first); IOLockUnlock(&i);
    assert(i.timer.delay == 1000 && i.ids.empty());
    tick(first);
    const uint8_t expected[36] = {0xfc,0xff,0,0, 2,0,0,0, 2,1,2,3,4,5, 2,6,7,8,9,10,
        0x3f,0xff,0,0, 1,0,0,0, 149,0,0,0, 0x12,0,0,0};
    assert(i.awStartPosted == 1 && !memcmp(i.payload,expected,36));
    tick(first+45000); assert(i.ids.size() == 1);
    i.activeChannel = 6;
    i.configuration.sync = {}; i.configuration.electionParams.value = {};
    i.infraElapsedUS = 102400;
    tick(first+65536);
    assert(i.ids == (std::vector<unsigned>{41,43,41}));
    uint8_t expectedEnd[40] = {0,0,0,0, 0x40,0,0,0, 0,0,0,0, 1};
    assert(!memcmp(expectedEnd,i.endPayload,40));
    assert(i.payload[0] == 0 && i.payload[1] == 0 && i.payload[28] == 6 && i.payload[32] == 10 &&
           !memcmp(i.payload+8,&i.appliedHardwareMac,6) && !memcmp(i.payload+14,&i.appliedHardwareMac,6));
    i.configuration.enabled = false;
    ++i.syncDisableGeneration;
    tick(first+70000); assert(i.awEndPosted == 2 && !i.openAwEndUS);
    i.configuration.enabled = true;
    tick(first+131072+20000); assert(i.payload[0] == 4);
    tick(first+196608); assert(i.awStartPosted == 3 && i.timer.delay == 9760);
    tick(first+196608+9760); assert(i.awStartPosted == 4 && i.payload[0] == 8);
    // The lead tick queues the next visit without posting an extra window event.
    const auto next = first + 4 * 65536;
    tick(next - 10000);
    assert(i.controller.servicedAt == next - 10000 && i.timer.delay == 10000 && i.awStartPosted == 4);
    i.visiting = true;
    i.activeChannel = 0;
    i.transitionChannel = 149;
    tick(next);
    assert(i.lastAwPostUS == next && i.awStartPosted == 5 && i.payload[28] == 149);
    i.transitionChannel = 157;
    tick(next + 65536);
    assert(i.lastAwPostUS == next + 65536 && i.awStartPosted == 6 && i.payload[28] == 157);
    assert(i.payload[0] == 16 && i.timer.delay == 65536 - 10000);
    i.loop.irq = true;
    IOService provider; bool defer = false;
    assert(i.didTerminate(&provider,7,&defer) && defer && i.openAwEndUS && !i.terminations);
    i.loop.irq = false; tick(next + 65537);
    assert(!i.openAwEndUS && i.ids.back()==43 && i.terminations==1 && i.awStartPosted==i.awEndPosted);
    assert(i.references == 1 && provider.references == 1);
}
