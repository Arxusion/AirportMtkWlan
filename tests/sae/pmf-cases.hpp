/* Drive the production KDE install, PMF dispatch and SA Query state machine.
 * Only timers, firmware completion and the packet storage are simulated. */
static unsigned installs;
static int install(ieee80211com *ic, ieee80211_node *ni, ieee80211_key *k) {
    ++installs;
    assert(ieee80211_set_key(ic, ni, k) == 0);
    if (k->k_flags & IEEE80211_KEY_IGTK) return 0;
    k->k_flags |= IEEE80211_KEY_PENDING;
    return EBUSY;
}
static Packet *management(unsigned subtype, unsigned arg, bool group = false) {
    auto *p = new Packet{Bytes(28)};
    uint8_t *b = p->bytes.data();
    b[0] = subtype;
    b[4] = group ? 0xff : 2;
    b[10] = b[16] = 4;
    LE_WRITE_2(b + 24, arg);
    return p;
}

static void test_pmf(ieee80211_cipher data, ieee80211_cipher bip) {
    ieee80211com ic = {};
    ieee80211_node ni = {};
    ic.ic_flags = IEEE80211_F_RSNON;
    ic.ic_opmode = IEEE80211_M_STA;
    ic.ic_state = IEEE80211_S_RUN;
    ic.ic_bss = &ni;
    ni.ni_ic = &ic;
    ni.ni_bssid[0] = 4;
    ic.ic_myaddr[0] = 2;
    ic.ic_set_key = install;
    ni.ni_flags = IEEE80211_NODE_MFP;
    ni.ni_rsncipher = ni.ni_rsngroupcipher = data;
    ni.ni_rsngroupmgmtcipher = bip;
    auto &ptk = ni.ni_pairwise_key;
    ptk.k_cipher = data;
    ptk.k_len = ieee80211_cipher_keylen(data);
    assert(install(&ic, &ni, &ptk) == EBUSY);
    uint8_t gtk[40] = {221, 0, 0, 15, 172, 1, 1, 0, 1};
    uint8_t igtk[46] = {221, 0, 0, 15, 172, 9, 4, 0, 99};
    uint8_t rsc[6] = {34};
    gtk[1] = 6 + ptk.k_len;
    igtk[1] = 12 + ieee80211_cipher_keylen(bip);
    assert(!ieee80211_valid_group_kdes(&ni, nullptr, igtk, "4way msg3"));
    assert(!ieee80211_valid_group_kdes(&ni, gtk, nullptr, "4way msg3"));
    assert(!strcmp(pmf_log, "4way msg3: DROP missing IGTK KDE\n"));
    const unsigned expected = bip == IEEE80211_CIPHER_BIP ||
        bip == IEEE80211_CIPHER_BIP_GMAC ? 28 : 44;
    for (const char *stage : {"4way msg3", "group msg1", "FT reassoc"}) {
        char want[sizeof(pmf_log)];
        const uint8_t shortKde[] = {221, 4, 0, 15, 172, 9}; // No Key ID to read.
        assert(!ieee80211_valid_group_kdes(&ni, gtk, shortKde, stage));
        snprintf(want, sizeof(want), "%s: IGTK KDE invalid len=4 (expected %u) gmcipher=%u kid=0\n",
            stage, expected, (unsigned)bip);
        assert(!strcmp(pmf_log, want));
        igtk[1] = expected == 28 ? 44 : 28;
        assert(!ieee80211_valid_group_kdes(&ni, gtk, igtk, stage));
        snprintf(want, sizeof(want), "%s: IGTK KDE invalid len=%u (expected %u) gmcipher=%u kid=4\n",
            stage, (unsigned)igtk[1], expected, (unsigned)bip);
        assert(!strcmp(pmf_log, want));
        igtk[1] = expected;
        igtk[7] = 1; // 0x0104 is not key 4.
        assert(!ieee80211_valid_group_kdes(&ni, gtk, igtk, stage));
        snprintf(want, sizeof(want), "%s: unsupported IGTK id 260 (gmcipher=%u)\n",
            stage, (unsigned)bip);
        assert(!strcmp(pmf_log, want));
        igtk[7] = 0;
        pmf_log[0] = 0;
        assert(ieee80211_valid_group_kdes(&ni, gtk, igtk, stage));
        assert(!pmf_log[0]);
    }
    for (unsigned i = 0; i < 256; ++i) {
        uint8_t gl = gtk[1], il = igtk[1];
        gtk[1] = i;
        assert(ieee80211_valid_group_kdes(&ni, gtk, igtk, "4way msg3") == (i == gl));
        gtk[1] = gl;
        igtk[1] = i;
        assert(ieee80211_valid_group_kdes(&ni, gtk, igtk, "4way msg3") == (i == il));
        igtk[1] = il;
        igtk[6] = i;
        assert(ieee80211_valid_group_kdes(&ni, gtk, igtk, "4way msg3") == (i == 4 || i == 5));
        igtk[6] = 4;
    }
    int defer = 0;
    assert(!ieee80211_rsn_keys_ready(&ic, &ni));
    assert(!ieee80211_install_group_kdes(&ic, &ni, gtk, igtk, rsc, &defer) && defer);
    auto &g = ic.ic_nw_keys[1], &ig = ic.ic_nw_keys[4];
    assert(g.k_rsc[15] == 34 && ig.k_mgmt_rsc == 99);
    assert(ic.ic_def_txkey == 1 && ic.ic_igtk_kid == 4);
    g.k_rsc[15] = 55;
    ig.k_mgmt_rsc = 105;
    unsigned previous = installs;
    defer = 0;
    assert(!ieee80211_install_group_kdes(&ic, &ni, gtk, igtk, rsc, &defer) && !defer);
    assert(installs == previous && g.k_rsc[15] == 55 && ig.k_mgmt_rsc == 105);
    assert(!ieee80211_rsn_keys_ready(&ic, &ni));
    g.k_flags &= ~IEEE80211_KEY_PENDING;
    assert(!ieee80211_rsn_keys_ready(&ic, &ni));
    ptk.k_flags &= ~IEEE80211_KEY_PENDING;
    assert(ieee80211_rsn_keys_ready(&ic, &ni));
    ni.ni_flags |= IEEE80211_NODE_RXMGMTPROT | IEEE80211_NODE_TXMGMTPROT;
    ni.ni_port_valid = 1;
    pmf_log[0] = 0;
    assert(ieee80211_valid_group_kdes(&ni, gtk, nullptr, "group msg1"));
    assert(!pmf_log[0]);
    gtk[6] = 2;
    igtk[6] = 5;
    ++gtk[8]; ++igtk[14];
    assert(!ieee80211_install_group_kdes(&ic, &ni, gtk, igtk, rsc, &defer) && defer);
    assert(ic.ic_def_txkey == 2 && ic.ic_igtk_kid == 5 && !ieee80211_rsn_keys_ready(&ic, &ni));
    ic.ic_nw_keys[2].k_flags &= ~IEEE80211_KEY_PENDING;
    assert(ieee80211_rsn_keys_ready(&ic, &ni));
    assert(g.k_rsc[15] == 55 && ig.k_mgmt_rsc == 105);

    ieee80211_rxinfo rx = {};
    auto accept = [&](Packet *m) {
        auto *out = rx_mgmt(&ic, &ni, m, &rx);
        if (!out) return false;
        mbuf_freem(out);
        return true;
    };
    for (auto category : {4, 7, 11, 15, 20, 21, 22, 127})
        assert(accept(management(0xd0, category)));
    for (auto category : {0, 3, 5, 6, 8, 9, 10, 126})
        assert(!accept(management(0xd0, category)));
    assert(!accept(management(0xc0, 3)) && !accept(management(0xa0, 8)));
    ieee80211_node other = {};
    assert(!rx_mgmt(&ic, &other, management(0xc0, 3), &rx));
    assert(!accept(management(0xc0, 3, true)));
    auto transmit = [&](uint8_t type, uint8_t category, bool group = false) {
        return ieee80211_protect_mgmt(&ic, &ni, management(type, category, group), type);
    };
    for (auto category : {4, 7, 11, 15, 20, 21, 22, 127}) {
        auto *plain = transmit(0xd0, category);
        assert(plain && !plain->bytes[1] && plain->bytes.size() == 28);
        assert(accept(plain));
    }
    for (auto type : {0xc0, 0xa0, 0xd0}) {
        auto *protectedFrame = transmit(type, 8);
        assert(protectedFrame && protectedFrame->bytes[1] == 64 && protectedFrame->bytes.size() == 28);
        delete protectedFrame;
    }
    auto *shortFrame = new Packet{Bytes(24)};
    assert(!ieee80211_protect_mgmt(&ic, &ni, shortFrame, 0xd0));
    ptk.k_flags |= IEEE80211_KEY_PENDING;
    assert(!transmit(0xd0, 8));
    ptk.k_flags &= ~IEEE80211_KEY_PENDING;
    ic.ic_igtk_kid = 0;
    assert(!transmit(0xc0, 3, true));
    for (unsigned key : {4, 5}) {
        auto &k = ic.ic_nw_keys[key];
        ic.ic_igtk_kid = key;
        k.k_flags |= IEEE80211_KEY_PENDING;
        assert(!transmit(0xc0, 3, true));
        k.k_flags &= ~IEEE80211_KEY_PENDING;
        k.k_tsc = k.k_mgmt_rsc;
        auto *frame = transmit(0xc0, 3, true);
        assert(frame && !frame->bytes[1] && frame->bytes.size() == 28 + ieee80211_mmie_len(bip));
        auto copy = frame->bytes;
        frame->bytes.back() ^= 1;
        assert(!accept(frame));
        assert(accept(new Packet{copy, 24}));
        assert(!accept(new Packet{copy}));
    }
    auto *unicast = transmit(0xd0, 8);
    assert(accept(ieee80211_encrypt(&ic, unicast, &ptk)));
    assert(ptk.k_mgmt_rsc == 1 && ptk.k_rsc[0] == 0);
    rx = {IEEE80211_RXI_HWDEC, 0, unsigned(data), 2};
    assert(!accept(management(0xd0, 8)));
    rx.rxi_flags |= IEEE80211_RXI_PN_VALID;
    rx.rxi_keyid = 1;
    assert(!accept(management(0xd0, 8)));
    rx.rxi_keyid = 0;
    assert(accept(management(0xd0, 8)));
    rx.rxi_flags |= IEEE80211_RXI_HWDEC_SAME_PN;
    assert(!accept(management(0xd0, 8)));
    assert(ptk.k_mgmt_rsc == 2 && ptk.k_rsc[0] == 0);
    ++rx.rxi_pn;
    auto *wrong = management(0xd0, 8);
    wrong->bytes[10] = 6;
    assert(!accept(wrong) && ptk.k_mgmt_rsc == 2);
    Packet qos{Bytes(27)};
    qos.bytes[0] = 0x88;
    qos.bytes[24] = 7;
    rx.rxi_flags &= ~(IEEE80211_RXI_HWDEC_SAME_PN | IEEE80211_RXI_PN_VALID);
    assert(!ieee80211_input_hwdecrypt(&ic, &ni, &qos, &rx));
    rx.rxi_flags |= IEEE80211_RXI_PN_VALID;
    assert(ieee80211_input_hwdecrypt(&ic, &ni, &qos, &rx));
    assert(!ieee80211_input_hwdecrypt(&ic, &ni, &qos, &rx));
    assert(ptk.k_rsc[7] == 3 && !ptk.k_rsc[0]);
    qos.bytes[4] = 1;
    rx.rxi_keyid = 2;
    rx.rxi_pn = 35;
    assert(ieee80211_input_hwdecrypt(&ic, &ni, &qos, &rx));
    assert(ic.ic_nw_keys[2].k_rsc[7] == 35 && ptk.k_rsc[7] == 3);

    requests = responses = elapsed = 0;
    rx = {};
    assert(!accept(management(0xc0, 6)) && requests == 1 && timer == 206);
    assert(!accept(management(0xa0, 7)) && requests == 1);
    auto *q = management(0xd0, 8);
    const uint16_t first = last_id;
    LE_WRITE_2(q->bytes.data() + 26, first ^ 65535);
    ieee80211_recv_sa_query_req(&ic, q, &ni);
    assert(last_id == (first ^ 65535) && responses == 1);
    ieee80211_recv_sa_query_resp(&ic, q, &ni);
    assert(timer && ni.ni_sa_query_count == 1);
    ieee80211_sa_query_timeout(&ni);
    assert(requests == 2);
    LE_WRITE_2(q->bytes.data() + 26, first);
    ieee80211_recv_sa_query_resp(&ic, q, &ni);
    assert(!timer && !ni.ni_sa_query_count && !(ni.ni_flags & IEEE80211_NODE_SA_QUERY));
    mbuf_freem(q);
    requests = elapsed = 0;
    assert(!accept(management(0xa0, 7)) && requests == 1);
    for (unsigned i = 0; i < 5; ++i) ieee80211_sa_query_timeout(&ni);
    assert(requests == 5 && elapsed == 1024 && ic.ic_state == IEEE80211_S_SCAN);
    assert(ni.ni_flags & IEEE80211_NODE_SA_QUERY_FAILED);
    for (auto &k : ic.ic_nw_keys) ieee80211_delete_key(&ic, &ni, &k);
    ieee80211_delete_key(&ic, &ni, &ptk);
}

static void test_kde_padding() {
    uint8_t p[12] = {48, 2, 1, 0, 221};
    for (size_t n = 4; n <= 12; ++n)
        assert(ieee80211_key_data_end(p, n) == p + 4);
    for (size_t n = 1; n < 4; ++n)
        assert(!ieee80211_key_data_end(p, n));
    p[6] = 1;
    assert(!ieee80211_key_data_end(p, 7));
    p[4] = 244; p[5] = 1;
    assert(!ieee80211_key_data_end(p, 6));
    assert(ieee80211_key_data_end(p, 7) == p + 7);
}
