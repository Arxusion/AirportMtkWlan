#pragma once
#define IEEE80211_STA_ONLY
#define IEEE80211_S_SCAN 1
#define IEEE80211_S_RUN 4
#define IEEE80211_M_STA 1
#define RSNA_SUPP_INITIALIZE 0
#define RSNA_SUPP_PTKSTART 1
#define RSNA_SUPP_PTKNEGOTIATING 2
#define IEEE80211_REASON_AUTH_LEAVE 3
#define IEEE80211_REASON_RSN_DIFFERENT_IE 17
#define IEEE80211_REASON_BAD_PAIRWISE_CIPHER 19
#define IFF_DEBUG 0
#define MCLBYTES 2048
#define LLC_SNAPFRAMELEN 8
#define ETHERTYPE_PAE 0x888e
#define MT_DATA 1
#define ieee80211_pmksa_add(...) abort()
#define SHA1_DIGEST_LENGTH 20
#define mbuf_pkthdr_setlen(m,n) ((m)->bytes.resize(n))
static size_t refuse_pullup;
static int mbuf_pullup(mbuf_t *m, size_t n) {
    if (refuse_pullup == n) {
        delete *m;
        *m = nullptr;
        return ENOMEM;
    }
    (*m)->first = SIZE_MAX;
    return 0;
}
#define mbuf_gethdr(flags,type,out) ft_packet(MCLBYTES, out)
#define mbuf_get_mhlen() MCLBYTES
#define mbuf_mclget(...) abort()
#define mbuf_flags(m) 1
#define MBUF_EXT 1
#define mbuf_free(m) (delete (m), nullptr)
#define mbuf_data(m) ((m)->bytes.data())
#define mbuf_setdata(m,p,n) ((m)->bytes.resize(n))
#define mbuf_prepend(m,n,flags) ((*(m))->bytes.insert((*(m))->bytes.begin(),(n),0), 0)
#define panic(...) abort()
#define ieee80211_add_wpa(...) (abort(), nullptr)
#define HMAC_MD5_Init(...) abort()
#define HMAC_MD5_Update(...) abort()
#define HMAC_MD5_Final(...) abort()
#define HMAC_SHA1_Init(...) abort()
#define HMAC_SHA1_Update(...) abort()
#define HMAC_SHA1_Final(...) abort()
#define rc4_crypt(...) abort()
#define rc4_keysetup(...) abort()
#define rc4_skip(...) abort()
struct rc4_ctx {};
union ANY_CTX { AES_CMAC_CTX cmac; };
struct ether_header { uint8_t ether_dhost[6], ether_shost[6]; uint16_t ether_type; } __packed;
mbuf_t ieee80211_get_eapol_key(int, int, u_int);
static Bytes tx;
static int ifq_enqueue(unsigned *, mbuf_t m) {
    assert(tx.empty());
    tx = m->bytes;
    delete m;
    return 0;
}
void ieee80211_recv_wpa_group_msg1(ieee80211com *, ieee80211_eapol_key *, ieee80211_node *) {
    abort();
}
