"""A comeback must not suppress association failure if its timer cannot run."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2] / "mtk80211/openbsd"
header = (root / "sys/CTimeout.hpp").read_text()
source = (root / "net80211/CTimeout.cpp").read_text()
mock = r"""
#include <cassert>
#include <cstdlib>
#include <new>
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnError, kIOReturnNoMemory };
static int fail, timers, calls;
struct OSObject {
    static void *operator new(size_t n) noexcept { return fail == 1 ? nullptr : calloc(1, n); }
    static void operator delete(void *p) { free(p); }
    virtual ~OSObject() = default;
    void release() { delete this; }
};
#define OSDeclareDefaultStructors(name)
#define OSDynamicCast(type, p) dynamic_cast<type *>(p)
#define IOLog(...)
struct IOTimerEventSource : OSObject {
    bool attached = false, enabled = false, armed = false;
    IOTimerEventSource() { ++timers; }
    ~IOTimerEventSource() { assert(!attached); --timers; }
    static IOTimerEventSource *timerEventSource(OSObject *, void (*)(OSObject *, IOTimerEventSource *)) {
        return fail == 2 ? nullptr : new IOTimerEventSource;
    }
    void enable() { enabled = true; }
    int setTimeoutMS(int ms) {
        assert(ms > 0 && enabled && attached);
        if (fail == 4) return kIOReturnError;
        armed = true;
        return kIOReturnSuccess;
    }
    void cancelTimeout() { armed = false; }
};
struct IOWorkLoop {
    int addEventSource(IOTimerEventSource *t) {
        if (fail == 3) return kIOReturnNoMemory;
        t->attached = true;
        return kIOReturnSuccess;
    }
    void removeEventSource(IOTimerEventSource *t) { assert(t->attached); t->attached = false; }
};
"""
cases = r"""
static void fire(void *arg) { ++*static_cast<int *>(arg); }
int main() {
    IOWorkLoop loop;
    for (int path = 1; path <= 4; ++path) {
        CTimeout *timer = nullptr;
        auto init = [&] { return CTimeout::timeout_set(nullptr, &timer, (void *)fire, &calls, nullptr); };
        int ms = 1026;
        auto arm = [&] { return CTimeout::timeout_add_msec(nullptr, &timer, &loop, &ms, nullptr); };
        fail = path;
        calls = 0;
        assert((init() == kIOReturnSuccess) == (path != 1));
        assert(arm() != kIOReturnSuccess && !calls);
        assert(!timer || !timer->isPending);
        assert(timers == (path == 4));
        fail = 0;
        if (!timer) assert(init() == kIOReturnSuccess);
        assert(arm() == kIOReturnSuccess && timer->isPending && timers == 1);
        CTimeout::timeout_del(nullptr, &timer, &loop, nullptr, nullptr);
        assert(!timer->isPending && !timer->tm->armed && !calls);
        assert(arm() == kIOReturnSuccess);
        CTimeout::timeoutOccurred(timer, timer->tm);
        assert(!timer->isPending && calls == 1);
        CTimeout::timeout_free(nullptr, &timer, &loop, nullptr, nullptr);
        assert(!timer && !timers);
    }
}
"""
actual = (header[header.index("class CTimeout :"):header.index("#endif /* CTimeout_h */")]
          + source[source.index("void CTimeout::timeoutOccurred("):])
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / "timer"
    subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", "-x", "c++", "-", "-o", str(exe)],
                   input=mock + actual + cases, text=True, check=True)
    subprocess.run([exe], check=True)
