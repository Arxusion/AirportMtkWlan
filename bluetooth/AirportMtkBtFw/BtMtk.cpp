//
//  BtMtk.cpp
//  AirportMtkBtFw
//
//  Created by laobamac on 2026/5/30.
//  Copyright © 2026 Aswini Soni (@Arxusion). All rights reserved.
//

#include "BtMtk.h"
#include "Log.h"
#include "FwData.h"
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#define super OSObject
OSDefineMetaClassAndStructors(BtMtk, OSObject)

bool BtMtk::initWithDevice(IOService *client, IOUSBHostDevice *dev)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    if (!super::init()) {
        return false;
    }

    m_pUSBDeviceController = new USBDeviceController();
    if (!m_pUSBDeviceController || !m_pUSBDeviceController->init(client, dev)) {
        return false;
    }
    if (!m_pUSBDeviceController->initConfiguration()) {
        return false;
    }
    if (!m_pUSBDeviceController->findInterface()) {
        return false;
    }
    if (!m_pUSBDeviceController->findPipes()) {
        return false;
    }
    return true;
}

void BtMtk::free()
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    OSSafeReleaseNULL(m_pUSBDeviceController);
    super::free();
}

bool BtMtk::setup()
{
    return setupUsb();
}

bool BtMtk::shutdown()
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    return enableBluetoothProtocol(false);
}

bool BtMtk::getFirmwareName(char *fwname, size_t len)
{
    if (!fwname || len == 0) {
        return false;
    }
    strncpy(fwname, m_loadedFirmwareName, len - 1);
    fwname[len - 1] = '\0';
    return true;
}

bool BtMtk::setupUsb()
{
    u32 devId = 0;
    u32 fwVersion = 0;
    u32 fwFlavor = 0;
    char fwname[64] {};

    if (!readDeviceId(0x80000008, &devId)) {
        XYLog("Failed to get initial device id\n");
        return false;
    }

    if (!devId || devId != 0x7663) {
        if (!readDeviceId(MTK_BT_READ_DEV_ID, &devId)) {
            XYLog("Failed to get device id\n");
            m_status = "fail-read-dev-id";
            return false;
        }
        if (!readDeviceId(0x80021004, &fwVersion)) {
            XYLog("Failed to get firmware version\n");
            m_status = "fail-read-fw-ver";
            return false;
        }
        if (!readDeviceId(0x70010020, &fwFlavor)) {
            XYLog("Failed to get firmware flavor\n");
            m_status = "fail-read-fw-flavor";
            return false;
        }
        fwFlavor = (fwFlavor & 0x00000080) >> 7;
    }

    m_devId = devId;
    m_fwVersion = fwVersion;
    m_fwFlavor = fwFlavor;
    m_status = "dev-id-ok";
    XYLog("MediaTek dev_id=0x%04x fw_version=0x%08x fw_flavor=%u\n", devId, fwVersion, fwFlavor);

    switch (devId) {
        case 0x7922:
        case 0x7961:
            if (!buildFirmwareName(fwname, sizeof(fwname), devId, fwVersion, fwFlavor)) {
                m_status = "fail-fw-name";
                return false;
            }
            m_status = "fw-upload";
            if (!setup79xxOnce(fwname, devId)) {
                /*
                 * Linux btusb_mtk_reset(): toggle BTSYS over the USB UHW pipe.
                 * The MTK core then yanks itself off the bus; retrying the
                 * firmware download synchronously here would run against the
                 * now-stale handle (the warm-reboot 8x connect/dead loop).
                 * Return false and let AirportMtkBtFw::start() force USB
                 * re-enumeration so a fresh probe runs on the reset core.
                 */
                XYLog("MediaTek BT setup failed for 0x%04x, resetting BTSYS for re-enumeration\n",
                      devId);
                m_status = "reset-for-reenum";
                (void)subsystemReset(devId);
                return false;
            }
            strncpy(m_loadedFirmwareName, fwname, sizeof(m_loadedFirmwareName) - 1);
            m_loadedFirmwareName[sizeof(m_loadedFirmwareName) - 1] = '\0';
            m_status = "ok";
            XYLog("MediaTek device setup complete\n");
            return true;
        default:
            XYLog("Unsupported MediaTek hardware variant: 0x%08x\n", devId);
            m_status = "fail-unsupported";
            return false;
    }
}

