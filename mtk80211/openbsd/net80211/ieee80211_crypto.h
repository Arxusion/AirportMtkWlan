//
//  ieee80211_crypto.h
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/5/5.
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
/*	$OpenBSD: ieee80211_crypto.h,v 1.26 2019/08/16 19:53:32 procter Exp $	*/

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

#ifndef _NET80211_IEEE80211_CRYPTO_H_
#define _NET80211_IEEE80211_CRYPTO_H_

/*
 * 802.11 protocol crypto-related definitions.
 */

#define _KERNEL

/*
 * 802.11 ciphers.
 */
enum ieee80211_cipher {
	IEEE80211_CIPHER_NONE		= 0x00000000,
	IEEE80211_CIPHER_USEGROUP	= 0x00000001,
	IEEE80211_CIPHER_WEP40		= 0x00000002,
	IEEE80211_CIPHER_TKIP		= 0x00000004,
	IEEE80211_CIPHER_CCMP		= 0x00000008,
	IEEE80211_CIPHER_WEP104		= 0x00000010,
	IEEE80211_CIPHER_BIP		= 0x00000020,	/* BIP-CMAC-128 */
	IEEE80211_CIPHER_CCMP_256	= 0x00000040,
	IEEE80211_CIPHER_GCMP		= 0x00000080,
	IEEE80211_CIPHER_GCMP_256	= 0x00000100,
	IEEE80211_CIPHER_BIP_CMAC_256	= 0x00000200,
	IEEE80211_CIPHER_BIP_GMAC	= 0x00000400,
	IEEE80211_CIPHER_BIP_GMAC_256	= 0x00000800
};

/*
 * 802.11 Authentication and Key Management Protocols.
 */
enum ieee80211_akm {
	IEEE80211_AKM_NONE		= 0x00000000,
	IEEE80211_AKM_8021X		= 0x00000001,
	IEEE80211_AKM_PSK		= 0x00000002,
	IEEE80211_AKM_SHA256_8021X	= 0x00000004,	/* 11w */
	IEEE80211_AKM_SHA256_PSK	= 0x00000008,	/* 11w */
	IEEE80211_AKM_SAE		= 0x00000010,	/* WPA3 SAE */
	IEEE80211_AKM_FT_8021X		= 0x00000020,	/* 802.11r FT 802.1X */
	IEEE80211_AKM_FT_PSK		= 0x00000040,	/* 802.11r FT PSK */
	IEEE80211_AKM_FT_SAE		= 0x00000080	/* 802.11r FT SAE */
};

/* Masks are internal. RSN suite selectors are wire values, never masks. */
#define IEEE80211_AES_CIPHERS (IEEE80211_CIPHER_CCMP | IEEE80211_CIPHER_CCMP_256 | \
    IEEE80211_CIPHER_GCMP | IEEE80211_CIPHER_GCMP_256)
#define IEEE80211_BIP_CIPHERS (IEEE80211_CIPHER_BIP | IEEE80211_CIPHER_BIP_CMAC_256 | \
    IEEE80211_CIPHER_BIP_GMAC | IEEE80211_CIPHER_BIP_GMAC_256)

static inline int
ieee80211_is_aes_cipher(unsigned int c)
{
    return (c & IEEE80211_AES_CIPHERS) && !(c & (c - 1));
}

static inline int
ieee80211_is_bip_cipher(unsigned int c)
{
    return (c & IEEE80211_BIP_CIPHERS) && !(c & (c - 1));
}

static inline int
ieee80211_is_256_cipher(unsigned int c)
{
    return c == IEEE80211_CIPHER_CCMP_256 || c == IEEE80211_CIPHER_GCMP_256 ||
        c == IEEE80211_CIPHER_BIP_CMAC_256 || c == IEEE80211_CIPHER_BIP_GMAC_256;
}

static inline unsigned int
ieee80211_mmie_len(unsigned int c)
{
    /* Element header, Key ID, IPN and an 8- or 16-octet MIC. */
    return c == IEEE80211_CIPHER_BIP ? 18 : (ieee80211_is_bip_cipher(c) ? 26 : 0);
}

static inline enum ieee80211_cipher
ieee80211_choose_pairwise(unsigned int c)
{
    if (c & IEEE80211_CIPHER_GCMP_256) return IEEE80211_CIPHER_GCMP_256;
    if (c & IEEE80211_CIPHER_CCMP_256) return IEEE80211_CIPHER_CCMP_256;
    if (c & IEEE80211_CIPHER_GCMP) return IEEE80211_CIPHER_GCMP;
    if (c & IEEE80211_CIPHER_CCMP) return IEEE80211_CIPHER_CCMP;
    if (c & IEEE80211_CIPHER_TKIP) return IEEE80211_CIPHER_TKIP;
    if (c & IEEE80211_CIPHER_USEGROUP) return IEEE80211_CIPHER_USEGROUP;
    return IEEE80211_CIPHER_NONE;
}

