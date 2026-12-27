//
//  AirportMtkBtFw.cpp
//  AirportMtkBtFw
//
//  Created by laobamac on 2026/5/30.
//  Copyright © 2026 Aswini Soni (@Arxusion). All rights reserved.
//

#include "BtMtk.h"

#include "AirportMtkBtFw.hpp"
#include <libkern/libkern.h>
#include <libkern/OSKextLib.h>
#include <libkern/version.h>
#include <libkern/OSTypes.h>
#include <IOKit/usb/StandardUSB.h>
#include <IOKit/IOMessage.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include "Hci.h"
#include "linux.h"
#include "Log.h"

#define super IOService
OSDefineMetaClassAndStructors(AirportMtkBtFw, IOService)

enum { kMyOffPowerState = 0, kMyOnPowerState = 1 };

/*
 * Linux btusb_mtk_reset() recovery mirror.
 *
 * When BT firmware setup fails, BtMtk::subsystemReset() has already toggled
 * BTSYS over the USB UHW control pipe; the MTK core then yanks itself off the
 * bus. Linux follows that with usb_queue_reset_device() to force a clean USB
 * re-enumeration so the next probe runs against the reset core. On macOS the
 * equivalent is IOUSBHostDevice::reset(), but it must not run on the port
 * workloop (start() may be called there), so we bounce it to a kernel thread
 * call and keep the device retained across the hand-off.
 */
namespace {
struct BtReenumCtx {
    thread_call_t    call;
    IOUSBHostDevice *dev;
};

void btReenumCallback(void *arg, void *)
{
    auto *ctx = static_cast<BtReenumCtx *>(arg);
    if (!ctx)
        return;
    IOUSBHostDevice *dev = ctx->dev;
    thread_call_t call = ctx->call;
    IOFree(ctx, sizeof(*ctx));
    if (dev) {
        (void)dev->reset();
        dev->release();
    }
    if (call)
        thread_call_free(call);
}
}  // namespace

/* ---- persistent bring-up log (see Log.h) ---- */

static char            g_btLog[16384];
static size_t          g_btLogLen = 0;
static IOLock         *g_btLogLock = nullptr;
static IOUSBHostDevice *g_btLogDev = nullptr;

void btFwLogBind(IOUSBHostDevice *dev)
{
    if (!g_btLogLock)
        g_btLogLock = IOLockAlloc();
    if (!g_btLogLock) {
        g_btLogDev = dev;
        return;
    }
    IOLockLock(g_btLogLock);
    g_btLogDev = dev;
    IOLockUnlock(g_btLogLock);
}

static void btFwLogPublish(void)
{
    if (!g_btLogDev || g_btLogDev->isInactive() || g_btLogLen == 0)
        return;
    OSString *str = OSString::withCString(g_btLog);
    if (str) {
        g_btLogDev->setProperty("MtkBtFwLog", str);
        str->release();
    }
}