bool BtMtk::setup79xxOnce(const char *fwname, u32 devId)
{
    if (!setupFirmware79xx(fwname, devId)) {
        XYLog("Failed to set up firmware: %s\n", fwname);
        m_status = "fail-fw-download";
        return false;
    }
    if (!uhwRegWrite(MTK_EP_RST_OPT, MTK_EP_RST_IN_OUT_OPT)) {
        m_status = "fail-ep-rst-opt";
        return false;
    }
    if (!enableBluetoothProtocol(true)) {
        XYLog("Failed to enable Bluetooth protocol\n");
        m_status = "fail-func-ctrl";
        return false;
    }
    if (!verifyHciController()) {
        XYLog("Firmware activated but HCI handoff verification failed\n");
        m_status = "fail-hci-verify";
        return false;
    }
    return true;
}

bool BtMtk::buildFirmwareName(char *fwname, size_t len, u32 devId, u32 fwVersion, u32 fwFlavor)
{
    if (!fwname || len == 0) {
        return false;
    }

    if (devId == 0x7961 && fwFlavor) {
        snprintf(fwname, len, "BT_RAM_CODE_MT%04x_1a_%x_hdr.bin",
                 devId & 0xffff, (fwVersion & 0xff) + 1);
    } else {
        snprintf(fwname, len, "BT_RAM_CODE_MT%04x_1_%x_hdr.bin",
                 devId & 0xffff, (fwVersion & 0xff) + 1);
    }
    XYLog("MediaTek firmware file: %s\n", fwname);
    return true;
}