static inline unsigned char
ieee80211_rsn_cipher_type(enum ieee80211_cipher c)
{
    switch (c) {
    case IEEE80211_CIPHER_USEGROUP: return 0;
    case IEEE80211_CIPHER_WEP40: return 1;
    case IEEE80211_CIPHER_TKIP: return 2;
    case IEEE80211_CIPHER_CCMP: return 4;
    case IEEE80211_CIPHER_WEP104: return 5;
    case IEEE80211_CIPHER_BIP: return 6;
    case IEEE80211_CIPHER_GCMP: return 8;
    case IEEE80211_CIPHER_GCMP_256: return 9;
    case IEEE80211_CIPHER_CCMP_256: return 10;
    case IEEE80211_CIPHER_BIP_GMAC: return 11;
    case IEEE80211_CIPHER_BIP_GMAC_256: return 12;
    case IEEE80211_CIPHER_BIP_CMAC_256: return 13;
    default: return 0xff;
    }
}

#define IEEE80211_TKIP_HDRLEN	8
#define IEEE80211_TKIP_MICLEN	8
#define IEEE80211_CCMP_HDRLEN	8
#define IEEE80211_CCMP_MICLEN	8
#define IEEE80211_WEP_IVLEN        4
#define IEEE80211_WEP_ICVLEN        4
#define IEEE80211_CCMP_PNLEN        6
#define IEEE80211_CCMP_256_HDRLEN    8
#define IEEE80211_CCMP_256_MICLEN    16
#define IEEE80211_CCMP_256_PNLEN    6
#define IEEE80211_TKIP_IVLEN        8
#define IEEE80211_TKIP_ICVLEN        4
#define IEEE80211_CMAC_PNLEN        6
#define IEEE80211_GMAC_PNLEN        6
#define IEEE80211_GCMP_HDRLEN        8
#define IEEE80211_GCMP_MICLEN        16
#define IEEE80211_GCMP_PNLEN        6

#define IEEE80211_PMK_LEN	32

#ifdef _KERNEL 

static __inline int
ieee80211_is_8021x_akm(enum ieee80211_akm akm)
{
	return akm == IEEE80211_AKM_8021X ||
	    akm == IEEE80211_AKM_SHA256_8021X ||
	    akm == IEEE80211_AKM_FT_8021X;
}

static __inline int
ieee80211_is_sha256_akm(enum ieee80211_akm akm)
{
	return akm == IEEE80211_AKM_SHA256_8021X ||
	    akm == IEEE80211_AKM_SHA256_PSK ||
	    akm == IEEE80211_AKM_SAE ||
	    akm == IEEE80211_AKM_FT_8021X ||
	    akm == IEEE80211_AKM_FT_PSK ||
	    akm == IEEE80211_AKM_FT_SAE;
}

static __inline int
ieee80211_is_ft_akm(enum ieee80211_akm akm)
{
	return akm == IEEE80211_AKM_FT_8021X ||
	    akm == IEEE80211_AKM_FT_PSK ||
	    akm == IEEE80211_AKM_FT_SAE;
}

static __inline int
ieee80211_is_psk_akm(enum ieee80211_akm akm)
{
	return akm == IEEE80211_AKM_PSK ||
	    akm == IEEE80211_AKM_SHA256_PSK ||
	    akm == IEEE80211_AKM_FT_PSK;
}

static __inline int
ieee80211_is_sae_akm(enum ieee80211_akm akm)
{
	return akm == IEEE80211_AKM_SAE ||
	    akm == IEEE80211_AKM_FT_SAE;
}

struct ieee80211_key {
	u_int8_t		k_id;		/* identifier (0-5) */
	enum ieee80211_cipher	k_cipher;
	u_int			k_flags;
#define IEEE80211_KEY_GROUP	0x00000001	/* group data key */
#define IEEE80211_KEY_TX	0x00000002	/* Tx+Rx */
#define IEEE80211_KEY_IGTK	0x00000004	/* integrity group key */
#define IEEE80211_KEY_PENDING	0x00000008	/* queued for firmware */
#define IEEE80211_KEY_SWCRYPTO	0x00000080	/* loaded for software crypto */

	u_int			k_len;
	u_int64_t		k_rsc[IEEE80211_NUM_TID];
	u_int64_t		k_mgmt_rsc;
	u_int64_t		k_tsc;
	u_int8_t		k_key[32];
	void			*k_priv;
};

#define IEEE80211_KEYBUF_SIZE	16

/*
 * Entry in the PMKSA cache.
 */
struct ieee80211_pmk {
	enum ieee80211_akm	pmk_akm;
	u_int32_t		pmk_lifetime;
#define IEEE80211_PMK_INFINITE	0

	u_int8_t		pmk_pmkid[IEEE80211_PMKID_LEN];
	u_int8_t		pmk_macaddr[IEEE80211_ADDR_LEN];
	u_int8_t		pmk_key[IEEE80211_PMK_LEN];

