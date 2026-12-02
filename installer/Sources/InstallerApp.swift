//
//  InstallerApp.swift
//  AirportMtkWlan Unified Deployment Suite v2.2.3
//
//  Copyright © 2026 Aswini Soni (@Arxusion). All rights reserved.
//

import SwiftUI
import AppKit
import CoreWLAN

// MARK: - Navigation Tabs
enum NavigationTab: String, CaseIterable, Identifiable {
    case overview = "Overview"
    #if MTK_AWDL_BETA
    case deploy = "Deploy All 3 to EFI"
    #else
    case deploy = "Deploy Wi-Fi Driver"
    #endif
    case bootDiagnostics = "Boot Diagnostics"
    case console = "Console Stream"
    case updates = "Updates"
    case recovery = "Recovery & EFI"

    var id: String { rawValue }

    var icon: String {
        switch self {
        case .overview: return "display"
        case .deploy: return "arrow.down.circle.fill"
        case .bootDiagnostics: return "stethoscope"
        case .console: return "terminal.fill"
        case .updates: return "arrow.triangle.2.circlepath"
        case .recovery: return "arrow.counterclockwise.circle"
        }
    }
}

// MARK: - Monochrome Minimalist Theme (Apple SF Pro & Crisp Contrast)
struct ThemeColors {
    static let canvasBg = Color(red: 0.98, green: 0.98, blue: 0.99)
    static let cardBg = Color.white
    static let secondaryBg = Color(red: 0.96, green: 0.96, blue: 0.97)

    static let sidebarBg = Color(red: 0.97, green: 0.97, blue: 0.98)
    static let sidebarBorder = Color(red: 0.90, green: 0.90, blue: 0.92)

    static let cardBorder = Color(red: 0.89, green: 0.90, blue: 0.92)
    static let cardBorderSubtle = Color(red: 0.93, green: 0.93, blue: 0.94)

    static let textPrimary = Color(red: 0.08, green: 0.08, blue: 0.09)
    static let textSecondary = Color(red: 0.42, green: 0.44, blue: 0.48)
    static let textMuted = Color(red: 0.62, green: 0.64, blue: 0.68)
    static let sectionHeader = Color(red: 0.16, green: 0.17, blue: 0.19)

    static let accentBlack = Color(red: 0.07, green: 0.07, blue: 0.08)
    static let accentHover = Color(red: 0.18, green: 0.18, blue: 0.20)
    static let accentContrast = Color.white

    static let tabActiveBg = Color(red: 0.07, green: 0.07, blue: 0.08)
    static let tabActiveText = Color.white

    static let greenText = Color(red: 0.09, green: 0.55, blue: 0.24)
    static let greenBg = Color(red: 0.94, green: 0.98, blue: 0.94)
    static let greenBorder = Color(red: 0.80, green: 0.92, blue: 0.82)

    static let redText = Color(red: 0.85, green: 0.18, blue: 0.18)
    static let redBg = Color(red: 0.99, green: 0.94, blue: 0.94)
    static let redBorder = Color(red: 0.95, green: 0.80, blue: 0.80)

    static let terminalBg = Color(red: 0.06, green: 0.07, blue: 0.09)
    static let terminalText = Color(red: 0.92, green: 0.93, blue: 0.95)
}

// MARK: - Main Application View
struct ContentView: View {
    @State private var selectedTab: NavigationTab = .overview

    // Deployment State
    @State private var destinations: [EFIDestination] = []
    @State private var selectedDestination: EFIDestination?
    private let appVersion: String = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "2.3.2"
    #if MTK_AWDL_BETA
    private let isAwdlBeta: Bool = true
    #else
    private let isAwdlBeta: Bool = false
    #endif

    @State private var selectedFlavor: DriverFlavor = .tahoe
    @State private var includeBluetooth: Bool = true
    @State private var autoConfig: Bool = true
    @State private var backupPlist: Bool = true

    // Console & Operation State
    @State private var logs: [String] = []
    @State private var isInstalling: Bool = false
    @State private var installSuccess: Bool? = nil
    @State private var isExportingBootLogs: Bool = false
    @State private var bootLogsExportMessage: String = ""
    @State private var lastExportedURL: URL? = nil

    // Live Telemetry & Background Scan State
    @State private var driverStatus: DriverStatus?
    @State private var hasAuxKCConflict: Bool = false
    @State private var isRefreshingDestinations: Bool = false
    @State private var isCheckingStatus: Bool = false
    @State private var currentSSID: String = "Scanning..."
    @State private var currentRate: String = "-- Mbps"
    @State private var currentRSSI: String = "-- dBm"
    @State private var currentChannel: String = "--"
    @State private var currentNSS: String = "2x2 NSS"

    // Update Checker State
    @State private var isCheckingUpdate: Bool = false
    @State private var updateStatusMessage: String = "Click 'Check for updates' to verify latest release on GitHub."
    @State private var latestReleaseURL: URL? = nil
    @State private var updateAvailable: Bool = false
    @State private var latestTagFound: String = ""

    let timer = Timer.publish(every: 3, on: .main, in: .common).autoconnect()

