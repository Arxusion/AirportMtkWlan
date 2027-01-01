//
//  AirportMtkBtPatcher.cpp
//  AirportMtkBtFw
//
//  Created by laobamac on 2026/5/30.
//  Copyright © 2026 Aswini Soni (@Arxusion). All rights reserved.
//

//
//  AirportMtkBtPatcher.cpp
//  AirportMtkBtPatcher
//
//  Created by zxystd <zxystd@foxmail.com> on 2021/2/8.
//

#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <sys/vnode.h>
#include <mach/vm_param.h>
#include <IOKit/IOBufferMemoryDescriptor.h>

#include "AirportMtkBtPatcher.hpp"
#include "MtkBtIds.hpp"

/*
 * IORegistry-readable bring-up log. SYSLOG only lands in the unified log,
 * which rotates away; mirror the BT-specific patcher events (VID:PID remap,
 * routed patches, HCI opcodes) into "MtkBtPatcherLog" on the BT service so a
 * single boot shows the whole sequence:
 *     ioreg -w0 -r -l | grep -o '"MtkBtPatcherLog[^;]*'
 */
static char       g_btPatchLog[8192];
static size_t     g_btPatchLogLen = 0;
static IOLock    *g_btPatchLogLock = nullptr;
static IOService *g_btPatchLogSvc = nullptr;
static IONotifier *g_btPatchLogTermNotifier = nullptr;

static bool onBtPatchLogSvcTerminated(void *target, void *refCon, IOService *newService, IONotifier *notifier)
{
    IOService *toRelease = nullptr;
    if (g_btPatchLogLock) {
        IOLockLock(g_btPatchLogLock);
        if (g_btPatchLogSvc && g_btPatchLogSvc == newService) {
            toRelease = g_btPatchLogSvc;
            g_btPatchLogSvc = nullptr;
        }
        IOLockUnlock(g_btPatchLogLock);
    }
    if (toRelease)
        toRelease->release();
    return true;
}

static void btPatchLogSetService(IOService *svc)
{
    if (!g_btPatchLogLock)
        return;
    if (svc && svc->isInactive())
        svc = nullptr;
    if (svc)
        svc->retain();
    IOService *old = nullptr;
    IOLockLock(g_btPatchLogLock);
    if (g_btPatchLogSvc != svc) {
        old = g_btPatchLogSvc;
        g_btPatchLogSvc = svc;
    } else {
        old = svc;
    }
    IOLockUnlock(g_btPatchLogLock);
    if (old)
        old->release();
}

static void btPatchLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void btPatchLog(const char *fmt, ...)
{
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    IOLog("AirportMtkBtPatcher: %s", line);

    if (!g_btPatchLogLock)
        return;
    IOLockLock(g_btPatchLogLock);
    size_t n = strlen(line);
    if (g_btPatchLogLen + n + 1 >= sizeof(g_btPatchLog)) {
        size_t keep = sizeof(g_btPatchLog) / 2;
        memmove(g_btPatchLog, g_btPatchLog + (g_btPatchLogLen - keep), keep);
        g_btPatchLogLen = keep;
    }
    memcpy(g_btPatchLog + g_btPatchLogLen, line, n);
    g_btPatchLogLen += n;
    g_btPatchLog[g_btPatchLogLen] = '\0';
    if (g_btPatchLogSvc && !g_btPatchLogSvc->isInactive()) {
        OSString *s = OSString::withCString(g_btPatchLog);
        if (s) {
            g_btPatchLogSvc->setProperty("MtkBtPatcherLog", s);
            s->release();
        }
    }
    IOLockUnlock(g_btPatchLogLock);
}

static CAirportMtkBtPatcher mtkBtPatcher;
static CAirportMtkBtPatcher *callbackMtkBtPatcher = nullptr;

static const char *bootargOff[] {
    "-smbtcompatoff"
};

static const char *bootargDebug[] {
    "-smbtcompatdbg"
};

static const char *bootargBeta[] {
    "-smbtcompatbeta"
};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::MountainLion,
    KernelVersion::Tahoe,
    []() {
        mtkBtPatcher.init();
    }
};

static const char *AirportMtkBtPatcher_IOBluetoothFamily[] { "/System/Library/Extensions/IOBluetoothFamily.kext/Contents/MacOS/IOBluetoothFamily" };

static KernelPatcher::KextInfo AirportMtkBtPatcher_IOBluetoothInfo {
    "com.apple.iokit.IOBluetoothFamily",
    AirportMtkBtPatcher_IOBluetoothFamily,
    1,
    {true, true},
    {},
    KernelPatcher::KextInfo::Unloaded
};

static const char *AirportMtkBtPatcher_IOUSBHostFamily[] {
    "/System/Library/Extensions/IOUSBHostFamily.kext/Contents/MacOS/IOUSBHostFamily" };

static const char *AirportMtkBtPatcher_APFS[] {
    "/System/Library/Extensions/apfs.kext/Contents/MacOS/apfs" };

static KernelPatcher::KextInfo AirportMtkBtPatcher_MontereyKexts[] {
    {
        "com.apple.iokit.IOUSBHostFamily",
        AirportMtkBtPatcher_IOUSBHostFamily,
        1,
        {true, true},
        {},
        KernelPatcher::KextInfo::Unloaded
    },
    {
        "com.apple.filesystems.apfs",
        AirportMtkBtPatcher_APFS,
        1,
        {true, true},
        {},
        KernelPatcher::KextInfo::Unloaded
    }
};

static IONotifier *gUsbIfNotifier = nullptr;
static bool gSkipMt7921Srs = false;
// Diagnostic opt-in (-mtkbtextscan): skip the legacy-scan/legacy-connection
// forcing patches so bluetoothd runs its native LE extended scan, and hex-dump
// the LE scan/connection HCI commands so the extended-scan parameters
// (interval/window/filter_policy/PHY) can be compared against Linux
// hci_le_set_ext_scan_param_sync. Default off; the stock MT7922 returns 0
// scan reports with extended scan so discovery will be broken while enabled.
static bool gExtScanDiag = false;
// AAC-LC instead of Apple AAC-ELD on Sequoia (default on, -mtkbtnoaaclc disables).
// AirPods get only silence from the MT7921 host with AAC-ELD (vendor codec
// 004C:8001, which relies on bluetoothd's BT-clock timesync; HCI_Read_Clock
// returns handle 0x0000 on MT7921, so bluetoothd logs "Failed to read BT clock"),
// send AVRCP Pause ~3 s after START and reset when playback resumes. iPhone and
// Android use plain AAC-LC with the same AirPods. bluetoothd's own
// "A2DP" -> "DisableAACELD" preference is honoured only on internal builds.
static bool gForceAacLc = true;
static bool gFixA2dpClock = true;
static IOLock *gHciStateLock = nullptr;

static void setUsbVidPidProperties(IOService *svc)
{
    if (!svc)
        return;
    svc->setProperty("idVendor", static_cast<uint64_t>(MtkBtIds::kBamMt7922Vid), 32);
    svc->setProperty("idProduct", static_cast<uint64_t>(MtkBtIds::kBamMt7922Pid), 32);
}

// Remap non-listed MT7921 / MT7922 USB VID:PIDs in IORegistry to Apple's native
// BAM-listed SRS_7922 ID (0x13D3:0x3568) AFTER AirportMtkBtFw has matched the
// USB device and read hardware registers. This lets bluetoothd classify the chip
// as native SRS_7922 instead of THIRD_PARTY_DONGLE (0), enabling Continuity
// ExtAdv + AirDrop BLE random address matching.
static bool onUsbInterfacePublished(void *target, void *refCon, IOService *newService, IONotifier *notifier)
{
    if (!newService)
        return true;
    IOService *dev = newService->getProvider();
    if (!dev)
        return true;

    auto *vidObj = OSDynamicCast(OSNumber, dev->getProperty("idVendor"));
    auto *pidObj = OSDynamicCast(OSNumber, dev->getProperty("idProduct"));
    if (!vidObj || !pidObj) {
        btPatchLog("interface %s: no VID/PID on provider\n", newService->getName());
        return true;
    }

    uint32_t vid = vidObj->unsigned32BitValue();
    uint32_t pid = pidObj->unsigned32BitValue();
    // Publish the bring-up log on the MediaTek controller only. Every USB
    // interface publishes through here, and binding to the first one (e.g. a
    // Logitech receiver) hides the HCI trace we need.
    if (MtkBtIds::isKnownMtkBtUsbId(vid, pid))
        btPatchLogSetService(dev);
    btPatchLog("interface published vid=0x%04x pid=0x%04x dev=%s\n",
               vid, pid, dev->getName());
    if (MtkBtIds::shouldRemapBamUsbId(vid, pid, !gSkipMt7921Srs)) {
        setUsbVidPidProperties(dev);
        setUsbVidPidProperties(newService);
        SYSLOG(DRV_NAME, "[BAM] Remapped IORegistry 0x%04x:0x%04x -> 0x%04x:0x%04x on %s",
               vid, pid, MtkBtIds::kBamMt7922Vid, MtkBtIds::kBamMt7922Pid, dev->getName());
        btPatchLog("  -> remapped to 0x%04x:0x%04x\n",
                   MtkBtIds::kBamMt7922Vid, MtkBtIds::kBamMt7922Pid);
    } else {
        auto *ifVidObj = OSDynamicCast(OSNumber, newService->getProperty("idVendor"));
        auto *ifPidObj = OSDynamicCast(OSNumber, newService->getProperty("idProduct"));
        if (ifVidObj && ifPidObj &&
            MtkBtIds::shouldRemapBamUsbId(ifVidObj->unsigned32BitValue(),
                                          ifPidObj->unsigned32BitValue(),
                                          !gSkipMt7921Srs)) {
            setUsbVidPidProperties(newService);
        }
    }
    return true;
}

