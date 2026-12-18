// Host-only descriptor and error propagation test; no IOKit calls.
#include <cassert>
#include <cstring>
#include <cstdint>
using IOReturn = int32_t;
constexpr IOReturn kIOReturnBadArgument = (int32_t)0xe00002c2;
#include "../../AirportMtkWlan/MtkSequoiaAwdlRegistration.hpp"
struct Mock {
    struct RegistrationInfo { uint8_t bytes[0x130]; };
    int objects[6] = {}; uint8_t mac[6] = {2,1,2,3,4,5};
    bool init = false; int calls = 0; IOReturn result = (int32_t)0xe00002bd;
    bool initRegistrationInfo(RegistrationInfo *p, unsigned version, size_t size) {
        assert(version == 1 && size == 0x130); memset(p->bytes, 0xa5, size); return init;
    }
    IOReturn registerEthernetInterface(RegistrationInfo *p, int **q, unsigned n, int *tx, int *rx, unsigned options) {
        ++calls; assert(n == 4 && !options && tx == objects+4 && rx == objects+5);
        for (unsigned i=0;i<n;++i) assert(q[i] == objects+i);
        auto word = [&](unsigned offset) { uint32_t v; memcpy(&v,p->bytes+offset,4); return v; };
        assert(word(0x48)==1428 && word(0x4c)==1428 && word(0x40)==4 && word(0x38)==0);
        assert(p->bytes[0x3c]==0x40 && p->bytes[0x3e]==0xa5);
        const char *name; memcpy(&name,p->bytes+0x30,sizeof(name)); assert(!strcmp(name,"awdl"));
        assert(!memcmp(mac,p->bytes+0x108,6) && p->bytes[0x10e]==0xa5);
        return result;
    }
};
int main() {
    Mock m; int *q[4] = {m.objects,m.objects+1,m.objects+2,m.objects+3};
    auto run = [&]() { return MtkSequoiaAwdl::registerQueues(m,q,m.objects+4,m.objects+5,m.mac,MtkSequoiaAwdl::RegistrationFlags::normal); };
    assert(run()==kIOReturnBadArgument && m.calls==0);
    m.init=true; q[3]=nullptr; assert(run()==kIOReturnBadArgument && m.calls==0);
    q[3]=m.objects+3; assert(run()==m.result && m.calls==1);
    m.result=0; assert(run()==0 && m.calls==2);
}
