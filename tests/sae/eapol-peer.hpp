extern "C" {
const uint8_t *peer_start(int suite, int ft, int h2e, int mixed, int pk, size_t *len);
size_t peer_sae(int, const uint8_t *, size_t, uint8_t *, size_t);
size_t peer_associate(const uint8_t *, size_t, uint8_t *, size_t);
size_t peer_next(uint8_t *, size_t);
int peer_response(uint8_t *, size_t);
void peer_rekey(void);
size_t peer_roam(const uint8_t *, size_t, uint8_t *, size_t);
size_t peer_reassoc(const uint8_t *, size_t, uint8_t *, size_t);
void peer_stop(void);
}

static void hostap_exchange(int suite, bool ft, bool h2e, bool mixed, bool pk = false) {
    ieee80211com ic = {};
    ieee80211_node ni = {};
    ic.ic_if.if_start = [](_ifnet *) {};
    ic.ic_opmode = IEEE80211_M_STA;
    ic.ic_bss = &ni;
    ic.ic_caps = IEEE80211_C_MFP;
    ic.ic_flags = IEEE80211_F_RSNON;
    ic.ic_rsnprotos = ni.ni_rsnprotos = IEEE80211_PROTO_RSN;
    ic.ic_rsnakms = IEEE80211_AKM_SAE | IEEE80211_AKM_FT_SAE;
    ic.ic_rsnciphers = IEEE80211_AES_CIPHERS;
    ic.ic_set_key = install;
    const uint8_t sta[] = {2,3,4,5,6,7};
    memcpy(ic.ic_myaddr, sta, 6);
    memcpy(ni.ni_bssid, "\2AP-01", 6);
    memcpy(ni.ni_macaddr, ni.ni_bssid, 6);
    ni.ni_esslen = pk ? 11 : 7;
    memcpy(ni.ni_essid, pk ? "SAE-PK test" : "FT-Test", ni.ni_esslen);
    const char *password = pk ? "r6cr-6ksa-56og" : "sae-driver-test";
    ic.ic_sae_password_len = strlen(password);
    memcpy(ic.ic_sae_password, password, ic.ic_sae_password_len);

    size_t n;
    auto *ap = peer_start(suite, ft, h2e, mixed, pk, &n);
    assert(ap && n);
    Bytes ies(ap, ap+n);
    for (size_t i = 0; i < n; i += 2+ies[i+1]) {
        auto *ie = ies.data() + i;
        assert(i+2 <= n && i+2+ie[1] <= n);
        if (ie[0] == 48) ni.ni_rsnie = ie;
        if (ie[0] == 244) memcpy(ni.ni_rsnxe, ie, 2+ie[1]);
        if (ie[0] == 54) {
            ni.ni_has_mde = true;
            ni.ni_mdid = LE_READ_2(ie+2);
            ni.ni_ft_cap_policy = ie[4];
        }
    }
    assert(ni.ni_rsnie && ni.ni_has_mde == ft);
    assert(((ni.ni_rsnxe[2] & 0x20) != 0) == h2e);
    assert(((ni.ni_rsnxe[2] & 0x40) != 0) == pk);
    if (mixed && (suite & 1)) {
        // WCL has narrowed the AKM to SAE, but retained the profile type.
        ic.ic_wcl_personal_transition = true;
    } else if (mixed) {
        ic.ic_rsnakms |= IEEE80211_AKM_PSK | IEEE80211_AKM_SHA256_PSK;
        ic.ic_flags |= IEEE80211_F_PSK;
    }
    ieee80211_rsnparams r = {};
    assert(!ieee80211_parse_rsn(&ic, ni.ni_rsnie, &r));
    ni.ni_rsncaps = r.rsn_caps;
    ni.ni_rsngroupcipher = r.rsn_groupcipher;
    ni.ni_rsngroupmgmtcipher = r.rsn_groupmgmtcipher;
    ni.ni_rsnciphers = r.rsn_ciphers;
    ni.ni_rsnakms = r.rsn_akms;
    ieee80211_choose_rsnparams(&ic);
    assert(ni.ni_rsnakms == (ft ? IEEE80211_AKM_FT_SAE : IEEE80211_AKM_SAE));
    ic.ic_state = IEEE80211_S_AUTH;
    ic.ic_mgt_timer = 5;
    mwx_mgmt_retry retry = {};
    assert(!ieee80211_sae_auth_start(&ic, &ni));
    uint8_t req[1024], resp[2048];
    Packet rx{Bytes(32)};
    memcpy(rx.bytes.data()+10, ni.ni_bssid, 6);
    const int group = 19 + suite % 3;
    for (int rejected = 19; rejected < group; ++rejected) {
        LE_WRITE_2(rx.bytes.data()+30, rejected);
        ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, IEEE80211_SAE_GROUP_REJECTED);
    }
    assert(ni.ni_sae->group == group);
    for (int seq = 1; seq <= 2; ++seq) {
        auto *m = seq == 1 ? ieee80211_sae_build_commit(&ic, &ni) : ieee80211_sae_build_confirm(&ic, &ni);
        const int status = seq == 2 ? 0 : pk ? 127 : h2e ? 126 : 0;
        assert(m && LE_READ_2(m->bytes.data()+2) == seq && LE_READ_2(m->bytes.data()+4) == status);
        if (suite == 0) {
            // Discard the first transmission at both stages. A retry of
            // Confirm increments its counter, a retry of Commit keeps the scalar.
            assert(retry.next(&ic, 1) == mwx_mgmt_retry::Wait);
            assert(retry.next(&ic, 1) == mwx_mgmt_retry::Send && retry.seq == seq);
            auto *replacement = retry.seq == 1 ? ieee80211_sae_build_commit(&ic, &ni) :
                ieee80211_sae_build_confirm(&ic, &ni);
            assert(replacement);
            if (seq == 1) assert(m->bytes == replacement->bytes);
            else assert(LE_READ_2(replacement->bytes.data()+6) == 2);
            delete m;
            m = replacement;
        }
        size_t body = peer_sae(seq, m->bytes.data()+6, m->bytes.size()-6, resp, sizeof(resp));
        delete m;
        rx.bytes.resize(30);
        rx.bytes.insert(rx.bytes.end(), resp, resp + body);
        ieee80211_sae_rx_auth(&ic, &rx, &ni, seq, status);
    }
    assert(ni.ni_sae->state == SAE_STATE_ACCEPTED && ni.ni_sae_pk == pk);
    assert(ic.ic_state == IEEE80211_S_ASSOC && (ni.ni_flags & IEEE80211_NODE_PMK));
    auto *p = ieee80211_add_rsn(req, &ic, &ni);
    // One pairwise cipher, one AKM. The station's profile determines MFPR.
    assert((LE_READ_2(req+20) & 0xc0) == (mixed ? 0x80 : 0xc0));
    assert(ni.ni_flags & IEEE80211_NODE_MFP);
    if (ft) p = ieee80211_ft_add_request(&ic, &ni, p, req);
    p = ieee80211_add_rsnxe(p, &ni);
    const auto len = peer_associate(req, p-req, resp, sizeof(resp));
    Bytes assoc(resp, resp + len);
    ieee80211_assoc_begin(&ic, &ni);
    auto associated = [&] {
        if (ft) assert(ieee80211_ft_assoc_response(&ic, &ni, assoc.data(), len, false));
        ni.ni_rsn_supp_state = RSNA_SUPP_PTKSTART;
        ic.ic_assoc_wait.phase = ieee80211_assoc_wait::Accepted;
        ic.ic_state = IEEE80211_S_RUN;
        ieee80211_assoc_run(&ic);
        assert(!ic.ic_assoc_wait.m1);
    };
    const bool early = getenv("HOSTAP_EARLY_M1") != nullptr;
    if (!early) associated();
    set_count = starts = 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 2) peer_rekey();
        auto count = peer_next(resp, sizeof(resp));
        Bytes packet(14);
        memcpy(packet.data(), sta, 6);
        memcpy(packet.data()+6, ni.ni_bssid, 6);
        packet[12] = 0x88; packet[13] = 0x8e;
        packet.insert(packet.end(), resp, resp+count);
        tx.clear();
        ieee80211_eapol_key_input(&ic, new Packet{packet}, &ni);
        if (i == 0 && early) {
            assert(tx.empty() && ic.ic_assoc_wait.m1 && !set_count && !ic.link);
            associated();
        }
        assert(ic.ic_transition.get(ni.ni_essid, ni.ni_esslen) == (mixed && i ? (pk ? 3 : 1) : 0));
        assert(tx.size() >= 14+sizeof(ieee80211_eapol_key));
        int result = peer_response(tx.data()+14, tx.size()-14);
        assert(!starts && (i == 0 ? !result : result));
        assert(set_count == (i == 0 ? 0 : i == 1 ? 3 : 5));
    }
    assert(ic.link && ni.ni_port_valid && (ni.ni_flags & IEEE80211_NODE_RXMGMTPROT));
    if (ft) {
        ic.ic_ft.phase = FT_CONNECTED;
        memcpy(ic.ic_ft.previous, ni.ni_bssid, 6);
        const uint8_t target[6] = {2,'A','P','-','0','2'};
        assert(ieee80211_ft_prepare_rejoin(&ic, ni.ni_essid, ni.ni_esslen, target,
            ic.ic_sae_password, ic.ic_sae_password_len, nullptr, 0));
        assert(ic.ic_ft.phase == FT_ROAM_PENDING);
        memcpy(ni.ni_bssid, target, 6);
        memcpy(ni.ni_macaddr, ni.ni_bssid, 6);
        ni.ni_port_valid = 0;
        ic.link = false;
        ni.ni_pairwise_key = {};
        memset(&ic.ic_nw_keys, 0, sizeof(ic.ic_nw_keys));
        ni.ni_rsnakms = r.rsn_akms;
        ni.ni_rsnciphers = r.rsn_ciphers;
        ieee80211_choose_rsnparams(&ic);
        assert(!ni.ni_personal_transition && ni.ni_sae_pk_required == (pk && mixed));
        assert(!ieee80211_sae_auth_start(&ic, &ni) && ic.ic_ft.phase == FT_AUTHENTICATING);
        auto *auth = ieee80211_ft_build_auth(&ic, &ni);
        assert(auth);
        if (suite == 0) {
            ic.ic_state = IEEE80211_S_AUTH;
            assert(retry.next(&ic, 2) == mwx_mgmt_retry::Wait);
            assert(retry.next(&ic, 2) == mwx_mgmt_retry::Send && retry.seq == 1);
            auto *replacement = ieee80211_ft_build_auth(&ic, &ni);
            assert(replacement && replacement->bytes == auth->bytes);
            delete auth;
            auth = replacement;
        }
        const size_t authLen = peer_roam(auth->bytes.data(), auth->bytes.size(), resp, sizeof(resp));
        delete auth;
        ieee80211_ft_rx_auth(&ic, &ni, resp, authLen, 0);
        assert(ic.ic_ft.phase == FT_REASSOCIATING);
        if (suite == 0) {
            assert(retry.next(&ic, 2) == mwx_mgmt_retry::Wait);
            assert(retry.next(&ic, 2) == mwx_mgmt_retry::Send &&
                retry.type == IEEE80211_FC0_SUBTYPE_REASSOC_REQ);
        }
        p = ieee80211_add_rsn(req, &ic, &ni);
        // A protected Transition Disable in the initial M3 applies now.
        assert((LE_READ_2(req+20) & 0xc0) == 0xc0);
        p = ieee80211_ft_add_request(&ic, &ni, p, req);
        p = ieee80211_add_rsnxe(p, &ni);
        const auto reassocLen = peer_reassoc(req, p-req, resp, sizeof(resp));
        assert(ieee80211_ft_assoc_response(&ic, &ni, resp, reassocLen, true));
        assert(!ieee80211_ft_install_keys(&ic, &ni));
        assert(ic.link && ni.ni_port_valid && set_count == 8);
    }
    ieee80211_sae_free(&ni);
    peer_stop();
}