	TAILQ_ENTRY(ieee80211_pmk) pmk_next;
};

/* forward references */
struct	ieee80211com;
struct	ieee80211_node;

void	ieee80211_crypto_attach(struct _ifnet *);
void	ieee80211_crypto_detach(struct _ifnet *);

void	ieee80211_crypto_clear_groupkeys(struct ieee80211com *);
struct	ieee80211_key *ieee80211_get_txkey(struct ieee80211com *,
	    const struct ieee80211_frame *, struct ieee80211_node *);
struct	ieee80211_key *ieee80211_get_rxkey(struct ieee80211com *,
	    mbuf_t, struct ieee80211_node *);
mbuf_t ieee80211_encrypt(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);
mbuf_t ieee80211_decrypt(struct ieee80211com *, mbuf_t,
	    struct ieee80211_node *);

int	ieee80211_set_key(struct ieee80211com *, struct ieee80211_node *,
	    struct ieee80211_key *);
void	ieee80211_delete_key(struct ieee80211com *, struct ieee80211_node *,
	    struct ieee80211_key *);

void	ieee80211_eapol_key_mic(struct ieee80211_eapol_key *,
	    const u_int8_t *);
int	ieee80211_eapol_key_check_mic(struct ieee80211_eapol_key *,
	    const u_int8_t *);
#ifndef IEEE80211_STA_ONLY
void	ieee80211_eapol_key_encrypt(struct ieee80211com *,
	    struct ieee80211_eapol_key *, const u_int8_t *);
#endif
int	ieee80211_eapol_key_decrypt(struct ieee80211_eapol_key *,
	    const u_int8_t *);

struct	ieee80211_pmk *ieee80211_pmksa_add(struct ieee80211com *,
	    enum ieee80211_akm, const u_int8_t *, const u_int8_t *, u_int32_t);
struct	ieee80211_pmk *ieee80211_pmksa_find(struct ieee80211com *,
	    struct ieee80211_node *, const u_int8_t *);
void	ieee80211_derive_pmkid(enum ieee80211_akm, const u_int8_t *,
	    const u_int8_t *, const u_int8_t *, u_int8_t *);
void    ieee80211_kdf(const u_int8_t *, size_t, const u_int8_t *, size_t,
        const u_int8_t *, size_t, u_int8_t *, size_t);
void	ieee80211_derive_ptk(enum ieee80211_akm, enum ieee80211_cipher, const u_int8_t *,
	    const u_int8_t *, const u_int8_t *, const u_int8_t *,
	    const u_int8_t *, struct ieee80211_ptk *);
int	ieee80211_cipher_keylen(enum ieee80211_cipher);
int	ieee80211_rsn_keys_ready(const struct ieee80211com *, const struct ieee80211_node *);

int	ieee80211_wep_set_key(struct ieee80211com *, struct ieee80211_key *);
void	ieee80211_wep_delete_key(struct ieee80211com *,
	    struct ieee80211_key *);
mbuf_t ieee80211_wep_encrypt(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);
mbuf_t ieee80211_wep_decrypt(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);

int	ieee80211_tkip_set_key(struct ieee80211com *, struct ieee80211_key *);
void	ieee80211_tkip_delete_key(struct ieee80211com *,
	    struct ieee80211_key *);
mbuf_t ieee80211_tkip_encrypt(struct ieee80211com *,
	    mbuf_t, struct ieee80211_key *);
int    ieee80211_tkip_get_tsc(uint64_t *, uint64_t **, mbuf_t,
                              struct ieee80211_key *);
mbuf_t ieee80211_tkip_decrypt(struct ieee80211com *,
	    mbuf_t, struct ieee80211_key *);
void	ieee80211_tkip_mic(mbuf_t, int, const u_int8_t *,
	    u_int8_t[IEEE80211_TKIP_MICLEN]);
void	ieee80211_michael_mic_failure(struct ieee80211com *, u_int64_t);
#ifndef IEEE80211_STA_ONLY
void	ieee80211_michael_mic_failure_timeout(void *);
#endif

int	ieee80211_ccmp_set_key(struct ieee80211com *, struct ieee80211_key *);
void	ieee80211_ccmp_delete_key(struct ieee80211com *,
	    struct ieee80211_key *);
mbuf_t ieee80211_ccmp_encrypt(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);
int    ieee80211_ccmp_get_pn(uint64_t *, uint64_t **, mbuf_t,
                             struct ieee80211_key *);
mbuf_t ieee80211_ccmp_decrypt(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);

int	ieee80211_bip_set_key(struct ieee80211com *, struct ieee80211_key *);
void	ieee80211_bip_delete_key(struct ieee80211com *,
	    struct ieee80211_key *);
mbuf_t ieee80211_bip_encap(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);
mbuf_t ieee80211_bip_decap(struct ieee80211com *, mbuf_t,
	    struct ieee80211_key *);

#endif /* _KERNEL */
#endif /* _NET80211_IEEE80211_CRYPTO_H_ */
