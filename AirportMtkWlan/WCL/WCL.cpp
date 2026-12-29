//
//  WCL.cpp
//  AirportItlwm
//
//  Created by laobamac on 2026/10/1.
//  Copyright © 2026 laobamac. All rights reserved.
//

#ifdef AIRPORT_WCL
#include "../AirportItlwmV2.hpp"
#include "../AirportItlwmSkywalkInterface.hpp"
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <net80211/ieee80211_node.h>
#include <net80211/ieee80211_sae.h>
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_priv.h>
#include <crypto/sha1.h>

extern IOCommandGate *_fCommandGate;

struct AirportItlwmSkywalkInterface::CountryUpdate {
    AirportItlwmSkywalkInterface *interface;
    AirportItlwm *controller;
    IOCommandGate *gate;
    IO80211WorkQueue *queue;
    thread_call_t call;
};

void AirportItlwmSkywalkInterface::deferWCLCountryUpdate()
{
    auto queue = instance->getWorkQueue();
    if (wclStopping || !_fCommandGate || !queue)
        return;
    auto update = static_cast<CountryUpdate *>(IOMalloc(sizeof(CountryUpdate)));
    if (!update)
        return;
    update->call = thread_call_allocate(wclCountryUpdateThread, update);
    if (!update->call) {
        IOFree(update, sizeof(*update));
        return;
    }
    update->interface = this;
    update->controller = instance;
    update->gate = _fCommandGate;
    update->queue = queue;
    retain();
    instance->retain();
    update->gate->retain();
    queue->retain();
    thread_call_enter(update->call);
}

void AirportItlwmSkywalkInterface::wclCountryUpdateThread(void *arg, void *)
{
    auto update = static_cast<CountryUpdate *>(arg);
    // Native country notifications synchronously query WCL. Holding the gate
    // is necessary, but executing on the driver's workloop thread is forbidden.
    update->gate->runAction(wclCountryUpdateGated, update);
    thread_call_free(update->call);
    update->interface->release();
    update->controller->release();
    update->gate->release();
    update->queue->release();
    IOFree(update, sizeof(*update));
}

IOReturn AirportItlwmSkywalkInterface::wclCountryUpdateGated(
    OSObject *, void *arg, void *, void *, void *)
{
    auto update = static_cast<CountryUpdate *>(arg);
    if (update->interface->wclStopping)
        return kIOReturnNotReady;
    if (!update->queue->inGate() || update->queue->onThread())
        return kIOReturnNotPermitted;
    update->interface->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, nullptr, 0, false);
    return kIOReturnSuccess;
}

bool AirportItlwmSkywalkInterface::initWCL()
{
    joinTimer = IOTimerEventSource::timerEventSource(this, wclJoinTimeout);
    if (!joinTimer)
        return false;
    return instance->getWorkQueue()->addEventSource(joinTimer) == kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::stopWCL()
{
    // Pending country tasks must observe shutdown under the same gate.
    const bool wasStopping = wclStopping;
    if (!wasStopping && _fCommandGate && instance && fHalService)
        _fCommandGate->runAction(stopWCLGated, this);
    wclStopping = true;
    if (joinTimer) {
        joinTimer->cancelTimeout();
        if (joinTimer->getWorkLoop())
            joinTimer->getWorkLoop()->removeEventSource(joinTimer);
        OSSafeReleaseNULL(joinTimer);
    }
    if (scanSource)
        scanSource->cancelTimeout();
    scanPending = joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    if (!wasStopping && fHalService) {
        ieee80211com *ic = fHalService->get80211Controller();
        ieee80211_assoc_cancel(ic);
        ic->ic_wcl_join_requested = false;
        ic->ic_wcl_candidates = {};
        ic->ic_wcl_apple_ie = 0;
        ic->ic_wcl_hotspot_flag = 0;
        ic->ic_wcl_scan_requested = false;
        ic->ic_wcl_scan_target_count = 0;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
        ieee80211_clear_sae_credentials(ic);
        if (ic->ic_bss)
            ieee80211_sae_free(ic->ic_bss);
    }
}

IOReturn AirportItlwmSkywalkInterface::stopWCLGated(
    OSObject *, void *arg, void *, void *, void *)
{
    auto self = static_cast<AirportItlwmSkywalkInterface *>(arg);
    if (self->instance)
        self->instance->setEAPOLTransport(false);
    self->wclRsnPending = self->portAuthorized = false;
    self->updateWCLLinkQuality(true);
    self->wclStopping = true;
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::updateWCLLinkQuality(bool force)
{
    if (_fCommandGate)
        _fCommandGate->runAction(updateWCLLinkQualityGated, this,
                                reinterpret_cast<void *>(uintptr_t(force)));
}

IOReturn AirportItlwmSkywalkInterface::updateWCLLinkQualityGated(
    OSObject *, void *arg0, void *arg1, void *, void *)
{
    auto self = static_cast<AirportItlwmSkywalkInterface *>(arg0);
    if (self->wclStopping || !self->fHalService)
        return kIOReturnNotReady;
    auto queue = self->instance->getWorkQueue();
    if (!queue || !queue->inGate())
        return kIOReturnNotPermitted;
    auto interface = self->mExpansionData ? self->getBSDInterface() : nullptr;
    if (!interface) {
        self->wclLinkQualityInterface = nullptr;
        self->wclReportedLinkQuality = -2;
        return kIOReturnNotReady;
    }
    auto ic = self->fHalService->get80211Controller();
    int quality = -2;
    if (self->portAuthorized && self->linkState() == kIO80211NetworkLinkUp &&
        (ifnet_flags(interface) & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING) &&
        ic && ic->ic_state == IEEE80211_S_RUN && ic->ic_bss &&
        IEEE80211_ADDR_EQ(ic->ic_bss->ni_bssid, self->joinBSSID)) {
        int rssi = IWM_MIN_DBM + ic->ic_bss->ni_rssi;
        quality = rssi >= -75 ? 100 : (rssi >= -85 ? 70 : 30);
    }
    if (arg1 || quality != self->wclReportedLinkQuality ||
        interface != self->wclLinkQualityInterface) {
        XYLog("updateWCLLinkQuality: quality=%d (was %d) portAuthorized=%d linkUp=%d state=%d\n",
              quality, self->wclReportedLinkQuality, self->portAuthorized ? 1 : 0,
              self->linkState() == kIO80211NetworkLinkUp ? 1 : 0,
              ic ? int(ic->ic_state) : -1);
        self->setLQM(static_cast<unsigned long long>(static_cast<long long>(quality)));
        self->wclReportedLinkQuality = quality;
        self->wclLinkQualityInterface = interface;
    }
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::free()
{
    if (joinTimer)
        stopWCL();
    IO80211InfraProtocol::free();
}

IOReturn AirportItlwmSkywalkInterface::wclCommand(OSObject *owner, void *a0, void *a1, void *a2, void *a3)
{
    auto self = static_cast<AirportItlwmSkywalkInterface *>(a0);
    IOReturn rv = self->wclCommandImpl(owner, a0, a1, a2, a3);
    /* Exit log: pair with the entry log in wclCommandImpl so a single reboot
       shows both the command the framework issued and how we answered it. */
    ieee80211com *ic = (self && self->fHalService) ? self->fHalService->get80211Controller() : nullptr;
    XYLog("wclCommandRsp: cmd=%lu rv=0x%x state=%d joinPending=%d firstBeacon=%d "
          "portAuthorized=%d bssValid=%d bss=%d\n",
          (unsigned long)uintptr_t(a1), int(rv), ic ? int(ic->ic_state) : -1,
          self && self->joinPending ? 1 : 0, self && self->firstBeaconNotified ? 1 : 0,
          self && self->portAuthorized ? 1 : 0, self && self->wclBssValid ? 1 : 0,
          ic && ic->ic_bss ? 1 : 0);
    return rv;
}

IOReturn AirportItlwmSkywalkInterface::wclCommandImpl(OSObject *, void *a0, void *a1, void *a2, void *)
{
    auto self = static_cast<AirportItlwmSkywalkInterface *>(a0);
    if (self->wclStopping)
        return kIOReturnNotReady;
    {
        /*
         * Instrumentation (brief r7 §6 P1): record every WCL command the
         * framework issues while the link is up, so the ~10 s forced-leave
         * sequence (WCL_REASSOC -> resetStuckDataPathCheck -> case 3) can be
         * attributed to the queries that preceded it. Timestamps use
         * mach_absolute_time (nanoseconds) so they survive sleep and align
         * with the kernel unified log.
         */
        ieee80211com *dbgIc = self->fHalService ? self->fHalService->get80211Controller() : nullptr;
        uint64_t dbgNs = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &dbgNs);
        XYLog("wclCommand: cmd=%lu ns=%llu state=%d scanPending=%d joinPending=%d "
              "portAuthorized=%d assocNotified=%d firstBeacon=%d bssValid=%d beacons=%u\n",
              (unsigned long)uintptr_t(a1), (unsigned long long)dbgNs,
              dbgIc ? int(dbgIc->ic_state) : -1,
              self->scanPending ? 1 : 0, self->joinPending ? 1 : 0,
              self->portAuthorized ? 1 : 0, self->assocNotified ? 1 : 0,
              self->firstBeaconNotified ? 1 : 0, self->wclBssValid ? 1 : 0,
              (unsigned)self->wclAssociatedBeacons);
    }
    switch (uintptr_t(a1)) {
        case 16: {
            auto *legacy = static_cast<apple80211_assoc_data *>(a2);
            AirportWCL::JoinRequest join = {};
            if (!legacy || !AirportWCL::decodeLegacyJoin(*legacy, join))
                return kIOReturnBadArgument;
            return self->startWCLJoin(join);
        }
        case 13: return self->copyWCLChannels(a2);
        case 14: return self->copyWCLTrafficCounters(a2);
        case 15:
            return self->fHalService->setScanHomeAwayTime(
                AirportWCL::read32(static_cast<const uint8_t *>(a2)));
        case 12:
            self->handleWCLEvent(int(uintptr_t(a2)), nullptr);
            return kIOReturnSuccess;
        case 11: self->clearWCLPMKSA(); return kIOReturnSuccess;
        case 8: return self->installWCLKey(static_cast<apple80211_key *>(a2));
        case 9: return self->accessWCLRSN(static_cast<apple80211_rsn_ie_data *>(a2), true);
        case 10: return self->accessWCLRSN(static_cast<apple80211_rsn_ie_data *>(a2), false);
        case 0: return self->beginWCLScan(static_cast<apple80211ScanRequest *>(a2));
        case 1: return self->beginWCLJoin(static_cast<apple80211AssocCandidates *>(a2));
        case 2: return self->abortWCLJoin();
        case 3: return self->leaveWCLNetwork("wcl-command");
        case 6: {
            IOReturn rv = self->copyWCLExtendedBss(a2);
            XYLog("getWCL_EXTENDED_BSS_INFO: state=%d bss=%d rv=0x%x\n",
                  int(self->fHalService->get80211Controller()->ic_state),
                  self->fHalService->get80211Controller()->ic_bss != nullptr, int(rv));
            return rv;
        }
        case 7:
            if (!a2 || !self->wclBssValid || !self->wclAssociatedBeacons)
                return kIOReturnNotReady;
            memcpy(a2, self->wclBeaconInfo, sizeof(self->wclBeaconInfo));
            return kIOReturnSuccess;
        case 5: {
            bool valid = a2 && self->wclBssValid;
            if (valid)
                memcpy(a2, self->wclBssInfo, sizeof(self->wclBssInfo));
            ieee80211com *wic = self->fHalService->get80211Controller();
            XYLog("getWCL_BSS_INFO: bssValid=%d assocNotified=%d assocBeacons=%u bss=%d curBssid=%02x:%02x:%02x:%02x:%02x:%02x joinBssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  valid ? 1 : 0, self->assocNotified ? 1 : 0,
                  self->wclAssociatedBeacons, wic->ic_bss != nullptr,
                  wic->ic_bss ? wic->ic_bss->ni_bssid[0] : 0,
                  wic->ic_bss ? wic->ic_bss->ni_bssid[1] : 0,
                  wic->ic_bss ? wic->ic_bss->ni_bssid[2] : 0,
                  wic->ic_bss ? wic->ic_bss->ni_bssid[3] : 0,
                  wic->ic_bss ? wic->ic_bss->ni_bssid[4] : 0,
                  wic->ic_bss ? wic->ic_bss->ni_bssid[5] : 0,
                  self->joinBSSID[0], self->joinBSSID[1], self->joinBSSID[2],
                  self->joinBSSID[3], self->joinBSSID[4], self->joinBSSID[5]);
            return valid ? kIOReturnSuccess : kIOReturnNotReady;
        }
        case 4:
            self->finishWCLScan(kIOReturnAborted);
            return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_SCAN_REQ(apple80211ScanRequest *request)
{
    return _fCommandGate->runAction(wclCommand, this, nullptr, request);
}

IOReturn AirportItlwmSkywalkInterface::setWCL_SCAN_ABORT(void *)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(4));
}

IOReturn AirportItlwmSkywalkInterface::setWCL_ASSOCIATE(apple80211AssocCandidates *request)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(1), request);
}

