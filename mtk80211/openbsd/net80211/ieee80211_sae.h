//
//  ieee80211_sae.h
//  SimpleMtkWlan / AirportMtkWlan
//
//  WPA3-Personal SAE (Simultaneous Authentication of Equals / Dragonfly)
//  RFC 7664 / IEEE 802.11-2016 Section 12.4
//

#ifndef _NET80211_IEEE80211_SAE_H_
#define _NET80211_IEEE80211_SAE_H_

#define IEEE80211_SAE_GROUP_P256 19

enum sae_state {
    SAE_STATE_NOTHING = 0,
    SAE_STATE_COMMITTED = 1,
    SAE_STATE_CONFIRMED = 2,
    SAE_STATE_ACCEPTED = 3
};

#define IEEE80211_SAE_GROUP_P384 20
#define IEEE80211_SAE_GROUP_P521 21
#define IEEE80211_SAE_TOKEN_REQUEST 76
#define IEEE80211_SAE_GROUP_REJECTED 77
#define IEEE80211_SAE_H2E 126
#define IEEE80211_SAE_PK 127
#define IEEE80211_SAE_ID_EXT 33
#define IEEE80211_SAE_REJECTED_EXT 92
#define IEEE80211_SAE_TOKEN_EXT 93
#define IEEE80211_SAE_SYNC_LIMIT 5

struct ieee80211_sae {
    enum sae_state state;
    uint16_t group;
    uint16_t send_confirm;
    uint8_t sync;
    uint8_t prime_len;
    uint8_t hash_len;
    bool h2e;
    bool pk;
    bool have_peer_commit;

    /* Fixed upper bounds for P-521. Only prime_len octets per coordinate. */
    uint8_t own[3 * 66];
    uint8_t peer[3 * 66];
    uint8_t rand_sta[66];
    uint8_t pwe[1 + 2 * 66];
    uint8_t kck[64];
    uint8_t kek[64]; /* SAE-PK only */
    uint8_t pmk[32];
    uint8_t pmkid[16];

    uint8_t token_len;
    uint8_t token[254];
    uint8_t rejected_len;
    uint8_t rejected[4]; /* Groups 19 and 20 before trying 21 */
};

struct ieee80211com;
struct ieee80211_node;

#ifdef __cplusplus
extern "C" {
#endif

int     ieee80211_sae_start(struct ieee80211com *ic, struct ieee80211_node *ni);
void    ieee80211_sae_free(struct ieee80211_node *ni);
mbuf_t  ieee80211_sae_build_commit(struct ieee80211com *ic, struct ieee80211_node *ni);
mbuf_t  ieee80211_sae_build_confirm(struct ieee80211com *ic, struct ieee80211_node *ni);
void    ieee80211_sae_rx_auth(struct ieee80211com *ic, mbuf_t m, struct ieee80211_node *ni,
                              uint16_t seq, uint16_t status);

#ifdef __cplusplus
}
#endif

#endif /* _NET80211_IEEE80211_SAE_H_ */
