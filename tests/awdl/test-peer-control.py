"""Exercise the gated production callbacks and the peer lifecycle model."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "AirportMtkWlan/MtkAwdlInterface.cpp").read_text()
methods = []
for signature in ("void MtkAWDLInterface::servicePeerControl(",
                  "void MtkAWDLInterface::resetPeerControl(",
                  "IOReturn MtkAWDLInterface::setLLW_PARAMS(",
                  "IOReturn MtkAWDLInterface::setPEER_CACHE_CONTROL(",
                  "IOReturn MtkAWDLInterface::setAWDL_OOB_REQUEST("):
    start = src.index(signature)
    methods.append(src[start:src.index("\n}\n", start) + 3])

with tempfile.TemporaryDirectory(dir=root / "build") as tmp:
    out = Path(tmp)
    (out / "control.inc").write_text("\n".join(methods))
    exe = out / "peer-control"
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(out), "-I", str(root / "include"),
                    str(Path(__file__).with_name("peer-control.cpp")), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
