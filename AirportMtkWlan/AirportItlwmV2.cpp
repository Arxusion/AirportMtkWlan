//
//  AirportItlwmV2.cpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#include <HAL/MtkPerf.hpp>
#include "AirportItlwmV2.hpp"
#include <sys/_netstat.h>
#include <crypto/sha1.h>
#include <net80211/ieee80211_priv.h>
#include <net80211/ieee80211_var.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSDictionary.h>

#include "AirportItlwmSkywalkInterface.hpp"
#include "CountryLocale.hpp"
#include "IOPCIEDeviceWrapper.hpp"
#include <HAL/MtkNvramHelper.hpp>
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
#include <HAL/MtkAwdlDiagnostics.hpp>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <kern/task.h>
#include "MtkAwdlInterface.hpp"
#endif

#define super IO80211Controller
OSDefineMetaClassAndStructors(AirportItlwm, IO80211Controller);
OSDefineMetaClassAndStructors(CTimeout, OSObject)

IO80211WorkQueue *_fWorkloop;
IOCommandGate *_fCommandGate;

#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
unsigned int mtk_awdl_diagnostics_armed;

static bool readAwdlTuneBool(OSObject *obj, bool &out)
{
    if (auto *b = OSDynamicCast(OSBoolean, obj)) {
        out = b->getValue();
        return true;
    }
    if (auto *n = OSDynamicCast(OSNumber, obj)) {
        const uint64_t v = n->unsigned64BitValue();
        if (v > 1)
            return false;
        out = v != 0;
        return true;
    }
    return false;
}

static inline void formatU32Words(char *buf, size_t cap, const uint32_t *words, unsigned count)
{
    size_t pos = 0;
    buf[0] = '\0';
    for (unsigned i = 0; i < count && pos + 10 < cap; ++i) {
        const int n = snprintf(buf + pos, cap - pos, i ? " %08x" : "%08x", words[i]);
        if (n <= 0)
            break;
        pos += size_t(n);
    }
}

static bool parseAwdlTuneDict(OSDictionary *tuneDict, MtkAwdl::PeerTuneRequest &req)
{
    if (!tuneDict || tuneDict->getCount() == 0 || tuneDict->getCount() > 20)
        return false;
    OSCollectionIterator *iter = OSCollectionIterator::withCollection(tuneDict);
    if (!iter)
        return false;
    bool ok = true;
    bool setResetStats = false;
    bool hasDw = false, hasMask = false, hasVal = false;
    while (auto *keyObj = iter->getNextObject()) {
        auto *keySym = OSDynamicCast(OSSymbol, keyObj);
        const char *key = keySym ? keySym->getCStringNoCopy() : nullptr;
        OSObject *val = keySym ? tuneDict->getObject(keySym) : nullptr;
        if (!key || !val) {
            ok = false;
            break;
        }
        if (strcmp(key, "fixed_ba") == 0) {
            ok = readAwdlTuneBool(val, req.fixedBa);
            req.setFixedBa = true;
        } else if (strcmp(key, "offchan") == 0) {
            ok = readAwdlTuneBool(val, req.offchan);
            req.setOffchan = true;
        } else if (strcmp(key, "offchan_rx_open") == 0) {
            ok = readAwdlTuneBool(val, req.offchanRxOpen);
            req.setOffchanRxOpen = true;
        } else if (strcmp(key, "offchan_normal_switch") == 0) {
            ok = readAwdlTuneBool(val, req.offchanNormalSwitch);
            req.setOffchanNormalSwitch = true;
        } else if (strcmp(key, "offchan_rx_ba") == 0) {
            ok = readAwdlTuneBool(val, req.offchanRxBa);
            req.setOffchanRxBa = true;
        } else if (strcmp(key, "tx_ba") == 0) {
            ok = readAwdlTuneBool(val, req.txBa);
            req.setTxBa = true;
        } else if (strcmp(key, "offchan_2g") == 0) {
            ok = readAwdlTuneBool(val, req.offchan2g);
            req.setOffchan2g = true;
        } else if (strcmp(key, "offchan_dwell_ms") == 0 || strcmp(key, "offchan_home_ms") == 0) {
            const bool dwell = strcmp(key, "offchan_dwell_ms") == 0;
            auto *n = OSDynamicCast(OSNumber, val);
            const auto ms = n ? n->unsigned64BitValue() : 0;
            ok = dwell ? ms >= 20 && ms <= 400 : ms >= 80 && ms <= 2000;
            if (ok) (dwell ? req.dwellMs : req.homeMs) = uint16_t(ms);
        } else if (strcmp(key, "he") == 0) {
            ok = readAwdlTuneBool(val, req.he);
            req.setHe = true;
        } else if (strcmp(key, "bw") == 0) {
            auto *n = OSDynamicCast(OSNumber, val);
            const uint64_t v = n ? n->unsigned64BitValue() : 0;
            if (!n || (v != 20 && v != 40 && v != 80)) {
                ok = false;
                break;
            }
            req.maxBw = uint8_t(v);
            req.setMaxBw = true;
        } else if (strcmp(key, "cap_mask") == 0) {
            auto *n = OSDynamicCast(OSNumber, val);
            if (!n || n->unsigned64BitValue() > 0x3f) {
                ok = false;
                break;
            }
            req.capMask = uint8_t(n->unsigned64BitValue());
            req.setCapMask = true;
        } else if (strcmp(key, "sco") == 0) {
            ok = readAwdlTuneBool(val, req.matchingSco);
            req.setMatchingSco = true;
        } else if (strcmp(key, "two_stage") == 0) {
            ok = readAwdlTuneBool(val, req.twoStage);
            req.setTwoStage = true;
        } else if (strcmp(key, "bss_conn") == 0) {
            ok = readAwdlTuneBool(val, req.bssConnected);
            req.setBssConnected = true;
        } else if (strcmp(key, "ap_role") == 0) {
            ok = readAwdlTuneBool(val, req.apRole);
            req.setApRole = true;
        } else if (strcmp(key, "ra_fixed") == 0) {
            auto *n = OSDynamicCast(OSNumber, val);
            if (!n || n->unsigned64BitValue() > 4) {
                ok = false;
                break;
            }
            req.raFixed = uint8_t(n->unsigned64BitValue());
            req.setRaFixed = true;
        } else if (strcmp(key, "amsdu") == 0) {
            ok = readAwdlTuneBool(val, req.txAmsdu);
            req.setTxAmsdu = true;
        } else if (strcmp(key, "dump_wtbl") == 0) {
            ok = readAwdlTuneBool(val, req.dumpWtbl);
        } else if (strcmp(key, "wtbl_dw") == 0) {
            auto *n = OSDynamicCast(OSNumber, val);
            if (!n || n->unsigned64BitValue() >= 32) {
                ok = false;
                break;
            }
            req.wtblDw = uint8_t(n->unsigned64BitValue());
            hasDw = true;
        } else if (strcmp(key, "wtbl_mask") == 0) {
            auto *n = OSDynamicCast(OSNumber, val);
            if (!n || n->unsigned64BitValue() == 0 || n->unsigned64BitValue() > 0xffffffffULL) {
                ok = false;
                break;
            }
            req.wtblMask = uint32_t(n->unsigned64BitValue());
            hasMask = true;
        } else if (strcmp(key, "wtbl_val") == 0) {
            auto *n = OSDynamicCast(OSNumber, val);
            if (!n || n->unsigned64BitValue() > 0xffffffffULL) {
                ok = false;
                break;
            }
            req.wtblVal = uint32_t(n->unsigned64BitValue());
            hasVal = true;
        } else if (strcmp(key, "reset_stats") == 0) {
            ok = readAwdlTuneBool(val, req.resetStats);
            setResetStats = true;
        } else {
            ok = false;
        }
        if (!ok)
            break;
    }
    iter->release();
    if (!ok)
        return false;
    if (hasDw || hasMask || hasVal) {
        if (!(hasDw && hasMask && hasVal))
            return false;
        req.setWtblPatch = true;
    }
    const bool hasConfigChange = req.setTxAmsdu || req.setFixedBa || req.setMaxBw || req.setCapMask ||
        req.setMatchingSco || req.setTwoStage || req.setBssConnected ||
        req.setApRole || req.setRaFixed || req.setOffchanRxBa || req.setTxBa;
    if (req.setWtblPatch && (hasConfigChange || req.setHe || req.tunesVisits()))
        return false;
    if (!hasConfigChange && (req.dumpWtbl || req.setWtblPatch) && !setResetStats)
        req.resetStats = false;
    return true;
}
#endif

