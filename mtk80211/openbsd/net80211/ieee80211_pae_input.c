//
//  ieee80211_pae_input.c
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/3/24.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

/*
 * Copyright (C) 2020  钟先耀
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
/*	$OpenBSD: ieee80211_pae_input.c,v 1.33 2019/09/02 12:54:21 stsp Exp $	*/

/*-
 * Copyright (c) 2007,2008 Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * This code implements the 4-Way Handshake and Group Key Handshake protocols
 * (both Supplicant and Authenticator Key Receive state machines) defined in
 * IEEE Std 802.11-2007 section 8.5.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/kernel.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/errno.h>

#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>

#include <netinet/in.h>
#include <netinet/if_ether.h>
#include <sys/_arc4random.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_priv.h>

void	ieee80211_recv_4way_msg1(struct ieee80211com *,
                                 struct ieee80211_eapol_key *, struct ieee80211_node *);
#ifndef IEEE80211_STA_ONLY
void	ieee80211_recv_4way_msg2(struct ieee80211com *,
                                 struct ieee80211_eapol_key *, struct ieee80211_node *,
                                 const u_int8_t *);
#endif
int	ieee80211_must_update_group_key(struct ieee80211_key *, const uint8_t *,
                                    int);
void	ieee80211_recv_4way_msg3(struct ieee80211com *,
                                 struct ieee80211_eapol_key *, struct ieee80211_node *);
#ifndef IEEE80211_STA_ONLY
void	ieee80211_recv_4way_msg4(struct ieee80211com *,
                                 struct ieee80211_eapol_key *, struct ieee80211_node *);
void	ieee80211_recv_4way_msg2or4(struct ieee80211com *,
                                    struct ieee80211_eapol_key *, struct ieee80211_node *);
#endif
void	ieee80211_recv_rsn_group_msg1(struct ieee80211com *,
                                      struct ieee80211_eapol_key *, struct ieee80211_node *);
void	ieee80211_recv_wpa_group_msg1(struct ieee80211com *,
                                      struct ieee80211_eapol_key *, struct ieee80211_node *);
#ifndef IEEE80211_STA_ONLY
void	ieee80211_recv_group_msg2(struct ieee80211com *,
                                  struct ieee80211_eapol_key *, struct ieee80211_node *);
void	ieee80211_recv_eapol_key_req(struct ieee80211com *,
                                     struct ieee80211_eapol_key *, struct ieee80211_node *);
#endif

/* RX and the completion of firmware association can be delivered in either
 * order. Retain the already parsed M1, never a key or a node reference.
 * The ordinary M1 handler still checks replay counters, KDEs and the PMK. */
void
ieee80211_assoc_run(struct ieee80211com *ic)
{
    auto &a = ic->ic_assoc_wait;
    mbuf_t m = __atomic_exchange_n(&a.m1, nullptr, __ATOMIC_ACQ_REL);
    auto *ni = ic->ic_bss;
    const bool resume = m && ic->ic_state == IEEE80211_S_RUN && a.phase == a.Accepted &&
        ieee80211_assoc_current(ic, ni) && (ic->ic_flags & IEEE80211_F_RSNON) &&
        ni->ni_rsnprotos == IEEE80211_PROTO_RSN &&
        (!ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms) ||
         (ni->ni_flags & IEEE80211_NODE_MFP)) &&
        ni->ni_rsn_supp_state == RSNA_SUPP_PTKSTART && !ni->ni_port_valid;
    a.phase = a.Idle;
    if (resume) {
        XYLog("4way msg1: resuming after association\n");
        ieee80211_recv_4way_msg1(ic, mtod(m, struct ieee80211_eapol_key *), ni);
    }
    if (m)
        mbuf_freem(m);
}

/*
 * Process an incoming EAPOL frame.  Notice that we are only interested in
 * EAPOL-Key frames with an IEEE 802.11 or WPA descriptor type.
 */
