// Poll TID 7 negotiation on the home channel. Defer firmware commands
// to the serialized BA worker because they may sleep.
static void
mwx_llw_ba_poll(struct mwx_softc *sc, uint64_t now, bool onPeerChan)
{
    auto &peer = sc->sc_awdl_peer;
    auto &llw = peer.llw;
    auto &tx = llw.tx;
    auto &stats = sc->sc_awdl_completions.llwBa;
    if (!llw.lastUS || now<llw.lastUS || sc->sc_hwtype != MWX_HW_MT7922) return;
    if (tx.expired(now)) {
        ++stats.timeout;
        llw.fail(true,true);
    }
    if (now-llw.lastUS >= 3000000) {
        if (tx.active() || tx.requested()) llw.fail(true,false);
        if (!llw.cleanup() && !tx.sendDelba && !tx.inFlight) {
            llw = {};
            return;
        }
    }
    if (!onPeerChan || sc->sc_offchan.phase!=Phase::Home ||
        sc->sc_awdl_peer_busy || sc->sc_resetting || sc->sc_stopping || sc->sc_detaching ||
        sc->sc_suspended || !mwx_awdl_peer_radio_ready(sc) || mwx_awdl_retry_pending(sc) ||
        (sc->sc_flags & (MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN))) return;
    if (llw.cleanup() || tx.holdData()) {
        if (!tx.inFlight && now>=llw.serviceUS)
            task_add(sc->sc_nswq,&sc->sc_awdl_ba_task);
        return;
    }
    if (!tx.sendDelba && !llw.ready(now)) return;
    if (!mwx_tx_has_room(sc,8) || sc->sc_ic.ic_state!=IEEE80211_S_RUN || !sc->sc_ic.ic_bss) return;
    auto *node = sc->sc_ic.ic_bss;
    if (tx.sendDelba) {
        uint8_t frame[MtkAwdl::baDelbaLength];
        MtkAwdl::buildDelba(frame,sc->sc_awdl_mac,peer.mac,7);
        tx.sendDelba = false;
        const int error = mwx_awdl_ba_send(sc,node,frame,sizeof(frame));
        if (error) { ++stats.failed; stats.lastError=error; }
        else ++stats.delTx;
        return;
    }
    if (!sc->sc_awdl_ba_enabled || llw.channel!=sc->sc_awdl_tx_channel || peer.ba.requested() || sc->sc_awdl_tx_channel<36 ||
        sc->sc_awdl_tx_channel!=sc->sc_awdl_assoc_channel ||
        sc->sc_awdl_completions.dataInFlight>8 || sc->sc_offchan_bgscan) return;
    // LLW cycles through 0x81..0xff. TID 0 can reuse these tokens, so
    // response matching also checks the TID.
    stats.token = uint8_t(0x80 | ((stats.token & 127) % 127 + 1));
    llw.begin(stats.token,now);
    stats.ssn = tx.ssn;
    uint8_t frame[MtkAwdl::baRequestLength];
    MtkAwdl::buildBaRequest(frame,sc->sc_awdl_mac,peer.mac,tx.token,tx.ssn,false,7);
    const int error = mwx_awdl_ba_send(sc,node,frame,sizeof(frame));
    if (error) {
        ++stats.failed;
        stats.lastError=error;
        llw.fail(false,true);
    } else ++stats.sent;
}

static void
mwx_llw_ba_service(struct mwx_softc *sc, MwxAwdlPeerFirmware &firmware)
{
    auto &peer = sc->sc_awdl_peer;
    auto &llw = peer.llw;
    auto &tx = llw.tx;
    if ((!tx.holdData() && !llw.cleanup()) || tx.inFlight || !peer.active ||
        sc->sc_offchan.phase!=Phase::Home || sc->sc_resetting || sc->sc_detaching ||
        sc->sc_stopping || !mwx_awdl_peer_radio_ready(sc) || mwx_awdl_retry_pending(sc) ||
        mwx_now_us()<llw.serviceUS) return;
    auto &stats = sc->sc_awdl_completions.llwBa;
    const auto channel = sc->sc_awdl_tx_channel;
    if (tx.holdData()) {
        if (tx.expired(mwx_now_us()) || !firmware.canInstall(channel) ||
            channel!=llw.channel || channel!=sc->sc_awdl_assoc_channel) return;
        tx.firmwareMayExist=true;
        const auto error = firmware.programBa(tx,true,channel);
        // Recheck the agreement after the MCU wait releases the gate. The peer may have sent DELBA.
        if (!error && peer.active && mwx_now_us()<tx.deadlineUS && sc->sc_offchan.phase==Phase::Home &&
            channel==sc->sc_awdl_tx_channel && firmware.canInstall(channel) && tx.activate(0)) {
            ++stats.activated;
            stats.window=tx.window;
            return;
        }
        ++stats.failed;
        stats.lastError=error ? error : ECANCELED;
        if (tx.requested()) llw.fail(true,false);
        llw.serviceUS=mwx_now_us()+500000;
        return;
    }
    const auto error = firmware.clearBa(tx);
    if (error) {
        ++stats.failed;
        stats.lastError=error;
        // Avoid unbounded MCU retries on a shared WCID. Remain non-QoS
        // until slot removal, which retries cleanup before reusing the WCID.
        llw.serviceUS=~uint64_t(0);
    }
}
