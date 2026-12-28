// Feed a simulated station through success, retry, and anti-clogging paths.
static void emit_packet(const uint8_t *p, size_t n) {
    printf("%zu\n", n);
    assert(fwrite(p, 1, n, stdout) == n);
    fflush(stdout);
}
static size_t read_packet(uint8_t *out, size_t capacity) {
    size_t n;
    assert(scanf("%zu", &n) == 1 && getchar() == '\n' && n <= capacity);
    assert(fread(out, 1, n, stdin) == n);
    return n;
}
static int peer_test(int argc, char **argv) {
    assert(argc == 4 || argc == 5);
    const bool pk = argc == 5;
    fixtures = true;
    const unsigned group = atoi(argv[1]);
    const bool h2e = atoi(argv[2]);
    const uint8_t ap[] = {2,3,5,7,11,13}, sta[] = {2,4,6,8,10,12};
    ieee80211com ic = {};
    ieee80211_node ni = {};
    Packet rx = {};
    memcpy(ic.ic_myaddr, sta, 6);
    memcpy(ni.ni_bssid, ap, 6);
    memcpy(rx.bytes + 10, ap, 6);
    const char *passphrase = pk ? argv[4] : "sae-driver-test";
    assert(strlen(passphrase) < sizeof(ic.ic_sae_password));
    strcpy(ic.ic_sae_password, passphrase);
    ic.ic_sae_password_len = strlen(ic.ic_sae_password);
    memcpy(ni.ni_essid, pk ? "SAE-PK test" : "Offline SAE", 11);
    ni.ni_esslen = 11;
    ic.ic_sae_identifier_len = strlen(argv[3]);
    memcpy(ic.ic_sae_identifier, argv[3], ic.ic_sae_identifier_len);
    ni.ni_sae_h2e_only = h2e;
    if (h2e) {
        assert(ieee80211_sae_start(&ic, &ni) == EINVAL);
        ni.ni_rsnxe[0] = 244;
        ni.ni_rsnxe[1] = 1;
        ni.ni_rsnxe[2] = pk ? 96 : 32;
    }
    assert(ieee80211_sae_start(&ic, &ni) == 0);
    assert(ni.ni_sae->pk == pk);
    uint8_t *body = rx.bytes + 30;
    for (unsigned i = 19; i < group; ++i) {
        LE_WRITE_2(body, i);
        rx.len = 32;
        ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 77);
        assert(ni.ni_sae->group == i + 1 && ic.commits == i - 18);
    }
    auto original = ieee80211_sae_build_commit(&ic, &ni);
    assert(original && LE_READ_2(original->bytes + 4) == (pk ? 127 : h2e ? 126 : 0));
    LE_WRITE_2(body, group);
    const uint8_t challenge[] = {255,5,93,0x71,0x72,0x73,0x74};
    memcpy(body + 2, challenge + (h2e ? 0 : 3), h2e ? 7 : 4);
    rx.len = 32 + (h2e ? 7 : 4);
    if (h2e) {
        --rx.len;
        ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 76);
        assert(!ni.ni_sae->token_len);
        ++rx.len;
    }
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, 76);
    auto with_token = ieee80211_sae_build_commit(&ic, &ni);
    assert(with_token && with_token->len == original->len + (h2e ? 7 : 4));
    if (h2e) {
        assert(!memcmp(with_token->bytes, original->bytes, original->len));
        assert(!memcmp(with_token->bytes + original->len, challenge, 7));
    } else {
        assert(!memcmp(with_token->bytes + 8, challenge + 3, 4));
        assert(!memcmp(with_token->bytes + 12, original->bytes + 8, original->len - 8));
    }
    delete with_token;
    emit_packet(original->bytes + 6, original->len - 6);
    delete original;
    rx.len = 30 + read_packet(body, sizeof(rx.bytes) - 30);
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 1, pk ? 127 : h2e ? 126 : 0);
    assert(ni.ni_sae->state == SAE_STATE_CONFIRMED);
    auto confirm = ieee80211_sae_build_confirm(&ic, &ni);
    assert(confirm && confirm->len == 8u + ni.ni_sae->hash_len);
    emit_packet(confirm->bytes + 6, confirm->len - 6);
    delete confirm;
    rx.len = 30 + read_packet(body, sizeof(rx.bytes) - 30);
    if (pk) {
        const size_t h = 2 + ni.ni_sae->hash_len;
        const size_t n = rx.len - 30 - h;
        auto *ies = body + h;
        fail_after = 0;
        assert(!sae_pk::verify(&ic, &ni, ies, n) && fail_after == -1);
        assert(n > 38 && !sae_pk::verify(&ic, &ni, ies, n - 1));
        assert(!sae_pk::verify(&ic, &ni, ies, 0));
        for (size_t pos : {size_t(4), size_t(ies[1] + 8), n - 32, n - 1}) {
            ies[pos] ^= 0x10;
            assert(!sae_pk::verify(&ic, &ni, ies, n));
            ies[pos] ^= 0x10;
        }
        ni.ni_essid[0] ^= 1;
        assert(!sae_pk::verify(&ic, &ni, ies, n));
        ni.ni_essid[0] ^= 1;
        ic.ic_myaddr[5] ^= 1;
        assert(!sae_pk::verify(&ic, &ni, ies, n));
        ic.ic_myaddr[5] ^= 1;
    }
    ieee80211_sae_rx_auth(&ic, &rx, &ni, 2, 0);
    assert(ni.ni_sae_pk == pk);
    assert(ic.state == IEEE80211_S_ASSOC);
    emit_packet(ni.ni_pmk, 32);
    emit_packet(ni.ni_pmkid, 16);
    ieee80211_sae_free(&ni);
    return 0;
}