void
ieee80211_eapol_key_input(struct ieee80211com *ic, mbuf_t m,
                          struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    struct _ifnet *ifp = &ic->ic_if;
    struct ether_header *eh;
    struct ieee80211_eapol_key *key = NULL;
    bool from_ap = false;
    u_int16_t info = 0, desc = 0;
    int totlen = 0, bodylen = 0, paylen = 0;

/* Drop-point diagnostics: a silent `goto done` here is why the 4-way
 * handshake can appear to hang on enterprise networks. */
#define EAPOL_KEY_DROP(reason)                                                  \
    do {                                                                        \
        XYLog("eapol_key_input: DROP %s (plen=%zu type=%u desc=%u info=0x%04x " \
              "bodylen=%d totlen=%d paylen=%d rsnprotos=0x%x akms=0x%x "        \
              "cipher=0x%x groupcipher=0x%x)\n",                                \
              (reason), mbuf_pkthdr_len(m),                                     \
              key ? key->type : 0xff, key ? key->desc : 0xff, info,             \
              bodylen, totlen, paylen, ni->ni_rsnprotos, ni->ni_rsnakms,        \
              ni->ni_rsncipher, ni->ni_rsngroupcipher);                         \
        goto done;                                                              \
    } while (0)

    ifp->if_ibytes += mbuf_pkthdr_len(m);

    if (mbuf_pkthdr_len(m) < sizeof(*eh))
        EAPOL_KEY_DROP("short Ethernet header");
    if (mbuf_len(m) < sizeof(*eh) && mbuf_pullup(&m, sizeof(*eh))) {
        ic->ic_stats.is_rx_nombuf++;
        return; /* XNU consumes the chain on pullup failure. */
    }
    eh = mtod(m, struct ether_header *);
    /* mbuf_adj and mbuf_pullup below can invalidate the Ethernet header. */
    from_ap = !memcmp(eh->ether_shost, ni->ni_bssid, IEEE80211_ADDR_LEN) &&
        !memcmp(eh->ether_dhost, ic->ic_myaddr, IEEE80211_ADDR_LEN);
    if (ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms) &&
        (ni != ic->ic_bss || memcmp(eh->ether_dhost, ic->ic_myaddr, IEEE80211_ADDR_LEN)))
        EAPOL_KEY_DROP("not for current SAE association");
    XYLog("eapol_key_input: ether_type=0x%04x dhost=%s\n",
          ntohs(eh->ether_type), ether_sprintf(eh->ether_dhost));
    if (IEEE80211_IS_MULTICAST(eh->ether_dhost)) {
        ifp->if_imcasts++;
        EAPOL_KEY_DROP("multicast dhost");
    }
    mbuf_adj(m, sizeof(*eh));

    if (mbuf_pkthdr_len(m) < sizeof(*key))
        EAPOL_KEY_DROP("short packet");
    if (mbuf_len(m) < sizeof(*key) &&
        (mbuf_pullup(&m, sizeof(*key)))) {
        ic->ic_stats.is_rx_nombuf++;
        return; /* mbuf_pullup consumed the chain */
    }
    key = mtod(m, struct ieee80211_eapol_key *);
    XYLog("eapol_key_input: key type=%u desc=%u\n", key->type, key->desc);

    if (key->type != EAPOL_KEY)
        EAPOL_KEY_DROP("not EAPOL_KEY");
    ic->ic_stats.is_rx_eapol_key++;

    if ((ni->ni_rsnprotos == IEEE80211_PROTO_RSN &&
         key->desc != EAPOL_KEY_DESC_IEEE80211) ||
        (ni->ni_rsnprotos == IEEE80211_PROTO_WPA &&
         key->desc != EAPOL_KEY_DESC_WPA))
        EAPOL_KEY_DROP("descriptor/rsnprotos mismatch");

    /* check packet body length */
    bodylen = BE_READ_2(key->len);
    totlen = 4 + bodylen;
    if (totlen < sizeof(*key) || mbuf_pkthdr_len(m) < totlen || totlen > MCLBYTES)
        EAPOL_KEY_DROP("body length");

    /* check key data length */
    paylen = BE_READ_2(key->paylen);
    if (paylen > totlen - sizeof(*key))
        EAPOL_KEY_DROP("key data length");

    info = BE_READ_2(key->info);
    if (ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
        if (paylen != totlen - sizeof(*key) || !(ni->ni_flags & IEEE80211_NODE_MFP) ||
            !(info & EAPOL_KEY_KEYACK) || (info & (EAPOL_KEY_ERROR | EAPOL_KEY_REQUEST | EAPOL_KEY_SMK)))
            EAPOL_KEY_DROP("invalid SAE Key frame");
        if (!(info & EAPOL_KEY_KEYMIC) &&
            (!(info & EAPOL_KEY_PAIRWISE) ||
             (info & (EAPOL_KEY_INSTALL | EAPOL_KEY_ENCRYPTED | EAPOL_KEY_SECURE))))
            EAPOL_KEY_DROP("invalid SAE message 1 flags");
        if (!(info & EAPOL_KEY_PAIRWISE) && !(info & EAPOL_KEY_SECURE))
            EAPOL_KEY_DROP("unsecured SAE group key");
    }

    /* discard EAPOL-Key frames with an unknown descriptor version */
    desc = info & EAPOL_KEY_VERSION_MASK;
    if (ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
        if (ni->ni_rsnprotos != IEEE80211_PROTO_RSN ||
            !ieee80211_is_aes_cipher(ni->ni_rsncipher) ||
            !ieee80211_is_aes_cipher(ni->ni_rsngroupcipher) ||
            desc != EAPOL_KEY_DESC_AKM_DEFINED)
            EAPOL_KEY_DROP("SAE needs RSN AES and AKM-defined version");
    } else if (desc < EAPOL_KEY_DESC_V1 || desc > EAPOL_KEY_DESC_V3) {
        EAPOL_KEY_DROP("unknown key version");
    } else if (ieee80211_is_sha256_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
        if (desc != EAPOL_KEY_DESC_V3)
            EAPOL_KEY_DROP("sha256 akm needs v3");
    } else if (ieee80211_is_aes_cipher(ni->ni_rsncipher) ||
               ieee80211_is_aes_cipher(ni->ni_rsngroupcipher)) {
        if (desc != EAPOL_KEY_DESC_V2)
            EAPOL_KEY_DROP("ccmp needs v2");
    }

    /* make sure the key data field is contiguous */
    if (mbuf_len(m) < totlen && mbuf_pullup(&m, totlen)) {
        ic->ic_stats.is_rx_nombuf++;
        return; /* mbuf_pullup consumed the chain */
    }
    key = mtod(m, struct ieee80211_eapol_key *);

    /* determine message type (see 8.5.3.7) */
    if (info & EAPOL_KEY_REQUEST) {
        XYLog("eapol_key_input: dispatch EAPOL-Key Request\n");
#ifndef IEEE80211_STA_ONLY
        /* EAPOL-Key Request frame */
        ieee80211_recv_eapol_key_req(ic, key, ni);
#endif
    } else if (info & EAPOL_KEY_PAIRWISE) {
        /* 4-Way Handshake */
        if (info & EAPOL_KEY_KEYMIC) {
            if (info & EAPOL_KEY_KEYACK) {
                XYLog("eapol_key_input: dispatch 4-way msg 3/4\n");
                ieee80211_recv_4way_msg3(ic, key, ni);
            }
#ifndef IEEE80211_STA_ONLY
            else {
                XYLog("eapol_key_input: dispatch 4-way msg 2or4\n");
                ieee80211_recv_4way_msg2or4(ic, key, ni);
            }
#endif
        } else if (info & EAPOL_KEY_KEYACK) {
            const auto akm = (enum ieee80211_akm)ni->ni_rsnakms;
            auto &a = ic->ic_assoc_wait;
            if (ic->ic_state == IEEE80211_S_ASSOC && a.phase != a.Idle &&
                ni->ni_rsnprotos == IEEE80211_PROTO_RSN &&
                (ieee80211_is_psk_akm(akm) || ieee80211_is_sae_akm(akm))) {
                if (!from_ap || !ieee80211_assoc_current(ic, ni) ||
                    a.phase == a.Comeback || ni->ni_port_valid ||
                    (ni->ni_rsn_supp_state != RSNA_SUPP_INITIALIZE &&
                     ni->ni_rsn_supp_state != RSNA_SUPP_PTKSTART) ||
                    !(ic->ic_flags & IEEE80211_F_RSNON) ||
                    (ieee80211_is_sae_akm(akm) && !(ni->ni_flags & IEEE80211_NODE_PMK)) ||
                    (info & (EAPOL_KEY_ERROR | EAPOL_KEY_SMK | EAPOL_KEY_INSTALL |
                             EAPOL_KEY_ENCRYPTED | EAPOL_KEY_SECURE)) ||
                    paylen != totlen - sizeof(*key))
                    EAPOL_KEY_DROP("invalid early M1");
                mbuf_t prior = __atomic_exchange_n(&a.m1, m, __ATOMIC_ACQ_REL);
                if (prior)
                    mbuf_freem(prior);
                XYLog("4way msg1: deferred until association completes\n");
                return;
            }
            XYLog("eapol_key_input: dispatch 4-way msg 1/4\n");
            ieee80211_recv_4way_msg1(ic, key, ni);
        } else {
            XYLog("eapol_key_input: DROP pairwise without MIC/ACK\n");
        }
    } else {
        /* Group Key Handshake */
        if (!(info & EAPOL_KEY_KEYMIC))
            EAPOL_KEY_DROP("group key without MIC");
        if (info & EAPOL_KEY_KEYACK) {
            XYLog("eapol_key_input: dispatch group msg1 (%s)\n",
                  key->desc == EAPOL_KEY_DESC_WPA ? "WPA" : "RSN");
            if (key->desc == EAPOL_KEY_DESC_WPA)
                ieee80211_recv_wpa_group_msg1(ic, key, ni);
            else
                ieee80211_recv_rsn_group_msg1(ic, key, ni);
        }
#ifndef IEEE80211_STA_ONLY
        else {
            XYLog("eapol_key_input: dispatch group msg2\n");
            ieee80211_recv_group_msg2(ic, key, ni);
        }
#endif
    }
done:
    mbuf_freem(m);
#undef EAPOL_KEY_DROP
}

/*
 * Process Message 1 of the 4-Way Handshake (sent by Authenticator).
 */