#if __IO80211_TARGET == __MAC_15_2
IOReturn AirportItlwmSkywalkInterface::setWCL_JOIN_ABORT(void *)
#else
IOReturn AirportItlwmSkywalkInterface::setWCL_JOIN_ABORT(apple80211_wcl_abort_join *)
#endif
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(2));
}

IOReturn AirportItlwmSkywalkInterface::setWCL_LEAVE_NETWORK(apple80211_leave_network *)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(3));
}

IOReturn AirportItlwmSkywalkInterface::setWCL_REASSOC(apple80211_reassoc *)
{
    /*
     * IO80211PeerMonitor::checkForDPS() fires WCL_REASSOC after idle intervals
     * with successfulTx:0, as a *recovery* action: kernel-side evidence shows
     *   Set WCL_REASSOC -> FAIL(Unsupported)
     *   resetStuckDataPathCheck        (27 ms later)
     *   setLinkStateInternal: DOWN     (forced WCL_LEAVE_NETWORK, case 3)
     * i.e. a refused recovery escalates straight into a forced tear-down.
     *
     * We still do NOT emit an unsolicited same-BSSID REASSOC_REQ (that would
     * tear down the live RSN keys / AWDL), but we now answer success so the
     * framework stops treating the data path as unrecoverable.
     * [r9 A/B-1 experiment: flip Unsupported -> Success]
     */
    XYLog("setWCL_REASSOC: called -> returning SUCCESS (no frame sent)\n");
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::replayWCLCachedScan(const AirportWCL::ScanRequest &scan)
{
    ieee80211com *ic = fHalService->get80211Controller();
    struct ieee80211_node *ni;
    bool restrictChan = scan.channelCount != 0;
    bool filterSsid = scan.type != 2 && scan.targets.count > 0 && !scan.targets.wildcard;

    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        if (!ni->ni_chan || ni->ni_chan == IEEE80211_CHAN_ANYC ||
            !ni->ni_rsnie_tlv || !ni->ni_rsnie_tlv_len)
            continue;
        unsigned ch = ieee80211_chan2ieee(ic, ni->ni_chan);
        if (!ch || !AirportWCL::scanChannelSelected(scan.channels, restrictChan, ch))
            continue;
        if (filterSsid) {
            bool matched = false;
            for (unsigned i = 0; i < scan.targets.count; ++i) {
                if (ni->ni_esslen == scan.targets.lengths[i] &&
                    memcmp(ni->ni_essid, scan.targets.ssids[i], scan.targets.lengths[i]) == 0) {
                    matched = true;
                    break;
                }
            }
            if (!matched)
                continue;
        }
        publishWCLBeacon(ni, ni->ni_rsnie_tlv, ni->ni_rsnie_tlv_len);
    }
}