void btFwLogAppend(const char *fmt, ...)
{
    char line[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    IOLog("%s: %s", "AirportMtkBtFw", line);

    if (!g_btLogLock)
        return;

    IOLockLock(g_btLogLock);
    size_t n = strlen(line);
    if (g_btLogLen + n + 1 >= sizeof(g_btLog)) {
        /* Keep the most recent half when the ring overflows. */
        size_t keep = sizeof(g_btLog) / 2;
        memmove(g_btLog, g_btLog + (g_btLogLen - keep), keep);
        g_btLogLen = keep;
    }
    memcpy(g_btLog + g_btLogLen, line, n);
    g_btLogLen += n;
    g_btLog[g_btLogLen] = '\0';
    btFwLogPublish();
    IOLockUnlock(g_btLogLock);
}

#define kIOPMPowerOff 0

static IOPMPowerState myTwoStates[2] =
{
    {1, kIOPMPowerOff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

bool AirportMtkBtFw::init(OSDictionary *dictionary)
{
    btFwLogBind(nullptr);   /* allocate the log lock before the first XYLog */
    XYLog("Driver init()\n");
    return super::init(dictionary);
}

void AirportMtkBtFw::free()
{
    XYLog("Driver free()\n");
    super::free();
}

bool AirportMtkBtFw::start(IOService *provider)
{
    XYLog("Driver Start()\n");
    char fwName[64] {};
    m_pDevice = OSDynamicCast(IOUSBHostDevice, provider);
    if (m_pDevice == NULL) {
        XYLog("Driver Start fail, not usb device\n");
        return false;
    }
    btFwLogBind(m_pDevice);
    if (!super::start(provider)) {
        m_pDevice = nullptr;
        return false;
    }

    PMinit();
    registerPowerDriver(this, myTwoStates, 2);
    provider->joinPMtree(this);
    makeUsable();

    if (!m_pDevice->open(this)) {
        XYLog("start fail, can not open device\n");
        publishReg(false, nullptr);
        cleanUp();
        PMstop();
        super::stop(provider);
        return false;
    }

    m_pDevice->setProperty("FirmwareLoaded", false);
    m_pBTMtk = new BtMtk();
    if (!m_pBTMtk || !m_pBTMtk->initWithDevice(this, m_pDevice)) {
        XYLog("start fail, can not init device\n");
        publishReg(false, nullptr);
        cleanUp();
        PMstop();
        super::stop(provider);
        return false;
    }

    XYLog("BT init succeed\n");
    if (!m_pBTMtk->setup()) {
        const char *fwStatus = m_pBTMtk->getStatus();
        // Surface the furthest setup step reached so `ioreg` shows why the
        // firmware handoff failed even though IOLog has already rotated.
        if (m_pDevice)
            m_pDevice->setProperty("MtkBtFwStatus", fwStatus);

        /*
         * Warm-reboot recovery (Linux btusb_mtk_reset + usb_queue_reset_device):
         * BtMtk already toggled BTSYS over USB UHW, so the MTK core is going
         * to yank itself off the bus. Force IOUSBHostDevice to reset and
         * re-enumerate so the next probe runs against the freshly reset core
         * instead of retrying on the now-stale handle (the 8x connect/dead
         * warm-reboot loop). Bounded to 3 attempts so a genuinely dead core
         * still terminates. Disable with -mtkbtfwresetoff.
         */
        static uint32_t sReenumAttempts = 0;
        int disableReenum = 0;
        const bool allowReenum =
            !PE_parse_boot_argn("-mtkbtfwresetoff", &disableReenum, sizeof(disableReenum));
        IOUSBHostDevice *dev = m_pDevice;
        const bool wantReset = allowReenum && dev && sReenumAttempts < 3;
        if (wantReset) {
            sReenumAttempts++;
            dev->setProperty("MtkBtFwResetAttempts",
                             static_cast<unsigned long long>(sReenumAttempts), 32);
        }
        XYLog("BT setup failed (%s); USB re-enumerate=%d attempt=%u\n",
              fwStatus ? fwStatus : "?", wantReset ? 1 : 0, sReenumAttempts);

        publishReg(false, nullptr);
        OSSafeReleaseNULL(m_pBTMtk);
        if (m_pDevice && m_pDevice->isOpen(this))
            m_pDevice->close(this);
        m_pDevice = nullptr;
        PMstop();
        super::stop(provider);

        if (wantReset) {
            auto *ctx = static_cast<BtReenumCtx *>(IOMalloc(sizeof(BtReenumCtx)));
            if (ctx) {
                thread_call_t call = thread_call_allocate(btReenumCallback, ctx);
                if (call) {
                    ctx->call = call;
                    ctx->dev = dev;   /* keep alive across the async reset */
                    dev->retain();
                    thread_call_enter_delayed(
                        call, mach_absolute_time() + 100ULL * 1000 * 1000);
                } else {
                    IOFree(ctx, sizeof(*ctx));
                }
            }
        }
        return false;
    }
    m_pBTMtk->getFirmwareName(fwName, sizeof(fwName));
    // Publish firmware-ready properties before releasing exclusive ownership
    // so bluetoothd observes the final state as soon as it can open the device.
    m_pDevice->setProperty("MtkBtFwStatus", m_pBTMtk->getStatus());
    publishReg(true, fwName);
    OSSafeReleaseNULL(m_pBTMtk);
    m_pDevice->close(this);
    m_pDevice = nullptr;
    return true;
}

void AirportMtkBtFw::publishReg(bool isSucceed, const char *fwName)
{
    m_pDevice->setProperty("FirmwareLoaded", isSucceed);
    if (isSucceed && fwName) {
        OSString *fwNameString = OSString::withCString(fwName);
        if (fwNameString) {
            setProperty("fw_name", fwNameString);
            fwNameString->release();
        }
    }
    if (isSucceed && version_major >= 21) {
        m_pDevice->setName("Bluetooth USB Host Controller");
    }
}

void AirportMtkBtFw::cleanUp()
{
    XYLog("Clean up...\n");
    OSSafeReleaseNULL(m_pBTMtk);
    if (m_pDevice) {
        if (m_pDevice->isOpen(this)) {
            m_pDevice->close(this);
        }
        m_pDevice = NULL;
    }
}

IOReturn AirportMtkBtFw::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice)
{
    return IOPMAckImplied;
}

void AirportMtkBtFw::stop(IOService *provider)
{
    XYLog("Driver Stop()\n");
    btFwLogBind(nullptr);   /* the device is going away; never touch it again */
    PMstop();
    super::stop(provider);
}

/*
 * XNU calls systemWillShutdown() for every power-plane driver on system
 * shutdown/restart (leaf-to-root) with kIOMessageSystemWillPowerOff (0x250) or
 * kIOMessageSystemWillRestart (0x310). This is the correct place to send the
 * MediaTek "disable BT protocol" WMT command (Linux btusb_mtk_shutdown()):
 * bluetoothd has stopped by now, so the device is free to open, and leaving
 * the core in the "disabled" state makes the next warm boot re-present usable
 * USB EP0 descriptors instead of stale "running" ones. We then ack via
 * super::systemWillShutdown() so the shutdown does not time out.
 */
void AirportMtkBtFw::systemWillShutdown(IOOptionBits specifier)
{
    XYLog("Driver systemWillShutdown(0x%x)\n", (unsigned int)specifier);
    if (specifier == kIOMessageSystemWillPowerOff ||
        specifier == kIOMessageSystemWillRestart) {
        IOUSBHostDevice *dev = OSDynamicCast(IOUSBHostDevice, getProvider());
        if (dev) {
            const bool alreadyOpen = dev->isOpen(this);
            if (alreadyOpen || dev->open(this)) {
                /* HCI WMT: opcode 0xFC6F, dir=1, op=FUNC_CTRL(6), flag=0,
                   dlen=2, param=0 (disable BT protocol). */
                uint8_t cmd[9] = { 0x6F, 0xFC, 0x06, 0x01, 0x06, 0x02, 0x00, 0x00, 0x00 };
                StandardUSB::DeviceRequest req;
                req.bmRequestType = makeDeviceRequestbmRequestType(
                    kRequestDirectionOut, kRequestTypeClass, kRequestRecipientDevice);
                req.bRequest = 0;
                req.wValue = 0;
                req.wIndex = 0;
                req.wLength = sizeof(cmd);
                uint32_t actual = 0;
                IOReturn rv = dev->deviceRequest(this, req, cmd, actual, 2000);
                XYLog("BT shutdown disable: rv=0x%x actual=%u\n", rv, actual);
                if (rv == kIOReturnSuccess && actual == sizeof(cmd)) {
                    uint8_t evt[64] {};
                    actual = 0;
                    rv = USBDeviceController::readDeviceWMTEvent(dev, this, evt, sizeof(evt), &actual, 500);
                    // Short FUNC_CTRL reply (flag), or extended reply (BE status).
                    const bool ack = rv == kIOReturnSuccess && evt[0] == HCI_EV_WMT &&
                        evt[1] + 2U == actual && evt[2] == 2 && evt[3] == BTMTK_WMT_FUNC_CTRL &&
                        evt[5] == 0 && ((actual == 7 && evt[4] == 1 && evt[6] == 0) ||
                        (actual == 9 && evt[4] == 3 && evt[7] == 4 && evt[8] == 4));
                    XYLog("BT shutdown FUNC_CTRL reply: ack=%d rv=0x%x len=%u\n", ack, rv, actual);
                }
                if (!alreadyOpen)
                    dev->close(this);
            } else {
                XYLog("BT shutdown: could not open device; disable skipped\n");
            }
        }
    }
    super::systemWillShutdown(specifier);
}

IOService *AirportMtkBtFw::probe(IOService *provider, SInt32 *score)
{
    XYLog("Driver Probe()\n");
    if (!super::probe(provider, score)) {
        XYLog("super probe failed\n");
        return NULL;
    }
    m_pDevice = OSDynamicCast(IOUSBHostDevice, provider);
    if (!m_pDevice) {
        XYLog("is not usb device\n");
        return NULL;
    }
    UInt16 vendorID = USBToHost16(m_pDevice->getDeviceDescriptor()->idVendor);
    UInt16 productID = USBToHost16(m_pDevice->getDeviceDescriptor()->idProduct);
    XYLog("name=%s, class=%s, vendorID=0x%04X, productID=0x%04X\n",
          m_pDevice->getName(), provider->metaClass->getClassName(), vendorID, productID);
    m_pDevice = NULL;
    return this;
}
