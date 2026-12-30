"""RSNE parser/selection, FT-SAE initial association and over-the-air transitions."""
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

here = Path(__file__).resolve().parent
openbsd = here.parents[1] / "mtk80211/openbsd"
net = openbsd / "net80211"
crypto = openbsd / "crypto"


def section(name, begin, end):
    text = (net / ("ieee80211" + name)).read_text()
    i = text.index(begin)
    return text[i:text.index(end, i)] + "\n"


def source(path):
    return "\n".join(line for line in path.read_text().splitlines()
                     if not line.startswith("#include ")) + "\n"


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / "crypto").mkdir()
    for name in ["aes.h", "cmac.h", "gmac.h", "sae_i31.h"]:
        (path / "crypto" / name).write_text((crypto / name).read_text())
    body = """
#include "host-hmac.hpp"
#include "cipher-host.hpp"
#define htobe64(x) __builtin_bswap64(x)
#define htole16(x) (x)
#define __packed __attribute__((packed))
#define IEEE80211_PMK_LEN 32
#define EAPOL_KEY_NONCE_LEN 32
#define IEEE80211_PMKID_LEN 16
"""
    body += section("_crypto.h", "enum ieee80211_cipher {", "#define IEEE80211_PMK_LEN")
    body += section("_crypto.h", "static __inline int\nieee80211_is_8021x_akm(", "#define IEEE80211_KEYBUF_SIZE")
    body += section("_priv.h", "#define IEEE80211_RSNIE_MAXLEN", "/* unaligned little endian")
    body += section(".h", "#define EAPOL_KEY_NONCE_LEN", "enum ieee80211_htprot")
    body += section(".h", "#define IEEE80211_RSNCAP_PREAUTH", "#define IEEE80211_RSNCAP_EXTENDED_KEYID")
    body += source(net / "ieee80211_ft.h")
    body += source(net / "ieee80211_transition.h")
    body += source(net / "ieee80211_sae.h")
    node = (net / "ieee80211_node.h").read_text()
    body += "\n".join(line for line in node.splitlines()
                      if line.startswith("#define IEEE80211_NODE_") and not line.endswith("\\")) + "\n"
    body += "struct CTimeout;\n"
    body += section("_var.h", "struct ieee80211_assoc_wait {", "struct ieee80211com {")
    body += '#include "ft-host.hpp"\n'
    for name in ("sha2.h", "sha2.c", "aes.c", "cmac.c", "key_wrap.h", "key_wrap.c"):
        body += source(crypto / name)
    body += "static ieee80211_pmk cache;\n#define ieee80211_pmksa_add(...) (&cache)\n"
    body += '#include "ieee80211_sae_crypto.h"\n#include "ieee80211_sae_pk.h"\n'
    body += source(net / "ieee80211_sae.cpp") + "#undef ieee80211_pmksa_add\n"
    body += section("_crypto.c", "int\nieee80211_cipher_keylen(", "int\nieee80211_set_key(")
    body += section("_crypto.c", "void\nieee80211_kdf(", "static void\nieee80211_pmkid_sha1")
    body += section("_input.c", "enum ieee80211_cipher\nieee80211_parse_rsn_cipher(", "int\nieee80211_parse_wpa(")
    body += "#define AIRPORT_WCL\n"
    body += section("_node.c", "void\nieee80211_choose_rsnparams(", "int\nieee80211_get_rate(")
    body += "#undef AIRPORT_WCL\n"
    body += section("_output.c", "u_int8_t *\nieee80211_add_rsn_body(", "u_int8_t *\nieee80211_add_wpa(")
    body += '#include "eapol-host.hpp"\n'
    body += '#include "assoc-host.hpp"\n'
    body += "#define AIRPORT_WCL\n"
    body += section("_var.h", "struct ieee80211_wcl_assoc_result {", "struct ieee80211_beacon_event {")
    body += section("_proto.c", "bool\nieee80211_wcl_candidate_failed(", "\n}\n") + "\n}\n"
    # Include the actual header, WCL and refusal paths. Successful association
    # continues through the full SAE/FT harness below.
    body += section("_input.c", "void\nieee80211_assoc_cancel(", "    associd = LE_READ_2(frm);")
    body += "    ++acceptedHeaders;\n}\n#undef AIRPORT_WCL\n"
    body += '#undef IEEE80211_SEND_MGMT\n#define IEEE80211_SEND_MGMT(...) (++starts)\n'
    body += '#undef timeout_del\n#define timeout_del(...)\n#undef timeout_set\n#define timeout_set(...)\n'
    hal = (here.parents[1] / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()
    body += hal[hal.index("struct mwx_mgmt_retry {"):hal.index("struct mwx_setkey_task_arg {")]
    body += section("_input.c", "int\nieee80211_save_ie(", "static bool\nieee80211_rates_have_selector")
    body += section("_node.c", "static void\nieee80211_node_clear_link(", "u_int8_t\nieee80211_node_getrssi(")
    body += section("_node.c", "void\nieee80211_node_set_timeouts(", "\n}\n") + "\n}\n"
    body += section("_crypto.c", "void\nieee80211_eapol_key_mic(", "/*\n * Add a PMK entry")
    body += section("_pae_output.c", "int\nieee80211_send_eapol_key(", "/*\n * EAPOL-Key Request frames")
    body += section("_pae_input.c", "void\tieee80211_recv_4way_msg1(", "/*\n * Process Message 1 of the WPA Group")
    body += source(net / "ieee80211_ft.cpp")
    body += """
static int write_m2(ieee80211com *ic, ieee80211_node *ni, uint8_t *frm) {
    const auto *start = frm;
    mbuf_t m = nullptr;
"""
    body += section("_pae_output.c", "        frm = ieee80211_add_rsn(frm, ic, ni);",
                    "\n    }\n    size_t l = frm")
    body += '    return int(frm - start);\n}\n#include "ft-cases.hpp"\n'
    exe = path / "test"
    peer = os.getenv("HOSTAP_EAPOL_DYLIB")
    extra = ["-DHOSTAP_EAPOL_PEER", "-x", "none", peer] if peer else []
    subprocess.run(["clang++", "-std=c++14", "-O1", "-Wno-unknown-attributes", "-Wno-deprecated-declarations",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(path), "-I", str(here), "-I", str(net),
                    "-I", str(here.parents[1] / "AirportMtkWlan/WCL"), "-x", "c++", "-", *extra, "-o", str(exe)],
                   input=body, text=True, check=True)
    records = json.loads((here / "ft-fixtures.json").read_text())
    assert len(records) == 4 and all(len(row) == 18 for row in records)
    eapol = json.loads((here / "eapol-fixtures.json").read_text())
    assert len(eapol) == 8 and all(len(row) == 15 for row in eapol)
    cases = [row + eapol[2*i] + eapol[2*i+1] for i, row in enumerate(records)]
    stream = b"".join(struct.pack("<H", len(v)) + v for row in cases for v in map(bytes.fromhex, row))
    env = dict(os.environ)
    if peer and os.getenv("HWSIM_SAE_PK"):
        import re
        hwsim = Path(os.environ["HWSIM_SAE_PK"]).read_text()
        examples = dict(re.findall(r'^SAE_PK_(\w+) = "([^"]+)"', hwsim, re.M))
        env["HWSIM_PK_EXAMPLE"] = examples["SEC3_M"] + ":" + examples["19_PK"]
    subprocess.run([exe], input=stream, check=True, env=env)
