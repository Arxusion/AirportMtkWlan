static Bytes receive() {
    uint16_t n;
    assert(fread(&n, 2, 1, stdin) == 1 && n <= 2048);
    Bytes v(n);
    assert(fread(v.data(), 1, n, stdin) == n);
    return v;
}

#include "eapol-cases.hpp"

static void transition_profiles() {
    ieee80211_transition_policy policy = {};
    uint8_t ssid[33] = {};
    assert(!policy.remember(ssid, 0, 1) && !policy.remember(ssid, 33, 1));
    assert(policy.remember(ssid, 32, 0xfc) && !policy.count);
    for (unsigned i = 0; i < 64; ++i) {
        ssid[31] = i;
        assert(policy.remember(ssid, 32, 1) && !policy.get(ssid, 31));
    }
    ssid[31] = 64;
    assert(!policy.remember(ssid, 32, 1) && !policy.get(ssid, 32));
    ssid[31] = 0;
    assert(policy.get(ssid, 32) == 1 && policy.remember(ssid, 32, 2));
    assert(policy.remember(ssid, 32, 1) && policy.get(ssid, 32) == 3 && policy.count == 64);
    ssid[31] = 1;
    assert(policy.get(ssid, 32) == 1);
}

static void retransmissions() {
    ieee80211com ic = {};
    ieee80211_node ni = {};
    ieee80211_sae sae = {};
    mwx_mgmt_retry retry = {}, other = {};
    ic.ic_bss = &ni;
    ic.ic_opmode = IEEE80211_M_STA;
    ic.ic_mgt_timer = 5;
    ic.ic_state = IEEE80211_S_AUTH;
    ni.ni_rsnakms = IEEE80211_AKM_SAE;
    ni.ni_sae = &sae;
    using R = mwx_mgmt_retry;
    sae.group = 19;
    sae.state = SAE_STATE_COMMITTED;
    assert(retry.next(&ic, 1) == R::Wait && retry.next(&ic, 1) == R::Send && retry.seq == 1);
    assert(other.next(&ic, 1) == R::Wait);
    sae.group = 20;
    assert(retry.next(&ic, 1) == R::Wait && !retry.attempts);
    sae.state = SAE_STATE_CONFIRMED;
    assert(retry.next(&ic, 1) == R::Wait);
    for (unsigned i = 1; i <= 3; ++i)
        assert(retry.next(&ic, 1) == R::Send && retry.seq == 2 && retry.attempts == i);
    assert(retry.next(&ic, 1) == R::Exhausted);
    sae.state = SAE_STATE_ACCEPTED;
    assert(retry.next(&ic, 1) == R::Wait && !retry.active);
    ni.ni_sae = nullptr;
    ni.ni_rsnakms = IEEE80211_AKM_FT_SAE;
    ic.ic_ft.phase = FT_AUTHENTICATING;
    assert(retry.next(&ic, 1) == R::Wait && retry.next(&ic, 1) == R::Send && retry.seq == 1);
    ic.ic_state = IEEE80211_S_ASSOC;
    ic.ic_ft.phase = FT_REASSOCIATING;
    assert(retry.next(&ic, 1) == R::Wait && retry.next(&ic, 1) == R::Send);
    assert(retry.type == IEEE80211_FC0_SUBTYPE_REASSOC_REQ && retry.seq == 0);
    assert(retry.next(&ic, 2) == R::Wait);
    ni.ni_bssid[5]++;
    assert(retry.next(&ic, 2) == R::Wait);
    ic.ic_ft.phase = FT_INITIAL_ASSOC;
    assert(retry.next(&ic, 2) == R::Wait && retry.next(&ic, 2) == R::Send);
    assert(retry.type == IEEE80211_FC0_SUBTYPE_ASSOC_REQ);
    ic.ic_auth_comeback_pending = true;
    assert(retry.next(&ic, 2) == R::Wait && !retry.active);
    ic.ic_auth_comeback_pending = false;
    ic.ic_assoc_wait.phase = ieee80211_assoc_wait::Comeback;
    assert(retry.next(&ic, 2) == R::Wait && !retry.active);
    ic.ic_assoc_wait.phase = ieee80211_assoc_wait::Accepted;
    assert(retry.next(&ic, 2) == R::Wait && !retry.active);
}

