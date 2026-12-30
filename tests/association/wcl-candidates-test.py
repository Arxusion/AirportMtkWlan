"""Use the driver's decoder, matching, selection, retry and completion paths."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
net = root / "mtk80211/openbsd/net80211"
node = (net / "ieee80211_node.c").read_text()
proto = (net / "ieee80211_proto.c").read_text()
var = (net / "ieee80211_var.h").read_text()
rx = (net / "ieee80211_input.c").read_text()
wcl = (root / "AirportMtkWlan/WCL/WCL.cpp").read_text()
hal = (root / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]


def block(source, marker):
    start = source.index(marker)
    indent = source[source.rindex("\n", 0, start) + 1:start]
    return source[start:source.index("\n" + indent + "}", start) + len(indent) + 2]


methods = [
    function(node, "int\nieee80211_match_bss("),
    function(node, "struct ieee80211_node *\nieee80211_node_choose_bss("),
    function(node, "void\nieee80211_node_join_bss("),
    function(proto, "bool\nieee80211_wcl_candidate_failed("),
    function((net / "ieee80211.c").read_text(), "void\nieee80211_watchdog("),
]
retry = hal.index("struct mwx_mgmt_retry {")
wait = next(line for line in (net / "ieee80211_node.h").read_text().splitlines()
            if line.split()[:2] == ["#define", "IEEE80211_TRANS_WAIT"])
event = wcl[wcl.index("case IEEE80211_EVT_STA_ASSOC_DONE:"):wcl.index("case IEEE80211_EVT_STA_DEAUTH:")]
result = var.index("struct ieee80211_wcl_assoc_result {")
transition = proto.index("ic->ic_state = nstate;", proto.index("int\nieee80211_newstate("))
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    (out / "result.inc").write_text(var[result:var.index("\n};", result) + 3])
    (out / "transition.inc").write_text(proto[transition:proto.index("#endif", transition) + 6])
    (out / "run.inc").write_text(block(proto, "if (ic->ic_event_handler && ostate == IEEE80211_S_ASSOC) {"))
    (out / "reject.inc").write_text(block(rx, "if (status != IEEE80211_STATUS_SUCCESS && !ieee80211_wcl_candidate_failed("))
    (out / "selection.inc").write_text("\n".join(methods))
    (out / "completion.inc").write_text(event)
    (out / "retry.inc").write_text(wait + "\n" + hal[retry:hal.index("\n};", retry) + 3])
    (out / "poll.inc").write_text(block(hal, "switch (retry.next(ic, sc->sc_assoc_gen)) {"))
    exe = out / "candidates"
    for target in ("__MAC_15_2", "__MAC_26_0"):
        subprocess.run(["clang++", "-std=c++14", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", str(root), "-I", str(out),
                        "-D__MAC_15_2=150200", "-D__MAC_26_0=260000", "-D__IO80211_TARGET=" + target,
                        str(Path(__file__).with_name("wcl-candidates.cc")), "-o", str(exe)], check=True)
        subprocess.run([exe], check=True)
