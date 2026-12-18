// Channel move protocol adapted from nekodrop/mtkradio b4a2cb0,
// src/mtk_main.cpp and src/mtk_dev.cpp. The worker owns the radio through return.
static void
mwx_offchan_release_filter(struct mwx_softc *sc)
{
    if (sc->sc_offchan_filter_bits) {
        mwx_set(sc, MT_WF_RFCR(0), sc->sc_offchan_filter_bits);
        sc->sc_offchan_filter_bits = 0;
    }
}

static void
mwx_offchan_publish(struct mwx_softc *sc)
{
    auto *controller = sc->sc_awdl_controller;
    if (!controller) return;
    const auto &v = sc->sc_offchan;
    const char *names[] = {"Home", "Entering", "OffChannel", "Leaving", "Recovery"};
    char stats[448];
    snprintf(stats, sizeof(stats),
        "en=%u 2g=%u dwellMs=%u homeMs=%u enters=%u returns=%u fails=%u pmFail=%u lastErr=%u "
        "enterUs=%u/%u/%u retUs=%u/%u/%u cur=%u awayBw=%u rx=%u tx=%u state=%s mode=%s hd=%u ib=%u paused=%u "
        "rxOpen=%u actionRx=%u localDataRx=%u dataAck=%u dataFail=%u boost=%u peerAlign=%u sweep=%u peerVis=%u",
        v.enabled, v.twoGHz, v.dwellMs, v.homeMs, v.enters, v.returns, v.fails, v.pmFail, v.lastErr,
        v.enterTime.minimum, v.enterTime.last, v.enterTime.maximum, v.returnTime.minimum,
        v.returnTime.last, v.returnTime.maximum, v.physical(), unsigned(v.awayWidthMhz()),
        v.rx, v.tx, names[unsigned(v.phase)],
        MtkAwdl::sessionModeName(v.sessionMode),
        unsigned(v.allowHomeData), unsigned(v.infraBusy(mwx_now_us())), v.paused,
        v.openUnicast, v.actionRx, v.localDataRx, v.dataAck, v.dataFailed,
        v.discoveryBoost, v.peerAligned(mwx_now_us()), v.sweepVisits, v.peerVisits);
    sc->sc_offchan_published_rx = v.rx;
    sc->sc_offchan_published_tx = v.tx;
    sc->sc_offchan_published_us = mwx_now_us();
    controller->setProperty("MtkAwdlOffchanStats", stats);
    controller->setProperty("MtkAwdlOffchanRx", v.rx, 32);
    controller->setProperty("MtkAwdlOffchanTx", v.tx, 32);
    controller->setProperty("MtkAwdlOffchanEnters", v.enters, 32);
#ifdef KERNEL
    {
        const auto &d = sc->sc_pm_diag;
        char pm[224];
        snprintf(pm, sizeof(pm),
            "ok=%u sendErr=%u nack=%u toNoDone=%u toWaitFree=%u cFailMax=%u okUs=%u/%u "
            "awdlFail=%u/%u bgRest=%u scan=%u(%ums/%uch)",
            d.ok, d.sendErr, d.nack, d.toNoDone, d.toWaitFree, d.cFailMax,
            d.okUsLast, d.okUsMax, d.awdlFailHome, d.awdlFailAway, d.bgRest,
            d.scanCount, d.lastScanMs, d.lastScanCh);
        controller->setProperty("MtkAwdlPmDiag", pm);
    }
#endif
}

static void
mwx_offchan_cancel(struct mwx_softc *sc)
{
    if (!sc->sc_offchan.inVisit()) return;
    sc->sc_offchan.cancelled = true;
    wakeup(&sc->sc_offchan);
}

static bool
mwx_offchan_stop_barrier(struct mwx_softc *sc)
{
    auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
    if (!ih || !ih->workloop) return true;
    return ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
        auto *sc = static_cast<struct mwx_softc *>(arg);
        auto &v = sc->sc_offchan;
        bzero(v.slots, sizeof(v.slots));
        v.syncEnabled = false;
        v.setOwner(nullptr);
        v.lastAwayData = v.urgentUntil = v.homeBusyUntil = 0;
        if (!v.inVisit()) return kIOReturnSuccess;
        mwx_offchan_cancel(sc);
        auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
        if (ih->workloop->onThread()) {
            sc->sc_offchan_stop = true;
            return kIOReturnBusy;
        }
        while (v.inVisit())
            tsleep_nsec(&v, 0, "mwxhome", MSEC_TO_NSEC(100));
        return kIOReturnSuccess;
    }, ih, sc) == kIOReturnSuccess;
}

