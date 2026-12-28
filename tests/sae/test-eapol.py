"""Check actual net80211 descriptor branches and SAE/PSK-SHA256 PTKs against Python HMAC."""
from pathlib import Path
import hashlib
import hmac
import subprocess
import tempfile

here = Path(__file__).resolve().parent
net = here.parents[1] / "mtk80211/openbsd/net80211"


def section(filename, begin, end):
    text = (net / filename).read_text()
    start = text.index(begin)
    return text[start:text.index(end, start)]


src = """
#include <cassert>
#include <cstdio>
#include <cstring>
#include <sys/types.h>
#include "host-hmac.hpp"
#define SHA256_DIGEST_LENGTH 32
#define htole16(x) (x)
#define IEEE80211_ADDR_LEN 6
#define EAPOL_KEY_NONCE_LEN 32
#define IEEE80211_PMK_LEN 32
#define __packed __attribute__((packed))
#define EAPOL_KEY_DROP(reason) return false
"""
src += section("ieee80211_var.h", "#define IEEE80211_PROTO_NONE", "\n\n") + "\n"
src += section("ieee80211.h", "#define EAPOL_KEY_VERSION_MASK", "#define EAPOL_KEY_PAIRWISE")
src += section("ieee80211.h", "struct ieee80211_ptk {", "#define IEEE80211_PMKID_LEN")
src += section("ieee80211_crypto.h", "enum ieee80211_cipher {", "#define IEEE80211_TKIP_HDRLEN")
src += "static int " + section("ieee80211_crypto.h", "ieee80211_is_sae_akm(", "\n}") + "\n}\n"
src += "static int " + section("ieee80211_crypto.h", "ieee80211_is_sha256_akm(", "\n}") + "\n}\n"
src += """
struct Node { int ni_rsnakms, ni_rsnprotos, ni_rsncipher, ni_rsngroupcipher; };
static bool accept(Node *ni, unsigned info) {
    unsigned desc;
"""
src += section("ieee80211_pae_input.c", "    desc = info &", "    /* make sure the key data")
src += """
    return true;
}
static unsigned transmit(Node *ni, unsigned info) {
"""
src += section("ieee80211_pae_output.c", "    info &= ~EAPOL_KEY_VERSION_MASK;", "    BE_WRITE_2(key->info")
src += """
    return info;
}
static void ieee80211_prf(const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, uint8_t *, size_t) { assert(false); }
"""
src += section("ieee80211_crypto.c", "void\nieee80211_kdf(", "static void\nieee80211_pmkid_sha1")
src += """
int main() {
    Node n = {IEEE80211_AKM_SAE, IEEE80211_PROTO_RSN, IEEE80211_CIPHER_CCMP, IEEE80211_CIPHER_CCMP};
    for (unsigned version = 0; version < 8; ++version) {
        n.ni_rsnakms = IEEE80211_AKM_SAE;
        assert(accept(&n, 0x88 | version) == (version == 0));
        assert(transmit(&n, 0x108 | version) == 0x108);
        n.ni_rsnakms = IEEE80211_AKM_FT_SAE;
        assert(accept(&n, 0x88 | version) == (version == 0));
        assert(transmit(&n, 0x108 | version) == 0x108);
        n.ni_rsnakms = IEEE80211_AKM_PSK;
        assert(accept(&n, 0x88 | version) == (version == 2));
        assert(transmit(&n, 0x108 | version) == 0x10a);
        n.ni_rsnakms = IEEE80211_AKM_SHA256_PSK;
        assert(accept(&n, 0x88 | version) == (version == 3));
        assert(transmit(&n, 0x108 | version) == 0x10b);
    }
    n.ni_rsnakms = IEEE80211_AKM_SAE;
    n.ni_rsnprotos = IEEE80211_PROTO_WPA;
    assert(!accept(&n, 0x88));
    n.ni_rsnprotos = IEEE80211_PROTO_RSN;
    n.ni_rsncipher = IEEE80211_CIPHER_TKIP;
    assert(!accept(&n, 0x88));

    uint8_t input[108];
    for (unsigned i = 0; i < sizeof(input); ++i) input[i] = i;
    ieee80211_ptk ptk;
    const ieee80211_cipher suites[] = {IEEE80211_CIPHER_CCMP, IEEE80211_CIPHER_GCMP,
        IEEE80211_CIPHER_CCMP_256, IEEE80211_CIPHER_GCMP_256};
    const ieee80211_akm akms[] = {IEEE80211_AKM_SAE, IEEE80211_AKM_SHA256_PSK};
    for (auto cipher : suites) {
        n.ni_rsncipher = cipher;
        for (auto group : suites) {
            n.ni_rsngroupcipher = group;
            assert(accept(&n, 0x88));
            assert(!accept(&n, 0x8a));
            assert(transmit(&n, 0x10f) == 0x108);
        }
        n.ni_rsngroupcipher = IEEE80211_CIPHER_TKIP;
        assert(!accept(&n, 0x88));
        for (auto akm : akms) {
            memset(&ptk, 0xff, sizeof(ptk));
            // Both address and nonce pairs arrive in descending order.
            ieee80211_derive_ptk(akm, cipher, input, input + 38, input + 32,
                                 input + 76, input + 44, &ptk);
            fwrite(&ptk, 1, sizeof(ptk), stdout);
        }
    }
}
"""

data = bytes(range(108))


def block(n, bits):
    msg = (n.to_bytes(2, "little") + b"Pairwise key expansion" + data[32:] +
           bits.to_bytes(2, "little"))
    return hmac.digest(data[:32], msg, hashlib.sha256)


with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "ptk"
    subprocess.run(["clang++", "-std=c++14", "-Wno-deprecated-declarations",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(here), "-x", "c++", "-", "-o", str(exe)],
                   input=src, text=True, check=True)
    short = block(1, 384) + block(2, 384)[:16] + bytes(16)
    long = block(1, 512) + block(2, 512)
    assert subprocess.check_output([exe]) == short * 4 + long * 4