void
ieee80211_recv_4way_msg1(struct ieee80211com *ic,
                         struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    struct ieee80211_ptk tptk;
    struct ieee80211_pmk *pmk;
    const u_int8_t *frm, *efrm;
    const u_int8_t *pmkid;
    
#ifndef IEEE80211_STA_ONLY
    if (ic->ic_opmode != IEEE80211_M_STA &&
        ic->ic_opmode != IEEE80211_M_IBSS) {
        XYLog("4way msg1: DROP opmode=%d\n", ic->ic_opmode);
        return;
    }
#endif
    /*
     * Message 1 is always expected while RSN is active since some
     * APs will rekey the PTK by sending Msg1/4 after some time.
     */
    if (ni->ni_rsn_supp_state == RSNA_SUPP_INITIALIZE) {
        XYLog("4way msg1: DROP supp_state INITIALIZE\n");
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_supp_state));
        return;
    }
    /* enforce monotonicity of key request replay counter */
    if (ni->ni_replaycnt_ok &&
        BE_READ_8(key->replaycnt) <= ni->ni_replaycnt) {
        XYLog("4way msg1: DROP replay cnt=%llu last=%llu\n",
              (unsigned long long)BE_READ_8(key->replaycnt),
              (unsigned long long)ni->ni_replaycnt);
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    
    /* parse key data field (may contain an encapsulated PMKID) */
    frm = (const u_int8_t *)&key[1];
    efrm = frm + BE_READ_2(key->paylen);
    
    pmkid = NULL;
    while (frm < efrm) {
        if (efrm - frm < 2 || efrm - frm < 2 + frm[1])
            return;
        switch (frm[0]) {
            case IEEE80211_ELEMID_VENDOR:
                if (frm[1] < 4)
                    break;
                if (memcmp(&frm[2], IEEE80211_OUI, 3) == 0) {
                    switch (frm[5]) {
                        case IEEE80211_KDE_PMKID:
                            if (pmkid) return;
                            pmkid = frm;
                            break;
                    }
                }
                break;
        }
        frm += 2 + frm[1];
    }
    /* check that the PMKID KDE is valid (if present) */
    if (pmkid != NULL && pmkid[1] != 4 + 16) {
        XYLog("4way msg1: DROP bad PMKID KDE len=%u\n", pmkid[1]);
        return;
    }

    if (ieee80211_is_8021x_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
        /* retrieve the PMK for this (AP,PMKID) */
        pmk = ieee80211_pmksa_find(ic, ni,
                                   (pmkid != NULL) ? &pmkid[6] : NULL);
        if (pmk == NULL) {
            XYLog("4way msg1: DROP no PMK for %s (pmkid=%d akm=0x%x)\n",
                  ether_sprintf(ni->ni_macaddr), pmkid != NULL,
                  ni->ni_rsnakms);
            DPRINTF(("no PMK available for %s\n",
                     ether_sprintf(ni->ni_macaddr)));
            return;
        }
        memcpy(ni->ni_pmk, pmk->pmk_key, IEEE80211_PMK_LEN);
    } else if (ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
        /* Confirm (or a validated PMKSA) owns the SAE PMK. */
        if (!(ni->ni_flags & IEEE80211_NODE_PMK) ||
            (pmkid && timingsafe_bcmp(pmkid + 6, ni->ni_pmkid, IEEE80211_PMKID_LEN) &&
             (ni->ni_rsnakms != IEEE80211_AKM_FT_SAE || ic->ic_ft.phase != FT_FOUR_WAY ||
              timingsafe_bcmp(pmkid + 6, ic->ic_ft.sae_pmkid, IEEE80211_PMKID_LEN))))
            return;
    } else
        memcpy(ni->ni_pmk, ic->ic_psk, IEEE80211_PMK_LEN);
    ni->ni_flags |= IEEE80211_NODE_PMK;

    XYLog("4-way msg 1/4 from %s%s\n", ether_sprintf(ni->ni_macaddr),
          ni->ni_rsn_supp_state == RSNA_SUPP_PTKNEGOTIATING ? " (repeat)" : "");

    /* A retry of M1 with the same ANonce gets the original SNonce.
     * Always draw a fresh nonce when a new handshake starts. */
    if (ni->ni_rsn_supp_state != RSNA_SUPP_PTKNEGOTIATING ||
        memcmp(ni->ni_nonce, key->nonce, EAPOL_KEY_NONCE_LEN))
        arc4random_buf(ic->ic_nonce, EAPOL_KEY_NONCE_LEN);
    memcpy(ni->ni_nonce, key->nonce, EAPOL_KEY_NONCE_LEN);

    /* TPTK = CalcPTK(PMK, ANonce, SNonce) */
    ieee80211_derive_ptk((enum ieee80211_akm)ni->ni_rsnakms, ni->ni_rsncipher,
        ni->ni_pmk, ni->ni_macaddr,
                         ic->ic_myaddr, ni->ni_nonce, ic->ic_nonce, &tptk);
    
    /* We are now expecting a new pairwise key. */
    ni->ni_flags |= IEEE80211_NODE_RSN_NEW_PTK;
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 1, 4, "4-way",
              ether_sprintf(ni->ni_macaddr));
    
    /* send message 2 to authenticator using TPTK */
    {
        int rv = ieee80211_send_4way_msg2(ic, ni, key->replaycnt, &tptk);
        explicit_bzero(&tptk, sizeof(tptk));
        XYLog("4way msg1: sent msg 2/4 rv=%d\n", rv);
    }
}

#ifndef IEEE80211_STA_ONLY
/*
 * Process Message 2 of the 4-Way Handshake (sent by Supplicant).
 */
void
ieee80211_recv_4way_msg2(struct ieee80211com *ic,
                         struct ieee80211_eapol_key *key, struct ieee80211_node *ni,
                         const u_int8_t *rsnie)
{
    XYLog("%s\n", __FUNCTION__);
    struct ieee80211_ptk tptk;
    
    if (ic->ic_opmode != IEEE80211_M_HOSTAP &&
        ic->ic_opmode != IEEE80211_M_IBSS)
        return;
    
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_state != RSNA_PTKSTART &&
        ni->ni_rsn_state != RSNA_PTKCALCNEGOTIATING) {
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_state));
        return;
    }
    ni->ni_rsn_state = RSNA_PTKCALCNEGOTIATING;
    
    /* NB: replay counter has already been verified by caller */
    
    /* PTK = CalcPTK(ANonce, SNonce) */
    ieee80211_derive_ptk((enum ieee80211_akm)ni->ni_rsnakms, ni->ni_rsncipher,
        ni->ni_pmk, ic->ic_myaddr,
                         ni->ni_macaddr, ni->ni_nonce, key->nonce, &tptk);
    
    /* check Key MIC field using KCK */
    if (ieee80211_eapol_key_check_mic(key, tptk.kck) != 0) {
        DPRINTF(("key MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;    /* will timeout.. */
    }
    
    timeout_del(&ni->ni_eapol_to);
    ni->ni_rsn_state = RSNA_PTKCALCNEGOTIATING_2;
    ni->ni_rsn_retries = 0;
    
    /* install TPTK as PTK now that MIC is verified */
    memcpy(&ni->ni_ptk, &tptk, sizeof(tptk));
    
    /*
     * The RSN IE must match bit-wise with what the STA included in its
     * (Re)Association Request.
     */
    if (ni->ni_rsnie == NULL || rsnie[1] != ni->ni_rsnie[1] ||
        memcmp(rsnie, ni->ni_rsnie, 2 + rsnie[1]) != 0) {
        IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_DEAUTH,
                            IEEE80211_REASON_RSN_DIFFERENT_IE);
        ieee80211_node_leave(ic, ni);
        return;
    }
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 2, 4, "4-way",
              ether_sprintf(ni->ni_macaddr));
    
    /* send message 3 to supplicant */
    (void)ieee80211_send_4way_msg3(ic, ni);
}
#endif	/* IEEE80211_STA_ONLY */

