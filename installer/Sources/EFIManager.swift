//
//  EFIManager.swift
//  AirportMtkWlan Installer
//
//  Copyright © 2026 Aswini Soni (Arxusion). All rights reserved.
//

import Foundation

public enum DriverFlavor: String, CaseIterable, Identifiable {
    case tahoe = "macOS 26 Tahoe (Native AirPort)"
    case sequoia = "macOS 15 Sequoia (Native AirPort)"
    case ethernet = "SimpleMtkWlan (Virtual Ethernet)"
    
    public var id: String { rawValue }
    
    public var kextName: String {
        switch self {
        case .tahoe, .sequoia:
            return "AirportMtkWlan.kext"
        case .ethernet:
            return "SimpleMtkWlan.kext"
        }
    }
    
    public var minKernel: String {
        switch self {
        case .tahoe: return "25.0.0"
        case .sequoia: return "24.2.0"
        case .ethernet: return ""
        }
    }
    
    public var maxKernel: String {
        switch self {
        case .tahoe: return "25.99.99"
        case .sequoia: return "24.99.99"
        case .ethernet: return ""
        }
    }
    
    public var resourceSubpath: String {
        switch self {
        case .tahoe: return "kexts/tahoe/AirportMtkWlan.kext"
        case .sequoia: return "kexts/sequoia/AirportMtkWlan.kext"
        case .ethernet: return "kexts/SimpleMtkWlan.kext"
        }
    }
}

public struct EFIDestination: Identifiable, Hashable {
    public let id: String
    public let displayName: String
    public let ocPath: String
    public let isMounted: Bool
    public let diskIdentifier: String?
    public let isValidOC: Bool
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: EFIDestination, rhs: EFIDestination) -> Bool {
        lhs.id == rhs.id
    }
}

public struct DriverStatus {
    public let isLoaded: Bool
    public let loadedVersion: String?
    public let kextIdentifier: String?
    public let btPatcherLoaded: Bool
    public let btPatcherVersion: String?
    public let btFwLoaded: Bool
    public let btFwVersion: String?
    public let awdlActive: Bool
}

public struct DiagnosticGrabResult {
    public let success: Bool
    public let archiveURL: URL?
    public let summaryText: String
    public let message: String
}

public class EFIManager {
    public static let shared = EFIManager()
    
    private init() {}
    
    // MARK: - Scan for OpenCore & EFI Partitions
    
    public func scanDestinations() -> [EFIDestination] {
        var destinations: [EFIDestination] = []
        let fm = FileManager.default
        
        // 1. Scan mounted volumes in /Volumes
        let volumesURL = URL(fileURLWithPath: "/Volumes")
        if let urls = try? fm.contentsOfDirectory(at: volumesURL, includingPropertiesForKeys: nil) {
            for vol in urls {
                let candidates = [
                    vol.appendingPathComponent("EFI/OC"),
                    vol.appendingPathComponent("OC"),
                    vol
                ]
                for cand in candidates {
                    let plist = cand.appendingPathComponent("config.plist")
                    let kexts = cand.appendingPathComponent("Kexts")
                    if fm.fileExists(atPath: plist.path) && fm.fileExists(atPath: kexts.path) {
                        let name = "\(vol.lastPathComponent) (\(cand.path.replacingOccurrences(of: vol.path, with: "")))"
                        destinations.append(EFIDestination(
                            id: cand.path,
                            displayName: name.replacingOccurrences(of: " ()", with: ""),
                            ocPath: cand.path,
                            isMounted: true,
                            diskIdentifier: nil,
                            isValidOC: true
                        ))
                        break
                    }
                }
            }
        }
        
        // 2. Scan physical EFI partitions using diskutil
        let rawDisks = getEFIPartitionsFromDiskutil()
        for disk in rawDisks {
            if let mount = disk.mountPoint, !mount.isEmpty {
                // If it was already added from /Volumes scan, skip duplicate
                let candOC = URL(fileURLWithPath: mount).appendingPathComponent("EFI/OC")
                if !destinations.contains(where: { $0.ocPath == candOC.path || $0.id == mount }) {
                    let plist = candOC.appendingPathComponent("config.plist")
                    let valid = fm.fileExists(atPath: plist.path)
                    destinations.append(EFIDestination(
                        id: mount,
                        displayName: "\(disk.name) [\(disk.id)] - \(disk.size)",
                        ocPath: valid ? candOC.path : mount,
                        isMounted: true,
                        diskIdentifier: disk.id,
                        isValidOC: valid
                    ))
                }
            } else {
                // Unmounted EFI partition
                destinations.append(EFIDestination(
                    id: disk.id,
                    displayName: "\(disk.name) [\(disk.id)] - \(disk.size) (Unmounted)",
                    ocPath: "",
                    isMounted: false,
                    diskIdentifier: disk.id,
                    isValidOC: false
                ))
            }
        }
        
        return destinations
    }
    
    public func resolveCustomPath(_ folderPath: String) -> EFIDestination? {
        let fm = FileManager.default
        let url = URL(fileURLWithPath: folderPath)
        let candidates = [
            url.appendingPathComponent("EFI/OC"),
            url.appendingPathComponent("OC"),
            url
        ]
        for cand in candidates {
            let plist = cand.appendingPathComponent("config.plist")
            let kexts = cand.appendingPathComponent("Kexts")
            if fm.fileExists(atPath: plist.path) && fm.fileExists(atPath: kexts.path) {
                return EFIDestination(
                    id: cand.path,
                    displayName: "Custom: \(url.lastPathComponent)",
                    ocPath: cand.path,
                    isMounted: true,
                    diskIdentifier: nil,
                    isValidOC: true
                )
            }
        }
        return nil
    }
    
