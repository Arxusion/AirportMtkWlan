#!/usr/bin/env python3
"""Verify Tahoe bluetoothd S3 wake transport/external-dongle patches in AirportMtkBtPatcher."""
from pathlib import Path
import platform
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "bluetooth/AirportMtkBtPatcher/AirportMtkBtPatcher.cpp"


def extract_byte_array(text: str, name: str) -> bytes:
    m = re.search(rf"static\s+constexpr\s+uint8_t\s+{re.escape(name)}\s*\[\s*\]\s*=\s*\{{([^}}]+)\}}", text, re.S)
    assert m, f"Could not find byte array {name} in {SRC}"
    vals = [int(tok, 0) for tok in re.findall(r"0x[0-9a-fA-F]+|\d+", m.group(1))]
    assert vals, f"Empty byte array {name}"
    return bytes(vals)


def find_all_with_mask(buf: bytes, find: bytes, find_mask: bytes) -> list[int]:
    n = len(find)
    assert len(find_mask) == n
    # Find longest contiguous exact-match prefix for fast C-level scanning.
    prefix_len = 0
    while prefix_len < n and find_mask[prefix_len] == 0xFF:
        prefix_len += 1
    prefix = find[:prefix_len]
    hits = []
    limit = len(buf) - n + 1
    pos = 0
    while pos < limit:
        if prefix_len > 0:
            i = buf.find(prefix, pos, limit + prefix_len - 1)
            if i < 0 or i >= limit:
                break
        else:
            i = pos
        ok = True
        for j in range(prefix_len, n):
            if (buf[i + j] & find_mask[j]) != (find[j] & find_mask[j]):
                ok = False
                break
        if ok:
            hits.append(i)
        pos = i + 1
    return hits


def apply_with_mask(page: bytearray, find: bytes, find_mask: bytes, repl: bytes, repl_mask: bytes) -> bool:
    hits = find_all_with_mask(page, find, find_mask)
    if not hits:
        return False
    for off in hits:
        for j in range(len(find)):
            page[off + j] = (page[off + j] & (~repl_mask[j] & 0xFF)) | (repl[j] & repl_mask[j])
    return True


