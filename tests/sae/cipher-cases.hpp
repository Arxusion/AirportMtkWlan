static void check(ieee80211_cipher suite, unsigned type, unsigned n) {
    ieee80211com ic = {};
    ieee80211_key k = {};
    const bool bip = ieee80211_is_bip_cipher(suite);
    k.k_cipher = suite;
    k.k_id = bip ? 5 : 0;
    k.k_flags = bip ? IEEE80211_KEY_IGTK : 0;
    k.k_len = ieee80211_cipher_keylen(suite);
    auto install = bip ? ieee80211_bip_set_key : ieee80211_ccmp_set_key;
    auto enc = bip ? ieee80211_bip_encap : ieee80211_ccmp_encrypt;
    auto dec = bip ? ieee80211_bip_decap : ieee80211_ccmp_decrypt;
    for (unsigned i = 0; i < k.k_len; ++i) k.k_key[i] = i;
    --k.k_len;
    assert(install(&ic, &k) == EINVAL);
    ++k.k_len;
    assert(install(&ic, &k) == 0);
    k.k_tsc = 0x123456789abcULL;
    const unsigned h = type == 2 ? 32 : (type == 1 ? 26 : 24);
    Bytes plain(h + n);
    for (size_t i = 0; i < plain.size(); ++i) plain[i] = i * 7 + 1;
    plain[0] = type == 0 ? 0xd0 : 0x88;
    plain[1] = 0x38 | (type == 2 ? 3 : (type == 1 ? 1 : 0));
    plain[4] = bip ? 0xff : 2;
    if (type) plain[h - 2] = 0x65;
    Bytes input = plain;
    if (!bip) input[1] |= 0x40;
    mbuf_t out = enc(&ic, new Packet{input, h}, &k);
    assert(out && k.k_tsc == 0x123456789abdULL);
    const Bytes wire = out->bytes;
    mbuf_freem(out);
    fwrite(wire.data(), 1, wire.size(), stdout);
    uint64_t &pn = type ? k.k_rsc[5] : k.k_mgmt_rsc;
    Bytes damaged = wire;
    damaged.back() ^= 1;
    assert(!dec(&ic, new Packet{damaged, h}, &k) && !pn);
    damaged = wire;
    damaged[10] ^= 0x20;
    assert(!dec(&ic, new Packet{damaged, h}, &k) && !pn);
    out = dec(&ic, new Packet{wire, h}, &k);
    assert(out && out->bytes == plain && pn == k.k_tsc);
    mbuf_freem(out);
    assert(!dec(&ic, new Packet{wire, h}, &k) && pn == k.k_tsc);
    k.k_tsc = 0xffffffffffffULL;
    assert(!enc(&ic, new Packet{input, h}, &k));
    (bip ? ieee80211_bip_delete_key : ieee80211_ccmp_delete_key)(&ic, &k);
    assert(!k.k_priv);
}

int main() {
    const ieee80211_cipher suites[] = {IEEE80211_CIPHER_CCMP, IEEE80211_CIPHER_CCMP_256,
        IEEE80211_CIPHER_GCMP, IEEE80211_CIPHER_GCMP_256, IEEE80211_CIPHER_BIP,
        IEEE80211_CIPHER_BIP_CMAC_256, IEEE80211_CIPHER_BIP_GMAC, IEEE80211_CIPHER_BIP_GMAC_256};
    test_kde_padding();
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 4; j < 8; ++j)
            test_pmf(suites[i], suites[j]);
    for (auto c : suites)
        for (unsigned type = 0; type < (ieee80211_is_bip_cipher(c) ? 1 : 3); ++type)
            for (unsigned n : {0, 1, 15, 16, 17, 47, 127, 128, 129, 1500})
                check(c, type, n);
}