static bool
mwx_offchan_ready(struct mwx_softc *sc, bool allowPeerBusy = false)
{
    const auto &ic = sc->sc_ic;
    // MT7921 shares MT7922's off-channel engine (mt7921_mcu_set_chan_info); both
    // chips visit the social channels for AWDL. Only MT7920 has no AWDL radio.
    return (sc->sc_hwtype == MWX_HW_MT7922 || sc->sc_hwtype == MWX_HW_MT7921) &&
        sc->sc_awdl_dev_active && sc->sc_awdl_want_dev &&
        (allowPeerBusy || !sc->sc_awdl_peer_busy) &&
        !sc->sc_detaching && !sc->sc_suspended && !sc->sc_sys_suspended && !sc->sc_resetting &&
        !sc->sc_stopping &&
        sc->sc_fw_loaded && sc->sc_memh && ic.ic_state == IEEE80211_S_RUN &&
        sc->sc_ns_state == IEEE80211_S_RUN && (ic.ic_if.if_flags & IFF_RUNNING) &&
        ic.ic_if.if_link_state == LINK_STATE_UP && ic.ic_bss && ic.ic_bss->ni_chan &&
        ic.ic_bss->ni_chan != IEEE80211_CHAN_ANYC && !ic.ic_wcl_scan_requested &&
        !(sc->sc_flags & (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN)) &&
        !sc->sc_offchan_bgscan &&
        mwx_now_us() >= sc->sc_awdl_peer_retry_us;
}

static bool
mwx_offchan_allowed(struct mwx_softc *sc, uint8_t ch)
{
    if (ch == 149 && !mtkcc::awdlAllowsChannel149(sc->sc_alpha2))
        return false;
    const auto &channel = sc->sc_ic.ic_channels[ch];
    return channel.ic_freq == (ch == 6 ? 2437 : 5000 + 5 * ch) &&
        !(channel.ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_PASSIVE));
}

static bool
mwx_offchan_due(struct mwx_softc *sc, MwxOffchannel::Visit &visit)
{
    auto &v = sc->sc_offchan;
    if (!v.due(mwx_now_us(), visit) || !mwx_offchan_ready(sc)) return false;
    return mwx_offchan_allowed(sc, visit.channel) &&
        ieee80211_chan2ieee(&sc->sc_ic, sc->sc_ic.ic_bss->ni_chan) == v.home;
}

