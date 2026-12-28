/*
 * Wi-Fi Alliance WPA3 Specification, section 8. Transition Disable is a
 * property of the SSID, not of a BSSID or one PTK. A driver restart ends
 * these volatile profiles. Never save a password or evict an active rule.
 */
#ifndef MTK_IEEE80211_TRANSITION_H
#define MTK_IEEE80211_TRANSITION_H

#define IEEE80211_TD_PERSONAL 0x01
#define IEEE80211_TD_SAE_PK   0x02

struct ieee80211_transition_policy {
    struct Entry {
        uint8_t ssid[32], length, mask;
    } entries[64];
    unsigned count;

    uint8_t get(const uint8_t *ssid, size_t length) const {
        if (!ssid || !length || length > sizeof(entries[0].ssid))
            return 0;
        for (unsigned i = 0; i < count; ++i)
            if (entries[i].length == length && !memcmp(entries[i].ssid, ssid, length))
                return entries[i].mask;
        return 0;
    }

    bool remember(const uint8_t *ssid, size_t length, uint8_t mask) {
        mask &= IEEE80211_TD_PERSONAL | IEEE80211_TD_SAE_PK;
        if (!mask)
            return true;
        if (!ssid || !length || length > sizeof(entries[0].ssid))
            return false;
        for (unsigned i = 0; i < count; ++i) {
            if (entries[i].length == length && !memcmp(entries[i].ssid, ssid, length)) {
                entries[i].mask |= mask;
                return true;
            }
        }
        if (count == sizeof(entries) / sizeof(entries[0]))
            return false;
        auto &e = entries[count];
        memcpy(e.ssid, ssid, length);
        e.length = length;
        e.mask = mask;
        ++count;
        return true;
    }

    /* Both Personal bits prohibit PSK. For PK-only, the AP must also offer
     * H2E and SAE-PK. SAE password syntax is checked before the first Commit. */
    bool permits(const uint8_t *ssid, size_t length, bool sae, uint8_t rsnxe) const {
        const uint8_t mask = get(ssid, length);
        return !mask || (sae && (!(mask & IEEE80211_TD_SAE_PK) || (rsnxe & 0x60) == 0x60));
    }
};

#endif
