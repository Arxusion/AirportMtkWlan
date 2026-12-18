#!/usr/bin/env bash
#
# bt-warm-diag.sh — one-shot dump of the MT7921 Bluetooth bring-up state.
#
# Run after a warm reboot to capture everything needed to diagnose why the
# BT USB function did not come up. Reads the persistent IORegistry logs
# (MtkBtFwLog / MtkBtPatcherLog / MtkDebugLog) plus live USB/port state.

set -u

hr() { printf '\n===== %s =====\n' "$1"; }

hr "boot / uptime"
uptime
sysctl -n kern.boottime

hr "loaded MTK kexts (version + UUID)"
kmutil showloaded 2>/dev/null | grep -iE 'AirportMtk|MtkWlan|BtFw|BtPatcher'

hr "AirportItlwm BT properties"
ioreg -w0 -r -c AirportItlwm -l 2>/dev/null \
    | grep -oE '"MtkBt(SubsysReset|SubsysResetLate|PortResetStatus|PortResetAttempts|PortResetPortSCBefore|PortResetPortSCAfter|PortResetPowered|PortResetForce|FwStatus|FwResetAttempts|CoexProfileActive|RegDevIdEarly|RegMiscEarly|RegRguWfEarly|RegConnV3Early|RegDevIdLate|RegMiscLate|RegRguWfLate|RegConnV3Late)"[^;]*'

hr "BT firmware kext log (MtkBtFwLog)"
ioreg -w0 -r -c IOUSBHostDevice -l 2>/dev/null \
    | python3 -c 'import sys,re
d=sys.stdin.read()
m=re.search(r"\"MtkBtFwLog\" = \"(.*?)\"(?=\s*[,}])", d, re.S)
print(m.group(1).replace("\\n","\n").replace("\\t","\t").replace("\\\"","\"") if m else "(MtkBtFwLog not present — device never probed AirportMtkBtFw)")'

hr "BT patcher log (MtkBtPatcherLog)"
ioreg -w0 -r -l 2>/dev/null \
    | python3 -c 'import sys,re
d=sys.stdin.read()
m=re.search(r"\"MtkBtPatcherLog\" = \"(.*?)\"(?=\s*[,}])", d, re.S)
print(m.group(1).replace("\\n","\n").replace("\\t","\t").replace("\\\"","\"") if m else "(MtkBtPatcherLog not present)")'

hr "WiFi driver BT reset log (MtkDebugLog BT lines)"
ioreg -w0 -r -c AirportItlwm -l 2>/dev/null \
    | python3 -c 'import sys,re
d=sys.stdin.read()
m=re.search(r"\"MtkDebugLog\" = \"(.*?)\"(?=\s*[,}])", d, re.S)
if not m:
    print("(MtkDebugLog not present)"); raise SystemExit
for line in m.group(1).replace("\\n","\n").split("\n"):
    low=line.lower()
    if any(k in low for k in ["bt","reset","subsys","pinmux","btsys","mtkbt"]):
        print(line)'

hr "MTK BT USB device present? (VID 0x0e8d / 0x13d3 / 0x0489)"
ioreg -w0 -r -c IOUSBHostDevice -l 2>/dev/null \
    | grep -iE '"idVendor" = (3725|5083|1161)|"USB Product Name"|"idProduct" = (31073|13672|57652)' | head -20 \
    || echo "(no MTK BT USB device)"

hr "XHCI port 10 (HS10) PORTSC / connect count"
ioreg -w0 -r -c AppleUSBHostPort -l 2>/dev/null \
    | python3 -c 'import sys,re
t=sys.stdin.read()
found=False
for m in re.finditer(r"\"port\" = <([0-9a-f]+)>",t):
    p=int(m.group(1)[:2],16)
    if p!=10: continue
    found=True
    seg=t[m.end():m.end()+1400]
    st=re.search(r"\"port-status\" = (\d+)",seg)
    c=re.search(r"\"kPortStatConnectCount\"=(\d+)",seg)
    on=re.search(r"\"kPowerStateOn\"=\"(\d+)ms",seg)
    sus=re.search(r"\"kPowerStateSuspended\"=\"(\d+)ms",seg)
    print("port-status=%s connect=%s On=%sms Sus=%sms"%(st.group(1) if st else "?", c.group(1) if c else "?", on.group(1) if on else "?", sus.group(1) if sus else "?"))
if not found:
    print("(port 10 not found)")'

hr "IOBluetooth controllers"
ioreg -w0 -r -c IOBluetoothHostController 2>/dev/null | grep -iE 'Address|Vendor|Product|Transport|Power|Class' | head -15 \
    || echo "(no IOBluetoothHostController)"

hr "NVRAM bluetooth keys"
for k in bluetoothInternalControllerInfo bluetoothActiveControllerInfo bluetoothExternalDongleFailed; do
    printf '%-32s ' "$k"; nvram "$k" 2>/dev/null || echo "(unset)"
done

echo
echo "===== done ====="
