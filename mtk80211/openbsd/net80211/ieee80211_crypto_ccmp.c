//
//  ieee80211_crypto_ccmp.c
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/4/3.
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
/*	$OpenBSD: ieee80211_crypto_ccmp.c,v 1.21 2018/11/09 14:14:31 claudio Exp $	*/

/*-
 * Copyright (c) 2008 Damien Bergamini <damien.bergamini@free.fr>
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
 * Software CCMP-128/256 and GCMP-128/256.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/malloc.h>
#include <sys/kernel.h>
#include <sys/socket.h>
#include <sys/endian.h>

#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>

#include <netinet/in.h>
#include <netinet/if_ether.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_crypto.h>

#include <crypto/aes.h>
#include "ieee80211_gcm.h"

/* CCMP software crypto context */
struct ieee80211_ccmp_ctx {
	AES_CTX		aesctx;
};

/*
 * Initialize software crypto context.  This function can be overridden
 * by drivers doing hardware crypto.
 */
int
ieee80211_ccmp_set_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
	struct ieee80211_ccmp_ctx *ctx;

	if (!ieee80211_is_aes_cipher(k->k_cipher) ||
	    k->k_len != ieee80211_cipher_keylen(k->k_cipher))
		return EINVAL;
	ctx = (struct ieee80211_ccmp_ctx *)malloc(sizeof(*ctx), 0, 0);
	if (ctx == NULL)
		return ENOMEM;
	if (AES_Setkey(&ctx->aesctx, k->k_key, k->k_len) != 0) {
		free(ctx);
		return EINVAL;
	}
	k->k_priv = ctx;
	return 0;
}

void
ieee80211_ccmp_delete_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
	if (k->k_priv != NULL) {
		explicit_bzero(k->k_priv, sizeof(struct ieee80211_ccmp_ctx));
		free(k->k_priv);
	}
	k->k_priv = NULL;
}

/* The AAD is identical. GCMP omits the priority octet from the nonce. */
static void
ieee80211_aes_header(const struct ieee80211_frame *wh, uint64_t pn,
    uint8_t auth[32], uint8_t nonce[13])
{
	uint8_t *aad, tid = 0;
	int la;

	/* construct AAD (additional authenticated data) */
	aad = &auth[2];	/* skip l(a), will be filled later */
	*aad = wh->i_fc[0];
	/* 11w: conditionally mask subtype field */
	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) ==
	    IEEE80211_FC0_TYPE_DATA)
		*aad &= ~IEEE80211_FC0_SUBTYPE_MASK |
		   IEEE80211_FC0_SUBTYPE_QOS;
	aad++;
	/* protected bit is already set in wh */
	*aad = wh->i_fc[1];
	*aad &= ~(IEEE80211_FC1_RETRY | IEEE80211_FC1_PWR_MGT |
	    IEEE80211_FC1_MORE_DATA);
	/* 11n: conditionally mask order bit */
	if (ieee80211_has_qos(wh))
		*aad &= ~IEEE80211_FC1_ORDER;
	aad++;
	IEEE80211_ADDR_COPY(aad, wh->i_addr1); aad += IEEE80211_ADDR_LEN;
	IEEE80211_ADDR_COPY(aad, wh->i_addr2); aad += IEEE80211_ADDR_LEN;
	IEEE80211_ADDR_COPY(aad, wh->i_addr3); aad += IEEE80211_ADDR_LEN;
	*aad++ = wh->i_seq[0] & ~0xf0;
	*aad++ = 0;
	if (ieee80211_has_addr4(wh)) {
		IEEE80211_ADDR_COPY(aad,
		    ((const struct ieee80211_frame_addr4 *)wh)->i_addr4);
		aad += IEEE80211_ADDR_LEN;
	}
	if (ieee80211_has_qos(wh)) {
		/*
		 * XXX 802.11-2012 11.4.3.3.3 g says the A-MSDU present bit
		 * must be set here if both STAs are SPP A-MSDU capable.
		 */
		*aad++ = tid = ieee80211_get_qos(wh) & IEEE80211_QOS_TID;
		*aad++ = 0;
	}

	/* construct CCM nonce */
	nonce[ 0] = tid;
	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) ==
	    IEEE80211_FC0_TYPE_MGT)
		nonce[0] |= 1 << 4;	/* 11w: set management bit */
	IEEE80211_ADDR_COPY(&nonce[1], wh->i_addr2);
	nonce[ 7] = pn >> 40;	/* PN5 */
	nonce[ 8] = pn >> 32;	/* PN4 */
	nonce[ 9] = pn >> 24;	/* PN3 */
	nonce[10] = pn >> 16;	/* PN2 */
	nonce[11] = pn >> 8;	/* PN1 */
	nonce[12] = pn;		/* PN0 */

	/* add 2 authentication blocks (including l(a) and padded AAD) */
	la = aad - &auth[2];		/* fill l(a) */
	auth[0] = la >> 8;
	auth[1] = la & 0xff;
	memset(aad, 0, 30 - la);	/* pad AAD with zeros */
}