bool BtMtk::setupFirmware79xx(const char *fwname, u32 devId)
{
    OSData *fwData = requestFirmwareData(fwname);
    if (!fwData) {
        XYLog("Failed to load firmware file: %s\n", fwname);
        return false;
    }

    bool ret = true;
    const u8 *fwBase = (const u8 *)fwData->getBytesNoCopy();
    const u8 *fwPtr = fwBase;
    size_t fwSize = fwData->getLength();

    if (fwSize < MTK_FW_ROM_PATCH_HEADER_SIZE + MTK_FW_ROM_PATCH_GD_SIZE) {
        XYLog("Firmware too small: %zu\n", fwSize);
        OSSafeReleaseNULL(fwData);
        return false;
    }

    btmtk_patch_header *hdr = (btmtk_patch_header *)fwBase;
    btmtk_global_desc *globalDesc = (btmtk_global_desc *)(fwBase + MTK_FW_ROM_PATCH_HEADER_SIZE);
    u32 sectionNum = get_unaligned_le32(&globalDesc->section_num);

    XYLog("HW/SW Version: 0x%04x%04x, Build Time: %.16s, sections=%u\n",
          get_unaligned_le16(&hdr->hwver), get_unaligned_le16(&hdr->swver),
          hdr->datetime, sectionNum);

    for (u32 i = 0; i < sectionNum; i++) {
        size_t sectionMapOffset = MTK_FW_ROM_PATCH_HEADER_SIZE + MTK_FW_ROM_PATCH_GD_SIZE +
                                  MTK_FW_ROM_PATCH_SEC_MAP_SIZE * i;
        if (sectionMapOffset + sizeof(btmtk_section_map) > fwSize) {
            XYLog("Invalid section map offset: %zu\n", sectionMapOffset);
            ret = false;
            break;
        }

        btmtk_section_map *sectionMap = (btmtk_section_map *)(fwBase + sectionMapOffset);
        u32 sectionOffset = get_unaligned_le32(&sectionMap->secoffset);
        u32 dlSize = get_unaligned_le32(&sectionMap->bin_info_spec.dlsize);
        XYLog("section %u/%u type=0x%08x off=0x%x size=0x%x\n",
              i, sectionNum, get_unaligned_le32(&sectionMap->sectype),
              sectionOffset, dlSize);

        if (sectionMapOffset + MTK_SEC_MAP_COMMON_SIZE + MTK_SEC_MAP_NEED_SEND_SIZE > fwSize) {
            XYLog("Invalid section map payload offset: %zu\n", sectionMapOffset);
            ret = false;
            break;
        }
        if (dlSize == 0) {
            continue;
        }
        if ((size_t)sectionOffset + dlSize > fwSize) {
            XYLog("Invalid section data offset=0x%x size=0x%x fwSize=%zu\n",
                  sectionOffset, dlSize, fwSize);
            ret = false;
            break;
        }

        u8 firstBlock = 1;
        u8 retry = 20;
        u32 status = BTMTK_WMT_INVALID;
        u8 cmd[64] {};

        while (retry > 0) {
            cmd[0] = 0;
            memcpy(cmd + 1,
                   fwBase + MTK_FW_ROM_PATCH_HEADER_SIZE + MTK_FW_ROM_PATCH_GD_SIZE +
                   MTK_FW_ROM_PATCH_SEC_MAP_SIZE * i + MTK_SEC_MAP_COMMON_SIZE,
                   MTK_SEC_MAP_NEED_SEND_SIZE);

            btmtk_hci_wmt_params params {};
            params.op = BTMTK_WMT_PATCH_DWNLD;
            params.flag = 0;
            params.dlen = MTK_SEC_MAP_NEED_SEND_SIZE + 1;
            params.data = cmd;
            params.status = &status;

            if (!hciWmtSync(&params)) {
                XYLog("Failed to send WMT patch metadata for section %u\n", i);
                ret = false;
                goto done;
            }

            if (status == BTMTK_WMT_PATCH_UNDONE) {
                break;
            }
            if (status == BTMTK_WMT_PATCH_PROGRESS) {
                IOSleep(100);
                retry--;
                continue;
            }
            if (status == BTMTK_WMT_PATCH_DONE) {
                goto next_section;
            }

            XYLog("Unexpected WMT patch status %u for section %u\n", status, i);
            ret = false;
            goto done;
        }

        if (retry == 0) {
            XYLog("WMT patch metadata retry exhausted for section %u\n", i);
            ret = false;
            goto done;
        }

        fwPtr = fwBase + sectionOffset;
        while (dlSize > 0) {
            u16 dlen = (dlSize > 250) ? 250 : (u16)dlSize;
            u8 flag;

            if (firstBlock == 1) {
                flag = 1;
                firstBlock = 0;
            } else if (dlSize - dlen == 0) {
                flag = 3;
            } else {
                flag = 2;
            }

            btmtk_hci_wmt_params params {};
            params.op = BTMTK_WMT_PATCH_DWNLD;
            params.flag = flag;
            params.dlen = dlen;
            params.data = fwPtr;
            params.status = &status;

            if (!hciWmtSync(&params)) {
                XYLog("Failed to send WMT patch data for section %u\n", i);
                ret = false;
                goto done;
            }
            if (status == BTMTK_WMT_PATCH_PROGRESS) {
                XYLog("Unexpected progress status during section payload download\n");
                ret = false;
                goto done;
            }

            dlSize -= dlen;
            fwPtr += dlen;
        }

    next_section:
        continue;
    }

    IOSleep(120);

done:
    OSSafeReleaseNULL(fwData);
    return ret;
}

