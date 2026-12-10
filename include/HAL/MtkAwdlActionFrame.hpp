// AWDL management frame validation for RX-only peer discovery. The wire
// format follows ForbiddenItlwm's AWDLFrameParser (GPL-2.0).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace MtkAwdl {
constexpr size_t actionHeaderLength = 24;
constexpr size_t minimumFrameLength = 40;
constexpr size_t maximumFrameLength = 2304;

inline bool hasFcs(const uint8_t *frame, size_t length)
{
    const size_t end = length - 4;
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < end; ++i) {
        crc ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    const uint32_t trailer = uint32_t(frame[end]) | (uint32_t(frame[end + 1]) << 8) |
        (uint32_t(frame[end + 2]) << 16) | (uint32_t(frame[end + 3]) << 24);
    return ~crc == trailer;
}

enum class ActionRejectReason : uint8_t {
    None = 0,
    BadHeader = 1,
    BadBssid = 2,
    BadActionSig = 3,
    BadSubtype = 4,
    BadTlv = 5,
    NoSync = 6,
};

// Returns the length of a complete validated frame, excluding a verified FCS or
// trailing zero padding (some Apple/Broadcom frames append 1-8 zero bytes after the last TLV).
inline size_t actionFrameLength(const uint8_t *frame, size_t length,
                                ActionRejectReason *rejectReason = nullptr,
                                size_t *failOffset = nullptr)
{
    auto fail = [&](ActionRejectReason reason, size_t offset = 0) -> size_t {
        if (rejectReason) *rejectReason = reason;
        if (failOffset) *failOffset = offset;
        return 0;
    };
    if (!frame || length < minimumFrameLength || length > maximumFrameLength ||
        frame[0] != 0xd0 || (frame[1] & 0xc7) || (frame[22] & 0x0f))
        return fail(ActionRejectReason::BadHeader, 0);
    constexpr uint8_t bssid[] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
    constexpr uint8_t action[] = {0x7f, 0x00, 0x17, 0xf2, 0x08, 0x10};
    for (size_t i = 0; i < sizeof(bssid); ++i) {
        if (frame[16 + i] != bssid[i])
            return fail(ActionRejectReason::BadBssid, 16 + i);
        if (frame[actionHeaderLength + i] != action[i])
            return fail(ActionRejectReason::BadActionSig, actionHeaderLength + i);
    }
    if (frame[30] != 0 && frame[30] != 3)
        return fail(ActionRejectReason::BadSubtype, 30);

    if (length >= minimumFrameLength + 4 && hasFcs(frame, length))
        length -= 4;
    bool syncSeen = false;
    size_t lastNonPadEnd = minimumFrameLength;
    for (size_t offset = minimumFrameLength; offset < length;) {
        if (length - offset < 3) {
            bool allZero = lastNonPadEnd > minimumFrameLength;
            for (size_t i = lastNonPadEnd; allZero && i < length; ++i)
                allZero = frame[i] == 0;
            if (allZero) {
                length = lastNonPadEnd;
                break;
            }
            return fail(ActionRejectReason::BadTlv, offset);
        }
        const uint8_t type = frame[offset];
        const size_t bytes = size_t(frame[offset + 1]) | (size_t(frame[offset + 2]) << 8);
        offset += 3;
        if (bytes > length - offset)
            return fail(ActionRejectReason::BadTlv, offset - 3);
        if (type == 4) {
            if (bytes < 27 || syncSeen)
                return fail(ActionRejectReason::BadTlv, offset - 3);
            syncSeen = true;
        }
        offset += bytes;
        if (type != 0 || bytes != 0)
            lastNonPadEnd = offset;
    }
    if (!syncSeen)
        return fail(ActionRejectReason::NoSync, length);
    if (rejectReason) *rejectReason = ActionRejectReason::None;
    return length;
}
}
