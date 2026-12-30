#pragma once
#include "WCLJoinCandidates.hpp"
#define XYLog(...)
#define DPRINTF(...)
#define IEEE80211_C_MFP 1
#define IEEE80211_F_PSK 2
#define IEEE80211_F_MFPR 4
#define IEEE80211_F_PBAR 8
#define IEEE80211_F_RSNON 16
#define IEEE80211_PROTO_RSN 2
#define IEEE80211_PROTO_WPA 1
#define IEEE80211_ELEMID_RSN 48
#define IEEE80211_ELEMID_RSNXE 244
#define IEEE80211_ELEMID_MDE 54
#define IEEE80211_ELEMID_FTE 55
#define IEEE80211_ELEMID_VENDOR 221
#define IEEE80211_STATUS_IE_INVALID 40
#define IEEE80211_STATUS_BAD_GROUP_CIPHER 41
#define IEEE80211_STATUS_BAD_PAIRWISE_CIPHER 42
#define IEEE80211_STATUS_RSN_IE_VER_UNSUP 44
#define IEEE80211_STATUS_SUCCESS 0
#define IEEE80211_NODE_TXRXPROT (IEEE80211_NODE_TXPROT | IEEE80211_NODE_RXPROT)
#define IEEE80211_S_ASSOC 3
#define IEEE80211_S_AUTH 2
#define IEEE80211_FC0_SUBTYPE_ASSOC_REQ 0
#define IEEE80211_FC0_SUBTYPE_REASSOC_REQ 0x20
#define IEEE80211_AUTH_ALG_FT 2
#define IEEE80211_FC0_SUBTYPE_AUTH 0xb0
#define RNSA_SUPP_PTKDONE 3
#define LINK_STATE_UP 1
#define ieee80211_pmksa_find(...) nullptr
#define IEEE80211_AUTH_ALG_SAE 3
#define IEEE80211_STATUS_UNSPECIFIED 1
#define IEEE80211_SEND_MGMT(...) (++starts)
#define ieee80211_new_state(ic,s,...) ((ic)->ic_state = (s))
#define ieee80211_delete_key(ic,ni,k) memset((k), 0, sizeof(*(k)))
#define mbuf_setlen(m,n) ((m)->bytes.resize(n))
static unsigned starts, set_count;
static const uint8_t IEEE80211_OUI[] = {0, 15, 172}, MICROSOFT_OUI[] = {0, 80, 242};
struct _ifnet {
    unsigned if_flags, if_ibytes, if_imcasts, if_snd, if_timer;
    void (*if_start)(_ifnet *);
};
struct ieee80211com {
    _ifnet ic_if;
    uint8_t ic_psk[32], ic_sae_password[64], ic_sae_identifier[254];
    unsigned ic_sae_password_len, ic_sae_identifier_len;
    unsigned ic_assoc_status;
    unsigned ic_mgt_timer;
    bool ic_auth_comeback_pending;
    ieee80211_assoc_wait ic_assoc_wait;
    bool ic_wcl_join_requested = true, ic_wcl_auth_completed = true;
    AirportWCL::JoinCandidates ic_wcl_candidates;
    uint8_t ic_des_bssid[6];
    int (*ic_newstate)(ieee80211com *, int, int);
    void (*ic_event_handler)(ieee80211com *, int, void *);
    bool ic_wcl_personal_transition;
    int ic_opmode;
    ieee80211_cipher ic_rsngroupcipher;
    unsigned ic_flags, ic_caps, ic_state, ic_rsnprotos, ic_rsnakms, ic_rsnciphers;
    int ic_def_txkey, ic_igtk_kid;
    ieee80211_cipher ic_rsngroupmgmtcipher;
    uint8_t ic_myaddr[6], ic_nonce[32];
    ieee80211_node *ic_bss;
    ieee80211_ft ic_ft;
    ieee80211_transition_policy ic_transition;
    ieee80211_key ic_nw_keys[6];
    int (*ic_set_key)(ieee80211com *, ieee80211_node *, ieee80211_key *);
    struct { unsigned is_rx_mgtdiscard, is_rx_auth_fail, is_rx_elem_toosmall, is_rx_nombuf, is_rx_eapol_key,
        is_rx_eapol_replay, is_rx_eapol_badmic; } ic_stats;
    bool link;
};
struct ieee80211_node {
    unsigned ni_rsnakms, ni_flags, ni_rsnciphers, ni_rsnprotos, ni_rsncaps;
    ieee80211_cipher ni_rsncipher, ni_rsngroupcipher, ni_rsngroupmgmtcipher;
    bool ni_has_mde, ni_sae_pk, ni_sae_pk_required, ni_personal_transition;
    uint16_t ni_mdid;
    uint8_t ni_ft_cap_policy, ni_essid[32], ni_esslen, ni_bssid[6];
    uint8_t ni_macaddr[6], ni_pmkid[16], ni_pmk[32], ni_rsnxe[18], ni_nonce[32], *ni_rsnie;
    ieee80211_ptk ni_ptk;
    ieee80211_key ni_pairwise_key;
    unsigned ni_port_valid, ni_replaycnt_ok, ni_assoc_fail, ni_rsn_supp_state;
    unsigned ni_fails;
    uint64_t ni_replaycnt;
    uint64_t ni_reqreplaycnt;
    unsigned ni_reqreplaycnt_ok, ni_key_count, ni_rsn_state, ni_rsn_gstate, ni_rsn_retries;
    uint16_t ni_sa_query_trid[5];
    int ni_sa_query_count;
    bool ni_sae_h2e_only;
    ieee80211_sae *ni_sae;
    void *ni_sa_query_to, *ni_unref_cb, *ni_unref_arg, *ni_eapol_to;
    size_t ni_unref_arg_size;
    uint8_t *ni_rsnie_tlv;
    uint32_t ni_rsnie_tlv_len;
    void *ni_addba_req_to[16];
    int ni_addba_req_intval[16];
    uint8_t ni_tx_ba[64], ni_rx_ba[64];
};
static void ieee80211_node_set_timeouts(ieee80211_node *);
#define ieee80211_ba_del(...)
#define ieee80211_ba_free(...)
#define timeout_del(...)
#define timeout_free(p) free(*(p))
#define timeout_set(...)
#define nitems(a) (sizeof(a) / sizeof((a)[0]))
struct ieee80211_pmk { uint8_t pmk_pmkid[16], pmk_key[32]; };
static int install(ieee80211com *, ieee80211_node *, ieee80211_key *) {
    ++set_count;
    return 0;
}
static void ieee80211_set_link_state(ieee80211com *ic, int state) { ic->link = state; }
static void ieee80211_prf(const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, uint8_t *, size_t) { assert(false); }
static void draw(void *p, size_t n) {
    for (size_t i = 0; i < n; ++i) ((uint8_t *)p)[i] = i;
}
#define arc4random_buf draw
static int ft_packet(size_t n, mbuf_t *out) {
    *out = new Packet{Bytes(n)};
    return 0;
}
#define mbuf_allocpacket(flags,n,chunks,out) ft_packet((n),(out))