/*
 * #62: bluetoothd pages are patched in memory as they are validated. When the
 * kernel validates a page again while it still holds the patches, the modified
 * code fails the signature check and the process is killed with SIGBUS
 * ("Page has restart bit set"). Keep each patched page's original and patched
 * bytes: restore the original before the native validator runs, then put the
 * patched bytes back once it passed. Mirrors BTLEAdvFixup's handling.
 */
namespace {
constexpr size_t kMaxPatchedPages = 32;
constexpr size_t kMaxTrackedVnodes = 8;
constexpr size_t kVerifyScratchSize = 65536;
constexpr size_t kVerifyMaxAllocSize = 1024 * 1024;
struct PatchedPageRecord {
    vnode_t vp;
    uint32_t vid;
    uint64_t offset;
    uint8_t original[PAGE_SIZE];
    uint8_t patched[PAGE_SIZE];
};
PatchedPageRecord g_patchedPages[kMaxPatchedPages];
size_t g_patchedPageNext = 0;
vnode_t g_trackedVnodes[kMaxTrackedVnodes];
size_t g_trackedVnodeNext = 0;
IOLock *g_patchedPagesLock = nullptr;
IOLock *g_verifyScratchLock = nullptr;
uint8_t g_pageScratch[PAGE_SIZE];
uint8_t g_verifyScratch[kVerifyScratchSize];
uint32_t g_verifyShieldCount = 0;

// ABI prefix of XNU's struct vnop_verify_args (stable across macOS 11-26).
struct VnopVerifyArgs {
    void        *a_desc;
    vnode_t      a_vp;
    off_t        a_foffset;
    vm_address_t a_kaddr;
    size_t       a_size;
};
static_assert(offsetof(VnopVerifyArgs, a_desc)    == 0x00, "vnop_verify_args.a_desc");
static_assert(offsetof(VnopVerifyArgs, a_vp)      == 0x08, "vnop_verify_args.a_vp");
static_assert(offsetof(VnopVerifyArgs, a_foffset) == 0x10, "vnop_verify_args.a_foffset");
static_assert(offsetof(VnopVerifyArgs, a_kaddr)   == 0x18, "vnop_verify_args.a_kaddr");
static_assert(offsetof(VnopVerifyArgs, a_size)    == 0x20, "vnop_verify_args.a_size");

PatchedPageRecord *findPatchedPage(vnode_t vp, uint32_t vid, uint64_t offset)
{
    for (size_t i = 0; i < kMaxPatchedPages; ++i) {
        auto &r = g_patchedPages[i];
        if (r.vp == vp && r.vid == vid && r.offset == offset)
            return &r;
    }
    return nullptr;
}

void recordTrackedVnode(vnode_t vp)
{
    for (size_t i = 0; i < kMaxTrackedVnodes; ++i) {
        if (__atomic_load_n(&g_trackedVnodes[i], __ATOMIC_RELAXED) == vp)
            return;
    }
    size_t slot = g_trackedVnodeNext;
    g_trackedVnodeNext = (g_trackedVnodeNext + 1) % kMaxTrackedVnodes;
    __atomic_store_n(&g_trackedVnodes[slot], vp, __ATOMIC_RELEASE);
}

bool hasOverlappingPatchedPageLocked(vnode_t vp, uint32_t vid, uint64_t uStart, uint64_t uEnd)
{
    for (size_t i = 0; i < kMaxPatchedPages; ++i) {
        const auto &r = g_patchedPages[i];
        if (r.vp == vp && r.vid == vid &&
            r.offset >= uStart && r.offset <= uEnd - PAGE_SIZE) {
            return true;
        }
    }
    return false;
}

size_t overlayOriginalPagesLocked(vnode_t vp, uint32_t vid, uint64_t uStart, uint64_t uEnd, uint8_t *buf)
{
    size_t restored = 0;
    for (size_t i = 0; i < kMaxPatchedPages; ++i) {
        const auto &r = g_patchedPages[i];
        if (r.vp == vp && r.vid == vid &&
            r.offset >= uStart && r.offset <= uEnd - PAGE_SIZE) {
            const size_t rel = static_cast<size_t>(r.offset - uStart);
            if (memcmp(buf + rel, r.patched, PAGE_SIZE) == 0) {
                memcpy(buf + rel, r.original, PAGE_SIZE);
                ++restored;
            }
        }
    }
    return restored;
}
}  // namespace

/*
 * APFS decmpfs partial-chunk verification shield:
 * /usr/sbin/bluetoothd is a decmpfs-compressed binary on the sealed APFS root
 * volume, verified in 16 KiB (4 x 4 KiB) chunks by decmpfs_pagein_compressed()
 * -> VNOP_VERIFY() -> apfs_vnop_verify(). When memory pressure evicts one of
 * the unpatched sibling 4 KiB pages in a 16 KiB chunk while a patched 4 KiB
 * page remains resident in the UBC cache (valid_pages > 0, invalid_pages > 0),
 * APFS hashes all 4 pages in the UPL together and raises "Data hash mismatch"
 * (EAUTH / error 94) -> SIGBUS, crash-looping bluetoothd until the patched
 * page is evicted.
 *
 * Copy the verified range into a scratch buffer, restore original bytes only
 * in that private copy (never touching live executing code pages), and point
 * apfs_vnop_verify() at the clean copy for the duration of the call.
 */
static int patchedApfsVnopVerify(VnopVerifyArgs *ap)
{
    auto orig = FunctionCast(patchedApfsVnopVerify, callbackMtkBtPatcher->oldApfsVnopVerify);
    if (!ap || !ap->a_vp || !ap->a_kaddr || ap->a_foffset < 0 ||
        ap->a_size < PAGE_SIZE || ap->a_size > kVerifyMaxAllocSize ||
        !g_patchedPagesLock || !g_verifyScratchLock) {
        return orig(ap);
    }

    // Lock-free fast reject for all non-tracked vnodes (~2 ns).
    vnode_t vp = ap->a_vp;
    bool tracked = false;
    for (size_t i = 0; i < kMaxTrackedVnodes; ++i) {
        if (__atomic_load_n(&g_trackedVnodes[i], __ATOMIC_RELAXED) == vp) {
            tracked = true;
            break;
        }
    }
    if (!tracked)
        return orig(ap);

    const uint64_t uStart = static_cast<uint64_t>(ap->a_foffset);
    const size_t size = ap->a_size;
    if (uStart > UINT64_MAX - size)
        return orig(ap);
    const uint64_t uEnd = uStart + size;
    const uint32_t vid = vnode_vid(vp);

    IOLockLock(g_patchedPagesLock);
    const bool overlap = hasOverlappingPatchedPageLocked(vp, vid, uStart, uEnd);
    IOLockUnlock(g_patchedPagesLock);
    if (!overlap)
        return orig(ap);

    const void *src = reinterpret_cast<const void *>(ap->a_kaddr);
    if (size <= kVerifyScratchSize) {
        // Pre-allocated scratch buffer avoids IOMalloc inside VM page-in under memory pressure.
        // Lock order is strictly g_verifyScratchLock -> g_patchedPagesLock.
        IOLockLock(g_verifyScratchLock);
        memcpy(g_verifyScratch, src, size);
        IOLockLock(g_patchedPagesLock);
        const size_t restored = overlayOriginalPagesLocked(vp, vid, uStart, uEnd, g_verifyScratch);
        IOLockUnlock(g_patchedPagesLock);

        if (restored == 0) {
            IOLockUnlock(g_verifyScratchLock);
            return orig(ap);
        }

        const vm_address_t savedKaddr = ap->a_kaddr;
        ap->a_kaddr = reinterpret_cast<vm_address_t>(g_verifyScratch);
        const int ret = orig(ap);
        ap->a_kaddr = savedKaddr;
        const uint32_t count = ++g_verifyShieldCount;
        IOLockUnlock(g_verifyScratchLock);

        if (count <= 8 || (count & (count - 1)) == 0) {
            SYSLOG(DRV_NAME, "[APFS] Shielded decmpfs verify off=0x%llx size=0x%zx restored=%zu ret=%d (n=%u)",
                   uStart, size, restored, ret, count);
        }
        return ret;
    }

    uint8_t *heapBuf = static_cast<uint8_t *>(IOMalloc(size));
    if (!heapBuf)
        return orig(ap);
    memcpy(heapBuf, src, size);
    IOLockLock(g_patchedPagesLock);
    const size_t restored = overlayOriginalPagesLocked(vp, vid, uStart, uEnd, heapBuf);
    IOLockUnlock(g_patchedPagesLock);

    int ret;
    if (restored > 0) {
        const vm_address_t savedKaddr = ap->a_kaddr;
        ap->a_kaddr = reinterpret_cast<vm_address_t>(heapBuf);
        ret = orig(ap);
        ap->a_kaddr = savedKaddr;
    } else {
        ret = orig(ap);
    }
    IOFree(heapBuf, size);
    return ret;
}

