#!/usr/bin/env python3
"""Verify Issue #45 fix: Sequoia WCL (Full Suite) rejects AWDL virtual interfaces safely."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ITLWM_CPP = (ROOT / "AirportMtkWlan/AirportItlwmV2.cpp").read_text()
SKYWALK_CPP = (ROOT / "AirportMtkWlan/AirportItlwmSkywalkInterface.cpp").read_text()

# 1. getCARD_CAPABILITIES must not fall into legacy !MTK_WIFI_ONLY AWDL advertisement on AIRPORT_WCL
assert "#elif !defined(MTK_WIFI_ONLY) && !defined(AIRPORT_WCL)" in ITLWM_CPP, (
    "getCARD_CAPABILITIES still advertises AWDL on non-Tahoe AIRPORT_WCL builds"
)

# 2. createVirtualInterface must reject AWDL/NAN roles on non-Tahoe AIRPORT_WCL instead of calling
#    `new IO80211VirtualInterface(&IO80211VirtualInterface::gMetaClass)` (which leaves mExpansionData NULL).
assert "#if defined(MTK_WIFI_ONLY) || (defined(AIRPORT_WCL) && __IO80211_TARGET != __MAC_26_0)" in ITLWM_CPP, (
    "createVirtualInterface does not gate out non-Tahoe AIRPORT_WCL AWDL virtual interfaces"
)

# 3. Skywalk interface must return unsupported / stubbed RSDB on non-Tahoe AIRPORT_WCL.
assert SKYWALK_CPP.count("#if defined(MTK_WIFI_ONLY) || (defined(AIRPORT_WCL) && __IO80211_TARGET != __MAC_26_0)") >= 2, (
    "AirportItlwmSkywalkInterface must reject setVIRTUAL_IF_CREATE and stub getAWDL_RSDB_CAPS on Sequoia WCL"
)

print("PASS: Sequoia WCL Full-Suite AWDL rejection guards verified")
