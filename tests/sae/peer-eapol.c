/* Host-only WPA authenticator adapter. No sockets, radio, or user credentials.
 * The station side is built from the same translation units as the kext. */
#include "utils/includes.h"
#include "utils/common.h"
#include "utils/eloop.h"
#include "common/sae.h"
#include "ap/wpa_auth.h"
#include "ap/wpa_auth_i.h"
#include "ap/vlan.h"
#include <assert.h>

static struct wpa_authenticator *auth, *old_auth;
static struct wpa_state_machine *sm;
static struct wpa_auth_config conf;
static struct sae_data sae;
static struct sae_pk *test_pk;
static const u8 sta[] = {2,3,4,5,6,7}, bssid[] = {2,'A','P','-','0','1'};
static u8 pending[2048];
static size_t pending_len;
static int authorized;
static int notify(void *ctx, const u8 *dst, const u8 *data, size_t n, int encrypted)
{
    assert(n <= sizeof(pending) && !pending_len && !memcmp(dst, sta, 6));
    memcpy(pending, data, n);
    pending_len = n;
    return 0;
}
static int set_key(void *ctx, int vlan_id, enum wpa_alg alg, const u8 *dst,
                   int slot, u8 *key, size_t len, enum key_flag flags)
{
    return 0;
}
static void state(void *ctx, const u8 *addr, wpa_eapol_variable var, int value)
{
    if (var == WPA_EAPOL_authorized) authorized = value;
}
static int seq(void *ctx, const u8 *addr, int index, u8 *out)
{
    memset(out, 0, 6);
    return 0;
}
static int each(void *ctx, int (*callback)(struct wpa_state_machine *, void *), void *arg)
{
    return sm ? callback(sm, arg) : 0;
}
static void disconnect(void *ctx, const u8 *addr, u16 reason)
{
    fprintf(stderr, "hostapd disconnect %d\n", reason);
    abort();
}
static int empty_vlan(void *ctx, const u8 *sta_addr, struct vlan_description *vlan)
{
    memset(vlan, 0, sizeof(*vlan));
    return 0;
}
static int no_identity(void *ctx, const u8 *dst, const u8 *data, size_t n) { return 0; }
static size_t read_identity(void *ctx, const u8 *dst, const u8 **buf) { *buf = NULL; return 0; }
static const struct wpa_auth_callbacks ops = {
    .get_vlan = empty_vlan, .set_vlan = empty_vlan,
    .set_identity = no_identity, .set_radius_cui = no_identity,
    .get_identity = read_identity, .get_radius_cui = read_identity,
    .send_eapol = notify, .set_key = set_key, .set_eapol = state,
    .get_seqnum = seq, .for_each_sta = each, .disconnect = disconnect
};

