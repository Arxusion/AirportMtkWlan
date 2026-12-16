#!/usr/bin/env python3
"""Verify Issue #46 fixes: EFIManager conflict disabling and AirportMtkBtPatcher short-jump guard."""
from pathlib import Path
import plistlib
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
EFI_SWIFT = ROOT / "installer/Sources/EFIManager.swift"
PATCHER_CPP = ROOT / "bluetooth/AirportMtkBtPatcher/AirportMtkBtPatcher.cpp"

# 1. Verify AirportMtkBtPatcher.cpp guards against 0xE9 short-jump collisions and uses routeMultipleLong.
patcher_src = PATCHER_CPP.read_text()
assert "prologue[0] == 0xE9" in patcher_src, "Missing short-jump 0xE9 guard in AirportMtkBtPatcher.cpp"
assert "patcher.routeMultipleLong(" in patcher_src, "Expected routeMultipleLong in AirportMtkBtPatcher.cpp"
assert "patcher.routeMultiple(" not in patcher_src, "Unexpected short-jump routeMultiple call remaining"

# 2. Compile EFIManager.swift with a small Swift harness and run against a synthetic #46-style EFI.
driver_swift = """
import Foundation

@main
struct TestDriver {
    static func main() {
        let args = CommandLine.arguments
        guard args.count >= 2 else { exit(2) }
        let ocPath = args[1]
        let dst = EFIDestination(
            id: ocPath,
            displayName: "TestEFI",
            ocPath: ocPath,
            isMounted: true,
            diskIdentifier: nil,
            isValidOC: true
        )
        var logs: [String] = []
        let ok = EFIManager.shared.install(
            flavor: .tahoe,
            destination: dst,
            installBluetooth: true,
            autoConfig: true,
            backupPlist: true
        ) { line in
            logs.append(line)
        }
        if !ok {
            fputs("Install failed:\\n" + logs.joined(separator: "\\n") + "\\n", stderr)
            exit(1)
        }
        print(logs.joined(separator: "\\n"))
    }
}
"""

with tempfile.TemporaryDirectory(prefix="amtk-efi-test-") as tmpdir:
    tmp = Path(tmpdir)
    work = tmp / "work"
    # Stage fake kext bundles expected relative to cwd (`build/Release/...`)
    for rel in [
        "build/Release/tahoe/AirportMtkWlan.kext/Contents/MacOS",
        "build/Release/AirportMtkBtFw.kext/Contents/MacOS",
        "build/Release/AirportMtkBtPatcher.kext/Contents/MacOS",
    ]:
        (work / rel).mkdir(parents=True, exist_ok=True)
        ((work / rel) / "dummy").write_text("ok")

    oc = tmp / "EFI/OC"
    (oc / "Kexts").mkdir(parents=True, exist_ok=True)
    for k in ["Lilu.kext", "MtkWirelessBT.kext", "BlueToolFixup.kext", "SimpleMtkWlan.kext"]:
        (oc / "Kexts" / k).mkdir()

    initial_plist = {
        "Kernel": {
            "Add": [
                {"BundlePath": "Lilu.kext", "Enabled": True, "ExecutablePath": "Contents/MacOS/Lilu", "PlistPath": "Contents/Info.plist"},
                {"BundlePath": "BlueToolFixup.kext", "Enabled": True, "ExecutablePath": "Contents/MacOS/BlueToolFixup", "PlistPath": "Contents/Info.plist"},
                {"BundlePath": "MtkWirelessBT.kext", "Enabled": True, "ExecutablePath": "Contents/MacOS/MtkWirelessBT", "PlistPath": "Contents/Info.plist"},
                {"BundlePath": "Vendor/MtkWireless.kext", "Enabled": True, "ExecutablePath": "Contents/MacOS/MtkWireless", "PlistPath": "Contents/Info.plist"},
                {"BundlePath": "SimpleMtkWlan.kext", "Enabled": True, "ExecutablePath": "Contents/MacOS/SimpleMtkWlan", "PlistPath": "Contents/Info.plist"},
                {"BundlePath": "SimpleMtkBtPatcher.kext", "Enabled": True, "ExecutablePath": "Contents/MacOS/SimpleMtkBtPatcher", "PlistPath": "Contents/Info.plist"},
            ],
            "Quirks": {"DisableIoMapper": False},
        },
        "NVRAM": {
            "Add": {
                "7C436110-AB2A-4BBB-A880-FE41995C9F82": {
                    "boot-args": "-v keepsyms=1 -ibtcompatbeta"
                }
            }
        },
    }
    plist_path = oc / "config.plist"
    with open(plist_path, "wb") as f:
        plistlib.dump(initial_plist, f)

    driver_path = tmp / "driver.swift"
    driver_path.write_text(driver_swift)
    bin_path = tmp / "efi_test"

    subprocess.run(
        ["swiftc", "-O", "-target", "x86_64-apple-macos14.0", str(EFI_SWIFT), str(driver_path), "-o", str(bin_path)],
        check=True,
    )
    subprocess.run([str(bin_path), str(oc)], cwd=str(work), check=True)

    with open(plist_path, "rb") as f:
        out_plist = plistlib.load(f)

    entries = {e["BundlePath"]: e for e in out_plist["Kernel"]["Add"]}
    assert entries["Lilu.kext"]["Enabled"] is True
    for disabled in [
        "BlueToolFixup.kext",
        "MtkWirelessBT.kext",
        "Vendor/MtkWireless.kext",
        "SimpleMtkWlan.kext",
    ]:
        assert entries[disabled]["Enabled"] is False, f"{disabled} should have been disabled"
    assert "SimpleMtkBtPatcher.kext" not in entries, "SimpleMtkBtPatcher.kext should be replaced/removed"
    assert not (oc / "Kexts" / "SimpleMtkWlan.kext").exists(), "Incompatible SimpleMtkWlan.kext should be removed from Kexts/"

    for enabled in ["AirportMtkWlan.kext", "AirportMtkBtPatcher.kext", "AirportMtkBtFw.kext"]:
        assert entries[enabled]["Enabled"] is True, f"{enabled} should be enabled"
        assert (oc / "Kexts" / enabled).is_dir(), f"{enabled} missing in Kexts/"

    order = [e["BundlePath"] for e in out_plist["Kernel"]["Add"]]
    assert order.index("Lilu.kext") < order.index("AirportMtkBtPatcher.kext"), "Lilu must precede AirportMtkBtPatcher"
    assert out_plist["Kernel"]["Quirks"]["DisableIoMapper"] is True
    boot_args = out_plist["NVRAM"]["Add"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"]["boot-args"]
    assert "bt_pcie_srs=1" in boot_args and "bt-transport-override=0" in boot_args
    assert "-ibtcompatbeta" not in boot_args
    bt_add = out_plist["NVRAM"]["Add"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"]
    assert bt_add["bluetoothInternalControllerInfo"] == b"\x00" * 14
    assert bt_add["bluetoothExternalDongleFailed"] == b"\x00"
    bt_del = out_plist["NVRAM"]["Delete"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"]
    assert "bluetoothInternalControllerInfo" in bt_del
    assert "bluetoothExternalDongleFailed" in bt_del
    assert any(oc.glob("config.plist.backup-*")), "Expected config.plist backup"

print("PASS: EFIManager disables MtkWirelessBT/conflicting kexts & AirportMtkBtPatcher guards 0xE9 short jumps")