static void comeback() {
    // Unknown IEs surrounding a 1000 TU Association Comeback Time.
    const uint8_t ies[] = {1,1,2,56,5,3,0xe8,3,0,0,221,1,3};
    auto tu = [](const Bytes &b) { return ieee80211_assoc_comeback_tu(b.data(), b.data()+b.size()); };
    assert(tu({56,5,3,1,0,0,0}) == 1);
    assert(tu({56,5,3,125,0,0,0}) == 125);
    assert(tu({56,5,3,0,0,0,0}) == 0);
    assert(tu({56,5,3,255,255,255,255}) == 0);
    assert(tu({56,5,1,1,0,0,0}) == 0);
    assert(tu({56,4,3,1,0,0}) == 0);
    assert(tu({56,5,3,1,0,0,0,56,5,3,1,0,0,0}) == 0);
    for (size_t n = 0; n < sizeof(ies); ++n)
        assert(ieee80211_assoc_comeback_tu(ies, ies+n) == (n == 10 ? 1000 : 0));
    assert(tu({56,5,3,0x11,0x13,0,0}) == 4881);
    assert(tu({56,5,3,0x12,0x13,0,0}) == 0);
    for (unsigned which = 0; which < 12; ++which) {
        ieee80211com ic = {};
        ieee80211_node ni = {};
        ic.ic_bss = &ni;
        ni.ni_flags = IEEE80211_NODE_MFP;
        ni.ni_rsnakms = IEEE80211_AKM_SAE;
        ic.ic_opmode = IEEE80211_M_STA;
        ic.ic_if.if_flags = IFF_RUNNING;
        ic.ic_state = IEEE80211_S_ASSOC;
        ieee80211_assoc_begin(&ic, &ni);
        auto defer = [&] { return ieee80211_assoc_comeback(&ic, &ni, ies, ies+sizeof(ies)); };
        ni.ni_flags = 0;
        assert(!defer());
        ni.ni_flags = IEEE80211_NODE_MFP;
        timerFails = true;
        assert(!defer() && ic.ic_assoc_wait.phase == ieee80211_assoc_wait::Requested);
        timerFails = false;
        sends = sendResult = 0;
        ic.ic_assoc_wait.m1 = new Packet{Bytes(110)};
        assert(defer() && !ic.ic_assoc_wait.m1 && !sends && assocTimer.ms == 1026);
        assert(ic.ic_assoc_wait.phase == ieee80211_assoc_wait::Comeback && !defer());
        switch (which) {
        case 0: break;
        case 1: ieee80211_assoc_cancel(&ic); assert(!assocTimer.ms); break;
        case 2: ++ni.ni_bssid[5]; break;
        case 3: ++ic.ic_myaddr[5]; break;
        case 4: ic.ic_state = IEEE80211_S_SCAN; break;
        case 5: ic.ic_if.if_flags = 0; break;
        case 6: ic.ic_bss = nullptr; break;
        case 7: ni.ni_rsnakms = IEEE80211_AKM_PSK; break;
        case 8: sendResult = ENOMEM; break;
        case 9: ieee80211_assoc_cancel(&ic); ieee80211_assoc_begin(&ic, &ni); break;
        case 10: ic.ic_wcl_join_requested = false; break;
        case 11: ni.ni_flags &= ~IEEE80211_NODE_MFP; break;
        }
        assocTimer.fn(assocTimer.arg);
        assocTimer.fn(assocTimer.arg);
        assert(ic.ic_assoc_wait.phase != ieee80211_assoc_wait::Comeback && sends == int(which==0 || which==8));
        if (sends) assert(ic.ic_assoc_wait.phase == ieee80211_assoc_wait::Retrying && !defer());
        else assert(ic.ic_mgt_timer == 0);
        if (which == 8) assert(ic.ic_mgt_timer == 1 && ic.ic_if.if_timer == 1);
        ieee80211_assoc_cancel(&ic);
    }
}