IOReturn AirportItlwmSkywalkInterface::beginWCLScan(apple80211ScanRequest *request)
{
    AirportWCL::ScanRequest scan;
    if (!AirportWCL::decodeScan(request, 0x1550, scan))
        return kIOReturnBadArgument;
    ieee80211com *ic = fHalService->get80211Controller();
    // Instrumentation (r7 §6 P2): quantify the framework-requested scan duty
    // cycle vs. the home/away budget it handed us (case 15).
    XYLog("beginWCLScan: channels=%u type=%u targets=%u wildcard=%d awayBudgetMs=%u\n",
          scan.channelCount, scan.type, (unsigned)scan.targets.count,
          scan.targets.wildcard ? 1 : 0,
          ic ? ic->ic_wcl_scan_away_time_ms : 0);
    if (!(ic->ic_if.if_flags & IFF_RUNNING))
        return kIOReturnNotReady;
    // Clear stale F_BGSCAN left if the link exited RUN while a background scan ran.
    if ((ic->ic_flags & IEEE80211_F_BGSCAN) && ic->ic_state != IEEE80211_S_RUN)
        ic->ic_flags &= ~IEEE80211_F_BGSCAN;
    if (scanPending || joinPending || (ic->ic_flags & IEEE80211_F_BGSCAN))
        return kIOReturnBusy;
    if (ic->ic_state == IEEE80211_S_AUTH || ic->ic_state == IEEE80211_S_ASSOC)
        return kIOReturnBusy;
    if (scan.channelCount) {
        bool usable = false;
        for (unsigned channel = 1; channel <= IEEE80211_CHAN_MAX; ++channel)
            if (ic->ic_channels[channel].ic_flags &&
                AirportWCL::scanChannelSelected(scan.channels, true, channel))
                usable = true;
        if (!usable)
            return kIOReturnUnsupported;
    }
    scanPending = true;
    scanCompleted = false;
    scanSkipCompletion = (ic->ic_state == IEEE80211_S_SCAN && !ic->ic_wcl_scan_idle);
    ic->ic_wcl_scan_requested = true;
    ic->ic_wcl_scan_active = scan.type != 2;
    ic->ic_wcl_scan_ssid_length = scan.type == 2 ? 0 : scan.ssidLength;
    memcpy(ic->ic_wcl_scan_ssid, scan.ssid, sizeof(scan.ssid));
    if (scan.type == 2) {
        ic->ic_wcl_scan_target_count = 0;
        ic->ic_wcl_scan_wildcard = true;
    } else {
        ic->ic_wcl_scan_target_count = scan.targets.count;
        memcpy(ic->ic_wcl_scan_target_lengths, scan.targets.lengths,
               sizeof(ic->ic_wcl_scan_target_lengths));
        memcpy(ic->ic_wcl_scan_targets, scan.targets.ssids,
               sizeof(ic->ic_wcl_scan_targets));
        ic->ic_wcl_scan_wildcard = scan.targets.wildcard;
    }
    ic->ic_wcl_scan_restricted = scan.channelCount != 0;
    memcpy(ic->ic_wcl_scan_channels, scan.channels, sizeof(scan.channels));
    scanSource->setTimeoutMS(20000);
    if (ic->ic_state == IEEE80211_S_RUN) {
        ic->ic_wcl_scan_cache_ok =
            !scan.ssidLength && !scan.targets.count && !RB_EMPTY(&ic->ic_tree);
        ieee80211_begin_cache_bgscan(&ic->ic_if);
        ic->ic_wcl_scan_cache_ok = false;
        if (!(ic->ic_flags & IEEE80211_F_BGSCAN)) {
            ic->ic_wcl_scan_requested = false;
            if (!RB_EMPTY(&ic->ic_tree)) {
                replayWCLCachedScan(scan);
                scanCompleted = true;
                scanSource->setTimeoutMS(1);
                return kIOReturnSuccess;
            }
            scanPending = false;
            scanSource->cancelTimeout();
            return kIOReturnBusy;
        }
    } else if (ic->ic_state != IEEE80211_S_SCAN) {
        int error = ic->ic_newstate(ic, IEEE80211_S_SCAN, -1);
        if (error) {
            scanPending = false;
            ic->ic_wcl_scan_requested = false;
            scanSource->cancelTimeout();
            return kIOReturnError;
        }
    } else if (ic->ic_wcl_scan_idle) {
        // The stack waits for us between scans (ieee80211_end_scan).
        ic->ic_wcl_scan_idle = false;
        scanSkipCompletion = false;
        ieee80211_next_scan(&ic->ic_if);
    }
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::finishWCLScan(IOReturn status)
{
    if (!scanPending)
        return;
    scanPending = false;
    scanCompleted = false;
    scanSource->cancelTimeout();
    fHalService->get80211Controller()->ic_wcl_scan_requested = false;
    XYLog("finishWCLScan: status=0x%x -> post ScanDone\n", int(status));
    postMessage(AirportWCL::ScanDone, &status, sizeof(status), true);
}

void AirportItlwmSkywalkInterface::completeWCLScan()
{
    if (!wclStopping)
        finishWCLScan(scanCompleted ? kIOReturnSuccess : kIOReturnTimeout);
}

bool nmx_hide_24ghz_twin(struct ieee80211com *ic, const struct ieee80211_node *node);

void AirportItlwmSkywalkInterface::publishWCLBeacon(const ieee80211_node *node, const uint8_t *ies, size_t length)
{
    if (!node || node->ni_esslen > 32 || !AirportWCL::validIEs(ies, length))
        return;
    ieee80211com *ic = fHalService->get80211Controller();
    if (!node->ni_chan || node->ni_chan == IEEE80211_CHAN_ANYC)
        return;
    unsigned channel = ieee80211_chan2ieee(ic, node->ni_chan);
    if (!channel || channel > 196)
        return;
    /* nmx prefer-5 GHz: keep the joined BSS's info current, hide other 2.4 GHz twins of 5 GHz SSIDs */
    if (!(assocNotified && IEEE80211_ADDR_EQ(node->ni_bssid, joinBSSID)) && nmx_hide_24ghz_twin(ic, node))
        return;
    size_t size = sizeof(AirportWCL::BeaconMetadata) + length;
    auto metadata = static_cast<AirportWCL::BeaconMetadata *>(IOMalloc(size));
    if (!metadata)
        return;
    *metadata = {};
    metadata->ieLength = uint32_t(length);
    metadata->channelSpec = uint16_t(channel | (IEEE80211_IS_CHAN_5GHZ(node->ni_chan) ? 0xd000 : 0x1000));
    metadata->channel = channel;
    metadata->ssidLength = node->ni_esslen;
    memcpy(metadata->ssid, node->ni_essid, node->ni_esslen);
    memcpy(metadata->bssid, node->ni_bssid, 6);
    metadata->rssi = IWM_MIN_DBM + node->ni_rssi;
    metadata->interval = node->ni_intval;
    metadata->capability = node->ni_capinfo;
    metadata->flags = AirportWCL::SSIDPresent | AirportWCL::RSSIValid;
    memcpy(metadata + 1, ies, length);
    metadata->ieLength = uint32_t(length);
    size_t messageSize = sizeof(*metadata) + metadata->ieLength;
    if (assocNotified && IEEE80211_ADDR_EQ(node->ni_bssid, joinBSSID)) {
        wclBssValid = messageSize <= sizeof(wclBssInfo);
        /* Beacon arrives every ~100 ms; log only the first association window
           and sparsely afterwards so the ring buffer keeps join/leave evidence. */
        if (!firstBeaconNotified || (wclAssociatedBeacons % 1000) == 0)
            XYLog("publishWCLBeacon: bssid=%02x:%02x:%02x:%02x:%02x:%02x ssidLen=%u ch=%u rssi=%d ieLen=%u msgSize=%zu bssValid=%d firstBeacon=%d portAuthorized=%d\n",
              metadata->bssid[0], metadata->bssid[1], metadata->bssid[2],
              metadata->bssid[3], metadata->bssid[4], metadata->bssid[5],
              metadata->ssidLength, metadata->channel, int(metadata->rssi),
              unsigned(metadata->ieLength), messageSize, wclBssValid ? 1 : 0,
              firstBeaconNotified ? 1 : 0, portAuthorized ? 1 : 0);
        if (wclBssValid) {
            bzero(wclBssInfo, sizeof(wclBssInfo));
            memcpy(wclBssInfo, metadata, messageSize);
        }
    }
    postMessage(AirportWCL::ScanResult, metadata, messageSize, true);
    IOFree(metadata, size);
}

void AirportItlwmSkywalkInterface::clearWCLPMKSA()
{
    auto ic = fHalService->get80211Controller();
    ieee80211_pmk *pmk;
    while ((pmk = TAILQ_FIRST(&ic->ic_pmksa))) {
        TAILQ_REMOVE(&ic->ic_pmksa, pmk, pmk_next);
        explicit_bzero(pmk, sizeof(*pmk));
        ::free(pmk);
    }
}

IOReturn AirportItlwmSkywalkInterface::setCLEAR_PMKSA_CACHE(void *)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(11));
}

IOReturn AirportItlwmSkywalkInterface::installWCLKey(apple80211_key *key)
{
    static_assert(sizeof(apple80211_key) == 0x94, "WCL cipher key layout");
    if (!key) {
        XYLog("installWCLKey: null key\n");
        return kIOReturnBadArgument;
    }
    /*
     * WCL's eapolclient first issues an empty (len=0) PMK/MSK/PMKSA call to
     * clear the cached key, then sends the real 32-byte MSK after the 802.1X
     * handshake completes.  Treat the empty call as success like the legacy
     * (non-WCL) path does; returning BadArgument makes the supplicant declare
     * 802.1X failure and tear the link down every retry interval.
     */
    if (key->key_len == 0 &&
        (key->key_cipher_type == APPLE80211_CIPHER_PMK ||
         key->key_cipher_type == APPLE80211_CIPHER_PMKSA ||
         key->key_cipher_type == APPLE80211_CIPHER_MSK)) {
        XYLog("installWCLKey: clear cipher=%u len=0 -> success\n",
              unsigned(key->key_cipher_type));
        return kIOReturnSuccess;
    }
    bool valid = AirportWCL::validCipherKey(key->key_cipher_type, key->key_len,
            key->key_flags, key->key_index, key->key_rsc_len);
    XYLog("installWCLKey: cipher=%u len=%u flags=0x%x idx=%u rscLen=%u valid=%d\n",
          unsigned(key->key_cipher_type), unsigned(key->key_len),
          unsigned(key->key_flags), unsigned(key->key_index),
          unsigned(key->key_rsc_len), valid);
    if (!valid)
        return kIOReturnBadArgument;
    auto ic = fHalService->get80211Controller();
    auto ni = ic->ic_bss;
    if (!ic->ic_wcl_enterprise || !ni || ic->ic_state != IEEE80211_S_RUN) {
        XYLog("installWCLKey: not ready enterprise=%d ni=%d state=%d\n",
              ic->ic_wcl_enterprise ? 1 : 0, ni != nullptr ? 1 : 0,
              int(ic->ic_state));
        return kIOReturnNotReady;
    }
    if (key->key_cipher_type == APPLE80211_CIPHER_PMK ||
        key->key_cipher_type == APPLE80211_CIPHER_PMKSA ||
        key->key_cipher_type == APPLE80211_CIPHER_MSK) {
        // WCL's native user-client rejects PTK/GTK, and delivers a PMK/MSK
        // instead. Use the existing net80211 four-way/group-key handshake.
        if (!ieee80211_is_8021x_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
            XYLog("installWCLKey: rejected PMK/PMKSA/MSK akm=0x%x (not 8021x)\n",
                  unsigned(ni->ni_rsnakms));
            return kIOReturnBadArgument;
        }
        uint8_t any = 0;
        for (auto byte : key->key_ea.octet) any |= byte;
        if (any && !IEEE80211_ADDR_EQ(key->key_ea.octet, ni->ni_bssid)) {
            XYLog("installWCLKey: rejected PMK/PMKSA/MSK key_ea=%02x:%02x:%02x:%02x:%02x:%02x bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  key->key_ea.octet[0], key->key_ea.octet[1], key->key_ea.octet[2],
                  key->key_ea.octet[3], key->key_ea.octet[4], key->key_ea.octet[5],
                  ni->ni_bssid[0], ni->ni_bssid[1], ni->ni_bssid[2],
                  ni->ni_bssid[3], ni->ni_bssid[4], ni->ni_bssid[5]);
            return kIOReturnBadArgument;
        }
        auto pmk = ieee80211_pmksa_add(ic, (enum ieee80211_akm)ni->ni_rsnakms,
                                     ni->ni_macaddr, key->key, 0);
        XYLog("installWCLKey: PMK add cipher=%u result=%s\n",
              unsigned(key->key_cipher_type),
              pmk ? "ok" : "failed");
        IOReturn result = pmk ? kIOReturnSuccess : kIOReturnNoMemory;
        return result;
    }
    XYLog("installWCLKey: unsupported cipher=%u\n", unsigned(key->key_cipher_type));
    return kIOReturnUnsupported;
}

