#pragma once
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/types.h>
#include <vector>
#include <crypto/aes.h>
#include <crypto/cmac.h>
#include <crypto/gmac.h>

#define betoh32(x) __builtin_bswap32(x)
#define htobe32(x) __builtin_bswap32(x)
#define MIN(x,y) ((x) < (y) ? (x) : (y))
#define explicit_bzero(p,n) memset(p,0,n)
#define timingsafe_bcmp memcmp
#define malloc(n,...) calloc(1,n)
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_NUM_TID 16
#define IEEE80211_FC0_TYPE_MASK 12
#define IEEE80211_FC0_TYPE_DATA 8
#define IEEE80211_FC0_TYPE_MGT 0
#define IEEE80211_FC0_SUBTYPE_MASK 240
#define IEEE80211_FC0_SUBTYPE_QOS 128
#define IEEE80211_FC1_RETRY 8
#define IEEE80211_FC1_PWR_MGT 16
#define IEEE80211_FC1_MORE_DATA 32
#define IEEE80211_FC1_PROTECTED 64
#define IEEE80211_FC1_ORDER 128
#define IEEE80211_WEP_EXTIV 32
#define IEEE80211_QOS_TID 15
#define IEEE80211_ELEMID_MMIE 76
#define IEEE80211_ADDR_COPY(a,b) memcpy(a,b,6)
#define IEEE80211_IS_MULTICAST(a) ((a)[0] & 1)
static uint64_t read_le(const uint8_t *p, int n) {
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
#define LE_READ_2(p) read_le(p,2)
#define LE_READ_6(p) read_le(p,6)
#define LE_WRITE_2(p,v) do { uint16_t x = v; memcpy(p, &x, 2); } while (0)
#define LE_WRITE_6(p,v) do { uint64_t x = v; memcpy(p, &x, 6); } while (0)
struct ieee80211_frame {
    uint8_t i_fc[2], dur[2], i_addr1[6], i_addr2[6], i_addr3[6], i_seq[2];
};
struct ieee80211_frame_addr4 : ieee80211_frame { uint8_t i_addr4[6]; };
static bool ieee80211_has_qos(const ieee80211_frame *w) { return (w->i_fc[0] & 0x8c) == 0x88; }
static bool ieee80211_has_addr4(const ieee80211_frame *w) { return (w->i_fc[1] & 3) == 3; }
static unsigned ieee80211_get_hdrlen(const ieee80211_frame *w) {
    return 24 + 6 * ieee80211_has_addr4(w) + 2 * ieee80211_has_qos(w);
}
static uint8_t ieee80211_get_qos(const ieee80211_frame *w) {
    return ((const uint8_t *)w)[ieee80211_get_hdrlen(w) - 2];
}
using Bytes = std::vector<uint8_t>;
struct Packet {
    Bytes bytes;
    size_t first = SIZE_MAX;
};
using mbuf_t = Packet *;
#define MBUF_DONTWAIT 0
#define mtod(m,t) ((t)(m)->bytes.data())
static int mbuf_allocpacket(int, size_t n, void *, mbuf_t *out) {
    *out = new Packet;
    (*out)->bytes.reserve(n);
    return 0;
}
static size_t mbuf_pkthdr_len(mbuf_t m) { return m->bytes.size(); }
static size_t mbuf_len(mbuf_t m) { return MIN(m->first, m->bytes.size()); }
static void mbuf_pkthdr_setlen(mbuf_t m, size_t n) { assert(m->bytes.size() == n); }
static int m_dup_pkthdr(mbuf_t, mbuf_t, int) { return 0; }
static int mbuf_copyback(mbuf_t m, size_t pos, size_t n, const void *p, int) {
    if (pos + n > m->bytes.size()) m->bytes.resize(pos + n);
    memcpy(m->bytes.data() + pos, p, n);
    return 0;
}
static int mbuf_copydata(mbuf_t m, size_t pos, size_t n, void *p) {
    if (pos > m->bytes.size() || n > m->bytes.size() - pos) return EINVAL;
    memcpy(p, m->bytes.data() + pos, n);
    return 0;
}
static void mbuf_freem(mbuf_t m) { delete m; }
static void mbuf_adj(mbuf_t m, int n) {
    if (n > 0) {
        assert(size_t(n) <= m->bytes.size());
        m->bytes.erase(m->bytes.begin(), m->bytes.begin() + n);
        return;
    }
    assert(n < 0 && m->bytes.size() >= size_t(-n));
    m->bytes.resize(m->bytes.size() + n);
}