struct MwxVisitRadio {
    struct mwx_softc *sc;
    uint64_t now() const { return mwx_now_us(); }
    void sleepUntil(uint64_t end) {
        const auto t = now();
        if (end > t) tsleep_nsec(&sc->sc_offchan, 0, "mwxvisit", (end - t) * 1000);
    }
    void servicePeer() {
        mwx_offchan_service_awdl_peer(sc);
    }
    void waitPeerIdle() {
        const auto end = now() + 50000;
        while (sc->sc_awdl_peer_busy) {
            const auto t = now();
            if (t >= end) break;
            tsleep_nsec(&sc->sc_awdl_peer_busy, 0, "mwxpeer", min(uint64_t(1000), end - t) * 1000);
        }
    }
    int drain() {
        const uint64_t budget = sc->sc_offchan.phase == Phase::Leaving ? 10000 : 5000;
        const auto end = now() + budget;
        // On return, include pending management replies on the away channel.
        while (sc->sc_awdl_completions.dataInFlight || (sc->sc_offchan.phase == Phase::Leaving &&
               sc->sc_offchan.awayMgmtInFlight)) {
            auto t = now();
            if (t >= end) return EBUSY;
            sleepUntil(min(t + 1000, end));
        }
        return 0;
    }
    int pm1(bool &sent) {
        sc->sc_offchan_pm_done = sc->sc_offchan_ack = false;
        sc->sc_offchan_tag_pm = true;
        const u_int freeBefore = sc->sc_txwi.mt_nfree;
        const auto startUs = now();
        sent = mwx_send_null_pm(sc, 1) == 0;
        sc->sc_offchan_tag_pm = false;
        const uint64_t pmBudgetUS = (sc->sc_offchan.home && sc->sc_offchan.home <= 14) ? 35000ULL : 25000ULL;
        const auto end = startUs + pmBudgetUS;
        int err = EIO;
        u_int lastFree = freeBefore;
        uint64_t settledAt = 0;
        while (sent && !sc->sc_offchan.cancelled) {
            const auto t = now();
            if (sc->sc_offchan_pm_done) {
                if (!sc->sc_offchan_ack) break;
                const auto free = sc->sc_txwi.mt_nfree;
                if (!settledAt || free != lastFree) {
                    lastFree = free;
                    settledAt = t + 2000;
                }
                if (!sc->sc_awdl_completions.dataInFlight && (free >= freeBefore || t >= settledAt)) {
                    err = 0;
                    break;
                }
            }
            if (t >= end) { err = ETIMEDOUT; break; }
            sleepUntil(min(t + 1000, end));
        }
#ifdef KERNEL
        {
            auto &d = sc->sc_pm_diag;
            const uint32_t elapsed = uint32_t(now() - startUs);
            if (err == 0) {
                ++d.ok;
                d.cFail = 0;
                d.okUsLast = elapsed;
                if (elapsed > d.okUsMax) d.okUsMax = elapsed;
            } else if (!sc->sc_offchan.cancelled) {
                if (!sent) ++d.sendErr;
                else if (sc->sc_offchan_pm_done && !sc->sc_offchan_ack) ++d.nack;
                else if (err == ETIMEDOUT && !sc->sc_offchan_pm_done) ++d.toNoDone;
                else if (err == ETIMEDOUT) ++d.toWaitFree;
                if (++d.cFail > d.cFailMax) d.cFailMax = d.cFail;
            }
        }
#endif
        sc->sc_offchan_pm_index = 0;
        return err;
    }
    void pm0() { (void)mwx_send_null_pm(sc, 0); }
    uint32_t filter() const { return mwx_read(sc, MT_WF_RFCR(0)); }
    int move(MwxOffchannel::Channel ch, bool crossBand) {
        int path = 0;
        if (crossBand) {
            path = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH, false, ch.primary, ch.width, ch.center);
            if (path && sc->sc_offchan.phase == Phase::Entering) return path;
        }
        int move = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_CHANNEL_SWITCH, false, ch.primary, ch.width, ch.center);
        return move ? move : path;
    }
    bool openedUnicast = false;
    void closeVisitRx() {
        if (openedUnicast) {
            mwx_set(sc, MT_WF_RFCR(0), MT_WF_RFCR_DROP_OTHER_UC);
            openedUnicast = false;
        }
    }
    void restore(uint32_t filter, uint8_t ch, bool dwell = false) {
        constexpr uint32_t bits = MT_WF_RFCR_DROP_OTHER_BSS |
            MT_WF_RFCR_DROP_A3_BSSID | MT_WF_RFCR_DROP_A3_MAC | MT_WF_RFCR_DROP_A2_BSSID |
            MT_WF_RFCR_DROP_MCAST | MT_WF_RFCR_DROP_BCAST | MT_WF_RFCR_DROP_MCAST_FILTERED;
        sc->sc_offchan_filter_bits |= filter & bits;
        openedUnicast = dwell && sc->sc_offchan.openUnicast && sc->sc_awdl_dev_active &&
            sc->sc_offchan.enabled && (filter & MT_WF_RFCR_DROP_OTHER_UC);
        const uint32_t visitBit = openedUnicast ? MT_WF_RFCR_DROP_OTHER_UC : 0;
        mwx_write(sc, MT_WF_RFCR(0), filter & ~(bits | visitBit));
        if (!sc->sc_awdl_dev_active || !sc->sc_offchan.enabled) mwx_offchan_release_filter(sc);
        mt7921_mac_set_timing(sc, ch);
    }
    void changed() {
        if (sc->sc_offchan.phase == Phase::Entering)
            ifq_set_oactive(&sc->sc_ic.ic_if.if_snd);
        if (sc->sc_offchan.phase == Phase::Recovery) {
            sc->sc_hard_reset = 1;
            if (!sc->sc_offchan_stop && !sc->sc_suspended && !sc->sc_sys_suspended)
                mwx_reset(sc);
            wakeup(&sc->sc_offchan);
        }
        mtkAwdlChannelChanged(sc->sc_awdl_controller);
        mwx_offchan_publish(sc);
    }
    void resume() {
        auto *ifp = &sc->sc_ic.ic_if;
        ifq_clr_oactive(&ifp->if_snd);
        mwx_start(ifp);
#ifdef __PRIVATE_SPI__
        if (ifp->iface) ifp->iface->signalOutputThread();
#endif
        wakeup(&sc->sc_offchan);
    }
};