IOReturn AirportItlwm::setProperties(OSObject *properties)
{
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    auto *dict = OSDynamicCast(OSDictionary, properties);
    auto *tuneObj = dict ? dict->getObject("MtkAwdlTune") : nullptr;
    const bool data = dict && dict->getObject("MtkArmAwdlIPv6");
    auto *hostname = dict ? dict->getObject("MtkArmAwdlHostname") : nullptr;
    if (!dict || (!tuneObj && !data && !hostname && !dict->getObject("MtkArmAwdlDiagnostics")))
        return super::setProperties(properties);
    if (dict->getCount() != 1)
        return kIOReturnBadArgument;
    if (tuneObj) {
        auto *tuneDict = OSDynamicCast(OSDictionary, tuneObj);
        MtkAwdl::PeerTuneRequest tuneReq;
        if (!parseAwdlTuneDict(tuneDict, tuneReq))
            return kIOReturnBadArgument;
        if (IOUserClient::clientHasPrivilege(current_task(),
            kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
            return kIOReturnNotPrivileged;
        if (!_fCommandGate || !awdlRegistrationLock)
            return kIOReturnNotReady;
        if (!mtkAwdlTahoeAbiMatches()) {
            setProperty("MtkAwdlStage", "unsupported-build-or-abi");
            return kIOReturnUnsupported;
        }
        return _fCommandGate->runAction([](OSObject *owner, void *reqPtr, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<AirportItlwm *>(owner);
            if (!self->fHalService)
                return kIOReturnNotReady;
            const auto &req = *static_cast<const MtkAwdl::PeerTuneRequest *>(reqPtr);
            const IOReturn result = self->fHalService->tuneAwdlPeer(req);
            if (result != kIOReturnSuccess)
                return result;
            MtkAwdl::AnnouncementCompletions counts;
            if (self->fHalService->readAwdlAnnouncementCompletions(counts)) {
                char summary[448];
                snprintf(summary, sizeof(summary),
                    "gen=%u fixed_ba=%u max_bw=%u bw=%u cap_mask=0x%02x sco=%u two_stage=%u bss_conn=%u ap_role=%u ra_fixed=%u he=%u amsdu=%u offchan=%u offchan_2g=%u offchan_dwell_ms=%u offchan_home_ms=%u offchan_rx_open=%u offchan_normal_sw=%u offchan_rx_ba=%u tx_ba=%u",
                    counts.peerTuneGen, unsigned(counts.peerFixedBa), unsigned(counts.peerMaxBw),
                    unsigned(counts.peerBw), unsigned(counts.peerCapMask),
                    unsigned(counts.peerMatchingSco), unsigned(counts.peerTwoStage),
                    unsigned(counts.peerBssConnected), unsigned(counts.peerApRole),
                    unsigned(counts.peerRaFixed), unsigned(counts.heEnabled), unsigned(counts.peerTxAmsdu),
                    unsigned(counts.offchan), unsigned(counts.offchan2g), counts.dwellMs, counts.homeMs,
                    unsigned(counts.offchanRxOpen), unsigned(counts.offchanNormalSwitch),
                    unsigned(counts.offchanRxBa),
                    unsigned(counts.peerBaState != MtkAwdl::PeerBaState::Disabled));
                self->setProperty("MtkAwdlTuneApplied", summary);
            }
            if (req.tunesVisits())
                self->awdlChannelChanged();
            MtkAwdl::WtblDiag diag;
            if (self->fHalService->readAwdlWtblDiag(diag)) {
                char row[160];
                self->setProperty("MtkAwdlDiagWtblGen", diag.diagGen, 32);
                self->setProperty("MtkAwdlDiagInfraWcid", diag.infraWcid, 16);
                self->setProperty("MtkAwdlDiagPeerWcid", diag.peerWcid, 16);
                if (diag.infraValid) {
                    formatU32Words(row, sizeof(row), diag.infraWtbl, 16);
                    self->setProperty("MtkAwdlDiagInfraWtbl0", row);
                    formatU32Words(row, sizeof(row), diag.infraWtbl + 16, 16);
                    self->setProperty("MtkAwdlDiagInfraWtbl1", row);
                } else {
                    self->setProperty("MtkAwdlDiagInfraWtbl0", "");
                    self->setProperty("MtkAwdlDiagInfraWtbl1", "");
                }
                if (diag.peerValid) {
                    formatU32Words(row, sizeof(row), diag.peerWtbl, 16);
                    self->setProperty("MtkAwdlDiagPeerWtbl0", row);
                    formatU32Words(row, sizeof(row), diag.peerWtbl + 16, 16);
                    self->setProperty("MtkAwdlDiagPeerWtbl1", row);
                } else {
                    self->setProperty("MtkAwdlDiagPeerWtbl0", "");
                    self->setProperty("MtkAwdlDiagPeerWtbl1", "");
                }
                if (diag.preRaValid) {
                    formatU32Words(row, sizeof(row), diag.peerPreRaWtbl, 16);
                    self->setProperty("MtkAwdlDiagPeerPreRaWtbl0", row);
                } else {
                    self->setProperty("MtkAwdlDiagPeerPreRaWtbl0", "");
                }
                if (diag.infraTxdValid) {
                    formatU32Words(row, sizeof(row), diag.infraTxd, 8);
                    self->setProperty("MtkAwdlDiagInfraTxd", row);
                } else {
                    self->setProperty("MtkAwdlDiagInfraTxd", "");
                }
                if (diag.peerTxdValid) {
                    formatU32Words(row, sizeof(row), diag.peerTxd, 8);
                    self->setProperty("MtkAwdlDiagPeerTxd", row);
                } else {
                    self->setProperty("MtkAwdlDiagPeerTxd", "");
                }
                if (diag.patchValid) {
                    snprintf(row, sizeof(row), "dw=%u old=0x%08x new=0x%08x",
                        unsigned(diag.patchDw), diag.patchOld, diag.patchNew);
                    self->setProperty("MtkAwdlDiagLastPatch", row);
                }
                self->setProperty("MtkAwdlDiagHeCounters", diag.heCounters);
                self->setProperty("MtkAwdlDiagHePsf", diag.hePsf);
                self->setProperty("MtkAwdlDiagHeMif", diag.heMif);
                self->setProperty("MtkAwdlDiagHeTlv17", diag.heTlv17);
                self->setProperty("MtkAwdlDiagHeExt35", diag.heExt35);
                self->setProperty("MtkAwdlDiagPeerTlv7", diag.peerTlv7);
                self->setProperty("MtkAwdlDiagPeerTlv12", diag.peerTlv12);
                self->setProperty("MtkAwdlDiagPeerTlv18", diag.peerTlv18);
                self->setProperty("MtkAwdlDiagPeerRxRate", diag.peerRxRate);
            }
            if (IOLockTryLock(self->awdlRegistrationLock)) {
                if (!self->awdlStopping && self->fAwdlIf)
                    static_cast<MtkAWDLInterface *>(self->fAwdlIf)->publishCompletions(self);
                IOLockUnlock(self->awdlRegistrationLock);
            }
            return kIOReturnSuccess;
        }, &tuneReq);
    }
    MtkAwdl::PeerIdentity peer;
    if (data) {
        if (dict->getObject("MtkArmAwdlIPv6") != kOSBooleanTrue)
            return kIOReturnBadArgument;
    } else if (hostname) {
        const auto *name = OSDynamicCast(OSString, hostname);
        if (!name || !name->getLength() || name->getLength() >= sizeof(peer.hostname))
            return kIOReturnBadArgument;
        const auto *label = name->getCStringNoCopy();
        for (size_t i = 0; i < name->getLength(); ++i) {
            const unsigned c = MtkAwdl::lowerASCII(static_cast<uint8_t>(label[i]));
            if ((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '-')
                return kIOReturnBadArgument;
            peer.hostname[i] = char(c);
        }
    } else {
        const auto *requested = OSDynamicCast(OSData, dict->getObject("MtkArmAwdlDiagnostics"));
        if (!requested || requested->getLength() != sizeof(peer.address))
            return kIOReturnBadArgument;
        memcpy(peer.address, requested->getBytesNoCopy(), sizeof(peer.address));
        constexpr uint8_t zero[6] = {};
        if ((peer.address[0] & 1) || !memcmp(peer.address, zero, sizeof(peer.address)))
            return kIOReturnBadArgument;
    }
    if (IOUserClient::clientHasPrivilege(current_task(),
        kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    if (!_fCommandGate || !awdlRegistrationLock)
        return kIOReturnNotReady;
    if (!mtkAwdlTahoeAbiMatches()) {
        setProperty("MtkAwdlStage", "unsupported-build-or-abi");
        return kIOReturnUnsupported;
    }

    return _fCommandGate->runAction([](OSObject *owner, void *requestedPeer, void *, void *, void *) -> IOReturn {
        auto *self = static_cast<AirportItlwm *>(owner);
        auto *ic = self->fHalService ? self->fHalService->get80211Controller() : nullptr;
        if (!self->fNetIf || !ic || ic->ic_state != IEEE80211_S_RUN ||
            ic->ic_ac.ac_if.if_link_state != LINK_STATE_UP) {
            IOLog("MTK AWDL: arm rejected, infrastructure Wi-Fi is not up\n");
            return kIOReturnNotReady;
        }
        if (!IOLockTryLock(self->awdlRegistrationLock))
            return kIOReturnBusy;
        const bool stopping = self->awdlStopping;
        if (!requestedPeer) {
            const auto result = !stopping && self->fAwdlIf
                ? static_cast<MtkAWDLInterface *>(self->fAwdlIf)->enableIPv6(self) : kIOReturnNotReady;
            IOLockUnlock(self->awdlRegistrationLock);
            return result;
        }
        if (!stopping) {
            const auto &peer = *static_cast<const MtkAwdl::PeerIdentity *>(requestedPeer);
            if (mtk_awdl_diagnostics_enabled() &&
                (memcmp(self->awdlTestPeer.address, peer.address, sizeof(peer.address)) ||
                 strcmp(self->awdlTestPeer.hostname, peer.hostname))) {
                IOLockUnlock(self->awdlRegistrationLock);
                return kIOReturnBusy;
            }
            self->awdlTestPeer = peer;
            if (!__atomic_exchange_n(&mtk_awdl_diagnostics_armed, 1, __ATOMIC_ACQ_REL)) {
                self->setProperty("MtkAwdlProbeArmed", true);
                IOLog("MTK AWDL: capability probe armed for the selected peer\n");
            }
        }
        IOLockUnlock(self->awdlRegistrationLock);
        return stopping ? kIOReturnNotReady : kIOReturnSuccess;
    }, data ? nullptr : &peer);
#else
    return super::setProperties(properties);
#endif
}

void AirportItlwm::checkInterfaceRole(const char *when, bool restore)
{
    if (!fNetIf)
        return;
    OSString *role = OSDynamicCast(OSString, fNetIf->getProperty("IO80211InterfaceRole"));
    XYLog("interface role property %s: %s\n", when, role ? role->getCStringNoCopy() : "missing");
    if (!role && restore && fNetIf->getInterfaceRole() == 1) {
        fNetIf->setProperty("IO80211InterfaceRole", "Infrastructure");
        XYLog("interface role property put back\n");
    }
}

void AirportItlwm::roleTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    static const uint32_t delays[] = {2000, 7000, 20000};
    AirportItlwm *self = OSDynamicCast(AirportItlwm, owner);
    if (!self)
        return;
    self->checkInterfaceRole("timer", true);
    if (self->roleChecks < sizeof(delays) / sizeof(delays[0]))
        sender->setTimeoutMS(delays[self->roleChecks++]);
}

void AirportItlwm::releaseAll()
{
#ifdef AIRPORT_WCL
    if (fNetIf)
        static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->stopWCL();
    OSSafeReleaseNULL(driverFaultReporter);
    OSSafeReleaseNULL(driverCoreFaultReporter);
    OSSafeReleaseNULL(driverFaultStream);
    OSSafeReleaseNULL(driverLogger);
    // Stop only successfully started pipes, while their owner workloop exists.
    if (driverSnapshotsPipeStarted) {
        driverSnapshotsPipe->CCPipe::stopPipe();
        driverSnapshotsPipeStarted = false;
    }
    if (driverDataPathPipeStarted) {
        driverDataPathPipe->CCPipe::stopPipe();
        driverDataPathPipeStarted = false;
    }
    if (driverLogPipeStarted) {
        driverLogPipe->CCPipe::stopPipe();
        driverLogPipeStarted = false;
    }
#endif
    OSSafeReleaseNULL(driverLogPipe);
    OSSafeReleaseNULL(driverDataPathPipe);
    OSSafeReleaseNULL(driverSnapshotsPipe);
#ifndef AIRPORT_WCL
    OSSafeReleaseNULL(driverFaultReporter);
#endif
    if (fHalService) {
        fHalService->release();
        fHalService = NULL;
    }
    if (_fWorkloop) {
        if (_fCommandGate) {
//            _fCommandGate->disable();
            _fWorkloop->removeEventSource(_fCommandGate);
            _fCommandGate->release();
            _fCommandGate = NULL;
        }
        if (scanSource) {
            scanSource->cancelTimeout();
            scanSource->disable();
            _fWorkloop->removeEventSource(scanSource);
            scanSource->release();
            scanSource = NULL;
        }
        if (fWatchdogWorkLoop && watchdogTimer) {
            watchdogTimer->cancelTimeout();
            fWatchdogWorkLoop->removeEventSource(watchdogTimer);
            watchdogTimer->release();
            watchdogTimer = NULL;
            fWatchdogWorkLoop->release();
            fWatchdogWorkLoop = NULL;
        }
    }
    unregistPM();
}

void AirportItlwm::
eventHandler(struct ieee80211com *ic, int msgCode, void *data)
{
    AirportItlwm *that = OSDynamicCast(AirportItlwm, ic->ic_ac.ac_if.controller);
#ifdef AIRPORT_WCL
    if (!that)
        return;
#endif
    IO80211SkywalkInterface *interface = that->fNetIf;
    if (!interface)
        return;
#ifdef AIRPORT_WCL
    static_cast<AirportItlwmSkywalkInterface *>(interface)->handleWCLEvent(msgCode, data);
#else
    switch (msgCode) {
        case IEEE80211_EVT_COUNTRY_CODE_UPDATE:
            interface->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, 0);
            break;
        case IEEE80211_EVT_STA_ASSOC_DONE:
            interface->postMessage(APPLE80211_M_ASSOC_DONE, NULL, 0, 0);
            break;
        case IEEE80211_EVT_STA_DEAUTH:
            interface->postMessage(APPLE80211_M_DEAUTH_RECEIVED, NULL, 0, 0);
            break;
        default:
            break;
    }
#endif
}

IOReturn AirportItlwm::halDebugPollGated(OSObject *owner, void *, void *, void *, void *)
{
    auto self = static_cast<AirportItlwm *>(owner);
    if (self->fHalService) {
        struct ieee80211com *ic = self->fHalService->get80211Controller();
        if (ic && ic->ic_ac.ac_if.if_watchdog)
            (*ic->ic_ac.ac_if.if_watchdog)(&ic->ic_ac.ac_if);
        self->fHalService->debugPoll();
        if (auto *hal = OSDynamicCast(MtkMwx, self->fHalService))
            hal->publishHealthDiagnostics();
        if (self->countryCodeAnnounceNeeded() && self->fNetIf) {
#ifdef AIRPORT_WCL
            static_cast<AirportItlwmSkywalkInterface *>(self->fNetIf)->handleWCLEvent(
                IEEE80211_EVT_COUNTRY_CODE_UPDATE, nullptr);
#else
            self->fNetIf->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, false);
#endif
        }
#if MTK_PERF
        if (ic) {
            mp_set(mp_gauge_state, ic->ic_state);
            mp_set(mp_gauge_running, (ic->ic_ac.ac_if.if_flags & IFF_RUNNING) != 0);
            mtk_perf_publish(self->pciNub);
        }
#endif

    }
    return kIOReturnSuccess;
}

void AirportItlwm::watchdogAction(IOTimerEventSource *timer)
{
    uint32_t nextTimeoutMs = kWatchDogTimerPeriod;

    /*
     * Synchronize net80211's if_watchdog alongside debugPoll on _fCommandGate so
     * timer housekeeping cannot race RX/TX workloop callbacks. When the work
     * loop is transiently busy under heavy RX/TX traffic, retry quickly instead
     * of skipping an entire 1 s tick, and only warn if contention persists
     * across multiple seconds.
     */
    if (_fCommandGate && _fCommandGate->attemptAction(halDebugPollGated) != kIOReturnSuccess) {
#if MTK_PERF
        mp_async_add(mp_watchdog_busy);
#endif
        if (++watchdogBusyCount >= 50 && (watchdogBusyCount % 50) == 0)
            XYLog("watchdog: main work loop busy, poll skipped (%u)\n", watchdogBusyCount);
        nextTimeoutMs = kWatchDogBusyRetryPeriod;
    } else {
        watchdogBusyCount = 0;
    }

    if (watchdogTimer)
        watchdogTimer->setTimeoutMS(nextTimeoutMs);
}

void AirportItlwm::fakeScanDone(OSObject *owner, IOTimerEventSource *sender)
{
#ifndef AIRPORT_WCL
    UInt32 msg = 0;
#endif
    AirportItlwm *that = (AirportItlwm *)owner;
#ifdef AIRPORT_WCL
    if (that->fNetIf)
        static_cast<AirportItlwmSkywalkInterface *>(that->fNetIf)->completeWCLScan();
#else
    that->fNetIf->postMessage(APPLE80211_M_SCAN_DONE, &msg, 4, 0);
#endif
}

bool AirportItlwm::init(OSDictionary *properties)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    bool ret = super::init(properties);
    awdlSyncEnable = true;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    awdlRegistrationLock = ret ? IOLockAlloc() : nullptr;
    if (ret && !awdlRegistrationLock)
        ret = false;
#endif
    power_state = 0;
    memset(geo_location_cc, 0, sizeof(geo_location_cc));
    return ret;
}

IOService* AirportItlwm::probe(IOService *provider, SInt32 *score)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    IOPCIEDeviceWrapper *wrapper = OSDynamicCast(IOPCIEDeviceWrapper, provider);
    if (!wrapper) {
        XYLog("%s Not a IOPCIEDeviceWrapper instance\n", __FUNCTION__);
        return NULL;
    }
    pciNub = wrapper->pciNub;
    fHalService = wrapper->fHalService;
    if (!pciNub || !fHalService) {
        pciNub = NULL;
        fHalService = NULL;
        XYLog("%s Not a valid IOPCIEDeviceWrapper instance\n", __FUNCTION__);
        return NULL;
    }
    fHalService->retain();
    IOService *res = super::probe(provider, score);
    if (!res) {
        OSSafeReleaseNULL(fHalService);
        pciNub = NULL;
    }
    return res;
}

#define LOWER32(x)  ((uint64_t)(x) & 0xffffffff)
#define HIGHER32(x) ((uint64_t)(x) >> 32)

