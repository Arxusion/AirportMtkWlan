/* Exercise the complete station dispatcher with independently generated
 * Ethernet frames. Both paths reuse this fixture's AP and the initial SAE PMK. */
static void handshake(ieee80211com ic, ieee80211_node ni, bool ft) {
    ic.ic_bss = &ni;
    ic.ic_if.if_start = [](_ifnet *) {};
    ic.ic_state = IEEE80211_S_RUN;
    ic.ic_opmode = IEEE80211_M_STA;
    ni.ni_rsn_supp_state = RSNA_SUPP_PTKSTART;
    memcpy(ni.ni_macaddr, ni.ni_bssid, 6);
    ni.ni_flags |= IEEE80211_NODE_PMK | IEEE80211_NODE_PMKID;
    if (!ft) {
        ieee80211_ft_clear(&ic);
        ni.ni_rsnakms = IEEE80211_AKM_SAE;
        draw(ni.ni_pmk, 32);
        memset(ni.ni_pmkid, 0xab, 16);
    }
    Bytes ptk = receive(), one = receive(), two = receive(), three = receive(), four = receive();
    Bytes retry = receive(), ack = receive(), group = receive(), groupAck = receive();
    Bytes missing = receive(), duplicate = receive(), mismatch = receive(), padding = receive();
    Bytes repeatTD = receive(), shortTD = receive();
    auto input = [&](const Bytes &b) {
        tx.clear();
        ieee80211_eapol_key_input(&ic, new Packet{b}, &ni);
    };
    set_count = starts = 0;
    // Delivery order can differ between the RX queue and firmware setup.
    // Use the fixture's real M1/M2 and verify that no keys are installed
    // and no message is sent before the matching association reaches RUN.
    for (unsigned which = 0; which < 21; ++which) {
        auto test = ic;
        auto ap = ni;
        test.ic_bss = &ap;
        test.ic_state = IEEE80211_S_ASSOC;
        test.ic_flags |= IEEE80211_F_RSNON;
        ap.ni_rsn_supp_state = RSNA_SUPP_INITIALIZE;
        ieee80211_assoc_begin(&test, &ap);
        auto m1 = one;
        if (which == 1) m1[6] ^= 1;
        if (which == 2) m1[0] ^= 1;
        if (which == 3) m1[20] |= 2;
        if (which == 4) test.ic_assoc_wait.phase = ieee80211_assoc_wait::Comeback;
        if (which == 5) ap.ni_flags &= ~IEEE80211_NODE_PMK;
        if (which == 6) test.ic_state = IEEE80211_S_AUTH;
        if (which == 12) { // association response accepted, firmware not ready
            test.ic_assoc_wait.phase = ieee80211_assoc_wait::Accepted;
            ap.ni_rsn_supp_state = RSNA_SUPP_PTKSTART;
        }
        if (which == 13) m1.back() ^= 1; // PMKID checked by the real handler
        if (which == 14) {
            ap.ni_replaycnt_ok = 1;
            ap.ni_replaycnt = UINT64_MAX;
        }
        if (which == 20) test.ic_assoc_wait.phase = ieee80211_assoc_wait::Retrying;
        tx.clear();
        for (int i = 0; i < 2; ++i)
            ieee80211_eapol_key_input(&test, new Packet{m1}, &ap);
        assert(!set_count && tx.empty() && !test.link);
        assert(bool(test.ic_assoc_wait.m1) == (which == 0 || which >= 7));
        if (which == 7) ++ap.ni_bssid[5];
        if (which == 8) ++test.ic_myaddr[5];
        if (which == 9) {
            ieee80211_assoc_begin(&test, &ap);
        }
        if (which == 15) test.ic_wcl_join_requested = false;
        if (which == 16) ap.ni_flags &= ~IEEE80211_NODE_MFP;
        if (which == 17) ap.ni_rsncipher = IEEE80211_CIPHER_NONE;
        if (which == 18) ap.ni_flags &= ~IEEE80211_NODE_PMK;
        if (which == 19) ap.ni_rsnakms = IEEE80211_AKM_PSK;
        if (which != 10) test.ic_assoc_wait.phase = ieee80211_assoc_wait::Accepted;
        ap.ni_rsn_supp_state = which == 11 ? RSNA_SUPP_PTKNEGOTIATING : RSNA_SUPP_PTKSTART;
        test.ic_state = IEEE80211_S_RUN;
        ieee80211_assoc_run(&test);
        assert(!test.ic_assoc_wait.m1 && !test.link && !set_count);
        assert(test.ic_assoc_wait.phase == ieee80211_assoc_wait::Idle);
        if (which == 14) assert(test.ic_stats.is_rx_eapol_replay == 1);
        if (!which || which == 12 || which == 20) assert(tx == two);
        else assert(tx.empty());
        tx.clear();
        ieee80211_assoc_run(&test);
        assert(tx.empty());
    }
    for (size_t i = 0; i < one.size(); ++i) {
        input(Bytes(one.begin(), one.begin() + i));
        assert(tx.empty());
    }
    for (size_t n : {size_t(14), sizeof(ieee80211_eapol_key), one.size()-14}) {
        refuse_pullup = n;
        size_t first = n == 14 ? 1 : n == sizeof(ieee80211_eapol_key) ? 16 : sizeof(ieee80211_eapol_key);
        ieee80211_eapol_key_input(&ic, new Packet{one, first}, &ni);
        assert(tx.empty());
    }
    refuse_pullup = 0;
    assert(ic.ic_stats.is_rx_nombuf == 3);
    auto bad = one; bad.back() ^= 1;
    input(bad); assert(tx.empty());
    bad = one; bad[20] |= 2;
    input(bad); assert(tx.empty());
    bad = one; bad[0] ^= 2; input(bad); assert(tx.empty());
    bad = one; bad[19] |= 0x10; input(bad); assert(tx.empty());
    bad = one; bad[14+98]--; input(bad); assert(tx.empty());
    bad = one; bad[14+100]++; input(bad); assert(tx.empty());
    input(one); assert(tx == two);
    input(one);
    assert(tx == two && !ic.link && !set_count && (ni.ni_flags & IEEE80211_NODE_RSN_NEW_PTK));
    bad = three; bad[14 + 81] ^= 1;
    input(bad); assert(tx.empty() && ic.ic_stats.is_rx_eapol_badmic == 1);
    input(missing); assert(tx.empty() && !ic.link && !set_count);
    input(duplicate); assert(tx.empty() && !ic.link && !set_count);
    input(repeatTD); assert(tx.empty() && !ic.link && !set_count);
    input(shortTD); assert(tx.empty() && !ic.link && !set_count);
    auto saved = ni;
    input(mismatch);
    assert(tx.empty() && !ic.link && !set_count && starts == 1 && ic.ic_state == IEEE80211_S_SCAN);
    starts = 0;
    ni = saved;
    ic.ic_state = IEEE80211_S_RUN;
    assert(!ic.ic_transition.count);
    ni.ni_sae_pk = ft; // exercise both prior SAE results at the EAPOL boundary
    input(three);
    assert(tx == four && ic.link && ni.ni_port_valid && set_count == 3);
    const auto &policy = ic.ic_transition;
    assert(policy.count == 1 && policy.get(ni.ni_essid, ni.ni_esslen) == (ft ? 3 : 1));
    assert(!policy.permits(ni.ni_essid, ni.ni_esslen, false, 0x60));
    assert(policy.permits(ni.ni_essid, ni.ni_esslen, true, 0x20) == !ft);
    assert(policy.permits(ni.ni_essid, ni.ni_esslen, true, 0x60));
    assert(policy.permits(ni.ni_essid, ni.ni_esslen-1, false, 0));
    assert(ni.ni_replaycnt == 0x1020304050607081ULL);
    assert(!memcmp(&ni.ni_ptk, ptk.data(), ptk.size()));
    assert(ni.ni_pairwise_key.k_len == ptk.size() - 32);
    assert(!memcmp(ni.ni_pairwise_key.k_key, ptk.data()+32, ptk.size()-32));
    assert(ic.ic_def_txkey == 1 && ic.ic_igtk_kid == 4);
    assert(ic.ic_nw_keys[1].k_rsc[7] == 0x456 && ic.ic_nw_keys[4].k_mgmt_rsc == 0x1234);
    assert(ni.ni_flags & IEEE80211_NODE_TXMGMTPROT);
    assert(ni.ni_flags & IEEE80211_NODE_RXMGMTPROT);
    ic.ic_nw_keys[1].k_rsc[7]++;
    ic.ic_nw_keys[4].k_mgmt_rsc++;
    ni.ni_pairwise_key.k_rsc[2] = 123;
    input(three);
    assert(tx.empty() && set_count == 3 && ic.ic_stats.is_rx_eapol_replay == 1);
    input(retry);
    assert(policy.get(ni.ni_essid, ni.ni_esslen) == (ft ? 3 : 1));
    assert(tx == ack && set_count == 3 && ni.ni_pairwise_key.k_rsc[2] == 123);
    assert(ic.ic_nw_keys[1].k_rsc[7] == 0x457 && ic.ic_nw_keys[4].k_mgmt_rsc == 0x1235);
    input(group);
    assert(tx == groupAck && set_count == 5 && ic.ic_def_txkey == 2 && ic.ic_igtk_kid == 5);
    assert(ic.ic_nw_keys[2].k_rsc[7] == 0x789 && ic.ic_nw_keys[5].k_mgmt_rsc == 0x1234);
    assert(ic.ic_nw_keys[2].k_key[0] == 0x42 && ic.ic_nw_keys[5].k_key[0] == 0x55);
    input(group);
    assert(tx.empty() && set_count == 5);
    input(padding);
    assert(tx.empty() && set_count == 5 && ni.ni_replaycnt == 0x1020304050607083ULL);
    set_count = 0;
}