def main() -> None:
    text = SRC.read_text()

    dongle_find = extract_byte_array(text, "kUsbDongleTailFind")
    dongle_fmask = extract_byte_array(text, "kUsbDongleTailFindMask")
    dongle_repl = extract_byte_array(text, "kUsbDongleTailRepl")
    dongle_rmask = extract_byte_array(text, "kUsbDongleTailReplMask")
    assert len(dongle_find) == len(dongle_fmask) == len(dongle_repl) == len(dongle_rmask) == 18

    tr_find = extract_byte_array(text, "kFindTransportFind")
    tr_fmask = extract_byte_array(text, "kFindTransportFindMask")
    tr_repl = extract_byte_array(text, "kFindTransportRepl")
    tr_rmask = extract_byte_array(text, "kFindTransportReplMask")
    assert len(tr_find) == len(tr_fmask) == len(tr_repl) == len(tr_rmask) == 48

    act_find = extract_byte_array(text, "kActiveDeviceDestroyFind")
    act_fmask = extract_byte_array(text, "kActiveDeviceDestroyFindMask")
    act_repl = extract_byte_array(text, "kActiveDeviceDestroyRepl")
    act_rmask = extract_byte_array(text, "kActiveDeviceDestroyReplMask")
    assert len(act_find) == len(act_fmask) == len(act_repl) == len(act_rmask) == 38

    # 1. Synthetic page test for Patch 3b (Found_USB_Dongle tail).
    disp = bytes([0xA7, 0x10, 0xA3, 0x00])
    orig_dongle = (
        bytes([0x4C, 0x8B, 0x75, 0xB0, 0x44, 0x89, 0xF0, 0x34, 0x01, 0x88, 0x05])
        + disp
        + bytes([0x48, 0x8D, 0x1D])
    )
    page = bytearray(b"\x90" * 4096)
    page[0xE1A : 0xE1A + len(orig_dongle)] = orig_dongle
    assert apply_with_mask(page, dongle_find, dongle_fmask, dongle_repl, dongle_rmask)
    expected_dongle = (
        bytes([0x41, 0xBE, 0x01, 0x00, 0x00, 0x00, 0x31, 0xC0, 0x90, 0x88, 0x05])
        + disp
        + bytes([0x48, 0x8D, 0x1D])
    )
    assert bytes(page[0xE1A : 0xE1A + len(expected_dongle)]) == expected_dongle
    # Re-applying to an already-patched page must be a no-op.
    assert not apply_with_mask(page, dongle_find, dongle_fmask, dongle_repl, dongle_rmask)

    # 2. Synthetic page test for Patch 3c (FindTransportType USB SRS default).
    orig_tr = bytes([
        0xC7, 0x45, 0xB0, 0x00, 0x00, 0x00, 0x00,
        0xE8, 0xB6, 0xED, 0xF8, 0xFF,
        0x34, 0x01, 0x41, 0x20, 0xC6, 0x41, 0x80, 0xFE, 0x01,
        0x4C, 0x8B, 0xA5, 0xA0, 0xFE, 0xFF, 0xFF,
        0x75, 0x54, 0x84, 0xDB, 0x74, 0x50,
        0x48, 0x8D, 0x05, 0xAD, 0x8F, 0x94, 0x00,
        0x48, 0x8D, 0x7D, 0xB0, 0xFF, 0x50, 0x50,
    ])
    page2 = bytearray(b"\xCC" * 4096)
    page2[0xC3A : 0xC3A + len(orig_tr)] = orig_tr
    assert apply_with_mask(page2, tr_find, tr_fmask, tr_repl, tr_rmask)
    expected_tr = bytearray(orig_tr)
    expected_tr[3] = 0x0B
    expected_tr[28:30] = b"\x90\x90"
    expected_tr[32:34] = b"\x90\x90"
    assert bytes(page2[0xC3A : 0xC3A + len(expected_tr)]) == bytes(expected_tr)
    assert not apply_with_mask(page2, tr_find, tr_fmask, tr_repl, tr_rmask)

    # 2b. Synthetic page test for Patch 3d (BTDeviceDestroy active-device teardown restart).
    orig_act = bytes([
        0x48, 0x3B, 0x1D, 0x15, 0x48, 0xA3, 0x00,
        0x75, 0x19,
        0x48, 0x8D, 0x3D, 0x0F, 0xE0, 0x81, 0x00,
        0x31, 0xC0,
        0xE8, 0xA0, 0x0B, 0x16, 0x00,
        0x48, 0xC7, 0x05, 0xFA, 0x47, 0xA3, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x89, 0xDF,
        0xE8,
    ])
    page3 = bytearray(b"\x90" * 4096)
    page3[0xE9C : 0xE9C + len(orig_act)] = orig_act
    assert apply_with_mask(page3, act_find, act_fmask, act_repl, act_rmask)
    expected_act = bytearray(orig_act)
    expected_act[23:34] = bytes([0x31, 0xFF, 0xFF, 0xC7, 0xB8, 0x01, 0x00, 0x00, 0x02, 0x0F, 0x05])
    assert bytes(page3[0xE9C : 0xE9C + len(expected_act)]) == bytes(expected_act)
    assert not apply_with_mask(page3, act_find, act_fmask, act_repl, act_rmask)

    # 3. Verify Tahoe gating and interface remap consistency exist in production source.
    assert "getKernelVersion() >= KernelVersion::Tahoe && !gSkipMt7921Srs" in text
    assert "ifVidObj" in text and "ifPidObj" in text

    # 4. On macOS Tahoe x86_64 host, verify all three patches match uniquely inside single 4KB pages
    #    of the live /usr/sbin/bluetoothd binary. Note: when AirportMtkBtPatcher is currently loaded,
    #    pages still resident in XNU's UBC cache from bluetoothd execution may already carry the
    #    patched bytes, so accept either 1 unpatched hit or 1 already-patched hit per site.
    bt_bin = Path("/usr/sbin/bluetoothd")
    live_checked = False
    if sys.platform == "darwin" and platform.machine() == "x86_64" and bt_bin.exists():
        darwin_major = int(platform.release().split(".")[0])
        if darwin_major >= 25:
            blob = bt_bin.read_bytes()

            def check_live_patch(name: str, find: bytes, fmask: bytes, repl: bytes, rmask: bytes):
                patched_find = bytes(
                    (find[i] & (~rmask[i] & 0xFF)) | (repl[i] & rmask[i])
                    for i in range(len(find))
                )
                patched_mask = bytes(fmask[i] | rmask[i] for i in range(len(find)))
                orig_hits = find_all_with_mask(blob, find, fmask)
                patched_hits = find_all_with_mask(blob, patched_find, patched_mask)
                assert len(orig_hits) + len(patched_hits) == 1, (
                    f"Expected 1 unique match (orig or already-patched) for {name}, "
                    f"got orig={len(orig_hits)} patched={len(patched_hits)}"
                )
                off = orig_hits[0] if orig_hits else patched_hits[0]
                assert (off & 0xFFF) + len(find) <= 4096, f"{name} crosses 4KB page boundary"
                if orig_hits:
                    page_start = off & ~0xFFF
                    rel = off & 0xFFF
                    page_copy = bytearray(blob[page_start : page_start + 4096])
                    orig_slice = bytes(page_copy[rel : rel + len(find)])
                    assert apply_with_mask(page_copy, find, fmask, repl, rmask)
                    after_slice = bytes(page_copy[rel : rel + len(find)])
                    for i in range(len(find)):
                        if rmask[i] == 0:
                            assert after_slice[i] == orig_slice[i], f"{name} clobbered unmasked byte {i}"
                        else:
                            assert (after_slice[i] & rmask[i]) == (repl[i] & rmask[i])
                    assert not apply_with_mask(page_copy, find, fmask, repl, rmask)
                return bool(patched_hits)

            check_live_patch("Found_USB_Dongle", dongle_find, dongle_fmask, dongle_repl, dongle_rmask)
            check_live_patch("FindTransportType", tr_find, tr_fmask, tr_repl, tr_rmask)
            check_live_patch("BTDeviceDestroy", act_find, act_fmask, act_repl, act_rmask)
            live_checked = True

    print(f"PASS: bluetoothd S3 wake patches verified (live_tahoe_binary={live_checked})")


if __name__ == "__main__":
    main()