const u8 *peer_start(int suite, int ft, int h2e, int mixed, int pk, size_t *len)
{
    static const int pairs[] = {WPA_CIPHER_CCMP, WPA_CIPHER_GCMP, WPA_CIPHER_GCMP_256, WPA_CIPHER_CCMP_256};
    static const int mgmt[] = {WPA_CIPHER_AES_128_CMAC, WPA_CIPHER_BIP_GMAC_128,
                              WPA_CIPHER_BIP_GMAC_256, WPA_CIPHER_BIP_CMAC_256};
    assert(eloop_init() == 0);
    wpa_debug_level = MSG_ERROR;
    pending_len = authorized = 0;
    memset(&conf, 0, sizeof(conf));
    conf.wpa = WPA_PROTO_RSN;
    conf.eapol_version = 2;
    conf.wpa_pairwise = conf.rsn_pairwise = pairs[suite%4];
    conf.wpa_group = pairs[(suite/4)%4];
    conf.wpa_key_mgmt = WPA_KEY_MGMT_SAE | (ft ? WPA_KEY_MGMT_FT_SAE : 0);
    conf.wpa_group_update_count = conf.wpa_pairwise_update_count = 4;
    conf.ieee80211w = mixed ? MGMT_FRAME_PROTECTION_OPTIONAL : MGMT_FRAME_PROTECTION_REQUIRED;
    if (mixed) conf.wpa_key_mgmt |= WPA_KEY_MGMT_PSK;
    conf.group_mgmt_cipher = mgmt[(suite/16)%4];
    conf.sae_require_mfp = 1;
    conf.transition_disable = mixed ? 3 : 0;
    conf.sae_pwe = h2e ? SAE_PWE_HASH_TO_ELEMENT : SAE_PWE_HUNT_AND_PECK;
    conf.sae_pk = pk;
    conf.ssid_len = pk ? 11 : 7;
    memcpy(conf.ssid, pk ? "SAE-PK test" : "FT-Test", conf.ssid_len);
    memcpy(conf.mobility_domain, "\x23\x45", 2);
    memcpy(conf.r0_key_holder, "ft.example", 10);
    conf.r0_key_holder_len = 10;
    memcpy(conf.r1_key_holder, bssid, 6);
    conf.r0_key_lifetime = 7200;
    auth = wpa_init(bssid, &conf, &ops, NULL);
    assert(auth && wpa_init_keys(auth) == 0);
    sm = wpa_auth_sta_init(auth, sta, NULL);
    assert(sm);
    wpa_auth_set_auth_alg(sm, WLAN_AUTH_SAE);
    wpa_auth_sm_event(sm, WPA_AUTH);
    return wpa_auth_get_wpa_ie(auth, len);
}

/* Commit and Confirm bodies only. hostapd derives its own PMK, which is
 * passed internally to its authenticator only after verifying the STA. */
size_t peer_sae(int seq, const u8 *in, size_t n, u8 *out, size_t capacity)
{
    int offset = 0;
    struct wpabuf *response = wpabuf_alloc(capacity);
    assert(response);
    if (seq == 1) {
        int group = WPA_GET_LE16(in), groups[] = {group, 0};
        const char *password = conf.sae_pk ? "r6cr-6ksa-56og" : "sae-driver-test";
        const u8 *pw = (const u8 *)password;
        const size_t pwlen = strlen(password);
        bool h2e = conf.sae_pwe == SAE_PWE_HASH_TO_ELEMENT;
        assert(!sae_set_group(&sae, group));
        if (conf.sae_pk) {
            test_pk = sae_parse_pk(getenv("HWSIM_PK_EXAMPLE"));
            assert(test_pk);
        }
        if (h2e) {
            struct sae_pt *pt = sae_derive_pt(groups, conf.ssid, conf.ssid_len, pw, pwlen, NULL);
            assert(pt && !sae_prepare_commit_pt(&sae, pt, bssid, sta, NULL, test_pk));
            sae_deinit_pt(pt);
        } else {
            assert(!sae_prepare_commit(bssid, sta, pw, pwlen, &sae));
        }
        memcpy(sae.tmp->own_addr, bssid, 6);
        memcpy(sae.tmp->peer_addr, sta, 6);
        sae.pk = test_pk != NULL;
        assert(!sae_write_commit(&sae, response, NULL, NULL));
        assert(!sae_parse_commit(&sae, in, n, NULL, NULL, groups, h2e, &offset));
        assert(!sae_process_commit(&sae));
    } else {
        assert(seq == 2 && !sae_write_confirm(&sae, response));
        assert(!sae_check_confirm(&sae, in, n, &offset));
        assert(sae.pmk_len == 32);
        assert(!wpa_auth_pmksa_add_sae(auth, sta, sae.pmk, sae.pmk_len, sae.pmkid, WPA_KEY_MGMT_SAE));
        sae_clear_data(&sae);
        sae_deinit_pk(test_pk);
        test_pk = NULL;
    }
    size_t written = wpabuf_len(response);
    assert(written <= capacity);
    memcpy(out, wpabuf_head(response), written);
    wpabuf_free(response);
    return written;
}

