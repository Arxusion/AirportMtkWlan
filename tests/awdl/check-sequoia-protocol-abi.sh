#!/bin/bash
# Compile only: never load a kext or call a private interface. Offsets from
# 24H241 BootKC IO80211AWDLProtocol / AppleBCMWLANProximityInterface tables.
set -eu
cd "$(dirname "$0")/../.."
incs=(-I "${MACKERNELSDK:-MacKernelSDK}/Headers" -isystem mtk80211/openbsd -isystem mtk80211 -isystem include)
while IFS= read -r d; do incs+=(-I "$d"); done < <(find SimpleMtkWlan include mtk80211 -type d)
asm=$(xcrun clang++ -target x86_64-apple-macos11 -std=gnu++14 -mkernel -fapple-kext -fno-exceptions -fno-rtti -Wno-everything -DKERNEL -D__PRIVATE_SPI__ -DAIRPORT_WCL -DIO80211FAMILY_V2 -D__IO80211_TARGET=__MAC_15_2 -include SimpleMtkWlan/PrivateSPI.pch "${incs[@]}" -O2 -S -o - -x c++ - <<'CPP'
#include <Airport/apple_private_spi.h>
#include <Airport/macOS15/IO80211AWDLProtocol.h>
#include "AirportMtkWlan/MtkSequoiaAwdlRegistration.hpp"
IOReturn registration(IOSkywalkEthernetInterface &i, IOSkywalkPacketQueue *(&q)[4], IOSkywalkPacketBufferPool *tx, IOSkywalkPacketBufferPool *rx, const uint8_t (&mac)[6]) {
    static_assert(__is_same(decltype(i.registerEthernetInterface(nullptr, q, 4, tx, rx, 0)), IOReturn), "must propagate full Skywalk status");
    return MtkSequoiaAwdl::registerQueues(i, q, tx, rx, mac, MtkSequoiaAwdl::RegistrationFlags::normal);
}
#define CHECK(tag, method, type) extern "C" IOReturn tag(IO80211AWDLProtocol *p, type *d) { return p->method(d); }
CHECK(first, getSSID, apple80211_ssid_data)
CHECK(syncRead, getAWDL_SYNC_ENABLED, apple80211_awdl_sync_enabled)
CHECK(syncWrite, setAWDL_SYNC_ENABLED, apple80211_awdl_sync_enabled)
CHECK(last, setAWDL_RTG_PEER_STATS_CONFIG, apple80211_rtg_peer_stats_cfg)
CPP
)
for check in first:4000 syncRead:4040 syncWrite:4240 last:4496; do
  printf '%s\n' "$asm" | awk -v label="_${check%:*}:" -v disp="${check#*:}" '$1 == label {active=1;next} /^_[[:alnum:]_]+:/ {active=0} active && /movq|jmpq|callq/ && $0 ~ ("[^0-9]" disp "\\(") {found=1} END {exit !found}' || { echo "ABI mismatch: $check" >&2; exit 1; }
done
echo 'PASS: Sequoia AWDL sizes and four native virtual dispatch offsets'
