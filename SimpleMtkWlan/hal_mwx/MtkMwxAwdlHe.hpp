#pragma once
#include <string.h>
#include <HAL/Awdl/AWDLFrameParser.hpp>
#include <HAL/MtkAwdlActionFrame.hpp>

namespace MwxAwdlPeer {

// Connac2 HE records and AWDL IE container layout follow MtkAwdlRadio.inc
// and AWDLPeerLink.hpp from the unified MT7922 implementation.
struct HeCapabilities {
    uint8_t mac[6], phy[11];
    uint16_t rxMcs;
};

inline bool readHeCapabilities(const uint8_t *frame, size_t length, HeCapabilities &result) {
    if (!frame || length < 40 || length > MtkAwdl::maximumFrameLength) return false;
    ItlAWDL::ActionFrame action{};
    if (ItlAWDL::parseAction(frame, length, &action) != ItlAWDL::ParseResult::Valid) {
        if (MtkAwdl::hasFcs(frame, length)) length -= 4;
        length = ItlAWDL::trimZeroPadding(frame, length);
        if (ItlAWDL::parseAction(frame, length, &action) != ItlAWDL::ParseResult::Valid) return false;
    }
    if (!action.hasSync) return false;
    HeCapabilities candidate{};
    bool found = false;
    for (size_t offset = 40; offset < length;) {
        const auto type = frame[offset];
        const auto size = ItlAWDL::read16(frame + offset + 1);
        const auto *p = frame + offset + 3;
        offset += 3 + size;
        if (type != 17) continue;
        for (size_t i = 0; i < size;) {
            if (size - i < 2 || p[i+1] > size - i - 2) return false;
            const auto id = p[i], n = p[i+1];
            const auto *value = p + i + 2;
            if (id == 255 && n >= 22 && value[0] == 35) {
                memcpy(candidate.mac, value + 1, 6);
                memcpy(candidate.phy, value + 7, 11);
                candidate.rxMcs = ItlAWDL::read16(value + 18);
                found = (candidate.rxMcs & 3) != 3;
            }
            i += 2 + n;
        }
    }
    if (found) result = candidate;
    return found;
}

struct HeLink {
    bool enabled, requested, ready, active, fallbackOnce;
    uint8_t observedMac[6], observedChannel;
    uint8_t fallbackMac[6], fallbackChannel;
    HeCapabilities caps;
    uint8_t fixedMcs;
    void configure(bool want, bool capable) {
        enabled = want && capable;
        fallbackChannel = 0;
        fallbackOnce = false;
    }
    bool seen(const uint8_t *mac, uint8_t ch) const {
        return ch && observedChannel == ch && !memcmp(observedMac, mac, 6);
    }
    bool fallback(const uint8_t *mac, uint8_t ch) const {
        return ch && fallbackChannel == ch && !memcmp(fallbackMac, mac, 6);
    }
};

struct HeStation {
    sta_rec_he v1;
    sta_rec_he_v2 v2;
    uint8_t opmode;
};

template<typename T>
struct HeBssRequest { uint8_t index, reserved[3]; T tlv; } __packed;

inline HeBssRequest<bss_info_uni_he> makeHeBss(uint16_t txMcs80LE) {
    HeBssRequest<bss_info_uni_he> req{};
    req.index = HW_BSSID_1;
    auto &he = req.tlv;
    he.tag = htole16(UNI_BSS_INFO_HE_BASIC);
    he.len = htole16(sizeof(he));
    he.he_pe_duration = 4;
    he.he_rts_thres = htole16(1023);
    he.max_nss_mcs[0] = txMcs80LE;
    he.max_nss_mcs[1] = he.max_nss_mcs[2] = htole16(0xffff);
    return req;
}

inline HeBssRequest<bss_info_uni_bss_color> makeHeColor() {
    HeBssRequest<bss_info_uni_bss_color> req{};
    req.index = HW_BSSID_1;
    req.tlv.tag = htole16(UNI_BSS_INFO_BSS_COLOR);
    req.tlv.len = htole16(sizeof(req.tlv));
    return req;
}

} // namespace MwxAwdlPeer