static void patchedCsValidatePage(vnode_t vp, memory_object_t pager, memory_object_offset_t pageOffset,
                                  const void *data, int *validatedP, int *taintedP, int *nxP)
{
    void *page = const_cast<void *>(data);
    char path[PATH_MAX] = {};
    int pathLen = PATH_MAX;
    const bool relevant = vp && data &&
        vn_getpath(vp, path, &pathLen) == 0 &&
        strncmp(path, "/usr/sbin/", 10) == 0 &&
        (strcmp(path + 10, "BlueTool") == 0 || strcmp(path + 10, "bluetoothd") == 0);

    PatchedPageRecord *again = nullptr;
    if (relevant && g_patchedPagesLock) {
        IOLockLock(g_patchedPagesLock);
        again = findPatchedPage(vp, vnode_vid(vp), pageOffset);
        // Only write the page back when the bytes actually differ. A memcpy of
        // identical bytes still dirties a clean decmpfs page; the pager then
        // cannot reconcile it with the compressed chunk on a later page-in and
        // APFS raises "compressed data hash mismatch" -> SIGBUS (restart bit).
        if (again && memcmp(page, again->original, PAGE_SIZE) != 0)
            memcpy(page, again->original, PAGE_SIZE);
        memcpy(g_pageScratch, page, PAGE_SIZE);
    }

    FunctionCast(patchedCsValidatePage, callbackMtkBtPatcher->oldCsValidatePage)(
        vp, pager, pageOffset, data, validatedP, taintedP, nxP);

    if (!relevant)
        return;

    if (strcmp(path + 10, "BlueTool") == 0) {
        // Skip Broadcom USB DFU serial flash update without needing /etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate
        static constexpr char kSkipFind[51] = "/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate";
        static constexpr char kSkipRepl[51] = "/System/Library/CoreServices/boot.efi";
        if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                kSkipFind, sizeof(kSkipFind), nullptr, 0,
                kSkipRepl, sizeof(kSkipRepl), nullptr, 0)) {
            SYSLOG(DRV_NAME, "[CS] Patched BlueTool SkipBluetoothAutomaticFirmwareUpdate");
        }
    } else if (strcmp(path + 10, "bluetoothd") == 0) {
        /*
         * -mtkbtextscan diagnostic mode: skip scan-mode forcing patches so
         * bluetoothd runs unmodified scan behavior for HCI hex capture.
         */
        if (!gExtScanDiag) {
            if (getKernelVersion() >= KernelVersion::Tahoe) {
                // Tahoe (macOS 26) SRS_7922 legacy scan forcing: stock MT7922
                // returns 0 scan reports with extended scan and STATUS 3601 on
                // Scan Enhancement VSC; 0x2043/0x2085 fails 0x0C under legacy scan.
                static constexpr uint8_t kExtScanFind[] = {
                    0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7,
                    0xff, 0x91, 0xa8, 0x09, 0x00, 0x00,
                    0x41, 0x89, 0xc6, 0x88, 0x05
                };
                static constexpr uint8_t kScanCallZeroRepl[] = {
                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                    0x31, 0xc0, 0x90, 0x90, 0x90, 0x90,
                    0x00, 0x00, 0x00, 0x00, 0x00
                };
                static constexpr uint8_t kScanCallZeroMask[] = {
                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                    0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                    0x00, 0x00, 0x00, 0x00, 0x00
                };
                if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                        kExtScanFind, sizeof(kExtScanFind), nullptr, 0,
                        kScanCallZeroRepl, sizeof(kScanCallZeroRepl), kScanCallZeroMask, sizeof(kScanCallZeroMask))) {
                    SYSLOG(DRV_NAME, "[CS] Patched bluetoothd DisableExtScans");
                }

                static constexpr uint8_t kScanEnhFind[] = {
                    0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7,
                    0xff, 0x91, 0xd8, 0x09, 0x00, 0x00,
                    0x41, 0x89, 0xc6, 0x88, 0x05
                };
                if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                        kScanEnhFind, sizeof(kScanEnhFind), nullptr, 0,
                        kScanCallZeroRepl, sizeof(kScanCallZeroRepl), kScanCallZeroMask, sizeof(kScanCallZeroMask))) {
                    SYSLOG(DRV_NAME, "[CS] Patched bluetoothd DisableScanEnhancements");
                }

                static constexpr uint8_t kEnhConnFind[] = {
                    0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7,
                    0xff, 0x91, 0xb0, 0x09, 0x00, 0x00,
                    0x41, 0x89, 0xc6, 0x88, 0x05
                };
                if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                        kEnhConnFind, sizeof(kEnhConnFind), nullptr, 0,
                        kScanCallZeroRepl, sizeof(kScanCallZeroRepl), kScanCallZeroMask, sizeof(kScanCallZeroMask))) {
                    SYSLOG(DRV_NAME, "[CS] Patched bluetoothd DisableEnhancedConnections");
                }

                static constexpr uint8_t kEnhConnV2Find[] = {
                    0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7,
                    0xff, 0x91, 0xb8, 0x09, 0x00, 0x00,
                    0x41, 0x89, 0xc6, 0x88, 0x05
                };
                if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                        kEnhConnV2Find, sizeof(kEnhConnV2Find), nullptr, 0,
                        kScanCallZeroRepl, sizeof(kScanCallZeroRepl), kScanCallZeroMask, sizeof(kScanCallZeroMask))) {
                    SYSLOG(DRV_NAME, "[CS] Patched bluetoothd DisableEnhancedConnectionsV2");
                }
            } else {
                // BTLEAdvFixup (Sequoia 15.8.3 / 24H241): bluetoothd's chip-family check
                // rejects third-party controllers (MT7921), so LE_InitMultipleAdvertising
                // has no working route and LE advertising never starts -- bluetoothd then
                // loops with reason 654 "Exceed max allowed consecutive command disallowed"
                // (status 0xFFFF, ~48% CPU, BLE discovery dead). Force the "extended
                // advertising/scanning supported" path, send the per-set random address,
                // and use extended connections. Offsets: capability queries *0x7c0 (adv
                // sets) and *0x848 (ext scanning), chipset field at 0x2f8.
                static constexpr uint8_t kAdvertFind[] = {
                    0x84,0xc0, 0x0f,0x84,0x38,0x01,0x00,0x00, 0xe8,0x10,0x4c,0xf9,0xff,
                    0x48,0x8b,0x08, 0x48,0x89,0xc7, 0xff,0x91,0xc0,0x07,0x00,0x00, 0x41,0x89,0xc6 };
                static constexpr uint8_t kAdvertRepl[] = {
                    0x84,0xc0, 0x90,0x90,0x90,0x90,0x90,0x90, 0xe8,0x10,0x4c,0xf9,0xff,
                    0x48,0x8b,0x08, 0x48,0x89,0xc7, 0xb8,0x01,0x00,0x00,0x00,0x90, 0x41,0x89,0xc6 };
                static constexpr uint8_t kScanFind[] = {
                    0x84,0xc0, 0x0f,0x84,0x38,0x01,0x00,0x00, 0xe8,0xba,0x4e,0xf9,0xff,
                    0x48,0x8b,0x08, 0x48,0x89,0xc7, 0xff,0x91,0x48,0x08,0x00,0x00, 0x41,0x89,0xc6 };
                static constexpr uint8_t kScanRepl[] = {
                    0x84,0xc0, 0x90,0x90,0x90,0x90,0x90,0x90, 0xe8,0xba,0x4e,0xf9,0xff,
                    0x48,0x8b,0x08, 0x48,0x89,0xc7, 0xb8,0x01,0x00,0x00,0x00,0x90, 0x41,0x89,0xc6 };
                static constexpr uint8_t kRandFind[] = {
                    0x83,0xb8,0xf8,0x02,0x00,0x00,0x03, 0x77,0x23, 0x31,0xff, 0xe8,0x59,0xab,0xd2,0xff };
                static constexpr uint8_t kRandRepl[] = {
                    0x83,0xb8,0xf8,0x02,0x00,0x00,0x03, 0x77,0x23, 0x90,0x90, 0x90,0x90,0x90,0x90,0x90 };
                static constexpr uint8_t kConnFind[] = {
                    0x0f,0xb6,0xbd,0x5e,0xff,0xff,0xff, 0xe8,0x00,0xcf,0xd3,0xff };
                static constexpr uint8_t kConnRepl[] = {
                    0xbf,0x01,0x00,0x00,0x00,0x90,0x90, 0xe8,0x00,0xcf,0xd3,0xff };
                static constexpr uint8_t kDupFind[] = {
                    0xf6,0x85,0x00,0xfe,0xff,0xff,0x01,0x75,0x0d,0xf6,0x85,0x28,0xfe,0xff,0xff,0x01,
                    0x74,0x04,0x31,0xc0,0xeb,0x0b,0x8b,0x85,0xf8,0xfd,0xff,0xff,0x34,0x01,0x41,0x88,
                    0x07,0x41,0x88,0x47,0x03 };
                static constexpr uint8_t kDupRepl[] = {
                    0x8b,0x85,0xf8,0xfd,0xff,0xff,0x34,0x01,0x41,0x88,0x07,0x41,0xc6,0x47,0x03,0x00,
                    0xeb,0x13,0x31,0xc0,0xeb,0x0b,0x8b,0x85,0xf8,0xfd,0xff,0xff,0x34,0x01,0x41,0x88,
                    0x07,0x41,0x88,0x47,0x03 };
                auto apply = [page](const uint8_t *find, const uint8_t *repl, size_t size, const char *what) {
                    if (KernelPatcher::findAndReplace(page, PAGE_SIZE, find, size, repl, size))
                        SYSLOG(DRV_NAME, "[CS] Patched bluetoothd %s", what);
                };
                apply(kAdvertFind, kAdvertRepl, sizeof(kAdvertFind), "ForceExtendedAdvertising");
                apply(kScanFind,   kScanRepl,   sizeof(kScanFind),   "ForceExtendedScanning");
                apply(kRandFind,   kRandRepl,   sizeof(kRandFind),   "SetRandomAddressPerSet");
                apply(kConnFind,   kConnRepl,   sizeof(kConnFind),   "ForceExtendedConnection");
                apply(kDupFind,    kDupRepl,    sizeof(kDupFind),    "DupFilter");
            }
        }  // !gExtScanDiag

        // ForceAacLc (Sequoia 15.8.3 / 24H241 x86_64): skip Apple AAC-ELD in
        // A2DP codec selection and do not register the local AAC-ELD source
        // endpoint, so AAC-LC (codec 2) is negotiated with AirPods.
        if (gForceAacLc && getKernelVersion() < KernelVersion::Tahoe) {
            // Selection: testb $1,%r15b; jne no_eld -> jmp no_eld
            static constexpr uint8_t kAacSelFind[] = {
                0x44,0x8a,0x7d,0xbe, 0x41,0xf6,0xc7,0x01, 0x75,0x2f,
                0x80,0xbb,0x58,0x01,0x00,0x00,0x00, 0x74,0x26 };
            static constexpr uint8_t kAacSelRepl[] = {
                0x44,0x8a,0x7d,0xbe, 0x41,0xf6,0xc7,0x01, 0xeb,0x2f,
                0x80,0xbb,0x58,0x01,0x00,0x00,0x00, 0x74,0x26 };
            // Local endpoints: movb %al,-0x29(%rbp); testb %al,%al; jne no_eld_sep
            //               -> movb $1,-0x29(%rbp); jmp no_eld_sep (same as the pref path)
            static constexpr uint8_t kAacSepFind[] = {
                0x88,0x45,0xd7, 0x84,0xc0, 0x0f,0x85,0x6f,0x01,0x00,0x00 };
            static constexpr uint8_t kAacSepRepl[] = {
                0xc6,0x45,0xd7,0x01, 0xe9,0x71,0x01,0x00,0x00, 0x90,0x90 };
            if (KernelPatcher::findAndReplace(page, PAGE_SIZE, kAacSelFind, sizeof(kAacSelFind),
                                              kAacSelRepl, sizeof(kAacSelRepl)))
                SYSLOG(DRV_NAME, "[CS] Patched bluetoothd ForceAacLc (codec selection)");
            if (KernelPatcher::findAndReplace(page, PAGE_SIZE, kAacSepFind, sizeof(kAacSepFind),
                                              kAacSepRepl, sizeof(kAacSepRepl)))
                SYSLOG(DRV_NAME, "[CS] Patched bluetoothd ForceAacLc (local AAC-ELD endpoint)");
        }

        // A2dpClock (Sequoia 15.8.3 / 24H241 x86_64): before each A2DP start bluetoothd
        // reads the controller's native clock and uses it as the base of the RTP
        // timestamps. MT7921 answers HCI_Read_Clock (which = 0) with handle 0, so the
        // completion finds no link, logs "Failed to read BT clock" and drops the valid
        // clock. Timestamps then restart from ~0 at every AVDTP START, i.e. they jump
        // backwards. The link is only looked up for that check, not used afterwards, so
        // always take the success path. The HCI status is still checked by the handler.
        if (gFixA2dpClock && getKernelVersion() < KernelVersion::Tahoe) {
            // testl %r14d,%r14d; je ok -> jmp ok
            static constexpr uint8_t kClkFind[] = {
                0x41,0x89,0xc6, 0x48,0x8d,0x7d,0xef, 0xe8,0xcb,0x50,0xe9,0xff,
                0x45,0x85,0xf6, 0x74,0x25, 0x48,0x8d,0x05,0x8b,0x09,0x68,0x00, 0x48,0x8b,0x18 };
            static constexpr uint8_t kClkRepl[] = {
                0x41,0x89,0xc6, 0x48,0x8d,0x7d,0xef, 0xe8,0xcb,0x50,0xe9,0xff,
                0x45,0x85,0xf6, 0xeb,0x25, 0x48,0x8d,0x05,0x8b,0x09,0x68,0x00, 0x48,0x8b,0x18 };
            if (KernelPatcher::findAndReplace(page, PAGE_SIZE, kClkFind, sizeof(kClkFind),
                                              kClkRepl, sizeof(kClkRepl)))
                SYSLOG(DRV_NAME, "[CS] Patched bluetoothd A2dpClock");
        }

        // 3. Allow MtkLoadRomPatch to return 0 instead of 0x72 when /etc/bluetool/BT_RAM_CODE_MT7922*
        //    is not present on disk (firmware is already loaded by SimpleMtkBtFw/AirportMtkBtFw).
        //    31 c0 e8 ?? ?? ?? ?? bb 72 00 00 00 48 8b 05
        static constexpr uint8_t kMtkRomFind[] = {
            0x31, 0xc0, 0xe8, 0x00, 0x00, 0x00, 0x00,
            0xbb, 0x72, 0x00, 0x00, 0x00,
            0x48, 0x8b, 0x05
        };
        static constexpr uint8_t kMtkRomFindMask[] = {
            0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
            0xff, 0xff, 0xff, 0xff, 0xff,
            0xff, 0xff, 0xff
        };
        static constexpr uint8_t kMtkRomRepl[] = {
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x31, 0xdb, 0x90, 0x90, 0x90,
            0x00, 0x00, 0x00
        };
        static constexpr uint8_t kMtkRomReplMask[] = {
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xff, 0xff, 0xff, 0xff, 0xff,
            0x00, 0x00, 0x00
        };
        if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                kMtkRomFind, sizeof(kMtkRomFind), kMtkRomFindMask, sizeof(kMtkRomFindMask),
                kMtkRomRepl, sizeof(kMtkRomRepl), kMtkRomReplMask, sizeof(kMtkRomReplMask))) {
            SYSLOG(DRV_NAME, "[CS] Patched bluetoothd MtkLoadRomPatch fallback");
        }

        // 3b, 3c & 3d. Tahoe S3 wake / boot USB reset recovery for BAM SRS_7922 mode.
        //              (3b/3c) When bluetoothd starts before XHCI finishes re-enumerating MT7922
        //              (or while AirportMtkBtFw still holds exclusive open), Found_USB_Dongle
        //              previously set gUseInternalController = TRUE and returned FALSE, locking
        //              FindTransportType into plain USB (BCM_4350C2). IOThreadFunc then polled
        //              every 1s, invoking FoundBluetoothInterfaces -> SetConfiguration(1)
        //              repeatedly on MT7922 while discarding the result until MT7922's EP0 wedged
        //              across warm reboots. Defaulting to external USB SRS (0xb) lets IOThreadFunc
        //              wait cleanly until MT7922 enumerates and opens it once via
        //              OI_HciIfc_Init_USB_SRS.
        //              (3d) When XHCI resets HS08 on wake and terminates the active USB device
        //              without an in-flight USB error, BTDeviceDestroy clears gActiveDevice = NULL
        //              and returns. DeviceFoundCB later creates a new BTDevice entry, but
        //              bluetoothd never re-opens it because gActiveDevice is only assigned during
        //              one-time startup init, leaving bluetoothd permanently zombied (HCI STATUS
        //              1205) unless an unrelated LE scan error happens to force a restart.
        //              Exiting with status 1 on active-device teardown triggers launchd's
        //              KeepAlive (SuccessfulExit=false) to cleanly restart bluetoothd.
        if (getKernelVersion() >= KernelVersion::Tahoe && !gSkipMt7921Srs) {
            // 3b. Found_USB_Dongle tail:
            //     4c 8b 75 b0        movq -0x50(%rbp), %r14
            //     44 89 f0           movl %r14d, %eax
            //     34 01              xorb $0x1, %al
            //     88 05 ?? ?? ?? ??  movb %al, gUseInternalController(%rip)
            //     48 8d 1d           leaq "FALSE"(%rip), %rbx
            //     Replace the 9 bytes before `movb %al, gUseInternalController(%rip)` with:
            //     41 be 01 00 00 00  movl $0x1, %r14d  (return TRUE)
            //     31 c0              xorl %eax, %eax   (gUseInternalController = FALSE)
            //     90                 nop
            static constexpr uint8_t kUsbDongleTailFind[] = {
                0x4c, 0x8b, 0x75, 0xb0,
                0x44, 0x89, 0xf0,
                0x34, 0x01,
                0x88, 0x05, 0x00, 0x00, 0x00, 0x00,
                0x48, 0x8d, 0x1d
            };
            static constexpr uint8_t kUsbDongleTailFindMask[] = {
                0xff, 0xff, 0xff, 0xff,
                0xff, 0xff, 0xff,
                0xff, 0xff,
                0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff, 0xff
            };
            static constexpr uint8_t kUsbDongleTailRepl[] = {
                0x41, 0xbe, 0x01, 0x00, 0x00, 0x00,
                0x31, 0xc0,
                0x90,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00
            };
            static constexpr uint8_t kUsbDongleTailReplMask[] = {
                0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                0xff, 0xff,
                0xff,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00
            };
            if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                    kUsbDongleTailFind, sizeof(kUsbDongleTailFind),
                    kUsbDongleTailFindMask, sizeof(kUsbDongleTailFindMask),
                    kUsbDongleTailRepl, sizeof(kUsbDongleTailRepl),
                    kUsbDongleTailReplMask, sizeof(kUsbDongleTailReplMask))) {
                SYSLOG(DRV_NAME, "[CS] Patched bluetoothd Found_USB_Dongle external fallback");
            }

            // 3c. FindTransportType external USB SRS default + NVRAM gate bypass:
            //     c7 45 b0 00 00 00 00  movl $0x0, -0x50(%rbp)      -> $0x0b (USB SRS)
            //     e8 ?? ?? ?? ??        callq didThirdPartyDongleFail
            //     34 01                 xorb $0x1, %al
            //     41 20 c6              andb %al, %r14b
            //     41 80 fe 01           cmpb $0x1, %r14b
            //     4c 8b a5 ?? ?? ?? ??  movq -0x160(%rbp), %r12
            //     75 ??                 jne  fallback_BCM_4350C2    -> nop; nop
            //     84 db                 testb %bl, %bl
            //     74 ??                 je   fallback_BCM_4350C2    -> nop; nop
            //     48 8d 05 ?? ?? ?? ??  leaq gUsbTransportOps(%rip), %rax
            //     48 8d 7d b0           leaq -0x50(%rbp), %rdi
            //     ff 50 50              callq *0x50(%rax)           ; Found_USB_Dongle
            static constexpr uint8_t kFindTransportFind[] = {
                0xc7, 0x45, 0xb0, 0x00, 0x00, 0x00, 0x00,
                0xe8, 0x00, 0x00, 0x00, 0x00,
                0x34, 0x01, 0x41, 0x20, 0xc6, 0x41, 0x80, 0xfe, 0x01,
                0x4c, 0x8b, 0xa5, 0x00, 0x00, 0x00, 0x00,
                0x75, 0x00, 0x84, 0xdb, 0x74, 0x00,
                0x48, 0x8d, 0x05, 0x00, 0x00, 0x00, 0x00,
                0x48, 0x8d, 0x7d, 0xb0, 0xff, 0x50, 0x50
            };
            static constexpr uint8_t kFindTransportFindMask[] = {
                0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0x00, 0xff, 0xff, 0xff, 0x00,
                0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
            };
            static constexpr uint8_t kFindTransportRepl[] = {
                0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x90, 0x90, 0x00, 0x00, 0x90, 0x90,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
            };
            static constexpr uint8_t kFindTransportReplMask[] = {
                0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff, 0x00, 0x00, 0xff, 0xff,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
            };
            if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                    kFindTransportFind, sizeof(kFindTransportFind),
                    kFindTransportFindMask, sizeof(kFindTransportFindMask),
                    kFindTransportRepl, sizeof(kFindTransportRepl),
                    kFindTransportReplMask, sizeof(kFindTransportReplMask))) {
                SYSLOG(DRV_NAME, "[CS] Patched bluetoothd FindTransportType USB SRS default");
            }

            // 3d. BTDeviceDestroy active-device teardown restart:
            //     Only reachable from DeviceNotificationCB(kIOMessageServiceIsTerminated) ->
            //     BTDeviceRemoved -> BTDeviceDestroy (Cleanup zeroes gActiveDevice beforehand).
            //     48 3b 1d ?? ?? ?? ??        cmpq gActiveDevice(%rip), %rbx
            //     75 19                       jne  +0x19 (skip active-device block -> free)
            //     48 8d 3d ?? ?? ?? ??        leaq "[bm3_usb][BTDeviceDestroy] active device\n"(%rip), %rdi
            //     31 c0                       xorl %eax, %eax
            //     e8 ?? ?? ?? ??              callq log_func
            //     48 c7 05 ?? ?? ?? ?? 00 00 00 00  movq $0x0, gActiveDevice(%rip)  (11 bytes)
            //     48 89 df                    movq %rbx, %rdi
            //     e8                          callq _free
            //     Replace the 11-byte `movq $0x0, gActiveDevice(%rip)` with XNU SYS_exit(1):
            //     31 ff                       xorl %edi, %edi
            //     ff c7                       incl %edi
            //     b8 01 00 00 02              movl $0x2000001, %eax
            //     0f 05                       syscall
            static constexpr uint8_t kActiveDeviceDestroyFind[] = {
                0x48, 0x3b, 0x1d, 0x00, 0x00, 0x00, 0x00,
                0x75, 0x19,
                0x48, 0x8d, 0x3d, 0x00, 0x00, 0x00, 0x00,
                0x31, 0xc0,
                0xe8, 0x00, 0x00, 0x00, 0x00,
                0x48, 0xc7, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x48, 0x89, 0xdf,
                0xe8
            };
            static constexpr uint8_t kActiveDeviceDestroyFindMask[] = {
                0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff,
                0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff,
                0xff, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
                0xff, 0xff, 0xff,
                0xff
            };
            static constexpr uint8_t kActiveDeviceDestroyRepl[] = {
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00,
                0x31, 0xff, 0xff, 0xc7, 0xb8, 0x01, 0x00, 0x00, 0x02, 0x0f, 0x05,
                0x00, 0x00, 0x00,
                0x00
            };
            static constexpr uint8_t kActiveDeviceDestroyReplMask[] = {
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00,
                0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                0x00, 0x00, 0x00,
                0x00
            };
            if (KernelPatcher::findAndReplaceWithMask(page, PAGE_SIZE,
                    kActiveDeviceDestroyFind, sizeof(kActiveDeviceDestroyFind),
                    kActiveDeviceDestroyFindMask, sizeof(kActiveDeviceDestroyFindMask),
                    kActiveDeviceDestroyRepl, sizeof(kActiveDeviceDestroyRepl),
                    kActiveDeviceDestroyReplMask, sizeof(kActiveDeviceDestroyReplMask))) {
                SYSLOG(DRV_NAME, "[CS] Patched bluetoothd BTDeviceDestroy active teardown restart");
            }
        }

        // 4. Pre-Tahoe / fallback third-party USB controller bypass (adapted from BlueToolFixup).
        if (getKernelVersion() < KernelVersion::Tahoe || gSkipMt7921Srs) {
            static constexpr uint8_t kVendorFind[] = {0x81, 0xFA, 0x5C, 0x0A, 0x00, 0x00, 0x74};
            static constexpr uint8_t kVendorRepl[] = {0x81, 0xFA, 0x5C, 0x0A, 0x00, 0x00, 0xEB};
            KernelPatcher::findAndReplace(page, PAGE_SIZE, kVendorFind, sizeof(kVendorFind), kVendorRepl, sizeof(kVendorRepl));
            if (getKernelVersion() < KernelVersion::Tahoe) {
                static constexpr uint8_t kChipsetFind[] = {0x81, 0xF9, 0xCF, 0x07, 0x00, 0x00, 0x72};
                static constexpr uint8_t kChipsetRepl[] = {0x81, 0xF9, 0xCF, 0x07, 0x00, 0x00, 0xEB};
                static constexpr uint8_t kChipset13Find[] = {0x81, 0xF9, 0x9E, 0x0F, 0x00, 0x00, 0x77, 0x1A};
                static constexpr uint8_t kChipset15Find[] = {0x81, 0xF9, 0x6F, 0x17, 0x00, 0x00, 0x77, 0x30};
                static constexpr uint8_t kNops[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
                KernelPatcher::findAndReplace(page, PAGE_SIZE, kChipsetFind, sizeof(kChipsetFind), kChipsetRepl, sizeof(kChipsetRepl));
                if (getKernelVersion() >= KernelVersion::Sequoia)
                    KernelPatcher::findAndReplace(page, PAGE_SIZE, kChipset15Find, sizeof(kChipset15Find), kNops, sizeof(kNops));
                else if (getKernelVersion() >= KernelVersion::Ventura)
                    KernelPatcher::findAndReplace(page, PAGE_SIZE, kChipset13Find, sizeof(kChipset13Find), kNops, sizeof(kNops));
            }
        }
    }

    if (g_patchedPagesLock) {
        // Put the patched bytes back (including any other hook in this chain,
        // e.g. BlueToolFixup) once the page passed validation.
        if (again) {
            if (validatedP && *validatedP && !(taintedP && *taintedP) &&
                memcmp(page, again->patched, PAGE_SIZE) != 0)
                memcpy(page, again->patched, PAGE_SIZE);
        } else if (memcmp(g_pageScratch, page, PAGE_SIZE) != 0) {
            // Only remember pages we actually modified. Recording (and later
            // restoring) an unmodified page would dirty a clean decmpfs page
            // and trip APFS "compressed data hash mismatch" on page-in; it also
            // churns this small ring with the thousands of untouched pages,
            // evicting real patch records so a re-validated patched page sees
            // its patched bytes and fails the signature check.
            auto &record = g_patchedPages[g_patchedPageNext];
            g_patchedPageNext = (g_patchedPageNext + 1) % kMaxPatchedPages;
            record.vp = vp;
            record.vid = vnode_vid(vp);
            record.offset = pageOffset;
            memcpy(record.original, g_pageScratch, PAGE_SIZE);
            memcpy(record.patched, page, PAGE_SIZE);
            recordTrackedVnode(vp);
        }
        IOLockUnlock(g_patchedPagesLock);
    }
}

