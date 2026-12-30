"""Generate deterministic FT-SAE exchanges with independent Python crypto.
Run this file with python3 and cryptography installed to refresh the fixtures.
"""
import hashlib
import hmac
import json
from pathlib import Path
from cryptography.hazmat.primitives.ciphers import algorithms
from cryptography.hazmat.primitives.cmac import CMAC
from cryptography.hazmat.primitives.keywrap import aes_key_wrap


def ie(tag, data):
    return bytes([tag, len(data)]) + data


def selector(n):
    return bytes([0, 15, 172, n])


def rsn(pair, group, bip, akms, name=b""):
    # These vectors represent a transition profile, MFPC=1 and MFPR=0.
    body = (b"\1\0" + selector(group) + b"\1\0" + selector(pair)
            + bytes([len(akms), 0]) + b"".join(map(selector, akms)) + b"\x80\0")
    return ie(48, body + bytes([bool(name), 0]) + name + selector(bip))


def kdf(key, label, context, n):
    def block(i):
        return hmac.digest(key, bytes([i, 0]) + label + context +
                           (n*8).to_bytes(2, "little"), "sha256")
    return (block(1) + block(2))[:n]


def mic(key, body):
    mac = CMAC(algorithms.AES(key))
    mac.update(body)
    return mac.finalize()


def make(pair, group, bip):
    ssid, r0kh = b"FT-Test", b"ft.example"
    sta, ap1, ap2 = bytes.fromhex("020304050607"), b"\x02AP-01", b"\x02AP-02"
    snonce, anonce = bytes(range(32)), bytes(range(32, 64))
    md = ie(54, b"\x23\x45\1")
    xe = ie(244, b"\x20")
    root = kdf(bytes(range(32)), b"FT-R0", bytes([len(ssid)]) + ssid + md[2:4] +
               bytes([len(r0kh)]) + r0kh + sta, 48)
    name = hashlib.sha256(b"FT-R0N" + root[32:]).digest()[:16]

    def r1(ap):
        return (kdf(root[:32], b"FT-R1", ap + sta, 32),
                hashlib.sha256(b"FT-R1N" + name + ap + sta).digest()[:16])

    def ap_rsn(key=b""):
        return rsn(pair, group, bip, [2, 8, 9], key)

    def sta_rsn(key):
        return rsn(pair, group, bip, [9], key)

    def fte(ap, control=bytes(2), nonce=bytes(32), sn=bytes(32), extra=b""):
        return ie(55, control + bytes(16) + nonce + sn +
                  (ie(1, ap) if ap else b"") + ie(3, r0kh) + extra)

    init, first = r1(ap1)
    target, second = r1(ap2)
    ptk = kdf(target, b"FT-PTK", snonce + anonce + ap2 + sta,
              64 if pair in (9, 10) else 48)
    request = bytes([2, 0, 1, 0, 0, 0]) + sta_rsn(name) + md + fte(None, sn=snonce)
    response = ap_rsn(name) + md + fte(ap2, nonce=anonce, sn=snonce)

    def protected(seq, rsne, extra=b""):
        f = fte(ap2, b"\1\4", anonce, snonce, extra)
        tag = mic(ptk[:16], sta + ap2 + bytes([seq]) + rsne + md + f + xe)
        return rsne + md + f[:4] + tag + f[20:] + xe

    gtk = bytes([0x44]) * (32 if group in (9, 10) else 16)
    igtk = bytes([0x55]) * (32 if bip in (12, 13) else 16)
    sub = ie(2, bytes([2, 0, len(gtk), 87]) + bytes(7) + aes_key_wrap(ptk[16:32], gtk))
    sub += ie(4, bytes([5, 0, 93]) + bytes(5) + bytes([len(igtk)]) + aes_key_wrap(ptk[16:32], igtk))
    bad_wrap = sub[:-1] + bytes([sub[-1] ^ 1])
    return [v.hex() for v in (ap_rsn(), md + fte(ap1), root[:32], name, init, first,
            ap_rsn(first), sta_rsn(first) + xe + md + fte(ap1), request, response,
            target, second, ptk, protected(5, sta_rsn(second)), protected(6, ap_rsn(second), sub),
            protected(6, ap_rsn(second), bad_wrap), gtk, igtk)]