/* 
 * Check if a group key must be updated with a new GTK from an EAPOL frame.
 * Manipulated group key handshake messages could trick clients into
 * reinstalling an already used group key and hence lower or reset the
 * associated replay counter. This check prevents such attacks.
 */
int
ieee80211_must_update_group_key(struct ieee80211_key *k, const uint8_t *gtk,
                                int len)
{
    XYLog("%s\n", __FUNCTION__);
    return (k->k_cipher == IEEE80211_CIPHER_NONE || k->k_len != len ||
            timingsafe_bcmp(k->k_key, gtk, len) != 0);
}

/* Strip the optional 0xdd + zero octets used for AES key-wrap alignment.
 * Never let a truncated element hide a missing KDE or a partial RSNXE. */
static const uint8_t *
ieee80211_key_data_end(const uint8_t *p, size_t n)
{
    while (n) {
        if (p[0] == IEEE80211_ELEMID_VENDOR && (n == 1 || !p[1])) {
            for (size_t i = 1; i < n; ++i)
                if (p[i])
                    return NULL;
            return p;
        }
        if (n < 2 || size_t(2 + p[1]) > n)
            return NULL;
        const size_t len = 2 + p[1];
        p += len;
        n -= len;
    }
    return p;
}

/* Check both KDEs before acknowledging or installing any part of the key set. */
static int
ieee80211_valid_group_kdes(const struct ieee80211_node *ni, const uint8_t *gtk,
    const uint8_t *igtk, const char *stage)
{
    const int glen = ieee80211_cipher_keylen(ni->ni_rsngroupcipher);
    if (!gtk || !glen || gtk[1] != 6 + glen) {
        XYLog("%s: DROP missing or invalid GTK KDE\n", stage);
        return 0;
    }
    if (!igtk) {
        if (!(ni->ni_flags & IEEE80211_NODE_MFP) ||
            (ni->ni_flags & IEEE80211_NODE_RXMGMTPROT))
            return 1;
        XYLog("%s: DROP missing IGTK KDE\n", stage);
        return 0;
    }
    const enum ieee80211_cipher cipher = ni->ni_rsngroupmgmtcipher;
    if (!(ni->ni_flags & IEEE80211_NODE_MFP) ||
        !ieee80211_is_bip_cipher(cipher))
        return 0;
    /* KDE length covers the selector, Key ID, IPN and negotiated IGTK. */
    const unsigned expected = 4 + 2 + 6 + ieee80211_cipher_keylen(cipher);
    if (igtk[1] != expected) {
        XYLog("%s: IGTK KDE invalid len=%u (expected %u) gmcipher=%u kid=%u\n",
              stage, (unsigned)igtk[1], expected, (unsigned)cipher,
              igtk[1] >= 8 ? (unsigned)LE_READ_2(igtk + 6) : 0U);
        return 0;
    }
    const unsigned kid = LE_READ_2(igtk + 6);
    if (kid != 4 && kid != 5) {
        XYLog("%s: unsupported IGTK id %u (gmcipher=%u)\n",
              stage, kid, (unsigned)cipher);
        return 0;
    }
    return 1;
}

/* Replacing a key releases its software schedule without deleting the new
 * hardware slot. A repeat with identical key material preserves every PN. */
static int
ieee80211_install_group_kdes(struct ieee80211com *ic, struct ieee80211_node *ni,
    const uint8_t *gtk, const uint8_t *igtk, const uint8_t *rsc, int *deferred)
{
    for (unsigned integrity = 0; integrity <= (igtk != NULL); ++integrity) {
        const unsigned kid = integrity ? LE_READ_2(igtk + 6) : (gtk[6] & 3);
        const uint8_t *key = integrity ? igtk + 14 : gtk + 8;
        const enum ieee80211_cipher cipher = integrity ?
            ni->ni_rsngroupmgmtcipher : ni->ni_rsngroupcipher;
        const int len = ieee80211_cipher_keylen(cipher);
        struct ieee80211_key *k = &ic->ic_nw_keys[kid];
        if (k->k_cipher != cipher || ieee80211_must_update_group_key(k, key, len)) {
            ieee80211_delete_key(ic, ni, k);
            k->k_id = kid;
            k->k_cipher = cipher;
            k->k_len = len;
            memcpy(k->k_key, key, len);
            if (integrity) {
                k->k_flags = IEEE80211_KEY_IGTK;
                k->k_mgmt_rsc = LE_READ_6(igtk + 8);
            } else {
                k->k_flags = IEEE80211_KEY_GROUP;
                if (gtk[6] & (1 << 2))
                    k->k_flags |= IEEE80211_KEY_TX;
                for (unsigned i = 0; i < IEEE80211_NUM_TID; ++i)
                    k->k_rsc[i] = LE_READ_6(rsc);
            }
            const int error = (*ic->ic_set_key)(ic, ni, k);
            if (error == EBUSY)
                *deferred = 1;
            else if (error) {
                ieee80211_delete_key(ic, ni, k);
                return error;
            }
        }
        if (integrity)
            ic->ic_igtk_kid = kid;
        else
            ic->ic_def_txkey = kid;
    }
    return 0;
}

static int
ieee80211_install_ptk(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint64_t rsc, int *deferred)
{
    struct ieee80211_key *k = &ni->ni_pairwise_key;
    const int len = ieee80211_cipher_keylen(ni->ni_rsncipher);
    if (!len || (size_t)len > sizeof(ni->ni_ptk.tk)) return EINVAL;
    ieee80211_delete_key(ic, ni, k);
    k->k_cipher = ni->ni_rsncipher;
    k->k_len = len;
    k->k_rsc[0] = rsc;
    memcpy(k->k_key, ni->ni_ptk.tk, len);
    const int error = (*ic->ic_set_key)(ic, ni, k);
    if (error == EBUSY)
        *deferred = 1;
    else if (error) {
        ieee80211_delete_key(ic, ni, k);
        return error;
    }
    ni->ni_flags &= ~IEEE80211_NODE_RSN_NEW_PTK;
    return 0;
}

int
ieee80211_ft_install_keys(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    struct ieee80211_ft *f = &ic->ic_ft;
    int deferred = 0;
    if (f->phase != FT_INSTALLING || ni->ni_rsnakms != IEEE80211_AKM_FT_SAE ||
        !(ni->ni_flags & IEEE80211_NODE_MFP) ||
        !ieee80211_valid_group_kdes(ni, f->gtk, f->igtk, "FT reassoc"))
        return EINVAL;
    if (ieee80211_install_ptk(ic, ni, 0, &deferred) ||
        ieee80211_install_group_kdes(ic, ni, f->gtk, f->igtk, f->rsc, &deferred))
        return EIO;
    explicit_bzero(f->gtk, sizeof(f->gtk));
    explicit_bzero(f->igtk, sizeof(f->igtk));
    explicit_bzero(f->rsc, sizeof(f->rsc));
    ni->ni_rsn_supp_state = RNSA_SUPP_PTKDONE;
    ni->ni_replaycnt_ok = 0;
    ni->ni_replaycnt = 0;
    ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
    f->phase = FT_FOUR_WAY; /* The common link-up path commits the transition. */
    if (!deferred) {
        if (!ieee80211_rsn_keys_ready(ic, ni)) return EIO;
        ni->ni_flags |= IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT;
        ni->ni_port_valid = 1;
        ieee80211_set_link_state(ic, LINK_STATE_UP);
    }
    return 0;
}