bool CAirportMtkBtPatcher::_randomAddressInit = false;

bool CAirportMtkBtPatcher::init()
{
    DBGLOG(DRV_NAME, "%s", __PRETTY_FUNCTION__);
    callbackMtkBtPatcher = this;
    gSkipMt7921Srs = checkKernelArgument("-mtkbtno7921srs");
    gExtScanDiag = checkKernelArgument("-mtkbtextscan");
    gForceAacLc = !checkKernelArgument("-mtkbtnoaaclc");
    gFixA2dpClock = !checkKernelArgument("-mtkbtnoclkfix");
    if (gForceAacLc && getKernelVersion() < KernelVersion::Tahoe)
        SYSLOG(DRV_NAME, "[AAC] Forcing AAC-LC instead of AAC-ELD (-mtkbtnoaaclc disables)");
    if (gExtScanDiag)
        SYSLOG(DRV_NAME, "[DIAG] -mtkbtextscan enabled: native ext scan + HCI hex trace");
    if (!gHciStateLock)
        gHciStateLock = IOLockAlloc();
    if (!g_patchedPagesLock)
        g_patchedPagesLock = IOLockAlloc();
    if (!g_verifyScratchLock)
        g_verifyScratchLock = IOLockAlloc();
    if (!g_btPatchLogLock)
        g_btPatchLogLock = IOLockAlloc();
    if (getKernelVersion() < KernelVersion::Monterey) {
        lilu.onKextLoadForce(&AirportMtkBtPatcher_IOBluetoothInfo, 1,
        [](void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
            callbackMtkBtPatcher->processKext(patcher, index, address, size);
        }, this);
    } else {
        lilu.onPatcherLoadForce([](void *user, KernelPatcher &patcher) {
            callbackMtkBtPatcher->processKernel(patcher);
        }, this);
        lilu.onKextLoadForce(AirportMtkBtPatcher_MontereyKexts, arrsize(AirportMtkBtPatcher_MontereyKexts),
        [](void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
            callbackMtkBtPatcher->processKext(patcher, index, address, size);
        }, this);
    }
    return true;
}