bool BtMtk::hciWmtSync(btmtk_hci_wmt_params *params)
{
    if (!params) {
        return false;
    }
    XYLog("WMT op=0x%02x flag=0x%02x dlen=%u\n", params->op, params->flag, params->dlen);

    u32 status = BTMTK_WMT_INVALID;
    u16 hlen = (u16)(sizeof(btmtk_wmt_hdr) + params->dlen);
    if (hlen > 255 || hlen > (BTMTK_CMD_BUF_SIZE - HCI_COMMAND_HDR_SIZE)) {
        return false;
    }
    u8 cmdBuf[BTMTK_CMD_BUF_SIZE] {};
    u8 evtBuf[BTMTK_WMT_EVENT_SIZE] {};
    u32 evtLen = 0;

    HciCommandHdr *hci = (HciCommandHdr *)cmdBuf;
    btmtk_wmt_hdr *hdr = (btmtk_wmt_hdr *)hci->data;

    hci->opcode = OSSwapHostToLittleInt16(BTMTK_HCI_WMT_OPCODE);
    hci->len = hlen;
    hdr->dir = 1;
    hdr->op = params->op;
    hdr->dlen = OSSwapHostToLittleInt16(params->dlen + 1);
    hdr->flag = params->flag;
    if (params->dlen && params->data) {
        memcpy(hci->data + sizeof(*hdr), params->data, params->dlen);
    }

    IOReturn ret = m_pUSBDeviceController->sendHCIRequest(hci, HCI_INIT_TIMEOUT);
    if (ret != kIOReturnSuccess) {
        XYLog("Failed to send WMT HCI command: %s %d\n",
              m_pUSBDeviceController->stringFromReturn(ret), ret);
        return false;
    }

    ret = m_pUSBDeviceController->readWMTEvent(evtBuf, sizeof(evtBuf), &evtLen, HCI_INIT_TIMEOUT);
    if (ret != kIOReturnSuccess) {
        XYLog("Failed to read WMT event: %s %d\n",
              m_pUSBDeviceController->stringFromReturn(ret), ret);
        return false;
    }
    if (evtLen < sizeof(btmtk_hci_wmt_evt)) {
        XYLog("WMT event too short: %u\n", evtLen);
        return false;
    }

    btmtk_hci_wmt_evt *evt = (btmtk_hci_wmt_evt *)evtBuf;
    if (evtLen != sizeof(HciEventHdr) + evt->hhdr.len ||
        evt->whdr.dir != 2 ||
        OSSwapLittleToHostInt16(evt->whdr.dlen) + 6 != evtLen) {
        XYLog("Invalid WMT event framing\n");
        return false;
    }
    if (evt->hhdr.evt != HCI_EV_WMT) {
        XYLog("Unexpected WMT event id: 0x%02x\n", evt->hhdr.evt);
        return false;
    }
    if (evt->whdr.op != hdr->op) {
        XYLog("Wrong WMT op received %u expected %u\n", evt->whdr.op, hdr->op);
        return false;
    }

    switch (evt->whdr.op) {
        case BTMTK_WMT_SEMAPHORE:
            if (evt->whdr.flag == 2) {
                status = BTMTK_WMT_PATCH_UNDONE;
            } else {
                status = BTMTK_WMT_PATCH_DONE;
            }
            break;
        case BTMTK_WMT_FUNC_CTRL:
            if (evtLen != sizeof(btmtk_hci_wmt_evt) &&
                evtLen != sizeof(btmtk_hci_wmt_evt_funcc))
                return false;
            if (evtLen == sizeof(btmtk_hci_wmt_evt)) {
                // Plain enable/disable replies carry the result in flag.
                // Linux drivers/bluetooth/btmtk.c, btmtk_usb_hci_wmt_sync,
                // d135ab453a7400a34930bdda1ef4bdc8acfac80e.
                status = evt->whdr.flag == 0 ? BTMTK_WMT_ON_DONE : BTMTK_WMT_ON_UNDONE;
                break;
            } else {
                btmtk_hci_wmt_evt_funcc *funcc = (btmtk_hci_wmt_evt_funcc *)evtBuf;
                u16 funccStatus = OSSwapBigToHostInt16(funcc->status);
                if (funccStatus == 0x404) {
                    status = BTMTK_WMT_ON_DONE;
                } else if (funccStatus == 0x420) {
                    status = BTMTK_WMT_ON_PROGRESS;
                } else {
                    status = BTMTK_WMT_ON_UNDONE;
                }
            }
            break;
        case BTMTK_WMT_PATCH_DWNLD:
            if (evt->whdr.flag == 2) {
                status = BTMTK_WMT_PATCH_DONE;
            } else if (evt->whdr.flag == 1) {
                status = BTMTK_WMT_PATCH_PROGRESS;
            } else {
                status = BTMTK_WMT_PATCH_UNDONE;
            }
            break;
        default:
            status = BTMTK_WMT_INVALID;
            break;
    }

    if (params->status) {
        *params->status = status;
    }
    XYLog("WMT op=0x%02x -> status=%u evtLen=%u\n", evt->whdr.op, status, evtLen);
    return true;
}