static void association_responses() {
    // A real management header, capability/status/AID, then a 125 TU TIE.
    // Exercise the refusal path including the actual WCL candidate list.
    static int reports, scans;
    static uint16_t last;
    const uint8_t peer[] = {2,1,2,3,4,5}, other[] = {2,1,2,3,4,6};
    using Wait = ieee80211_assoc_wait;
    for (unsigned path = 0; path < 12; ++path) {
        ieee80211com ic = {};
        ieee80211_node ni = {};
        ic.ic_bss = &ni;
        ic.ic_if.if_flags = IFF_RUNNING;
        ic.ic_state = IEEE80211_S_ASSOC;
        ic.ic_opmode = IEEE80211_M_STA;
        ic.ic_myaddr[0] = 4;
        ni.ni_flags = IEEE80211_NODE_MFP;
        IEEE80211_ADDR_COPY(ni.ni_bssid, peer);
        IEEE80211_ADDR_COPY(ic.ic_des_bssid, peer);
        auto &list = ic.ic_wcl_candidates;
        list.append(peer, 36);
        if (path >= 8) list.append(other, 6);
        assert(list.select(peer));
        ic.ic_event_handler = [](ieee80211com *, int type, void *arg) {
            assert(type == IEEE80211_EVT_STA_ASSOC_DONE);
            auto *result = static_cast<ieee80211_wcl_assoc_result *>(arg);
            assert(result->auth == ieee80211_wcl_assoc_result::Auth::Succeeded);
            last = result->status;
            ++reports;
        };
        ic.ic_newstate = [](ieee80211com *, int state, int) {
            assert(state == IEEE80211_S_SCAN);
            ++scans;
            return 0;
        };
        sends = sendResult = reports = scans = acceptedHeaders = 0;
        ieee80211_assoc_begin(&ic, &ni);
        Packet frame{Bytes(sizeof(ieee80211_frame))};
        auto *wh = mtod(&frame, ieee80211_frame *);
        IEEE80211_ADDR_COPY(wh->i_addr1, ic.ic_myaddr);
        IEEE80211_ADDR_COPY(wh->i_addr2, peer);
        IEEE80211_ADDR_COPY(wh->i_addr3, peer);
        auto &b = frame.bytes;
        b.insert(b.end(), {1,0,30,0,0,0,56,5,3,125,0,0,0});
        auto receive = [&] { ieee80211_recv_assoc_resp(&ic, &frame, &ni, path == 4); };
        if (path == 1) b.pop_back();
        if (path == 2) b.resize(30);
        if (path == 3) b[26] = IEEE80211_STATUS_IE_INVALID;
        if (path == 5) b[10] ^= 2;  // wrong transmitter
        if (path == 6) b.resize(29); // short AID
        if (path == 7) timerFails = true;
        if (path == 8) assert(list.select(other));
        if (path == 11) ic.ic_wcl_join_requested = false;
        receive();
        timerFails = false;
        if (path == 5 || path == 6 || path == 8 || path == 11) {
            assert(!reports && !scans && ic.ic_assoc_wait.phase == Wait::Requested);
        } else if (path == 0 || path == 9 || path == 10) {
            assert(!reports && !scans && !list.rejected && !sends && assocTimer.ms == 130);
            assert(ic.ic_assoc_wait.phase == Wait::Comeback && !ic.ic_stats.is_rx_auth_fail);
            receive();
            if (path == 10) assert(list.select(other));
            assocTimer.fn(assocTimer.arg);
            assert(!reports && !scans && !list.rejected && sends == (path != 10));
            if (path == 0) {
                b[26] = 0;
                receive();
                assert(acceptedHeaders == 1 && !reports && !scans);
            } else if (path == 9) {
                receive(); // a second refusal exhausts just this candidate
                assert(!reports && scans == 1 && list.rejected == 1 && list.select(other));
            }
        } else {
            assert(reports == 1 && last == b[26] && !sends && !scans);
            assert(ic.ic_stats.is_rx_auth_fail == 1 && ic.ic_assoc_wait.phase == Wait::Idle);
        }
        ieee80211_assoc_cancel(&ic);
    }
}

