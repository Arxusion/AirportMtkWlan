//
//  MtkHalService.hpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/3/30.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

/*
* Copyright (C) 2020  钟先耀
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*/

#ifndef MtkHalService_hpp
#define MtkHalService_hpp

#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>

#include "MtkDriverInfo.hpp"
#include "MtkDriverController.hpp"

#include <net80211/ieee80211_var.h>

#ifdef MTK_NATIVE_AWDL
namespace MtkAwdl { struct VisitIntent; struct AnnouncementCompletions; struct PeerTuneRequest; struct WtblDiag; enum class TxKind : uint8_t; }
#endif

class MtkHalService : public OSObject {
    OSDeclareAbstractStructors(MtkHalService)
    
public:
    
    virtual bool attach(IOPCIDevice *device) = 0;
    
    virtual void detach(IOPCIDevice *device) = 0;
    
    virtual IOReturn enable(IONetworkInterface *interface) = 0;
    
    virtual IOReturn disable(IONetworkInterface *interface) = 0;
    
    virtual struct ieee80211com *get80211Controller() = 0;
    /* Regulatory country code synchronization (ISO 3166-1 alpha-2 or "00"). */
    virtual IOReturn setCountryCode(const char *) { return kIOReturnUnsupported; }

#ifdef AIRPORT_WCL
    /* Native Wi-Fi (AirportMtkWlan): off-channel time per channel macOS asks scans to use. */
    virtual IOReturn setScanHomeAwayTime(uint32_t) { return kIOReturnUnsupported; }
#endif
    
    virtual MtkDriverInfo *getDriverInfo() = 0;
    
    virtual MtkDriverController *getDriverController() = 0;
    
    virtual bool isMT7922() { return false; }
    
    /* Periodic hardware state dump / interrupt poll, called on the main work loop. */
    virtual void debugPoll() {}
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    virtual IOReturn transmitAwdlAnnouncement(const uint8_t *, size_t, MtkAwdl::TxKind, uint8_t, bool) { return kIOReturnUnsupported; }
    virtual void flushAwdlData() {}
    virtual uint8_t getAwdlChannel(bool &allowed, uint8_t *visitHome = nullptr, uint8_t *windowChannel = nullptr) { allowed = false; return 0; }
    virtual void serviceAwdlSlots(const uint8_t *, const MtkAwdl::VisitIntent * = nullptr) {}
    virtual bool readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &) { return false; }
    virtual IOReturn setAwdlMacAddress(const uint8_t *, bool) { return kIOReturnUnsupported; }
    virtual IOReturn tuneAwdlPeer(const MtkAwdl::PeerTuneRequest &) { return kIOReturnUnsupported; }
    virtual bool readAwdlWtblDiag(MtkAwdl::WtblDiag &) { return false; }
#endif

    /*
     * System sleep / wake, called on the main work loop by the front end's
     * power state change. The card loses power in S3: suspend() quiets it,
     * resume() takes it back and reloads the firmware.
     */
    virtual void suspend() {}
    virtual void resume() {}
    
    virtual void free() override;

public:
    virtual bool initWithController(IOEthernetController *controller, IOWorkLoop *workloop, IOCommandGate *commandGate);
    
protected:
    
    int tsleep_nsec(void *ident, int priority, const char *wmesg, uint64_t timo);
    
    void wakeupOn(void* ident);
    
    IOEthernetController *getController();
    
    IOCommandGate *getMainCommandGate();
    
    IOWorkLoop *getMainWorkLoop();
    
private:
    IOEthernetController *controller;
    IOCommandGate *mainCommandGate;
    IOWorkLoop *mainWorkLoop;

    lck_grp_t *inner_gp;
    lck_grp_attr_t *inner_gp_attr;
    lck_attr_t *inner_attr;
    lck_mtx_t *inner_lock;
};

#endif /* MtkHalService_hpp */