bool BtMtk::enableBluetoothProtocol(bool enable)
{
    u8 param = enable ? 1 : 0;
    u32 status = BTMTK_WMT_INVALID;
    btmtk_hci_wmt_params wmtParams {};
    wmtParams.op = BTMTK_WMT_FUNC_CTRL;
    wmtParams.flag = 0;
    wmtParams.dlen = sizeof(param);
    wmtParams.data = &param;
    wmtParams.status = &status;

    if (!hciWmtSync(&wmtParams))
        return false;
    if (status != BTMTK_WMT_ON_DONE) {
        XYLog("WMT function control rejected: status=%u\n", status);
        return false;
    }
    return true;
}

bool BtMtk::verifyHciController()
{
    // WMT uses vendor control-IN events; macOS needs ordinary interrupt-IN
    // Command Complete events. Consume our replies before releasing the USB
    // interface so that bluetoothd starts with an empty command queue.
    const u16 opcodes[] = {HCI_OP_RESET, HCI_OP_READ_LOCAL_VERSION, HCI_OP_READ_BD_ADDR};
    const u8 replySizes[] = {1, 9, 7}; // Includes the HCI status byte.
    for (unsigned i = 0; i < sizeof(opcodes) / sizeof(opcodes[0]); ++i) {
        HciCommandHdr command {};
        command.opcode = OSSwapHostToLittleInt16(opcodes[i]);
        IOReturn result = m_pUSBDeviceController->sendHCIRequest(&command, HCI_CMD_TIMEOUT);
        if (result != kIOReturnSuccess) {
            XYLog("HCI handoff command 0x%04x failed: 0x%x\n", opcodes[i], result);
            return false;
        }
        XYLog("HCI verify send op=0x%04x ok, waiting event\n", opcodes[i]);
        uint64_t deadline = 0;
        clock_interval_to_deadline(HCI_CMD_TIMEOUT, kMillisecondScale, &deadline);
        for (;;) {
            uint64_t now = 0, remaining = 0;
            clock_get_uptime(&now);
            if (now >= deadline) {
                XYLog("HCI handoff command 0x%04x timed out\n", opcodes[i]);
                return false;
            }
            absolutetime_to_nanoseconds(deadline - now, &remaining);
            u8 event[260] {};
            u32 length = 0;
            result = m_pUSBDeviceController->interruptPipeRead(
                event, sizeof(event), &length, (u32)(remaining / 1000000 + 1));
            if (result != kIOReturnSuccess) {
                XYLog("HCI handoff event 0x%04x failed: 0x%x\n", opcodes[i], result);
                return false;
            }
            if (length < sizeof(HciEventHdr) || length != event[1] + sizeof(HciEventHdr))
                return false;
            XYLog("HCI verify evt=0x%02x len=%u for op=0x%04x\n", event[0], length, opcodes[i]);
            if (event[0] != HCI_EV_CMD_COMPLETE)
                continue;
            HciResponse *reply = (HciResponse *)event;
            if (length != sizeof(HciResponse) + replySizes[i] ||
                OSSwapLittleToHostInt16(reply->opcode) != opcodes[i] || reply->data[0] != 0) {
                XYLog("Invalid HCI handoff completion for 0x%04x\n", opcodes[i]);
                return false;
            }
            if (opcodes[i] == HCI_OP_READ_BD_ADDR) {
                u8 any = 0, all = 0xff;
                for (unsigned n = 1; n <= 6; ++n) {
                    any |= reply->data[n];
                    all &= reply->data[n];
                }
                if (!any || all == 0xff) {
                    XYLog("Controller returned an invalid Bluetooth address\n");
                    return false;
                }
            }
            break;
        }
    }
    XYLog("HCI handoff verified: Reset, Read Local Version, Read BD_ADDR\n");

    /*
     * Linux le_init4 hci_le_set_default_phy_sync: enable LE 2M PHY as the
     * default connection PHY (HCI_OP_LE_SET_DEFAULT_PHY 0x2031, tx/rx = 1M|2M,
     * all_phys = 0). Opt-in via -mtkbt2mphy because on some peers (e.g. Huawei
     * P70) the 2M link degrades (90 -> 28 KB/s) from antenna-sharing
     * coexistence and 2M's lower coding gain. 2M is a connection-layer default
     * PHY, independent of scanning; sent after the HCI Reset so it is not
     * cleared. bluetoothd inherits it unless it re-resets the controller.
     */
    int want2m = 0;
    if (PE_parse_boot_argn("-mtkbt2mphy", &want2m, sizeof(want2m)) && want2m) {
        struct __attribute__((packed)) {
            HciCommandHdr hdr;
            u8 params[3];
        } phy {};
        phy.hdr.opcode = OSSwapHostToLittleInt16(HCI_OP_LE_SET_DEFAULT_PHY);
        phy.hdr.len = 3;
        phy.params[0] = 0x00;                                   /* all_phys */
        phy.params[1] = HCI_LE_SET_PHY_1M | HCI_LE_SET_PHY_2M;  /* tx */
        phy.params[2] = HCI_LE_SET_PHY_1M | HCI_LE_SET_PHY_2M;  /* rx */
        IOReturn phyResult = m_pUSBDeviceController->sendHCIRequest(&phy.hdr, HCI_CMD_TIMEOUT);
        if (phyResult != kIOReturnSuccess) {
            XYLog("LE Set Default PHY(2M) send failed: 0x%x\n", phyResult);
        } else {
            /* Drain the Command Complete so bluetoothd's event queue starts clean. */
            uint64_t phyDeadline = 0;
            clock_interval_to_deadline(HCI_CMD_TIMEOUT, kMillisecondScale, &phyDeadline);
            for (;;) {
                uint64_t now = 0, remaining = 0;
                clock_get_uptime(&now);
                if (now >= phyDeadline)
                    break;
                absolutetime_to_nanoseconds(phyDeadline - now, &remaining);
                u8 event[260] {};
                u32 length = 0;
                IOReturn er = m_pUSBDeviceController->interruptPipeRead(
                    event, sizeof(event), &length, (u32)(remaining / 1000000 + 1));
                if (er != kIOReturnSuccess)
                    break;
                if (length >= sizeof(HciEventHdr) && event[0] == HCI_EV_CMD_COMPLETE) {
                    HciResponse *reply = (HciResponse *)event;
                    if (OSSwapLittleToHostInt16(reply->opcode) == HCI_OP_LE_SET_DEFAULT_PHY) {
                        XYLog("LE Set Default PHY(1M|2M) status=0x%02x\n", reply->data[0]);
                        break;
                    }
                }
            }
        }
    } else {
        XYLog("LE 2M PHY disabled (default 1M); enable with -mtkbt2mphy\n");
    }
    return true;
}

