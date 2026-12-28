"""Optional independent fixture generator. Run with Python cryptography installed."""
import hashlib
from cryptography.hazmat.primitives.ciphers import algorithms
from cryptography.hazmat.primitives.ciphers.aead import AESCCM, AESGCM
from cryptography.hazmat.primitives.cmac import CMAC


def packet(suite, mode, size):
    key = bytes(range(16 if suite % 2 == 0 else 32))
    pn = bytes.fromhex("123456789abd")
    hdr = [24, 26, 32][mode]
    buf = bytearray((i * 7 + 1) % 256 for i in range(hdr + size))
    buf[0] = 0x88 if mode else 0xd0
    buf[1] = [0x38, 0x39, 0x3b][mode]
    buf[4] = 2 if suite < 4 else 0xff
    if mode:
        buf[hdr - 2] = 0x65
    nonce = bytes(buf[10:16]) + pn
    if suite >= 4:
        length = 8 if suite == 4 else 16
        buf.extend(bytes([76, 8 + length, 5, 0]) + pn[::-1])
        auth = bytes([0xd0, 0]) + bytes(buf[4:22]) + bytes(buf[24:]) + bytes(length)
        if suite < 6:
            cmac = CMAC(algorithms.AES(key))
            cmac.update(auth)
            mic = cmac.finalize()[:length]
        else:
            mic = AESGCM(key).encrypt(nonce, b"", auth)
        return bytes(buf) + mic
    buf[1] |= 0x40
    aad = bytes([buf[0], buf[1] & 0xc7]) + bytes(buf[4:22]) + bytes([buf[22] & 15, 0])
    if mode == 2:
        aad += bytes(buf[24:30])
    if mode:
        aad += bytes([5, 0])
    if suite < 2:
        nonce = bytes([5 if mode else 16]) + nonce
        aead = AESCCM(key, tag_length=8 if suite == 0 else 16)
    else:
        aead = AESGCM(key)
    iv = bytes.fromhex("bd9a002078563412")
    return bytes(buf[:hdr]) + iv + aead.encrypt(nonce, bytes(buf[hdr:]), aad)


for suite in range(8):
    packets = [packet(suite, mode, size)
               for mode in range(3 if suite < 4 else 1)
               for size in (0, 1, 15, 16, 17, 47, 127, 128, 129, 1500)]
    print(hashlib.sha256(b"".join(packets)).hexdigest())
