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
client = simple / "MtkWlanUserClient.cpp"
main = r"""
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <sys/queue.h>
#include <sys/types.h>
#include <cstdint>
#include <initializer_list>
#define ETHER_ADDR_LEN 6
#include "ClientKit/Common.h"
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
main += section(client, "static bool personalLengths(", "IOReturn MtkWlanUserClient::")
main += constants(io, "IEEE80211_WPA_|IEEE80211_JOIN_|IEEE80211_NWKEY_OPEN")
main += constants(var, "IEEE80211_PROTO_|IEEE80211_F_PSK|IEEE80211_F_WEPON|IEEE80211_F_AUTO_JOIN|IEEE80211_F_RSNON|IEEE80211_C_RSN|IEEE80211_C_MFP|IEEE80211_C_WEP")
main += section(net / "ieee80211_crypto.h", "enum ieee80211_cipher {", "#define IEEE80211_PMK_LEN")
for name in ["ieee80211_nwkey", "ieee80211_wpapsk", "ieee80211_wpaparams", "ieee80211_join"]:
    main += record(io, name)
main += "struct ieee80211_key { ieee80211_cipher k_cipher; };\n" + record(var, "ieee80211_ess")
main += r"""
struct ieee80211_node { uint8_t ni_esslen, ni_essid[32]; };
struct ieee80211com {
    ieee80211_node *ic_bss;
    int ic_state, leaves, scans;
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
enum { IEEE80211_S_SCAN = 1, IEEE80211_S_AUTH, IEEE80211_S_ASSOC, IEEE80211_S_RUN };
#define IEEE80211_SEND_MGMT(ic, ...) (++(ic)->leaves)
#define ieee80211_new_state(ic, state, arg) ((ic)->ic_state = state, ++(ic)->scans)
#define OSDynamicCast(type, p) static_cast<type *>(p)
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotFound };
struct OSObject {};
struct Hal { ieee80211com *ic; ieee80211com *get80211Controller() { return ic; } };
struct SimpleMtkWlan {
    Hal *fHalService;
    bool joinSSID(const char *, size_t, const char *, size_t);
};
struct MtkWlanUserClient : OSObject {
    SimpleMtkWlan *fDriver;
    static int sJOIN(OSObject *, void *, bool);
    static int sDISASSOCIATE(OSObject *, void *, bool);
    static int sDISASSOCIATE_NWID(OSObject *, void *, bool);
};
"""
main += section(net / "ieee80211_ioctl.c", "void\nieee80211_clear_sae_credentials(", "/* Keep in sync")
main += section(node, "struct ieee80211_ess *\nieee80211_get_ess(", "/* Keep in sync")
main += section(node, "static int\nieee80211_ess_setwpaparms(", "uint8_t\nieee80211_ess_adjust_rssi(")
main += section(node, "void\nieee80211_set_ess(", "void\nieee80211_node_attach(")
main += section(simple / "SimpleMtkWlan.cpp", "static bool preparePersonalNetwork(", "bool SimpleMtkWlan::associateSSID(")
main += section(client, "static IOReturn disassociateSSID(", "IOReturn MtkWlanUserClient::\nsSCAN(")
main += r"""
static void deleteProfile(unsigned length, int zero, bool prefix) {
    ieee80211com ic{};
    TAILQ_INIT(&ic.ic_ess);
    ic.ic_opmode = IEEE80211_M_STA;
    ic.ic_caps = IEEE80211_C_RSN | IEEE80211_C_MFP;
    Hal hal{&ic};
    SimpleMtkWlan driver{&hal};
    MtkWlanUserClient user;
    user.fDriver = &driver;
    ioctl_join join{};
    auto &id = join.nwid;
    id.version = IOCTL_VERSION;
    id.len = length;
    memset(id.nwid, 'a', length);
    if (zero >= 0) id.nwid[zero] = 0;
    join.wpa_key.len = 1;
    join.wpa_key.key[0] = 'x';
    assert(!user.sJOIN(&user, &join, true));
    if (prefix) {
        auto other = join;
        other.nwid.len = zero;
        other.wpa_key.key[0] = 'y';
        assert(!user.sJOIN(&user, &other, true));
    }
    auto find = [&](int n) { return ieee80211_get_ess(&ic, id.nwid, n); };
    ieee80211_node ni{};
    ni.ni_esslen = length;
    memcpy(ni.ni_essid, id.nwid, length);
    ic.ic_state = IEEE80211_S_RUN;
    ic.ic_bss = &ni;
    ieee80211_set_ess(&ic, find(length), &ni);
    auto unchanged = [&] {
        assert(!ic.leaves && !ic.scans && ic.ic_state == IEEE80211_S_RUN);
        assert(ic.ic_sae_password_len == 1 && ic.ic_sae_password[0] == 'x');
        assert((ic.ic_flags & IEEE80211_F_AUTO_JOIN) && find(length));
        if (prefix) assert(find(zero) && find(zero)->sae_password[0] == 'y');
    };
    auto counted = [&](ioctl_nw_id request) {
        return user.sDISASSOCIATE_NWID(&user, &request, true);
    };
    for (unsigned invalid : {0u, NWID_LEN + 1u, UINT32_MAX}) {
        auto bad = id;
        bad.len = invalid;
        assert(counted(bad) == kIOReturnBadArgument);
        unchanged();
    }
    auto bad = id;
    ++bad.version;
    assert(counted(bad) == kIOReturnBadArgument);
    bad = id;
    bad.nwid[0] = 'b';
    assert(counted(bad) == kIOReturnNotFound);
    unchanged();

    ioctl_disassociate text{};
    memcpy(text.ssid, id.nwid, length);
    if (zero >= 0) {
        assert(user.sDISASSOCIATE(&user, &text, true) == kIOReturnBadArgument);
        unchanged();
        // A text-only client may have zero-padded everything after the prefix.
        memset(text.ssid + zero, 0, NWID_LEN - zero);
        assert(user.sDISASSOCIATE(&user, &text, true) == kIOReturnBadArgument);
        unchanged();
        if (prefix) {
            // The ambiguity can exist only in the saved list. The current
            // network and the requested network both have the short name.
            ni.ni_esslen = zero;
            ieee80211_set_ess(&ic, find(zero), &ni);
            assert(user.sDISASSOCIATE(&user, &text, true) == kIOReturnBadArgument);
            assert(!ic.leaves && !ic.scans && find(length) && find(zero));
            assert(ic.ic_sae_password[0] == 'y');
            ni.ni_esslen = length;
            ieee80211_set_ess(&ic, find(length), &ni);
        }
        assert(!counted(id));
    } else {
        assert(!user.sDISASSOCIATE(&user, &text, true));
    }
    assert(ic.leaves == 1 && ic.scans == 1 && !find(length));
    assert(!ic.ic_sae_password_len && !ic.ic_sae_password[0] && !ic.ic_des_esslen);
    if (prefix) {
        assert(find(zero) && find(zero)->sae_password[0] == 'y');
        assert(ic.ic_flags & IEEE80211_F_AUTO_JOIN);
        // Even after the binary profile is gone, never truncate nonzero suffixes.
        if (zero + 1 < NWID_LEN) {
            auto invalid = text;
            invalid.ssid[zero + 1] = 'b';
            assert(user.sDISASSOCIATE(&user, &invalid, true) == kIOReturnBadArgument);
            assert(ic.scans == 1 && find(zero));
        }
        assert(!user.sDISASSOCIATE(&user, &text, true));
    }
    assert(TAILQ_EMPTY(&ic.ic_ess) && !(ic.ic_flags & IEEE80211_F_AUTO_JOIN));
}

