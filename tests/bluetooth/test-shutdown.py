#!/usr/bin/env python3
"""Exercise the production shutdown callback without rebooting a host."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[2] / 'bluetooth/AirportMtkBtFw/AirportMtkBtFw.cpp').read_text()
callback = src[src.index('void AirportMtkBtFw::systemWillShutdown'):src.index('IOService *AirportMtkBtFw::probe')]
mock = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
using IOOptionBits = unsigned; using IOReturn = int;
enum { kIOMessageSystemWillPowerOff=1, kIOMessageSystemWillRestart, kIOReturnSuccess=0,
       HCI_EV_WMT=0xe4, BTMTK_WMT_FUNC_CTRL=6 };
#define XYLog(...) ((void)0)
#define OSDynamicCast(type,p) (p)
#define makeDeviceRequestbmRequestType(...) 0x20
namespace StandardUSB { struct DeviceRequest {int bmRequestType,bRequest,wValue,wIndex,wLength;}; }
struct IOUSBHostDevice {
 bool held=false,available=true; int opens=0,closes=0,sends=0,reads=0;
 bool isOpen(void*) {return held;} bool open(void*) {++opens;return held=available;}
 void close(void*) {assert(held);held=false;++closes;}
 int deviceRequest(void*,StandardUSB::DeviceRequest r,uint8_t *p,uint32_t &n,int){
  const uint8_t cmd[]={0x6f,0xfc,6,1,6,2,0,0,0}; assert(held && r.wLength==9 && !memcmp(p,cmd,9));
  ++sends;n=9;return 0;
 }
};
struct USBDeviceController {static int readDeviceWMTEvent(IOUSBHostDevice*d,void*,uint8_t*p,unsigned,uint32_t*n,unsigned){
 assert(d->held && d->sends==1);++d->reads;uint8_t evt[]={0xe4,5,2,6,1,0,0};memcpy(p,evt,7);*n=7;return 0;}};
struct super { int calls=0;void systemWillShutdown(unsigned){++calls;} };
struct AirportMtkBtFw:super {IOUSBHostDevice d;auto getProvider()->IOUSBHostDevice*{return &d;} void systemWillShutdown(unsigned);};
'''
main = r'''
int main(){ for(int h=0;h<2;++h)for(int a=0;a<2;++a)for(int s=0;s<3;++s){
 AirportMtkBtFw bt; auto &d=bt.d;d.held=h;d.available=a;bt.systemWillShutdown(s);
 assert(bt.calls==1 && d.opens==(!h && s) && d.sends==((h||a)&&s));
 assert(d.reads==d.sends && d.closes==(!h && a && s) && d.held==h);
}}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'shutdown'
    subprocess.run(['c++','-std=c++14','-x','c++','-','-o',str(exe)], input=mock+callback+main,text=True,check=True)
    subprocess.run([str(exe)],check=True)
print('PASS: 12 shutdown ownership/message combinations')
