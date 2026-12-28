"""Exercise the Tahoe capability vector and WCL join before/after transition selection."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = r"""
#include <cassert>
#include "AirportMtkWlan/WCL/WCL.hpp"
using namespace AirportWCL;

int main() {
    for (unsigned awdl = 0; awdl <= 1; ++awdl) {
        uint8_t caps[21] = {};
        caps[2] = 0x1e;
        caps[5] = 0x40;
        caps[9] = 2 | awdl;
        addTahoeSecurityCapabilities(caps, false);
        assert(!caps[6] && caps[9] == (2 | awdl));
        addTahoeSecurityCapabilities(caps, true);
        assert(caps[6] == 1 && caps[9] == (26 | awdl));
        assert(caps[2] == 0x1e && caps[5] == 0x40);
    }
    const uint8_t pure[] = {48,20,1,0,0,15,172,4,1,0,0,15,172,4,
                            1,0,0,15,172,8,0xcc,0};
    uint8_t request[0x2cc] = {};
    request[0x10] = 1;
    request[0x15] = 0x10;
    request[0x1c] = 1;
    request[0x20] = 'a';
    request[0x44] = 32;
    request[0x48] = 10;
    memset(request + 0x50, 'x', 32);
    request[0xd4] = sizeof(pure);
    memcpy(request + 0xd6, pure, sizeof(pure));
    request[0x214] = 1;
    request[0x21c] = 2;
    JoinRequest j = {};
    assert(decodeJoin(request, sizeof(request), j));
    assert(preparePersonalJoin(j, true, true, false, true));
    assert(j.upperAuth == 0x1000 && isPassphrase(j));
    assert(!j.personalTransition);
    assert(classifyLegacyAuth(j) == LegacyAuth::Personal);
    assert(j.rsnLength == sizeof(pure) && !memcmp(j.rsn, pure, sizeof(pure)));
    JoinRequest shortKey = j;
    shortKey.keyLength = 1;
    assert(classifyLegacyAuth(shortKey) == LegacyAuth::Personal);
    shortKey.upperAuth = 8;
    assert(classifyLegacyAuth(shortKey) == LegacyAuth::Invalid);
    j.rsnLength = 0;
    assert(preparePersonalJoin(j, false, false, false, false));
    assert(j.upperAuth == 0x1000);
    // A malformed override must not change the requested authentication.
    j.rsnLength = sizeof(pure) - 1;
    assert(!validRSNOverride(j.rsn, j.rsnLength));
    assert(j.upperAuth == 0x1000 && classifyLegacyAuth(j) == LegacyAuth::Invalid);
    j.rsnLength = 0;
    j.upperAuth = 8;
    j.keyCipher = 6;
    assert(!isPassphrase(j) && classifyLegacyAuth(j) == LegacyAuth::Personal);
    // GCMP as group cipher also ends in 08. It must not be mistaken for SAE.
    const uint8_t mixed[] = {48,24,1,0,0,15,172,8,1,0,0,15,172,4,
                             2,0,0,15,172,2,0,15,172,8,0xc0,0};
    j.upperAuth = 0x1000;
    j.rsnLength = sizeof(mixed);
    memcpy(j.rsn, mixed, sizeof(mixed));
    // A cached PSK PMK must never satisfy an explicit SAE request.
    assert(!preparePersonalJoin(j, true, true, true, true));
    assert(classifyLegacyAuth(j) == LegacyAuth::Invalid);
    j.upperAuth = 8;
    assert(preparePersonalJoin(j, true, true, true, true));
    assert(j.upperAuth == 8 && !memcmp(j.rsn, mixed, sizeof(mixed)));
    assert(j.personalTransition);
    j.keyCipher = 10;
    j.rsn[24] = 0x80;
    const JoinRequest original = j;
    assert(preparePersonalJoin(j, true, true, true, true));
    assert(j.upperAuth == 0x1000 && j.rsnLength == sizeof(mixed));
    assert(preparePersonalJoin(j, true, true, true, true));
    assert(!memcmp(j.rsn, original.rsn, j.rsnLength));
    assert(j.personalTransition);
    assert(!preparePersonalJoin(j, true, true, true, false));
    assert(!preparePersonalJoin(j, true, false, true, true));
    struct {
        unsigned ad_auth_lower, ad_auth_upper, ad_ssid_len, ad_rsn_ie_len, ad_flags;
        uint8_t ad_ssid[32], ad_rsn_ie[258];
        struct { uint8_t octet[6]; } ad_bssid;
        struct { unsigned key_len, key_cipher_type, key_index; uint8_t key[32]; } ad_key;
    } legacy = {};
    legacy.ad_auth_lower = 1;
    legacy.ad_auth_upper = 8;
    legacy.ad_ssid_len = 32;
    legacy.ad_key.key_len = 32;
    legacy.ad_key.key_cipher_type = 10;
    memset(legacy.ad_ssid, 's', 32);
    memset(legacy.ad_key.key, 'x', 32);
    legacy.ad_rsn_ie_len = sizeof(mixed);
    memcpy(legacy.ad_rsn_ie, mixed, sizeof(mixed));
    JoinRequest lj = {};
    assert(decodeLegacyJoin(legacy, lj) && lj.ssidLength == 32 && lj.keyLength == 32);
    assert(preparePersonalJoin(lj, true, true, true, true));
    assert(lj.upperAuth == 0x1000 && classifyLegacyAuth(lj) == LegacyAuth::Personal);
    legacy.ad_key.key_len++;
    assert(!decodeLegacyJoin(legacy, lj));
    legacy.ad_key.key_len--;
    legacy.ad_bssid.octet[0] = 1;
    assert(!decodeLegacyJoin(legacy, lj));
    legacy.ad_bssid.octet[0] = 2;
    legacy.ad_rsn_ie_len = 258;
    assert(!decodeLegacyJoin(legacy, lj));
    legacy.ad_rsn_ie_len = 0;
    legacy.ad_ssid_len = 33;
    assert(!decodeLegacyJoin(legacy, lj));
    j.key[0] = 0xc3; j.key[1] = 0xa9;
    j.keyLength = sizeof(j.key);
    assert(classifyLegacyAuth(j) == LegacyAuth::Personal);
    j.keyLength++;
    assert(classifyLegacyAuth(j) == LegacyAuth::Invalid);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "wcl-security"
    subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", "-I", str(root), "-x", "c++", "-", "-o", str(exe)],
                   input=source, text=True, check=True)
    subprocess.run([exe], check=True)
