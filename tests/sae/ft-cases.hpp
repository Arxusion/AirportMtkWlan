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
