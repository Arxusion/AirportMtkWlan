"""Exercise the production visit transaction and channel commands against a simulated MT7922."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hal = root / "SimpleMtkWlan/hal_mwx"
driver = (hal / "MtkMwx.cpp").read_text()
worker = (hal / "MtkMwxOffchannel.inc").read_text()

def section(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]

with tempfile.TemporaryDirectory(dir=root / "build") as tmp:
    out = Path(tmp)
    (out / "accounting.inc").write_text(
        section(driver, "enum class MwxAwdlTx :", "struct mwx_txwi {") +
        "struct Txwi { MwxAwdlTx mt_awdl; uint8_t mt_awdl_away; uint32_t mt_awdl_visit; bool mt_llw7; };\n"
        "void assign(mwx_softc *sc, Txwi *mt, MwxAwdlTx awdlAnnouncement) {\n" +
        section(driver, "\tmt->mt_awdl_away = awdlAnnouncement", "\tif (awdlAnnouncement == MwxAwdlTx::VerifiedService") +
        "}\nvoid release(mwx_softc *sc, Txwi *mt) {\n" +
        section(driver, "\tif (mt->mt_awdl == MwxAwdlTx::Data || mt->mt_awdl == MwxAwdlTx::GroupData) {", "\tif (mt->mt_awdl_aggregate)") + "}\n")
    (out / "radio.inc").write_text(
        section(driver, "static bool\nmwx_offchan_split(", "#endif") +
        section(driver, "int\nmt7921_mcu_set_chan_info(", "/* hardcoded version") +
        section(worker, "static void\nmwx_offchan_release_filter(", "static void\nmwx_offchan_publish(") +
        section(worker, "static bool\nmwx_offchan_ready(", "static void\nmwx_offchan_finish_bgscan("))
    exe = out / "visit"
    subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(out), "-I", str(hal), "-I", str(root / "include"),
                    str(Path(__file__).with_name("offchannel.cpp")), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
