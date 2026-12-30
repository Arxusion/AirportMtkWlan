#!/bin/bash
# Optional live, entirely offline reference peer. See docs/wpa3-sae.md.
set -euo pipefail
: "${HOSTAP_SRC:?Set HOSTAP_SRC to the unpacked hostapd-2.11 directory}"
here="$(cd "$(dirname "$0")" && pwd)"
openssl="${OPENSSL_PREFIX:-$(brew --prefix openssl@3)}"
output="$(mktemp -d "${TMPDIR:-/tmp}/hostap-sae.XXXXXXXX")"
trap 'rm -rf "$output"' EXIT
(
    cd "$HOSTAP_SRC/src"
    clang -O2 -Wno-deprecated-declarations -Wno-incompatible-pointer-types -Wno-gnu-folding-constant \
        -DCONFIG_SAE -DCONFIG_SAE_PK -DCONFIG_ECC -DCONFIG_NO_RANDOM_POOL \
        -DCONFIG_SHA384 -DCONFIG_SHA512 -DCONFIG_SHA256 -DCONFIG_OPENSSL_CMAC \
        -I. -Iutils -I"$openssl/include" -L"$openssl/lib" "$here/peer-hostap.c" \
        common/{sae,sae_pk,dragonfly,wpa_common,ieee802_11_common}.c \
        utils/{common,os_unix,wpabuf,wpa_debug,base64}.c \
        crypto/{dh_groups,crypto_openssl,aes-siv,aes-ctr,sha{256,384,512}-{prf,kdf}}.c \
        -lcrypto -Wl,-dead_strip -o "$output/peer"
)
SAE_HOSTAP_PEER="$output/peer" python3 "$here/test-sae.py"
(
    cd "$HOSTAP_SRC/src"
    clang -dynamiclib -O2 -Wno-deprecated-declarations -Wno-incompatible-pointer-types -Wno-gnu-folding-constant \
        -DCONFIG_NO_VLAN -DCONFIG_NO_RADIUS -DCONFIG_TESTING_OPTIONS -DCONFIG_SAE -DCONFIG_SAE_PK \
        -DCONFIG_IEEE80211R_AP -DCONFIG_IEEE80211R -DCONFIG_ECC -DCONFIG_NO_RANDOM_POOL \
        -DCONFIG_SHA384 -DCONFIG_SHA512 -DCONFIG_SHA256 -DCONFIG_OPENSSL_CMAC \
        -I. -Iutils -I"$openssl/include" -L"$openssl/lib" "$here/peer-eapol.c" \
        ap/{wpa_auth,wpa_auth_ft,wpa_auth_ie,pmksa_cache_auth}.c \
        common/{ieee802_11_common,wpa_common,sae,sae_pk,dragonfly}.c \
        utils/{common,os_unix,wpabuf,wpa_debug,base64,eloop,bitfield}.c \
        crypto/{dh_groups,crypto_openssl,aes-siv,aes-ctr,sha1-prf,sha{256,384,512}-{prf,kdf}}.c \
        -lcrypto -Wl,-dead_strip -o "$output/peer-ap.dylib"
)
HOSTAP_EAPOL_DYLIB="$output/peer-ap.dylib" python3 "$here/test-ft.py"
echo "Repeating the hostapd exchanges with M1 delivered before the association response"
HOSTAP_EARLY_M1=1 HOSTAP_EAPOL_DYLIB="$output/peer-ap.dylib" python3 "$here/test-ft.py"