    // MARK: - Mount Partition
    
    public func mountPartition(identifier: String) -> String? {
        if let existing = getMountPoint(identifier: identifier), !existing.isEmpty {
            return existing
        }

        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        process.arguments = ["mount", identifier]
        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = pipe
        try? process.run()
        process.waitUntilExit()

        if process.terminationStatus != 0 {
            let cmd = "/usr/sbin/diskutil mount \(shellQuote(identifier)) 2>&1"
            let escaped = cmd.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
            var error: NSDictionary?
            if let appleScript = NSAppleScript(source: "do shell script \"\(escaped)\" with administrator privileges") {
                _ = appleScript.executeAndReturnError(&error)
                if error != nil {
                    return nil
                }
            } else {
                return nil
            }
        }

        return getMountPoint(identifier: identifier)
    }

    private func getMountPoint(identifier: String) -> String? {
        let infoProcess = Process()
        infoProcess.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        infoProcess.arguments = ["info", "-plist", identifier]
        let infoPipe = Pipe()
        infoProcess.standardOutput = infoPipe
        try? infoProcess.run()
        infoProcess.waitUntilExit()

        let data = infoPipe.fileHandleForReading.readDataToEndOfFile()
        if let plist = try? PropertyListSerialization.propertyList(from: data, options: [], format: nil) as? [String: Any],
           let mountPoint = plist["MountPoint"] as? String,
           !mountPoint.isEmpty {
            return mountPoint
        }
        return nil
    }

    public func mountUnmountedEFIs(preferred: EFIDestination?) -> [(id: String, mountPoint: String)] {
        var targets: [String] = []
        if let pref = preferred, !pref.isMounted, let diskId = pref.diskIdentifier, !diskId.isEmpty {
            targets.append(diskId)
        } else {
            let rawDisks = getEFIPartitionsFromDiskutil()
            for disk in rawDisks where (disk.mountPoint == nil || disk.mountPoint!.isEmpty) && disk.isEFI {
                targets.append(disk.id)
            }
            if targets.isEmpty {
                for disk in rawDisks where disk.mountPoint == nil || disk.mountPoint!.isEmpty {
                    targets.append(disk.id)
                }
            }
        }

        var mounted: [(id: String, mountPoint: String)] = []
        for id in targets {
            if let mp = mountPartition(identifier: id) {
                mounted.append((id: id, mountPoint: mp))
            }
        }
        return mounted
    }

    private func resolveMountedOCURL(for destination: EFIDestination, logger: @escaping (String) -> Void) -> URL? {
        let fm = FileManager.default
        if destination.isMounted && !destination.ocPath.isEmpty {
            let direct = URL(fileURLWithPath: destination.ocPath)
            let directPlist = direct.appendingPathComponent("config.plist")
            if fm.fileExists(atPath: directPlist.path) {
                return direct
            }
            let efiOC = direct.appendingPathComponent("EFI/OC")
            if fm.fileExists(atPath: efiOC.appendingPathComponent("config.plist").path) {
                return efiOC
            }
            return direct
        }

        guard let diskID = destination.diskIdentifier, !diskID.isEmpty else {
            logger("ERROR: Selected EFI destination has no valid path or disk identifier.")
            return nil
        }

        logger("Mounting unmounted EFI partition \(diskID)...")
        guard let mountPoint = mountPartition(identifier: diskID) else {
            logger("ERROR: Failed to mount EFI partition \(diskID).")
            return nil
        }
        logger("Mounted \(diskID) at \(mountPoint)")

        let mountURL = URL(fileURLWithPath: mountPoint)
        for cand in [mountURL.appendingPathComponent("EFI/OC"), mountURL.appendingPathComponent("OC"), mountURL] {
            if fm.fileExists(atPath: cand.appendingPathComponent("config.plist").path) {
                return cand
            }
        }
        return mountURL.appendingPathComponent("EFI/OC")
    }
    
    // MARK: - Install Driver
    
    public func findBluetoothKexts() -> (patcher: URL?, fw: URL?) {
        let fm = FileManager.default
        let patcherName = "AirportMtkBtPatcher.kext"
        let fwName = "AirportMtkBtFw.kext"
        
        var patcherURL: URL? = nil
        var fwURL: URL? = nil
        
        let searchDirs = [
            Bundle.main.resourceURL?.appendingPathComponent("kexts"),
            Bundle.main.resourceURL?.appendingPathComponent("kexts/bluetooth"),
            URL(fileURLWithPath: FileManager.default.currentDirectoryPath).appendingPathComponent("build/Release")
        ].compactMap { $0 }
        
        for dir in searchDirs {
            let p = dir.appendingPathComponent(patcherName)
            if patcherURL == nil && fm.fileExists(atPath: p.path) {
                patcherURL = p
            }
            let f = dir.appendingPathComponent(fwName)
            if fwURL == nil && fm.fileExists(atPath: f.path) {
                fwURL = f
            }
        }
        return (patcherURL, fwURL)
    }