bool BtMtk::readDeviceId(u32 reg, u32 *value)
{
    return regRead(reg, value);
}

bool BtMtk::regRead(u32 reg, u32 *value)
{
    if (!value) {
        return false;
    }
    IOReturn ret = m_pUSBDeviceController->controlRequest(
        makeDeviceRequestbmRequestType(kRequestDirectionIn, kRequestTypeVendor, kRequestRecipientDevice),
        0x63, reg >> 16, reg & 0xffff, value, sizeof(*value), HCI_INIT_TIMEOUT);
    if (ret != kIOReturnSuccess) {
        XYLog("Failed to read reg 0x%08x: %s %d\n",
              reg, m_pUSBDeviceController->stringFromReturn(ret), ret);
        return false;
    }
    *value = OSSwapLittleToHostInt32(*value);
    XYLog("reg=0x%08x value=0x%08x\n", reg, *value);
    return true;
}

bool BtMtk::uhwRegRead(u32 reg, u32 *value)
{
    if (!value) {
        return false;
    }
    IOReturn ret = m_pUSBDeviceController->controlRequest(0xDE, 0x01, reg >> 16, reg & 0xffff,
                                                         value, sizeof(*value), HCI_INIT_TIMEOUT);
    if (ret != kIOReturnSuccess) {
        XYLog("Failed to read uhw reg 0x%08x: %s %d\n",
              reg, m_pUSBDeviceController->stringFromReturn(ret), ret);
        return false;
    }
    *value = OSSwapLittleToHostInt32(*value);
    XYLog("uhw reg=0x%08x value=0x%08x\n", reg, *value);
    return true;
}

