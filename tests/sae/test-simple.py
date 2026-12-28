"""ClientKit credentials, profile replacement, selection and erasure in SimpleMtkWlan."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
net = root / "mtk80211/openbsd/net80211"
simple = root / "SimpleMtkWlan"


def section(path, start, end):
    text = path.read_text()
    i = text.index(start)
    return text[i:text.index(end, i)] + "\n"


def record(path, name):
    return section(path, "struct " + name + " {", "\n};") + "};\n"


def constants(path, prefix):
    return "".join(line + "\n" for line in path.read_text().splitlines()
                   if re.match(r"^#define\s+(" + prefix + r")\w*\s+", line))


io = net / "ieee80211_ioctl.h"
var = net / "ieee80211_var.h"
node = net / "ieee80211_node.c"
client = root / "include/ClientKit/Common.h"
main = r"""
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <sys/queue.h>
#include <sys/types.h>
#include <cstdint>
#define IFNAMSIZ 16
#define IEEE80211_WEP_NKID 4
#define IEEE80211_GROUP_NKID 6
#define IEEE80211_NWID_LEN 32
#define IEEE80211_PMK_LEN 32
#define IEEE80211_CACHE_SIZE 64
#define IEEE80211_M_STA 1
#define XYLog(...) ((void)0)
#define explicit_bzero(p,n) memset(p,0,n)
#define malloc(n,...) calloc(1,n)
"""
main += constants(client, "NWID_LEN|WPA_KEY_LEN")
main += record(client, "ioctl_nw_id") + record(client, "ioctl_wpa_key")
main += section(simple / "MtkWlanUserClient.cpp", "static bool personalLengths(", "IOReturn MtkWlanUserClient::")
main += constants(io, "IEEE80211_WPA_|IEEE80211_JOIN_|IEEE80211_NWKEY_OPEN")
main += constants(var, "IEEE80211_PROTO_|IEEE80211_F_PSK|IEEE80211_F_WEPON|IEEE80211_F_AUTO_JOIN|IEEE80211_F_RSNON|IEEE80211_C_RSN|IEEE80211_C_MFP|IEEE80211_C_WEP")
main += section(net / "ieee80211_crypto.h", "enum ieee80211_cipher {", "#define IEEE80211_PMK_LEN")
for name in ["ieee80211_nwkey", "ieee80211_wpapsk", "ieee80211_wpaparams", "ieee80211_join"]:
    main += record(io, name)
main += "struct ieee80211_key { ieee80211_cipher k_cipher; };\n" + record(var, "ieee80211_ess")
main += r"""
struct ieee80211_node { uint8_t ni_esslen, ni_essid[32]; };
struct ieee80211com {
    unsigned ic_opmode, ic_caps, ic_flags, ic_rsnprotos, ic_rsnakms, ic_rsnciphers;
    ieee80211_cipher ic_rsngroupcipher;
    int ic_des_esslen, ic_def_txkey;
    uint8_t ic_des_essid[32], ic_psk[32], ic_sae_password[64], ic_sae_identifier[254];
    uint8_t ic_sae_password_len, ic_sae_identifier_len;
    TAILQ_HEAD(, ieee80211_ess) ic_ess;
    ieee80211_key ic_nw_keys[6];
    int (*ic_set_key)(...);
    void (*ic_delete_key)(...);
};
static unsigned pbkdfCalls;
void pbkdf2_sha1(const char *p, const uint8_t *, size_t, int count, uint8_t *out, size_t n) {
    ++pbkdfCalls;
    assert(strlen(p) >= 8 && strlen(p) <= 63 && n == 32 && count == 4096);
    memset(out, 0x42, n);
}
void ieee80211_ft_clear(ieee80211com*) {}
void ieee80211_disable_wep(ieee80211com*) {}
int ieee80211_ess_setnwkeys(...) { abort(); }
int ieee80211_add_ess_with_sae(ieee80211com *, ieee80211_join *, const char *, size_t);
"""
main += section(net / "ieee80211_ioctl.c", "void\nieee80211_clear_sae_credentials(", "/* Keep in sync")
main += section(node, "void\nieee80211_del_ess(", "/* Keep in sync")
main += section(node, "static int\nieee80211_ess_setwpaparms(", "uint8_t\nieee80211_ess_adjust_rssi(")
main += section(node, "void\nieee80211_set_ess(", "void\nieee80211_node_attach(")
main += section(simple / "SimpleMtkWlan.cpp", "static bool preparePersonalNetwork(", "bool SimpleMtkWlan::joinSSID(")
main += r"""
int main() {
    ioctl_nw_id id = {};
    ioctl_wpa_key pass = {};
    size_t s, n;
    assert(!personalLengths(id, pass, s, n));
    memset(id.nwid, 'a', 32);
    strcpy(pass.key, "password");
    assert(personalLengths(id, pass, s, n) && s == 32 && n == 8);
    id.len = 33; assert(!personalLengths(id, pass, s, n)); id.len = 32;
    pass.len = 65; assert(!personalLengths(id, pass, s, n)); pass.len = 64;
    assert(personalLengths(id, pass, s, n) && s == 32 && n == 64);
    ieee80211com ic = {};
    ic.ic_opmode = IEEE80211_M_STA;
    TAILQ_INIT(&ic.ic_ess);
    ieee80211_node ni = {};
    ni.ni_esslen = 32;
    memcpy(ni.ni_essid, id.nwid, 32);
    ieee80211_join j = {};
    auto prepare = [&](size_t len) {
        j = {};
        return preparePersonalNetwork(&ic, id.nwid, s, pass.key, len, j);
    };
    assert(!prepare(8));
    ic.ic_caps = IEEE80211_C_RSN;
    assert(!prepare(7) && !prepare(64) && prepare(8));
    assert(j.i_wpapsk.i_enabled && !(j.i_wpaparams.i_akms & IEEE80211_WPA_AKM_SAE));
    ic.ic_caps |= IEEE80211_C_MFP;
    assert(!prepare(65));
    auto save = [&](size_t len) {
        assert(prepare(len));
        assert(!ieee80211_add_ess_with_sae(&ic, &j, pass.key, len));
        auto *e = TAILQ_FIRST(&ic.ic_ess);
        assert(e && !TAILQ_NEXT(e, ess_next));
        ieee80211_set_ess(&ic, e, &ni);
        assert(ic.ic_sae_password_len == len && !memcmp(ic.ic_sae_password, pass.key, len));
        assert((ic.ic_rsnakms & (IEEE80211_AKM_SAE | IEEE80211_AKM_FT_SAE)) ==
               (IEEE80211_AKM_SAE | IEEE80211_AKM_FT_SAE));
        assert((ic.ic_rsnciphers & IEEE80211_AES_CIPHERS) == IEEE80211_AES_CIPHERS);
    };
    save(8);
    assert(ic.ic_flags & IEEE80211_F_PSK);
    assert(ic.ic_psk[0] == 0x42 && pbkdfCalls == 2);
    memset(pass.key, 'x', 64);
    save(64);
    assert(!(ic.ic_flags & IEEE80211_F_PSK) && !ic.ic_psk[0]);
    pass.key[2] = 0;
    save(14);
    assert(!ic.ic_sae_password[14] && !(ic.ic_flags & IEEE80211_F_PSK));
    save(1);
    assert(pbkdfCalls == 2 && !ic.ic_sae_password[1]);
    assert(prepare(0) && !ieee80211_add_ess(&ic, &j));
    auto *e = TAILQ_FIRST(&ic.ic_ess);
    assert(!e->sae_password_len && !e->sae_password[0] && !(e->flags & IEEE80211_F_RSNON));
    ieee80211_deselect_ess(&ic);
    assert(!ic.ic_sae_password_len && !ic.ic_sae_password[0] && !ic.ic_rsnakms);
    ieee80211_del_ess(&ic, nullptr, 0, 1);
    assert(TAILQ_EMPTY(&ic.ic_ess));
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "simple"
    subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", "-x", "c++", "-", "-o", str(exe)],
                   input=main, text=True, check=True)
    subprocess.run([exe], check=True)