static void node_lifetime() {
    ieee80211com ic = {};
    ieee80211_node src = {}, dst = {};
    ic.ic_ft.phase = FT_ROAM_PENDING;
    const uint8_t tlv[] = {48,2,1,0,244,1,32};
    assert(!ieee80211_save_ie(tlv, &src.ni_rsnie));
    assert(!ieee80211_save_ie_tlv(tlv, &src.ni_rsnie_tlv, &src.ni_rsnie_tlv_len, sizeof(tlv)));
    src.ni_sa_query_to = calloc(1,1);
    src.ni_sae = (ieee80211_sae *)calloc(1, sizeof(ieee80211_sae));
    src.ni_port_valid = src.ni_replaycnt_ok = src.ni_sa_query_count = 1;
    src.ni_pairwise_key.k_flags = IEEE80211_KEY_SWCRYPTO;
    src.ni_flags = IEEE80211_NODE_HT | IEEE80211_NODE_MFP | IEEE80211_NODE_PMK |
        IEEE80211_NODE_SA_QUERY | IEEE80211_NODE_TXRXPROT;
    src.ni_sae_pk = true;
    memset(&src.ni_ptk, 0x55, sizeof(src.ni_ptk));
    memset(src.ni_pmk, 0x44, sizeof(src.ni_pmk));
    dst.ni_unref_arg = calloc(1,1);
    dst.ni_sa_query_to = calloc(1,1);
    ieee80211_node_copy(&ic, &dst, &src);
    assert(!dst.ni_unref_arg && !dst.ni_sa_query_to && !dst.ni_sae && !dst.ni_sae_pk);
    assert(!dst.ni_sa_query_count && !dst.ni_replaycnt_ok && !dst.ni_port_valid);
    assert(dst.ni_flags == IEEE80211_NODE_HT && !dst.ni_pairwise_key.k_flags);
    const uint8_t zero[sizeof(src.ni_ptk)] = {};
    assert(!memcmp(&dst.ni_ptk, zero, sizeof(dst.ni_ptk)));
    assert(!memcmp(dst.ni_pmk, zero, 32) && src.ni_pmk[0] == 0x44);
    assert(dst.ni_rsnie != src.ni_rsnie && !memcmp(dst.ni_rsnie, tlv, 4));
    assert(dst.ni_rsnie_tlv != src.ni_rsnie_tlv && !memcmp(dst.ni_rsnie_tlv, tlv, sizeof(tlv)));
    assert(!ieee80211_save_ie_tlv(nullptr, &dst.ni_rsnie_tlv, &dst.ni_rsnie_tlv_len, 0));
    assert(!dst.ni_rsnie_tlv && !dst.ni_rsnie_tlv_len);
    ieee80211_node_cleanup(&ic, &src);
    ieee80211_node_cleanup(&ic, &src);
    assert(!memcmp(src.ni_pmk, zero, 32) && !src.ni_port_valid && !src.ni_pairwise_key.k_flags);
    assert(!memcmp(dst.ni_rsnie, tlv, 4) && ic.ic_ft.phase == FT_ROAM_PENDING);
    ieee80211_node_cleanup(&ic, &dst);
}

