#pragma once

namespace MtkAwdl {
// The caller checks the parameter layout and holds configurationLock during access.
struct LLWSetup {
    static constexpr unsigned size = 44;
    unsigned revision = 0, sets = 0, gets = 0, registrations = 0;
    uint8_t paramPeer[6]{};
    bool enabled = false, lastRegActive = false;

    void get(void *out) {
        // Report the supported version without echoing private parameters.
        memset(out, 0, size);
        static_cast<uint8_t *>(out)[0] = 1;
        ++gets;
        ++revision;
    }

    void set(const void *in) {
        const auto *bytes = static_cast<const uint8_t *>(in);
        memcpy(paramPeer, bytes + 4, sizeof(paramPeer));
        enabled = bytes[11] == 1;
        ++sets;
        ++revision;
    }

    // The last callback is diagnostic only. The system owns service lifetimes.
    void traffic(bool active) {
        lastRegActive = active;
        ++registrations;
        ++revision;
    }

    void reset() {
        memset(paramPeer, 0, sizeof(paramPeer));
        enabled = lastRegActive = false;
        ++revision;
    }
};
}
