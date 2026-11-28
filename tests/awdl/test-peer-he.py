"""Exercise the Tahoe HE control, over-the-air capability parser and legacy station bytes."""
from pathlib import Path
import hashlib
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
ui = (root / "AirportMtkWlan/AirportItlwmV2.cpp").read_text()
parser = ui[ui.index("static bool readAwdlTuneBool("):ui.index("#endif", ui.index("static bool parseAwdlTuneDict("))]
with tempfile.TemporaryDirectory(dir=root / "build", prefix="peer-he-") as temp:
    out = Path(temp)
    (out / "tune.inc").write_text(parser)
    exe = out / "he"
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                    "-fsanitize=address,undefined", "-I", str(out), "-I", str(root / "include"),
                    "-I", str(root / "SimpleMtkWlan/hal_mwx"), str(Path(__file__).with_name("peer-he.cpp")),
                    "-o", str(exe)], check=True)
    wire = subprocess.check_output([str(exe)])
    # Approved 1ba5905 station request stream across both bands, NSS, widths and WTBL profiles.
    assert hashlib.sha256(wire).hexdigest() == "e48f450491ac5c03e3ee3f6b6ceb5239c4a3d240755f7537d455a8d8b1c4bbb0"