void CAirportMtkBtPatcher::free()
{
    DBGLOG(DRV_NAME, "%s", __PRETTY_FUNCTION__);
    if (gUsbIfNotifier) {
        gUsbIfNotifier->remove();
        gUsbIfNotifier = nullptr;
    }
    if (g_btPatchLogTermNotifier) {
        g_btPatchLogTermNotifier->remove();
        g_btPatchLogTermNotifier = nullptr;
    }
    if (g_btPatchLogLock) {
        IOLockLock(g_btPatchLogLock);
        IOService *old = g_btPatchLogSvc;
        g_btPatchLogSvc = nullptr;
        IOLockUnlock(g_btPatchLogLock);
        if (old)
            old->release();
        IOLockFree(g_btPatchLogLock);
        g_btPatchLogLock = nullptr;
    }
    if (gHciStateLock) {
        IOLockFree(gHciStateLock);
        gHciStateLock = nullptr;
    }
}

static bool routeIfSafe(KernelPatcher &patcher, size_t index, KernelPatcher::RouteRequest &request,
                        mach_vm_address_t start = 0, size_t size = 0)
{
    mach_vm_address_t targetAddr = (index == KernelPatcher::KernelID)
        ? patcher.solveSymbol(index, request.symbol)
        : patcher.solveSymbol(index, request.symbol, start, size);
    if (!targetAddr) {
        SYSLOG(DRV_NAME, "failed to resolve %s, error = %d", request.symbol, patcher.getError());
        patcher.clearError();
        return false;
    }

    // Prevent Lilu panic ("previous plugin had short jump type on a multiroute function")
    // when another BT/USB patcher (e.g. MtkWirelessBT or BlueToolFixup) already wrote an E9 rel32 jump.
    const uint8_t *prologue = reinterpret_cast<const uint8_t *>(targetAddr);
    if (prologue[0] == 0xE9) {
        SYSLOG(DRV_NAME,
               "WARNING: %s already patched with short jump (conflicting BT patcher active, e.g. MtkWirelessBT/BlueToolFixup); skipping route to avoid panic",
               request.symbol);
        return false;
    }

    if (!patcher.routeMultipleLong(index, &request, 1, start, size) ||
        patcher.getError() != KernelPatcher::Error::NoError) {
        SYSLOG(DRV_NAME, "failed to route %s, error = %d", request.symbol, patcher.getError());
        patcher.clearError();
        return false;
    }

    SYSLOG(DRV_NAME, "routed %s", request.symbol);
    return true;
}