static void
ieee80211_wipe_tptk(struct ieee80211_ptk *ptk)
{
    explicit_bzero(ptk, sizeof(*ptk));
}

/*
 * Process Message 3 of the 4-Way Handshake (sent by Authenticator).
 */
void
ieee80211_recv_4way_msg3(struct ieee80211com *ic,
                         struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    struct ieee80211_ptk tptk __attribute__((cleanup(ieee80211_wipe_tptk)));
    const u_int8_t *frm, *efrm;
    const u_int8_t *rsnie1, *rsnie2, *gtk, *igtk, *rsnxe = NULL;
    const uint8_t *transition = NULL;
    u_int16_t info, reason = 0;
    const uint8_t *mdie = NULL, *ftie = NULL;
    int deferlink = 0;
    
#ifndef IEEE80211_STA_ONLY
    if (ic->ic_opmode != IEEE80211_M_STA &&
        ic->ic_opmode != IEEE80211_M_IBSS) {
        XYLog("4way msg3: DROP opmode=%d\n", ic->ic_opmode);
        return;
    }
#endif
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_supp_state != RSNA_SUPP_PTKNEGOTIATING &&
        ni->ni_rsn_supp_state != RNSA_SUPP_PTKDONE) {
        XYLog("4way msg3: DROP supp_state=%d\n", ni->ni_rsn_supp_state);
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_supp_state));
        return;
    }
    /* enforce monotonicity of key request replay counter */
    if (ni->ni_replaycnt_ok &&
        BE_READ_8(key->replaycnt) <= ni->ni_replaycnt) {
        XYLog("4way msg3: DROP replay cnt=%llu last=%llu\n",
              (unsigned long long)BE_READ_8(key->replaycnt),
              (unsigned long long)ni->ni_replaycnt);
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    /* make sure that a PMK has been selected */
    if (!(ni->ni_flags & IEEE80211_NODE_PMK)) {
        XYLog("4way msg3: DROP no PMK selected for %s\n",
              ether_sprintf(ni->ni_macaddr));
        DPRINTF(("no PMK found for %s\n",
                 ether_sprintf(ni->ni_macaddr)));
        return;
    }
    /* check that ANonce matches that of Message 1 */
    if (memcmp(key->nonce, ni->ni_nonce, EAPOL_KEY_NONCE_LEN) != 0) {
        XYLog("4way msg3: DROP ANonce mismatch\n");
        DPRINTF(("ANonce does not match msg 1/4\n"));
        return;
    }
    /* TPTK = CalcPTK(PMK, ANonce, SNonce) */
    ieee80211_derive_ptk((enum ieee80211_akm)ni->ni_rsnakms, ni->ni_rsncipher,
        ni->ni_pmk, ni->ni_macaddr,
                         ic->ic_myaddr, key->nonce, ic->ic_nonce, &tptk);
    
    info = BE_READ_2(key->info);
    
    /* check Key MIC field using KCK */
    if (ieee80211_eapol_key_check_mic(key, tptk.kck) != 0) {
        XYLog("4way msg3: DROP key MIC failed (wrong PMK/password?)\n");
        DPRINTF(("key MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;
    }
    XYLog("4way msg3: MIC ok, checking key data\n");
    
    /* if encrypted, decrypt Key Data field using KEK */
    if ((info & EAPOL_KEY_ENCRYPTED) &&
        ieee80211_eapol_key_decrypt(key, tptk.kek) != 0) {
        XYLog("4way msg3: DROP key data decrypt failed\n");
        DPRINTF(("decryption failed\n"));
        return;
    }
    
    /* parse key data field */
    frm = (const u_int8_t *)&key[1];
    efrm = ieee80211_key_data_end(frm, BE_READ_2(key->paylen));
    if (!efrm)
        return;
    
    /*
     * Some WPA1+WPA2 APs (like hostapd) appear to include both WPA and
     * RSN IEs in message 3/4.  We only take into account the IE of the
     * version of the protocol we negotiated at association time.
     */
    rsnie1 = rsnie2 = gtk = igtk = NULL;
    while (frm < efrm) {
        switch (frm[0]) {
            case IEEE80211_ELEMID_RSN:
                if (ni->ni_rsnprotos != IEEE80211_PROTO_RSN)
                    break;
                if (rsnie1 == NULL)
                    rsnie1 = frm;
                else if (rsnie2 == NULL)
                    rsnie2 = frm;
                else
                    return;
                break;
            case IEEE80211_ELEMID_MDE:
                if (mdie || frm[1] != 3) return;
                mdie = frm;
                break;
            case IEEE80211_ELEMID_FTE:
                if (ftie) return;
                ftie = frm;
                break;
            case IEEE80211_ELEMID_RSNXE:
                if (rsnxe || !frm[1] || frm[1] != 1 + (frm[2] & 15))
                    return;
                rsnxe = frm;
                break;
            case IEEE80211_ELEMID_VENDOR:
                if (frm[1] < 4)
                    break;
                if (memcmp(&frm[2], IEEE80211_OUI, 3) == 0) {
                    switch (frm[5]) {
                        case IEEE80211_KDE_GTK:
                            if (gtk != NULL)
                                return;
                            gtk = frm;
                            break;
                        case IEEE80211_KDE_IGTK:
                            if (igtk != NULL)
                                return;
                            if (ni->ni_flags & IEEE80211_NODE_MFP)
                                igtk = frm;
                            break;
                    }
                } else if (!memcmp(frm + 2, "\x50\x6f\x9a\x20", 4)) {
                    if (transition || frm[1] < 5)
                        return;
                    transition = frm + 6;
                } else if (memcmp(&frm[2], MICROSOFT_OUI, 3) == 0) {
                    switch (frm[5]) {
                        case 1:    /* WPA */
                            if (ni->ni_rsnprotos !=
                                IEEE80211_PROTO_WPA)
                                break;
                            rsnie1 = frm;
                            break;
                    }
                }
                break;
        }
        frm += 2 + frm[1];
    }
    /* first WPA/RSN IE is mandatory */
    if (rsnie1 == NULL) {
        XYLog("4way msg3: DROP missing RSN IE (paylen=%d)\n",
              BE_READ_2(key->paylen));
        DPRINTF(("missing RSN IE\n"));
        return;
    }
    /* key data must be encrypted if GTK is included */
    if (gtk != NULL && !(info & EAPOL_KEY_ENCRYPTED)) {
        XYLog("4way msg3: DROP GTK not encrypted\n");
        DPRINTF(("GTK not encrypted\n"));
        return;
    }
    if ((gtk || igtk || (ni->ni_flags & IEEE80211_NODE_MFP)) &&
        !ieee80211_valid_group_kdes(ni, gtk, igtk, "4way msg3"))
        return;
    if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP &&
        BE_READ_2(key->keylen) != ieee80211_cipher_keylen(ni->ni_rsncipher))
        return;
    if ((ni->ni_flags & IEEE80211_NODE_MFP) && !(info & EAPOL_KEY_SECURE))
        return;
    /* check that the Install bit is set if using pairwise keys */
    if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP &&
        !(info & EAPOL_KEY_INSTALL)) {
        XYLog("4way msg3: DROP pairwise but Install bit clear (cipher=0x%x)\n",
              ni->ni_rsncipher);
        DPRINTF(("pairwise cipher but !Install\n"));
        return;
    }
    
    /*
     * Check that first WPA/RSN IE is identical to the one received in
     * the beacon or probe response frame.
     */
    if (ni->ni_rsnakms == IEEE80211_AKM_FT_SAE ?
        !ieee80211_ft_verify_m3(ic, ni, rsnie1, mdie, ftie) :
        (!ni->ni_rsnie || rsnie1[1] != ni->ni_rsnie[1] ||
         memcmp(rsnie1, ni->ni_rsnie, 2 + rsnie1[1]))) {
        reason = IEEE80211_REASON_RSN_DIFFERENT_IE;
        goto deauth;
    }
    
    if (ni->ni_rsnprotos == IEEE80211_PROTO_RSN &&
        ((rsnxe != NULL) != (ni->ni_rsnxe[1] != 0) ||
         (rsnxe && (rsnxe[1] != ni->ni_rsnxe[1] ||
          memcmp(rsnxe, ni->ni_rsnxe, 2 + rsnxe[1]))))) {
        reason = IEEE80211_REASON_RSN_DIFFERENT_IE;
        goto deauth;
    }
    /* The KDF and descriptor were selected before M3. Do not silently
     * change the cipher or key length after deriving the PTK. */
    if (rsnie2 != NULL) {
        struct ieee80211_rsnparams rsn;
        if (ieee80211_parse_rsn(ic, rsnie2, &rsn) ||
            rsn.rsn_akms != ni->ni_rsnakms ||
            rsn.rsn_groupcipher != ni->ni_rsngroupcipher ||
            rsn.rsn_nciphers != 1 || rsn.rsn_ciphers != ni->ni_rsncipher) {
            reason = IEEE80211_REASON_BAD_PAIRWISE_CIPHER;
            goto deauth;
        }
    }
    /* Learn only from the associated AP's verified, encrypted M3, after
     * checking its RSNE, RSNXE, key data and (for FT) mobility domain. */
    if (transition && ni == ic->ic_bss && (info & EAPOL_KEY_ENCRYPTED) &&
        (ni->ni_flags & IEEE80211_NODE_MFP) &&
        ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
        const uint8_t mask = *transition & (IEEE80211_TD_PERSONAL |
            (ni->ni_sae_pk ? IEEE80211_TD_SAE_PK : 0));
        if (mask && !ic->ic_transition.remember(ni->ni_essid, ni->ni_esslen, mask)) {
            reason = IEEE80211_REASON_AUTH_LEAVE;
            goto deauth;
        }
    }
    memcpy(&ni->ni_ptk, &tptk, sizeof(tptk));
    /* update the last seen value of the key replay counter field */
    ni->ni_replaycnt = BE_READ_8(key->replaycnt);
    ni->ni_replaycnt_ok = 1;
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 3, 4, "4-way",
              ether_sprintf(ni->ni_macaddr));
    
    /* send message 4 to authenticator */
    if (ieee80211_send_4way_msg4(ic, ni) != 0) {
        XYLog("4way msg3: send msg 4/4 FAILED\n");
        return;    /* ..authenticator will retry */
    }
    XYLog("4way msg3: sent msg 4/4\n");
    
    /*
     * Only install a new pairwise key if we are still expecting a new key,
     * as indicated by the NODE_RSN_NEW_PTK flag. An adversary could be
     * sending manipulated retransmissions of message 3 of the 4-way
     * handshake in an attempt to trick us into reinstalling an already
     * used pairwise key. If this attack succeeded, the incremental nonce
     * and replay counter associated with the key would be reset.
     * Against CCMP, the adversary could abuse this to replay and decrypt
     * packets. Against TKIP, it would become possible to replay, decrypt,
     * and forge packets.
     */
    if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP &&
        (ni->ni_flags & IEEE80211_NODE_RSN_NEW_PTK)) {
        if (ieee80211_install_ptk(ic, ni, gtk ? 0 : LE_READ_6(key->rsc), &deferlink)) {
            reason = IEEE80211_REASON_AUTH_LEAVE;
            goto deauth;
        }
        ni->ni_flags &= ~IEEE80211_NODE_TXRXPROT;
        ni->ni_flags |= IEEE80211_NODE_RXPROT;
    } else if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP)
        XYLog("%s: unexpected pairwise key update received from %s\n",
              ic->ic_if.if_xname, ether_sprintf(ni->ni_macaddr));
    
    if (gtk && ieee80211_install_group_kdes(ic, ni, gtk, igtk, key->rsc, &deferlink)) {
        reason = IEEE80211_REASON_AUTH_LEAVE;
        goto deauth;
    }
    if (info & EAPOL_KEY_INSTALL)
        ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
    
    if (info & EAPOL_KEY_SECURE) {
        ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
#ifndef IEEE80211_STA_ONLY
        if (ic->ic_opmode != IEEE80211_M_IBSS ||
            ++ni->ni_key_count == 2)
#endif
        {
            if (!deferlink && ieee80211_rsn_keys_ready(ic, ni)) {
                if (ni->ni_flags & IEEE80211_NODE_MFP)
                    ni->ni_flags |= IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT;
                DPRINTF(("marking port %s valid\n",
                         ether_sprintf(ni->ni_macaddr)));
                ni->ni_port_valid = 1;
                ieee80211_set_link_state(ic, LINK_STATE_UP);
            }
            /* SAE owns its PMKID. FT uses a key hierarchy scoped to the current domain. */
            if ((ni->ni_flags & IEEE80211_NODE_PMK) && !ieee80211_is_sae_akm((enum ieee80211_akm)ni->ni_rsnakms)) {
                ieee80211_pmksa_add(ic, (enum ieee80211_akm)ni->ni_rsnakms,
                    ni->ni_bssid, ni->ni_pmk, IEEE80211_PMK_INFINITE);
            }
            ni->ni_assoc_fail = 0;
            if (ic->ic_opmode == IEEE80211_M_STA)
                ic->ic_rsngroupcipher = ni->ni_rsngroupcipher;
        }
    }