IOReturn AirportItlwmSkywalkInterface::accessWCLRSN(apple80211_rsn_ie_data *data, bool write)
{
    if (!data) return kIOReturnBadArgument;
    auto ic = fHalService->get80211Controller();
    if (write) {
        XYLog("accessWCLRSN: write len=%u -> Unsupported (net80211 owns RSN IE)\n",
              unsigned(data->len));
        if (!AirportWCL::validRSNOverride(data->ie, data->len))
            return kIOReturnBadArgument;
        // net80211 constructs negotiated IEs for its own key handshake.
        return kIOReturnUnsupported;

    }
    const uint8_t *ie = ic->ic_bss ? ic->ic_bss->ni_rsnie : nullptr;
    if (!ie) {
        XYLog("accessWCLRSN: read -> NotReady (no RSN IE)\n");
        return kIOReturnNotReady;
    }
    size_t length = size_t(ie[1]) + 2;
    if (length > sizeof(data->ie)) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->len = length;
    memcpy(data->ie, ie, length);
    XYLog("accessWCLRSN: read len=%zu -> Success\n", length);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::beginWCLJoin(apple80211AssocCandidates *request)
{
    AirportWCL::JoinRequest join;
    if (!AirportWCL::decodeJoin(request, AirportWCL::joinPrefixSize, join)) {
        return kIOReturnBadArgument;
    }
    return startWCLJoin(join);
}

/* These optional controller properties are indexed by the exact SSID bytes.
 * Neither dictionary contains passphrases or derived keys. */
static OSObject *personalSSIDOption(IOService *controller, const AirportWCL::JoinRequest &join,
                                    const char *name)
{
    auto *ids = OSDynamicCast(OSDictionary, controller->getProperty(name));
    if (!ids || join.ssidLength > sizeof(join.ssid)) return nullptr;
    static const char digits[] = "0123456789abcdef";
    char ssid[65] = {};
    for (unsigned i = 0; i < join.ssidLength; ++i) {
        ssid[2 * i] = digits[join.ssid[i] >> 4];
        ssid[2 * i + 1] = digits[join.ssid[i] & 15];
    }
    return ids->getObject(ssid);
}

/* WCL has no independent password-identifier field. Never infer one from
 * the password or send it to other networks. */
static bool loadSAEIdentifier(IOService *controller, const AirportWCL::JoinRequest &join,
                              uint8_t *value, size_t capacity, size_t &length)
{
    auto *entry = personalSSIDOption(controller, join, "SAEPasswordIdentifiers");
    if (!entry) return true;
    auto *identifier = OSDynamicCast(OSString, entry);
    if (!identifier || !identifier->getLength() ||
        identifier->getLength() > capacity)
        return false;
    length = identifier->getLength();
    memcpy(value, identifier->getCStringNoCopy(), length);
    return true;
}

IOReturn AirportItlwmSkywalkInterface::startWCLJoin(AirportWCL::JoinRequest &join)
{
    ieee80211com *ic = fHalService->get80211Controller();
    ieee80211_rsnparams rsn = {};
    if (auto *option = personalSSIDOption(instance, join, "SAETransitionDisable")) {
        auto *mask = OSDynamicCast(OSNumber, option);
        if (!mask || !mask->unsigned64BitValue() || mask->unsigned64BitValue() > 3 ||
            !ic->ic_transition.remember(join.ssid, join.ssidLength, mask->unsigned8BitValue())) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
    }
    const bool hasRSN = join.rsnLength && join.rsn[0] == IEEE80211_ELEMID_RSN;
    const bool mfp = (ic->ic_caps & IEEE80211_C_MFP) != 0;
    if (!AirportWCL::validRSNOverride(join.rsn, join.rsnLength) ||
        (hasRSN && (ieee80211_parse_rsn(ic, join.rsn, &rsn) || !rsn.rsn_akms)) ||
        !AirportWCL::preparePersonalJoin(join, hasRSN,
            rsn.rsn_akms & (IEEE80211_AKM_SAE | IEEE80211_AKM_FT_SAE),
            rsn.rsn_akms & (IEEE80211_AKM_PSK | IEEE80211_AKM_SHA256_PSK | IEEE80211_AKM_FT_PSK),
            mfp && (rsn.rsn_caps & IEEE80211_RSNCAP_MFPC))) {
        explicit_bzero(&join, sizeof(join));
        return kIOReturnBadArgument;
    }
    const bool sae = join.upperAuth & (APPLE80211_AUTHTYPE_WPA3_SAE | APPLE80211_AUTHTYPE_WPA3_FT_SAE);
    if (!sae && ic->ic_transition.get(join.ssid, join.ssidLength)) {
        explicit_bzero(&join, sizeof(join));
        return kIOReturnUnsupported;
    }
    if (sae && (!mfp || (join.rsnLength && (!hasRSN ||
        !(rsn.rsn_ciphers & IEEE80211_AES_CIPHERS) ||
        !ieee80211_is_aes_cipher(rsn.rsn_groupcipher))))) {
        explicit_bzero(&join, sizeof(join));
        return kIOReturnUnsupported;
    }
    auto auth = AirportWCL::classifyLegacyAuth(join);
    XYLog("WCL join ssid_len=%u bssid=%s chanspec=0x%x candidates=%u auth lower=%u upper=0x%x -> %s, key len=%u type=%u%s, rsn_ie len=%u\n",
          join.ssidLength, ether_sprintf(join.bssid), join.channelSpec, unsigned(join.candidates.count),
          join.lowerAuth, join.upperAuth,
          AirportWCL::legacyAuthName(auth), join.keyLength, join.keyCipher,
          AirportWCL::isPassphrase(join) ? " (passphrase)" : "", join.rsnLength);
    bool personal = auth == AirportWCL::LegacyAuth::Personal;
    bool enterprise = auth == AirportWCL::LegacyAuth::Enterprise;
    bool supported = auth != AirportWCL::LegacyAuth::Invalid;
    if (enterprise && hasRSN &&
        !(rsn.rsn_akms & (IEEE80211_AKM_8021X | IEEE80211_AKM_SHA256_8021X)))
        supported = false;
    // Applying a private MAC restarts firmware asynchronously. WCL can issue
    // the association before that restart has completed; keep one request
    // until the HAL reports READY rather than making the user retry it.
    if (supported && !joinPending && ic->ic_wcl_mac_reconfig &&
        (ic->ic_if.if_flags & IFF_UP)) {
        deferredJoin = join;
        memcpy(joinBSSID, join.bssid, sizeof(joinBSSID));
        explicit_bzero(&join, sizeof(join));
        joinDeferred = joinPending = true;
        joinTimer->setTimeoutMS(15000);
        return kIOReturnSuccess;
    }
    if (!supported || !(ic->ic_if.if_flags & IFF_RUNNING) || joinPending || scanPending) {
        explicit_bzero(&join, sizeof(join));
        return !supported ? kIOReturnUnsupported : kIOReturnBusy;
    }
    uint8_t identifier[sizeof(ic->ic_sae_identifier)] = {};
    size_t identifierLen = 0;
    if (sae && !loadSAEIdentifier(instance, join, identifier, sizeof(identifier), identifierLen)) {
        explicit_bzero(&join, sizeof(join));
        return kIOReturnBadArgument;
    }
    const bool roam = sae && portAuthorized && (!hasRSN || (rsn.rsn_akms & IEEE80211_AKM_FT_SAE)) &&
        ieee80211_ft_prepare_rejoin(ic, join.ssid, join.ssidLength, join.bssid,
            join.key, join.keyLength, identifier, identifierLen);
    if (!roam) {
        if (ic->ic_state == IEEE80211_S_RUN || ic->ic_state == IEEE80211_S_AUTH || ic->ic_state == IEEE80211_S_ASSOC)
            leaveWCLNetwork("rejoin-preempt");
        ieee80211_disable_rsn(ic);
        ieee80211_disable_wep(ic);
    } else {
        /* No deauthentication of the current AP before FT. The normal scan
         * transition retires its PTK and group keys before the next peer. */
        XYLog("WCL join: FT-SAE candidate, checking mobility domain during scan\n");
        instance->setEAPOLTransport(false);
        handleWCLLink(false);
    }
    clearWCLPMKSA();
    ic->ic_flags &= ~(IEEE80211_F_AUTO_JOIN | IEEE80211_F_PSK);
    ic->ic_wcl_enterprise = enterprise;
    ic->ic_wcl_personal_transition = personal && join.personalTransition;

    if (personal || enterprise) {
        ieee80211_wpaparams wpa = {};
        wpa.i_enabled = 1;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA_PSK))
            wpa.i_protos |= IEEE80211_WPA_PROTO_WPA1;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA2 | APPLE80211_AUTHTYPE_WPA2_PSK |
                              APPLE80211_AUTHTYPE_FT_PSK | APPLE80211_AUTHTYPE_FT_8021X |
                              APPLE80211_AUTHTYPE_SHA256_PSK | APPLE80211_AUTHTYPE_SHA256_8021X |
                              APPLE80211_AUTHTYPE_WPA3_SAE | APPLE80211_AUTHTYPE_WPA3_FT_SAE |
                              APPLE80211_AUTHTYPE_WPA3_ENTERPRISE |
                              APPLE80211_AUTHTYPE_WPA3_FT_ENTERPRISE))
            wpa.i_protos |= IEEE80211_WPA_PROTO_WPA2;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA_PSK | APPLE80211_AUTHTYPE_WPA2_PSK |
                              APPLE80211_AUTHTYPE_FT_PSK))
            wpa.i_akms |= IEEE80211_WPA_AKM_PSK;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2 |
                              APPLE80211_AUTHTYPE_FT_8021X |
                              APPLE80211_AUTHTYPE_WPA3_ENTERPRISE |
                              APPLE80211_AUTHTYPE_WPA3_FT_ENTERPRISE))
            wpa.i_akms |= IEEE80211_WPA_AKM_8021X;
        if (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_PSK)
            wpa.i_akms |= IEEE80211_WPA_AKM_SHA256_PSK;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_SHA256_8021X |
                              APPLE80211_AUTHTYPE_WPA3_ENTERPRISE |
                              APPLE80211_AUTHTYPE_WPA3_FT_ENTERPRISE))
            wpa.i_akms |= IEEE80211_WPA_AKM_SHA256_8021X;
        if (sae) {
            wpa.i_akms = IEEE80211_WPA_AKM_SAE | IEEE80211_WPA_AKM_FT_SAE;
            if (hasRSN && !(rsn.rsn_akms & IEEE80211_AKM_SAE))
                wpa.i_akms = IEEE80211_WPA_AKM_FT_SAE;
            else if (hasRSN && !(rsn.rsn_akms & IEEE80211_AKM_FT_SAE))
                wpa.i_akms = IEEE80211_WPA_AKM_SAE;
        }
        wpa.i_ciphers = IEEE80211_AES_CIPHERS;
        if (!sae)
            wpa.i_ciphers |= IEEE80211_WPA_CIPHER_TKIP;
        if (hasRSN) {
            wpa.i_ciphers &= rsn.rsn_ciphers;
            wpa.i_groupcipher = rsn.rsn_groupcipher;
            if (!wpa.i_ciphers) {
                explicit_bzero(&join, sizeof(join));
                return kIOReturnUnsupported;
            }
        }
        int error = ieee80211_ioctl_setwpaparms(ic, &wpa);
        if (error && error != ENETRESET) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
        if (personal) {
            if (sae) {
                ic->ic_sae_identifier_len = identifierLen;
                memcpy(ic->ic_sae_identifier, identifier, identifierLen);
                memcpy(ic->ic_sae_password, join.key, join.keyLength);
                ic->ic_sae_password_len = (uint8_t)join.keyLength;
            } else if (AirportWCL::isPassphrase(join)) {
                char passphrase[64] = {};
                size_t passlen = join.keyLength < sizeof(passphrase) ? join.keyLength : sizeof(passphrase) - 1;
                memcpy(passphrase, join.key, passlen);
                passphrase[passlen] = '\0';

                pbkdf2_sha1(passphrase, join.ssid, join.ssidLength, 4096,
                            ic->ic_psk, sizeof(ic->ic_psk));
                explicit_bzero(passphrase, sizeof(passphrase));
            } else {
                memcpy(ic->ic_psk, join.key, sizeof(ic->ic_psk));
            }
            if (!sae)
                ic->ic_flags |= IEEE80211_F_PSK;
        } else if (join.keyLength >= IEEE80211_PMK_LEN) {
            bool cached = true;
            if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2 |
                                  APPLE80211_AUTHTYPE_FT_8021X |
                                  APPLE80211_AUTHTYPE_WPA3_ENTERPRISE |
                                  APPLE80211_AUTHTYPE_WPA3_FT_ENTERPRISE))
                cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_8021X, join.bssid, join.key, 0) != nullptr;
            if (cached && (join.upperAuth & (APPLE80211_AUTHTYPE_SHA256_8021X |
                                             APPLE80211_AUTHTYPE_WPA3_ENTERPRISE |
                                             APPLE80211_AUTHTYPE_WPA3_FT_ENTERPRISE)))
                cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_SHA256_8021X, join.bssid, join.key, 0) != nullptr;
            if (!cached) {
                clearWCLPMKSA();
                explicit_bzero(&join, sizeof(join));
                return kIOReturnNoMemory;
            }
        }
    } else if (auth == AirportWCL::LegacyAuth::Wep) {
        ieee80211_nwkey keys = {};
        keys.i_wepon = IEEE80211_NWKEY_WEP;
        keys.i_defkid = join.keyIndex + 1;
        keys.i_key[join.keyIndex].i_keylen = join.keyLength;
        keys.i_key[join.keyIndex].i_keydat = join.key;
        int error = ieee80211_ioctl_setnwkeys(ic, &keys);
        if (error && error != ENETRESET) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
    }
    ic->ic_des_esslen = join.ssidLength;
    memcpy(ic->ic_des_essid, join.ssid, sizeof(ic->ic_des_essid));
    memcpy(ic->ic_des_bssid, join.bssid, 6);
    memcpy(joinBSSID, join.bssid, 6);
    static const uint8_t anyBSSID[6] = {};
    if (IEEE80211_ADDR_EQ(join.bssid, anyBSSID))
        ic->ic_flags &= ~IEEE80211_F_DESBSSID;
    else
        ic->ic_flags |= IEEE80211_F_DESBSSID;
    ic->ic_wcl_candidates = join.candidates;
    ic->ic_wcl_join_requested = true;
    ic->ic_wcl_scan_requested = false;
    {
        uint8_t hsFlag = AirportWCL::instantHotspotFlag(join.assocFlags);
        ic->ic_wcl_hotspot_flag = hsFlag;
        ic->ic_wcl_apple_ie = uint8_t(hsFlag ? 3 : 1);
    }
    current_authtype_lower = join.lowerAuth;
    current_authtype_upper = join.upperAuth;
    explicit_bzero(&join, sizeof(join));
    wclBssValid = false;
    joinPending = true;
    wclRsnPending = false;
    assocNotified = firstBeaconNotified = portAuthorized = false;
    wclFirstBeaconPending = false;
    wclAssociatedBeacons = 0;
    wclLqmBeacons = 0;
    wclLqmReportedBeacons = 0;
    bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
    disassocIsVoluntary = false;
    joinTimer->setTimeoutMS(25000);
    if (ic->ic_state == IEEE80211_S_SCAN && ic->ic_wcl_scan_idle) {
        // The stack waits for us between scans (ieee80211_end_scan).
        ic->ic_wcl_scan_idle = false;
        ieee80211_next_scan(&ic->ic_if);
    }
    if (ic->ic_state != IEEE80211_S_SCAN && ic->ic_newstate(ic, IEEE80211_S_SCAN, -1)) {
        joinPending = false;
        joinTimer->cancelTimeout();
        ic->ic_wcl_join_requested = false;
        ic->ic_wcl_candidates = {};
        ic->ic_wcl_apple_ie = 0;
        ic->ic_wcl_hotspot_flag = 0;
        clearWCLPMKSA();
        ic->ic_wcl_enterprise = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
        ieee80211_clear_sae_credentials(ic);
        if (ic->ic_bss)
            ieee80211_sae_free(ic->ic_bss);
        return kIOReturnError;
    }
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::resumeWCLJoin()
{
    if (!joinDeferred || wclStopping)
        return;
    AirportWCL::JoinRequest join = deferredJoin;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinDeferred = joinPending = false;
    joinTimer->cancelTimeout();
    IOReturn status = startWCLJoin(join);
    explicit_bzero(&join, sizeof(join));
    if (status != kIOReturnSuccess) {
        joinPending = true;
        finishWCLJoin(1, 0, status);
    }
}

