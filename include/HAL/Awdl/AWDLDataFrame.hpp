// Read-only decoder for nonaggregated AWDL IPv6 data frames. No peer admission.
#pragma once
#include "AWDLDataPayload.hpp"
namespace ItlAWDL {
struct DataFrameView {
    IPv6PayloadView ip;
    const uint8_t *source;
    const uint8_t *destination;
    uint16_t wifiSequence;
};
// Caller-owned, disjoint output. This reconstructs Ethernet framing only; it
// does not authorize delivery or take ownership of the borrowed packet view.
inline BuildResult copyDataEthernet(const DataFrameView &p,uint8_t *out,size_t capacity,size_t *written) {
    if(!out || !written || !p.source || !p.destination || !validIPv6Payload(p.ip.bytes,p.ip.length))
        return BuildResult::Invalid;
    if(capacity<14+p.ip.length) return BuildResult::NoSpace;
    for(unsigned i=0;i<6;++i) { out[i]=p.destination[i];out[6+i]=p.source[i]; }
    out[12]=0x86;out[13]=0xdd;
    for(size_t i=0;i<p.ip.length;++i) out[14+i]=p.ip.bytes[i];
    *written=14+p.ip.length;return BuildResult::Ready;
}
// Input excludes radiotap. FCS presence is explicit; bytes are never modified.
// Protected, fragmented, four-address and aggregated frames remain
// unsupported. A valid result is framing evidence, not an authorized peer.
inline ParseResult parseDataFrame(const uint8_t *f,size_t captured,bool includesFCS,DataFrameView *out, bool *llw = nullptr) {
    if (!f || !out || captured < (includesFCS?28U:24U)) return ParseResult::Malformed;
    const size_t length=captured-(includesFCS?4:0);
    if(f[0]!=0x08 && f[0]!=0x88) return ParseResult::NotAWDL;
    const uint8_t bssid[6]={0,0x25,0,0xff,0x94,0x73};
    for(unsigned i=0;i<6;++i) if(f[16+i]!=bssid[i]) return ParseResult::NotAWDL;
    const bool ht = (f[1] & 0x80) != 0;
    if ((f[1]&0x47) || (f[22]&15) || (ht && (!llw || f[0]!=0x88))) return ParseResult::Unsupported;
    bool src=false,dst=false;
    for(unsigned i=0;i<6;++i) { src|=f[10+i]!=0;dst|=f[4+i]!=0; }
    if(!src || !dst || (f[10]&1)) return ParseResult::Malformed;
    const size_t header=f[0]==0x88?(ht?30:26):24;
    if(length<header) return ParseResult::Malformed;
    if(header>=26 && (f[24]&0x80)) return ParseResult::Unsupported;
    // Hardware-deaggregated subframes arrive as plain data with QoS removed.
    // The full EtherType distinguishes LLW from AWDL's optional outer length.
    if (llw) {
        *llw = false;
        const auto *snap = f + header;
        if (hasOuterDataHeader(snap, length-header) && snap[6]==0x86 && snap[7]==0xdd) {
            if (!validIPv6Payload(snap+8,length-header-8)) return ParseResult::Malformed;
            *out={{snap+8,length-header-8,0},f+10,f+4,uint16_t(read16(f+22)>>4)};
            *llw = true;
            return ParseResult::Valid;
        }
    }
    IPv6PayloadView ip;
    const auto result=parseIPv6DataPayload(f+header,length-header,&ip);
    if(result!=ParseResult::Valid) return result;
    // HT control is accepted only for LLW candidates, never ordinary AWDL.
    if (ht && ip.bytes[8] != 0xfd && ip.bytes[24] != 0xfd) return ParseResult::Unsupported;
    *out={ip,f+10,f+4,uint16_t(read16(f+22)>>4)};
    return ParseResult::Valid;
}
}