    public func install(
        flavor: DriverFlavor,
        destination: EFIDestination,
        installBluetooth: Bool = false,
        autoConfig: Bool,
        backupPlist: Bool,
        logger: @escaping (String) -> Void
    ) -> Bool {
        let fm = FileManager.default
        guard let ocURL = resolveMountedOCURL(for: destination, logger: logger) else {
            return false
        }
        let kextsURL = ocURL.appendingPathComponent("Kexts")
        let plistURL = ocURL.appendingPathComponent("config.plist")
        
        logger("Starting installation for \(flavor.rawValue)...")
        logger("Target OpenCore path: \(ocURL.path)")
        
        // 1. Locate source kext from App Bundle or Build directory
        guard let sourceKextURL = findKextSource(for: flavor) else {
            logger("ERROR: Could not locate binary for \(flavor.kextName)")
            return false
        }
        logger("Found source driver at: \(sourceKextURL.path)")
        
        // 2. Ensure Kexts directory exists
        if !fm.fileExists(atPath: kextsURL.path) {
            do {
                try fm.createDirectory(at: kextsURL, withIntermediateDirectories: true)
                logger("Created Kexts directory.")
            } catch {
                logger("ERROR: Failed to create Kexts directory: \(error.localizedDescription)")
                return false
            }
        }
        
        // 3. Copy kext into Kexts/
        let targetKextURL = kextsURL.appendingPathComponent(flavor.kextName)
        if fm.fileExists(atPath: targetKextURL.path) {
            do {
                try fm.removeItem(at: targetKextURL)
                logger("Removed previous \(flavor.kextName)")
            } catch {
                logger("WARNING: Could not remove old kext: \(error.localizedDescription)")
            }
        }
        
        do {
            try copyDirectory(from: sourceKextURL, to: targetKextURL)
            logger("Installed \(flavor.kextName) to Kexts/")
        } catch {
            logger("ERROR: Failed to copy kext: \(error.localizedDescription)")
            return false
        }

        // AirportMtkWlan.kext does not work with SimpleMtkWlan.kext (or vice versa): purge the inactive bundle from Kexts/
        let conflictingBundleOnDisk = (flavor == .ethernet) ? "AirportMtkWlan.kext" : "SimpleMtkWlan.kext"
        let conflictingURL = kextsURL.appendingPathComponent(conflictingBundleOnDisk)
        if fm.fileExists(atPath: conflictingURL.path) {
            try? fm.removeItem(at: conflictingURL)
            logger("Removed incompatible \(conflictingBundleOnDisk) from Kexts/")
        }

        // Install Bluetooth companion drivers if requested
        if installBluetooth {
            let (btPatcher, btFw) = findBluetoothKexts()
            if let btPatcher = btPatcher {
                let targetPatcher = kextsURL.appendingPathComponent("AirportMtkBtPatcher.kext")
                try? fm.removeItem(at: targetPatcher)
                do {
                    try copyDirectory(from: btPatcher, to: targetPatcher)
                    logger("Installed AirportMtkBtPatcher.kext to Kexts/")
                } catch {
                    logger("ERROR: Failed to copy AirportMtkBtPatcher.kext: \(error.localizedDescription)")
                    return false
                }
            } else {
                logger("ERROR: AirportMtkBtPatcher.kext not found in installer bundle.")
                return false
            }
            if let btFw = btFw {
                let targetFw = kextsURL.appendingPathComponent("AirportMtkBtFw.kext")
                try? fm.removeItem(at: targetFw)
                do {
                    try copyDirectory(from: btFw, to: targetFw)
                    logger("Installed AirportMtkBtFw.kext to Kexts/")
                } catch {
                    logger("ERROR: Failed to copy AirportMtkBtFw.kext: \(error.localizedDescription)")
                    return false
                }
            } else {
                logger("ERROR: AirportMtkBtFw.kext not found in installer bundle.")
                return false
            }
            // Remove legacy SimpleMtkBt kexts if present
            for old in ["SimpleMtkBtPatcher.kext", "SimpleMtkBtFw.kext"] {
                let oldURL = kextsURL.appendingPathComponent(old)
                if fm.fileExists(atPath: oldURL.path) {
                    try? fm.removeItem(at: oldURL)
                    logger("Purged obsolete \(old) from Kexts/")
                }
            }
        }
        
        // 4. Update config.plist if requested
        if autoConfig {
            guard fm.fileExists(atPath: plistURL.path) else {
                logger("WARNING: config.plist not found, skipping OpenCore plist update.")
                return true
            }
            
            // Backup
            if backupPlist {
                let df = DateFormatter()
                df.dateFormat = "yyyyMMdd-HHmmss"
                let bakURL = ocURL.appendingPathComponent("config.plist.backup-\(df.string(from: Date()))")
                try? fm.copyItem(at: plistURL, to: bakURL)
                logger("Backed up config.plist to \(bakURL.lastPathComponent)")
            }
            
            // Modify plist
            do {
                let data = try Data(contentsOf: plistURL)
                var format = PropertyListSerialization.PropertyListFormat.xml
                guard var plist = try PropertyListSerialization.propertyList(from: data, options: .mutableContainersAndLeaves, format: &format) as? [String: Any] else {
                    logger("ERROR: Failed to parse config.plist")
                    return false
                }
                
                var kernel = (plist["Kernel"] as? [String: Any]) ?? [:]
                var add = (kernel["Add"] as? [[String: Any]]) ?? []
                
                // Remove or update existing AirportMtkWlan entry
                add.removeAll { item in
                    let b = item["BundlePath"] as? String ?? ""
                    return b == flavor.kextName
                }
                
                // Add new entry
                let newEntry: [String: Any] = [
                    "Arch": "x86_64",
                    "BundlePath": flavor.kextName,
                    "Comment": "MediaTek MT7921 / MT7922 Wi-Fi",
                    "Enabled": true,
                    "ExecutablePath": "Contents/MacOS/" + (flavor == .ethernet ? "SimpleMtkWlan" : "AirportMtkWlan"),
                    "MaxKernel": flavor.maxKernel,
                    "MinKernel": flavor.minKernel,
                    "PlistPath": "Contents/Info.plist"
                ]
                add.append(newEntry)
                
                // Disable conflicting third-party or alternate-flavor MediaTek Wi-Fi kexts
                let conflictingWifi: Set<String> = [
                    "mtkwireless.kext",
                    "mtkwirelesswifi.kext",
                    "mtkwirelesswlan.kext",
                    "mtkwm.kext"
                ]
                let inactiveFlavorName = (flavor == .ethernet ? "airportmtkwlan.kext" : "simplemtkwlan.kext")
                for i in 0..<add.count {
                    let bundle = add[i]["BundlePath"] as? String ?? ""
                    let leaf = (bundle as NSString).lastPathComponent.lowercased()
                    if (leaf == inactiveFlavorName || conflictingWifi.contains(leaf)) &&
                       ((add[i]["Enabled"] as? Bool) ?? true) {
                        add[i]["Enabled"] = false
                        logger("Disabled conflicting \(bundle) in config.plist")
                    }
                }

                // Add or update Bluetooth entries in Kernel -> Add
                if installBluetooth {
                    let conflictingBT: Set<String> = [
                        "bluetoolfixup.kext",
                        "mtkwirelessbt.kext",
                        "mtkbtpatcher.kext",
                        "mtkbtfw.kext",
                        "mtkbluetoothpatcher.kext",
                        "mtkbluetoothfirmware.kext",
                        "simplemtkbtpatcher.kext",
                        "simplemtkbtfw.kext",
                        "intelbtpatcher.kext",
                        "intelbluetoothfirmware.kext",
                        "intelbluetoothinjector.kext",
                        "brcmpatchram.kext",
                        "brcmpatchram2.kext",
                        "brcmpatchram3.kext",
                        "brcmfirmwaredata.kext",
                        "brcmbluetoothinjector.kext"
                    ]
                    var liluEnabled = false
                    for i in 0..<add.count {
                        let bundle = add[i]["BundlePath"] as? String ?? ""
                        let leaf = (bundle as NSString).lastPathComponent.lowercased()
                        if leaf == "lilu.kext" && ((add[i]["Enabled"] as? Bool) ?? false) {
                            liluEnabled = true
                        }
                        if conflictingBT.contains(leaf) && ((add[i]["Enabled"] as? Bool) ?? true) {
                            add[i]["Enabled"] = false
                            logger("Disabled conflicting \(bundle) in config.plist")
                        }
                    }
                    if !liluEnabled {
                        logger("WARNING: Lilu.kext is missing or disabled in config.plist; AirportMtkBtPatcher requires Lilu.kext.")
                    }
                    add.removeAll { item in
                        let b = item["BundlePath"] as? String ?? ""
                        return b == "AirportMtkBtPatcher.kext" || b == "AirportMtkBtFw.kext" ||
                               b == "SimpleMtkBtPatcher.kext" || b == "SimpleMtkBtFw.kext"
                    }
                    add.append([
                        "Arch": "x86_64",
                        "BundlePath": "AirportMtkBtPatcher.kext",
                        "Comment": "MediaTek Bluetooth Patcher",
                        "Enabled": true,
                        "ExecutablePath": "Contents/MacOS/AirportMtkBtPatcher",
                        "MaxKernel": "",
                        "MinKernel": "",
                        "PlistPath": "Contents/Info.plist"
                    ])
                    add.append([
                        "Arch": "x86_64",
                        "BundlePath": "AirportMtkBtFw.kext",
                        "Comment": "MediaTek Bluetooth Firmware",
                        "Enabled": true,
                        "ExecutablePath": "Contents/MacOS/AirportMtkBtFw",
                        "MaxKernel": "",
                        "MinKernel": "",
                        "PlistPath": "Contents/Info.plist"
                    ])
                    logger("Configured AirportMtkBtPatcher and AirportMtkBtFw in config.plist")

                    // Ensure NVRAM Bluetooth configuration under Apple's Bluetooth GUID:
                    // - Tahoe SRS_7922 uses bt_pcie_srs=1 bt-transport-override=0
                    // - Sequoia & Tahoe benefit from standard bluetoothInternalControllerInfo +
                    //   bluetoothExternalDongleFailed in Add and Delete (#51, #58, #59).
                    let bootUUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
                    var nvram = (plist["NVRAM"] as? [String: Any]) ?? [:]
                    var nvAdd = (nvram["Add"] as? [String: Any]) ?? [:]
                    var bootDict = (nvAdd[bootUUID] as? [String: Any]) ?? [:]
                    let origArgs = (bootDict["boot-args"] as? String) ?? ""
                    var argTokens = origArgs.split(whereSeparator: { $0.isWhitespace })
                        .map(String.init)
                        .filter { $0 != "-ibtcompatbeta" }
                    if flavor == .tahoe {
                        if !argTokens.contains(where: { $0.hasPrefix("bt_pcie_srs=") }) {
                            argTokens.append("bt_pcie_srs=1")
                        }
                        if !argTokens.contains(where: { $0.hasPrefix("bt-transport-override=") }) {
                            argTokens.append("bt-transport-override=0")
                        }
                    }
                    let updatedArgs = argTokens.joined(separator: " ")
                    var nvramChanged = false
                    if updatedArgs != origArgs {
                        bootDict["boot-args"] = updatedArgs
                        nvramChanged = true
                        logger("Configured NVRAM boot-args for Bluetooth (\(flavor == .tahoe ? "bt_pcie_srs=1 bt-transport-override=0" : "stripped legacy -ibtcompatbeta"))")
                    }
                    if let existingCtrl = bootDict["bluetoothInternalControllerInfo"] as? Data, !existingCtrl.isEmpty {
                        // Keep non-empty user-supplied bluetoothInternalControllerInfo
                    } else {
                        bootDict["bluetoothInternalControllerInfo"] = Data(count: 14)
                        nvramChanged = true
                    }
                    if bootDict["bluetoothExternalDongleFailed"] as? Data != Data([0x00]) {
                        bootDict["bluetoothExternalDongleFailed"] = Data([0x00])
                        nvramChanged = true
                    }

                    var nvDelete = (nvram["Delete"] as? [String: Any]) ?? [:]
                    var delList = (nvDelete[bootUUID] as? [String]) ?? []
                    for key in ["bluetoothInternalControllerInfo", "bluetoothExternalDongleFailed"] where !delList.contains(key) {
                        delList.append(key)
                        nvramChanged = true
                    }
                    if nvramChanged {
                        nvAdd[bootUUID] = bootDict
                        nvram["Add"] = nvAdd
                        nvDelete[bootUUID] = delList
                        nvram["Delete"] = nvDelete
                        plist["NVRAM"] = nvram
                        logger("Configured NVRAM bluetoothInternalControllerInfo and bluetoothExternalDongleFailed (Add + Delete)")
                    }
                }
                
                kernel["Add"] = add
                
                // Ensure Kernel -> Quirks -> DisableIoMapper = true
                var quirks = (kernel["Quirks"] as? [String: Any]) ?? [:]
                quirks["DisableIoMapper"] = true
                kernel["Quirks"] = quirks
                
                plist["Kernel"] = kernel
                
                let outData = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
                try outData.write(to: plistURL)
                logger("Updated config.plist with \(flavor.kextName) entry and DisableIoMapper quirk.")
            } catch {
                logger("ERROR: Failed to update config.plist: \(error.localizedDescription)")
                return false
            }
        }
        
        logger("Installation completed successfully!")
        return true
    }
    