void AirportItlwmSkywalkInterface::finishWCLJoin(uint16_t status, uint16_t reason, IOReturn driverStatus)
{
    if (!joinPending)
        return;
    AirportWCL::ConnectionEvent event = {};
    event.status = status;
    event.reason = reason;
    memcpy(event.peers[0].bssid, joinBSSID, 6);
    event.peers[0].driverStatus = driverStatus;
    joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinTimer->cancelTimeout();
    XYLog("finishWCLJoin: status=%u reason=%u driver=0x%x peer=%02x:%02x:%02x:%02x:%02x:%02x size=%lu firstBeacon=%d portAuthorized=%d bssValid=%d\n",
          unsigned(status), unsigned(reason), unsigned(driverStatus),
          event.peers[0].bssid[0], event.peers[0].bssid[1], event.peers[0].bssid[2],
          event.peers[0].bssid[3], event.peers[0].bssid[4], event.peers[0].bssid[5],
          sizeof(event), firstBeaconNotified ? 1 : 0, portAuthorized ? 1 : 0,
          wclBssValid ? 1 : 0);
    // ConnectComplete may synchronously start another WCL request. Retire
    // this attempt before notifying WCL so we cannot erase its replacement.
    if (status) {
        wclRsnPending = portAuthorized = false;
        updateWCLLinkQuality(true);
        ieee80211com *ic = fHalService->get80211Controller();
        ieee80211_assoc_cancel(ic);
        ic->ic_wcl_join_requested = false;
        ic->ic_wcl_candidates = {};
        clearWCLPMKSA();
        ic->ic_wcl_enterprise = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
        ieee80211_clear_sae_credentials(ic);
        if (ic->ic_bss) ieee80211_sae_free(ic->ic_bss);
    }
    if (instance && instance->getAwdlInterface()) {
        instance->enableVirtualInterface(instance->getAwdlInterface());
    }
    postMessage(AirportWCL::ConnectComplete, &event, sizeof(event), true);
#if __IO80211_TARGET == __MAC_26_0
    // FT or a fast four-way exchange can open the port before FirstBeacon.
    // Arm only after ConnectComplete, then check both possible event orders.
    if (!status && driverStatus == kIOReturnSuccess && !wclStopping && !joinPending) {
        auto ic = fHalService ? fHalService->get80211Controller() : nullptr;
        wclRsnPending = ic && ic->ic_wcl_join_requested && (ic->ic_flags & IEEE80211_F_RSNON);
        reportWCLKeysIfReady();
    }
#endif
}

void AirportItlwmSkywalkInterface::reportWCLKeysIfReady()
{
#if __IO80211_TARGET == __MAC_26_0
    if (!wclRsnPending || wclStopping || joinPending || !wclLinkIndicated || !wclBssValid)
        return;
    auto ic = fHalService ? fHalService->get80211Controller() : nullptr;
    auto ni = ic ? ic->ic_bss : nullptr;
    // LinkStatus alone can start EAPOL. Only the current BSS's controlled
    // port and the installed keys establish that authentication completed.
    if (!ni || !ic->ic_wcl_join_requested || ic->ic_state != IEEE80211_S_RUN ||
        !(ic->ic_flags & IEEE80211_F_RSNON) || !IEEE80211_ADDR_EQ(joinBSSID, ni->ni_bssid) ||
        ni->ni_rsnprotos != IEEE80211_PROTO_RSN || ni->ni_rsn_supp_state != RNSA_SUPP_PTKDONE ||
        !ni->ni_port_valid || !ieee80211_rsn_keys_ready(ic, ni))
        return;

    wclRsnPending = false; // postMessage may synchronously re-enter the driver.
    AirportWCL::SupplicantEvent event = {};
    event.status = 0xe0820406; // Keyed
    event.reason = 0xe0822c00; // Initial key installation
    XYLog("reportWCLKeysIfReady: post SupplicantEvent keyed (initial)\n");
    postMessage(AirportWCL::Supplicant, &event, sizeof(event), true);
#endif
}