int
ieee80211_ccmp_get_pn(uint64_t *pn, uint64_t **prsc, mbuf_t m,
    struct ieee80211_key *k)
{
   struct ieee80211_frame *wh;
   int hdrlen;
   u_int8_t ivp[IEEE80211_CCMP_HDRLEN];

   if (mbuf_len(m) < sizeof(*wh))
       return EINVAL;
   wh = mtod(m, struct ieee80211_frame *);
   hdrlen = ieee80211_get_hdrlen(wh);
   if (mbuf_len(m) < hdrlen || mbuf_copydata(m, hdrlen, sizeof(ivp), ivp))
       return EINVAL;

   if (ivp[2] != 0 || ivp[3] != ((k->k_id << 6) | IEEE80211_WEP_EXTIV))
       return EINVAL;

   /* retrieve last seen packet number for this frame type/priority */
   if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) ==
       IEEE80211_FC0_TYPE_DATA) {
       u_int8_t tid = ieee80211_has_qos(wh) ?
           ieee80211_get_qos(wh) & IEEE80211_QOS_TID : 0;
       *prsc = &k->k_rsc[tid];
   } else    /* 11w: management frames have their own counters */
       *prsc = &k->k_mgmt_rsc;

   /* extract the 48-bit PN from the CCMP header */
   *pn = (u_int64_t)ivp[0]      |
        (u_int64_t)ivp[1] <<  8 |
        (u_int64_t)ivp[4] << 16 |
        (u_int64_t)ivp[5] << 24 |
        (u_int64_t)ivp[6] << 32 |
        (u_int64_t)ivp[7] << 40;

   return 0;
}

/* CCM uses L=2 and authenticates plaintext. GCM authenticates ciphertext. */
static int
ieee80211_aes_body(AES_CTX *aes, const struct ieee80211_frame *wh, uint64_t pn,
    mbuf_t src, size_t in, mbuf_t dst, size_t out, size_t len, bool decrypt,
    bool gcmp, size_t miclen, uint8_t tag[16])
{
    uint8_t auth[32], nonce[13], ctr[16] = {}, mac[16], mask[16];
    struct ieee80211_gcm g;
    ieee80211_aes_header(wh, pn, auth, nonce);
    unsigned counter = 0;
    if (gcmp) {
        ieee80211_gcm_init(&g, aes, nonce + 1);
        ieee80211_gcm_update(&g, auth + 2, auth[1]);
        ieee80211_gcm_pad(&g);
        memcpy(ctr, nonce + 1, 12);
        counter = 1;
    } else {
        mac[0] = 0x41 | (((miclen - 2) / 2) << 3);
        memcpy(mac + 1, nonce, 13);
        mac[14] = len >> 8;
        mac[15] = len;
        AES_Encrypt(aes, mac, mac);
        for (unsigned j = 0; j < sizeof(auth); j += 16) {
            for (unsigned i = 0; i < 16; ++i)
                mac[i] ^= auth[j + i];
            AES_Encrypt(aes, mac, mac);
        }
        ctr[0] = 1;
        memcpy(ctr + 1, nonce, 13);
        AES_Encrypt(aes, ctr, mask);
    }
    for (size_t pos = 0; pos < len; pos += 16) {
        uint8_t block[16], stream[16];
        const size_t n = len - pos < 16 ? len - pos : 16;
        if (mbuf_copydata(src, in + pos, n, block))
            return EINVAL;
        ++counter;
        ctr[14] = counter >> 8;
        ctr[15] = counter;
        AES_Encrypt(aes, ctr, stream);
        if (gcmp && decrypt)
            ieee80211_gcm_update(&g, block, n);
        for (size_t i = 0; i < n; ++i) {
            const uint8_t input = block[i];
            block[i] ^= stream[i];
            if (!gcmp)
                mac[i] ^= decrypt ? block[i] : input;
        }
        if (!gcmp)
            AES_Encrypt(aes, mac, mac);
        else if (!decrypt)
            ieee80211_gcm_update(&g, block, n);
        if (mbuf_copyback(dst, out + pos, n, block, MBUF_DONTWAIT))
            return ENOBUFS;
    }
    if (gcmp)
        ieee80211_gcm_final(&g, auth[1], len, tag);
    else
        for (size_t i = 0; i < miclen; ++i)
            tag[i] = mac[i] ^ mask[i];
    return 0;
}

