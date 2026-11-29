#!/usr/bin/env python3
"""Verify unified MT7921/MT7922 BAM USB ID remap rules and AirportMtkBtFw Info.plist coverage."""
from pathlib import Path
import plistlib
import subprocess

ROOT = Path(__file__).resolve().parents[2]
HDR = ROOT / "bluetooth/AirportMtkBtPatcher/MtkBtIds.hpp"
PLIST = ROOT / "bluetooth/AirportMtkBtFw/Info.plist"

# 1. Verify every non-BAM MT7921/MT7922 ID has an explicit or vendor match in AirportMtkBtFw/Info.plist,
#    and verify all native BAM IDs vs non-BAM IDs in C++ under ASan/UBSan.
with open(PLIST, "rb") as f:
    pl = plistlib.load(f)

explicit_pairs = set()
for entry in pl["IOKitPersonalities"].values():
    vid = entry.get("idVendor")
    pid = entry.get("idProduct")
    if vid is not None and pid is not None:
        explicit_pairs.add((int(vid), int(pid)))

cpp = ROOT / "build/tests/bluetooth/patcher_ids.cpp"
exe = ROOT / "build/tests/bluetooth/patcher_ids"
cpp.parent.mkdir(parents=True, exist_ok=True)
pairs_literal = ", ".join(f"{{0x{v:04X}u, 0x{p:04X}u}}" for v, p in sorted(explicit_pairs))

code = f"""
#include "{HDR}"
#include <cassert>
#include <cstdio>

struct Pair {{ uint16_t v, p; }};
static constexpr Pair kPlistPairs[] = {{ {pairs_literal} }};

static bool inPlist(uint16_t v, uint16_t p) {{
    for (const auto &e : kPlistPairs)
        if (e.v == v && e.p == p) return true;
    return false;
}}

int main() {{
    using namespace MtkBtIds;

    // All non-BAM IDs must be explicitly covered in AirportMtkBtFw/Info.plist.
    for (const auto &e : kNonBamMt7922Ids)
        assert(inPlist(e.vid, e.pid));
    for (const auto &e : kNonBamMt7921Ids)
        assert(inPlist(e.vid, e.pid));

    // Native Apple BAM SRS_7922 entries (including 0x0489:0xE0E0/E0F2 MT7921 and 0x13D3:0x3568)
    // must NOT be remapped.
    const MtkUsbId kNativeBam[] = {{
        {{0x0489, 0xE0D8}}, {{0x0489, 0xE0E0}}, {{0x0489, 0xE0F1}},
        {{0x0489, 0xE0F2}}, {{0x0489, 0xE0F6}}, {{0x0E8D, 0x7922}},
        {{0x13D3, 0x3568}},
    }};
    for (const auto &e : kNativeBam) {{
        assert(!shouldRemapBamUsbId(e.vid, e.pid, false));
        assert(!shouldRemapBamUsbId(e.vid, e.pid, true));
    }}

    // Real-world hardware checks: FX506HF MT7921 (0x13D3:0x3563), Issue #32 MT7921 (0x0E8D:0x7961),
    // and AzureWave MT7922 (0x13D3:0x3585).
    assert(shouldRemapBamUsbId(0x13D3, 0x3585, false));
    assert(shouldRemapBamUsbId(0x13D3, 0x3563, true));
    assert(!shouldRemapBamUsbId(0x13D3, 0x3563, false));
    assert(shouldRemapBamUsbId(0x0E8D, 0x7961, true));
    assert(!shouldRemapBamUsbId(0x0E8D, 0x7961, false));
    assert(!shouldRemapBamUsbId(0x0A5C, 0x21E8, true));

    printf("PASS: MT7921/MT7922 BT ID tables and Info.plist alignment verified\\n");
    return 0;
}}
"""
cpp.write_text(code)
subprocess.run(
    ["clang++", "-std=c++17", "-Wall", "-Wextra", "-fsanitize=address,undefined", str(cpp), "-o", str(exe)],
    check=True,
)
subprocess.run([str(exe)], check=True)