void AirportItlwmSkywalkInterface::wclJoinTimeout(OSObject *owner, IOTimerEventSource *)
{
    auto self = OSDynamicCast(AirportItlwmSkywalkInterface, owner);
    if (self && !self->wclStopping && self->joinPending) {
        self->finishWCLJoin(1, 1004, kIOReturnTimeout);
        // A synchronous ConnectComplete handler may already be joining
        // another candidate set. Its timer and credentials belong to it.
        if (!self->joinPending && !self->wclStopping)
            self->leaveWCLNetwork("join-timeout");
    }
}

IOReturn AirportItlwmSkywalkInterface::leaveWCLNetwork(const char *reason)
{
    ieee80211com *ic = fHalService->get80211Controller();
    XYLog("leaveWCLNetwork: reason=%s state=%d joinPending=%d joinDeferred=%d portAuthorized=%d assocNotified=%d firstBeacon=%d deauthReason=0x%x\n",
          reason ? reason : "?", ic ? int(ic->ic_state) : -1,
          joinPending ? 1 : 0, joinDeferred ? 1 : 0,
          portAuthorized ? 1 : 0, assocNotified ? 1 : 0,
          firstBeaconNotified ? 1 : 0,
          ic ? unsigned(ic->ic_deauth_reason) : 0);
    /* Explicitly deauthenticate PMF/Hotspot APs before dropping to SCAN. */
    if (ic->ic_opmode == IEEE80211_M_STA && ic->ic_bss &&
        (ic->ic_state == IEEE80211_S_ASSOC || ic->ic_state == IEEE80211_S_RUN)) {
        IEEE80211_SEND_MGMT(ic, ic->ic_bss, IEEE80211_FC0_SUBTYPE_DEAUTH,
                            IEEE80211_REASON_AUTH_LEAVE);
    }
    instance->setEAPOLTransport(false);
    wclRsnPending = portAuthorized = false;
    updateWCLLinkQuality(true);
    joinPending = false;
    joinDeferred = false;
    wclFirstBeaconPending = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinTimer->cancelTimeout();
    ieee80211_assoc_cancel(ic);
    ic->ic_wcl_join_requested = false;
    ic->ic_wcl_candidates = {};
    ic->ic_wcl_apple_ie = 0;
    ic->ic_wcl_hotspot_flag = 0;
    wclAssociatedBeacons = 0;
    wclLqmBeacons = 0;
    wclLqmReportedBeacons = 0;
    wclBssValid = false;
    disassocIsVoluntary = true;
    ic->ic_deauth_reason = IEEE80211_REASON_AUTH_LEAVE;
    if (ic->ic_state > IEEE80211_S_SCAN)
        ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
    ieee80211_disable_rsn(ic);
    ieee80211_disable_wep(ic);
    if (ic->ic_bss)
        ieee80211_sae_free(ic->ic_bss);
    clearWCLPMKSA();
    ic->ic_wcl_enterprise = false;
    ic->ic_flags &= ~(IEEE80211_F_PSK | IEEE80211_F_DESBSSID);
    ic->ic_des_esslen = 0;
    bzero(ic->ic_des_essid, sizeof(ic->ic_des_essid));
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::abortWCLJoin()
{
    XYLog("abortWCLJoin: -> leave + post JoinAbortComplete\n");
    leaveWCLNetwork("join-abort");
    postMessage(AirportWCL::JoinAbortComplete, nullptr, 0, true);
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::handleWCLLink(bool up)
{
    if (wclStopping)
        return;
    int icState = fHalService ? fHalService->get80211Controller()->ic_state : -1;
    XYLog("handleWCLLink: up=%d icState=%d joinPending=%d firstBeacon=%d portAuthorized(before)=%d\n",
          up ? 1 : 0, icState, joinPending ? 1 : 0, firstBeaconNotified ? 1 : 0,
          portAuthorized ? 1 : 0);
    portAuthorized = up;
    if (!up && wclLinkIndicated) {
        wclRsnPending = false;
        AirportWCL::LinkStatusEvent event = {};
        memcpy(event.bssid, joinBSSID, sizeof(event.bssid));
        event.reason = 255;
        wclLinkIndicated = false;
        wclBssValid = false;
        XYLog("handleWCLLink: DOWN -> post LinkStatus reason=255 bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
              event.bssid[0], event.bssid[1], event.bssid[2],
              event.bssid[3], event.bssid[4], event.bssid[5]);
        postMessage(AirportWCL::LinkStatus, &event, sizeof(event), true);
    }
    if (up && joinPending && firstBeaconNotified)
        finishWCLJoin(0, 0, kIOReturnSuccess);
    updateWCLLinkQuality(true);
}

void AirportItlwmSkywalkInterface::handleWCLEvent(int code, void *data)
{
    if (wclStopping)
        return;
    // Firmware initialization runs on systq, outside the native PostOffice gate.
    // Serialize lifecycle and key notifications; never run synchronous WCL ioctls here.
    if ((code == IEEE80211_EVT_DRIVER_RESET_BEGIN || code == IEEE80211_EVT_DRIVER_READY ||
         code == IEEE80211_EVT_DRIVER_STOPPED || code == IEEE80211_EVT_SCAN_ABORTED ||
         code == IEEE80211_EVT_RSN_KEYS_READY) &&
        !instance->getWorkQueue()->inGate()) {
        _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(12),
                                reinterpret_cast<void *>(uintptr_t(code)));
        return;
    }
    ieee80211com *ic = fHalService->get80211Controller();
    /* Beacons arrive every ~100 ms; keep the ring buffer for join/link events. */
    if (code != IEEE80211_EVT_BEACON || (wclLqmBeacons % 64) == 0)
        XYLog("handleWCLEvent: code=%d state=%d joinPending=%d joinDeferred=%d assocNotified=%d "
              "firstBeacon=%d portAuthorized=%d bssValid=%d\n",
              code, ic ? int(ic->ic_state) : -1, joinPending ? 1 : 0, joinDeferred ? 1 : 0,
              assocNotified ? 1 : 0, firstBeaconNotified ? 1 : 0,
              portAuthorized ? 1 : 0, wclBssValid ? 1 : 0);
    switch (code) {
        case IEEE80211_EVT_RSN_KEYS_READY:
            reportWCLKeysIfReady();
            break;
        case IEEE80211_EVT_STATE_CHANGED:
            if (joinPending && ic->ic_state == IEEE80211_S_AUTH && ic->ic_bss &&
                ic->ic_wcl_candidates.count > 1 &&
                ic->ic_wcl_candidates.current(ic->ic_bss->ni_bssid))
                memcpy(joinBSSID, ic->ic_bss->ni_bssid, sizeof(joinBSSID));
            instance->setEAPOLTransport(!wclStopping && ic->ic_wcl_enterprise &&
                                      ic->ic_state == IEEE80211_S_RUN);
            if (ic->ic_state == IEEE80211_S_RUN && ic->ic_bss) {
                ic->ic_11d_bss_cc[0] = ic->ic_bss->ni_11d_cc[0];
                ic->ic_11d_bss_cc[1] = ic->ic_bss->ni_11d_cc[1];
            } else if (ic->ic_state != IEEE80211_S_RUN) {
                ic->ic_11d_bss_cc[0] = ic->ic_11d_bss_cc[1] = 0;
            }
            if (instance->countryCodeAnnounceNeeded())
                deferWCLCountryUpdate();
            break;
        case IEEE80211_EVT_COUNTRY_CODE_UPDATE:
            deferWCLCountryUpdate();
            break;
        case IEEE80211_EVT_DRIVER_RESET_BEGIN: {
            wclRsnPending = portAuthorized = false;
            updateWCLLinkQuality(true);
            if (ic->ic_wcl_mac_reconfig) {
                break;
            }
            uint32_t reset = 0; // Native resetInterfacesBegin.
            XYLog("handleWCLEvent: DRIVER_RESET_BEGIN -> post ResetInterface(0) macReconfig=%d\n",
                  ic->ic_wcl_mac_reconfig ? 1 : 0);
            postMessage(AirportWCL::ResetInterface, &reset, sizeof(reset), true);
            break;
        }
        case IEEE80211_EVT_DRIVER_READY:
        case IEEE80211_EVT_DRIVER_STOPPED: {
            bool ready = code == IEEE80211_EVT_DRIVER_READY;
            if (!ready) {
                instance->setEAPOLTransport(false);
                finishWCLScan(ic->ic_wcl_mac_reconfig ? kIOReturnAborted : kIOReturnOffline);
                finishWCLJoin(1, 0, kIOReturnOffline);
                wclRsnPending = portAuthorized = false;
                updateWCLLinkQuality(true);
                ic->ic_wcl_join_requested = false;
                ic->ic_wcl_candidates = {};
                clearWCLPMKSA();
                ic->ic_wcl_enterprise = false;
                explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
                ieee80211_clear_sae_credentials(ic);
                if (ic->ic_bss) ieee80211_sae_free(ic->ic_bss);
            }
            // An address application is requested by WCL itself, not a new
            // adapter reset. Replaying firmware-load events here rotates the
            // scan MAC again and recursively restarts the card.
            if (AirportWCL::consumeMacReconfiguration(ic->ic_wcl_mac_reconfig, ready)) {
                if (ready)
                    resumeWCLJoin();
                break;
            }
            if (ready) {
                uint32_t reset = 1; // Native resetInterfacesComplete, only after HAL success.
                XYLog("handleWCLEvent: DRIVER_READY -> post ResetInterface(1)\n");
                postMessage(AirportWCL::ResetInterface, &reset, sizeof(reset), true);
            }
            AirportWCL::DriverAvailability event = {};
            event.version = 3;
            event.available = ready;
            event.reason = ready ? 0xe0821803 : 0xe0821804;
            XYLog("handleWCLEvent: -> post DriverAvailable ready=%d reason=0x%x\n",
                  ready ? 1 : 0, event.reason);
            postMessage(AirportWCL::DriverAvailable, &event, sizeof(event), true);
            if (ready)
                resumeWCLJoin();
            break;
        }
        case IEEE80211_EVT_BEACON: {
            auto beacon = static_cast<ieee80211_beacon_event *>(data);
            if (!beacon)
                break;
            // Retain the actual associated beacon, including its advancing TSF.
            // WCL polls BEACON_INFO to distinguish fresh reception from a stale BSS.
            if (assocNotified && (joinPending || portAuthorized) &&
                IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID) &&
                beacon->frame && beacon->frame_length >= 36 &&
                beacon->frame_length <= 0x800 &&
                (beacon->frame[0] & 0xfc) == IEEE80211_FC0_SUBTYPE_BEACON) {
                uint32_t length = uint32_t(beacon->frame_length);
                bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
                memcpy(wclBeaconInfo, &length, sizeof(length));
                memcpy(wclBeaconInfo + 4, beacon->frame, length);
                ++wclAssociatedBeacons;
                ++wclLqmBeacons;
                // WCL has no legacy LQMData instance at createLQMData().
                // Send the snapshot consumed by WCL instead of legacy 227/229.
                if (portAuthorized && (wclLqmBeacons % 8 == 0)) {
#if __IO80211_TARGET == __MAC_15_2
                    apple80211_rssi_data rssi = {};
                    if (getRSSI(&rssi) == kIOReturnSuccess) {
                        AirportWCL::SequoiaLqmUpdate update = {};
                        update.rssiValid = 1;
                        update.rssi = rssi.aggregate_rssi;
                        /* WCLConfigManager::handleLqmUpdate parses this 0x150
                           snapshot: rssi@0x04, snrValid@0x0b/snr@0x0c,
                           noiseValid@0x0e/noise@0x10. */
                        int16_t noiseDbm = -fHalService->getDriverInfo()->getBSSNoise();
                        if (noiseDbm >= 0)
                            noiseDbm = -95;
                        update.snrValid = 1;
                        update.snr = int16_t(rssi.aggregate_rssi - noiseDbm);
                        update.noiseValid = 1;
                        update.noise = noiseDbm;
                        update.core0Rssi = int8_t(rssi.aggregate_rssi);
                        update.core1Rssi = int8_t(rssi.aggregate_rssi);
                        if ((wclLqmBeacons % 64) == 0)
                            XYLog("handleWCLEvent: BEACON -> post LqmUpdate rssi=%d snr=%d noise=%d beacons=%u\n",
                                  int(update.rssi), int(update.snr), int(update.noise),
                                  (unsigned)wclLqmBeacons);
                        postMessage(AirportWCL::LqmUpdate,
                            &update, sizeof(update), true);
                    }
#else
                    int32_t rssiDbm = -70;
                    apple80211_rssi_data rssi = {};
                    if (getRSSI(&rssi) == kIOReturnSuccess)
                        rssiDbm = rssi.aggregate_rssi;
                    int16_t noiseDbm = -fHalService->getDriverInfo()->getBSSNoise();
                    if (noiseDbm >= 0)
                        noiseDbm = -95;
                    AirportWCL::LqmBeaconUpdate update;
                    if (AirportWCL::makeBeaconUpdate(
                            wclLqmBeacons - wclLqmReportedBeacons, rssiDbm, noiseDbm, update)) {
                        if ((wclLqmBeacons % 64) == 0)
                            XYLog("handleWCLEvent: BEACON -> post LqmUpdate rssi=%d noise=%d beacons=%u\n",
                                  rssiDbm, noiseDbm, (unsigned)wclLqmBeacons);
                        postMessage(AirportWCL::LqmUpdate,
                            &update, sizeof(update), true);
                        wclLqmReportedBeacons = wclLqmBeacons;
                    }
#endif
                    updateWCLLinkQuality();
                }
            }
            if (scanPending || joinPending || ic->ic_state == IEEE80211_S_SCAN ||
                (portAuthorized && IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID)))
                publishWCLBeacon(beacon->node, beacon->ies, beacon->length);
            if (joinPending && assocNotified && !firstBeaconNotified &&
                IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID)) {
                AirportWCL::FirstBeaconEvent event = {};
                memcpy(event.peer.bssid, joinBSSID, 6);
                if (!wclBssValid)
                    break;
                firstBeaconNotified = true;
                AirportWCL::LinkStatusEvent link = {};
                memcpy(link.bssid, joinBSSID, sizeof(link.bssid));
                link.up = 1;
                link.reason = 255;
                wclLinkIndicated = true;
                /*
                 * Send LinkStatus/FirstBeacon as soon as the first beacon of
                 * the joined BSS arrives. WCL's supplicant (eapolclient) only
                 * starts the EAP/4-way exchange after the framework observes
                 * link-up; holding FirstBeacon until portAuthorized deadlocks
                 * enterprise joins (4-way never starts, join times out).
                 * The ~10 s DPS teardown is addressed separately in
                 * setWCL_REASSOC()/getWCL_LOW_LATENCY_INFO_STATS().
                 */
                XYLog("firstBeacon: sending link up bssValid=%d assocBeacons=%u portAuthorized=%d\n",
                      wclBssValid ? 1 : 0, wclAssociatedBeacons, portAuthorized ? 1 : 0);
                postMessage(AirportWCL::LinkStatus, &link, sizeof(link), true);
                postMessage(AirportWCL::FirstBeacon, &event, sizeof(event), true);
                finishWCLJoin(0, 0, kIOReturnSuccess);
            }
            break;
        }
        case IEEE80211_EVT_SCAN_DONE:
            if (scanPending) {
                if (scanSkipCompletion)
                    scanSkipCompletion = false;
                else {
                    scanCompleted = true;
                    ic->ic_wcl_scan_requested = false;
                    scanSource->setTimeoutMS(0);
                }
            }
            break;
        case IEEE80211_EVT_SCAN_ABORTED:
            finishWCLScan(kIOReturnAborted);
            break;
        case IEEE80211_EVT_STA_ASSOC_DONE: {
            const auto *result = static_cast<const ieee80211_wcl_assoc_result *>(data);
            if (!result || !joinPending || joinDeferred || assocNotified || !ic->ic_wcl_join_requested)
                break;
            if ((ic->ic_flags & IEEE80211_F_DESBSSID) &&
                !IEEE80211_ADDR_EQ(result->bssid, ic->ic_des_bssid))
                break;
            // A terminal rejection may already have retired the station.
            // A successful association must still own the live RUN peer.
            if (!result->status && (ic->ic_state != IEEE80211_S_RUN || !ic->ic_bss ||
                !IEEE80211_ADDR_EQ(result->bssid, ic->ic_bss->ni_bssid) ||
                (ic->ic_wcl_candidates.count > 1 && !ic->ic_wcl_candidates.current(result->bssid))))
                break;

            using Auth = ieee80211_wcl_assoc_result::Auth;
            AirportWCL::AssociationEvent event = {};
            event.status = result->status;
            event.hasAuthStatus = result->auth != Auth::Unreported;
            memcpy(event.bssid, result->bssid, sizeof(event.bssid));
            const auto driverStatus = result->status ? kIOReturnError : kIOReturnSuccess;
            auto &phase = result->auth == Auth::Failed ? event.auth : event.assoc;
            phase.status = driverStatus;

            memcpy(joinBSSID, result->bssid, sizeof(joinBSSID));
            ic->ic_wcl_candidates = {};
            assocNotified = !result->status;
            if (result->status)
                ic->ic_wcl_join_requested = false;
            XYLog("handleWCLEvent: STA_ASSOC_DONE -> post AssocComplete size=%lu status=%u authValid=%u auth=0x%x assoc=0x%x\n",
                  sizeof(event), unsigned(event.status), unsigned(event.hasAuthStatus),
                  unsigned(event.auth.status), unsigned(event.assoc.status));
            postMessage(AirportWCL::AssocComplete, &event, sizeof(event), true);
            // A synchronous callback may have cancelled or replaced this join.
            if (result->status && !wclStopping && joinPending && !joinDeferred && !ic->ic_wcl_join_requested)
                finishWCLJoin(result->status, event.extendedCode, driverStatus);
            break;
        }
        case IEEE80211_EVT_STA_DEAUTH: {
            wclRsnPending = portAuthorized = false;
            updateWCLLinkQuality(true);
            AirportWCL::DeauthEvent event = {};
            event.reason = ic->ic_deauth_reason;
            if (ic->ic_bss)
                memcpy(event.bssid, ic->ic_bss->ni_bssid, 6);
            XYLog("handleWCLEvent: STA_DEAUTH -> post Deauth reason=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  unsigned(event.reason), event.bssid[0], event.bssid[1], event.bssid[2],
                  event.bssid[3], event.bssid[4], event.bssid[5]);
            postMessage(AirportWCL::Deauth, &event, sizeof(event), true);
            finishWCLJoin(1, event.reason, kIOReturnOffline);
            break;
        }
        default: break;
    }
}

