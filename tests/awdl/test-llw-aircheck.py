"""Offline header-only fixtures. No radio, packet capture or audio required."""
from pathlib import Path
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
local = bytes.fromhex("020000000001")
peer = bytes.fromhex("020000000002")
bss = bytes.fromhex("002500ff9473")
snap = bytes.fromhex("aaaa0300000086dd")
apple = bytes.fromhex("aaaa030017f2080003040000000086dd")
ip = bytearray(48)
ip[0], ip[6], ip[8], ip[24] = 0x60, 17, 0xfd, 0xfd
ip[5] = ip[45] = 66
tx = b"\x88\0\0\0" + peer + local + bss + bytes(2) + b"\7\0"
rx = b"\x88\x80\0\0" + local + peer + bytes(8) + b"\6\0" + bytes(4)
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / "aircheck"
    cap = Path(work) / "sample.pcap"
    subprocess.run(["clang++", "-std=c++17", "-I", root/"include",
                    root/"tools/awdl-aircheck.cpp", "-o", exe], check=True)

    def check(link, packets, result=0, flags=("--llw",)):
        with open(cap, "wb") as out:
            out.write(struct.pack("<IHHIIII", 0xa1b2c3d4, 2, 4, 0, 0, 65535, link))
            for packet in packets:
                out.write(struct.pack("<IIII", 1, 0, len(packet), len(packet)+58))
                out.write(packet)
        run = subprocess.run([exe, cap, "02:00:00:00:00:01", "02:00:00:00:00:02",
                              "149", *flags], capture_output=True, text=True)
        assert run.returncode == result, (run.stdout, run.stderr)
        return run.stdout

    packet = tx + snap + ip
    output = check(105, [packet[:i] for i in range(len(packet)+1)] +
                   [rx + apple + ip, tx.replace(peer, bytes(6)) + snap + ip,
                    tx[:1]+b"\x40"+packet[2:], tx+ip])
    assert "TX awdlBss tid=7 snap fdUDP58 count=1" in output
    assert "RX otherBss tid=6 ht apple fdUDP58 count=1" in output
    assert "fdUDP candidates=2" in output and "protected count=1" in output
    tap = struct.pack("<BBHIB", 0, 0, 9, 2, 0x20)
    assert "snap fdUDP58" in check(127, [tap+tx+bytes(2)+snap+ip])
    check(127, [tap[:-1]+b"\x60"+tx+bytes(2)+snap+ip], 2)
    check(1, [packet], 1)
    assert "Peer schedule" in check(105, [packet], 2, ())