static void disconnectUnsaved() {
    ieee80211com ic{};
    TAILQ_INIT(&ic.ic_ess);
    Hal hal{&ic};
    SimpleMtkWlan driver{&hal};
    MtkWlanUserClient user;
    user.fDriver = &driver;
    ieee80211_node ni{3, {'a','b','c'}};
    ic.ic_bss = &ni;
    ioctl_disassociate text{};
    for (bool named : {false, true}) {
        ic.ic_state = IEEE80211_S_RUN;
        if (named) memcpy(text.ssid, ni.ni_essid, ni.ni_esslen);
        assert(!user.sDISASSOCIATE(&user, &text, true));
    }
    assert(ic.leaves == 2 && ic.scans == 2 && TAILQ_EMPTY(&ic.ic_ess));
}

int main() {
    disconnectUnsaved();
    for (int length = 1; length <= NWID_LEN; ++length) {
        deleteProfile(length, -1, false);
        for (int zero = 0; zero < length; ++zero) {
            deleteProfile(length, zero, false);
            if (zero) deleteProfile(length, zero, true);
        }
    }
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
                    "-fno-sanitize-recover=all", "-I", str(root / "include"), "-x", "c++", "-", "-o", str(exe)],
                   input=main, text=True, check=True)
    subprocess.run([exe], check=True)