IOReturn AirportItlwmSkywalkInterface::getWCL_VALID_CHANNEL_COUNT(unsigned long *count)
{
    if (!count)
        return kIOReturnBadArgument;
    *count = 0;
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i < IEEE80211_CHAN_MAX; ++i)
        if (isset(ic->ic_chan_active, i))
            ++*count;
    XYLog("getWCL_VALID_CHANNEL_COUNT: count=%lu\n", (unsigned long)*count);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *data)
{
    if (!data)
        return kIOReturnBadArgument;
#if __IO80211_TARGET == __MAC_15_2
    const auto bytes = reinterpret_cast<const uint8_t *>(data);
    if (bytes[6]) {
        uint32_t debounce = AirportWCL::read32(bytes + 12);
        XYLog("setWCL_LINK_STATE_UPDATE: UP setAp=%d setLink=%d debounce=%u\n",
              bytes[8] ? 1 : 0, bytes[7] ? 1 : 0, debounce);
        if (bytes[8])
            setCurrentApAddress(reinterpret_cast<ether_addr *>(data));
        if (bytes[7])
            setLinkState(kIO80211NetworkLinkUp, 0, false, 0);
    } else {
        uint32_t debounce = AirportWCL::read32(bytes + 12);
        XYLog("setWCL_LINK_STATE_UPDATE: DOWN debounce=%u\n", debounce);
        setCurrentApAddress(nullptr);
        setLinkState(kIO80211NetworkLinkDown, 0, debounce != 0, debounce);
    }
    IOReturn status = kIOReturnSuccess;
#else
    XYLog("setWCL_LINK_STATE_UPDATE: forwarding to IO80211InfraInterface\n");
    IOReturn status = IO80211InfraInterface::setWCL_LINK_STATE_UPDATE(data);
#endif
    if (status == kIOReturnSuccess)
        updateWCLLinkQuality(true);
    return status;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_BSS_INFO(apple80211_beacon_msg *data)
{
    if (!data)
        return kIOReturnBadArgument;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(5), data);
}