static int validate(const u8 *req, size_t n)
{
    const u8 *md = NULL, *xe = NULL;
    for (size_t i = 0; i < n; i += 2 + req[i+1]) {
        assert(i+2 <= n && i+2+req[i+1] <= n);
        if (req[i] == 54) md = req+i;
        if (req[i] == 244) xe = req+i;
    }
    assert(wpa_validate_wpa_ie(auth, sm, 2412, req, req[1]+2, xe, xe ? xe[1]+2 : 0,
                               md ? md+2 : NULL, md ? md[1] : 0, NULL, 0, NULL) == WPA_IE_OK);
    return md != NULL;
}

size_t peer_associate(const u8 *req, size_t n, u8 *response, size_t capacity)
{
    const int md = validate(req, n);
    u8 *end = response;
    if (md) {
        end = wpa_sm_write_assoc_resp_ies(sm, response, capacity, WLAN_AUTH_SAE, req, n, 0);
        assert(end && end > response);
    }
    wpa_auth_sm_event(sm, WPA_ASSOC);
    assert(!wpa_auth_sta_associated(auth, sm));
    return end-response;
}

size_t peer_next(u8 *out, size_t capacity)
{
    const size_t n = pending_len;
    assert(n && n <= capacity);
    memcpy(out, pending, n);
    pending_len = 0;
    return n;
}
int peer_response(u8 *in, size_t n)
{
    wpa_receive(auth, sm, in, n);
    return authorized;
}
static void stop_loop(void *a, void *b) { eloop_terminate(); }
void peer_rekey(void)
{
    assert(!wpa_auth_rekey_gtk(auth));
    assert(!eloop_register_timeout(0, 1000, stop_loop, NULL, NULL));
    eloop_run();
}
static void ft_response(void *ctx, const u8 *dst, u16 seq, u16 status,
                        const u8 *ies, size_t n)
{
    assert(seq == 2 && !status && n && n <= sizeof(pending));
    memcpy(pending, ies, n);
    pending_len = n;
}

size_t peer_roam(const u8 *req, size_t n, u8 *response, size_t capacity)
{
    static const u8 target[] = {2,'A','P','-','0','2'};
    assert(n > 6 && req[0] == WLAN_AUTH_FT && req[2] == 1);
    wpa_auth_sta_deinit(sm);
    sm = NULL;
    old_auth = auth;
    memcpy(conf.r1_key_holder, target, 6);
    auth = wpa_init(target, &conf, &ops, NULL);
    assert(auth && wpa_init_keys(auth) == 0);
    /* Two radios under the same R0 key holder. Transfer ownership of the
     * AP-side cache so hostapd derives R1 locally for the second radio. */
    struct wpa_ft_pmk_cache *empty = auth->ft_pmk_cache;
    auth->ft_pmk_cache = old_auth->ft_pmk_cache;
    old_auth->ft_pmk_cache = empty;
    sm = wpa_auth_sta_init(auth, sta, NULL);
    assert(sm);
    wpa_auth_set_auth_alg(sm, WLAN_AUTH_FT);
    wpa_ft_process_auth(sm, 1, req+6, n-6, ft_response, NULL);
    return peer_next(response, capacity);
}

size_t peer_reassoc(const u8 *req, size_t n, u8 *response, size_t capacity)
{
    assert(validate(req, n));
    assert(!wpa_ft_validate_reassoc(sm, req, n));
    u8 *end = wpa_sm_write_assoc_resp_ies(sm, response, capacity, WLAN_AUTH_FT, req, n, 0);
    assert(end && end > response);
    const int xe_len = wpa_write_rsnxe(&conf, end, response+capacity-end);
    assert(xe_len >= 0);
    return end-response+xe_len;
}

void peer_stop(void)
{
    wpa_auth_sta_deinit(sm);
    sm = NULL;
    wpa_deinit(auth);
    if (old_auth) wpa_deinit(old_auth);
    old_auth = NULL;
    eloop_destroy();
}