bool AirportItlwm::
initCCLogs()
{
    CCPipeOptions driverLogOptions = { 0 };
    driverLogOptions.pipe_type = 0;
    driverLogOptions.log_data_type = 1;
    driverLogOptions.pipe_size = 0x200000;
    driverLogOptions.min_log_size_notify = 0xccccc;
    driverLogOptions.notify_threshold = 1000;
    strlcpy(driverLogOptions.file_name, "Itlwm_Logs", sizeof(driverLogOptions.file_name));
    snprintf(driverLogOptions.name, sizeof(driverLogOptions.name), "wlan%d", 0);
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pad9 = 0x1000000;
    driverLogOptions.pad10 = 2;
    driverLogOptions.file_options = 0;
    driverLogOptions.log_policy = 0;
    driverLogPipe = CCPipe::withOwnerNameCapacity(this, "com.zxystd.AirportItlwm", "DriverLogs", &driverLogOptions);
    XYLog("%s driverLogPipeRet %d\n", __FUNCTION__, driverLogPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverLogPipe || !getWorkLoop())
        return false;
    // The factory only initializes the pipe. startPipe creates its event sources.
    // Qualify the native method: do not dispatch through the legacy CCPipe header.
    driverLogPipeStarted = driverLogPipe->CCPipe::startPipe();
    if (!driverLogPipeStarted)
        return false;
    CCStreamOptions loggerOptions = {};
    CCStream *logger = CCStream::withPipeAndName(driverLogPipe, "AirportItlwm", &loggerOptions);
    driverLogger = OSDynamicCast(CCLogStream, logger);
    if (!driverLogger) {
        OSSafeReleaseNULL(logger);
        return false;
    }
#endif

    memset(&driverLogOptions, 0, sizeof(driverLogOptions));
    driverLogOptions.pipe_type = 0;
    driverLogOptions.log_data_type = 0;
    driverLogOptions.pipe_size = 0x200000;
    driverLogOptions.min_log_size_notify = 0xccccc;
    driverLogOptions.notify_threshold = 1000;
    strlcpy(driverLogOptions.file_name, "AppleBCMWLAN_Datapath", sizeof(driverLogOptions.file_name));
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pad9 = HIGHER32(0x202800000);
    driverLogOptions.pad10 = LOWER32(0x202800000);
    driverLogOptions.file_options = 0;
    driverLogOptions.log_policy = 0;
    driverDataPathPipe = CCPipe::withOwnerNameCapacity(this, "com.zxystd.AirportItlwm", "DatapathEvents", &driverLogOptions);
    XYLog("%s driverDataPathPipeRet %d\n", __FUNCTION__, driverDataPathPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverDataPathPipe)
        return false;
    driverDataPathPipeStarted = driverDataPathPipe->CCPipe::startPipe();
    if (!driverDataPathPipeStarted)
        return false;
#endif

    memset(&driverLogOptions, 0, sizeof(driverLogOptions));
    driverLogOptions.pipe_type = 0x200000001;
    driverLogOptions.log_data_type = 2;
    strlcpy(driverLogOptions.file_name, "StateSnapshots", sizeof(driverLogOptions.file_name));
    strlcpy(driverLogOptions.name, "0", sizeof(driverLogOptions.name));
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pipe_size = 128;
    driverSnapshotsPipe = CCPipe::withOwnerNameCapacity(this, "com.zxystd.AirportItlwm", "StateSnapshots", &driverLogOptions);
    XYLog("%s driverSnapshotsPipeRet %d\n", __FUNCTION__, driverSnapshotsPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverSnapshotsPipe)
        return false;
    driverSnapshotsPipeStarted = driverSnapshotsPipe->CCPipe::startPipe();
    if (!driverSnapshotsPipeStarted)
        return false;
#endif

    CCStreamOptions faultReportOptions = { 0 };
    faultReportOptions.stream_type = 1;
    faultReportOptions.console_level = 0xFFFFFFFFFFFFFFFF;
#ifdef AIRPORT_WCL
    driverFaultStream = CCStream::withPipeAndName(driverSnapshotsPipe, "FaultReporter", &faultReportOptions);
    CCDataStream *dataStream = OSDynamicCast(CCDataStream, driverFaultStream);
    if (!dataStream || !_fWorkloop) {
        return false;
    }
    driverCoreFaultReporter = CCFaultReporter::withStreamWorkloop(dataStream, _fWorkloop);
    if (!driverCoreFaultReporter) {
        return false;
    }
    driverFaultReporter = IO80211FaultReporter::allocWithParams(driverCoreFaultReporter);
    if (!OSDynamicCast(CommonFaultReporter, driverFaultReporter)) {
        return false;
    }
#else
    driverFaultReporter = CCStream::withPipeAndName(driverSnapshotsPipe, "FaultReporter", &faultReportOptions);
#endif
    XYLog("%s driverFaultReporterRet %d\n", __FUNCTION__, driverFaultReporter != NULL);
    return driverLogPipe && driverDataPathPipe && driverSnapshotsPipe && driverFaultReporter;
}

void AirportItlwm::btPortResetThread(void *arg, void *)
{
    auto self = static_cast<AirportItlwm *>(arg);
    if (!self)
        return;
    const bool done = self->btPortResetAction();
    if (!done && self->btPortResetAttempts < 4 && self->fBtPortResetCall) {
        /* BT is still absent: the port may still be settling, try again. */
        thread_call_enter_delayed(self->fBtPortResetCall,
            mach_absolute_time() + 15ULL * 1000 * 1000 * 1000);
        return;
    }
    thread_call_t call = self->fBtPortResetCall;
    self->fBtPortResetCall = nullptr;
    if (call)
        thread_call_free(call);
    self->release();
}

bool AirportItlwm::btPortResetAction()
{
    ++btPortResetAttempts;
    setProperty("MtkBtPortResetAttempts",
                static_cast<unsigned long long>(btPortResetAttempts), 32);
    auto setStatus = [this](const char *s) { setProperty("MtkBtPortResetStatus", s); };

    /* Skip when the BT USB device (MT7921/MT7922, remapped or not) is present. */
    bool btPresent = false;
    OSDictionary *devMatch = IOService::serviceMatching("IOUSBHostDevice");
    if (devMatch) {
        OSIterator *iter = IOService::getMatchingServices(devMatch);
        if (iter) {
            while (IOService *dev = OSDynamicCast(IOService, iter->getNextObject())) {
                OSNumber *vid = OSDynamicCast(OSNumber, dev->getProperty("idVendor"));
                if (vid && (vid->unsigned32BitValue() == 0x0e8d ||
                            vid->unsigned32BitValue() == 0x13d3)) {
                    btPresent = true;
                    break;
                }
            }
            iter->release();
        }
        devMatch->release();
    }
    if (btPresent) {
        /*
         * Even when the BT USB device is present, HCI control transfers may
         * be dead after handoff. Force one port reset on the first attempt so
         * the firmware kext re-runs its handoff. -mtkbtnoforcereset disables.
         */
        if (!btForceReset || btPortResetAttempts > 1) {
            setStatus("bt-present");
            XYLog("btPortReset: BT USB device already present, skip\n");
            return true;
        }
        XYLog("btPortReset: BT present, forcing reset (attempt %u)\n", btPortResetAttempts);
    }

    /*
     * Power-cycle the BT core through the WiFi HAL CONN/HIF remap window.
     *
     * The early resetBtSubsystem() in start() runs right after attach(), while
     * the WiFi MCU is still down and the CONN clock domain may not be ready:
     * the BTSYS_RST writes then land on stale shadow registers and the BT USB
     * PHY never drives D+. This delayed action runs ~15 s later once WiFi is
     * fully up and passing traffic, so the same register sequence actually
     * resets BTSYS and lets the BT USB function boot. Doing the BTSYS reset
     * here (before the xHCI port reset below) is what makes a warm reboot
     * recover instead of leaving the device absent.
     *
     * Disable with -mtknolatesubsysreset.
     */
    {
        int disableLateReset = 0;
        if (!PE_parse_boot_argn("-mtknolatesubsysreset", &disableLateReset,
                                sizeof(disableLateReset))) {
            int lateRv = -1;
            uint32_t lateDevId = 0xffffffff, lateMisc = 0, lateRguWf = 0, lateConnV3 = 0;
            if (auto *hal = OSDynamicCast(MtkMwx, fHalService)) {
                lateRv = hal->resetBtSubsystem(&lateDevId, &lateMisc, &lateRguWf, &lateConnV3);
                setProperty("MtkBtSubsysResetLate",
                            static_cast<unsigned long long>(lateRv), 32);
                setProperty("MtkBtRegDevIdLate",
                            static_cast<unsigned long long>(lateDevId), 32);
                setProperty("MtkBtRegMiscLate",
                            static_cast<unsigned long long>(lateMisc), 32);
                setProperty("MtkBtRegRguWfLate",
                            static_cast<unsigned long long>(lateRguWf), 32);
                setProperty("MtkBtRegConnV3Late",
                            static_cast<unsigned long long>(lateConnV3), 32);
                /* Give the BT core time to boot its USB function. */
                IOSleep(150);
            }
            setStatus(lateRv == 0 ? "late-reset-ok" : "late-reset-fail");
            XYLog("btPortReset: late BTSYS reset rv=%d devId=0x%08x misc=0x%08x rguWf=0x%08x connV3=0x%08x\n",
                  lateRv, lateDevId, lateMisc, lateRguWf, lateConnV3);
        }
    }

    OSDictionary *xhcMatch = IOService::serviceMatching("AppleUSBXHCIPCI");
    IOService *xhc = xhcMatch ? IOService::copyMatchingService(xhcMatch) : nullptr;
    if (xhcMatch)
        xhcMatch->release();
    if (!xhc) {
        setStatus("no-xhci");
        XYLog("btPortReset: AppleUSBXHCIPCI not found\n");
        return false;
    }
    OSNumber *loc = OSDynamicCast(OSNumber, xhc->getProperty("locationID"));
    if (!loc || loc->unsigned32BitValue() != 0x14000000U) {
        setStatus("bad-xhci-location");
        XYLog("btPortReset: unexpected XHCI locationID=%u, skip\n",
              loc ? loc->unsigned32BitValue() : 0U);
        xhc->release();
        return false;
    }
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, xhc->getProvider());
    if (!pci) {
        setStatus("no-pci-provider");
        XYLog("btPortReset: XHCI provider is not IOPCIDevice\n");
        xhc->release();
        return false;
    }
    IOMemoryMap *map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, 0);
    if (!map) {
        setStatus("map-bar0-failed");
        XYLog("btPortReset: map BAR0 failed\n");
        xhc->release();
        return false;
    }
    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    /* USB2 port 10 (HS10, locationID 0x14a00000): PORTSC = 0x400 + 9*0x10. */
    volatile uint32_t *portsc = base + (0x490 / sizeof(uint32_t));
    uint32_t before = *portsc;
    /*
     * Warm-reboot EP0 recovery: the BT core stays powered (MtkBtRegDevIdLate
     * reads 0x7961 fine over PCIe) but its USB PHY / EP0 is left disabled by
     * the previous session's 8 failed SET_ADDRESS attempts, and a plain port
     * reset (PR) cannot revive a disabled PHY. Power-cycle the port PHY
     * (PP 1 -> 0 -> 1) the way Windows' xHCI driver does on warm boot, so the
     * core re-presents D+ and EP0 answers again. Port 10 (HS10) is BT-only,
     * so this cannot disturb other USB devices. Do not write 1 to PED (bit 1).
     */
    *portsc = before & ~0x00000200U & ~0x00000002U;    /* PP=0: remove PHY power */
    IOSleep(20);
    *portsc = (before & ~0x00000002U) | 0x00000200U;    /* PP=1: restore PHY power */
    IOSleep(20);
    *portsc = (before & ~0x00000002U) | 0x00000200U | 0x00000010U;  /* PP=1, PR=1 */
    bool cleared = false;
    for (int i = 0; i < 500; i++) {
        if ((*portsc & 0x00000010U) == 0) {
            cleared = true;
            break;
        }
        IOSleep(1);
    }
    const uint32_t after = *portsc;
    auto bit = [](uint32_t v, unsigned n) { return (v >> n) & 1U; };
    char bits[256];
    snprintf(bits, sizeof(bits),
             "before: CCS=%u PED=%u OCA=%u PR=%u PLS=%u PP=%u CSC=%u PEC=%u "
             "WRC=%u OCC=%u PRC=%u PLC=%u CEC=%u CAS=%u WCE=%u WDE=%u WOE=%u DR=%u",
             bit(before, 0), bit(before, 1), bit(before, 2), bit(before, 3),
             (before >> 5) & 0xfU, bit(before, 9), bit(before, 16), bit(before, 17),
             bit(before, 18), bit(before, 19), bit(before, 20), bit(before, 21),
             bit(before, 22), bit(before, 23), bit(before, 24), bit(before, 25),
             bit(before, 26), bit(before, 30));
    setProperty("MtkBtPortResetBitsBefore", bits);
    XYLog("btPortReset: %s\n", bits);
    snprintf(bits, sizeof(bits),
             "after:  CCS=%u PED=%u OCA=%u PR=%u PLS=%u PP=%u CSC=%u PEC=%u "
             "WRC=%u OCC=%u PRC=%u PLC=%u CEC=%u CAS=%u WCE=%u WDE=%u WOE=%u DR=%u",
             bit(after, 0), bit(after, 1), bit(after, 2), bit(after, 3),
             (after >> 5) & 0xfU, bit(after, 9), bit(after, 16), bit(after, 17),
             bit(after, 18), bit(after, 19), bit(after, 20), bit(after, 21),
             bit(after, 22), bit(after, 23), bit(after, 24), bit(after, 25),
             bit(after, 26), bit(after, 30));
    setProperty("MtkBtPortResetBitsAfter", bits);
    XYLog("btPortReset: %s\n", bits);
    const bool powered = (after & 0x00000200U) != 0;
    setProperty("MtkBtPortResetPortSCBefore",
                static_cast<unsigned long long>(before), 32);
    setProperty("MtkBtPortResetPortSCAfter",
                static_cast<unsigned long long>(after), 32);
    setProperty("MtkBtPortResetPowered",
                static_cast<unsigned long long>(powered), 32);
    if (!powered)
        setStatus("port-power-off");
    else
        setStatus(cleared ? "reset-done" : "reset-timeout");
    XYLog("btPortReset: port 0x14a00000 PORTSC before=0x%08x after=0x%08x powered=%d cleared=%d\n",
          before, after, powered ? 1 : 0, cleared ? 1 : 0);
    map->release();
    xhc->release();
    return powered && cleared;
}

