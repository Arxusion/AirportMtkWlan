#pragma once

#define IEEE80211_ADDR_EQ(a,b) (!memcmp(a,b,6))
#define IEEE80211_ELEMID_TIE 56
#define IEEE80211_STATUS_TRY_AGAIN_LATER 30
#define IEEE80211_EVT_STA_ASSOC_DONE 1
#define IEEE80211_TRANS_WAIT 5
#define LE_READ_4(p) read_le(p,4)
#define IFF_RUNNING 0x40

struct CTimeout {
    void (*fn)(void *);
    void *arg;
    int ms;
} assocTimer;
static bool timerFails;
static int sendResult, sends, acceptedHeaders;
static int assocSend(int type, int arg) {
    assert(type == IEEE80211_FC0_SUBTYPE_ASSOC_REQ && !arg);
    ++sends;
    return sendResult;
}
#undef IEEE80211_SEND_MGMT
#define IEEE80211_SEND_MGMT(ic, ni, type, arg) assocSend(type, arg)
#undef timeout_del
#undef timeout_set
#define timeout_set(to, cb, arg) do { assocTimer = {cb, arg, 0}; *(to) = &assocTimer; } while (0)
#define timeout_del(to) ((*(to))->ms = 0)
#define timeout_add_msec(to, delay) (!timerFails && ((*(to))->ms = (delay)))