samples = [make(*case) for case in [(4, 4, 6), (8, 9, 11), (9, 8, 12), (10, 10, 13)]]
Path(__file__).with_name("ft-fixtures.json").write_text(json.dumps(samples, indent=2) + "\n")


def four_way(row, ft):
    ap, initial, _, _, r1key, r1name, ft_m3, ft_m2 = map(bytes.fromhex, row[:8])
    sta, bssid = bytes.fromhex("020304050607"), b"\x02AP-01"
    snonce, anonce = bytes(range(32)), bytes(range(32, 64))
    pair, group, bip = ap[13], ap[7], ap[-1]
    tklen = 32 if pair in (9, 10) else 16
    xe = ie(244, b"\x20")
    if ft:
        name = r1name
        ptk = kdf(r1key, b"FT-PTK", snonce + anonce + bssid + sta, 32 + tklen)
        m2, m3 = ft_m2, ft_m3 + initial + xe
    else:
        name = b"\xab" * 16
        ptk = kdf(bytes(range(32)), b"Pairwise key expansion",
                  sta + bssid + snonce + anonce, 32 + tklen)
        m2, m3 = rsn(pair, group, bip, [8], name) + xe, ap + xe

    def frame(info, replay, nonce=bytes(32), payload=b"", rsc=0):
        to_sta = info & 0x80
        if info & 0x1000:
            if len(payload) % 8:
                payload += b"\xdd" + bytes((-len(payload) - 1) % 8)
            payload = aes_key_wrap(ptk[16:32], payload)
        body = (b"\x02" + info.to_bytes(2, "big") + bytes([0, tklen if to_sta and info & 8 else 0])
                + replay.to_bytes(8, "big") + nonce + bytes(16) + rsc.to_bytes(8, "little")
                + bytes(8+16) + len(payload).to_bytes(2, "big") + payload)
        eapol = bytes([2 if to_sta else 1, 3]) + len(body).to_bytes(2, "big") + body
        if info & 0x100:
            eapol = eapol[:81] + mic(ptk[:16], eapol) + eapol[97:]
        return (sta+bssid if to_sta else bssid+sta) + b"\x88\x8e" + eapol

    def keys(kid, ikid):
        gtk = ie(221, selector(1) + bytes([kid, 0]) +
                 bytes([kid+0x40]) * (32 if group in (9, 10) else 16))
        igtk = ie(221, selector(9) + bytes([ikid, 0, 0x34, 0x12]) + bytes(4)
                  + bytes([ikid+0x50]) * (32 if bip in (12, 13) else 16))
        return gtk, igtk

    gtk, igtk = keys(1, 4)
    td = ie(221, bytes.fromhex("506f9a20ff"))
    new = b"".join(keys(2, 5))
    count = 0x1020304050607080
    return [v.hex() for v in (
        ptk, frame(0x88, count, anonce, ie(221, selector(4) + name)),
        frame(0x108, count, snonce, m2),
        frame(0x13c8, count+1, anonce, m3 + gtk + igtk + td, 0x456),
        frame(0x308, count+1),
        frame(0x13c8, count+2, anonce, m3 + gtk + igtk, 0x456),
        frame(0x308, count+2), frame(0x1380, count+3, payload=new, rsc=0x789),
        frame(0x300, count+3),
        frame(0x13c8, count+1, anonce, m3 + gtk + td),   # missing IGTK
        frame(0x13c8, count+1, anonce, m3 + gtk + gtk + igtk),
        frame(0x13c8, count+1, anonce, m3[:-3] + gtk + igtk + td),  # omitted AP RSNXE
        frame(0x1380, count+4, payload=new + b"\xdd\x00\x01"),  # invalid padding
        frame(0x13c8, count+1, anonce, m3 + gtk + igtk + td + td),
        frame(0x13c8, count+1, anonce, m3 + gtk + igtk + ie(221, bytes.fromhex("506f9a20"))),
    )]


eapol = [four_way(row, ft) for row in samples for ft in (False, True)]
Path(__file__).with_name("eapol-fixtures.json").write_text(json.dumps(eapol, indent=2) + "\n")
