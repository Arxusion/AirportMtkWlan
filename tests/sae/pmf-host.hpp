#pragma once
static char pmf_log[192];
#define XYLog(...) ((void)snprintf(pmf_log, sizeof(pmf_log), __VA_ARGS__))
#define panic(...) abort()
#define DPRINTF(...)
#define IEEE80211_F_RSNON 1
#define IEEE80211_M_STA 1
#define IEEE80211_S_SCAN 1
#define IEEE80211_S_RUN 4
#define IEEE80211_ACTION_SA_QUERY_REQ 0
#define IEEE80211_ACTION_SA_QUERY_RESP 1
#define IEEE80211_FC0_SUBTYPE_DISASSOC 0xa0
#define IEEE80211_FC0_SUBTYPE_DEAUTH 0xc0
#define IEEE80211_FC0_SUBTYPE_ACTION 0xd0
#define IEEE80211_ELEMID_VENDOR 221
#define IEEE80211_REASON_NOT_AUTHED 6
#define IEEE80211_REASON_NOT_ASSOCED 7
#define IEEE80211_ADDR_EQ(x,y) (memcmp(x,y,6) == 0)
#define ieee80211_wep_set_key(...) EINVAL
#define ieee80211_tkip_set_key(...) EINVAL
#define ieee80211_wep_delete_key(...)
#define ieee80211_tkip_delete_key(...)
#define ieee80211_wep_decrypt(...) nullptr
#define ieee80211_wep_encrypt(...) nullptr
#define ieee80211_tkip_encrypt(...) nullptr
#define ieee80211_tkip_decrypt(...) nullptr
#define ieee80211_tkip_get_tsc(...) EINVAL
#define splnet() 0
#define splx(s) (void)(s)

struct ieee80211_node;
struct ieee80211com {
    struct {
        unsigned is_tx_nombuf, is_rx_nombuf, is_ccmp_dec_errs, is_ccmp_replays;
        unsigned is_cmac_icv_errs, is_cmac_replays, is_tkip_replays;
    } ic_stats;
    int ic_flags, ic_opmode, ic_state, ic_igtk_kid, ic_def_txkey;
    ieee80211_key ic_nw_keys[6];
    int (*ic_set_key)(ieee80211com *, ieee80211_node *, ieee80211_key *);
    ieee80211_node *ic_bss;
    uint8_t ic_myaddr[6];
};
struct ieee80211_node {
    ieee80211com *ni_ic;
    unsigned ni_flags;
    ieee80211_cipher ni_rsncipher, ni_rsngroupcipher, ni_rsngroupmgmtcipher;
    ieee80211_key ni_pairwise_key;
    uint8_t ni_bssid[6], ni_port_valid;
    int ni_sa_query_count, *ni_sa_query_to;
    uint16_t ni_sa_query_trid[IEEE80211_SA_QUERY_ATTEMPTS];
};
struct ieee80211_rxinfo {
    int rxi_flags;
    unsigned rxi_keyid, rxi_cipher;
    uint64_t rxi_pn;
};
static int timer, elapsed, requests, responses, last_id;
static void timeout_set(int **to, void (*)(void *), void *) { *to = &timer; }
static int timeout_add_msec(int **to, int delay) {
    **to = delay;
    elapsed += delay;
    return 1;
}
static void timeout_del(int **to) { **to = 0; }
static void ieee80211_new_state(ieee80211com *ic, int state, int) { ic->ic_state = state; }
void ieee80211_sa_query_request(ieee80211com *, ieee80211_node *);
static void IEEE80211_SEND_ACTION(ieee80211com *, ieee80211_node *, int category, int action, int id) {
    assert(category == 8);
    if (!action) ++requests;
    else ++responses;
    last_id = id;
}