void CAirportMtkBtPatcher::processKernel(KernelPatcher &patcher)
{
    KernelPatcher::RouteRequest request("_cs_validate_page", patchedCsValidatePage, oldCsValidatePage);
    if (routeIfSafe(patcher, KernelPatcher::KernelID, request)) {
        DBGLOG(DRV_NAME, "routed _cs_validate_page");
    }
}

void CAirportMtkBtPatcher::processKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size)
{
    DBGLOG(DRV_NAME, "%s", __PRETTY_FUNCTION__);
    if (getKernelVersion() < KernelVersion::Monterey) {
        if (AirportMtkBtPatcher_IOBluetoothInfo.loadIndex == index) {
            DBGLOG(DRV_NAME, "%s", AirportMtkBtPatcher_IOBluetoothInfo.id);
            
            KernelPatcher::RouteRequest findQueueRequestRequest {
                "__ZN25IOBluetoothHostController17FindQueuedRequestEtP22BluetoothDeviceAddresstbPP21IOBluetoothHCIRequest",
                newFindQueueRequest,
                oldFindQueueRequest
            };
            routeIfSafe(patcher, index, findQueueRequestRequest, address, size);
        }
    } else {
        if (AirportMtkBtPatcher_MontereyKexts[0].loadIndex == index) {
            SYSLOG(DRV_NAME, "%s", AirportMtkBtPatcher_MontereyKexts[0].id);
            
            KernelPatcher::RouteRequest hostDeviceRequest {
                "__ZN15IOUSBHostDevice13deviceRequestEP9IOServiceRN11StandardUSB13DeviceRequestEPvP18IOMemoryDescriptorRjP19IOUSBHostCompletionj",
                newHostDeviceRequest,
                oldHostDeviceRequest
            };
            routeIfSafe(patcher, index, hostDeviceRequest, address, size);

            if (g_btPatchLogTermNotifier == nullptr) {
                OSDictionary *devMatching = IOService::serviceMatching("IOUSBHostDevice");
                if (devMatching) {
                    g_btPatchLogTermNotifier = IOService::addMatchingNotification(
                        gIOTerminatedNotification, devMatching, onBtPatchLogSvcTerminated, this, nullptr, 0);
                    devMatching->release();
                }
            }
            if (gUsbIfNotifier == nullptr) {
                OSDictionary *matching = IOService::serviceMatching("IOUSBHostInterface");
                if (matching) {
                    gUsbIfNotifier = IOService::addMatchingNotification(
                        gIOPublishNotification, matching, onUsbInterfacePublished, this, nullptr, 0);
                    matching->release();
                    SYSLOG(DRV_NAME, "[BAM] Registered IOUSBHostInterface publish notifier=%p", gUsbIfNotifier);
                }
            }
        } else if (AirportMtkBtPatcher_MontereyKexts[1].loadIndex == index) {
            SYSLOG(DRV_NAME, "%s", AirportMtkBtPatcher_MontereyKexts[1].id);
            KernelPatcher::RouteRequest apfsVerifyRequest {
                "_apfs_vnop_verify",
                patchedApfsVnopVerify,
                oldApfsVnopVerify
            };
            routeIfSafe(patcher, index, apfsVerifyRequest, address, size);
        }
    }
}

#pragma mark - For Bigsur-, patch unhandled 0x2019 opcode

#define HCI_OP_LE_START_ENCRYPTION 0x2019

IOReturn CAirportMtkBtPatcher::newFindQueueRequest(void *that, unsigned short arg1, void *addr, unsigned short arg2, bool arg3, void **hciRequestPtr)
{
    IOReturn ret = FunctionCast(newFindQueueRequest, callbackMtkBtPatcher->oldFindQueueRequest)(that, arg1, addr, arg2, arg3, hciRequestPtr);
    if (ret != 0 && arg1 == HCI_OP_LE_START_ENCRYPTION) {
        ret = FunctionCast(newFindQueueRequest, callbackMtkBtPatcher->oldFindQueueRequest)(that, arg1, addr, 0xffff, arg3, hciRequestPtr);
        DBGLOG(DRV_NAME, "%s ret: %d arg1: 0x%04x arg2: 0x%04x arg3: %d ptr: %p", __FUNCTION__, ret, arg1, arg2, arg3, *hciRequestPtr);
    }
    return ret;
}

#pragma mark - For Monterey+ patch for intercept HCI REQ and RESP

// Hardcoded Random Address HCI Command
const uint8_t randomAddressHci[9] = {0x05, 0x20, 0x06, 0x94, 0x50, 0x64, 0xD0, 0x78, 0x6B};