    // MARK: - Uninstall Driver
    
    public func uninstall(destination: EFIDestination, logger: @escaping (String) -> Void) -> Bool {
        let fm = FileManager.default
        guard let ocURL = resolveMountedOCURL(for: destination, logger: logger) else {
            return false
        }
        let kextsURL = ocURL.appendingPathComponent("Kexts")
        let plistURL = ocURL.appendingPathComponent("config.plist")
        
        logger("Starting driver uninstallation...")
        
        // Remove kexts
        for name in [
            "AirportMtkWlan.kext",
            "SimpleMtkWlan.kext",
            "AirportMtkBtPatcher.kext",
            "AirportMtkBtFw.kext",
            "SimpleMtkBtPatcher.kext",
            "SimpleMtkBtFw.kext"
        ] {
            let path = kextsURL.appendingPathComponent(name)
            if fm.fileExists(atPath: path.path) {
                try? fm.removeItem(at: path)
                logger("Removed \(name) from Kexts/")
            }
        }
        
        // Update config.plist
        if fm.fileExists(atPath: plistURL.path) {
            do {
                let data = try Data(contentsOf: plistURL)
                var format = PropertyListSerialization.PropertyListFormat.xml
                if var plist = try PropertyListSerialization.propertyList(from: data, options: .mutableContainersAndLeaves, format: &format) as? [String: Any] {
                    if var kernel = plist["Kernel"] as? [String: Any],
                       var add = kernel["Add"] as? [[String: Any]] {
                        for i in 0..<add.count {
                            let b = add[i]["BundlePath"] as? String ?? ""
                            if b == "AirportMtkWlan.kext" || b == "SimpleMtkWlan.kext" ||
                               b == "AirportMtkBtPatcher.kext" || b == "AirportMtkBtFw.kext" ||
                               b == "SimpleMtkBtPatcher.kext" || b == "SimpleMtkBtFw.kext" {
                                add[i]["Enabled"] = false
                            }
                        }
                        kernel["Add"] = add
                        plist["Kernel"] = kernel
                        let outData = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
                        try outData.write(to: plistURL)
                        logger("Disabled wireless and Bluetooth kexts in config.plist.")
                    }
                }
            } catch {
                logger("WARNING: Could not update config.plist: \(error.localizedDescription)")
            }
        }
        
        logger("Uninstallation complete.")
        return true
    }

