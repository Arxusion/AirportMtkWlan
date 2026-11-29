"""验证 Tahoe 窗口事件的布局、时钟和终止配对。"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
ui = (root / "AirportMtkWlan/MtkAwdlInterface.cpp").read_text()
begin = ui.index("void MtkAWDLInterface::postAwEnd(")
end = ui.index("void MtkAWDLInterface::announcementTimerFired(", begin)
(root / "build").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root / "build", prefix="aw-start-") as tmp:
    out = Path(tmp)
    (out / "callbacks.inc").write_text(ui[begin:end])
    exe = out / "window-events"
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(out), "-I", str(root / "include"), str(Path(__file__).with_name("window-events.cpp")),
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