#define MAX_HCI_BUF_LEN                 255
#define HCI_OP_RESET                    0x0c03
#define HCI_OP_LE_SET_EVENT_MASK        0x2001
#define HCI_OP_LE_SET_RANDOM_ADDR       0x2005
#define HCI_OP_LE_SET_SCAN_PARAM        0x200B
#define HCI_OP_LE_SET_SCAN_ENABLE       0x200C
#define HCI_OP_LE_SET_ADV_SET_RAND_ADDR 0x2035
#define HCI_OP_LE_SET_EXT_ADV_PARAMS    0x2036
#define HCI_OP_LE_SET_EXT_ADV_DATA      0x2037
#define HCI_OP_LE_SET_EXT_SCAN_RSP_DATA 0x2038
#define HCI_OP_LE_SET_EXT_ADV_ENABLE    0x2039
#define HCI_OP_LE_READ_MAX_ADV_DATA_LEN 0x203A
#define HCI_OP_LE_READ_NUM_ADV_SETS     0x203B
#define HCI_OP_LE_REMOVE_ADV_SET        0x203C
#define HCI_OP_LE_CLEAR_ADV_SETS        0x203D
#define HCI_OP_LE_SET_EXT_SCAN_PARAMS   0x2041
#define HCI_OP_LE_SET_EXT_SCAN_ENABLE   0x2042
#define HCI_OP_LE_CREATE_CONN           0x200D
#define HCI_OP_LE_EXT_CREATE_CONN       0x2043
#define HCI_OP_LE_SET_PHY               0x2032
#define HCI_OP_LE_SET_DATA_LEN          0x2022

// LE Set Event Mask, byte 1 bit 4 (mask bit 12): LE Extended Advertising
// Report. bluetoothd leaves this bit off for third-party controllers; with the
// extended-scan path forced on, the MT7921/MT7961 then scans but never reports
// a single advertisement, so BLE discovery (AirDrop) sees nothing.
#define HCI_LE_EVENT_MASK_EXT_ADV_REPORT 0x10

struct MtkAdvHandleState {
    uint8_t ownAddrType;
    bool paramsSet;
    bool addrSent;
    bool hasLastAddr;
    uint8_t lastAddr[6];
};

static MtkAdvHandleState gAdvHandles[8] = {};
static uint32_t gExtAdvLogCount = 0;

static bool isTrackedExtAdvOpcode(uint16_t opcode)
{
    return opcode == HCI_OP_RESET ||
           opcode == HCI_OP_LE_SET_RANDOM_ADDR ||
           opcode == HCI_OP_LE_SET_SCAN_PARAM ||
           (opcode >= HCI_OP_LE_SET_ADV_SET_RAND_ADDR && opcode <= HCI_OP_LE_CLEAR_ADV_SETS) ||
           opcode == HCI_OP_LE_SET_EXT_SCAN_PARAMS ||
           opcode == HCI_OP_LE_SET_EXT_SCAN_ENABLE;
}

static bool isTargetMtkBtHostDevice(void *that)
{
    if (!that)
        return false;
    IOService *dev = static_cast<IOService *>(that);
    if (dev->getProperty("FirmwareLoaded") == kOSBooleanTrue)
        return true;
    auto *vidObj = OSDynamicCast(OSNumber, dev->getProperty("idVendor"));
    auto *pidObj = OSDynamicCast(OSNumber, dev->getProperty("idProduct"));
    if (!vidObj || !pidObj)
        return false;
    return MtkBtIds::isKnownMtkBtUsbId(vidObj->unsigned32BitValue(), pidObj->unsigned32BitValue());
}

