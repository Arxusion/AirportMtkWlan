// 24H241 x86_64 only. Internal registration step, not a capability switch.
#pragma once
#include <stdint.h>
namespace MtkSequoiaAwdl {
enum class RegistrationFlags : uint32_t { normal = 4, alternate = 6 };
// The caller owns the attached, started interface, queues and pools throughout.
// Call on the lifecycle workloop. No publication, retain or release here.
template<class Interface, class Queue, class Pool>
IOReturn registerQueues(Interface& iface, Queue *(&queues)[4], Pool *tx, Pool *rx,
                        const uint8_t (&mac)[6], RegistrationFlags flags)
{
    if (!tx || !rx) return kIOReturnBadArgument;
    for (auto *q : queues) if (!q) return kIOReturnBadArgument;
    alignas(8) typename Interface::RegistrationInfo info = {};
    static_assert(sizeof(info.bytes) == 0x130 && sizeof(void*) == 8, "Sequoia registration ABI");
    if (!iface.initRegistrationInfo(&info, 1, sizeof(info))) return kIOReturnBadArgument;
    auto put32 = [&](unsigned offset, uint32_t value) {
        __builtin_memcpy(info.bytes + offset, &value, sizeof(value));
    };
    put32(0x0c, 3); put32(0x14, 2); put32(0x24, 0x80); put32(0x28, 0x80);
    const char *prefix = "awdl";
    __builtin_memcpy(info.bytes + 0x30, &prefix, sizeof(prefix));
    put32(0x38, 0);
    const uint16_t headroom = 0x40;
    __builtin_memcpy(info.bytes + 0x3c, &headroom, sizeof(headroom));
    put32(0x40, static_cast<uint32_t>(flags));
    put32(0x48, 1428); put32(0x4c, 1428);
    __builtin_memcpy(info.bytes + 0x108, mac, sizeof(mac));
    return iface.registerEthernetInterface(&info, queues, 4, tx, rx, 0);
}
}
