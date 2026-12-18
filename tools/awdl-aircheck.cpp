// Offline classic pcap reader for AWDL tests on your own test devices.
#include <array>
#include <map>
#include <string>
#include <HAL/Awdl/AWDLDataPayload.hpp>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <HAL/Awdl/AWDLPeerSchedule.hpp>
#include <HAL/MtkAwdlActionFrame.hpp>
#include <HAL/MtkAwdlAnnouncement.hpp>

using Address = std::array<uint8_t, 6>;

static Address mac(const char *string)
{
    unsigned n[6];
    char tail;
    if (std::sscanf(string, "%2x:%2x:%2x:%2x:%2x:%2x%c",
            &n[0], &n[1], &n[2], &n[3], &n[4], &n[5], &tail) != 6)
        throw std::runtime_error("Expected a colon-separated MAC address.");
    return {uint8_t(n[0]), uint8_t(n[1]), uint8_t(n[2]),
            uint8_t(n[3]), uint8_t(n[4]), uint8_t(n[5])};
}

static uint32_t read32(const uint8_t *bytes, bool little)
{
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i)
        result = (result << 8) | bytes[little ? 3 - i : i];
    return result;
}

static bool radiotap(const uint8_t *bytes, size_t length, size_t &headerLength, unsigned expectedFrequency, bool &padded)
{
    if (length < 8 || bytes[0] != 0)
        return false;
    headerLength = ItlAWDL::read16(bytes + 2);
    if (headerLength < 8 || headerLength > length)
        return false;
    const uint32_t fields = read32(bytes + 4, true);
    size_t offset = 8;
    uint32_t next = fields;
    while (next & 0x80000000u) {
        if (headerLength - offset < 4)
            return false;
        next = read32(bytes + offset, true);
        offset += 4;
    }
    if (fields & 1u)
        offset = ((offset + 7) & ~size_t(7)) + 8; // alignment and size of TSFT
    if (fields & 2u) {
        if (offset >= headerLength || (bytes[offset] & 0x40))
            return false; // bad FCS flag
        padded = bytes[offset] & 0x20;
        ++offset;
    }
    if (fields & 4u)
        ++offset; // rate
    if (fields & 8u) {
        offset = (offset + 1) & ~size_t(1);
        if (offset + 4 > headerLength || ItlAWDL::read16(bytes + offset) != expectedFrequency)
            return false;
    }
    return true;
}

// Independent of the driver's BSSID gate. Classify header prefixes only,
// including truncated captures. Never print identities, ports or payload.
struct WireSummary {
    std::map<std::string, unsigned long long> counts;
    unsigned long long candidates = 0;

    void observe(const uint8_t *f, size_t n, const Address &local, const Address &peer, bool padded)
    {
        if (n < 24 || (f[0]!=8 && f[0]!=0x88) || (f[1]&3)) return;
        const bool tx = !memcmp(f+4,peer.data(),6) && !memcmp(f+10,local.data(),6);
        if (!tx && (memcmp(f+4,local.data(),6) || memcmp(f+10,peer.data(),6))) return;
        const uint8_t bss[] = {0,0x25,0,0xff,0x94,0x73};
        const bool qos = f[0]==0x88;
        const bool ht = qos && (f[1]&0x80);
        size_t h = qos ? (ht ? 30 : 26) : 24;
        if (padded) h = (h+3)&~size_t(3);
        if (n<h) return;
        std::string key = tx ? "TX " : "RX ";
        key += memcmp(f+16,bss,6) ? "otherBss " : "awdlBss ";
        key += qos ? "tid=" + std::to_string(f[24]&15) : "plain";
        if (ht) key += " ht";
        if (f[1]&8) key += " retry";
        if (f[1]&0x40) { ++counts[key+" protected"]; return; }
        if (qos && (f[24]&128)) { ++counts[key+" amsdu"]; return; }
        if ((f[1]&4) || (f[22]&15)) { ++counts[key+" fragment"]; return; }
        const uint8_t apple[] = {0xaa,0xaa,3,0,0x17,0xf2,8,0,3,4};
        const bool outer = ItlAWDL::hasOuterDataHeader(f+h,n-h);
        if (outer && f[h+6]==0x86 && f[h+7]==0xdd) {
            key += " snap";
            h+=8;
        } else {
            if (outer) { key += " wrapped"; h+=8; }
            if (n-h<16 || memcmp(f+h,apple,10) || f[h+14]!=0x86 || f[h+15]!=0xdd) {
                ++counts[key+" other"];
                return;
            }
            key += " apple";
            h+=16;
        }
        if (n-h<48 || (f[h]>>4)!=6 || f[h+6]!=17 ||
            (f[h+8]!=0xfd && f[h+24]!=0xfd) ||
            f[h+4]!=f[h+44] || f[h+5]!=f[h+45] || (!f[h+4] && f[h+5]<8)) {
            ++counts[key+" other"];
            return;
        }
        ++counts[key + ((!f[h+4] && f[h+5]==66) ? " fdUDP58" : " fdUDP")];
        ++candidates;
    }
};

