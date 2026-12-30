/* 802.11r FT-SAE, station side. One mobility domain per active interface.
 * No PMK-R0 or nonce is ever copied to a scan cache entry. */
#ifndef MTK_IEEE80211_FT_H
#define MTK_IEEE80211_FT_H

enum ieee80211_ft_phase {
    FT_IDLE, FT_INITIAL_ASSOC, FT_FOUR_WAY, FT_CONNECTED,
    FT_ROAM_PENDING, FT_AUTHENTICATING, FT_REASSOCIATING, FT_INSTALLING
};

struct ieee80211_ft {
    enum ieee80211_ft_phase phase;
    uint8_t ssid[32], ssid_len, sta[6], previous[6], target[6], mdie[5];
    uint8_t r0kh[48], r0kh_len, r1kh[6];
    uint8_t pmk_r0[32], r0_name[16], sae_pmkid[16];
    uint8_t ftie[257]; /* complete, validated (Re)Association Response FTIE */
    uint8_t gtk[40], igtk[46], rsc[6]; /* only until firmware enters RUN */
    unsigned pairwise, group, integrity;
    bool pk, h2e;
};

struct ieee80211com;
struct ieee80211_node;
struct ieee80211_ptk;

void ieee80211_ft_clear(struct ieee80211com *);
bool ieee80211_ft_prepare_rejoin(struct ieee80211com *, const uint8_t *, size_t,
    const uint8_t *, const uint8_t *, size_t, const uint8_t *, size_t);
int ieee80211_sae_auth_start(struct ieee80211com *, struct ieee80211_node *);
mbuf_t ieee80211_ft_build_auth(struct ieee80211com *, struct ieee80211_node *);
void ieee80211_ft_rx_auth(struct ieee80211com *, struct ieee80211_node *,
    const uint8_t *, size_t, uint16_t);
uint8_t *ieee80211_ft_add_request(struct ieee80211com *, struct ieee80211_node *,
    uint8_t *, const uint8_t *);
bool ieee80211_ft_assoc_response(struct ieee80211com *, struct ieee80211_node *,
    const uint8_t *, size_t, bool);
bool ieee80211_ft_verify_m3(struct ieee80211com *, struct ieee80211_node *,
    const uint8_t *, const uint8_t *, const uint8_t *);
int ieee80211_ft_install_keys(struct ieee80211com *, struct ieee80211_node *);

#endif
