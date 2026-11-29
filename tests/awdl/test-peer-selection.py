from pathlib import Path
import subprocess

base = Path(__file__).resolve().parents[2]
code = f"""
#include "{base}/include/HAL/Awdl/AWDLPeerSchedule.hpp"
#include <cassert>

static ItlAWDL::PeerSyncInfo makeSync(uint16_t awCounter, uint8_t chSlot, unsigned count) {{
    ItlAWDL::PeerSyncInfo s{{}};
    s.awCounter = awCounter;
    s.downCounterTU = 8;
    s.awPeriodTU = 16;
    s.presenceMode = 4;
    for (unsigned i = 0; i < count && i < ItlAWDL::kPeerSeqEntries; ++i)
        s.channels[i] = chSlot;
    return s;
}}

int main() {{
    using namespace ItlAWDL;
    PeerSchedule current{{}};
    const auto peerOnCh6 = makeSync(100, 6, 4);
    const auto peerOffCh6 = makeSync(100, 44, 16);
    const uint64_t t0 = 10000000ULL;

    // 1. No active channel / no schedule / off-channel candidate must never switch.
    assert(!shouldSwitchAutoTimingPeer(current, peerOnCh6, 0, t0, true));
    assert(!shouldSwitchAutoTimingPeer(current, peerOnCh6, 6, t0, false));
    assert(!shouldSwitchAutoTimingPeer(current, peerOffCh6, 6, t0, true));

    // 2. Current schedule invalid -> switch to candidate with ch6 slots.
    assert(shouldSwitchAutoTimingPeer(current, peerOnCh6, 6, t0, true));

    // 3. Current schedule fresh and has ch6 slots -> stay pinned (no flip-flop).
    current.note(peerOnCh6, t0, 6);
    assert(!shouldSwitchAutoTimingPeer(current, peerOnCh6, 6, t0 + 500000ULL, true));

    // 4. Current schedule stale (> kPeerScheduleStaleUS) -> switch to active ch6 candidate.
    assert(shouldSwitchAutoTimingPeer(
        current, peerOnCh6, 6, t0 + kPeerScheduleStaleUS + 1, true));

    // 5. Current schedule has zero slots on channel 6 -> switch to active ch6 candidate.
    PeerSchedule offChanCurrent{{}};
    offChanCurrent.note(peerOffCh6, t0, 6);
    assert(offChanCurrent.fresh(t0 + 10000ULL));
    assert(offChanCurrent.presentEntries() == 0);
    assert(shouldSwitchAutoTimingPeer(offChanCurrent, peerOnCh6, 6, t0 + 10000ULL, true));

    // 6. Channel changed -> switch even if still within stale window.
    assert(shouldSwitchAutoTimingPeer(current, makeSync(100, 44, 4), 44, t0 + 10000ULL, true));
    return 0;
}}
"""

src = Path("/tmp/test-peer-selection.cpp")
exe = Path("/tmp/test-peer-selection")
src.write_text(code)
try:
    subprocess.run(
        ["clang++", "-std=c++17", "-Wall", "-Wextra", "-fsanitize=address,undefined", str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)
finally:
    src.unlink(missing_ok=True)
    exe.unlink(missing_ok=True)