    public func revertLatestBackup(destination: EFIDestination, logger: @escaping (String) -> Void) -> Bool {
        let fm = FileManager.default
        guard let ocURL = resolveMountedOCURL(for: destination, logger: logger) else {
            return false
        }
        let plistURL = ocURL.appendingPathComponent("config.plist")
        guard let files = try? fm.contentsOfDirectory(atPath: ocURL.path) else {
            logger("ERROR: Cannot read directory \(ocURL.path)")
            return false
        }
        let backups = files.filter { $0.hasPrefix("config.plist.backup-") }.sorted().reversed()
        guard let latestBackup = backups.first else {
            logger("No backup files (config.plist.backup-*) found in EFI.")
            return false
        }
        let backupURL = ocURL.appendingPathComponent(latestBackup)
        do {
            if fm.fileExists(atPath: plistURL.path) {
                try fm.removeItem(at: plistURL)
            }
            try fm.copyItem(at: backupURL, to: plistURL)
            logger("SUCCESS: Restored config.plist from \(latestBackup)")
            return true
        } catch {
            logger("ERROR: Failed to restore backup: \(error.localizedDescription)")
            return false
        }
    }
    
    // MARK: - Driver Loaded Check
    
    public func checkLoadedDriver() -> DriverStatus {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/kmutil")
        process.arguments = ["showloaded"]
        let pipe = Pipe()
        process.standardOutput = pipe
        try? process.run()
        process.waitUntilExit()

        var wifiLoaded = false
        var wifiVer: String? = nil
        var wifiIdent: String? = nil
        var btPatcherLoaded = false
        var btPatcherVer: String? = nil
        var btFwLoaded = false
        var btFwVer: String? = nil

        func parseVersion(in line: String) -> String? {
            guard let lp = line.firstIndex(of: "("), let rp = line[lp...].firstIndex(of: ")") else {
                return nil
            }
            return String(line[line.index(after: lp)..<rp])
        }

        let output = String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
        for line in output.components(separatedBy: .newlines) {
            if !wifiLoaded && (line.contains("AirportMtkWlan") || line.contains("SimpleMtkWlan")) {
                let parts = line.split(whereSeparator: { $0.isWhitespace })
                wifiIdent = parts.first(where: { $0.contains("AirportMtkWlan") || $0.contains("SimpleMtkWlan") }).map(String.init)
                wifiVer = parseVersion(in: line)
                wifiLoaded = true
            } else if !btPatcherLoaded && line.contains("AirportMtkBtPatcher") {
                btPatcherLoaded = true
                btPatcherVer = parseVersion(in: line)
            } else if !btFwLoaded && line.contains("AirportMtkBtFw") {
                btFwLoaded = true
                btFwVer = parseVersion(in: line)
            }
        }

        var awdlActive = false
        let ifProc = Process()
        ifProc.executableURL = URL(fileURLWithPath: "/sbin/ifconfig")
        ifProc.arguments = ["awdl0"]
        let ifPipe = Pipe()
        ifProc.standardOutput = ifPipe
        ifProc.standardError = Pipe()
        try? ifProc.run()
        ifProc.waitUntilExit()
        if ifProc.terminationStatus == 0 {
            let ifOut = String(data: ifPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
            awdlActive = ifOut.contains("status: active")
        }

        return DriverStatus(
            isLoaded: wifiLoaded,
            loadedVersion: wifiVer,
            kextIdentifier: wifiIdent,
            btPatcherLoaded: btPatcherLoaded,
            btPatcherVersion: btPatcherVer,
            btFwLoaded: btFwLoaded,
            btFwVersion: btFwVer,
            awdlActive: awdlActive
        )
    }
    
    // MARK: - Extension Folder Conflict Check & Fix

    private static let conflictingKextNames: Set<String> = [
        "airportmtkwlan", "simplemtkwlan", "mtkwm", "mtkwirelesswifi", "mtkwireless", "mtkwirelessbt"
    ]

    private static let conflictingBundleIDs: Set<String> = [
        "com.flxxxxddd.AirportMtkWlan",
        "com.mt76wm.mtkwm",
        "com.zxystd.AirportMtkWlan",
        "com.arxusion.AirportMtkWlan",
        "org.arxusion.AirportMtkWlan"
    ]

    private let auxKCConflictLock = NSLock()
    private var cachedAuxKCConflicts: [String]?

    private static func isConflictingIdentifier(_ bundleID: String) -> Bool {
        return conflictingBundleIDs.contains(bundleID) ||
            bundleID.localizedCaseInsensitiveContains("AirportMtkWlan") ||
            bundleID.localizedCaseInsensitiveContains("SimpleMtkWlan") ||
            bundleID.localizedCaseInsensitiveContains("mtkwm") ||
            bundleID.localizedCaseInsensitiveContains("MtkWireless")
    }

    /// Returns paths to MediaTek Wi-Fi/HAL kext bundles in `/Library/Extensions` that collide with OpenCore injection.
    public func conflictingLibraryExtensionPaths() -> [String] {
        let fm = FileManager.default
        let baseDir = "/Library/Extensions"
        guard let entries = try? fm.contentsOfDirectory(atPath: baseDir) else {
            return []
        }
        var conflicts: [String] = []
        for entry in entries.sorted() where entry.lowercased().hasSuffix(".kext") {
            let fullPath = "\(baseDir)/\(entry)"
            let stem = String(entry.dropLast(5)).lowercased()
            let nameMatched = Self.conflictingKextNames.contains { stem == $0 || stem.hasPrefix($0) }
            let plistPath = "\(fullPath)/Contents/Info.plist"
            let bundleID = (NSDictionary(contentsOfFile: plistPath)?["CFBundleIdentifier"] as? String) ?? ""
            if nameMatched || (!bundleID.isEmpty && Self.isConflictingIdentifier(bundleID)) {
                conflicts.append(fullPath)
            }
        }
        return conflicts
    }

    /// Returns cached conflicting MediaTek entries baked into `/Library/KernelCollections/AuxiliaryKernelExtensions.kc`.
    public func conflictingAuxKCEntries(forceRefresh: Bool = false) -> [String] {
        auxKCConflictLock.lock()
        if !forceRefresh, let cached = cachedAuxKCConflicts {
            auxKCConflictLock.unlock()
            return cached
        }
        auxKCConflictLock.unlock()

        let auxkcPath = "/Library/KernelCollections/AuxiliaryKernelExtensions.kc"
        var entries: [String] = []
        if FileManager.default.fileExists(atPath: auxkcPath) {
            let process = Process()
            process.executableURL = URL(fileURLWithPath: "/usr/bin/kmutil")
            process.arguments = ["inspect", "-a", "x86_64", "-A", auxkcPath]
            let pipe = Pipe()
            process.standardOutput = pipe
            process.standardError = Pipe()
            if (try? process.run()) != nil {
                process.waitUntilExit()
                let output = String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                for raw in output.components(separatedBy: CharacterSet.newlines) {
                    let line = raw.trimmingCharacters(in: CharacterSet.whitespacesAndNewlines)
                    guard !line.isEmpty else { continue }
                    let cols = line.split(whereSeparator: { $0 == "\t" || $0 == " " })
                    if let bid = cols.first.map(String.init), Self.isConflictingIdentifier(bid) {
                        entries.append(line)
                    }
                }
            }
        }

        auxKCConflictLock.lock()
        cachedAuxKCConflicts = entries
        auxKCConflictLock.unlock()
        return entries
    }

    public func hasLibraryExtensionsConflict() -> Bool {
        return !conflictingLibraryExtensionPaths().isEmpty || !conflictingAuxKCEntries().isEmpty
    }

    public func purgeLibraryExtensionsConflict(logger: @escaping (String) -> Void) -> Bool {
        let paths = conflictingLibraryExtensionPaths()
        let auxEntries = conflictingAuxKCEntries(forceRefresh: true)
        guard !paths.isEmpty || !auxEntries.isEmpty else {
            logger("No conflicting MediaTek Wi-Fi kexts found in /Library/Extensions or AuxKC.")
            return true
        }
        if !paths.isEmpty {
            logger("Purging conflicting kexts from /Library/Extensions (AuxKC): \(paths.joined(separator: ", "))")
        }
        if !auxEntries.isEmpty {
            logger("Detected AuxKC entries to clear via rebuild: \(auxEntries.joined(separator: " | "))")
        }
        let quotedPaths = paths.map { "'\($0.replacingOccurrences(of: "'", with: "'\\''"))'" }.joined(separator: " ")
        let removeCmd = paths.isEmpty ? "" : "rm -rf \(quotedPaths) && "
        let shellCmd = "\(removeCmd)kmutil clear-staging 2>&1"
        let escapedCmd = shellCmd.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
        let script = """
        do shell script "\(escapedCmd)" with administrator privileges
        """

        var error: NSDictionary?
        if let appleScript = NSAppleScript(source: script) {
            appleScript.executeAndReturnError(&error)
            if let error = error {
                let msg = error[NSAppleScript.errorMessage] as? String ?? "Authorization failed"
                logger("ERROR: Failed to clean /Library/Extensions: \(msg)")
                return false
            } else {
                let remaining = conflictingAuxKCEntries(forceRefresh: true)
                logger("Cleared /Library/Extensions conflicts and AuxKC staging cache.")
                if !remaining.isEmpty {
                    logger("NOTE: Remove or disable remaining external kext approvals shown by AuxKC, then rebuild AuxKC (`sudo kmutil install --update-all --volume-root /` or toggle Extensions in System Settings): \(remaining.joined(separator: " | "))")
                }
                return true
            }
        }
        return false
    }

    // MARK: - Diagnostic Log Grabber

    public func sysctlString(_ key: String) -> String {
        var size = 0
        sysctlbyname(key, nil, &size, nil, 0)
        guard size > 0 else { return "Unknown" }
        var buf = [CChar](repeating: 0, count: size)
        guard sysctlbyname(key, &buf, &size, nil, 0) == 0 else { return "Unknown" }
        return String(cString: buf)
    }

    public func findLogGrabberScript() -> URL? {
        let fm = FileManager.default
        var candidates: [URL] = []
        if let bundleScript = Bundle.main.resourceURL?.appendingPathComponent("mtk-grab-logs.sh") {
            candidates.append(bundleScript)
        }
        candidates.append(URL(fileURLWithPath: fm.currentDirectoryPath).appendingPathComponent("tools/mtk-grab-logs.sh"))
        return candidates.first(where: { fm.fileExists(atPath: $0.path) })
    }

    private func shellQuote(_ value: String) -> String {
        return "'" + value.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    public func collectDiagnosticLogs(
        privileged: Bool,
        sessionLogs: [String],
        outputURL: URL,
        last3Boots: Bool = false,
        logger: @escaping (String) -> Void
    ) -> DiagnosticGrabResult {
        guard let scriptURL = findLogGrabberScript() else {
            let msg = "Log grabber helper (mtk-grab-logs.sh) was not found inside the app bundle or tools/."
            logger("ERROR: \(msg)")
            return DiagnosticGrabResult(success: false, archiveURL: nil, summaryText: "", message: msg)
        }

        let fm = FileManager.default
        let sessionURL = fm.temporaryDirectory.appendingPathComponent("mtk-session-\(UUID().uuidString).log")
        let sessionBody = sessionLogs.isEmpty ? "(no installer activity logged in this session)\n" : sessionLogs.joined(separator: "\n") + "\n"
        try? sessionBody.write(to: sessionURL, atomically: true, encoding: .utf8)
        defer { try? fm.removeItem(at: sessionURL) }

        let extraFlag = last3Boots ? " --last-3-boots" : ""
        logger(privileged ? "Starting full diagnostic log grab (admin privileges requested)..." : (last3Boots ? "Starting Last 3 Boots log extraction..." : "Starting quick diagnostic log grab (standard user scope)..."))

        var rawOutput = ""
        var succeeded = false

        if privileged {
            let cmd = "MTK_TARGET_USER=\(shellQuote(NSUserName())) /bin/bash \(shellQuote(scriptURL.path)) --out \(shellQuote(outputURL.path)) --session-log \(shellQuote(sessionURL.path))\(extraFlag) 2>&1"
            let escapedForAS = cmd.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
            let appleScriptSource = "do shell script \"\(escapedForAS)\" with administrator privileges"
            var error: NSDictionary?
            if let appleScript = NSAppleScript(source: appleScriptSource) {
                let result = appleScript.executeAndReturnError(&error)
                if let error = error {
                    let msg = error[NSAppleScript.errorMessage] as? String ?? "Administrator authorization canceled or failed"
                    logger("ERROR: \(msg)")
                    return DiagnosticGrabResult(success: false, archiveURL: nil, summaryText: "", message: msg)
                }
                rawOutput = result.stringValue ?? ""
                succeeded = fm.fileExists(atPath: outputURL.path)
            }
        } else {
            let task = Process()
            task.executableURL = URL(fileURLWithPath: "/bin/bash")
            var args = [
                scriptURL.path,
                "--out", outputURL.path,
                "--session-log", sessionURL.path
            ]
            if last3Boots {
                args.append("--last-3-boots")
            }
            task.arguments = args
            let pipe = Pipe()
            task.standardOutput = pipe
            task.standardError = pipe
            do {
                try task.run()
                task.waitUntilExit()
                rawOutput = String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                succeeded = (task.terminationStatus == 0) && fm.fileExists(atPath: outputURL.path)
            } catch {
                logger("ERROR: \(error.localizedDescription)")
                return DiagnosticGrabResult(success: false, archiveURL: nil, summaryText: "", message: error.localizedDescription)
            }
        }

        for line in rawOutput.components(separatedBy: .newlines) where !line.trimmingCharacters(in: .whitespaces).isEmpty {
            logger(line)
        }

        guard succeeded else {
            let msg = "Log collection did not produce \(outputURL.lastPathComponent)."
            logger("ERROR: \(msg)")
            return DiagnosticGrabResult(success: false, archiveURL: nil, summaryText: "", message: msg)
        }

        let summaryTask = Process()
        summaryTask.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        summaryTask.arguments = ["-xOzf", outputURL.path, "*/00-summary.txt"]
        let summaryPipe = Pipe()
        summaryTask.standardOutput = summaryPipe
        try? summaryTask.run()
        summaryTask.waitUntilExit()
        let summaryText = String(data: summaryPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""

        logger("Saved redacted diagnostic archive to \(outputURL.path)")
        return DiagnosticGrabResult(
            success: true,
            archiveURL: outputURL,
            summaryText: summaryText,
            message: "Collected and redacted diagnostics into \(outputURL.lastPathComponent)."
        )
    }

    // MARK: - Helpers
    
    private func findKextSource(for flavor: DriverFlavor) -> URL? {
        let fm = FileManager.default
        
        // 1. Check in App bundle Resources
        if let bundleRes = Bundle.main.resourceURL?.appendingPathComponent(flavor.resourceSubpath),
           fm.fileExists(atPath: bundleRes.path) {
            return bundleRes
        }
        
        // 2. Check local build directory relative to executable or current working directory
        let searchPaths = [
            URL(fileURLWithPath: FileManager.default.currentDirectoryPath).appendingPathComponent("build/Release/" + (flavor == .tahoe ? "tahoe/AirportMtkWlan.kext" : flavor == .sequoia ? "sequoia/AirportMtkWlan.kext" : "SimpleMtkWlan.kext"))
        ]
        
        for u in searchPaths {
            if fm.fileExists(atPath: u.path) {
                return u
            }
        }
        return nil
    }
    
    private func copyDirectory(from src: URL, to dst: URL) throws {
        let task = Process()
        task.executableURL = URL(fileURLWithPath: "/usr/bin/ditto")
        task.arguments = [src.path, dst.path]
        try task.run()
        task.waitUntilExit()
        if task.terminationStatus != 0 {
            throw NSError(domain: "EFIManager", code: Int(task.terminationStatus), userInfo: [NSLocalizedDescriptionKey: "ditto failed"])
        }
    }
    
    private func getEFIPartitionsFromDiskutil() -> [(id: String, name: String, mountPoint: String?, size: String, isEFI: Bool)] {
        let task = Process()
        task.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        task.arguments = ["list", "-plist"]
        let pipe = Pipe()
        task.standardOutput = pipe
        try? task.run()
        task.waitUntilExit()
        
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        guard let plist = try? PropertyListSerialization.propertyList(from: data, options: [], format: nil) as? [String: Any],
              let allDisks = plist["AllDisksAndPartitions"] as? [[String: Any]] else {
            return []
        }
        
        var partitions: [(id: String, name: String, mountPoint: String?, size: String, isEFI: Bool)] = []
        for disk in allDisks {
            if let parts = disk["Partitions"] as? [[String: Any]] {
                for part in parts {
                    let type = part["Content"] as? String ?? ""
                    if type.contains("EFI") || type.contains("FAT") {
                        let id = part["DeviceIdentifier"] as? String ?? ""
                        let name = part["VolumeName"] as? String ?? (id.isEmpty ? "EFI" : id)
                        let mount = part["MountPoint"] as? String
                        let size = ByteCountFormatter.string(fromByteCount: (part["Size"] as? Int64) ?? 0, countStyle: .file)
                        partitions.append((id: id, name: name, mountPoint: mount, size: size, isEFI: type.contains("EFI")))
                    }
                }
            }
        }
        return partitions
    }
}