deauth:
    if (reason != 0) {
        IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_DEAUTH,
                            reason);
        ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
    }
}

#ifndef IEEE80211_STA_ONLY
/*
 * Process Message 4 of the 4-Way Handshake (sent by Supplicant).
 */
void
ieee80211_recv_4way_msg4(struct ieee80211com *ic,
                         struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    if (ic->ic_opmode != IEEE80211_M_HOSTAP &&
        ic->ic_opmode != IEEE80211_M_IBSS)
        return;
    
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_state != RSNA_PTKINITNEGOTIATING) {
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_state));
        return;
    }
    
    /* NB: replay counter has already been verified by caller */
    
    /* check Key MIC field using KCK */
    if (ieee80211_eapol_key_check_mic(key, ni->ni_ptk.kck) != 0) {
        DPRINTF(("key MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;    /* will timeout.. */
    }
    
    timeout_del(&ni->ni_eapol_to);
    ni->ni_rsn_state = RSNA_PTKINITDONE;
    ni->ni_rsn_retries = 0;
    
    if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP) {
        struct ieee80211_key *k;
        
        /* map PTK to 802.11 key */
        k = &ni->ni_pairwise_key;
        ieee80211_delete_key(ic, ni, k);
        k->k_cipher = ni->ni_rsncipher;
        k->k_len = ieee80211_cipher_keylen(k->k_cipher);
        memcpy(k->k_key, ni->ni_ptk.tk, k->k_len);
        /* install the PTK */
        switch ((*ic->ic_set_key)(ic, ni, k)) {
            case 0:
            case EBUSY:
                break;
            default:
                IEEE80211_SEND_MGMT(ic, ni,
                                    IEEE80211_FC0_SUBTYPE_DEAUTH,
                                    IEEE80211_REASON_ASSOC_TOOMANY);
                ieee80211_node_leave(ic, ni);
                return;
        }
        ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
    }
    if (ic->ic_opmode != IEEE80211_M_IBSS || ++ni->ni_key_count == 2) {
        DPRINTF(("marking port %s valid\n",
                 ether_sprintf(ni->ni_macaddr)));
        ni->ni_port_valid = 1;
    }
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 4, 4, "4-way",
              ether_sprintf(ni->ni_macaddr));
    
    /* initiate a group key handshake for WPA */
    if (ni->ni_rsnprotos == IEEE80211_PROTO_WPA)
        (void)ieee80211_send_group_msg1(ic, ni);
    else
        ni->ni_rsn_gstate = RSNA_IDLE;
}

