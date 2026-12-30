from pathlib import Path
import subprocess
root=Path(__file__).resolve().parents[2]
out=Path(__file__).resolve().parent
s=(root/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text()
a=s.index('static inline void delay(int usec) {');delay=s[a:s.index('\n}',a)+2]
u=(root/'SimpleMtkWlan/MtkWlanUserClient.cpp').read_text();a=u.index('IOReturn MtkWlanUserClient::externalMethod(');fn=u[a:u.index('\nIOReturn MtkWlanUserClient::',a+10)]
pre=r'''
#include <cstdint>
#include <sys/types.h>
#include <cassert>
#include <cstdio>
long micros;void IODelay(int n){micros+=n;}void IOSleep(int n){micros+=n*1000;}
#define ETHER_ADDR_LEN 6
#include "ClientKit/Common.h"
static_assert(IOCTL_80211_DISASSOCIATE == 7 && IOCTL_80211_JOIN == 8 &&
              IOCTL_80211_NW_BSSID == 12 && sizeof(ioctl_disassociate) == 36,
              "legacy ClientKit ABI changed");
static_assert(IOCTL_80211_DISASSOCIATE_NWID == 13 && sizeof(ioctl_nw_id) == 40,
              "counted SSID request changed");
#define super Base
using IOReturn=int;const int kIOReturnError=4,kIOReturnBadArgument=5;
struct OSObject{};struct IOExternalMethodDispatch{};
struct IOExternalMethodArguments{const void*structureInput;void*structureOutput;size_t structureInputSize;};
struct Base:OSObject{int externalMethod(uint32_t,IOExternalMethodArguments*,IOExternalMethodDispatch*,OSObject*,void*){return 9;}};
struct MtkWlanUserClient:Base{static int(*sMethods[IOCTL_ID_MAX])(OSObject*,void*,bool);int externalMethod(uint32_t,IOExternalMethodArguments*,IOExternalMethodDispatch*,OSObject*,void*);};
int(*MtkWlanUserClient::sMethods[IOCTL_ID_MAX])(OSObject*,void*,bool)={};
int calls;int valid(OSObject*,void*,bool){calls++;return 0;}
'''
post=r'''
int main(){
 micros=0;for(int i=0;i<5000;i++)delay(10);assert(micros==50000);
 micros=0;delay(0);delay(-1);assert(micros==0);delay(1);delay(999);assert(micros==1000);delay(1000);delay(1001);assert(micros==4000);
 MtkWlanUserClient u;char data[512]={};IOExternalMethodArguments args{data,data,sizeof(data)};for(auto&f:u.sMethods)f=valid;
 for(uint32_t set=0;set<=1;set++){
  for(uint32_t i=0;i<IOCTL_ID_MAX;i++) {
   bool writeOnly=i==IOCTL_80211_ASSOCIATE || i==IOCTL_80211_JOIN ||
                  i==IOCTL_80211_DISASSOCIATE || i==IOCTL_80211_DISASSOCIATE_NWID;
   assert(u.externalMethod(i|(set?IOCTL_MASK:0),&args,nullptr,nullptr,nullptr)==
          (!set && writeOnly?kIOReturnBadArgument:0));
  }
  assert(u.externalMethod(IOCTL_ID_MAX|(set?IOCTL_MASK:0),&args,nullptr,nullptr,nullptr)==9);
  assert(u.externalMethod((IOCTL_ID_MAX+1)|(set?IOCTL_MASK:0),&args,nullptr,nullptr,nullptr)==9);
 }
 assert(u.externalMethod(UINT32_MAX,&args,nullptr,nullptr,nullptr)==9);assert(calls==2*IOCTL_ID_MAX-4);
 auto bounds=[&](uint32_t i,size_t n){
  args.structureInputSize=n-1;
  assert(u.externalMethod(i|IOCTL_MASK,&args,nullptr,nullptr,nullptr)==kIOReturnBadArgument);
  args.structureInputSize=n;
  assert(u.externalMethod(i|IOCTL_MASK,&args,nullptr,nullptr,nullptr)==0);
 };
 bounds(IOCTL_80211_ASSOCIATE,sizeof(ioctl_associate));
 bounds(IOCTL_80211_JOIN,sizeof(ioctl_join));
 bounds(IOCTL_80211_DISASSOCIATE,sizeof(ioctl_disassociate));
 bounds(IOCTL_80211_DISASSOCIATE_NWID,sizeof(ioctl_nw_id));
 assert(calls==2*IOCTL_ID_MAX);
 puts("PASS real delay timing and real dispatch bounds, including masked selectors at/end/beyond table.");}
'''
p=out/'test-basics.cpp';p.write_text(pre+delay+'\n'+fn+'\n'+post)
subprocess.run(['clang++','-std=c++14','-fsanitize=address,undefined','-I',str(root/'include'),str(p),'-o',str(p.with_suffix(''))],check=True)
subprocess.run([str(p.with_suffix(''))],check=True)
