#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#define le16toh(x) uint16_t(x)
#define le32toh(x) uint32_t(x)
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_NWID_LEN 32
#define GENMASK(high, low) ((UINT32_MAX >> (31 - (high))) & (UINT32_MAX << (low)))
#define htole16(x) uint16_t(x)
#define htole32(x) uint32_t(x)
#include "if_mwxreg.h"
#include "MtkMwxAwdlPeer.hpp"
#include <HAL/MtkAwdlAnnouncement.hpp>

using namespace MwxAwdlPeer;
struct OSObject { virtual ~OSObject() = default; };
struct OSSymbol : OSObject {
    const char *key;
    explicit OSSymbol(const char *s) : key(s) {}
    const char *getCStringNoCopy() const { return key; }
};
struct OSBoolean : OSObject {
    bool v; explicit OSBoolean(bool b) : v(b) {}
    bool getValue() const { return v; }
};
struct OSNumber : OSObject {
    uint64_t v; explicit OSNumber(uint64_t n) : v(n) {}
    uint64_t unsigned64BitValue() const { return v; }
};
struct OSDictionary {
    OSSymbol key; OSObject *value;
    unsigned getCount() const { return 1; }
    OSObject *getObject(OSSymbol *) { return value; }
};
struct OSCollectionIterator {
    OSDictionary *dict; bool read;
    static OSCollectionIterator *withCollection(OSDictionary *d) { return new OSCollectionIterator{d,false}; }
    void release() { delete this; }
    OSObject *getNextObject() { if (read) return nullptr; read = true; return &dict->key; }
};
#define OSDynamicCast(t,o) dynamic_cast<t *>(o)
#include "tune.inc"

static void testTune() {
    for (bool value : {false,true}) {
        OSBoolean b(value); OSDictionary dict{OSSymbol("he"), &b};
        MtkAwdl::PeerTuneRequest req;
        assert(parseAwdlTuneDict(&dict,req) && req.setHe && req.he == value && !req.setFixedBa);
        HeLink link{}; link.fallbackChannel = 157;
        link.configure(req.he,true);
        assert(link.enabled == value && !link.fallbackChannel);
        link.configure(req.he,false); assert(!link.enabled);
    }
    OSNumber bad(2); OSDictionary dict{OSSymbol("he"), &bad};
    MtkAwdl::PeerTuneRequest req;
    assert(!parseAwdlTuneDict(&dict,req));
    OSNumber bw(40); dict = {OSSymbol("bw"), &bw}; req = {};
    assert(parseAwdlTuneDict(&dict,req) && req.maxBw == 40 && !req.setHe);
}

static void testActions() {
    std::vector<uint8_t> frame(40 + 3 + 27);
    const uint8_t bssid[] = {0,0x25,0,0xff,0x94,0x73};
    const uint8_t prefix[] = {0x7f,0,0x17,0xf2,8,0x10};
    frame[0] = 0xd0;
    memcpy(frame.data()+16,bssid,6); memcpy(frame.data()+24,prefix,6);
    frame[40] = 4; frame[41] = 27;
    frame.insert(frame.end(),{17,14,0,191,12});
    frame.resize(frame.size()+12);
    HeCapabilities cap{};
    assert(!readHeCapabilities(frame.data(),frame.size(),cap));
    const size_t pos = frame.size();
    frame.insert(frame.end(),{17,24,0,255,22,35});
    frame.resize(pos+27); frame[pos+6] = 0x42; frame[pos+12] = 4;
    frame[pos+23] = 0xfa; frame[pos+24] = 0xff;
    assert(readHeCapabilities(frame.data(),frame.size(),cap) && cap.mac[0] == 0x42 &&
           cap.phy[0] == 4 && cap.rxMcs == 0xfffa);
    frame[pos] = 20;
    assert(!readHeCapabilities(frame.data(),frame.size(),cap));
    frame[pos] = 17; frame.insert(frame.end(),8,0);
    assert(readHeCapabilities(frame.data(),frame.size(),cap));
    frame.resize(pos+27); frame[pos+4] = 23;
    assert(!readHeCapabilities(frame.data(),frame.size(),cap));
    frame[pos+4] = 22; frame[pos+23] = 0xff;
    assert(!readHeCapabilities(frame.data(),frame.size(),cap));
}

static void legacyWire() {
    const uint8_t mac[] = {2,1,2,3,4,5};
    uint8_t buffer[staRequestMax];
    for (uint8_t channel : {6,157}) for (bool two : {false,true})
        for (uint8_t bw : {CMD_CBW_20MHZ,CMD_CBW_40MHZ,CMD_CBW_80MHZ})
            for (uint8_t mask = 0; mask <= capMaskAll; ++mask)
                for (bool stages : {false,true})
                    for (auto update : {StationUpdate::Create,StationUpdate::Associate,StationUpdate::Remove}) {
                        auto n = buildStationRequest(buffer,mac,channel,two,update,{bw,channel},{mask,false,stages});
                        fputc(int(n & 255),stdout); fputc(int(n >> 8),stdout);
                        assert(fwrite(buffer,1,n,stdout) == n);
                    }
}
int main() {
    testActions(); testTune(); legacyWire();
}
