#include <arpa/inet.h>
#include <cassert>
#include <cstring>
#include <vector>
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
    bool windowStopping = false;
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
    uint8_t infraChannel = 0, activeChannel = 149;
    uint64_t appliedHardwareMac = 2, lastAwStartUS = 0;
    unsigned awStartPosted = 0;
    void setProperty(const char *, unsigned, unsigned) {}
    static void dispatchAwWindow(OSObject *, IOTimerEventSource *);
};
#include "callbacks.inc"

int main() {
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
    i.loop.irq = true;
    IOService provider; bool defer = false;
    assert(i.didTerminate(&provider,7,&defer) && defer && i.openAwEndUS && !i.terminations);
    i.loop.irq = false; tick(first+220000);
    assert(!i.openAwEndUS && i.ids.back()==43 && i.terminations==1 && i.awStartPosted==i.awEndPosted);
    assert(i.references == 1 && provider.references == 1);
}