bool BtMtk::uhwRegWrite(u32 reg, u32 value)
{
    u32 leValue = OSSwapHostToLittleInt32(value);
    IOReturn ret = m_pUSBDeviceController->controlRequest(0x5E, 0x02, reg >> 16, reg & 0xffff,
                                                         &leValue, sizeof(leValue), HCI_INIT_TIMEOUT);
    if (ret != kIOReturnSuccess) {
        XYLog("Failed to write uhw reg 0x%08x: %s %d\n",
              reg, m_pUSBDeviceController->stringFromReturn(ret), ret);
        return false;
    }
    return true;
}

bool BtMtk::resetDone()
{
    u32 value = 0;
    if (!uhwRegRead(MTK_BT_MISC, &value)) {
        return false;
    }
    return (value & MTK_BT_RST_DONE) != 0;
}

bool BtMtk::subsystemReset(u32 devId)
{
    u32 value = 0;
    XYLog("subsystemReset devId=0x%04x path=%s\n", devId, devId == 0x7922 ? "7922" : "usb-else");

    if (devId == 0x7922) {
        if (!uhwRegRead(MTK_BT_SUBSYS_RST, &value)) {
            return false;
        }
        value |= 0x00002020;
        if (!uhwRegWrite(MTK_BT_SUBSYS_RST, value)) {
            return false;
        }
        if (!uhwRegWrite(MTK_EP_RST_OPT, 0x00010001)) {
            return false;
        }
        if (!uhwRegRead(MTK_BT_SUBSYS_RST, &value)) {
            return false;
        }
        value |= BIT(0);
        if (!uhwRegWrite(MTK_BT_SUBSYS_RST, value)) {
            return false;
        }
        IOSleep(100);
    } else {
        if (!uhwRegWrite(MTK_EP_RST_OPT, MTK_EP_RST_IN_OUT_OPT)) {
            return false;
        }
        if (!uhwRegRead(MTK_BT_WDT_STATUS, &value)) {
            return false;
        }
        if (!uhwRegWrite(MTK_BT_SUBSYS_RST, 1)) {
            return false;
        }
        if (!uhwRegWrite(MTK_UDMA_INT_STA_BT, 0x000000FF)) {
            return false;
        }
        if (!uhwRegRead(MTK_UDMA_INT_STA_BT, &value)) {
            return false;
        }
        if (!uhwRegWrite(MTK_UDMA_INT_STA_BT1, 0x000000FF)) {
            return false;
        }
        if (!uhwRegRead(MTK_UDMA_INT_STA_BT1, &value)) {
            return false;
        }
        IOSleep(20);
        if (!uhwRegWrite(MTK_BT_SUBSYS_RST, 0)) {
            return false;
        }
        if (!uhwRegRead(MTK_BT_SUBSYS_RST, &value)) {
            return false;
        }
    }

    bool didReset = false;
    for (int i = 0; i < 50; i++) {
        if (resetDone()) {
            didReset = true;
            break;
        }
        IOSleep(20);
    }
    if (!didReset) {
        XYLog("Timed out waiting for BT subsystem reset completion\n");
    }

    if (devId == 0x7922 && !uhwRegWrite(MTK_UDMA_INT_STA_BT, 0x000000FF)) {
        return false;
    }

    if (!readDeviceId(MTK_BT_READ_DEV_ID, &value)) {
        XYLog("Can't get device id after subsystem reset\n");
        return false;
    }

    return true;
}

