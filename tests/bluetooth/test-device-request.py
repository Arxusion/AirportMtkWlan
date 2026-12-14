#!/usr/bin/env python3
"""Verify AirportMtkBtPatcher::newHostDeviceRequest descriptor lifetime, targeting, and locking (#56)."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
SRC = (ROOT / "bluetooth/AirportMtkBtPatcher/AirportMtkBtPatcher.cpp").read_text()
IDS = (ROOT / "bluetooth/AirportMtkBtPatcher/MtkBtIds.hpp").read_text()


def extract_function(text: str, signature: str) -> str:
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main() -> None:
    # 1. Verify MtkBtIds exposes native + non-BAM lookup helper for target filtering.
    assert "bool isKnownMtkBtUsbId(" in IDS
    assert "isNativeBamUsbId(" in IDS

    # 2. Verify no shared unlocked global writeHCIDescriptor remains and state lock exists.
    assert "writeHCIDescriptor" not in SRC, "Shared unlocked writeHCIDescriptor must not exist"
    assert "gHciStateLock" in SRC
    assert "IOLockAlloc()" in SRC
    assert "IOLockFree(gHciStateLock)" in SRC

    # 3. Verify newHostDeviceRequest completes the incoming descriptor BEFORE invoking oldHostDeviceRequest,
    #    gates on isTargetMtkBtHostDevice(that) + bRequest == 0, and never holds gHciStateLock across USB I/O.
    fn = extract_function(SRC, "IOReturn CAirportMtkBtPatcher::newHostDeviceRequest(")
    assert "isTargetMtkBtHostDevice(that)" in fn
    assert "request.bRequest == 0" in fn
    assert "didPrepare" not in fn, "Must not hold incoming descriptor prepare() across async oldHostDeviceRequest"

    # Ensure descriptor->complete happens inside the readBytes block before oldHostDeviceRequest call at return.
    tail_call = fn.rindex("FunctionCast(newHostDeviceRequest, callbackMtkBtPatcher->oldHostDeviceRequest)")
    comp_idx = fn.index("descriptor->complete(kIODirectionOut)")
    assert comp_idx < tail_call, "descriptor->complete must occur before calling oldHostDeviceRequest"

    # Check lock release happens before oldHostDeviceRequest calls for 0x2005 / 0x2035.
    unlock_idx = fn.index("IOLockUnlock(gHciStateLock)")
    first_send_idx = fn.index("randDesc->prepare(kIODirectionOut)")
    assert unlock_idx < first_send_idx, "gHciStateLock must be released before sending 0x2005"

    print("PASS: AirportMtkBtPatcher newHostDeviceRequest lifetime, isolation, and locking invariants")


if __name__ == "__main__":
    main()