/*
 * Differentiate Message 2 from Message 4 of the 4-Way Handshake based on
 * the presence of an RSN or WPA Information Element.
 */
void
ieee80211_recv_4way_msg2or4(struct ieee80211com *ic,
                            struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    const u_int8_t *frm, *efrm;
    const u_int8_t *rsnie;
    
    if (BE_READ_8(key->replaycnt) != ni->ni_replaycnt) {
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    
    /* parse key data field (check if an RSN IE is present) */
    frm = (const u_int8_t *)&key[1];
    efrm = frm + BE_READ_2(key->paylen);
    
    rsnie = NULL;
    while (frm + 2 <= efrm) {
        if (frm + 2 + frm[1] > efrm)
            break;
        switch (frm[0]) {
            case IEEE80211_ELEMID_RSN:
                rsnie = frm;
                break;
            case IEEE80211_ELEMID_VENDOR:
                if (frm[1] < 4)
                    break;
                if (memcmp(&frm[2], MICROSOFT_OUI, 3) == 0) {
                    switch (frm[5]) {
                        case 1:    /* WPA */
                            rsnie = frm;
                            break;
                    }
                }
        }
        frm += 2 + frm[1];
    }
    if (rsnie != NULL)
        ieee80211_recv_4way_msg2(ic, key, ni, rsnie);
    else
        ieee80211_recv_4way_msg4(ic, key, ni);
}
#endif	/* IEEE80211_STA_ONLY */

/*
 * Process Message 1 of the RSN Group Key Handshake (sent by Authenticator).
 */
void
ieee80211_recv_rsn_group_msg1(struct ieee80211com *ic,
                              struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    const u_int8_t *frm, *efrm;
    const u_int8_t *gtk, *igtk;
    u_int16_t info, reason = 0;
    int deferlink = 0;
    
#ifndef IEEE80211_STA_ONLY
    if (ic->ic_opmode != IEEE80211_M_STA &&
        ic->ic_opmode != IEEE80211_M_IBSS)
        return;
#endif
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_supp_state != RNSA_SUPP_PTKDONE) {
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_supp_state));
        return;
    }
    /* enforce monotonicity of key request replay counter */
    if (BE_READ_8(key->replaycnt) <= ni->ni_replaycnt) {
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    /* check Key MIC field using KCK */
    if (ieee80211_eapol_key_check_mic(key, ni->ni_ptk.kck) != 0) {
        DPRINTF(("key MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;
    }
    info = BE_READ_2(key->info);
    
    /* check that encrypted and decrypt Key Data field using KEK */
    if (!(info & EAPOL_KEY_ENCRYPTED) ||
        ieee80211_eapol_key_decrypt(key, ni->ni_ptk.kek) != 0) {
        DPRINTF(("decryption failed\n"));
        return;
    }
    
    /* parse key data field (shall contain a GTK KDE) */
    frm = (const u_int8_t *)&key[1];
    efrm = ieee80211_key_data_end(frm, BE_READ_2(key->paylen));
    if (!efrm)
        return;
    
    gtk = igtk = NULL;
    while (frm < efrm) {
        switch (frm[0]) {
            case IEEE80211_ELEMID_VENDOR:
                if (frm[1] < 4)
                    break;
                if (memcmp(&frm[2], IEEE80211_OUI, 3) == 0) {
                    switch (frm[5]) {
                        case IEEE80211_KDE_GTK:
                            if (gtk != NULL)
                                return;
                            gtk = frm;
                            break;
                        case IEEE80211_KDE_IGTK:
                            if (igtk != NULL)
                                return;
                            if (ni->ni_flags & IEEE80211_NODE_MFP)
                                igtk = frm;
                            break;
                    }
                }
                break;
        }
        frm += 2 + frm[1];
    }
    if (!ieee80211_valid_group_kdes(ni, gtk, igtk, "group msg1"))
        return;
    if (ieee80211_install_group_kdes(ic, ni, gtk, igtk, key->rsc, &deferlink)) {
        reason = IEEE80211_REASON_AUTH_LEAVE;
        goto deauth;
    }
    if ((info & EAPOL_KEY_SECURE) && !deferlink && ieee80211_rsn_keys_ready(ic, ni)) {
        if (ni->ni_flags & IEEE80211_NODE_MFP)
            ni->ni_flags |= IEEE80211_NODE_TXMGMTPROT | IEEE80211_NODE_RXMGMTPROT;
        ni->ni_port_valid = 1;
        ieee80211_set_link_state(ic, LINK_STATE_UP);
        ni->ni_assoc_fail = 0;
    }
    /* update the last seen value of the key replay counter field */
    ni->ni_replaycnt = BE_READ_8(key->replaycnt);
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 1, 2, "group key",
              ether_sprintf(ni->ni_macaddr));
    
    /* send message 2 to authenticator */
    (void)ieee80211_send_group_msg2(ic, ni, NULL);
    return;
deauth:
    IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_DEAUTH, reason);
    ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
}

/*
 * Process Message 1 of the WPA Group Key Handshake (sent by Authenticator).
 */
