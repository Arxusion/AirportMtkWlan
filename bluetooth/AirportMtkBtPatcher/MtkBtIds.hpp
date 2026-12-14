//
//  MtkBtIds.hpp
//  AirportMtkBtPatcher
//
//  Shared non-BAM MediaTek USB VID:PID tables for MT7921 and MT7922 remapping
//  to Apple's native BAM SRS_7922 identifier (0x13D3:0x3568).
//

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace MtkBtIds {

struct MtkUsbId {
    uint16_t vid;
    uint16_t pid;
};

static constexpr uint16_t kBamMt7922Vid = 0x13D3;
static constexpr uint16_t kBamMt7922Pid = 0x3568;

// Known MT7922 USB VID:PIDs that are NOT in Apple's native BAM SRS_7922 table
// (0489:e0d8/e0e0/e0f1/e0f2/e0f6, 0e8d:7922, 13d3:3568).
static constexpr MtkUsbId kNonBamMt7922Ids[] = {
    { 0x13D3, 0x3584 }, { 0x13D3, 0x3585 }, { 0x13D3, 0x3605 },
    { 0x13D3, 0x3607 }, { 0x13D3, 0x3610 }, { 0x13D3, 0x3614 },
    { 0x13D3, 0x3615 }, { 0x13D3, 0x3633 },
    { 0x0489, 0xE0D9 }, { 0x0489, 0xE0E2 }, { 0x0489, 0xE0E4 },
    { 0x0489, 0xE0F5 }, { 0x0489, 0xE102 }, { 0x0489, 0xE11D },
    { 0x0489, 0xE152 }, { 0x0489, 0xE153 }, { 0x0489, 0xE170 },
    { 0x0489, 0xE174 },
    { 0x04CA, 0x3804 }, { 0x04CA, 0x3807 }, { 0x04CA, 0x38E4 },
    { 0x0E8D, 0x0616 }, { 0x0E8D, 0xA616 }, { 0x0E8D, 0xC616 },
    { 0x0E8D, 0xE616 }, { 0x0E8D, 0x7920 },
    // MT7920 (Linux btusb 'Additional MediaTek MT7920 Bluetooth devices'); dev_id 0x7961 + fw_flavor 1a
    { 0x0489, 0xE134 }, { 0x0489, 0xE135 }, { 0x0489, 0xE158 },
    { 0x35F5, 0x7922 },
};

// Known MT7921/MT7961 USB VID:PIDs outside Apple's native BAM table.
// (Note: 0489:e0e0 and 0489:e0f2 are MT7921 variants already natively present in BAM.)
static constexpr MtkUsbId kNonBamMt7921Ids[] = {
    { 0x0489, 0xE0C8 }, { 0x0489, 0xE0CD },
    { 0x04CA, 0x3802 },
    { 0x0E8D, 0x0608 }, { 0x0E8D, 0x7961 },
    { 0x13D3, 0x3563 }, { 0x13D3, 0x3564 }, { 0x13D3, 0x3567 },
    { 0x13D3, 0x3576 }, { 0x13D3, 0x3578 }, { 0x13D3, 0x3583 },
    { 0x13D3, 0x3606 },
};

inline bool containsUsbId(const MtkUsbId *list, size_t count, uint32_t vid, uint32_t pid) {
    for (size_t i = 0; i < count; ++i) {
        if (list[i].vid == vid && list[i].pid == pid)
            return true;
    }
    return false;
}

inline bool isNonBamMt7922(uint32_t vid, uint32_t pid) {
    return containsUsbId(kNonBamMt7922Ids, sizeof(kNonBamMt7922Ids) / sizeof(kNonBamMt7922Ids[0]), vid, pid);
}

inline bool isNonBamMt7921(uint32_t vid, uint32_t pid) {
    return containsUsbId(kNonBamMt7921Ids, sizeof(kNonBamMt7921Ids) / sizeof(kNonBamMt7921Ids[0]), vid, pid);
}

inline bool isNativeBamUsbId(uint32_t vid, uint32_t pid) {
    static constexpr MtkUsbId kNativeBamIds[] = {
        { 0x13D3, 0x3568 },
        { 0x0E8D, 0x7922 },
        { 0x0489, 0xE0D8 }, { 0x0489, 0xE0E0 }, { 0x0489, 0xE0F1 },
        { 0x0489, 0xE0F2 }, { 0x0489, 0xE0F6 },
    };
    return containsUsbId(kNativeBamIds, sizeof(kNativeBamIds) / sizeof(kNativeBamIds[0]), vid, pid);
}

inline bool isKnownMtkBtUsbId(uint32_t vid, uint32_t pid) {
    return isNativeBamUsbId(vid, pid) || isNonBamMt7922(vid, pid) || isNonBamMt7921(vid, pid);
}

inline bool shouldRemapBamUsbId(uint32_t vid, uint32_t pid, bool allowMt7921) {
    return isNonBamMt7922(vid, pid) || (allowMt7921 && isNonBamMt7921(vid, pid));
}

}  // namespace MtkBtIds