static MwxOffchannel::Channel
mwx_offchan_resolve_channel(struct mwx_softc *sc, uint8_t primary, uint8_t desiredMhz,
                            bool requireNormalSwitch = true)
{
    const MwxOffchannel::Channel narrow{primary, CMD_CBW_20MHZ, primary};
    if ((requireNormalSwitch && !sc->sc_offchan.normalSwitch) ||
        primary < 36 || desiredMhz <= 20 || sc->sc_awdl_max_bw <= 20)
        return narrow;
    const uint8_t maxBw = desiredMhz < sc->sc_awdl_max_bw ? desiredMhz : sc->sc_awdl_max_bw;
    auto subchannelsValid = [&](uint8_t center, int edge) {
        constexpr int channelLimit = int(sizeof(sc->sc_ic.ic_channels) / sizeof(sc->sc_ic.ic_channels[0]));
        for (int sub = int(center) - edge; sub <= int(center) + edge; sub += 4) {
            if (sub < 36 || sub >= channelLimit)
                return false;
            const auto &ch = sc->sc_ic.ic_channels[sub];
            if (ch.ic_freq != 5000 + 5 * sub ||
                (ch.ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_PASSIVE)))
                return false;
        }
        return true;
    };
    if (maxBw >= 80) {
        const uint8_t center80 = primary == 149 ? 155 : primary == 44 ? 42 : 0;
        if (center80 && subchannelsValid(center80, 6))
            return {primary, CMD_CBW_80MHZ, center80};
    }
    if (maxBw >= 40) {
        const uint8_t center40 = primary == 149 ? 151 : primary == 44 ? 46 : 0;
        if (center40 && subchannelsValid(center40, 2))
            return {primary, CMD_CBW_40MHZ, center40};
    }
    return narrow;
}