static int check(const char *capture, const Address &local, const Address &peer, uint8_t channel, bool llw)
{
    if (local == peer)
        throw std::runtime_error("The local and peer addresses must be different.");
    std::ifstream file(capture, std::ios::binary);
    uint8_t header[24];
    if (!file.read(reinterpret_cast<char *>(header), sizeof(header)))
        throw std::runtime_error("Cannot read the pcap header.");
    const auto magic = read32(header, false);
    const bool little = magic == 0xd4c3b2a1 || magic == 0x4d3cb2a1;
    const bool nano = magic == 0x4d3cb2a1 || magic == 0xa1b23c4d;
    if (!little && magic != 0xa1b2c3d4 && !nano)
        throw std::runtime_error("Use classic pcap, converted with editcap -F pcap if necessary.");
    const uint32_t link = read32(header + 20, little) & 0xffff;
    if (link != 127 && link != 105)
        throw std::runtime_error("Use a monitor capture with 802.11 or radiotap headers.");

    const unsigned frequency = (channel <= 13 ? 2407 : 5000) + channel * 5;
    ItlAWDL::PeerSchedule schedule = {};
    schedule.assumeZero = true;
    uint64_t peerFrames = 0, localFrames = 0, framesWithPTR = 0, records = 0;
    uint64_t unknown = 0, onChannel = 0, nearAwStart = 0, offChannel = 0;
    WireSummary wire;
    uint8_t packet[65536];
    while (file.read(reinterpret_cast<char *>(header), 16)) {
        const uint64_t now = uint64_t(read32(header, little)) * 1000000 +
            read32(header + 4, little) / (nano ? 1000 : 1);
        const auto captured = read32(header + 8, little);
        if (captured > sizeof(packet) || !file.read(reinterpret_cast<char *>(packet), captured))
            throw std::runtime_error("Truncated or oversized capture packet.");
        bool padded = false;
        size_t prefix = 0;
        if (link == 127 && !radiotap(packet, captured, prefix, frequency, padded))
            continue;
        const auto *frame = packet + prefix;
        if (llw) {
            wire.observe(frame,captured-prefix,local,peer,padded);
            continue;
        }
        const size_t length = MtkAwdl::actionFrameLength(frame, captured - prefix);
        if (!length)
            continue;

        if (!memcmp(frame + 10, peer.data(), 6)) {
            ItlAWDL::PeerSyncInfo info;
            if (ItlAWDL::peerSyncFromAction(frame, length, &info)) {
                ++peerFrames;
                uint64_t into = 0;
                const bool fresh = schedule.fresh(now) && schedule.eawUS;
                const auto prior = fresh ? schedule.eawAt(now, &into) : 0;
                if (schedule.note(info, now, channel) == ItlAWDL::PeerSchedule::Update::Stable)
                    schedule.notePeerEntry(prior, into);
            }
            continue;
        }
        if (memcmp(frame + 10, local.data(), 6))
            continue;
        ++localFrames;
        MtkAwdl::ServiceSummary services;
        for (size_t offset = MtkAwdl::minimumFrameLength; offset < length;) {
            const size_t size = ItlAWDL::read16(frame + offset + 1);
            services.add(frame[offset], frame + offset + 3, size);
            offset += 3 + size;
        }
        MtkAwdl::inspectShortAirDropTargets(frame + MtkAwdl::minimumFrameLength,
            length - MtkAwdl::minimumFrameLength, services);
        if (!services.airDropPtrs)
            continue;
        ++framesWithPTR;
        records += services.airDropPtrs;
        if (!schedule.timingUsable(now, false)) {
            ++unknown;
        } else if (schedule.presentInEntry(schedule.eawAt(now, nullptr))) {
            ++onChannel;
            nearAwStart += schedule.inPresentAwStart(now, 4500);
        } else {
            ++offChannel;
        }
    }
    if (llw) {
        for (const auto &row : wire.counts)
            std::printf("%s count=%llu\n",row.first.c_str(),row.second);
        std::printf("fdUDP candidates=%llu\n",wire.candidates);
        return wire.candidates ? 0 : 2;
    }
    std::printf("Peer schedule frames: %llu\nMac AWDL action frames: %llu\n"
                "Mac frames with valid AirDrop PTR: %llu (records=%llu)\n"
                "In peer's channel-%u slots: %llu (first 4.5 ms of AW: %llu)\n"
                "Outside peer's selected channel slots: %llu\nWithout fresh peer timing: %llu\n",
        (unsigned long long)peerFrames, (unsigned long long)localFrames,
        (unsigned long long)framesWithPTR, (unsigned long long)records,
        unsigned(channel), (unsigned long long)onChannel, (unsigned long long)nearAwStart,
        (unsigned long long)offChannel, (unsigned long long)unknown);
    return framesWithPTR && onChannel ? 0 : 2;
}

int main(int argc, char **argv)
{
    const bool llw = argc==6 && !strcmp(argv[5],"--llw");
    if (argc != 5 && !llw) {
        std::fprintf(stderr, "Usage: %s capture.pcap mac-awdl-address iphone-awdl-address channel [--llw]\n", argv[0]);
        return 1;
    }
    try {
        char *end = nullptr;
        const auto channel = std::strtoul(argv[4], &end, 10);
        if (end == argv[4] || *end || channel > 255 || !ItlAWDL::fixedScheduleChannel(uint8_t(channel)))
            throw std::runtime_error("Enter the monitored primary channel. DFS and 6 GHz are outside this test.");
        return check(argv[1], mac(argv[2]), mac(argv[3]), uint8_t(channel), llw);
    } catch (const std::exception &exception) {
        std::fprintf(stderr, "%s\n", exception.what());
        return 1;
    }
}