static void transition(unsigned test) {
    Bytes ap = receive(), initial = receive(), root = receive(), r0name = receive();
    Bytes r1 = receive(), first = receive(), m3 = receive(), m2 = receive();
    Bytes auth = receive(), authResp = receive(), target = receive(), second = receive();
    Bytes ptk = receive(), req = receive(), resp = receive(), badWrap = receive();
    Bytes gtk = receive(), igtk = receive();
    ieee80211com ic = {};
    ieee80211_node ni = {};
    auto &ft = ic.ic_ft;
    ic.ic_bss = &ni;
    ic.ic_caps = IEEE80211_C_MFP;
    ic.ic_flags = IEEE80211_F_RSNON | IEEE80211_F_PSK;
    ic.ic_rsnprotos = ni.ni_rsnprotos = IEEE80211_PROTO_RSN;
    ic.ic_rsnakms = IEEE80211_AKM_SAE | IEEE80211_AKM_FT_SAE | IEEE80211_AKM_PSK;
    ic.ic_rsnciphers = IEEE80211_AES_CIPHERS | IEEE80211_CIPHER_TKIP;
    ic.ic_rsngroupmgmtcipher = IEEE80211_CIPHER_BIP;
    ic.ic_set_key = install;
    const uint8_t sta[] = {2,3,4,5,6,7};
    memcpy(ic.ic_myaddr, sta, 6);
    memcpy(ni.ni_bssid, "\2AP-01", 6);
    memcpy(ni.ni_essid, "FT-Test", 7);
    ni.ni_esslen = 7;
    ni.ni_mdid = 0x4523;
    ni.ni_ft_cap_policy = 1;
    ni.ni_rsnie = ap.data();
    memcpy(ni.ni_rsnxe, "\xf4\x01\x20", 3);
    ieee80211_rsnparams r = {};
    Bytes invalid = ap;
    invalid[invalid.size() - 8] = IEEE80211_RSNCAP_MFPR;
    assert(ieee80211_parse_rsn(&ic, invalid.data(), &r) == IEEE80211_STATUS_IE_INVALID);
    invalid = ap;
    invalid[1]--;  // partial group management cipher
    assert(ieee80211_parse_rsn(&ic, invalid.data(), &r) == IEEE80211_STATUS_IE_INVALID);
    invalid = ap;
    invalid.back() = 4;  // data CCMP is not a management cipher
    assert(ieee80211_parse_rsn(&ic, invalid.data(), &r) == IEEE80211_STATUS_BAD_GROUP_CIPHER);
    assert(!ieee80211_parse_rsn(&ic, ap.data(), &r));
    assert(r.rsn_akms == ic.ic_rsnakms && r.rsn_nciphers == 1 && r.rsn_nakms == 3);
    ni.ni_rsncaps = r.rsn_caps;
    ni.ni_rsngroupcipher = r.rsn_groupcipher;
    ni.ni_rsngroupmgmtcipher = r.rsn_groupmgmtcipher;
    for (bool md : {false,true}) {
        ni.ni_has_mde = md;
        ni.ni_rsnciphers = r.rsn_ciphers;
        ni.ni_rsnakms = r.rsn_akms;
        ieee80211_choose_rsnparams(&ic);
        assert(ni.ni_rsnakms == (md ? IEEE80211_AKM_FT_SAE : IEEE80211_AKM_SAE));
        assert(ni.ni_rsncipher == r.rsn_ciphers && ni.ni_flags & IEEE80211_NODE_MFP);
        assert(ni.ni_rsngroupmgmtcipher == r.rsn_groupmgmtcipher);
        assert(ic.ic_rsngroupmgmtcipher == r.rsn_groupmgmtcipher);
    }
    draw(ic.ic_sae_password, 16);
    ic.ic_sae_password_len = 16;
    assert(ieee80211_sae_auth_start(&ic, &ni) == 0 && ft.phase == FT_INITIAL_ASSOC);
    ieee80211_sae_free(&ni);
    /* Inject the verified SAE PMK at the boundary between SAE and FT. */
    ni.ni_flags |= IEEE80211_NODE_PMK | IEEE80211_NODE_PMKID;
    draw(ni.ni_pmk, 32);
    memset(ni.ni_pmkid, 0xab, 16);
    uint8_t buf[512] = {};
    uint8_t *p = ieee80211_add_rsn(buf, &ic, &ni);
    assert(ieee80211_ft_add_request(&ic, &ni, p, buf) == p + 5);
    assert(!memcmp(p, initial.data(), 5));
    for (size_t n = 0; n < initial.size(); ++n)
        assert(!ieee80211_ft_assoc_response(&ic, &ni, initial.data(), n, false));
    assert(ieee80211_ft_assoc_response(&ic, &ni, initial.data(), initial.size(), false));
    assert(ft.phase == FT_FOUR_WAY && !memcmp(ft.pmk_r0, root.data(), 32));
    assert(!memcmp(ft.r0_name, r0name.data(), 16) && !memcmp(ni.ni_pmk, r1.data(), 32));
    assert(!memcmp(ni.ni_pmkid, first.data(), 16));
    int len = write_m2(&ic, &ni, buf);
    assert(size_t(len) == m2.size() && !memcmp(buf, m2.data(), m2.size()));
    auto validM3 = [&]() {
        return ieee80211_ft_verify_m3(&ic, &ni, m3.data(), initial.data(), initial.data() + 5);
    };
    assert(validM3());
    for (auto *ie : {&m3, &initial}) {
        for (size_t i = 0; i < ie->size(); ++i) {
            if (i == 1 || (ie == &initial && i == 6)) continue; // outer lengths checked by the IE walker
            (*ie)[i] ^= 1;
            assert(!validM3());
            (*ie)[i] ^= 1;
        }
    }
    assert(validM3());
    handshake(ic, ni, false);
    handshake(ic, ni, true);
    ft.phase = FT_CONNECTED;
    memcpy(ft.previous, ni.ni_bssid, 6);
    {
        const auto connected = ic;
        ic.ic_state = IEEE80211_S_RUN;
        ni.ni_port_valid = 1;
        const uint8_t peer[6] = {2,'A','P','-','0','2'}, zero[6] = {};
        uint8_t password[16], identifier[] = {7, 9};
        draw(password, sizeof(password));
        memcpy(ic.ic_sae_password, password, sizeof(password));
        ic.ic_sae_password_len = sizeof(password);
        memcpy(ic.ic_sae_identifier, identifier, sizeof(identifier));
        ic.ic_sae_identifier_len = sizeof(identifier);
        auto select = [&](const uint8_t *bssid) {
            return ieee80211_ft_prepare_rejoin(&ic, ni.ni_essid, ni.ni_esslen, bssid,
                password, sizeof(password), identifier, sizeof(identifier));
        };
        assert(!select(zero) && !select(ni.ni_bssid));
        ++password[15]; assert(!select(peer)); --password[15];
        ++identifier[0]; assert(!select(peer)); --identifier[0];
        ++ni.ni_essid[0]; assert(!select(peer)); --ni.ni_essid[0];
        ++ic.ic_myaddr[5]; assert(!select(peer)); --ic.ic_myaddr[5];
        ni.ni_port_valid = 0; assert(!select(peer)); ni.ni_port_valid = 1;
        assert(select(peer) && !select(peer) && ft.phase == FT_ROAM_PENDING);
        ++ni.ni_bssid[4];
        assert(!ieee80211_sae_auth_start(&ic, &ni) && ft.phase == FT_INITIAL_ASSOC);
        ieee80211_sae_free(&ni);
        --ni.ni_bssid[4];
        ic = connected;
        ni.ni_port_valid = 0;
    }
    memcpy(ni.ni_bssid, "\2AP-02", 6);
    const auto saved = ic;
    const auto old = ni;
    for (unsigned change = 0; change < 5; ++change) {
        if (change == 0) ++ni.ni_mdid;
        if (change == 1) ++ni.ni_essid[0];
        if (change == 2) ++ic.ic_myaddr[5];
        if (change == 3) ++ft.pairwise;
        if (change == 4) ft.pk = true;
        assert(!ieee80211_sae_auth_start(&ic, &ni) && ft.phase == FT_INITIAL_ASSOC);
        ieee80211_sae_free(&ni);
        ic = saved; ni = old;
    }
    assert(!ieee80211_sae_auth_start(&ic, &ni) && ft.phase == FT_AUTHENTICATING);
    auto *frame = ieee80211_ft_build_auth(&ic, &ni);
    assert(frame && frame->bytes == auth);
    mbuf_freem(frame);
    starts = set_count = 0;
    authResp.back() ^= 1;
    ieee80211_ft_rx_auth(&ic, &ni, authResp.data(), authResp.size(), 0);
    assert(ft.phase == FT_AUTHENTICATING && !set_count);
    authResp.back() ^= 1;
    ieee80211_ft_rx_auth(&ic, &ni, authResp.data(), authResp.size(), 0);
    assert(ft.phase == FT_REASSOCIATING && ic.ic_state == IEEE80211_S_ASSOC);
    assert(!memcmp(ni.ni_pmk, target.data(), 32) && !memcmp(ni.ni_pmkid, second.data(), 16));
    assert(!memcmp(&ni.ni_ptk, ptk.data(), ptk.size()));
    p = ieee80211_add_rsn(buf, &ic, &ni);
    p = ieee80211_ft_add_request(&ic, &ni, p, buf);
    p = ieee80211_add_rsnxe(p, &ni);
    assert(Bytes(buf, p) == req);
    auto response = [&](const Bytes &bytes) {
        return ieee80211_ft_assoc_response(&ic, &ni, bytes.data(), bytes.size(), true);
    };
    assert(!response(badWrap));
    for (size_t i = 0; i < resp.size(); ++i) {
        resp[i] ^= 1;
        assert(!response(resp));
        resp[i] ^= 1;
    }
    assert(!set_count && ft.phase == FT_REASSOCIATING && response(resp));
    assert(!response(resp) && ft.phase == FT_INSTALLING);
    assert(!ieee80211_ft_install_keys(&ic, &ni));
    assert(set_count == 3 && ni.ni_port_valid && ic.link);
    assert(ic.ic_def_txkey == 2 && ic.ic_igtk_kid == 5);
    assert(ic.ic_nw_keys[2].k_rsc[11] == 87 && ic.ic_nw_keys[5].k_mgmt_rsc == 93);
    assert(!memcmp(ic.ic_nw_keys[2].k_key, gtk.data(), gtk.size()));
    assert(!memcmp(ic.ic_nw_keys[5].k_key, igtk.data(), igtk.size()));
    assert(!memcmp(ni.ni_pairwise_key.k_key, ptk.data()+32, ptk.size()-32));
    assert(ieee80211_ft_install_keys(&ic, &ni) && set_count == 3);
    ic = saved; ni = old;
    assert(!ieee80211_sae_auth_start(&ic, &ni));
    ieee80211_ft_rx_auth(&ic, &ni, nullptr, 0, 53);
    assert(ft.phase == FT_INITIAL_ASSOC && starts == 1 && ni.ni_rsnakms == IEEE80211_AKM_FT_SAE);
    ieee80211_sae_free(&ni);
    ieee80211_ft_clear(&ic);
    const uint8_t cleared[sizeof(ft)] = {};
    assert(!memcmp(&ft, cleared, sizeof(ft)));
    printf("PASS FT-SAE exchange %u\n", test);
}
#ifdef HOSTAP_EAPOL_PEER
#include "eapol-peer.hpp"
#endif
int main() {
    transition_profiles();
    retransmissions();
    comeback();
    association_responses();
    node_lifetime();
    for (unsigned i = 0; i < 4; ++i) transition(i);
#ifdef HOSTAP_EAPOL_PEER
    for (int c = 0; c < 64; ++c)
        for (bool ft : {false,true})
            for (bool h2e : {false,true})
                for (bool mixed : {false,true})
                    hostap_exchange(c, ft, h2e, mixed);
    puts("PASS hostapd 512 SAE + RSN joins, 512 GTK/IGTK rekeys, 256 over-the-air FT-SAE exchanges");
    if (getenv("HWSIM_PK_EXAMPLE")) {
        for (int c = 0; c < 3; ++c)
            for (bool ft : {false,true})
                for (bool mixed : {false,true})
                    hostap_exchange(c, ft, true, mixed, true);
        puts("PASS hostapd 12 SAE-PK + RSN joins, 12 GTK/IGTK rekeys, 6 over-the-air FT-SAE exchanges");
    }
#endif
}
