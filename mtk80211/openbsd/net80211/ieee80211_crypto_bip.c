//
//  ieee80211_crypto_bip.c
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
/*	$OpenBSD: ieee80211_crypto_bip.c,v 1.10 2018/11/09 14:14:31 claudio Exp $	*/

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
 * This code implements the Broadcast/Multicast Integrity Protocol (BIP)
 * defined in IEEE P802.11w/D7.0 section 8.3.4.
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
#include <net80211/ieee80211_priv.h>

#include <crypto/aes.h>
#include <crypto/cmac.h>
#include "ieee80211_gcm.h"

/* BIP software crypto context */
struct ieee80211_bip_ctx {
	AES_CTX		aes;
};

/*
 * Initialize software crypto context.  This function can be overridden
 * by drivers doing hardware crypto.
 */
int
ieee80211_bip_set_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
	struct ieee80211_bip_ctx *ctx;

	if (!ieee80211_is_bip_cipher(k->k_cipher) ||
	    k->k_len != ieee80211_cipher_keylen(k->k_cipher) ||
	    (k->k_id != 4 && k->k_id != 5) || !(k->k_flags & IEEE80211_KEY_IGTK))
		return EINVAL;
	ctx = (struct ieee80211_bip_ctx *)malloc(sizeof(*ctx), 0, 0);
	if (ctx == NULL)
		return ENOMEM;
	if (AES_Setkey(&ctx->aes, k->k_key, k->k_len) != 0) {
		free(ctx);
		return EINVAL;
	}
	k->k_priv = ctx;
	return 0;
}

void
ieee80211_bip_delete_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
	if (k->k_priv != NULL) {
		explicit_bzero(k->k_priv, sizeof(struct ieee80211_bip_ctx));
		free(k->k_priv);
	}
	k->k_priv = NULL;
}

/*
 * Authenticate the masked header, frame body and MMIE with its MIC zeroed.
 * On RX, leave the original packet untouched until authentication succeeds.
 */
static int
ieee80211_bip_mic(mbuf_t m, struct ieee80211_key *k, size_t body_end,
    const uint8_t *mmie, size_t len, uint8_t mic[16])
{
    struct ieee80211_bip_ctx *key = (struct ieee80211_bip_ctx *)k->k_priv;
    const struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
    const bool gmac = k->k_cipher == IEEE80211_CIPHER_BIP_GMAC ||
        k->k_cipher == IEEE80211_CIPHER_BIP_GMAC_256;
    struct ieee80211_gcm g;
    AES_CMAC_CTX cmac;
    uint8_t aad[20], data[128];
    if (!key || body_end < sizeof(*wh) || mbuf_len(m) < sizeof(*wh) ||
        (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_MGT ||
        (wh->i_fc[1] & IEEE80211_FC1_PROTECTED) ||
        !IEEE80211_IS_MULTICAST(wh->i_addr1))
        return EINVAL;
    aad[0] = wh->i_fc[0];
    aad[1] = wh->i_fc[1] & ~(IEEE80211_FC1_RETRY | IEEE80211_FC1_PWR_MGT |
        IEEE80211_FC1_MORE_DATA);
    IEEE80211_ADDR_COPY(aad + 2, wh->i_addr1);
    IEEE80211_ADDR_COPY(aad + 8, wh->i_addr2);
    IEEE80211_ADDR_COPY(aad + 14, wh->i_addr3);
    if (gmac) {
        uint8_t iv[12];
        IEEE80211_ADDR_COPY(iv, wh->i_addr2);
        for (unsigned i = 0; i < 6; ++i)
            iv[6 + i] = mmie[9 - i];    /* A2 || IPN, most significant octet first */
        ieee80211_gcm_init(&g, &key->aes, iv);
        ieee80211_gcm_update(&g, aad, sizeof(aad));
    } else {
        cmac.aesctx = key->aes;
        AES_CMAC_Init(&cmac);
        AES_CMAC_Update(&cmac, aad, sizeof(aad));
    }
    int error = 0;
    for (size_t pos = sizeof(*wh); pos < body_end; pos += sizeof(data)) {
        const size_t n = body_end - pos < sizeof(data) ? body_end - pos : sizeof(data);
        if (mbuf_copydata(m, pos, n, data)) {
            error = EINVAL;
            break;
        }
        if (gmac)
            ieee80211_gcm_update(&g, data, n);
        else
            AES_CMAC_Update(&cmac, data, n);
    }
    if (gmac) {
        ieee80211_gcm_update(&g, mmie, len);
        ieee80211_gcm_final(&g, sizeof(aad) + body_end - sizeof(*wh) + len, 0, mic);
    } else {
        AES_CMAC_Update(&cmac, mmie, len);
        AES_CMAC_Final(mic, &cmac);
        explicit_bzero(&cmac, sizeof(cmac));
    }
    return error;
}

mbuf_t
ieee80211_bip_encap(struct ieee80211com *ic, mbuf_t m, struct ieee80211_key *k)
{
    struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
    const size_t end = mbuf_pkthdr_len(m);
    const size_t len = ieee80211_mmie_len(k->k_cipher);
    uint8_t mmie[26] = {}, mic[16];

    if (!len || mbuf_len(m) < sizeof(*wh) || k->k_tsc >= 0xffffffffffffULL)
        goto fail;
    wh->i_fc[1] &= ~IEEE80211_FC1_PROTECTED;
    mmie[0] = IEEE80211_ELEMID_MMIE;
    mmie[1] = len - 2;
    LE_WRITE_2(mmie + 2, k->k_id);
    ++k->k_tsc;
    LE_WRITE_6(mmie + 4, k->k_tsc);
    if (ieee80211_bip_mic(m, k, end, mmie, len, mic))
        goto fail;
    memcpy(mmie + 10, mic, len - 10);
    if (mbuf_copyback(m, end, len, mmie, MBUF_DONTWAIT)) {
        ic->ic_stats.is_tx_nombuf++;
        goto fail;
    }
    mbuf_pkthdr_setlen(m, end + len);
    return m;
fail:
    mbuf_freem(m);
    return NULL;
}

mbuf_t
ieee80211_bip_decap(struct ieee80211com *ic, mbuf_t m, struct ieee80211_key *k)
{
    const size_t len = ieee80211_mmie_len(k->k_cipher);
    const size_t total = mbuf_pkthdr_len(m);
    uint8_t mmie[26], received[16], mic[16];
    uint64_t ipn;
    if (!len || total < sizeof(struct ieee80211_frame) + len ||
        mbuf_copydata(m, total - len, len, mmie) ||
        mmie[0] != IEEE80211_ELEMID_MMIE || mmie[1] != len - 2 ||
        LE_READ_2(mmie + 2) != k->k_id)
        goto fail;
    ipn = LE_READ_6(mmie + 4);
    if (ipn <= k->k_mgmt_rsc) {
        ic->ic_stats.is_cmac_replays++;
        goto fail;
    }
    memcpy(received, mmie + 10, len - 10);
    memset(mmie + 10, 0, len - 10);
    if (ieee80211_bip_mic(m, k, total - len, mmie, len, mic) ||
        timingsafe_bcmp(mic, received, len - 10)) {
        ic->ic_stats.is_cmac_icv_errs++;
        goto fail;
    }
    mbuf_adj(m, -(int)len);
    k->k_mgmt_rsc = ipn;
    return m;
fail:
    mbuf_freem(m);
    return NULL;
}