void
ieee80211_recv_wpa_group_msg1(struct ieee80211com *ic,
                              struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    struct ieee80211_key *k;
    u_int16_t info;
    u_int8_t kid;
    int keylen;
    const uint8_t *gtk;
    
#ifndef IEEE80211_STA_ONLY
    if (ic->ic_opmode != IEEE80211_M_STA &&
        ic->ic_opmode != IEEE80211_M_IBSS)
        return;
#endif
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_supp_state != RNSA_SUPP_PTKDONE) {
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_supp_state));
        return;
    }
    /* enforce monotonicity of key request replay counter */
    if (BE_READ_8(key->replaycnt) <= ni->ni_replaycnt) {
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    /* check Key MIC field using KCK */
    if (ieee80211_eapol_key_check_mic(key, ni->ni_ptk.kck) != 0) {
        DPRINTF(("key MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;
    }
    /*
     * EAPOL-Key data field is encrypted even though WPA doesn't set
     * the ENCRYPTED bit in the info field.
     */
    if (ieee80211_eapol_key_decrypt(key, ni->ni_ptk.kek) != 0) {
        DPRINTF(("decryption failed\n"));
        return;
    }
    
    /* check that key length matches that of group cipher */
    keylen = ieee80211_cipher_keylen(ni->ni_rsngroupcipher);
    if (BE_READ_2(key->keylen) != keylen)
        return;
    
    /* check that the data length is large enough to hold the key */
    if (BE_READ_2(key->paylen) < keylen)
        return;
    
    info = BE_READ_2(key->info);
    
    /* map GTK to 802.11 key */
    kid = (info >> EAPOL_KEY_WPA_KID_SHIFT) & 3;
    k = &ic->ic_nw_keys[kid];
    gtk = (const uint8_t *)&key[1]; /* key data field contains the GTK */
    if (ieee80211_must_update_group_key(k, gtk, keylen)) {
        memset(k, 0, sizeof(*k));
        k->k_id = kid;    /* 0-3 */
        k->k_cipher = ni->ni_rsngroupcipher;
        k->k_flags = IEEE80211_KEY_GROUP;
        if (info & EAPOL_KEY_WPA_TX)
            k->k_flags |= IEEE80211_KEY_TX;
        k->k_rsc[0] = LE_READ_6(key->rsc);
        k->k_len = keylen;
        memcpy(k->k_key, gtk, k->k_len);
        /* install the GTK */
        switch ((*ic->ic_set_key)(ic, ni, k)) {
            case 0:
            case EBUSY:
                break;
            default:
                IEEE80211_SEND_MGMT(ic, ni, IEEE80211_FC0_SUBTYPE_DEAUTH,
                                    IEEE80211_REASON_AUTH_LEAVE);
                ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
                return;
        }
    }
    if (info & EAPOL_KEY_SECURE) {
#ifndef IEEE80211_STA_ONLY
        if (ic->ic_opmode != IEEE80211_M_IBSS ||
            ++ni->ni_key_count == 2)
#endif
        {
            DPRINTF(("marking port %s valid\n",
                     ether_sprintf(ni->ni_macaddr)));
            ni->ni_port_valid = 1;
            ieee80211_set_link_state(ic, LINK_STATE_UP);
            ni->ni_assoc_fail = 0;
        }
    }
    /* update the last seen value of the key replay counter field */
    ni->ni_replaycnt = BE_READ_8(key->replaycnt);
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 1, 2, "group key",
              ether_sprintf(ni->ni_macaddr));
    
    /* send message 2 to authenticator */
    (void)ieee80211_send_group_msg2(ic, ni, k);
}

#ifndef IEEE80211_STA_ONLY
/*
 * Process Message 2 of the Group Key Handshake (sent by Supplicant).
 */
void
ieee80211_recv_group_msg2(struct ieee80211com *ic,
                          struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    if (ic->ic_opmode != IEEE80211_M_HOSTAP &&
        ic->ic_opmode != IEEE80211_M_IBSS)
        return;
    
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_gstate != RSNA_REKEYNEGOTIATING) {
        DPRINTF(("%s: unexpected in state: %d\n", ic->ic_if.if_xname,
                 ni->ni_rsn_gstate));
        return;
    }
    /* enforce monotonicity of key request replay counter */
    if (BE_READ_8(key->replaycnt) != ni->ni_replaycnt) {
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    /* check Key MIC field using KCK */
    if (ieee80211_eapol_key_check_mic(key, ni->ni_ptk.kck) != 0) {
        DPRINTF(("key MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;
    }
    
    timeout_del(&ni->ni_eapol_to);
    ni->ni_rsn_gstate = RSNA_REKEYESTABLISHED;
    
    if (ni->ni_flags & IEEE80211_NODE_REKEY) {
        int rekeysta = 0;
        ni->ni_flags &= ~IEEE80211_NODE_REKEY;
        ieee80211_iterate_nodes(ic,
                                ieee80211_count_rekeysta, &rekeysta);
        if (rekeysta == 0)
            ieee80211_setkeysdone(ic);
    }
    ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
    
    ni->ni_rsn_gstate = RSNA_IDLE;
    ni->ni_rsn_retries = 0;
    
    if (ic->ic_if.if_flags & IFF_DEBUG)
        XYLog("%s: received msg %d/%d of the %s handshake from %s\n",
              ic->ic_if.if_xname, 2, 2, "group key",
              ether_sprintf(ni->ni_macaddr));
}

/*
 * EAPOL-Key Request frames are sent by the supplicant to request that the
 * authenticator initiates either a 4-Way Handshake or Group Key Handshake,
 * or to report a MIC failure in a TKIP MSDU.
 */
void
ieee80211_recv_eapol_key_req(struct ieee80211com *ic,
                             struct ieee80211_eapol_key *key, struct ieee80211_node *ni)
{
    XYLog("%s\n", __FUNCTION__);
    u_int16_t info;
    
    if (ic->ic_opmode != IEEE80211_M_HOSTAP &&
        ic->ic_opmode != IEEE80211_M_IBSS)
        return;
    
    /* discard if we're not expecting this message */
    if (ni->ni_rsn_state != RSNA_PTKINITDONE) {
        DPRINTF(("unexpected in state: %d\n", ni->ni_rsn_state));
        return;
    }
    /* enforce monotonicity of key request replay counter */
    if (ni->ni_reqreplaycnt_ok &&
        BE_READ_8(key->replaycnt) <= ni->ni_reqreplaycnt) {
        ic->ic_stats.is_rx_eapol_replay++;
        return;
    }
    info = BE_READ_2(key->info);
    
    if (!(info & EAPOL_KEY_KEYMIC) ||
        ieee80211_eapol_key_check_mic(key, ni->ni_ptk.kck) != 0) {
        DPRINTF(("key request MIC failed\n"));
        ic->ic_stats.is_rx_eapol_badmic++;
        return;
    }
    /* update key request replay counter now that MIC is verified */
    ni->ni_reqreplaycnt = BE_READ_8(key->replaycnt);
    ni->ni_reqreplaycnt_ok = 1;
    
    if (info & EAPOL_KEY_ERROR) {    /* TKIP MIC failure */
        /* ignore reports from STAs not using TKIP */
        if (ic->ic_bss->ni_rsngroupcipher != IEEE80211_CIPHER_TKIP &&
            ni->ni_rsncipher != IEEE80211_CIPHER_TKIP) {
            DPRINTF(("MIC failure report from !TKIP STA: %s\n",
                     ether_sprintf(ni->ni_macaddr)));
            return;
        }
        ic->ic_stats.is_rx_remmicfail++;
        ieee80211_michael_mic_failure(ic, LE_READ_6(key->rsc));
        
    } else if (info & EAPOL_KEY_PAIRWISE) {
        /* initiate a 4-Way Handshake */
        
    } else {
        /*
         * Should change the GTK, initiate the 4-Way Handshake and
         * then execute a Group Key Handshake with all supplicants.
         */
    }
}
#endif	/* IEEE80211_STA_ONLY */