IOReturn CAirportMtkBtPatcher::newHostDeviceRequest(void *that, IOService *provider, StandardUSB::DeviceRequest &request, void *data, IOMemoryDescriptor *descriptor, unsigned int &length, IOUSBHostCompletion *completion, unsigned int timeout)
{
    HciCommandHdr *hdr = nullptr;
    uint32_t hdrLen = 0;
    char hciBuf[MAX_HCI_BUF_LEN] = {0};
    // LE Set Event Mask must be re-sent *after* bluetoothd's own command (which
    // clears the extended-report bit); the send therefore happens just before the
    // hook returns, not while the peeked command is being classified.
    bool needSendEventMask = false;

    // Inspect only Class Host-to-Device HCI control requests (bRequest == 0) aimed
    // at our MediaTek Bluetooth controller. Non-BT USB devices (audio DACs, HID,
    // hubs) must never have async descriptors prepared/completed or HCI patched.
    const bool isOutHciReq = ((request.bmRequestType & 0xE0) == 0x20) &&
                             request.bRequest == 0 &&
                             isTargetMtkBtHostDevice(that);
    // -mtkbtextscan: log every HCI (bRequest == 0) control request that reaches
    // the patcher, with its data/descriptor state, so we can see whether the LE
    // scan/connection commands are issued at all and why the HCI peek is skipped.
    if (gExtScanDiag && request.bRequest == 0) {
        btPatchLog("REQ bmReq=0x%02x wLen=%u data=%p desc=%p target=%d\n",
                   request.bmRequestType, request.wLength, data, descriptor,
                   isTargetMtkBtHostDevice(that) ? 1 : 0);
    }
    if (isOutHciReq) {
        if (data == nullptr) {
            if (descriptor != nullptr) {
                IOByteCount descLen = descriptor->getLength();
                if (descLen > 0) {
                    const void *bytes = nullptr;
                    /*
                     * IOBufferMemoryDescriptor: getBytesNoCopy() is safe and
                     * does not touch prepare state. bluetoothd's control-request
                     * buffer is a general IOGeneralMemoryDescriptor; on Sequoia
                     * it arrives unprepared, so wire it for the copy and
                     * complete it again before forwarding the original request
                     * (the same sequence BTLEAdvFixup uses on Sequoia).
                     */
                    if (auto *memDesc = OSDynamicCast(IOBufferMemoryDescriptor, descriptor))
                        bytes = memDesc->getBytesNoCopy();
                    if (bytes != nullptr) {
                        hdrLen = (uint32_t)min(descLen, (IOByteCount)MAX_HCI_BUF_LEN);
                        memcpy(hciBuf, bytes, hdrLen);
                    } else if (descriptor->prepare(kIODirectionOut) == kIOReturnSuccess) {
                        hdrLen = (uint32_t)min(descLen, (IOByteCount)MAX_HCI_BUF_LEN);
                        descriptor->readBytes(0, hciBuf, hdrLen);
                        descriptor->complete(kIODirectionOut);
                    }
                }
            }
            if (hdrLen >= 3)
                hdr = (HciCommandHdr *)hciBuf;
        } else if (request.wLength >= 3) {
            // Copy so the event-mask rewrite below never writes into bluetoothd's
            // (read-only) command buffer.
            hdrLen = min((uint32_t)request.wLength, (uint32_t)MAX_HCI_BUF_LEN);
            memcpy(hciBuf, data, hdrLen);
            hdr = (HciCommandHdr *)hciBuf;
        }
    }

    if (hdr && hdrLen >= 3) {
        // In diagnostic mode suppress the 0xFC6F (WMT event read) flood so the
        // LE scan/connection DIAG entries below survive in the 16 KiB ring.
        if (!gExtScanDiag || hdr->opcode != 0xFC6F)
            btPatchLog("HCI op=0x%04x len=%u bmReq=0x%02x\n",
                       hdr->opcode, hdr->len, request.bmRequestType);
        // -mtkbtextscan: hex-dump the first HCI commands (bounded) so the native
        // extended-scan / WMT-vendor-scan parameters can be captured and compared
        // against Linux hci_le_set_ext_scan_param_sync. Logging every command
        // (not just LE opcodes) reveals whether MTK uses WMT vendor scan.
        static uint32_t sDiagHexCount = 0;
        if (gExtScanDiag && sDiagHexCount < 80) {
            ++sDiagHexCount;
            static const char kHexDig[] = "0123456789abcdef";
            const uint8_t *raw = reinterpret_cast<const uint8_t *>(hdr);
            char hex[24 * 3 + 1];
            uint32_t n = hdrLen < 24 ? hdrLen : 24;
            uint32_t p = 0;
            for (uint32_t i = 0; i < n; ++i) {
                hex[p++] = ' ';
                hex[p++] = kHexDig[raw[i] >> 4];
                hex[p++] = kHexDig[raw[i] & 0xF];
            }
            hex[p] = 0;
            btPatchLog("DIAG op=0x%04x len=%u:%s\n", hdr->opcode, hdrLen, hex);
        }
        bool doHexLog = false;
        uint32_t logSeq = 0;
        bool needSendRandomAddr = false;
        uint8_t replayHandles[8] = {};
        uint8_t replayAddrs[8][6] = {};
        bool replayHasCached[8] = {};
        uint8_t replayCount = 0;

        if (gHciStateLock) IOLockLock(gHciStateLock);
        if (isTrackedExtAdvOpcode(hdr->opcode) && gExtAdvLogCount < 80) {
            logSeq = ++gExtAdvLogCount;
            doHexLog = ADDPR(debugEnabled);
        }

        if (hdr->opcode == HCI_OP_RESET) {
            _randomAddressInit = false;
            gExtAdvLogCount = 0;
            for (int i = 0; i < 8; ++i) {
                gAdvHandles[i].paramsSet = false;
                gAdvHandles[i].addrSent = false;
            }
        } else if ((getKernelVersion() < KernelVersion::Tahoe || gExtScanDiag) &&
                   hdr->opcode == HCI_OP_LE_SET_EVENT_MASK && hdr->len == 8 && hdrLen >= 11 &&
                   (hciBuf[4] & HCI_LE_EVENT_MASK_EXT_ADV_REPORT) == 0) {
            // bluetoothd omits the LE Extended Advertising Report bit for
            // third-party controllers, so an extended scan never delivers a
            // report on the MT7921/MT7961. Re-send the mask with the bit set.
            needSendEventMask = true;
        } else if (hdr->opcode == HCI_OP_LE_SET_RANDOM_ADDR) {
            // Host already programmed a real random address (CA); never overwrite it
            // with the fallback dummy address on subsequent 0x200B/0x2041 commands.
            _randomAddressInit = true;
        } else if (hdr->opcode == HCI_OP_LE_CLEAR_ADV_SETS) {
            for (int i = 0; i < 8; ++i) {
                gAdvHandles[i].paramsSet = false;
                gAdvHandles[i].addrSent = false;
            }
        } else if (hdr->opcode == HCI_OP_LE_REMOVE_ADV_SET && hdr->len >= 1 && hdrLen >= 4) {
            uint8_t handle = hdr->data[0];
            if (handle < 8) {
                gAdvHandles[handle].paramsSet = false;
                gAdvHandles[handle].addrSent = false;
            }
        } else if (hdr->opcode == HCI_OP_LE_SET_ADV_SET_RAND_ADDR && hdr->len == 7 && hdrLen >= 10) {
            uint8_t handle = hdr->data[0];
            if (handle < 8) {
                memcpy(gAdvHandles[handle].lastAddr, &hdr->data[1], 6);
                gAdvHandles[handle].hasLastAddr = true;
                // Stock MT7922 rejects 0x2035 with 0x42 (Unknown Advertising Identifier)
                // if sent before 0x2036 creates the advertising set. Only mark addrSent
                // when paramsSet is already true; otherwise we replay this exact real
                // address right before 0x2039 after 0x2036 has created the handle.
                if (gAdvHandles[handle].paramsSet)
                    gAdvHandles[handle].addrSent = true;
                DBGLOG(DRV_NAME, "[HCI 0x2035] handle=%u paramsSet=%u addr=%02x:%02x:%02x:%02x:%02x:%02x",
                       handle, gAdvHandles[handle].paramsSet ? 1 : 0,
                       hdr->data[6], hdr->data[5], hdr->data[4],
                       hdr->data[3], hdr->data[2], hdr->data[1]);
            }
        } else if (hdr->opcode == HCI_OP_LE_SET_EXT_ADV_PARAMS && hdr->len == 25 && hdrLen >= 28) {
            uint8_t handle = hdr->data[0];
            if (handle < 8) {
                gAdvHandles[handle].ownAddrType = hdr->data[10];
                gAdvHandles[handle].paramsSet = true;
            }
        } else if ((hdr->opcode == HCI_OP_LE_SET_SCAN_PARAM || hdr->opcode == HCI_OP_LE_SET_EXT_SCAN_PARAMS) && !_randomAddressInit) {
            _randomAddressInit = true;
            needSendRandomAddr = true;
        } else if (hdr->opcode == HCI_OP_LE_SET_EXT_ADV_ENABLE && hdr->len >= 2 && hdrLen >= 5) {
            uint8_t enable = hdr->data[0];
            uint8_t numSets = hdr->data[1];
            if (enable == 1) {
                for (uint8_t i = 0; i < numSets && replayCount < 8; ++i) {
                    size_t off = 2 + (size_t)i * 4;
                    if (3 + off >= hdrLen)
                        break;
                    uint8_t handle = hdr->data[off];
                    if (handle < 8 &&
                        (gAdvHandles[handle].ownAddrType == 1 || gAdvHandles[handle].ownAddrType == 3) &&
                        !gAdvHandles[handle].addrSent) {
                        gAdvHandles[handle].addrSent = true;
                        replayHandles[replayCount] = handle;
                        replayHasCached[replayCount] = gAdvHandles[handle].hasLastAddr;
                        if (gAdvHandles[handle].hasLastAddr)
                            memcpy(replayAddrs[replayCount], gAdvHandles[handle].lastAddr, 6);
                        ++replayCount;
                    }
                }
            }
        }
        if (gHciStateLock) IOLockUnlock(gHciStateLock);

        if (doHexLog) {
            size_t dumpLen = min((size_t)hdrLen, (size_t)40);
            const char *dump = _hexDumpHCIData((uint8_t *)hdr, dumpLen);
            if (dump) {
                DBGLOG(DRV_NAME, "[HCI #%u] bmReq=0x%02x bReq=0x%02x op=0x%04x len=%u total=%u data=%s",
                       logSeq, request.bmRequestType, request.bRequest,
                       hdr->opcode, hdr->len, hdrLen, dump);
                IOFree((void *)dump, dumpLen * 3 + 1);
            }
        }

        if (needSendRandomAddr) {
            StandardUSB::DeviceRequest randReq = {};
            randReq.bmRequestType = request.bmRequestType;
            randReq.bRequest = request.bRequest;
            randReq.wIndex = request.wIndex;
            randReq.wValue = request.wValue;
            randReq.wLength = sizeof(randomAddressHci);
            unsigned int randLen = sizeof(randomAddressHci);
            auto *randDesc = IOBufferMemoryDescriptor::withBytes(randomAddressHci, sizeof(randomAddressHci), kIODirectionOut);
            if (randDesc != nullptr) {
                if (randDesc->prepare(kIODirectionOut) == kIOReturnSuccess) {
                    unsigned int randTimeout = timeout > 0 ? min(timeout, 2000U) : 2000U;
                    IOReturn ret = FunctionCast(newHostDeviceRequest, callbackMtkBtPatcher->oldHostDeviceRequest)(
                        that, provider, randReq, nullptr, randDesc, randLen, nullptr, randTimeout);
                    randDesc->complete(kIODirectionOut);
                    SYSLOG(DRV_NAME, "[PATCH] Sent 0x2005 before 0x%04x ret=0x%x", hdr->opcode, ret);
                }
                randDesc->release();
            }
        }

        for (uint8_t idx = 0; idx < replayCount; ++idx) {
            uint8_t handle = replayHandles[idx];
            uint8_t setAddrCmd[10] = {
                0x35, 0x20, 0x07, handle,
                0x6B, 0x78, 0xD0, 0x64, 0x50, (uint8_t)(0xC0 | handle)
            };
            if (replayHasCached[idx])
                memcpy(&setAddrCmd[4], replayAddrs[idx], 6);
            StandardUSB::DeviceRequest setAddrReq = request;
            setAddrReq.wLength = sizeof(setAddrCmd);
            unsigned int setAddrLen = sizeof(setAddrCmd);
            auto *desc = IOBufferMemoryDescriptor::withBytes(setAddrCmd, sizeof(setAddrCmd), kIODirectionOut);
            if (desc) {
                if (desc->prepare(kIODirectionOut) == kIOReturnSuccess) {
                    unsigned int cmdTimeout = timeout > 0 ? min(timeout, 2000U) : 2000U;
                    IOReturn ret = FunctionCast(newHostDeviceRequest, callbackMtkBtPatcher->oldHostDeviceRequest)(
                        that, provider, setAddrReq, nullptr, desc, setAddrLen, nullptr, cmdTimeout);
                    desc->complete(kIODirectionOut);
                    SYSLOG(DRV_NAME, "[PATCH] Replayed 0x2035 handle=%u (cached=%u) addr=%02x:%02x:%02x:%02x:%02x:%02x ret=0x%x",
                           handle, replayHasCached[idx] ? 1 : 0,
                           setAddrCmd[9], setAddrCmd[8], setAddrCmd[7],
                           setAddrCmd[6], setAddrCmd[5], setAddrCmd[4], ret);
                }
                desc->release();
            }
        }
    }
    IOReturn result = FunctionCast(newHostDeviceRequest, callbackMtkBtPatcher->oldHostDeviceRequest)(
        that, provider, request, data, descriptor, length, completion, timeout);
    // Re-send LE Set Event Mask *after* bluetoothd's own command has been
    // accepted: the original clears the extended-report bit, so only this second
    // command leaves the controller reporting extended advertisements.
    if (needSendEventMask && result == kIOReturnSuccess) {
        uint8_t maskCmd[11];
        memcpy(maskCmd, hciBuf, sizeof(maskCmd));
        maskCmd[4] |= HCI_LE_EVENT_MASK_EXT_ADV_REPORT;
        StandardUSB::DeviceRequest maskReq = request;
        maskReq.wLength = sizeof(maskCmd);
        unsigned int maskLen = sizeof(maskCmd);
        auto *maskDesc = IOBufferMemoryDescriptor::withBytes(maskCmd, sizeof(maskCmd), kIODirectionOut);
        if (maskDesc != nullptr) {
            if (maskDesc->prepare(kIODirectionOut) == kIOReturnSuccess) {
                unsigned int maskTimeout = timeout > 0 ? min(timeout, 2000U) : 2000U;
                IOReturn ret = FunctionCast(newHostDeviceRequest, callbackMtkBtPatcher->oldHostDeviceRequest)(
                    that, provider, maskReq, nullptr, maskDesc, maskLen, nullptr, maskTimeout);
                maskDesc->complete(kIODirectionOut);
                btPatchLog("LE event mask: set LE Extended Advertising Report bit ret=0x%x\n", ret);
            }
            maskDesc->release();
        }
    }
    return result;
}