    var body: some View {
        HStack(spacing: 0) {
            // MARK: - Left Sidebar (Monochrome Swiss Modern)
            sidebarView
                .frame(width: 240)
                .background(ThemeColors.sidebarBg)

            Rectangle()
                .fill(ThemeColors.sidebarBorder)
                .frame(width: 1)

            // MARK: - Right Main Content Canvas
            ScrollView {
                VStack(alignment: .leading, spacing: 24) {
                    switch selectedTab {
                    case .overview:
                        overviewView
                    case .deploy:
                        deployView
                    case .bootDiagnostics:
                        bootDiagnosticsView
                    case .console:
                        consoleView
                    case .updates:
                        updatesView
                    case .recovery:
                        recoveryView
                    }
                }
                .padding(32)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(ThemeColors.canvasBg)
        }
        .onAppear {
            refreshDestinations()
            refreshAuxKCConflict()
            refreshTelemetry()
        }
        .onReceive(timer) { _ in
            refreshTelemetry()
        }
    }

    // MARK: - Sidebar View
    private var sidebarView: some View {
        VStack(alignment: .leading, spacing: 0) {
            // Brand & App Icon Header
            HStack(spacing: 12) {
                Image(nsImage: NSApp.applicationIconImage)
                    .resizable()
                    .interpolation(.none) // Pixel art crisp scaling
                    .frame(width: 40, height: 40)
                    .cornerRadius(8)
                    .overlay(RoundedRectangle(cornerRadius: 8).stroke(ThemeColors.cardBorder, lineWidth: 1))

                VStack(alignment: .leading, spacing: 3) {
                    HStack(spacing: 6) {
                        Text("AirportMtk")
                            .font(.system(size: 16, weight: .bold))
                            .foregroundColor(ThemeColors.textPrimary)

                        Text("v\(appVersion)")
                            .font(.system(size: 10, weight: .bold))
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(ThemeColors.accentBlack)
                            .foregroundColor(ThemeColors.accentContrast)
                            .cornerRadius(4)
                    }

                    Text(isAwdlBeta ? "All 3: Wi-Fi + BT + AWDL" : "Wi-Fi 6 Driver Suite")
                        .font(.system(size: 11, weight: .medium))
                        .foregroundColor(ThemeColors.textSecondary)
                }
            }
            .padding(.horizontal, 18)
            .padding(.top, 24)
            .padding(.bottom, 22)

            Rectangle()
                .fill(ThemeColors.sidebarBorder)
                .frame(height: 1)
                .padding(.horizontal, 16)
                .padding(.bottom, 16)

            // Navigation Items
            VStack(spacing: 4) {
                ForEach(NavigationTab.allCases) { tab in
                    Button(action: {
                        selectedTab = tab
                    }) {
                        HStack(spacing: 10) {
                            Image(systemName: tab.icon)
                                .font(.system(size: 13, weight: selectedTab == tab ? .semibold : .regular))
                                .frame(width: 20, alignment: .center)
                                .foregroundColor(selectedTab == tab ? ThemeColors.tabActiveText : ThemeColors.textSecondary)

                            Text(tab.rawValue)
                                .font(.system(size: 13, weight: selectedTab == tab ? .semibold : .medium))
                                .foregroundColor(selectedTab == tab ? ThemeColors.tabActiveText : ThemeColors.textPrimary)

                            Spacer()
                        }
                        .padding(.horizontal, 12)
                        .padding(.vertical, 8)
                        .background(
                            selectedTab == tab ?
                                RoundedRectangle(cornerRadius: 8).fill(ThemeColors.tabActiveBg) :
                                RoundedRectangle(cornerRadius: 8).fill(Color.clear)
                        )
                    }
                    .buttonStyle(PlainButtonStyle())
                }
            }
            .padding(.horizontal, 12)

            Spacer()

            // Sidebar Footer Card
            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text("AirportMtkWlan")
                        .font(.system(size: 11, weight: .bold))
                        .foregroundColor(ThemeColors.textPrimary)
                    Spacer()
                    Text("Darwin 25.x / 24.x")
                        .font(.system(size: 10, weight: .regular))
                        .foregroundColor(ThemeColors.textMuted)
                }

                HStack(spacing: 8) {
                    Button("GitHub") {
                        if let url = URL(string: "https://github.com/Arxusion/AirportMtkWlan") {
                            NSWorkspace.shared.open(url)
                        }
                    }
                    .font(.system(size: 11, weight: .medium))
                    .foregroundColor(ThemeColors.textPrimary)
                    .buttonStyle(PlainButtonStyle())

                    Text("·").foregroundColor(ThemeColors.textMuted)

                    Button("OpenCore") {
                        if let url = URL(string: "https://dortania.github.io/OpenCore-Install-Guide/") {
                            NSWorkspace.shared.open(url)
                        }
                    }
                    .font(.system(size: 11, weight: .medium))
                    .foregroundColor(ThemeColors.textPrimary)
                    .buttonStyle(PlainButtonStyle())

                    Text("·").foregroundColor(ThemeColors.textMuted)

                    Button("Releases") {
                        if let url = URL(string: "https://github.com/Arxusion/AirportMtkWlan/releases") {
                            NSWorkspace.shared.open(url)
                        }
                    }
                    .font(.system(size: 11, weight: .medium))
                    .foregroundColor(ThemeColors.textPrimary)
                    .buttonStyle(PlainButtonStyle())
                }
            }
            .padding(14)
            .background(ThemeColors.cardBg)
            .cornerRadius(10)
            .overlay(RoundedRectangle(cornerRadius: 10).stroke(ThemeColors.cardBorder, lineWidth: 1))
            .padding(.horizontal, 14)
            .padding(.bottom, 20)
        }
    }

    // MARK: - Tab 1: Overview View
    private var overviewView: some View {
        VStack(alignment: .leading, spacing: 20) {
            headerText(
                title: "Hardware & Driver Overview",
                subtitle: isAwdlBeta
                    ? "All-in-One Beta Suite: MediaTek MT7921/MT7922 Wi-Fi 6 + Experimental AWDL/AirDrop + Bluetooth Firmware & Patcher. For daily stable Wi-Fi alone, use the Wi-Fi Only edition."
                    : "Stable Wi-Fi 6 driver suite for MediaTek MT7921 / RZ608 / MT7922 / RZ616 PCIe adapters (Wi-Fi Only edition; AWDL disabled for reliability, Bluetooth untouched)."
            )

            // System Hardware Architecture Specs
            VStack(spacing: 8) {
                specRow(label: "HOST SYSTEM", value: "macOS \(ProcessInfo.processInfo.operatingSystemVersionString) (\(EFIManager.shared.sysctlString("hw.model")))")
                specRow(label: "PROCESSOR", value: EFIManager.shared.sysctlString("machdep.cpu.brand_string"))
                specRow(label: "WI-FI CHIPSET", value: "MediaTek MT7921 / MT7921K (RZ608) / MT7922 (RZ616)")
                specRow(label: "RELEASE MODE", value: isAwdlBeta ? "All 3 Beta (Wi-Fi 6 + Bluetooth + Experimental AWDL/AirDrop)" : "Wi-Fi Only Stable (AWDL Disabled · Bluetooth Untouched)")
                specRow(label: "TARGET OPENCORE", value: selectedDestination?.displayName ?? "Auto-detecting EFI...")
                specRow(label: "DRIVER BUNDLE", value: isAwdlBeta ? "AirportMtkWlan + AirportMtkBt v\(appVersion) (Tahoe / Sequoia / SimpleMtkWlan)" : "AirportMtkWlan v\(appVersion) (Tahoe / Sequoia / SimpleMtkWlan)")
                specRow(
                    label: "KERNEL STATUS",
                    value: (driverStatus?.isLoaded ?? false)
                        ? "LOADED (\(driverStatus?.kextIdentifier ?? "MtkWlan") v\(driverStatus?.loadedVersion ?? "?"))"
                        : "Not Loaded in Active Kernel (Deploy to EFI & Reboot)",
                    isHighlight: (driverStatus?.isLoaded ?? false)
                )
                if isAwdlBeta || (driverStatus?.btPatcherLoaded ?? false) || (driverStatus?.btFwLoaded ?? false) || (driverStatus?.awdlActive ?? false) {
                    specRow(
                        label: "BT & AWDL STATUS",
                        value: "BT Patcher: \((driverStatus?.btPatcherLoaded ?? false) ? "v\(driverStatus?.btPatcherVersion ?? "Loaded")" : "Not Loaded") · BT FW: \((driverStatus?.btFwLoaded ?? false) ? "v\(driverStatus?.btFwVersion ?? "Loaded")" : "Not Loaded") · awdl0: \((driverStatus?.awdlActive ?? false) ? "Active" : "Inactive")",
                        isHighlight: (driverStatus?.btPatcherLoaded ?? false) && (driverStatus?.btFwLoaded ?? false)
                    )
                }
            }

            if hasAuxKCConflict {
                HStack(spacing: 12) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundColor(ThemeColors.redText)
                    Text("Conflicting MediaTek Wi-Fi kext detected in /Library/Extensions (AuxKC). Purge before rebooting.")
                        .font(.system(size: 12, weight: .medium))
                        .foregroundColor(ThemeColors.redText)
                    Spacer()
                    Button("Purge /Library/Extensions Conflict") {
                        DispatchQueue.global(qos: .userInitiated).async {
                            _ = EFIManager.shared.purgeLibraryExtensionsConflict { line in
                                DispatchQueue.main.async { self.appendLog(line) }
                            }
                            let remaining = EFIManager.shared.hasLibraryExtensionsConflict()
                            DispatchQueue.main.async {
                                self.hasAuxKCConflict = remaining
                            }
                        }
                    }
                    .buttonStyle(DestructiveOutlineButtonStyle())
                }
                .padding(14)
                .background(ThemeColors.redBg)
                .cornerRadius(10)
                .overlay(RoundedRectangle(cornerRadius: 10).stroke(ThemeColors.redBorder, lineWidth: 1))
            }

            // Quick Deployment & Diagnostics Action Bar
            HStack(spacing: 14) {
                HStack(spacing: 10) {
                    Image(systemName: "checkmark.circle.fill")
                        .foregroundColor(ThemeColors.greenText)
                        .font(.system(size: 16))
                    Text(isAwdlBeta
                         ? "All 3 Beta v\(appVersion) ready (Wi-Fi + Bluetooth + AWDL). Capture logs via Boot Diagnostics if needed."
                         : "Wi-Fi Only v\(appVersion) ready for EFI deployment (Tahoe, Sequoia, SimpleMtkWlan).")
                        .font(.system(size: 13, weight: .medium))
                        .foregroundColor(ThemeColors.textPrimary)
                }
                Spacer()

                Button("Grab Logs (Admin)") {
                    selectedTab = .bootDiagnostics
                }
                .buttonStyle(SecondaryOutlineButtonStyle())

                Button(isAwdlBeta ? "Deploy All 3 to EFI" : "Deploy Wi-Fi Kext to EFI") {
                    selectedTab = .deploy
                }
                .buttonStyle(PrimaryBlackButtonStyle())
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 12)
            .background(ThemeColors.cardBg)
            .cornerRadius(10)
            .overlay(RoundedRectangle(cornerRadius: 10).stroke(ThemeColors.cardBorder, lineWidth: 1))

            // Real-Time Wireless Telemetry
            VStack(alignment: .leading, spacing: 12) {
                Text("LIVE WIRELESS TELEMETRY")
                    .font(.system(size: 10, weight: .bold))
                    .tracking(1.2)
                    .foregroundColor(ThemeColors.sectionHeader)

                HStack(spacing: 12) {
                    telemetryCard(title: "SSID", value: currentSSID)
                    telemetryCard(title: "LINK RATE", value: currentRate)
                    telemetryCard(title: "SIGNAL", value: currentRSSI)
                    telemetryCard(title: "CHANNEL", value: currentChannel)
                    telemetryCard(title: "MIMO", value: currentNSS)
                }
            }
            .padding(18)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))
        }
    }

    // MARK: - Tab 2: Deploy Unified Suite
    private var deployView: some View {
        VStack(alignment: .leading, spacing: 20) {
            headerText(
                title: isAwdlBeta ? "Deploy All 3 to EFI (AWDL Beta)" : "Deploy Wi-Fi Only to EFI",
                subtitle: isAwdlBeta
                    ? "Installs AirportMtkWlan (AWDL Beta) + MediaTek Bluetooth Suite (AirportMtkBtFw & AirportMtkBtPatcher for AirDrop/Continuity BLE) or SimpleMtkWlan to your OpenCore EFI."
                    : "Installs Wi-Fi-only AirportMtkWlan (Tahoe/Sequoia) or SimpleMtkWlan to your OpenCore EFI. AWDL and Bluetooth kexts are omitted."
            )

            // Card 1: Target OpenCore EFI
            VStack(alignment: .leading, spacing: 12) {
                Text("TARGET OPENCORE EFI")
                    .font(.system(size: 10, weight: .bold))
                    .tracking(1.2)
                    .foregroundColor(ThemeColors.sectionHeader)

                HStack(spacing: 10) {
                    Picker("", selection: $selectedDestination) {
                        ForEach(destinations) { dst in
                            Text(dst.displayName).tag(Optional(dst))
                        }
                    }
                    .pickerStyle(MenuPickerStyle())

                    Button(action: refreshDestinations) {
                        Image(systemName: "arrow.clockwise")
                    }
                    .buttonStyle(SecondaryOutlineButtonStyle())

                    Button("Mount System EFI") {
                        mountSystemEFI()
                    }
                    .buttonStyle(SecondaryOutlineButtonStyle())

                    Button("Browse...") {
                        browseFolder()
                    }
                    .buttonStyle(SecondaryOutlineButtonStyle())
                }
            }
            .padding(18)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))

            // Card 2: Driver Target & Options
            VStack(alignment: .leading, spacing: 14) {
                Text("DRIVER FLAVOR & DEPLOYMENT OPTIONS")
                    .font(.system(size: 10, weight: .bold))
                    .tracking(1.2)
                    .foregroundColor(ThemeColors.sectionHeader)

                Picker("Driver Flavor", selection: $selectedFlavor) {
                    Text("macOS 26 Tahoe (Kernel 25.x)").tag(DriverFlavor.tahoe)
                    Text("macOS 15 Sequoia (Kernel 24.x)").tag(DriverFlavor.sequoia)
                    Text("Ethernet Legacy (SimpleMtkWlan)").tag(DriverFlavor.ethernet)
                }
                .pickerStyle(SegmentedPickerStyle())

                VStack(alignment: .leading, spacing: 10) {
                    if isAwdlBeta && selectedFlavor != .ethernet {
                        Toggle("Install MediaTek Bluetooth Suite (AirportMtkBtFw & AirportMtkBtPatcher; disables conflicting BlueToolFixup / Intel / Brcm BT kexts)", isOn: $includeBluetooth)
                            .font(.system(size: 12, weight: .medium))
                    }
                    Toggle("Auto-configure OpenCore config.plist (Inject driver entries & DisableIoMapper quirk)", isOn: $autoConfig)
                        .font(.system(size: 12, weight: .medium))
                    Toggle("Backup existing config.plist before making modifications (saved as config.plist.backup-*)", isOn: $backupPlist)
                        .font(.system(size: 12, weight: .medium))
                }
                .padding(.top, 4)
            }
            .padding(18)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))

            // Big Deploy Action Button (High Contrast Stark Black)
            Button(action: performInstallation) {
                HStack(spacing: 10) {
                    if isInstalling {
                        ProgressView()
                            .scaleEffect(0.8)
                            .progressViewStyle(CircularProgressViewStyle(tint: .white))
                    } else {
                        Image(systemName: "arrow.down.circle.fill")
                            .font(.system(size: 16, weight: .bold))
                    }
                    Text(isInstalling
                        ? "Deploying Drivers to OpenCore EFI..."
                        : (isAwdlBeta && includeBluetooth && selectedFlavor != .ethernet
                            ? "Deploy All 3 (Wi-Fi + BT + AWDL Beta) to EFI"
                            : (isAwdlBeta ? "Deploy AWDL Beta Wi-Fi Kext to EFI" : "Deploy Wi-Fi-Only Kext to EFI")))
                        .font(.system(size: 14, weight: .semibold))
                }
                .frame(maxWidth: .infinity)
                .padding(.vertical, 14)
                .background(isInstalling ? ThemeColors.accentBlack.opacity(0.7) : ThemeColors.accentBlack)
                .foregroundColor(ThemeColors.accentContrast)
                .cornerRadius(10)
            }
            .buttonStyle(PlainButtonStyle())
            .disabled(isInstalling || selectedDestination == nil)

            // Success Confirmation Banner
            if installSuccess == true {
                HStack(spacing: 10) {
                    Image(systemName: "checkmark.circle.fill")
                        .foregroundColor(ThemeColors.greenText)
                        .font(.system(size: 16))
                    Text(isAwdlBeta && includeBluetooth && selectedFlavor != .ethernet
                        ? "All 3 (Wi-Fi + Bluetooth + AWDL Beta) deployment completed! Reboot your Mac to load the updated kexts."
                        : "Wi-Fi driver deployment completed! Reboot your Mac to load the updated kext.")
                        .font(.system(size: 13, weight: .medium))
                        .foregroundColor(ThemeColors.textPrimary)
                    Spacer()
                }
                .padding(14)
                .background(ThemeColors.greenBg)
                .cornerRadius(10)
                .overlay(RoundedRectangle(cornerRadius: 10).stroke(ThemeColors.greenBorder, lineWidth: 1))
            }

            // Real-Time Live Deployment Console Stream
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Text("DEPLOYMENT REAL-TIME CONSOLE")
                        .font(.system(size: 10, weight: .bold))
                        .tracking(1.2)
                        .foregroundColor(ThemeColors.sectionHeader)
                    Spacer()
                    Button("View Full Console Tab") {
                        selectedTab = .console
                    }
                    .font(.system(size: 11, weight: .medium))
                    .foregroundColor(ThemeColors.textPrimary)
                    .buttonStyle(PlainButtonStyle())
                }

                ScrollView {
                    VStack(alignment: .leading, spacing: 3) {
                        if logs.isEmpty {
                            Text("Ready. Select your EFI and click Deploy to stream activity.")
                                .font(.system(size: 11, design: .monospaced))
                                .foregroundColor(Color.gray)
                        } else {
                            ForEach(logs.suffix(14), id: \.self) { log in
                                Text(log)
                                    .font(.system(size: 11, design: .monospaced))
                                    .foregroundColor(log.contains("ERROR") ? Color.red : (log.contains("SUCCESS") ? Color.green : Color.white.opacity(0.92)))
                            }
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(12)
                }
                .frame(height: 150)
                .background(ThemeColors.terminalBg)
                .cornerRadius(10)
            }
            .padding(18)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))
        }
    }

    // MARK: - Tab 3: Boot Diagnostics & Log Collector (Last 3 Boots)
    private var bootDiagnosticsView: some View {
        VStack(alignment: .leading, spacing: 20) {
            headerText(
                title: "Boot Diagnostics & Multi-Boot Log Collector",
                subtitle: "Diagnose kernel panics, kext loading errors (such as module start pointer faults), and sleep/wake hangs across multiple boot cycles."
            )

            // Card 1: Last 3 Boots Collector (Featured)
            VStack(alignment: .leading, spacing: 14) {
                HStack {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("LAST 3 BOOT CYCLES DIAGNOSTIC DUMP")
                            .font(.system(size: 10, weight: .bold))
                            .tracking(1.2)
                            .foregroundColor(ThemeColors.sectionHeader)
                        Text("Extracts kernel telemetry, kext manager loads & errors, panic reports, and OpenCore boot logs across Current Boot (0), Previous Boot (-1), and Prior Boot (-2).")
                            .font(.system(size: 12, weight: .regular))
                            .foregroundColor(ThemeColors.textSecondary)
                    }
                    Spacer()
                }

                HStack(spacing: 12) {
                    Button(action: collectFullAdminLogs) {
                        HStack(spacing: 8) {
                            if isExportingBootLogs {
                                ProgressView()
                                    .scaleEffect(0.7)
                                    .progressViewStyle(CircularProgressViewStyle(tint: .white))
                            } else {
                                Image(systemName: "arrow.down.doc.fill")
                            }
                            Text(isExportingBootLogs ? "Grabbing Diagnostic Logs..." : "Grab Full Logs (Admin · Recommended)")
                                .font(.system(size: 13, weight: .semibold))
                        }
                        .padding(.horizontal, 16)
                        .padding(.vertical, 10)
                        .background(ThemeColors.accentBlack)
                        .foregroundColor(ThemeColors.accentContrast)
                        .cornerRadius(8)
                    }
                    .buttonStyle(PlainButtonStyle())
                    .disabled(isExportingBootLogs)

                    Button("Export Without Admin Prompt") {
                        exportLast3Boots()
                    }
                    .buttonStyle(SecondaryOutlineButtonStyle())
                    .disabled(isExportingBootLogs)

                    Button("Open GitHub Issues") {
                        if let url = URL(string: "https://github.com/Arxusion/AirportMtkWlan/issues") {
                            NSWorkspace.shared.open(url)
                        }
                    }
                    .buttonStyle(SecondaryOutlineButtonStyle())

                    if let url = lastExportedURL {
                        Button("Reveal in Finder") {
                            NSWorkspace.shared.activateFileViewerSelecting([url])
                        }
                        .buttonStyle(SecondaryOutlineButtonStyle())
                    }
                }

                if !bootLogsExportMessage.isEmpty {
                    Text(bootLogsExportMessage)
                        .font(.system(size: 11, design: .monospaced))
                        .foregroundColor(bootLogsExportMessage.contains("ERROR") ? ThemeColors.redText : ThemeColors.greenText)
                        .padding(10)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .background(bootLogsExportMessage.contains("ERROR") ? ThemeColors.redBg : ThemeColors.greenBg)
                        .cornerRadius(8)
                }
            }
            .padding(20)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))

            // Card 2: Full System & Wi-Fi Diagnostic Bundle
            VStack(alignment: .leading, spacing: 14) {
                Text("FULL SYSTEM & WI-FI HARDWARE DIAGNOSTIC SUITE")
                    .font(.system(size: 10, weight: .bold))
                    .tracking(1.2)
                    .foregroundColor(ThemeColors.sectionHeader)

                Text("Gathers IORegistry device trees, PCIe link negotiated speeds, network interfaces, power states, dmesg, and sanitized OpenCore configuration.")
                    .font(.system(size: 12, weight: .regular))
                    .foregroundColor(ThemeColors.textSecondary)

                HStack(spacing: 12) {
                    Button("Grab Full Diagnostic Archive to Desktop") {
                        collectStandardLogs()
                    }
                    .buttonStyle(SecondaryOutlineButtonStyle())
                }
            }
            .padding(20)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))
        }
    }

    // MARK: - Tab 4: Console Stream View
    private var consoleView: some View {
        VStack(alignment: .leading, spacing: 18) {
            HStack {
                headerText(
                    title: "Live Console Stream",
                    subtitle: "Real-time console stream of EFI scans, driver injection, verification, and diagnostics."
                )
                Spacer()

                Button("Clear") {
                    logs.removeAll()
                }
                .buttonStyle(SecondaryOutlineButtonStyle())

                Button("Copy All") {
                    let pasteboard = NSPasteboard.general
                    pasteboard.clearContents()
                    pasteboard.setString(logs.joined(separator: "\n"), forType: .string)
                }
                .buttonStyle(SecondaryOutlineButtonStyle())
            }

            ScrollView {
                VStack(alignment: .leading, spacing: 4) {
                    if logs.isEmpty {
                        Text("No logs recorded in this session. Run deployment or diagnostics to stream.")
                            .font(.system(size: 12, design: .monospaced))
                            .foregroundColor(Color.gray)
                    } else {
                        ForEach(logs, id: \.self) { log in
                            Text(log)
                                .font(.system(size: 11, design: .monospaced))
                                .foregroundColor(log.contains("ERROR") ? Color.red : (log.contains("SUCCESS") ? Color.green : (log.contains("WARN") ? Color.yellow : Color.white.opacity(0.92))))
                        }
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(16)
            }
            .frame(maxWidth: .infinity)
            .frame(height: 440)
            .background(ThemeColors.terminalBg)
            .cornerRadius(10)
        }
    }

    // MARK: - Tab 5: Updates View
    private var updatesView: some View {
        VStack(alignment: .leading, spacing: 20) {
            headerText(
                title: "Software Updates",
                subtitle: "Check for the newest AirportMtkWlan driver suite and installer releases on GitHub."
            )

            VStack(alignment: .leading, spacing: 16) {
                HStack {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("CURRENT INSTALLED DRIVER SUITE")
                            .font(.system(size: 10, weight: .bold))
                            .tracking(1.2)
                            .foregroundColor(ThemeColors.sectionHeader)
                        Text("AirportMtkWlan v\(appVersion) (\(isAwdlBeta ? "All 3: Wi-Fi + BT + AWDL Beta" : "Wi-Fi Only Release"))")
                            .font(.system(size: 15, weight: .semibold))
                            .foregroundColor(ThemeColors.textPrimary)
                    }
                    Spacer()

                    Button(action: checkForUpdates) {
                        HStack(spacing: 8) {
                            if isCheckingUpdate {
                                ProgressView()
                                    .scaleEffect(0.7)
                                    .progressViewStyle(CircularProgressViewStyle(tint: .white))
                            } else {
                                Image(systemName: "arrow.triangle.2.circlepath")
                            }
                            Text(isCheckingUpdate ? "Checking..." : "Check for updates")
                                .font(.system(size: 13, weight: .semibold))
                        }
                        .padding(.horizontal, 16)
                        .padding(.vertical, 8)
                        .background(ThemeColors.accentBlack)
                        .foregroundColor(ThemeColors.accentContrast)
                        .cornerRadius(8)
                    }
                    .buttonStyle(PlainButtonStyle())
                    .disabled(isCheckingUpdate)
                }

                Divider()

                VStack(alignment: .leading, spacing: 8) {
                    Text(updateStatusMessage)
                        .font(.system(size: 13, weight: .regular))
                        .foregroundColor(ThemeColors.textPrimary)

                    if let url = latestReleaseURL {
                        Button("Open GitHub Release Page (\(latestTagFound))") {
                            NSWorkspace.shared.open(url)
                        }
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundColor(ThemeColors.textPrimary)
                        .buttonStyle(SecondaryOutlineButtonStyle())
                    }
                }
            }
            .padding(22)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))
        }
    }

    // MARK: - Tab 6: Recovery & EFI Backup
    private var recoveryView: some View {
        VStack(alignment: .leading, spacing: 20) {
            headerText(
                title: "Recovery & OpenCore Maintenance",
                subtitle: "Restore previous config.plist backups or safely remove driver kexts from EFI."
            )

            // Revert config.plist
            VStack(alignment: .leading, spacing: 12) {
                Text("RESTORE CONFIG.PLIST FROM BACKUP")
                    .font(.system(size: 10, weight: .bold))
                    .tracking(1.2)
                    .foregroundColor(ThemeColors.sectionHeader)
                Text("Restores the most recent config.plist.backup-* created before the driver deployment.")
                    .font(.system(size: 12, weight: .regular))
                    .foregroundColor(ThemeColors.textSecondary)

                Button("Revert to Most Recent Backup") {
                    revertBackup()
                }
                .buttonStyle(SecondaryOutlineButtonStyle())
            }
            .padding(18)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))

            // Uninstall Driver
            VStack(alignment: .leading, spacing: 12) {
                Text("UNINSTALL DRIVER SUITE")
                    .font(.system(size: 10, weight: .bold))
                    .tracking(1.2)
                    .foregroundColor(ThemeColors.redText)
                Text("Safely removes AirportMtkWlan.kext / SimpleMtkWlan.kext (and any legacy BT kexts) from your target OpenCore EFI and disables them in config.plist.")
                    .font(.system(size: 12, weight: .regular))
                    .foregroundColor(ThemeColors.textSecondary)

                Button("Uninstall Driver Suite from EFI") {
                    uninstallDriver()
                }
                .foregroundColor(ThemeColors.redText)
                .buttonStyle(DestructiveOutlineButtonStyle())
            }
            .padding(18)
            .background(ThemeColors.cardBg)
            .cornerRadius(12)
            .overlay(RoundedRectangle(cornerRadius: 12).stroke(ThemeColors.cardBorder, lineWidth: 1))
        }
    }

    // MARK: - Helper UI Components
    private func headerText(title: String, subtitle: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(title)
                .font(.system(size: 24, weight: .bold))
                .foregroundColor(ThemeColors.textPrimary)
            Text(subtitle)
                .font(.system(size: 13, weight: .regular))
                .foregroundColor(ThemeColors.textSecondary)
        }
    }

    private func specRow(label: String, value: String, isHighlight: Bool = false) -> some View {
        HStack {
            Text(label)
                .font(.system(size: 10, weight: .bold))
                .tracking(1.0)
                .foregroundColor(ThemeColors.sectionHeader)
                .frame(width: 160, alignment: .leading)
            Text(value)
                .font(.system(size: 12, weight: .medium))
                .foregroundColor(isHighlight ? ThemeColors.greenText : ThemeColors.textPrimary)
            Spacer()
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(ThemeColors.cardBg)
        .cornerRadius(8)
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(ThemeColors.cardBorder, lineWidth: 1))
    }

    private func telemetryCard(title: String, value: String) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(title)
                .font(.system(size: 9, weight: .bold))
                .foregroundColor(ThemeColors.textSecondary)
            Text(value)
                .font(.system(size: 13, weight: .bold))
                .foregroundColor(ThemeColors.textPrimary)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(12)
        .background(ThemeColors.secondaryBg)
        .cornerRadius(8)
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(ThemeColors.cardBorderSubtle, lineWidth: 1))
    }

    // MARK: - Operations & Actions
    private func appendLog(_ message: String) {
        let df = DateFormatter()
        df.dateFormat = "HH:mm:ss"
        let timestamp = df.string(from: Date())
        logs.append("[\(timestamp)] \(message)")
    }

    private func refreshAuxKCConflict() {
        DispatchQueue.global(qos: .utility).async {
            let conflict = EFIManager.shared.hasLibraryExtensionsConflict()
            DispatchQueue.main.async {
                self.hasAuxKCConflict = conflict
            }
        }
    }

    private func refreshDestinations() {
        guard !isRefreshingDestinations else { return }
        isRefreshingDestinations = true
        DispatchQueue.global(qos: .userInitiated).async {
            let scanned = EFIManager.shared.scanDestinations()
            DispatchQueue.main.async {
                self.destinations = scanned
                if let current = self.selectedDestination, scanned.contains(current) {
                    // Keep valid user selection
                } else {
                    self.selectedDestination = scanned.first
                }
                self.isRefreshingDestinations = false
            }
        }
    }

    private func refreshTelemetry() {
        guard !isCheckingStatus else { return }
        isCheckingStatus = true

        DispatchQueue.global(qos: .utility).async {
            let status = EFIManager.shared.checkLoadedDriver()
            guard let iface = CWWiFiClient.shared().interface() else {
                DispatchQueue.main.async {
                    self.driverStatus = status
                    self.currentSSID = status.isLoaded ? "No Interface" : "Driver Inactive"
                    self.currentRate = "-- Mbps"
                    self.currentRSSI = "-- dBm"
                    self.currentChannel = "--"
                    self.currentNSS = "--"
                    self.isCheckingStatus = false
                }
                return
            }

            let power = iface.powerOn()
            let rssi = iface.rssiValue()
            let rate = iface.transmitRate()
            let chanObj = iface.wlanChannel()
            let phyMode = iface.activePHYMode()
            let isAssociated = (rssi != 0 || rate > 0 || chanObj != nil)

            let ssid: String
            if !power {
                ssid = "Wi-Fi Off"
            } else if let s = iface.ssid(), !s.isEmpty {
                ssid = s
            } else if isAssociated {
                ssid = "Connected (SSID Redacted)"
            } else {
                ssid = "Not Connected"
            }

            let rateStr = rate > 0 ? "\(Int(rate.rounded())) Mbps" : "-- Mbps"
            let rssiStr = rssi != 0 ? "\(rssi) dBm" : "-- dBm"

            let chanStr: String
            if let ch = chanObj {
                let bw: String
                switch ch.channelWidth {
                case .width160MHz: bw = "160MHz"
                case .width80MHz: bw = "80MHz"
                case .width40MHz: bw = "40MHz"
                case .width20MHz: bw = "20MHz"
                default: bw = ""
                }
                chanStr = bw.isEmpty ? "ch \(ch.channelNumber)" : "ch \(ch.channelNumber) (\(bw))"
            } else {
                chanStr = "--"
            }

            let phyStr: String
            switch phyMode {
            case .mode11ax: phyStr = "2x2 HE (ax)"
            case .mode11ac: phyStr = "2x2 VHT (ac)"
            case .mode11n:  phyStr = "2x2 HT (n)"
            case .mode11a:  phyStr = "802.11a"
            case .mode11g:  phyStr = "802.11g"
            case .mode11b:  phyStr = "802.11b"
            default:        phyStr = power ? "2x2 (Idle)" : "Off"
            }

            DispatchQueue.main.async {
                self.driverStatus = status
                self.currentSSID = ssid
                self.currentRate = rateStr
                self.currentRSSI = rssiStr
                self.currentChannel = chanStr
                self.currentNSS = phyStr
                self.isCheckingStatus = false
            }
        }
    }

    private func performInstallation() {
        guard let dst = selectedDestination else { return }
        isInstalling = true
        installSuccess = nil
        let deployBt = isAwdlBeta && selectedFlavor != .ethernet && includeBluetooth
        appendLog(deployBt
            ? "Initiating AWDL Beta Wi-Fi + Bluetooth installation (\(selectedFlavor.kextName) + AirportMtkBtFw + AirportMtkBtPatcher)..."
            : "Initiating Wi-Fi driver installation (\(selectedFlavor.kextName), Bluetooth untouched)...")

        DispatchQueue.global(qos: .userInitiated).async {
            let success = EFIManager.shared.install(
                flavor: self.selectedFlavor,
                destination: dst,
                installBluetooth: deployBt,
                autoConfig: self.autoConfig,
                backupPlist: self.backupPlist
            ) { logLine in
                DispatchQueue.main.async {
                    self.appendLog(logLine)
                }
            }

            DispatchQueue.main.async {
                self.isInstalling = false
                self.installSuccess = success
                self.refreshTelemetry()
                self.refreshAuxKCConflict()
            }
        }
    }

    private func mountSystemEFI() {
        let preferred = selectedDestination
        appendLog(preferred != nil && !(preferred!.isMounted)
            ? "Attempting to mount selected EFI (\(preferred!.diskIdentifier ?? "EFI"))..."
            : "Scanning and mounting unmounted EFI partitions...")
        DispatchQueue.global(qos: .userInitiated).async {
            let mounted = EFIManager.shared.mountUnmountedEFIs(preferred: preferred)
            let scanned = EFIManager.shared.scanDestinations()
            DispatchQueue.main.async {
                self.destinations = scanned
                if !mounted.isEmpty {
                    let desc = mounted.map { "\($0.id) -> \($0.mountPoint)" }.joined(separator: ", ")
                    self.appendLog("SUCCESS: Mounted EFI (\(desc))")
                    if let firstMount = mounted.first?.mountPoint,
                       let match = scanned.first(where: { $0.id == firstMount || $0.ocPath.hasPrefix(firstMount) }) {
                        self.selectedDestination = match
                    } else if self.selectedDestination == nil || !scanned.contains(self.selectedDestination!) {
                        self.selectedDestination = scanned.first
                    }
                } else {
                    if self.selectedDestination == nil || !scanned.contains(self.selectedDestination!) {
                        self.selectedDestination = scanned.first
                    }
                    self.appendLog("No new unmounted EFI partitions could be mounted (already mounted or cancelled).")
                }
            }
        }
    }

    private func browseFolder() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        panel.prompt = "Select OpenCore Folder"
        if panel.runModal() == .OK, let url = panel.url {
            if let resolved = EFIManager.shared.resolveCustomPath(url.path) {
                destinations.append(resolved)
                selectedDestination = resolved
                appendLog("Added custom EFI destination: \(resolved.displayName)")
            } else {
                appendLog("ERROR: Selected directory is not a valid OpenCore root (missing config.plist).")
            }
        }
    }

    private func collectFullAdminLogs() {
        isExportingBootLogs = true
        bootLogsExportMessage = "Collecting full diagnostic logs with admin privileges (dmesg, wdutil, EFI, last 3 boots)..."
        appendLog("Starting full diagnostic log grab (admin privileges requested)...")

        let desktop = FileManager.default.urls(for: .desktopDirectory, in: .userDomainMask).first ?? URL(fileURLWithPath: "/tmp")
        let df = DateFormatter()
        df.dateFormat = "yyyyMMdd-HHmmss"
        let outURL = desktop.appendingPathComponent("AirportMtkWlan-Logs-\(df.string(from: Date())).tar.gz")

        DispatchQueue.global(qos: .userInitiated).async {
            let res = EFIManager.shared.collectDiagnosticLogs(
                privileged: true,
                sessionLogs: self.logs,
                outputURL: outURL,
                last3Boots: true
            ) { line in
                DispatchQueue.main.async {
                    self.appendLog(line)
                }
            }

            DispatchQueue.main.async {
                self.isExportingBootLogs = false
                if res.success, let url = res.archiveURL {
                    self.lastExportedURL = url
                    self.bootLogsExportMessage = "SUCCESS: Saved \(url.lastPathComponent)\n" + res.summaryText.components(separatedBy: .newlines).prefix(18).joined(separator: "\n")
                    self.appendLog("SUCCESS: Full diagnostic archive archived at \(url.path)")
                    NSWorkspace.shared.activateFileViewerSelecting([url])
                } else {
                    self.bootLogsExportMessage = "ERROR: Full log grab failed: \(res.message)"
                    self.appendLog("ERROR: Full log grab failed: \(res.message)")
                }
            }
        }
    }

    private func exportLast3Boots() {
        isExportingBootLogs = true
        bootLogsExportMessage = "Extracting multi-boot logs (Current + Last 2 boots)..."
        appendLog("Starting extraction of Last 3 Boot Logs...")

        let desktop = FileManager.default.urls(for: .desktopDirectory, in: .userDomainMask).first ?? URL(fileURLWithPath: "/tmp")
        let df = DateFormatter()
        df.dateFormat = "yyyyMMdd-HHmmss"
        let outURL = desktop.appendingPathComponent("AirportMtk-Last3Boots-Logs-\(df.string(from: Date())).tar.gz")

        DispatchQueue.global(qos: .userInitiated).async {
            let res = EFIManager.shared.collectDiagnosticLogs(
                privileged: false,
                sessionLogs: self.logs,
                outputURL: outURL,
                last3Boots: true
            ) { line in
                DispatchQueue.main.async {
                    self.appendLog(line)
                }
            }

            DispatchQueue.main.async {
                self.isExportingBootLogs = false
                if res.success, let url = res.archiveURL {
                    self.lastExportedURL = url
                    self.bootLogsExportMessage = "SUCCESS: Last 3 boot logs saved to \(url.lastPathComponent)"
                    self.appendLog("SUCCESS: Last 3 boot logs archived at \(url.path)")
                    NSWorkspace.shared.activateFileViewerSelecting([url])
                } else {
                    self.bootLogsExportMessage = "ERROR: Multi-boot extraction failed: \(res.message)"
                    self.appendLog("ERROR: Multi-boot extraction failed: \(res.message)")
                }
            }
        }
    }

    private func collectStandardLogs() {
        appendLog("Collecting standard diagnostic bundle...")
        let desktop = FileManager.default.urls(for: .desktopDirectory, in: .userDomainMask).first ?? URL(fileURLWithPath: "/tmp")
        let df = DateFormatter()
        df.dateFormat = "yyyyMMdd-HHmmss"
        let outURL = desktop.appendingPathComponent("mtk-diagnostics-\(df.string(from: Date())).tar.gz")
        DispatchQueue.global(qos: .userInitiated).async {
            let res = EFIManager.shared.collectDiagnosticLogs(
                privileged: false,
                sessionLogs: self.logs,
                outputURL: outURL,
                last3Boots: false
            ) { line in
                DispatchQueue.main.async {
                    self.appendLog(line)
                }
            }
            DispatchQueue.main.async {
                if res.success, let url = res.archiveURL {
                    self.lastExportedURL = url
                    self.appendLog("SUCCESS: Diagnostics saved to \(url.path)")
                    NSWorkspace.shared.activateFileViewerSelecting([url])
                } else {
                    self.appendLog("ERROR: Diagnostic collection failed: \(res.message)")
                }
            }
        }
    }

    private func parseSemver(_ raw: String) -> (nums: [Int], pre: String) {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        let noV = trimmed.hasPrefix("v") || trimmed.hasPrefix("V") ? String(trimmed.dropFirst()) : trimmed
        let parts = noV.split(separator: "-", maxSplits: 1, omittingEmptySubsequences: false)
        let nums = parts[0].split(separator: ".").map { Int($0) ?? 0 }
        let pre = parts.count > 1 ? String(parts[1]).lowercased() : ""
        return (nums, pre)
    }

    private func isNewerVersion(_ candidate: String, than current: String) -> Bool {
        let lhs = parseSemver(candidate)
        let rhs = parseSemver(current)
        let maxCount = max(lhs.nums.count, rhs.nums.count)
        for i in 0..<maxCount {
            let l = i < lhs.nums.count ? lhs.nums[i] : 0
            let r = i < rhs.nums.count ? rhs.nums[i] : 0
            if l != r { return l > r }
        }
        if lhs.pre == rhs.pre { return false }
        if lhs.pre.isEmpty { return true }
        if rhs.pre.isEmpty { return false }
        let lNum = Int(lhs.pre.components(separatedBy: CharacterSet.decimalDigits.inverted).joined()) ?? 0
        let rNum = Int(rhs.pre.components(separatedBy: CharacterSet.decimalDigits.inverted).joined()) ?? 0
        if lNum != rNum { return lNum > rNum }
        return lhs.pre > rhs.pre
    }

    private func checkForUpdates() {
        isCheckingUpdate = true
        updateStatusMessage = "Checking GitHub releases for AirportMtkWlan..."
        latestReleaseURL = nil

        let endpoint = isAwdlBeta
            ? "https://api.github.com/repos/Arxusion/AirportMtkWlan/releases?per_page=10"
            : "https://api.github.com/repos/Arxusion/AirportMtkWlan/releases/latest"
        guard let apiURL = URL(string: endpoint) else {
            isCheckingUpdate = false
            return
        }

        var request = URLRequest(url: apiURL)
        request.setValue("application/vnd.github.v3+json", forHTTPHeaderField: "Accept")

        URLSession.shared.dataTask(with: request) { data, _, _ in
            DispatchQueue.main.async {
                self.isCheckingUpdate = false
                guard let data = data else {
                    self.updateStatusMessage = "Checked GitHub. Current version: v\(self.appVersion)."
                    return
                }

                var release: [String: Any]? = nil
                if self.isAwdlBeta {
                    if let list = try? JSONSerialization.jsonObject(with: data) as? [[String: Any]] {
                        release = list.first(where: { ($0["tag_name"] as? String ?? "").lowercased().contains("awdl") }) ?? list.first
                    }
                } else {
                    release = try? JSONSerialization.jsonObject(with: data) as? [String: Any]
                }

                if let json = release,
                   let tagName = json["tag_name"] as? String,
                   let htmlUrlStr = json["html_url"] as? String,
                   let releaseURL = URL(string: htmlUrlStr) {
                    self.latestReleaseURL = releaseURL
                    self.latestTagFound = tagName
                    let currentTag = self.isAwdlBeta ? "v\(self.appVersion)-awdl-beta1" : "v\(self.appVersion)"
                    if self.isNewerVersion(tagName, than: currentTag) {
                        self.updateAvailable = true
                        self.updateStatusMessage = "New update available: \(tagName)! (Installed: v\(self.appVersion))"
                    } else {
                        self.updateAvailable = false
                        self.updateStatusMessage = "You're running the latest version (v\(self.appVersion))!"
                    }
                } else {
                    self.updateStatusMessage = "Checked GitHub. Current version: v\(self.appVersion)."
                }
            }
        }.resume()
    }

    private func revertBackup() {
        guard let dst = selectedDestination else { return }
        appendLog("Restoring config.plist from backup in \(dst.displayName)...")
        DispatchQueue.global(qos: .userInitiated).async {
            let ok = EFIManager.shared.revertLatestBackup(destination: dst) { line in
                DispatchQueue.main.async {
                    self.appendLog(line)
                }
            }
            DispatchQueue.main.async {
                if ok {
                    self.appendLog("SUCCESS: config.plist reverted to previous state.")
                }
            }
        }
    }

    private func uninstallDriver() {
        guard let dst = selectedDestination else { return }
        appendLog("Starting driver uninstallation from \(dst.displayName)...")
        DispatchQueue.global(qos: .userInitiated).async {
            let success = EFIManager.shared.uninstall(destination: dst) { line in
                DispatchQueue.main.async {
                    self.appendLog(line)
                }
            }
            DispatchQueue.main.async {
                self.appendLog(success ? "SUCCESS: Uninstallation completed." : "Uninstallation encountered errors.")
                self.refreshTelemetry()
            }
        }
    }
}

// MARK: - High-Contrast Button Styles
struct PrimaryBlackButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 13, weight: .semibold))
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
            .background(ThemeColors.accentBlack)
            .foregroundColor(ThemeColors.accentContrast)
            .cornerRadius(8)
            .opacity(configuration.isPressed ? 0.8 : 1.0)
    }
}

struct SecondaryOutlineButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 12, weight: .medium))
            .padding(.horizontal, 14)
            .padding(.vertical, 7)
            .background(ThemeColors.cardBg)
            .foregroundColor(ThemeColors.textPrimary)
            .cornerRadius(8)
            .overlay(RoundedRectangle(cornerRadius: 8).stroke(ThemeColors.cardBorder, lineWidth: 1))
            .opacity(configuration.isPressed ? 0.7 : 1.0)
    }
}

struct DestructiveOutlineButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 12, weight: .medium))
            .padding(.horizontal, 14)
            .padding(.vertical, 7)
            .background(ThemeColors.cardBg)
            .foregroundColor(ThemeColors.redText)
            .cornerRadius(8)
            .overlay(RoundedRectangle(cornerRadius: 8).stroke(ThemeColors.redBorder, lineWidth: 1))
            .opacity(configuration.isPressed ? 0.7 : 1.0)
    }
}