OSData *BtMtk::firmwareConvertion(OSData *originalFirmware)
{
    if (!originalFirmware) {
        return NULL;
    }

    OSData *fwData = OSData::withCapacity((unsigned int)originalFirmware->getLength());
    if (!fwData) {
        return NULL;
    }

    enum { kInflateChunkSize = 4096 };
    unsigned char *fwBytes = (unsigned char *)IOMalloc(kInflateChunkSize);
    if (!fwBytes) {
        OSSafeReleaseNULL(fwData);
        return NULL;
    }

    z_stream stream {};
    stream.next_in = (Bytef *)originalFirmware->getBytesNoCopy();
    stream.avail_in = (uInt)originalFirmware->getLength();
    stream.zalloc = zcalloc;
    stream.zfree = zcfree;

    int err = inflateInit(&stream);
    if (err != Z_OK) {
        IOFree(fwBytes, kInflateChunkSize);
        OSSafeReleaseNULL(fwData);
        return NULL;
    }

    do {
        stream.next_out = fwBytes;
        stream.avail_out = kInflateChunkSize;
        err = inflate(&stream, Z_NO_FLUSH);
        if (err != Z_OK && err != Z_STREAM_END) {
            inflateEnd(&stream);
            IOFree(fwBytes, kInflateChunkSize);
            OSSafeReleaseNULL(fwData);
            return NULL;
        }

        uInt produced = kInflateChunkSize - stream.avail_out;
        if (produced && !fwData->appendBytes(fwBytes, produced)) {
            inflateEnd(&stream);
            IOFree(fwBytes, kInflateChunkSize);
            OSSafeReleaseNULL(fwData);
            return NULL;
        }
    } while (err != Z_STREAM_END);

    inflateEnd(&stream);
    IOFree(fwBytes, kInflateChunkSize);
    return fwData;
}

OSData *BtMtk::requestFirmwareData(const char *fwName, bool noWarn)
{
    OSData *compressedFwData = getFWDescByName(fwName);
    if (!compressedFwData) {
        if (!noWarn) {
            XYLog("Firmware %s not found\n", fwName);
        }
        return NULL;
    }
    XYLog("Found device firmware %s\n", fwName);
    OSData *fwData = firmwareConvertion(compressedFwData);
    OSSafeReleaseNULL(compressedFwData);
    if (!fwData) {
        XYLog("Firmware %s uncompress failed\n", fwName);
        return NULL;
    }
    return fwData;
}
