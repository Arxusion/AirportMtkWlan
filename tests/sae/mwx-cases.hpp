struct CipherCase { ieee80211_cipher cipher; int rx, mcu, size; };
static const CipherCase data[] = {
    { IEEE80211_CIPHER_CCMP,     4, 5, 16 },
    { IEEE80211_CIPHER_CCMP_256, 10, 6, 32 },
    { IEEE80211_CIPHER_GCMP,     11, 7, 16 },
    { IEEE80211_CIPHER_GCMP_256, 12, 8, 32 },
};
static const ieee80211_cipher bip[] = {
    IEEE80211_CIPHER_BIP, IEEE80211_CIPHER_BIP_CMAC_256,
    IEEE80211_CIPHER_BIP_GMAC, IEEE80211_CIPHER_BIP_GMAC_256,
};
static void descriptors(CipherCase c) {
    for (unsigned kid = 0; kid <= 3; ++kid) {
        uint8_t pn[6] = { 1, 2, 3, 4, 5, 6 };
        ieee80211_rxinfo rx = {};
        const auto desc = (c.rx << 16) | (kid << 21);
        mwx_rx_security(&rx, desc, pn);
        assert(!rx.rxi_flags && !rx.rxi_pn);
        rx.rxi_flags = IEEE80211_RXI_HWDEC;
        mwx_rx_security(&rx, 2 << 16, pn);
        assert(!(rx.rxi_flags & IEEE80211_RXI_PN_VALID));
        mwx_rx_security(&rx, desc, pn);
        assert(rx.rxi_flags & IEEE80211_RXI_PN_VALID);
        assert(rx.rxi_keyid == kid && rx.rxi_cipher == c.cipher && rx.rxi_pn == 0x060504030201ULL);
        ieee80211_key key = {};
        key.k_id = kid; key.k_cipher = c.cipher; key.k_len = ieee80211_cipher_keylen(c.cipher);
        for (unsigned i = 0; i < key.k_len; ++i) key.k_key[i] = 0xa0 + i;
        mbuf m = {}; uint16_t count = 0;
        mt7921_mcu_add_key_tlv(&m, &count, &key, 1);
        assert(m.n == 44 && count == 1 && m.bytes[0] == 0x11 && m.bytes[2] == 44);
        assert(m.bytes[4] == 0 && m.bytes[5] == 1 && m.bytes[8] == c.mcu && m.bytes[9] == 36);
        assert(m.bytes[10] == kid && m.bytes[11] == c.size);
        assert(!memcmp(m.bytes+12, key.k_key, 32));
        m = {}; count = 0;
        mt7921_mcu_add_key_tlv(&m, &count, &key, 0);
        assert(count == 1 && m.n == 8 && m.bytes[2] == 8 && m.bytes[4] == 1 && m.bytes[5] == 0);
    }
}
static void install(CipherCase c, ieee80211_cipher integrity, bool gtkFirst) {
    up = down = scans = 0;
    mwx_softc sc = {};
    auto &ic = sc.sc_ic;
    mwx_node mn = {};
    auto &ni = mn.node;
    ic.ic_softc = &sc; ic.ic_bss = &ni; ic.ic_state = IEEE80211_S_RUN;
    ni.ni_flags = IEEE80211_NODE_MFP;
    ni.ni_rsncipher = c.cipher; ni.ni_rsngroupcipher = IEEE80211_CIPHER_CCMP;
    ni.ni_rsngroupmgmtcipher = integrity;
    auto &ptk = ni.ni_pairwise_key;
    ptk.k_cipher = c.cipher;
    ptk.k_len = 8; assert(mwx_set_key(&ic, &ni, &ptk) == EINVAL);
    ptk.k_len = c.size; assert(mwx_set_key(&ic, &ni, &ptk) == EBUSY);
    auto &gtk = ic.ic_nw_keys[1];
    gtk.k_cipher = ni.ni_rsngroupcipher; gtk.k_len = 16;
    gtk.k_id = ic.ic_def_txkey = 1; gtk.k_flags = IEEE80211_KEY_GROUP;
    assert(mwx_set_key(&ic, &ni, &gtk) == EBUSY);
    auto &igtk = ic.ic_nw_keys[5];
    igtk.k_cipher = integrity; igtk.k_len = ieee80211_cipher_keylen(integrity);
    igtk.k_id = 5;
    assert(mwx_set_key(&ic, &ni, &igtk) == EINVAL);
    igtk.k_flags = IEEE80211_KEY_IGTK; igtk.k_id = 0;
    assert(mwx_set_key(&ic, &ni, &igtk) == EINVAL);
    igtk.k_id = ic.ic_igtk_kid = 5;
    assert(mwx_set_key(&ic, &ni, &igtk) == 0 && mt7921_key_to_cipher_id(&igtk) == 0);
    assert(sc.sc_setkey_cur == 2 && igtk.k_priv == &igtk && !ieee80211_rsn_keys_ready(&ic, &ni));
    auto complete = [&](unsigned index, int status = 0) {
        auto &a = sc.sc_setkey_arg[index];
        assert(a.valid && a.ni == &ni && !a.k.k_priv);
        mwx_finish_key_install({ &sc, a.ni, &a.k, a.assoc_gen, a.key_gen, status });
    };
    ++sc.sc_assoc_gen;
    complete(0); complete(1, EIO);
    --sc.sc_assoc_gen;
    assert(!scans && !mn.flags && !up && !down);
    complete(gtkFirst ? 1 : 0);
    assert(!ni.ni_port_valid && !up && !(ni.ni_flags & IEEE80211_NODE_TXMGMTPROT));
    complete(gtkFirst ? 0 : 1);
    assert(ni.ni_port_valid && up == 1 && (ni.ni_flags & IEEE80211_NODE_TXMGMTPROT));
    assert((ni.ni_flags & IEEE80211_NODE_RXMGMTPROT) && ieee80211_rsn_keys_ready(&ic, &ni));
    assert(mwx_set_key(&ic, &ni, &gtk) == EBUSY);
    assert(mwx_set_key(&ic, &ni, &gtk) == EBUSY);
    complete(2, EIO);
    assert(ni.ni_port_valid && !scans && !down && (gtk.k_flags & IEEE80211_KEY_PENDING));
    complete(3);
    assert(ni.ni_port_valid && up == 1 && !(gtk.k_flags & IEEE80211_KEY_PENDING));
    assert(mwx_set_key(&ic, &ni, &gtk) == EBUSY);
    complete(4, EIO);
    assert(!ni.ni_port_valid && scans == 1 && down == 1 && ic.ic_state == IEEE80211_S_SCAN);
    complete(4);
    assert(!ni.ni_port_valid && up == 1);
}
int main() {
    for (auto c : data) {
        descriptors(c);
        for (auto i : bip) {
            install(c, i, false);
            install(c, i, true);
        }
    }
}