bool AirportItlwm::start(IOService *provider)
{
#if __IO80211_TARGET == __MAC_15_2
    if (version_major != 24 || version_minor < 2)
        return false;
#endif
    XYLog("%s\n", __PRETTY_FUNCTION__);
    struct IOSkywalkEthernetInterface::RegistrationInfo registInfo;
    int boot_value = 0;

    UInt8 builtIn = 0;
    setProperty("built-in", OSData::withBytes(&builtIn, sizeof(builtIn)));
    setProperty("DriverKitDriver", kOSBooleanFalse);
#ifdef AIRPORT_WCL
    if (!initCCLogs()) {
        releaseAll();
        return false;
    }
#endif
    if (!super::start(provider)) {
#ifdef AIRPORT_WCL
        releaseAll();
#endif
        return false;
    }
    pciNub->setBusMasterEnable(true);
    pciNub->setIOEnable(true);
    pciNub->setMemoryEnable(true);
    pciNub->configWrite8(0x41, 0);
    if (pciNub->requestPowerDomainState(kIOPMPowerOn,
                                        (IOPowerConnection *) getParentEntry(gIOPowerPlane), IOPMLowestState) != IOPMNoErr) {
        super::stop(provider);
        return false;
    }
    if (initPCIPowerManagment(pciNub) == false) {
        super::stop(provider);
        return false;
    }
    if (_fWorkloop == NULL) {
        XYLog("No _fWorkloop!!\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    _fCommandGate = IOCommandGate::commandGate(this, (IOCommandGate::Action)AirportItlwm::tsleepHandler);
    if (_fCommandGate == 0) {
        XYLog("No command gate!!\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    _fWorkloop->addEventSource(_fCommandGate);
    const IONetworkMedium *primaryMedium;
    if (!createMediumTables(&primaryMedium) ||
        !setCurrentMedium(primaryMedium) || !setSelectedMedium(primaryMedium)) {
        XYLog("setup medium fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    fHalService->initWithController(this, _fWorkloop, _fCommandGate);
    fHalService->get80211Controller()->ic_event_handler = eventHandler;

    if (PE_parse_boot_argn("-novht", &boot_value, sizeof(boot_value)))
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_NOVHT;
    if (PE_parse_boot_argn("-noht40", &boot_value, sizeof(boot_value)))
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_NOHT40;

    if (!fHalService->attach(pciNub)) {
        XYLog("attach fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }

    /*
     * Linux btmtk-style BT subsystem reset. After a warm reboot the MT7921
     * BT core can be left in reset, so its USB function never enumerates and
     * AirportMtkBtFw has nothing to bind to. Toggle BTSYS_RST through the
     * CONN/HIF remap window (the same registers btmtk.c writes over USB
     * UHW), then let the delayed port reset re-enumerate the device.
     * Disable with -mtknobtsubsysreset.
     */
    {
        int disableBtSubsysReset = 0;
        if (!PE_parse_boot_argn("-mtknobtsubsysreset", &disableBtSubsysReset,
                                sizeof(disableBtSubsysReset))) {
            int btResetRv = -1;
            uint32_t btDevId = 0xffffffff, btMisc = 0, rguWf = 0, connV3 = 0;
            if (auto *hal = OSDynamicCast(MtkMwx, fHalService))
                btResetRv = hal->resetBtSubsystem(&btDevId, &btMisc, &rguWf, &connV3);
            setProperty("MtkBtSubsysReset",
                        static_cast<unsigned long long>(btResetRv), 32);
            setProperty("MtkBtRegDevIdEarly",
                        static_cast<unsigned long long>(btDevId), 32);
            setProperty("MtkBtRegMiscEarly",
                        static_cast<unsigned long long>(btMisc), 32);
            setProperty("MtkBtRegRguWfEarly",
                        static_cast<unsigned long long>(rguWf), 32);
            setProperty("MtkBtRegConnV3Early",
                        static_cast<unsigned long long>(connV3), 32);
            XYLog("btSubsysReset: rv=%d devId=0x%08x misc=0x%08x rguWf=0x%08x connV3=0x%08x\n",
                  btResetRv, btDevId, btMisc, rguWf, connV3);
        }
    }

#ifdef AIRPORT_WCL
    // Enable 802.11ax (HE / Wi-Fi 6) by default after hardware attach sets ic_caps
    struct ieee80211com *ic_he = fHalService->get80211Controller();
    int no_he = 0;
    if (PE_parse_boot_argn("-nohe", &no_he, sizeof(no_he)) ||
        (PE_parse_boot_argn("amtk_he", &no_he, sizeof(no_he)) && no_he == 0)) {
        ic_he->ic_flags &= ~IEEE80211_F_HEON;
        ic_he->ic_userflags &= ~IEEE80211_F_HEON;
    } else if (ic_he->ic_caps & IEEE80211_C_HE) {
        ic_he->ic_flags |= IEEE80211_F_HEON;
        ic_he->ic_userflags |= IEEE80211_F_HEON;
    }
#endif
    fWatchdogWorkLoop = IOWorkLoop::workLoop();
    if (fWatchdogWorkLoop == NULL) {
        XYLog("init watchdog workloop fail\n");
        fHalService->detach(pciNub);
        super::stop(provider);
        releaseAll();
        return false;
    }
    watchdogTimer = IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportItlwm::watchdogAction));
    if (!watchdogTimer) {
        XYLog("init watchdog fail\n");
        fHalService->detach(pciNub);
        super::stop(provider);
        releaseAll();
        return false;
    }
    fWatchdogWorkLoop->addEventSource(watchdogTimer);
    scanSource = IOTimerEventSource::timerEventSource(this, &fakeScanDone);
#ifdef AIRPORT_WCL
    if (!scanSource || _fWorkloop->addEventSource(scanSource) != kIOReturnSuccess) {
        super::stop(provider);
        releaseAll();
        return false;
    }
#else
    _fWorkloop->addEventSource(scanSource);
#endif
    scanSource->enable();

    fNetIf = new AirportItlwmSkywalkInterface;
#ifdef AIRPORT_WCL
    if (!fNetIf || !static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->init(this)) {
#else
    if (!fNetIf->init(this)) {
#endif
        XYLog("Skywalk interface init fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    fNetIf->setInterfaceRole(1);
    checkInterfaceRole("after setInterfaceRole", false);
    fNetIf->setInterfaceId(1);

#ifndef AIRPORT_WCL
    if (!initCCLogs()) {
        XYLog("CCLog init fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
#endif
    checkInterfaceRole("before attach", false);
    if (!fNetIf->attach(this)) {
        XYLog("attach to service fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    if (!attachInterface(fNetIf, this)) {
        XYLog("attach to interface fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    if (!IONetworkController::attachInterface((IONetworkInterface **)&bsdInterface,
#ifdef AIRPORT_WCL
                                             false
#else
                                             true
#endif
                                             )) {
        XYLog("attach to IONetworkController interface fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    memset(&registInfo, 0, sizeof(registInfo));
    if (!fNetIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        XYLog("initRegistrationInfo fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
#ifdef AIRPORT_WCL
    fNetIf->mExpansionData->fRegistrationInfo = (struct IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkNetworkInterface::RegistrationInfo));
    fNetIf->mExpansionData2->fRegistrationInfo = (struct IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkEthernetInterface::RegistrationInfo));
    if (!fNetIf->mExpansionData->fRegistrationInfo || !fNetIf->mExpansionData2->fRegistrationInfo) {
        super::stop(provider);
        releaseAll();
        return false;
    }
    memcpy(fNetIf->mExpansionData->fRegistrationInfo, &registInfo, sizeof(registInfo));
    memcpy(fNetIf->mExpansionData2->fRegistrationInfo, &registInfo, sizeof(registInfo));
    if (fNetIf->getInterfaceRole() == 1)
        fNetIf->deferBSDAttach(true);
    checkInterfaceRole("before interface start", false);
    if (!fNetIf->start(this)) {
        super::stop(provider);
        releaseAll();
        return false;
    }

#else
    if (!fNetIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        XYLog("initRegistrationInfo fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    fNetIf->mExpansionData->fRegistrationInfo = (struct IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkNetworkInterface::RegistrationInfo));
    fNetIf->mExpansionData2->fRegistrationInfo = (struct IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkEthernetInterface::RegistrationInfo));
    memcpy(fNetIf->mExpansionData->fRegistrationInfo, &registInfo, sizeof(registInfo));
    memcpy(fNetIf->mExpansionData2->fRegistrationInfo, &registInfo, sizeof(registInfo));
    if (fNetIf->getInterfaceRole() == 1)
        fNetIf->deferBSDAttach(true);
    fNetIf->start(this);

#endif
    checkInterfaceRole("after interface start", true);
    setLinkStatus(kIONetworkLinkValid);
    if (TAILQ_EMPTY(&fHalService->get80211Controller()->ic_ess))
        fHalService->get80211Controller()->ic_flags |= IEEE80211_F_AUTO_JOIN;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    {
        int no_awdl = 0;
        if (PE_parse_boot_argn("-mtknoawdl", &no_awdl, sizeof(no_awdl))) {
            setProperty("MtkAwdlAutoArmed", false);
            setProperty("MtkAwdlDisableReason", "boot-arg");
        } else if (!mtkAwdlTahoeAbiMatches()) {
            setProperty("MtkAwdlAutoArmed", false);
            setProperty("MtkAwdlDisableReason", "abi-mismatch");
        } else if (awdlRegistrationLock) {
            IOLockLock(awdlRegistrationLock);
            if (!awdlStopping) {
                __atomic_store_n(&mtk_awdl_diagnostics_armed, 1, __ATOMIC_RELEASE);
                setProperty("MtkAwdlProbeArmed", true);
                setProperty("MtkAwdlAutoArmed", true);
                setProperty("MtkAwdlChipMode", isMT7922() ? "mt7922" : "mt7921");
                IOLog("MTK AWDL: auto-armed AWDL for %s on Tahoe\n", isMT7922() ? "MT7922" : "MT7921");
            }
            IOLockUnlock(awdlRegistrationLock);
        }
    }
#endif
#ifdef AIRPORT_WCL
    bsdInterface->registerService();
#endif
    registerService();
    checkInterfaceRole("after registerService", true);
    roleChecks = 0;
    roleTimer = IOTimerEventSource::timerEventSource(this, &AirportItlwm::roleTimerFired);
    if (roleTimer && _fWorkloop->addEventSource(roleTimer) == kIOReturnSuccess)
        roleTimer->setTimeoutMS(1000);
    else
        OSSafeReleaseNULL(roleTimer);
    {
        int disableBtPortReset = 0;
        int forceBtPortReset = 0;
        btForceReset = PE_parse_boot_argn("-mtkbtforceportreset", &forceBtPortReset,
                                         sizeof(forceBtPortReset)) && forceBtPortReset;
        setProperty("MtkBtPortResetForce", static_cast<unsigned long long>(btForceReset ? 1 : 0), 32);
        if (!PE_parse_boot_argn("-mtkbtportresetoff", &disableBtPortReset,
                                sizeof(disableBtPortReset))) {
            fBtPortResetCall = thread_call_allocate(btPortResetThread, this);
            if (fBtPortResetCall) {
                retain();
                thread_call_enter_delayed(fBtPortResetCall,
                    mach_absolute_time() + 15ULL * 1000 * 1000 * 1000);
                XYLog("btPortReset: scheduled in 15s\n");
            } else {
                XYLog("btPortReset: thread_call_allocate failed\n");
            }
        }
    }
    return true;
}

void AirportItlwm::stop(IOService *provider)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    struct _ifnet *ifp = fHalService ? &fHalService->get80211Controller()->ic_ac.ac_if : NULL;
    if (roleTimer) {
        roleTimer->cancelTimeout();
        if (_fWorkloop)
            _fWorkloop->removeEventSource(roleTimer);
        OSSafeReleaseNULL(roleTimer);
    }
#ifdef AIRPORT_WCL
    if (fNetIf)
        static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->stopWCL();
#endif
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    if (awdlRegistrationLock) {
        IOLockLock(awdlRegistrationLock);
        awdlStopping = true;
        __atomic_store_n(&mtk_awdl_diagnostics_armed, 0, __ATOMIC_RELEASE);
        IO80211VirtualInterface *interface = fAwdlIf;
        fAwdlIf = nullptr;
        IOLockUnlock(awdlRegistrationLock);
        if (interface) {
            detachVirtualInterface(interface, true);
            interface->release();
        }
    }
#endif
    super::stop(provider);
    disableAdapter(bsdInterface);
    setLinkStatus(kIONetworkLinkValid);
    if (ifp)
        ether_ifdetach(ifp);
    if (fHalService)
        fHalService->detach(pciNub);
    detachInterface(fNetIf, true);
    OSSafeReleaseNULL(fNetIf);
    releaseAll();
}

void AirportItlwm::free()
{
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    if (awdlRegistrationLock) {
        IOLockFree(awdlRegistrationLock);
        awdlRegistrationLock = nullptr;
    }
#endif
    XYLog("%s\n", __PRETTY_FUNCTION__);
    if (fHalService != NULL) {
        fHalService->release();
        fHalService = NULL;
    }
    if (syncFrameTemplate != NULL && syncFrameTemplateLength > 0) {
        IOFree(syncFrameTemplate, syncFrameTemplateLength);
        syncFrameTemplateLength = 0;
        syncFrameTemplate = NULL;
    }
    if (roamProfile != NULL) {
        IOFree(roamProfile, sizeof(struct apple80211_roam_profile_band_data));
        roamProfile = NULL;
    }
    if (btcProfile != NULL) {
        IOFree(btcProfile, sizeof(struct apple80211_btc_profiles_data));
        btcProfile = NULL;
    }
    super::free();
}

bool AirportItlwm::createWorkQueue()
{
    XYLog("%s %d\n", __FUNCTION__, _fWorkloop != 0);
    return _fWorkloop != 0;
}

#ifdef AIRPORT_WCL
IOWorkLoop *AirportItlwm::getWorkLoop() const
{
    return _fWorkloop;
}
#endif

IO80211WorkQueue *AirportItlwm::getWorkQueue()
#ifdef AIRPORT_WCL
const
#endif
{
    return _fWorkloop;
}

#ifdef AIRPORT_WCL
CommonFaultReporter *AirportItlwm::getFaultReporterFromDriver()
#else
void *AirportItlwm::getFaultReporterFromDriver()
#endif
{
    return driverFaultReporter;
}

IOReturn AirportItlwm::enable(IO80211SkywalkInterface *netif)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    super::enable(netif);
    _fCommandGate->enable();
    if (power_state)
        enableAdapter(bsdInterface);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::disable(IO80211SkywalkInterface *netif)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    super::disable(netif);
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

bool AirportItlwm::configureInterface(IONetworkInterface *netif)
{
    IONetworkData *nd;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;

    if (super::configureInterface(netif) == false) {
        XYLog("super failed\n");
        return false;
    }

    nd = netif->getParameter(kIONetworkStatsKey);
    if (!nd || !(fpNetStats = (IONetworkStats *)nd->getBuffer())) {
        XYLog("network statistics buffer unavailable?\n");
        return false;
    }
    ifp->netStat = fpNetStats;
    ether_ifattach(ifp, OSDynamicCast(IOEthernetInterface, netif));
    fpNetStats->collisions = 0;
#ifdef __PRIVATE_SPI__
    /*
     * Pull TX packets from IONetworkInterface's async pull thread and serialize
     * each batch once on _fCommandGate inside outputStart(). Using
     * kIONetworkWorkLoopSynchronous keeps _fWorkloop's checkForWork() loop
     * spinning under bidirectional TCP load and starves WCL / watchdog timers.
     */
    if (netif->configureOutputPullModel(fHalService->getDriverInfo()->getTxQueueSize(),
        0, 0,
        IOEthernetInterface::kOutputPacketSchedulingModelNormal, 0) != kIOReturnSuccess)
        return false;
#endif

    return true;
}

IONetworkInterface *AirportItlwm::createInterface()
{
    AirportItlwmEthernetInterface *netif = new AirportItlwmEthernetInterface;
    if (!netif)
        return NULL;
    if (!netif->initWithSkywalkInterfaceAndProvider(this, fNetIf)) {
        netif->release();
        return NULL;
    }
    return netif;
}

bool AirportItlwm::createMediumTables(const IONetworkMedium **primary)
{
    IONetworkMedium    *medium;

    OSDictionary *mediumDict = OSDictionary::withCapacity(2);
    if (mediumDict == NULL) {
        XYLog("Cannot allocate OSDictionary\n");
        return false;
    }

    medium = IONetworkMedium::medium(kIOMediumIEEE80211, 54000000);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();
    if (primary) {
        *primary = medium;
    }
    medium = IONetworkMedium::medium(kIOMediumIEEE80211None, 0);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();

    bool result = publishMediumDictionary(mediumDict);
    if (!result) {
        XYLog("Cannot publish medium dictionary!\n");
    }

    mediumDict->release();
    return result;
}

IOReturn AirportItlwm::selectMedium(const IONetworkMedium *medium) {
    setSelectedMedium(medium);
    return kIOReturnSuccess;
}

bool AirportItlwm::
setLinkStatus(UInt32 status, const IONetworkMedium * activeMedium, UInt64 speed, OSData * data)
{
    struct _ifnet *ifq = &fHalService->get80211Controller()->ic_ac.ac_if;
    if (status == currentStatus) {
        return true;
    }
    bool ret = super::setLinkStatus(status, activeMedium, speed, data);
    currentStatus = status;
    if (fNetIf) {
        if (status & kIONetworkLinkActive) {
#ifdef __PRIVATE_SPI__
            bsdInterface->startOutputThread();
#endif
            getCommandGate()->runAction(setLinkStateGated, (void *)kIO80211NetworkLinkUp, (void *)0);
//            fNetIf->setLinkQualityMetric(100);
        } else if (!(status & kIONetworkLinkNoNetworkChange)) {
#ifdef __PRIVATE_SPI__
            bsdInterface->stopOutputThread();
            bsdInterface->flushOutputQueue();
#endif
            ifq_flush(&ifq->if_snd);
            mq_purge(&fHalService->get80211Controller()->ic_mgtq);
            getCommandGate()->runAction(setLinkStateGated, (void *)kIO80211NetworkLinkDown, (void *)fHalService->get80211Controller()->ic_deauth_reason);
        }
    }
    return ret;
}

IOReturn AirportItlwm::
setLinkStateGated(OSObject *target, void *arg0, void *arg1, void *arg2, void *arg3)
{
    AirportItlwm *that = OSDynamicCast(AirportItlwm, target);
#ifdef AIRPORT_WCL
    that->bsdInterface->setLinkState((IO80211LinkState)(uint64_t)arg0);
    static_cast<AirportItlwmSkywalkInterface *>(that->fNetIf)->handleWCLLink(
        (IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp);
    /*
     * WCLNetManager::firstLinkUp() cross-checks its BSS state through the
     * bulletin board; an 802.1X enterprise join reports "join out of sync"
     * and drops the link after 10 s unless the standard BSS/SSID/link
     * notifications are published (AppleBCMWLAN does this on link change).
     */
    that->fNetIf->postMessage(APPLE80211_M_LINK_CHANGED, nullptr, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_BSSID_CHANGED, nullptr, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_SSID_CHANGED, nullptr, 0, false);
    return kIOReturnSuccess;
#else
    IOReturn ret = that->fNetIf->setLinkState((IO80211LinkState)(uint64_t)arg0, (unsigned int)(uint64_t)arg1);
    that->fNetIf->setRunningState((IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp);
    that->fNetIf->postMessage(APPLE80211_M_LINK_CHANGED, NULL, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_BSSID_CHANGED, NULL, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_SSID_CHANGED, NULL, 0, false);
    if ((IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp) {
        that->fNetIf->reportLinkStatus(3, 0x80);
    } else {
        that->fNetIf->reportLinkStatus(1, 0);
    }
    that->bsdInterface->setLinkState((IO80211LinkState)(uint64_t)arg0);
    return ret;
#endif
}

void AirportItlwm::setEAPOLTransport(bool enabled)
{
    if (!fHalService)
        return;
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (!ic)
        return;
    if (!eapolTransportActive && (!enabled || !ic->ic_wcl_enterprise))
        return;
    if (getCommandGate())
        getCommandGate()->runAction(setEAPOLTransportGated,
                                    reinterpret_cast<void *>(uintptr_t(enabled)));
}

IOReturn AirportItlwm::setEAPOLTransportGated(
    OSObject *target, void *arg0, void *, void *, void *)
{
    auto *self = OSDynamicCast(AirportItlwm, target);
    if (!self || !self->fHalService)
        return kIOReturnNotReady;
    bool enabled = uintptr_t(arg0) != 0;
    struct ieee80211com *ic = self->fHalService->get80211Controller();
    enabled = enabled && self->bsdInterface && ic && ic->ic_wcl_enterprise &&
        ic->ic_state == IEEE80211_S_RUN && (ic->ic_if.if_flags & IFF_RUNNING);
    if (self->eapolTransportActive == enabled)
        return kIOReturnSuccess;
    self->eapolTransportActive = enabled;
    if (enabled) {
        /* Keep BSD RX/TX open for eapolclient until WCL finishes 802.1X handshake. */
        self->bsdInterface->setLinkState(kIO80211NetworkLinkUp);
#ifdef __PRIVATE_SPI__
        self->bsdInterface->startOutputThread();
#endif
    } else if (self->bsdInterface && !(self->currentStatus & kIONetworkLinkActive)) {
#ifdef __PRIVATE_SPI__
        self->bsdInterface->stopOutputThread();
        self->bsdInterface->flushOutputQueue();
#endif
        self->bsdInterface->setLinkState(kIO80211NetworkLinkDown);
    }
    XYLog("AirportMtkWlan-wcl: EAPOL transport=%d state=%d\n",
          enabled, ic ? ic->ic_state : -1);
    return kIOReturnSuccess;
}

#ifdef __PRIVATE_SPI__
IOReturn AirportItlwm::outputStartGated(OSObject *owner, void *arg0, void *arg1, void *, void *)
{
#if MTK_PERF
    MpTimer perf(mp_tx_gated_samples);
    if (arg1) mp_time(mp_tx_gate_wait_samples,
        mach_absolute_time() - *static_cast<uint64_t *>(arg1));
#endif

    auto self = static_cast<AirportItlwm *>(owner);
    auto interface = static_cast<IONetworkInterface *>(arg0);
    struct _ifnet *ifp = &self->fHalService->get80211Controller()->ic_ac.ac_if;
    mbuf_t m = NULL;

    if (!interface || !ifp->if_snd.queue)
        return kIOReturnNoResources;
    if (!ifq_empty(&ifp->if_snd))
        (*ifp->if_start)(ifp);
    const uint32_t capacity = ifp->if_snd.queue->getCapacity();
    const uint32_t queued = ifq_len(&ifp->if_snd);
    if (ifq_is_oactive(&ifp->if_snd) || queued >= capacity)
        return kIOReturnNoResources;
    const uint32_t count = MIN(64U, capacity - queued);
    if (interface->dequeueOutputPackets(count, &m) != kIOReturnSuccess || !m)
        return kIOReturnSuccess;
    while (m) {
#if MTK_PERF
        mp_add(mp_tx_pull_packets);
        mp_add(mp_tx_pull_bytes, mbuf_pkthdr_len(m));
#endif
        mbuf_t next = mbuf_nextpkt(m);
        mbuf_setnextpkt(m, NULL);
#ifdef AIRPORT_WCL
        {
            /* Tell IO80211's InterfaceMonitor that a packet entered the
               submission path. Its LQM/PeerMonitor "data path stuck" logic
               depends on these counters; without them the link is torn down
               every ~10 s even though traffic flows normally. */
            uint32_t frameLen = mbuf_pkthdr_len(m);
            UInt32 enqStatus = self->enqueuePacket(m);
            if (enqStatus == kIOReturnOutputSuccess && self->fNetIf)
                self->fNetIf->recordOutputPacket(
                    (apple80211_wme_ac)APPLE80211_WME_AC_BE, 1, int(frameLen));
        }
#else
        self->outputPacket(m, NULL);
#endif
        m = next;
    }
#ifdef AIRPORT_WCL
    (*ifp->if_start)(ifp);
#endif
    if (ifq_is_oactive(&ifp->if_snd))
        return kIOReturnNoResources;
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::outputStart(IONetworkInterface *interface, IOOptionBits options)
{
#if MTK_PERF
    uint64_t entered = mach_absolute_time();
    return _fCommandGate ? _fCommandGate->runAction(outputStartGated, interface, &entered) : kIOReturnNoResources;
#else
    return _fCommandGate ? _fCommandGate->runAction(outputStartGated, interface) : kIOReturnNoResources;
#endif
}

IOReturn AirportItlwm::networkInterfaceNotification(
                    IONetworkInterface * interface,
                    uint32_t              type,
                    void *                  argument )
{
    XYLog("%s\n", __FUNCTION__);
    return kIOReturnSuccess;
}
#endif

extern const char* hexdump(uint8_t *buf, size_t len);

#ifdef AIRPORT_WCL
UInt32 AirportItlwm::outputPacket(mbuf_t m, void *param)
{
    IOReturn status = _fCommandGate ? _fCommandGate->runAction(outputPacketGated, m) : kIOReturnNotReady;
    if (status != kIOReturnOutputSuccess && status != kIOReturnOutputDropped) {
        if (m && mbuf_type(m) != MBUF_TYPE_FREE)
            freePacket(m);
        return kIOReturnOutputDropped;
    }
    return status;
}

IOReturn AirportItlwm::outputPacketGated(OSObject *owner, void *arg0, void *, void *, void *)
{
    auto self = static_cast<AirportItlwm *>(owner);
    UInt32 status = self->enqueuePacket(static_cast<mbuf_t>(arg0));
    auto ifp = &self->fHalService->get80211Controller()->ic_ac.ac_if;
    if (ifp->if_snd.queue)
        (*ifp->if_start)(ifp);
    return status;
}

UInt32 AirportItlwm::enqueuePacket(mbuf_t m)
{
    auto ic = fHalService->get80211Controller();
    auto ifp = &ic->ic_ac.ac_if;
    if (ic->ic_state == IEEE80211_S_RUN && ifp->if_snd.queue &&
        m && mbuf_type(m) != MBUF_TYPE_FREE && (mbuf_flags(m) & MBUF_PKTHDR) &&
        ifp->if_snd.queue->lockEnqueue(m)) {
#if MTK_PERF
        mp_add(mp_tx_enqueue_ok);
#endif
        return kIOReturnOutputSuccess;
    }
#if MTK_PERF
    mp_add(mp_tx_enqueue_drop);
#endif

    if (ifp->netStat)
        ++ifp->netStat->outputErrors;
    if (m && mbuf_type(m) != MBUF_TYPE_FREE)
        freePacket(m);
    return kIOReturnOutputDropped;
}
#else
UInt32 AirportItlwm::outputPacket(mbuf_t m, void *param)
{
//    XYLog("%s\n", __FUNCTION__);
    IOReturn ret = kIOReturnOutputSuccess;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    
    if (fHalService->get80211Controller()->ic_state != IEEE80211_S_RUN || ifp->if_snd.queue == NULL) {
        if (m && mbuf_type(m) != MBUF_TYPE_FREE)
            freePacket(m);
        return kIOReturnOutputDropped;
    }
    if (m == NULL) {
        XYLog("%s m==NULL!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        ret = kIOReturnOutputDropped;
    }
    if (!(mbuf_flags(m) & MBUF_PKTHDR) ){
        XYLog("%s pkthdr is NULL!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        freePacket(m);
        ret = kIOReturnOutputDropped;
    }
    if (mbuf_type(m) == MBUF_TYPE_FREE) {
        XYLog("%s mbuf is FREE!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        ret = kIOReturnOutputDropped;
    }
    size_t len = mbuf_len(m);
    ether_header_t *eh = (ether_header_t *)mbuf_data(m);
    if (len >= sizeof(ether_header_t) && eh->ether_type == htons(ETHERTYPE_PAE)) { // EAPOL packet
        const char* dump = hexdump((uint8_t*)mbuf_data(m), len);
        XYLog("output EAPOL packet, len: %zu, data: %s\n", len, dump ? dump : "Failed to allocate memory");
        if (dump)
            IOFree((void*)dump, 3 * len + 1);
    }
    if (!ifp->if_snd.queue->lockEnqueue(m)) {
        freePacket(m);
        ret = kIOReturnOutputDropped;
    }
    (*ifp->if_start)(ifp);
    return ret;
}
#endif

const OSString * AirportItlwm::newVendorString() const
{
    return OSString::withCString("Apple");
}

const OSString * AirportItlwm::newModelString() const
{
    return OSString::withCString(fHalService->getDriverInfo()->getFirmwareName());
}

IOReturn AirportItlwm::getHardwareAddress(IOEthernetAddress *addrP)
{
    if (IEEE80211_ADDR_EQ(etheranyaddr, fHalService->get80211Controller()->ic_myaddr))
        return kIOReturnError;
    else {
        IEEE80211_ADDR_COPY(addrP, fHalService->get80211Controller()->ic_myaddr);
        return kIOReturnSuccess;
    }
}

IOReturn AirportItlwm::setHardwareAddress(const void *addrP, UInt32 addrBytes)
{
    if (!fNetIf || !addrP)
        return kIOReturnError;
#ifdef AIRPORT_WCL
    const UInt8 *address = static_cast<const UInt8 *>(addrP);
    auto ic = fHalService->get80211Controller();
    bool initializing = (ic->ic_if.if_flags & IFF_UP) && !(ic->ic_if.if_flags & IFF_RUNNING);
    auto update = AirportWCL::planMacUpdate(ic->ic_myaddr, address, addrBytes, initializing);
    if (update == AirportWCL::MacUpdate::Invalid)
        return kIOReturnBadArgument;
    if (update == AirportWCL::MacUpdate::Busy) {
        return kIOReturnBusy;
    }
    if (!bsdInterface || !bsdInterface->getIfnet())
        return kIOReturnNotReady;
    // WCL calls this directly, bypassing IOEthernetInterface's normal MAC ioctl.
    // Update the BSD address used by DHCP/ARP as well as the firmware address.
    errno_t error = ifnet_set_lladdr(bsdInterface->getIfnet(), address, addrBytes);
    if (error)
        return kIOReturnError;
    bsdInterface->setProperty(kIOMACAddress, const_cast<UInt8 *>(address), addrBytes);
    // WCL replays the current address after every driver-available notification.
    // Keep BSD synchronized, but do not restart firmware for a replay.
    if (update == AirportWCL::MacUpdate::Unchanged) {
        return kIOReturnSuccess;
    }
#endif
    if_setlladdr(&fHalService->get80211Controller()->ic_ac.ac_if, (const UInt8 *)addrP);
#ifdef AIRPORT_WCL
    if (ic->ic_if.if_flags & IFF_RUNNING) {
        ic->ic_wcl_mac_reconfig = true;
        fHalService->disable(bsdInterface);
        IOReturn ret = fHalService->enable(bsdInterface);
        if (ret != kIOReturnSuccess) {
            ic->ic_wcl_mac_reconfig = false;
            fHalService->disable(bsdInterface);
            return ret;
        }
    }
#else
    if (fHalService->get80211Controller()->ic_state > IEEE80211_S_INIT) {
        fHalService->disable(bsdInterface);
        fHalService->enable(bsdInterface);
    }
#endif
    return kIOReturnSuccess;
}

UInt32 AirportItlwm::getFeatures() const
{
    return fHalService->getDriverInfo()->supportedFeatures();
}

IOReturn AirportItlwm::setPromiscuousMode(IOEnetPromiscuousMode mode)
{
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::setMulticastMode(IOEnetMulticastMode mode)
{
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::setMulticastList(IOEthernetAddress* addr, UInt32 len)
{
    return fHalService->getDriverController()->setMulticastList(addr, len);
}

IOReturn AirportItlwm::getPacketFilters(const OSSymbol *group, UInt32 *filters) const
{
    IOReturn    rtn = kIOReturnSuccess;
    if (group == gIOEthernetWakeOnLANFilterGroup && magicPacketSupported)
        *filters = kIOEthernetWakeOnMagicPacket;
    else if (group == gIONetworkFilterGroup)
        *filters = kIOPacketFilterMulticast | kIOPacketFilterPromiscuous;
    else
        rtn = IOEthernetController::getPacketFilters(group, filters);
    return rtn;
}

SInt32 AirportItlwm::
enableFeature(IO80211FeatureCode code, void *data)
{
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    if (mtk_awdl_diagnostics_enabled())
        XYLog("AWDL diag: controller feature request code=%u\n", (unsigned)code);
#endif
    if (code == kIO80211Feature80211n) {
        return 0;
    }
    return 102;
}

bool AirportItlwm::getLogPipes(CCPipe**logPipe, CCPipe**eventPipe, CCPipe**snapshotsPipe)
{
    bool ret = false;
    if (logPipe) {
        *logPipe = driverLogPipe;
        ret = true;
    }
    if (eventPipe) {
        *eventPipe = driverDataPathPipe;
        ret = true;
    }
    if (snapshotsPipe) {
        *snapshotsPipe = driverSnapshotsPipe;
        ret = true;
    }
    return ret;
}

#define APPLE80211_CAPA_AWDL_FEATURE_AUTO_UNLOCK    0x00000004
#define APPLE80211_CAPA_AWDL_FEATURE_WOW            0x00000080

IOReturn AirportItlwm::
getCARD_CAPABILITIES(OSObject *object,
                                     struct apple80211_capability_data *cd)
{
    uint32_t caps = fHalService->get80211Controller()->ic_caps;
    memset(cd, 0, sizeof(struct apple80211_capability_data));

    if (caps & IEEE80211_C_WEP)
        cd->capabilities[0] |= 1 << APPLE80211_CAP_WEP;
    if (caps & IEEE80211_C_RSN)
        cd->capabilities[0] |= 1 << APPLE80211_CAP_TKIP | 1 << APPLE80211_CAP_AES_CCM;
    // Disable not implemented capabilities
    // if (caps & IEEE80211_C_PMGT)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_PMGT;
    // if (caps & IEEE80211_C_IBSS)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_IBSS;
    // if (caps & IEEE80211_C_HOSTAP)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_HOSTAP;
    // AES not enabled, like on Apple cards

    if (caps & IEEE80211_C_SHSLOT)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_SHSLOT - 8);
    if (caps & IEEE80211_C_SHPREAMBLE)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_SHPREAMBLE - 8);
    if (caps & IEEE80211_C_RSN)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_WPA1 - 8) | 1 << (APPLE80211_CAP_WPA2 - 8) | 1 << (APPLE80211_CAP_TKIPMIC - 8);
    // Disable not implemented capabilities
    // if (caps & IEEE80211_C_TXPMGT)
    //     cd->capabilities[1] |= 1 << (APPLE80211_CAP_TXPMGT - 8);
    // if (caps & IEEE80211_C_MONITOR)
    //     cd->capabilities[1] |= 1 << (APPLE80211_CAP_MONITOR - 8);
    // WPA not enabled, like on Apple cards

    cd->version = APPLE80211_VERSION;
#ifdef AIRPORT_WCL
    // WPA2 can use TKIP for group traffic even when unicast uses CCMP.
    // net80211 handles TKIP/MIC in software; hiding it makes Apple80211
    // reject these networks before it submits an association request.
    cd->capabilities[0] = (caps & IEEE80211_C_RSN) ?
        (1 << APPLE80211_CAP_AES_CCM) | (1 << APPLE80211_CAP_TKIP) : 0;
    // Capability 0 (byte 0, bit 0): DeviceCapability flag queried by wifip2pd
    cd->capabilities[0] |= (1 << 0);
    cd->capabilities[1] &= ~(1 << (APPLE80211_CAP_WPA1 - 8));
    cd->capabilities[5] = 0x40; // Scan completion events.
    cd->capabilities[2] = (1 << (APPLE80211_CAP_WME - 16)) |
        (1 << (APPLE80211_CAP_SHORT_GI_40MHZ - 16)) |
        (1 << (APPLE80211_CAP_SHORT_GI_20MHZ - 16));

    int no_awdl = 0, allow_awdl = 0, allow_rsdb = 0;
    PE_parse_boot_argn("-mtknoawdl", &no_awdl, sizeof(no_awdl));
    PE_parse_boot_argn("-mtkawdl", &allow_awdl, sizeof(allow_awdl));
    PE_parse_boot_argn("-mtkrsdb", &allow_rsdb, sizeof(allow_rsdb));

#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
    const bool awdlProbe = mtk_awdl_diagnostics_enabled();
    bool dualBand = false;
    if (awdlProbe) {
        cd->capabilities[4] |= (1 << 0);
        cd->capabilities[9] |= (1 << 0);
        bool has2GHz = false;
        bool has5GHz = false;
        const auto *ic = fHalService->get80211Controller();
        for (unsigned i = 0; i <= IEEE80211_CHAN_MAX; ++i) {
            const auto &channel = ic->ic_channels[i];
            if (!channel.ic_freq)
                continue;
            has2GHz |= (channel.ic_flags & IEEE80211_CHAN_2GHZ) != 0;
            has5GHz |= (channel.ic_flags & IEEE80211_CHAN_5GHZ) != 0;
        }
        dualBand = has2GHz && has5GHz;
    }
    static unsigned int observedReplies;
    const unsigned int reply = awdlProbe ? 2 : 1;
    if (!(__atomic_fetch_or(&observedReplies, reply, __ATOMIC_RELAXED) & reply)) {
        setProperty(awdlProbe ? "MtkAwdlProbeArmedCapsRead" : "MtkAwdlProbeBootCapsRead", true);
        if (awdlProbe)
            setProperty("MtkAwdlDualBandAdvertised", dualBand);
        IOLog("MTK AWDL: CARD_CAPABILITIES replied, AWDL=%u dualBand=%u\n", awdlProbe, dualBand);
    }
#elif !defined(MTK_WIFI_ONLY) && !defined(AIRPORT_WCL)
    if (!no_awdl) {
        cd->capabilities[4] |= (1 << 0);
        cd->capabilities[9] |= (1 << 0);
    }
#endif
    /* SCAN_SSID_LIST capability (bit 73) for Instant Hotspot / directed scans. */
    cd->capabilities[9] |= (1 << 1);
    if (fHalService->getDriverInfo()->is5GBandSupport())
        cd->capabilities[3] |= 0x20;
    /* PMF (byte 2 bit 0) and WPA3-SAE (byte 5 bit 3) read after version field. */
    if (caps & IEEE80211_C_MFP) {
        cd->capabilities[2] |= (1 << 0);
        cd->capabilities[5] |= (1 << 3);
    }

    // Tahoe WCLDeviceConfiguration::isHeSupported reads byte 17, bit 7.
    // WCL uses this capability together with the BSS HE IE for PHY reporting.
    if (caps & IEEE80211_C_HE)
        cd->capabilities[17] |= 0x80;
    // Wake on Wireless
    cd->capabilities[2] |= (1 << (APPLE80211_CAP_WOW - 16));
#ifndef MTK_WIFI_ONLY
    if (allow_rsdb && isMT7922()) {
        cd->capabilities[7] |= (1 << 1); // SDB supported (WCLDeviceConfiguration::isSdbSupported)
    }
#endif
#else
    cd->capabilities[2] = 0xFF; // BURST, WME, SHORT_GI_40MHZ, SHORT_GI_20MHZ, WOW, TSN, ?, ?
    cd->capabilities[3] = 0x2B;
    cd->capabilities[5] = 0x40;
    cd->capabilities[6] = (
//                           1 |    //MFP capable
                           0x8 |
                           0x4 |
                           0x80
                           );
    *(uint16_t *)&cd->capabilities[8] = 0x201;
//
//    cd->capabilities[2] |= 0x10;
//    cd->capabilities[5] |= 0x1;
//
//    cd->capabilities[2] |= 0x2;
//
//    cd->capabilities[3] |= 0x20;
//
//    cd->capabilities[0] |= 0x80;
//
//    cd->capabilities[3] |= 0x80;
//    cd->capabilities[4] |= 0x4;
//
//    cd->capabilities[4] |= 0x1;
//    cd->capabilities[3] |= 0x1;
//    cd->capabilities[6] |= 0x8;
//
//    cd->capabilities[3] |= 3;
//    cd->capabilities[4] |= 2;
//    cd->capabilities[6] |= 0x10;
//    cd->capabilities[5] |= 0x20;
//    cd->capabilities[5] |= 0x80;
//
//    if (cd->capabilities[6] & 0x20) {
//        cd->capabilities[2] |= 8;
//    }
//    cd->capabilities[5] |= 8;
//    cd->capabilities[8] |= 2;
//
//    cd->capabilities[11] |= (2 | 4 | 8 | 0x10 | 0x20 | 0x40 | 0x80);

#endif
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getDRIVER_VERSION(OSObject *object,
                                  struct apple80211_version_data *hv)
{
    if (!hv)
        return kIOReturnError;
    hv->version = APPLE80211_VERSION;
    snprintf(hv->string, sizeof(hv->string), "itlwm: %s%s fw: %s", ITLWM_VERSION, GIT_COMMIT, fHalService->getDriverInfo()->getFirmwareVersion());
    hv->string_len = strlen(hv->string);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getHARDWARE_VERSION(OSObject *object,
                                    struct apple80211_version_data *hv)
{
    if (!hv)
        return kIOReturnError;
    hv->version = APPLE80211_VERSION;
    strncpy(hv->string, fHalService->getDriverInfo()->getFirmwareVersion(), sizeof(hv->string));
    hv->string_len = strlen(fHalService->getDriverInfo()->getFirmwareVersion());
    return kIOReturnSuccess;
}

static bool
resolveUserCountryOverride(char out[3])
{
    char raw[8] = {0};
    if (PE_parse_boot_argn("mtk_cc", raw, sizeof(raw)) &&
        mtkNormalizeCountryCode(raw, sizeof(raw), out))
        return true;
    memset(raw, 0, sizeof(raw));
    if (PE_parse_boot_argn("itlwm_cc", raw, sizeof(raw)) &&
        mtkNormalizeCountryCode(raw, sizeof(raw), out))
        return true;
    memset(raw, 0, sizeof(raw));
    if (mtkReadNvramAscii("mtk-wifi-cc", "nullmoth-wifi-cc", raw, sizeof(raw)) &&
        mtkNormalizeCountryCode(raw, sizeof(raw), out))
        return true;
    return false;
}

static void collectModal11dCountry(struct ieee80211com *ic, char out[3])
{
    char entries[IEEE80211_11D_MAX_SLOTS][2] = {};
    unsigned counts[IEEE80211_11D_MAX_SLOTS] = {};
    if (ic) {
        for (unsigned i = 0; i < IEEE80211_11D_MAX_SLOTS; ++i) {
            entries[i][0] = char(ic->ic_11d_seen[i].cc[0]);
            entries[i][1] = char(ic->ic_11d_seen[i].cc[1]);
            counts[i] = ic->ic_11d_seen[i].count;
        }
    }
    mtkcc::pickModalCountry(entries, counts, IEEE80211_11D_MAX_SLOTS, out);
}

bool AirportItlwm::countryCodeAnnounceNeeded()
{
    if (!fHalService)
        return false;
    struct ieee80211com *ic = fHalService->get80211Controller();
    char overrideCc[3] = {};
    resolveUserCountryOverride(overrideCc);
    const char *fwCc = fHalService->getDriverInfo()->getFirmwareCountryCode();
    char bss11d[3] = {};
    char scan11d[3] = {};
    if (ic && ic->ic_11d_bss_cc[0] && ic->ic_11d_bss_cc[1]) {
        bss11d[0] = char(ic->ic_11d_bss_cc[0]);
        bss11d[1] = char(ic->ic_11d_bss_cc[1]);
    }
    collectModal11dCountry(ic, scan11d);

    mtkcc::Source src = mtkcc::kFirmware;
    const char *chosen = mtkcc::resolveCountry(
        overrideCc, fwCc, geo_location_cc, bss11d, scan11d, &src);
    char finalCc[3] = {
        (chosen && chosen[0]) ? chosen[0] : '0',
        (chosen && chosen[0] && chosen[1]) ? chosen[1] : '0',
        '\0',
    };
    const char *srcLabel = mtkcc::sourceLabel(src);

    if (ic && (memcmp(reported11dBss, bss11d, 3) != 0 ||
               memcmp(reported11dScan, scan11d, 3) != 0 ||
               (ic->ic_11d_elements / 64) != reported11dElements)) {
        memcpy(reported11dBss, bss11d, 3);
        memcpy(reported11dScan, scan11d, 3);
        reported11dElements = ic->ic_11d_elements / 64;
        setProperty("MTKWiFiCountry11dAP", bss11d);
        setProperty("MTKWiFiCountry11dSeen", scan11d);
        setProperty("MTKWiFiCountry11dElements",
                    static_cast<uint64_t>(ic->ic_11d_elements), 32);
    }

    if (memcmp(reportedCountryCc, finalCc, 3) == 0 &&
        strncmp(reportedCountrySource, srcLabel, sizeof(reportedCountrySource)) == 0)
        return false;

    const bool changed = reportedCountryCc[0] != 0 &&
        memcmp(reportedCountryCc, finalCc, 2) != 0;
    memcpy(reportedCountryCc, finalCc, 3);
    strlcpy(reportedCountrySource, srcLabel, sizeof(reportedCountrySource));
    setProperty("MTKWiFiCountry", finalCc);
    setProperty("MTKWiFiCountrySource", srcLabel);
    if (!overrideCc[0] && !mtkcc::isUnset(finalCc) &&
        memcmp(finalCc, fwCc ? fwCc : "00", 2) != 0)
        fHalService->setCountryCode(finalCc);
    return changed;
}

IOReturn AirportItlwm::
getCOUNTRY_CODE(OSObject *object,
                                struct apple80211_country_code_data *cd)
{
    if (!cd || !fHalService)
        return kIOReturnError;
    char user_override_cc[3] = {0};
    const char *cc_fw = fHalService->getDriverInfo()->getFirmwareCountryCode();
    struct ieee80211com *ic = fHalService->get80211Controller();
    char bss11d[3] = {};
    char scan11d[3] = {};
    if (ic && ic->ic_11d_bss_cc[0] && ic->ic_11d_bss_cc[1]) {
        bss11d[0] = char(ic->ic_11d_bss_cc[0]);
        bss11d[1] = char(ic->ic_11d_bss_cc[1]);
    }
    collectModal11dCountry(ic, scan11d);

    cd->version = APPLE80211_VERSION;
    resolveUserCountryOverride(user_override_cc);
    mtkcc::Source src = mtkcc::kFirmware;
    const char *chosen = mtkcc::resolveCountry(
        user_override_cc, cc_fw, geo_location_cc, bss11d, scan11d, &src);
    if (!chosen || !chosen[0] || !chosen[1])
        chosen = "00";
    memset(cd->cc, 0, sizeof(cd->cc));
    memcpy(cd->cc, chosen, 2);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
setCOUNTRY_CODE(OSObject *object, struct apple80211_country_code_data *data)
{
    if (!data)
        return kIOReturnBadArgument;

    char normCc[3] = {0};
    if (!mtkNormalizeCountryCode((const char *)data->cc,
                                 strnlen((const char *)data->cc, sizeof(data->cc)),
                                 normCc))
        return kIOReturnSuccess;

    char overrideCc[3] = {0};
    const bool hasOverride = resolveUserCountryOverride(overrideCc);
#ifdef AIRPORT_WCL
    if (memcmp(geo_location_cc, normCc, 2) != 0) {
        memset(geo_location_cc, 0, sizeof(geo_location_cc));
        memcpy(geo_location_cc, normCc, 2);
        if (!hasOverride && fHalService)
            fHalService->setCountryCode(normCc);
        if (fNetIf)
            static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->handleWCLEvent(
                IEEE80211_EVT_COUNTRY_CODE_UPDATE, nullptr);
    }
#else
    XYLog("%s cc=%s\n", __FUNCTION__, normCc);
    if (memcmp(geo_location_cc, normCc, 2) != 0) {
        memset(geo_location_cc, 0, sizeof(geo_location_cc));
        memcpy(geo_location_cc, normCc, 2);
        if (!hasOverride && fHalService)
            fHalService->setCountryCode(normCc);
        if (fNetIf)
            fNetIf->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, 0);
    }
#endif
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getPOWER(OSObject *object,
                         struct apple80211_power_data *pd)
{
    if (!pd)
        return kIOReturnError;
    pd->version = APPLE80211_VERSION;
    pd->num_radios = 4;
    pd->power_state[0] = power_state;
    pd->power_state[1] = power_state;
    pd->power_state[2] = power_state;
    pd->power_state[3] = power_state;
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
setPOWER(OSObject *object,
                         struct apple80211_power_data *pd)
{
#ifdef AIRPORT_WCL
    if (!pd)
        return kIOReturnError;
    IOLog("itlwm: setPOWER: num_radios[%d]  power_state(0:%u  1:%u  2:%u  3:%u)\n", pd->num_radios, pd->power_state[0], pd->power_state[1], pd->power_state[2], pd->power_state[3]);
    if (pd->num_radios > 0) {
        const uint32_t prevPower = power_state;
        struct ieee80211com *ic = fHalService->get80211Controller();
        bool isRunning = (ic->ic_ac.ac_if.if_flags & IFF_RUNNING) != 0;
        if (pd->power_state[0] == 0) {
            ic->ic_wcl_mac_reconfig = false;
            if (ic->ic_ac.ac_if.if_flags & (IFF_UP | IFF_RUNNING)) {
                net80211_ifstats(ic);
                disableAdapter(bsdInterface);
            }
        } else {
            IOReturn wakeStatus = kIOReturnSuccess;
            if (auto *hal = OSDynamicCast(MtkMwx, fHalService)) {
                wakeStatus = hal->systemPower(false);
                publishSystemPowerStats(hal);
            }
            if (wakeStatus != kIOReturnSuccess)
                return wakeStatus;
            changePowerStateToPriv(kPowerStateOn);
            if (!isRunning)
                enableAdapter(bsdInterface);
        }
        power_state = pd->power_state[0];
        if (fNetIf && prevPower != power_state) {
            fNetIf->postMessage(APPLE80211_M_POWER_CHANGED, NULL, 0, false);
        }
    }

    return kIOReturnSuccess;
#else
    if (!pd)
        return kIOReturnError;
    IOLog("itlwm: setPOWER: num_radios[%d]  power_state(0:%u  1:%u  2:%u  3:%u)\n", pd->num_radios, pd->power_state[0], pd->power_state[1], pd->power_state[2], pd->power_state[3]);
    if (pd->num_radios > 0) {
        const uint32_t prevPower = power_state;
        bool isRunning = (fHalService->get80211Controller()->ic_ac.ac_if.if_flags & (IFF_UP | IFF_RUNNING)) != 0;
        if (pd->power_state[0] == 0) {
            changePowerStateToPriv(1);
            if (isRunning) {
                net80211_ifstats(fHalService->get80211Controller());
                disableAdapter(bsdInterface);
            }
        } else {
            changePowerStateToPriv(2);
            if (!isRunning)
                enableAdapter(bsdInterface);
        }
        power_state = pd->power_state[0];
        if (fNetIf && prevPower != power_state) {
            fNetIf->postMessage(APPLE80211_M_POWER_CHANGED, NULL, 0, false);
        }
    }

    return kIOReturnSuccess;
#endif
}

SInt32 AirportItlwm::apple80211_ioctl(IO80211SkywalkInterface *interface,unsigned long cmd,void *data, bool b1, bool b2)
{
    if (!ml_at_interrupt_context())
        XYLog("%s cmd: %s b1: %d b2: %d\n", __FUNCTION__, convertApple80211IOCTLToString((unsigned int)cmd), b1, b2);
#ifdef AIRPORT_WCL
    return kIOReturnUnsupported;
#else
    return super::apple80211_ioctl(interface, cmd, data, b1, b2);
#endif
}

SInt32 AirportItlwm::apple80211SkywalkRequest(UInt request,int cmd,IO80211SkywalkInterface *interface,void *data)
{
    if (!ml_at_interrupt_context())
        XYLog("%s 1 cmd: %s request: %d\n", __FUNCTION__, convertApple80211IOCTLToString(cmd), request);
    return kIOReturnUnsupported;
}

SInt32 AirportItlwm::apple80211SkywalkRequest(UInt request,int cmd,IO80211SkywalkInterface *interface,void *data,void *)
{
    if (!ml_at_interrupt_context())
        XYLog("%s 2 cmd: %s request: %d\n", __FUNCTION__, convertApple80211IOCTLToString(cmd), request);
    return kIOReturnUnsupported;
}

IOReturn AirportItlwm::enableAdapter(IONetworkInterface *netif)
{
    if (!fHalService)
        return kIOReturnNotReady;
#ifdef AIRPORT_WCL
    IOReturn status = fHalService->enable(netif);
    if (status != kIOReturnSuccess)
        return status;
#else
    fHalService->enable(netif);
#endif
    if (watchdogTimer) {
        watchdogTimer->setTimeoutMS(kWatchDogTimerPeriod);
        watchdogTimer->enable();
    }
    return kIOReturnSuccess;
}

void AirportItlwm::disableAdapter(IONetworkInterface *netif)
{
    if (watchdogTimer) {
        watchdogTimer->cancelTimeout();
        watchdogTimer->disable();
    }
    if (fHalService)
        fHalService->disable(netif);
}

IOReturn AirportItlwm::
tsleepHandler(OSObject* owner, void* arg0, void* arg1, void* arg2, void* arg3)
{
    AirportItlwm* dev = OSDynamicCast(AirportItlwm, owner);
    if (dev == 0)
        return kIOReturnError;

    if (arg1 == 0) {
        if (_fCommandGate->commandSleep(arg0, THREAD_INTERRUPTIBLE) == THREAD_AWAKENED)
            return kIOReturnSuccess;
        else
            return kIOReturnTimeout;
    } else {
        AbsoluteTime deadline;
        clock_interval_to_deadline((*(int*)arg1), kNanosecondScale, reinterpret_cast<uint64_t*> (&deadline));
        if (_fCommandGate->commandSleep(arg0, deadline, THREAD_INTERRUPTIBLE) == THREAD_AWAKENED)
            return kIOReturnSuccess;
        else
            return kIOReturnTimeout;
    }
}

bool AirportItlwm::initPCIPowerManagment(IOPCIDevice *provider)
{
    UInt16 reg16;

    reg16 = provider->configRead16(kIOPCIConfigCommand);

    reg16 |= ( kIOPCICommandBusMaster       |
               kIOPCICommandMemorySpace     |
               kIOPCICommandMemWrInvalidate );

    reg16 &= ~kIOPCICommandIOSpace;  // disable I/O space

    provider->configWrite16( kIOPCIConfigCommand, reg16 );
    provider->findPCICapability(kIOPCIPowerManagementCapability,
                                &pmPCICapPtr);
    if (pmPCICapPtr) {
        UInt16 pciPMCReg = provider->configRead32( pmPCICapPtr ) >> 16;
        if (pciPMCReg & kPCIPMCPMESupportFromD3Cold)
            magicPacketSupported = true;
        provider->configWrite16((pmPCICapPtr + 4), 0x8000 );
        IOSleep(10);
    }
    return true;
}

static IOPMPowerState powerStateArray[kPowerStateCount] =
{
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

void AirportItlwm::unregistPM()
{
    if (powerOffThreadCall) {
        thread_call_free(powerOffThreadCall);
        powerOffThreadCall = NULL;
    }
    if (powerOnThreadCall) {
        thread_call_free(powerOnThreadCall);
        powerOnThreadCall = NULL;
    }
}

IOReturn AirportItlwm::setPowerState(unsigned long powerStateOrdinal, IOService *policyMaker)
{
    IOReturn result = IOPMAckImplied;

    if (pmPowerState == powerStateOrdinal)
        return result;
    switch (powerStateOrdinal) {
        case kPowerStateOff:
            if (powerOffThreadCall) {
                retain();
                if (thread_call_enter(powerOffThreadCall))
                    release();
                result = 12000000;
            }
            break;
        case kPowerStateOn:
            if (powerOnThreadCall) {
                retain();
                if (thread_call_enter(powerOnThreadCall))
                    release();
                result = 12000000;
            }
            break;

        default:
            break;
    }
    return result;
}

IOReturn AirportItlwm::setWakeOnMagicPacket(bool active)
{
    magicPacketEnabled = active;
    return kIOReturnSuccess;
}

static void handleSetPowerStateOff(thread_call_param_t param0,
                             thread_call_param_t param1)
{
    AirportItlwm *self = (AirportItlwm *)param0;

    if (param1 == 0)
    {
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                           handleSetPowerStateOff,
                                           (void *) 1);
    }
    else
    {
        self->setPowerStateOff();
        self->release();
    }
}

static void handleSetPowerStateOn(thread_call_param_t param0,
                            thread_call_param_t param1)
{
    AirportItlwm *self = (AirportItlwm *) param0;

    if (param1 == 0)
    {
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                           handleSetPowerStateOn,
                                           (void *) 1);
    }
    else
    {
        self->setPowerStateOn();
        self->release();
    }
}

IOReturn AirportItlwm::registerWithPolicyMaker(IOService *policyMaker)
{
    IOReturn ret;

    pmPowerState = kPowerStateOn;
    pmPolicyMaker = policyMaker;

    powerOffThreadCall = thread_call_allocate(
                                            (thread_call_func_t)handleSetPowerStateOff,
                                            (thread_call_param_t)this);
    powerOnThreadCall  = thread_call_allocate(
                                            (thread_call_func_t)handleSetPowerStateOn,
                                              (thread_call_param_t)this);
    ret = pmPolicyMaker->registerPowerDriver(this,
                                             powerStateArray,
                                             kPowerStateCount);
    return ret;
}

void AirportItlwm::publishSystemPowerStats(MtkMwx *hal)
{
    if (!hal)
        return;
    uint32_t stats[9];
    hal->systemPowerStats(stats);
    static const char *const kKeys[9] = {
        "MTKSysPMSuspends", "MTKSysPMResumes", "MTKSysPMFailures",
        "MTKSysPMLastError", "MTKSysPMLastStep", "MTKSysPMDmaBusy",
        "MTKSysPMDmaReinit", "MTKSysPMSuspended", "MTKSysPMFwReloads",
    };
    for (unsigned i = 0; i < 9; ++i)
        setProperty(kKeys[i], static_cast<uint64_t>(stats[i]), 32);
}

void AirportItlwm::setPowerStateOff()
{
    XYLog("%s\n", __FUNCTION__);
    pmPowerState = kPowerStateOff;
    disableAdapter(bsdInterface);
    if (auto *hal = OSDynamicCast(MtkMwx, fHalService)) {
        IOReturn status = hal->systemPower(true);
        setProperty("MTKSleepSuspendStatus", static_cast<uint64_t>(status), 32);
        publishSystemPowerStats(hal);
    } else if (fHalService) {
        fHalService->suspend();
    }
    if (pmPolicyMaker)
        pmPolicyMaker->acknowledgeSetPowerState();
}

void AirportItlwm::setPowerStateOn()
{
    XYLog("%s\n", __FUNCTION__);
    pmPowerState = kPowerStateOn;
    IOReturn wakeStatus = kIOReturnSuccess;
    if (auto *hal = OSDynamicCast(MtkMwx, fHalService)) {
        wakeStatus = hal->systemPower(false);
        setProperty("MTKWakeResumeStatus", static_cast<uint64_t>(wakeStatus), 32);
        publishSystemPowerStats(hal);
    } else if (fHalService) {
        fHalService->resume();
    }
    if (wakeStatus == kIOReturnSuccess && power_state && bsdInterface && fHalService &&
        !(fHalService->get80211Controller()->ic_ac.ac_if.if_flags & (IFF_UP | IFF_RUNNING))) {
        enableAdapter(bsdInterface);
    }
    if (wakeStatus == kIOReturnSuccess && fNetIf && power_state) {
        fNetIf->postMessage(APPLE80211_M_POWER_CHANGED, NULL, 0, false);
    }
    if (pmPolicyMaker)
        pmPolicyMaker->acknowledgeSetPowerState();
}

#if !defined(MTK_NATIVE_AWDL) || !defined(AIRPORT_WCL) || __IO80211_TARGET != __MAC_26_0
__asm__(".globl __ZN23IO80211VirtualInterfaceC1EPK11OSMetaClass\n"
        ".set __ZN23IO80211VirtualInterfaceC1EPK11OSMetaClass, __ZN23IO80211VirtualInterfaceC2EPK11OSMetaClass\n");

IO80211VirtualInterface* AirportItlwm::createVirtualInterface(ether_addr *ea, UInt role)
{
    XYLog("%s: requested role %u\n", __FUNCTION__, role);
#if defined(MTK_WIFI_ONLY) || (defined(AIRPORT_WCL) && __IO80211_TARGET != __MAC_26_0)
    if (role == APPLE80211_VIF_AWDL || role == 6 || role == 4 || role == 9 || role == 10) {
        XYLog("%s: AWDL/NAN virtual interface unsupported on this target (role %u)\n", __FUNCTION__, role);
        return NULL;
    }
#endif
    int no_awdl = 0;
    PE_parse_boot_argn("-mtknoawdl", &no_awdl, sizeof(no_awdl));
    if (no_awdl) {
        XYLog("%s: virtual interface creation disabled (-mtknoawdl)\n", __FUNCTION__);
        return NULL;
    }

    if (role == APPLE80211_VIF_AWDL || role == 6 || role == 4 || role == 9 || role == 10) {
        IO80211VirtualInterface *vif = new IO80211VirtualInterface(&IO80211VirtualInterface::gMetaClass);
        if (!vif) {
            XYLog("%s: new IO80211VirtualInterface failed\n", __FUNCTION__);
            return NULL;
        }

        ether_addr awdl_ea;
        if (ea && (ea->octet[0] || ea->octet[1] || ea->octet[2] || ea->octet[3] || ea->octet[4] || ea->octet[5])) {
            memcpy(&awdl_ea, ea, sizeof(awdl_ea));
        } else {
            IOEthernetAddress primary_ea;
            getHardwareAddress(&primary_ea);
            memcpy(&awdl_ea, &primary_ea, sizeof(awdl_ea));
            awdl_ea.octet[0] ^= 0x02;
        }

        if (!vif->init(this, &awdl_ea, role, "awdl")) {
            XYLog("%s: vif->init failed for role %u\n", __FUNCTION__, role);
            vif->release();
            return NULL;
        }

        fAwdlIf = vif;
        memcpy(fAwdlMac, &awdl_ea, 6);
        fAwdlEnabled = true;
        XYLog("%s: successfully created awdl0 (role %u) with MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
              __FUNCTION__, role,
              awdl_ea.octet[0], awdl_ea.octet[1], awdl_ea.octet[2],
              awdl_ea.octet[3], awdl_ea.octet[4], awdl_ea.octet[5]);
        return vif;
    }

    return super::createVirtualInterface(ea, role);
}
#else
IO80211VirtualInterface* AirportItlwm::createVirtualInterface(ether_addr *address, UInt role)
{
    if (mtk_awdl_diagnostics_enabled() && role == APPLE80211_VIF_AWDL && address) {
        setProperty("MtkAwdlProbeFactoryRequested", true);
        setProperty("MtkAwdlStage", "allocating-interface");
        auto *interface = new MtkAWDLInterface;
        if (!interface)
            return nullptr;
        setProperty("MtkAwdlStage", "initializing-interface");
        const auto *ic = fHalService ? fHalService->get80211Controller() : nullptr;
        if (ic && interface->prepareConfiguration(*ic, awdlTestPeer) &&
            interface->init(this, address, role, "awdl"))
            return interface;
        interface->release();
    }
    return nullptr;
}

void mtkAwdlObserveAction(IOEthernetController *owner, mbuf_t packet, uint32_t channel, int32_t rssi)
{
    if (auto *controller = OSDynamicCast(AirportItlwm, owner))
        controller->observeAwdlAction(packet, channel, rssi);
}

IOReturn AirportItlwm::transmitAwdlAnnouncement(const uint8_t *bytes, size_t length, MtkAwdl::TxKind kind, uint8_t channel, bool doorbell)
{
    if (!mtk_awdl_diagnostics_enabled() || !fHalService)
        return kIOReturnNotReady;
    return fHalService->transmitAwdlAnnouncement(bytes, length, kind, channel, doorbell);
}

void AirportItlwm::flushAwdlData()
{
    if (fHalService)
        fHalService->flushAwdlData();
}

IOReturn AirportItlwm::setAwdlMacAddress(const uint8_t *mac, bool enable)
{
    if (!fHalService)
        return kIOReturnNotReady;
    return fHalService->setAwdlMacAddress(mac, enable);
}

uint8_t AirportItlwm::getAwdlChannel(bool &allowed, uint8_t *visitHome, uint8_t *windowChannel)
{
    allowed = false;
    return fHalService ? fHalService->getAwdlChannel(allowed, visitHome, windowChannel) : 0;
}

bool AirportItlwm::readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &counts)
{
    return fHalService && fHalService->readAwdlAnnouncementCompletions(counts);
}

void AirportItlwm::observeAwdlAction(mbuf_t packet, uint32_t channel, int32_t rssi)
{
    if (!_fWorkloop || !_fWorkloop->inGate() || !awdlRegistrationLock ||
        !IOLockTryLock(awdlRegistrationLock))
        return;
    if (mtk_awdl_diagnostics_enabled() && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->observeAction(this, packet, channel, rssi);
    IOLockUnlock(awdlRegistrationLock);
}

void mtkAwdlObserveData(IOEthernetController *owner, mbuf_t packet, uint32_t channel, bool batch, uint64_t rxTimeUS)
{
    if (auto *controller = OSDynamicCast(AirportItlwm, owner))
        controller->observeAwdlData(packet, channel, batch, rxTimeUS);
}

void AirportItlwm::observeAwdlData(mbuf_t packet, uint32_t channel, bool batch, uint64_t rxTimeUS)
{
    if (!_fWorkloop || !_fWorkloop->inGate() || !awdlRegistrationLock ||
        !IOLockTryLock(awdlRegistrationLock))
        return;
    if (mtk_awdl_diagnostics_enabled() && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->observeData(packet, channel, batch, rxTimeUS);
    IOLockUnlock(awdlRegistrationLock);
}

void mtkAwdlFlushRx(IOEthernetController *owner)
{
    if (auto *controller = OSDynamicCast(AirportItlwm, owner))
        controller->flushAwdlRx();
}

void AirportItlwm::flushAwdlRx()
{
    if (!_fWorkloop || !_fWorkloop->inGate() || !awdlRegistrationLock ||
        !IOLockTryLock(awdlRegistrationLock))
        return;
    if (mtk_awdl_diagnostics_enabled() && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->flushRxBatch();
    IOLockUnlock(awdlRegistrationLock);
}

void AirportItlwm::serviceAwdlSlots(const uint8_t *slots, const MtkAwdl::VisitIntent *intent)
{
    if (fHalService) fHalService->serviceAwdlSlots(slots, intent);
}

void mtkAwdlChannelChanged(IOEthernetController *owner)
{
    if (auto *controller = OSDynamicCast(AirportItlwm, owner))
        controller->awdlChannelChanged();
}

void AirportItlwm::awdlChannelChanged()
{
    if (!awdlRegistrationLock || !IOLockTryLock(awdlRegistrationLock)) return;
    if (fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->radioChanged(this);
    IOLockUnlock(awdlRegistrationLock);
}

void mtkAwdlTxCompleted(IOEthernetController *owner)
{
    if (auto *controller = OSDynamicCast(AirportItlwm, owner))
        controller->awdlTxCompleted();
}

void AirportItlwm::awdlTxCompleted()
{
    if (!_fWorkloop || !_fWorkloop->inGate() || !awdlRegistrationLock)
        return;
    MtkAWDLInterface *awdl = nullptr;
    if (IOLockTryLock(awdlRegistrationLock)) {
        if (!awdlStopping && fAwdlIf && !fAwdlIf->isInactive()) {
            awdl = static_cast<MtkAWDLInterface *>(fAwdlIf);
            awdl->retain();
        }
        IOLockUnlock(awdlRegistrationLock);
    }
    if (awdl) {
        awdl->onTxCompleted(this);
        awdl->release();
    }
}

IOReturn AirportItlwm::registerAwdlInterface(const ether_addr &requestedAddress)
{
    if (!mtk_awdl_diagnostics_enabled() || !_fWorkloop)
        return kIOReturnNotReady;
    if (!IOLockTryLock(awdlRegistrationLock))
        return kIOReturnBusy;

    IOReturn result = kIOReturnNotReady;
    if (mtk_awdl_diagnostics_enabled()) {
        if (fAwdlIf) {
            result = kIOReturnSuccess;
        } else {
            ether_addr address = requestedAddress;
            setProperty("MtkAwdlStage", "attaching-interface");
            IO80211VirtualInterface *interface = nullptr;
            result = kIOReturnError;
            if (attachVirtualInterface(&interface, &address, APPLE80211_VIF_AWDL, false) && interface) {
                result = static_cast<MtkAWDLInterface *>(interface)->initializeNetwork(this, _fWorkloop, address);
                if (result == kIOReturnSuccess)
                    fAwdlIf = interface;
                else {
                    interface->detach(this);
                    interface->release();
                }
            }
        }
    }
    setProperty("MtkAwdlCreateResult", static_cast<UInt32>(result), 32);
    IOLog("MTK AWDL: create result 0x%x\n", static_cast<UInt32>(result));
    IOLockUnlock(awdlRegistrationLock);
    return result;
}
#endif

SInt32 AirportItlwm::enableVirtualInterface(IO80211VirtualInterface *vif)
{
    XYLog("%s: vif=%p\n", __FUNCTION__, vif);
    if (vif == fAwdlIf) {
        fAwdlEnabled = true;
    }
    return super::enableVirtualInterface(vif);
}

SInt32 AirportItlwm::disableVirtualInterface(IO80211VirtualInterface *vif)
{
    XYLog("%s: vif=%p\n", __FUNCTION__, vif);
    if (vif == fAwdlIf) {
        fAwdlEnabled = false;
    }
    return super::disableVirtualInterface(vif);
}

bool AirportItlwm::isMT7922()
{
    return fHalService && fHalService->isMT7922();
}