static void
mwx_offchan_finish_bgscan(struct mwx_softc *sc)
{
    if (!sc->sc_offchan_bgscan) return;
    auto &ic = sc->sc_ic;
    const bool canScan = !sc->sc_detaching && !sc->sc_suspended && !sc->sc_resetting &&
        !sc->sc_stopping &&
        ic.ic_state == IEEE80211_S_RUN && sc->sc_ns_state == IEEE80211_S_RUN &&
        (ic.ic_flags & IEEE80211_F_BGSCAN);
    if (canScan) {
        // MT7922 firmware blocks MCU_CE_CMD_START_HW_SCAN (13s timeout, 0 off-home beacons)
        // while an active AP-role AWDL peer BSS (bss_idx=1) is installed on band 0.
        // Tear down WCID 14 / BSS 1 on-demand before starting HW scan (DEV_INFO stays active).
        int shutErr = 0;
        if (sc->sc_awdl_peer.bssMayExist || sc->sc_awdl_peer_busy)
            shutErr = mwx_awdl_peer_shutdown(sc, mwx_awdl_peer_radio_ready(sc), false, 6);
        const bool stillPending = sc->sc_offchan_bgscan;
        sc->sc_offchan_bgscan = false;
        // Re-check state and teardown precondition after peer shutdown (commandSleep releases the workloop gate).
        if (!shutErr && !sc->sc_awdl_peer.bssMayExist &&
            stillPending && !sc->sc_detaching && !sc->sc_suspended && !sc->sc_resetting &&
            !sc->sc_stopping &&
            ic.ic_state == IEEE80211_S_RUN && sc->sc_ns_state == IEEE80211_S_RUN &&
            (ic.ic_flags & IEEE80211_F_BGSCAN) && sc->sc_offchan.phase == Phase::Home &&
            !mt7921_mcu_hw_scan(sc, 1)) {
            sc->sc_flags |= MWX_FLAG_BGSCAN;
            return;
        }
        if (!stillPending) return;
    } else {
        sc->sc_offchan_bgscan = false;
    }
    const bool hadBgscan = (ic.ic_flags & IEEE80211_F_BGSCAN) != 0;
    ic.ic_flags &= ~(IEEE80211_F_BGSCAN | IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
    if (hadBgscan && ic.ic_wcl_scan_requested && ic.ic_event_handler) {
        ic.ic_wcl_scan_requested = false;
        ic.ic_event_handler(&ic, IEEE80211_EVT_SCAN_ABORTED, nullptr);
    }
}

static void
mwx_offchan_task(void *arg)
{
    auto *sc = static_cast<struct mwx_softc *>(arg);
    auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
    if (!ih || !ih->workloop) return;
    ih->workloop->runAction([](OSObject *, void *arg, void *, void *, void *) -> IOReturn {
        auto *sc = static_cast<struct mwx_softc *>(arg);
        auto *ih = static_cast<pci_intr_handle_t>(sc->sc_ih);
        MwxOffchannel::Visit visit{};
        if (ih->workloop->onThread()) return kIOReturnSuccess;
        if (sc->sc_offchan_bgscan) {
            mwx_offchan_finish_bgscan(sc);
            return kIOReturnSuccess;
        }
        if (!mwx_offchan_due(sc, visit)) return kIOReturnSuccess;
        auto &v = sc->sc_offchan;
        MwxOffchannel::Channel home{v.home, 0, v.home};
        mwx_node_chan_width(sc->sc_ic.ic_bss, &home.width, &home.center);
        const auto visitChannel = mwx_offchan_resolve_channel(sc, visit.channel, visit.widthMhz);
        MwxVisitRadio radio{sc};
        v.visit(radio, home, visit, visitChannel);
        if (!v.enabled) mwx_offchan_release_filter(sc);
        if (sc->sc_offchan_stop) {
            sc->sc_offchan_stop = false;
            mwx_stop(&sc->sc_ic.ic_if);
            if (sc->sc_offchan_suspend) {
                sc->sc_offchan_suspend = false;
                mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
                sc->sc_suspended = 1;
            } else if (sc->sc_offchan_restart) {
                (void)mwx_init(&sc->sc_ic.ic_if);
            }
            sc->sc_offchan_restart = false;
        }
        if (v.phase == Phase::Recovery) return kIOReturnSuccess;
        if (!sc->sc_awdl_want_dev && sc->sc_awdl_dev_active && !sc->sc_detaching && !sc->sc_suspended)
            (void)mwx_awdl_peer_shutdown(sc, true, true);
        mwx_offchan_finish_bgscan(sc);
        return kIOReturnSuccess;
    }, ih, sc);
}

void MtkMwx::serviceAwdlSlots(const uint8_t *slots, const MtkAwdl::VisitIntent *intent)
{
    auto *sc = com;
    if (!sc || (sc->sc_hwtype != MWX_HW_MT7922 && sc->sc_hwtype != MWX_HW_MT7921) ||
        !getMainWorkLoop()->inGate()) return;
    auto &v = sc->sc_offchan;
    v.disallowCh149 = !mwx_offchan_allowed(sc, 149);
    v.syncEnabled = slots != nullptr;
    v.setOwner(slots && intent && intent->hasOwner ? intent->ownerMac : nullptr);
    if (!slots || !v.enabled) intent = nullptr;
    const auto now = mwx_now_us();
    const bool wasAligned = v.alignedVisit;
    const bool wasBoosted = v.discoveryBoost;
    const bool hadPeer = v.peer.mask != 0;
    const auto prevMode = v.sessionMode;
    const bool prevAllowHomeData = v.allowHomeData;
    v.urgentChannel = intent && mwx_offchan_allowed(sc, intent->urgentChannel) ? intent->urgentChannel : 0;
    v.urgentUntil = intent ? intent->urgentUntil : 0;
    v.peer = intent ? intent->peer : MtkAwdl::VisitPeerWindow{};
    if (v.peer.mask && !mwx_offchan_allowed(sc, v.peer.channel)) v.peer = {};
    v.discoveryBoost = intent && intent->discoveryBoost;
    v.sessionMode = intent ? intent->sessionMode : MtkAwdl::SessionMode::Discovery;
    v.dataChannel = intent ? intent->dataChannel : 0;
    v.dataWidthMhz = intent ? intent->dataWidthMhz : 20;
    v.allowHomeData = intent ? intent->allowHomeData : true;
    v.minHomeGapMs = intent ? intent->minHomeGapMs : 100;
    v.suppressHomeBusyBlock = intent ? intent->suppressHomeBusyBlock : false;
    if (wasBoosted != v.discoveryBoost || hadPeer != (v.peer.mask != 0) ||
        prevMode != v.sessionMode || prevAllowHomeData != v.allowHomeData ||
        ((v.rx != sc->sc_offchan_published_rx || v.tx != sc->sc_offchan_published_tx) &&
         now - sc->sc_offchan_published_us >= 100000))
        mwx_offchan_publish(sc);
    if (!slots || !v.enabled) {
        v.urgentChannel = v.lastAwayChannel = 0;
        v.lastSweepBoosted = false;
        v.sessionMode = MtkAwdl::SessionMode::Discovery;
        v.dataChannel = 0;
        v.dataWidthMhz = 20;
        v.allowHomeData = true;
        v.minHomeGapMs = 100;
        v.suppressHomeBusyBlock = false;
        bzero(v.slots, sizeof(v.slots));
        mwx_offchan_cancel(sc);
        return;
    }
    if (v.sessionMode == MtkAwdl::SessionMode::HomeOnly ||
        v.sessionMode == MtkAwdl::SessionMode::HomeSession) {
        v.lastAwayData = 0;
        v.lastAwayChannel = 0;
        mwx_offchan_cancel(sc);
        return;
    }
    uint8_t eligible[sizeof(v.slots)];
    for (unsigned i = 0; i < sizeof(eligible); ++i)
        eligible[i] = MtkAwdl::visitSocialChannel(slots[i], v.twoGHz, !v.disallowCh149) &&
                      mwx_offchan_allowed(sc, slots[i]) ? slots[i] : 0;
    if (v.lastAwayChannel && !mwx_offchan_allowed(sc, v.lastAwayChannel)) v.lastAwayChannel = 0;
    const bool changed = memcmp(v.slots, eligible, sizeof(eligible)) != 0;
    if (changed) memcpy(v.slots, eligible, sizeof(v.slots));
    if (v.phase != Phase::Home) {
        if (!mwx_offchan_ready(sc, v.phase == Phase::Away)) mwx_offchan_cancel(sc);
        else if (!v.cancelled && v.phase != Phase::Leaving &&
                 (changed || wasAligned || v.peerAligned(now) || wasBoosted != v.discoveryBoost)) {
            const auto plan = v.plan(now);
            if (plan.channel != v.away) mwx_offchan_cancel(sc);
            else {
                const auto previousEnd = v.visitEnd;
                v.applyPlan(plan);
                if (v.visitEnd < previousEnd) wakeup(&v);
            }
        }
        return;
    }
    // Use the associated physical channel (even on DFS where sc_awdl_tx_channel == 0)
    // so off-channel visits can depart from and return to a DFS home channel.
    auto home = sc->sc_awdl_assoc_channel ? sc->sc_awdl_assoc_channel : sc->sc_awdl_tx_channel;
    if (home != v.home) {
        v.home = home;
        v.homeSince = now;
        v.infraWindowStartUS = v.infraBusyUntil = 0;
        v.infraWindowBytes = 0;
        v.consecutivePmFails = 0;
        mwx_offchan_publish(sc);
    }
    MwxOffchannel::Visit visit{};
    if (mwx_offchan_due(sc, visit))
        task_add(sc->sc_nswq, &sc->sc_offchan_task);
}
