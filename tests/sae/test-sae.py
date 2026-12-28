"""Compile the driver's SAE state machine with host packet and HMAC adapters."""
from pathlib import Path
import os
import random
import subprocess
import tempfile

here = Path(__file__).resolve().parent
net = here.parents[1] / 'mtk80211/openbsd/net80211'
source = (net / 'ieee80211_sae.cpp').read_text()
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    # Omit only the kernel headers. The test compiles the driver's own SAE code.
    crypto = net.parent / "crypto"
    (path / "crypto").mkdir()
    (path / "crypto/sae_i31.h").write_text((crypto / "sae_i31.h").read_text())
    for header in ("aes.h", "cmac.h"):
        (path / "crypto" / header).write_text((crypto / header).read_text())
    sha = '#define MIN(a,b) ((a)<(b)?(a):(b))\n'
    sha += (crypto / "sha2.h").read_text() + "\n" + (crypto / "sha2.c").read_text()
    for source_name in ("aes.h", "cmac.h", "aes.c", "cmac.c"):
        sha += "\n" + (crypto / source_name).read_text()
    (path / "sha-driver.inc").write_text("\n".join(
        line for line in sha.splitlines() if not line.startswith("#include ")))
    (path / 'sae-driver.inc').write_text(source[source.index('#include "ieee80211_sae_crypto.h"'):])
    subprocess.run(['clang++', '-std=c++14', '-O1', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-Wno-deprecated-declarations',
                    '-Wno-unknown-attributes', '-I', tmp, '-I', str(net), str(here / 'test-sae.cpp'),
                    '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
    # Cross-check 512-bit reduction including boundary and carry cases.
    rng = random.Random(19)
    prime = 2**256 - 2**224 + 2**192 + 2**96 - 1
    cases = [0, 1, prime - 1, prime, prime + 1, prime**2 - 1, prime**2, 2**512 - 1]
    cases += [1 << i for i in range(512)]
    cases += [rng.getrandbits(512) for _ in range(10000)]
    result = subprocess.check_output([str(path / 'test'), 'reduce'],
                                     input=b''.join(x.to_bytes(64, 'big') for x in cases))
    assert result == b''.join((x % prime).to_bytes(32, 'big') for x in cases)

    # Live local hostap peer when supplied, otherwise replay the fixed synthetic
    # exchanges. No hidden or system credentials are used by either endpoint.
    import json
    from io import BytesIO

    def recv(stream):
        line = stream.readline()
        assert line and line.strip().isdigit(), line
        data = stream.read(int(line))
        assert len(data) == int(line)
        return data

    def send(stream, data):
        stream.write(str(len(data)).encode() + b'\n' + data)
        stream.flush()

    peer = os.getenv("SAE_HOSTAP_PEER")
    fixtures = here / "hostap-2.11.json"
    records = {} if peer else json.loads(fixtures.read_text())
    # Public interoperability vectors from hostap tests/hwsim/test_sae_pk.py.
    # The AP key is used by hostap only, never by the driver or saved fixtures.
    import re
    source_path = os.getenv("HWSIM_SAE_PK")
    examples = {}
    if source_path:
        src = Path(source_path).read_text()
        examples = dict(re.findall(r'^SAE_PK_(\w+) = "([^"]+)"', src, re.M))
        examples["SEC5_M"] = re.search(r'def test_sae_pk_sec_5\(.*?\n    m = "(\w+)"', src, re.S)[1]
    modes = [(0, "", ""), (1, "", ""), (1, "station-id", "")]
    pk_cases = {"19": ("r6cr-6ksa-56og", "SEC3"),
                "20": ("4zsy-uspe-xbfr-3ifo", "20"),
                "21": ("vluk-umpa-3mbw-zrhe-s2n2", "21"),
                "19-sec5": ("hbbi-f4xq-b457-jjew-muei", "SEC5")}
    if not peer or examples:
        modes.extend((1, "", case) for case in pk_cases)
    for group in (19, 20, 21):
        for h2e, identifier, pk in modes:
            args = [str(group), str(h2e), identifier]
            key = "/".join(args) + ("pk" + pk if pk else "")
            env = dict(os.environ)
            if pk:
                password, modifier = pk_cases[pk]
                args.append(password)
                if peer:
                    env["HWSIM_PK_EXAMPLE"] = (examples[modifier + "_M"] + ":" +
                                                examples[pk[:2] + "_PK"])
            with subprocess.Popen([str(path / "test"), *args],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE) as sta:
                commit = recv(sta.stdout)
                if peer:
                    with subprocess.Popen([peer, *args], env=env, stdin=subprocess.PIPE,
                                          stdout=subprocess.PIPE) as ap:
                        send(ap.stdin, commit)
                        response, proof, pmk, pmkid = [recv(ap.stdout) for _ in range(4)]
                        send(sta.stdin, response)
                        confirm = recv(sta.stdout)
                        send(ap.stdin, confirm)
                        assert not ap.wait(timeout=10), key
                    records[key] = [p.hex() for p in (commit, response, confirm, proof, pmk, pmkid)]
                else:
                    orig, response, want, proof, pmk, pmkid = map(bytes.fromhex, records[key])
                    assert commit == orig, key
                    send(sta.stdin, response)
                    confirm = recv(sta.stdout)
                    assert confirm == want, key
                send(sta.stdin, proof)
                assert recv(sta.stdout) == pmk and recv(sta.stdout) == pmkid, key
                assert not sta.wait(timeout=10), key
            print("PASS", group, "H2E" if h2e else "H&P", identifier, "PK " + pk if pk else "")
    if peer and os.getenv("SAE_WRITE_FIXTURES"):
        assert examples, "Need HWSIM_SAE_PK to regenerate all fixtures"
        fixtures.write_text(json.dumps(records, indent=2) + "\n")