IOReturn AirportItlwmSkywalkInterface::getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(6), data);
}

IOReturn AirportItlwmSkywalkInterface::copyWCLExtendedBss(void *data)
{
    ieee80211com *ic = fHalService->get80211Controller();
    if (!data || !ic->ic_bss || ic->ic_state != IEEE80211_S_RUN)
        return kIOReturnNotReady;
    static_assert(sizeof(apple80211_rate_set_data) == 0xbc, "Extended BSS rates size");
    static_assert(sizeof(apple80211_mcs_index_set_data) == 0x10, "Extended BSS MCS size");
    auto bytes = static_cast<uint8_t *>(data);
#if __IO80211_TARGET == __MAC_15_2
    bzero(bytes, 0x1e0);
#else
    bzero(bytes, 0x214);
#endif
    IOReturn status = getRATE_SET(reinterpret_cast<apple80211_rate_set_data *>(bytes));
    if (status)
        return status;
    status = getMCS_INDEX_SET(reinterpret_cast<apple80211_mcs_index_set_data *>(bytes + 0xbc));
    if (status)
        return status;
    apple80211_vht_mcs_index_set_data vht = {};
    vht.version = APPLE80211_VERSION;
    vht.mcs_map = 0xffff;
    if (ic->ic_bss->ni_flags & IEEE80211_NODE_VHT)
        vht.mcs_map = ic->ic_bss->ni_vht_mcsinfo.tx_mcs_map;
    memcpy(bytes + 0xcc, &vht, sizeof(vht));
    // Native updateMCSSet uses version + a 16-bit HE MCS/NSS map (8 bytes).
    uint32_t heVersion = APPLE80211_VERSION;
    uint16_t heMap = 0xffff;
    if (ic->ic_bss->ni_flags & IEEE80211_NODE_HE) {
        bool wide = ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_160;
        heMap = htole16(ieee80211_he_mcs_intersection(
            le16toh(wide ? ic->ic_he_mcs_nss_supp.rx_mcs_160 : ic->ic_he_mcs_nss_supp.rx_mcs_80),
            le16toh(wide ? ic->ic_bss->ni_he_mcs_nss_supp.tx_mcs_160 : ic->ic_bss->ni_he_mcs_nss_supp.tx_mcs_80)));
    }
    memcpy(bytes + 0xd4, &heVersion, sizeof(heVersion));
    memcpy(bytes + 0xd8, &heMap, sizeof(heMap));
    if (ic->ic_flags & IEEE80211_F_RSNON)
#if __IO80211_TARGET == __MAC_15_2
        ieee80211_add_rsn(bytes + 0xdd, ic, ic->ic_bss);
#else
        ieee80211_add_rsn(bytes + 0x113, ic, ic->ic_bss);
#endif
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_UPDATE_FAST_LANE(apple80211_fastlane *data)
{
    if (!data)
        return kIOReturnBadArgument;
    const auto bytes = reinterpret_cast<const uint8_t *>(data);
    XYLog("setWCL_UPDATE_FAST_LANE: b0=%u b1=%u -> %s\n", bytes[0], bytes[1],
          (bytes[0] || bytes[1]) ? "Unsupported" : "Success");
    return (bytes[0] || bytes[1]) ? kIOReturnUnsupported : kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    // No low-latency or P2P session is implemented by this adapter.
    // Instrumentation (r9): dump the caller's input bytes to learn whether the
    // framework prefills a peer address / session id we must echo back.
    {
        static unsigned calls = 0;
        ++calls;
        const uint8_t *in = reinterpret_cast<const uint8_t *>(data);
        XYLog("getWCL_LOW_LATENCY_INFO: #%u in=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x data=%p\n",
              calls, in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7],
              in[8], in[9], in[10], in[11], in[12], in[13], in[14], in[15],
              in[16], in[17], in[18], in[19], (void *)data);
    }
    bzero(data, 4);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_CHANNELS_INFO(apple80211ChannelInfo *data)
{
    if (!data)
        return kIOReturnBadArgument;
    auto info = reinterpret_cast<AirportWCL::ChannelInfo *>(data);
    bzero(info, sizeof(*info));
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i < IEEE80211_CHAN_MAX && info->count < 400; ++i) {
        if (!isset(ic->ic_chan_active, i))
            continue;
        const ieee80211_channel *channel = &ic->ic_channels[i];
        auto &entry = info->channels[info->count++];
        entry.channel = i;
        entry.channelSpec = uint16_t(i | (IEEE80211_IS_CHAN_5GHZ(channel) ? 0xd000 : 0x1000));
        if (channel->ic_flags & IEEE80211_CHAN_DFS)
            entry.flags |= 2;
        if (channel->ic_flags & IEEE80211_CHAN_PASSIVE)
            entry.flags |= 4;
    }
    apple80211_country_code_data country = {};
    if (instance->getCOUNTRY_CODE(static_cast<OSObject *>(this), &country) == kIOReturnSuccess)
        memcpy(info->country, country.cc, 3);
    XYLog("getWCL_CHANNELS_INFO: count=%u country=%c%c%c -> %s\n", info->count,
          info->country[0], info->country[1], info->country[2],
          info->count ? "Success" : "NotReady");
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn AirportItlwmSkywalkInterface::getCHANNELS_INFO(apple80211_channels_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(13), data);
}

IOReturn AirportItlwmSkywalkInterface::copyWCLChannels(void *data)
{
    auto info = static_cast<AirportWCL::NativeChannelInfo *>(data);
    bzero(info, sizeof(*info));
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i <= IEEE80211_CHAN_MAX; ++i) {
        const ieee80211_channel *channel = &ic->ic_channels[i];
        if (!isset(ic->ic_chan_active, i) || !channel->ic_freq)
            continue;
        AirportWCL::appendChannel(*info, i, IEEE80211_IS_CHAN_5GHZ(channel),
            channel->ic_flags & IEEE80211_CHAN_DFS,
            channel->ic_flags & IEEE80211_CHAN_PASSIVE,
            IEEE80211_IS_CHAN_HT40(channel) || IEEE80211_IS_CHAN_VHT40(channel),
            IEEE80211_IS_CHAN_VHT80(channel));
    }
    apple80211_country_code_data country = {};
    if (instance->getCOUNTRY_CODE(static_cast<OSObject *>(this), &country) == kIOReturnSuccess)
        memcpy(info->country, country.cc, sizeof(country.cc));
    XYLog("copyWCLChannels: count=%u country=%c%c%c -> %s\n", info->count,
          info->country[0], info->country[1], info->country[2],
          info->count ? "Success" : "NotReady");
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *data)
{
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(14), data);
}

IOReturn AirportItlwmSkywalkInterface::copyWCLTrafficCounters(void *data)
{
    ieee80211com *ic = fHalService->get80211Controller();
    uint64_t timestamp;
    absolutetime_to_nanoseconds(mach_absolute_time(), &timestamp);
    const auto counters = AirportWCL::makeTrafficCounters(
        ic->ic_wcl_tx_packets, ic->ic_wcl_rx_packets, timestamp);
    // Instrumentation (r7 §6 P3): what the framework sees as "successfulTx".
    XYLog("copyWCLTrafficCounters: tx=%u,%u,%u,%u rx=%u,%u,%u,%u ts=%llu\n",
          ic->ic_wcl_tx_packets[0], ic->ic_wcl_tx_packets[1],
          ic->ic_wcl_tx_packets[2], ic->ic_wcl_tx_packets[3],
          ic->ic_wcl_rx_packets[0], ic->ic_wcl_rx_packets[1],
          ic->ic_wcl_rx_packets[2], ic->ic_wcl_rx_packets[3],
          (unsigned long long)timestamp);
    memcpy(data, &counters, sizeof(counters));
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_SET_SCAN_HOME_AWAY_TIME(scanHomeAndAwayTime *data)
{
    if (!data)
        return kIOReturnBadArgument;
    const auto bytes = reinterpret_cast<const uint8_t *>(data);
    XYLog("setWCL_SET_SCAN_HOME_AWAY_TIME: b0=%u b4=%u b8=%u\n",
          bytes[0], AirportWCL::read32(bytes), AirportWCL::read32(bytes + 8));
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(15), data);
}
#endif

#ifdef AIRPORT_WCL
IOReturn AirportItlwmSkywalkInterface::getBEACON_INFO(apple80211_beacon_info_t *data)
{
    if (!_fCommandGate || !data)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(7), data);
}
#endif
