// The channels a fixed local AWDL schedule may name, and how our frames encode them. Only channels with no
// radar duty in common regulatory tables are listed; whether the firmware lets us send on one at all is
// still decided at send time from its own channel flags.
#pragma once
#include <stdint.h>

namespace ItlAWDL {

inline bool fixedScheduleChannel(uint8_t channel) {
    if (channel >= 1 && channel <= 13) return true;
    if (channel >= 36 && channel <= 48) return channel % 4 == 0;
    if (channel >= 149 && channel <= 165) return (channel - 149) % 4 == 0;
    return false;
}

// The 20 MHz global operating class for such a channel (IEEE 802.11 Annex E, table E-4); 0 if not listed.
// A captured peer encodes channel 6 as 81, and 149 as 124 (20 MHz) or 128 (80 MHz).
inline uint8_t globalOperatingClass20(uint8_t channel) {
    if (!fixedScheduleChannel(channel)) return 0;
    if (channel <= 13) return 81;
    if (channel <= 48) return 115;
    if (channel <= 161) return 124;
    return 125;
}

// Global operating class for an AWDL fixed-schedule channel at the given bandwidth
// (IEEE 802.11 Annex E table E-4; Apple AWDL peers use 128 = 0x80 for 80 MHz on ch 36-48 / 149-161).
inline uint8_t globalOperatingClass(uint8_t channel, uint8_t widthMhz) {
    if (!fixedScheduleChannel(channel)) return 0;
    if (channel <= 13 || channel == 165 || widthMhz <= 20)
        return globalOperatingClass20(channel);
    if (widthMhz >= 80)
        return 128;
    if (channel <= 48)
        return (channel == 36 || channel == 44) ? 116 : 117;
    return (channel == 149 || channel == 157) ? 126 : 127;
}

// Flags byte of a legacy channel-sequence slot: 0x2b carries the 2.4 GHz band bit, 0x1b the 5 GHz one.
inline uint8_t legacySlotFlags(uint8_t channel) { return channel <= 14 ? 0x2b : 0x1b; }

}