/* Return a new packet only after validating the entire frame and its MIC. */
static mbuf_t
ieee80211_aes_packet(struct ieee80211com *ic, mbuf_t m, struct ieee80211_key *k,
    bool decrypt)
{
    struct ieee80211_ccmp_ctx *ctx = (struct ieee80211_ccmp_ctx *)k->k_priv;
    const struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
    const bool gcmp = k->k_cipher == IEEE80211_CIPHER_GCMP ||
        k->k_cipher == IEEE80211_CIPHER_GCMP_256;
    const size_t miclen = k->k_cipher == IEEE80211_CIPHER_CCMP ? 8 : 16;
    const size_t overhead = IEEE80211_CCMP_HDRLEN + miclen;
    const size_t total = mbuf_pkthdr_len(m);
    const size_t hdr = mbuf_len(m) >= sizeof(*wh) ? ieee80211_get_hdrlen(wh) : 0;
    const size_t in = hdr + (decrypt ? IEEE80211_CCMP_HDRLEN : 0);
    const size_t out = hdr + (decrypt ? 0 : IEEE80211_CCMP_HDRLEN);
    const size_t len = total - hdr - (decrypt ? overhead : 0);
    uint64_t pn, *rsc = NULL;
    uint8_t tag[16], received[16];
    mbuf_t result = NULL;

    if (!ctx || !hdr || mbuf_len(m) < hdr || total < hdr + (decrypt ? overhead : 0) ||
        len > 0xffff || k->k_id > 3 || !(wh->i_fc[1] & IEEE80211_FC1_PROTECTED))
        goto fail;
    if (decrypt) {
        if (ieee80211_ccmp_get_pn(&pn, &rsc, m, k) ||
            mbuf_copydata(m, total - miclen, miclen, received))
            goto fail;
        if (pn <= *rsc) {
            ic->ic_stats.is_ccmp_replays++;
            goto fail;
        }
    } else {
        if (k->k_tsc >= 0xffffffffffffULL)
            goto fail;
        pn = ++k->k_tsc;
    }

    if (mbuf_allocpacket(MBUF_DONTWAIT, out + len + (decrypt ? 0 : miclen),
        NULL, &result) || m_dup_pkthdr(result, m, MBUF_DONTWAIT))
        goto nospace;
    mbuf_pkthdr_setlen(result, 0);
    if (mbuf_copyback(result, 0, hdr, wh, MBUF_DONTWAIT))
        goto nospace;
    if (!decrypt) {
        uint8_t iv[8];
        iv[0] = pn;
        iv[1] = pn >> 8;
        iv[2] = 0;
        iv[3] = (k->k_id << 6) | IEEE80211_WEP_EXTIV;
        for (unsigned i = 0; i < 4; ++i)
            iv[4 + i] = pn >> (16 + 8 * i);
        if (mbuf_copyback(result, hdr, sizeof(iv), iv, MBUF_DONTWAIT))
            goto nospace;
    }
    if (ieee80211_aes_body(&ctx->aesctx, wh, pn, m, in, result, out,
        len, decrypt, gcmp, miclen, tag))
        goto fail;
    if (decrypt) {
        if (timingsafe_bcmp(received, tag, miclen)) {
            ic->ic_stats.is_ccmp_dec_errs++;
            goto fail;
        }
        mtod(result, struct ieee80211_frame *)->i_fc[1] &= ~IEEE80211_FC1_PROTECTED;
        *rsc = pn;
    } else if (mbuf_copyback(result, out + len, miclen, tag, MBUF_DONTWAIT))
        goto nospace;
    mbuf_pkthdr_setlen(result, out + len + (decrypt ? 0 : miclen));
    mbuf_freem(m);
    return result;

nospace:
    if (decrypt)
        ic->ic_stats.is_rx_nombuf++;
    else
        ic->ic_stats.is_tx_nombuf++;
fail:
    if (result)
        mbuf_freem(result);
    mbuf_freem(m);
    return NULL;
}

mbuf_t
ieee80211_ccmp_encrypt(struct ieee80211com *ic, mbuf_t m, struct ieee80211_key *k)
{
    return ieee80211_aes_packet(ic, m, k, false);
}

mbuf_t
ieee80211_ccmp_decrypt(struct ieee80211com *ic, mbuf_t m, struct ieee80211_key *k)
{
    return ieee80211_aes_packet(ic, m, k, true);
}
