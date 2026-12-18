// Version-agnostic AWDL / Skywalk ABI includes.
//
// The AWDL interface (IO80211AWDLProtocol) and the IOSkywalk ABI views are
// declared per macOS release in include/Airport/macOS15 (Sequoia) and
// include/Airport/macOS26 (Tahoe). The C++ mangled names verified identical
// across both releases, so driver code can include this shim and keep a single
// source tree.
#pragma once

#if __IO80211_TARGET == __MAC_26_0
#include <Airport/macOS26/IO80211AWDLProtocol.h>
#include <Airport/macOS26/IOSkywalkQueueFactories.h>
#include <Airport/macOS26/IO80211ManagementBuffer.h>
#include <Airport/macOS26/IOSkywalkPacketView.h>
#else
#include <Airport/macOS15/IO80211AWDLProtocol.h>
#include <Airport/macOS15/IOSkywalkQueueFactories.h>
#include <Airport/macOS15/IO80211ManagementBuffer.h>
#include <Airport/macOS15/IOSkywalkPacketView.h>
#endif
