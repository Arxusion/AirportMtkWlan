"""Exercise the AWDL storage implementation with the actual Tahoe request structs."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
ioctl = (root / "include/Airport/apple80211_ioctl.h").read_text()
variables = (root / "include/Airport/apple80211_var.h").read_text()
structs = (
    "apple80211_awdl_sync_enabled", "apple80211_awdl_sync_frame_template",
    "apple80211_channel_sequence", "apple80211_awdl_sync_channel_sequence",
    "apple80211_awdl_sync_params", "apple80211_awdl_bssid", "apple80211_awdl_election_metric",
    "apple80211_awdl_peer_traffic_registration", "apple80211_peer_cache_control",
    "apple80211_awdl_election_id", "apple80211_awdl_election_params",
    "apple80211_awdl_presence_mode", "apple80211_awdl_extension_state_machine_parameter",
    "apple80211_awdl_master_channel", "apple80211_awdl_secondary_master_channel",
    "apple80211_awdl_sync_state", "apple80211_awdl_election_rssi_thresholds",
    "apple80211_awdl_min_rate", "apple80211_awdl_oob_request", "apple80211_awdl_af_tx_mode",
)
definitions = "\n".join(
    re.search(r"struct " + name + r"\s*\{.*?\} __attribute__\(\(packed\)\);",
              ioctl, re.S)[0]
    for name in structs
)
defines = "\n".join(
    re.search(r"^#define\s+" + name + r"\s+\d+", ioctl + "\n" + variables, re.M)[0]
    for name in ("APPLE80211_VERSION", "APPLE80211_MAX_CHANNELS", "APPLE80211_ADDR_LEN")
)
source = (root / "AirportMtkWlan/MtkAwdlInterface.cpp").read_text()
callbacks = re.findall(
    r"IOReturn MtkAWDLInterface::((?:get|set)AWDL_(?:ELECTION_PARAMS|AF_TX_MODE|PRESENCE_MODE|"
    r"EXTENSION_STATE_MACHINE_PARAMETERS))\(([^)]*)\)\n(\{.*?\n\})", source, re.S)
assert len(callbacks) == 8
declarations = "\n".join(f"IOReturn {name}({args});" for name, args, _ in callbacks)
implementations = "\n".join(f"IOReturn MtkAWDLInterface::{name}({args})\n{body}"
                            for name, args, body in callbacks)

test = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#define _APPLE80211_IOCTL_H_
#define __MAC_26_0 260000
#define __MAC_15_2 150200
""" + defines + "\n" + definitions + r"""
#include "MtkAwdlConfiguration.hpp"

#if __IO80211_TARGET == __MAC_26_0
struct MtkAWDLInterface {
    MtkAwdlConfiguration configuration;
    bool locked = false;
    IOReturn record(const char *) { assert(!locked); return kIOReturnUnsupported; }
    template<class Action> IOReturn configure(const char *, Action run)
    {
        assert(!locked);
        locked = true;
        auto rv = run();
        locked = false;
        return rv;
    }
""" + declarations + r"""
};
""" + implementations + r"""
static void testControlCallbacks()
{
    MtkAWDLInterface iface;
    apple80211_awdl_peer_traffic_registration reg{}, saved{};
    reg.name_len = 7;
    memcpy(reg.name, "AirDrop", 7);
    for (uint32_t version : {0u, 1u}) {
        reg.version = version;
        memset(reg.peer, version ? 0xff : 0, 6);
        reg.active = version;
        assert(iface.configuration.setTraffic(&reg) == kIOReturnSuccess);
        assert(!iface.configuration.traffic.read(&saved) && saved.active == version &&
               !memcmp(saved.peer, reg.peer, 6) && !memcmp(saved.name, "AirDrop", 7));
    }
    reg.name_len = 129;
    assert(iface.configuration.setTraffic(&reg) == kIOReturnBadArgument);
    apple80211_peer_cache_control cache{1, 2, {2,3,4,5,6,7}}, read{};
    assert(!iface.configuration.peerCache.set(&cache) && !iface.configuration.peerCache.read(&read));
    assert(read.operation == 2 && !memcmp(cache.peer, read.peer, 6));
    apple80211_awdl_election_params election = {}, got = {};
    static_assert(sizeof(election) == 56 && offsetof(apple80211_awdl_election_params, top_master) == 0x16,
                  "25G332 IOC 155 envelope");
    assert(iface.getAWDL_ELECTION_PARAMS(&got) == kIOReturnNotReady);
    auto *bytes = reinterpret_cast<uint8_t *>(&election);
    for (size_t i = 4; i < sizeof(election); ++i) bytes[i] = uint8_t(i + 1);
    assert(iface.setAWDL_ELECTION_PARAMS(&election) == kIOReturnSuccess);
    election.version = 2;
    assert(iface.setAWDL_ELECTION_PARAMS(&election) == kIOReturnBadArgument);
    election.version = 1;
    assert(iface.getAWDL_ELECTION_PARAMS(&got) == kIOReturnSuccess);
    assert(std::memcmp(&got, &election, sizeof(got)) == 0);
    assert(iface.getAWDL_ELECTION_PARAMS(nullptr) == kIOReturnBadArgument);
    assert(iface.setAWDL_ELECTION_PARAMS(nullptr) == kIOReturnBadArgument);

    apple80211_awdl_af_tx_mode af = {0, 0xfedcba98}, afReply = {};
    assert(iface.getAWDL_AF_TX_MODE(&afReply) == kIOReturnSuccess && !afReply.mode);
    assert(iface.setAWDL_AF_TX_MODE(&af) == kIOReturnSuccess);
    af = {2, 0};
    assert(iface.setAWDL_AF_TX_MODE(&af) == kIOReturnBadArgument);
    assert(iface.setAWDL_AF_TX_MODE(nullptr) == kIOReturnBadArgument);
    assert(iface.getAWDL_AF_TX_MODE(nullptr) == kIOReturnBadArgument);
    assert(iface.getAWDL_AF_TX_MODE(&afReply) == kIOReturnSuccess && afReply.version == 1 &&
           afReply.mode == 0xfedcba98);

    apple80211_awdl_presence_mode presence = {0, 4}, presenceReply = {};
    assert(iface.getAWDL_PRESENCE_MODE(&presenceReply) == kIOReturnNotReady);
    assert(iface.setAWDL_PRESENCE_MODE(&presence) == kIOReturnSuccess);
    presence.mode = 5;
    assert(iface.setAWDL_PRESENCE_MODE(&presence) == kIOReturnBadArgument);
    presence.mode = 0;
    assert(iface.setAWDL_PRESENCE_MODE(&presence) == kIOReturnBadArgument);
    presence = {2, 1};
    assert(iface.setAWDL_PRESENCE_MODE(&presence) == kIOReturnBadArgument);
    assert(iface.getAWDL_PRESENCE_MODE(&presenceReply) == kIOReturnSuccess && presenceReply.version == 1 &&
           presenceReply.mode == 4);
    assert(iface.setAWDL_PRESENCE_MODE(nullptr) == kIOReturnBadArgument);
    assert(iface.getAWDL_PRESENCE_MODE(nullptr) == kIOReturnBadArgument);

    apple80211_awdl_extension_state_machine_parameter ext = {1, 0, 15, 64, 255}, extReply = {};
    assert(iface.getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(&extReply) == kIOReturnNotReady);
    assert(iface.setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(&ext) == kIOReturnSuccess);
    ext.unk3 = 256;
    assert(iface.setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(&ext) == kIOReturnBadArgument);
    ext.unk3 = 64;
    ext.version = 2;
    assert(iface.setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(&ext) == kIOReturnBadArgument);
    ext.version = 1;
    assert(iface.getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(&extReply) == kIOReturnSuccess);
    assert(std::memcmp(&ext, &extReply, sizeof(ext)) == 0);
    assert(iface.setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(nullptr) == kIOReturnBadArgument);
    assert(iface.getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(nullptr) == kIOReturnBadArgument);
}
static_assert(sizeof(apple80211_channel_sequence) == 12, "Tahoe sequence entry");
static_assert(sizeof(apple80211_awdl_sync_state) == 24, "Tahoe sync state");
static_assert(offsetof(apple80211_awdl_sync_state, flags) == 16, "Tahoe sync flags");
static_assert(offsetof(apple80211_awdl_sync_state, driver_flags) == 20, "Tahoe driver flags");
static_assert(sizeof(apple80211_awdl_af_tx_mode) == 8, "Tahoe AF TX mode");
static_assert(sizeof(apple80211_awdl_oob_request) == 0x38, "Tahoe OOB size");
static_assert(offsetof(apple80211_awdl_oob_request, data_len) == 0x28, "Tahoe OOB length");
static_assert(offsetof(apple80211_awdl_oob_request, payload) == 0x30, "Tahoe OOB pointer");
#else
// 24H241 shares the Tahoe on-wire layouts (verified against the live
// IO80211Family ioctl wrappers); only the channel-sequence count differs.
static_assert(sizeof(apple80211_channel_sequence) == 12, "Sequoia sequence entry");
static_assert(sizeof(apple80211_awdl_sync_state) == 24, "Sequoia sync state");
static_assert(offsetof(apple80211_awdl_sync_state, flags) == 16, "Sequoia sync flags");
static_assert(offsetof(apple80211_awdl_sync_state, driver_flags) == 20, "Sequoia driver flags");
static_assert(sizeof(apple80211_awdl_af_tx_mode) == 8, "Sequoia AF TX mode");
static_assert(sizeof(apple80211_awdl_oob_request) == 0x38, "Sequoia OOB size");
static_assert(offsetof(apple80211_awdl_oob_request, data_len) == 0x28, "Sequoia OOB length");
static_assert(offsetof(apple80211_awdl_oob_request, payload) == 0x30, "Sequoia OOB pointer");
#endif
static_assert(sizeof(apple80211_awdl_sync_channel_sequence) == 0x190, "Sequence envelope");
int main()
{
#if __IO80211_TARGET == __MAC_26_0
    testControlCallbacks();
#endif
    MtkAwdlConfiguration config;
    apple80211_awdl_sync_channel_sequence sequence = {}, reply = {};
    assert(config.readSequence(&reply) == kIOReturnNotReady);
    assert(config.readSequence(nullptr) == kIOReturnBadArgument);
    sequence.length = 16;
    sequence.encoding = 2;
    std::memset(sequence.seqs, 0x5a, sizeof(sequence.seqs));
    assert(config.setSequence(&sequence) == kIOReturnSuccess);
    sequence.length = 33;
    std::memset(sequence.seqs, 0, sizeof(sequence.seqs));
    assert(config.setSequence(&sequence) == kIOReturnBadArgument);
    assert(config.readSequence(&reply) == kIOReturnSuccess);
    assert(reply.version == 1 && reply.length == 16 && reply.encoding == 2);
    assert(reinterpret_cast<const uint8_t *>(reply.seqs)[383] == 0x5a);

    apple80211_awdl_sync_enabled sync = {};
    sync.unk1 = 99;
    assert(config.readSyncEnabled(&sync) == kIOReturnSuccess);
    assert(sync.version == 1 && sync.enabled == 0 && sync.unk1 == 0);
    sync.enabled = 1;
    assert(config.setSyncEnabled(&sync) == kIOReturnSuccess);
    sync.enabled = 2;
    assert(config.setSyncEnabled(&sync) == kIOReturnBadArgument);
    assert(config.readSyncEnabled(&sync) == kIOReturnSuccess && sync.enabled == 1);
    sync.enabled = 0;
    assert(config.setSyncEnabled(&sync) == kIOReturnSuccess);
    assert(config.readSyncEnabled(&sync) == kIOReturnSuccess && sync.enabled == 0);

    uint8_t bytes[0x724] = {42};
    apple80211_awdl_sync_frame_template frame = {0, sizeof(bytes), bytes};
    assert(config.setFrameTemplate(&frame) == kIOReturnSuccess);
    assert(config.frameTemplateLength() == sizeof(bytes));
    frame.payload_len++;
    assert(config.setFrameTemplate(&frame) == kIOReturnBadArgument);
    frame.payload = nullptr;
    frame.payload_len = 1;
    assert(config.setFrameTemplate(&frame) == kIOReturnBadArgument);
    assert(config.frameTemplateLength() == sizeof(bytes));
    frame.payload_len = 0;
    assert(config.setFrameTemplate(&frame) == kIOReturnSuccess);
    assert(config.frameTemplateLength() == 0);

    apple80211_awdl_sync_params params = {0, 16, 64, 0, 110}, readback = {};
    assert(config.syncParams.read(&readback) == kIOReturnNotReady);
    assert(config.syncParams.set(&params) == kIOReturnSuccess);
    params.version = 2;
    params.availability_window_period = 0;
    assert(config.syncParams.set(&params) == kIOReturnBadArgument);
    assert(config.syncParams.read(&readback) == kIOReturnSuccess);
    assert(readback.version == 1 && readback.availability_window_period == 64);

    apple80211_awdl_bssid bssid = {}, bssidReply = {};
    assert(config.bssid.read(&bssidReply) == kIOReturnNotReady);
    bssid.bssid[0] = 0x02;
    bssid.bssid[5] = 0x7a;
    assert(config.bssid.set(&bssid) == kIOReturnSuccess);
    bssid.version = 2;
    bssid.bssid[5] = 0;
    assert(config.bssid.set(&bssid) == kIOReturnBadArgument);
    assert(config.bssid.set(nullptr) == kIOReturnBadArgument);
    assert(config.bssid.read(&bssidReply) == kIOReturnSuccess);
    assert(bssidReply.version == 1 && bssidReply.bssid[0] == 0x02 && bssidReply.bssid[5] == 0x7a);

    apple80211_awdl_election_metric metric = {0, 0x12345678}, metricReply = {};
    assert(config.electionMetric.read(&metricReply) == kIOReturnNotReady);
    assert(config.electionMetric.set(&metric) == kIOReturnSuccess);
    metric.version = 2;
    metric.metric = 0;
    assert(config.electionMetric.set(&metric) == kIOReturnBadArgument);
    assert(config.electionMetric.read(&metricReply) == kIOReturnSuccess);
    assert(metricReply.version == 1 && metricReply.metric == 0x12345678);
    metric.version = 1;
    assert(config.electionMetric.set(&metric) == kIOReturnSuccess);
    assert(config.electionMetric.read(&metricReply) == kIOReturnSuccess);
    assert(metricReply.version == 1 && metricReply.metric == 0);

    apple80211_awdl_election_id election = {0, 0x87654321}, electionReply = {};
    assert(config.electionId.read(&electionReply) == kIOReturnNotReady);
    assert(config.electionId.set(&election) == kIOReturnSuccess);
    election.version = 2;
    election.election_id = 0;
    assert(config.electionId.set(&election) == kIOReturnBadArgument);
    assert(config.electionId.read(&electionReply) == kIOReturnSuccess);
    assert(electionReply.version == 1 && electionReply.election_id == 0x87654321);
    assert(config.electionId.read(nullptr) == kIOReturnBadArgument);

    config.addSupportedChannel(6);
    config.addSupportedChannel(44);
    config.addSupportedChannel(149);
    config.addSupportedChannel(256);
    config.addSupportedChannel(0);
    apple80211_awdl_master_channel master = {0, 6}, masterReply = {};
    assert(config.readMasterChannel(&masterReply) == kIOReturnNotReady);
    assert(config.setMasterChannel(&master) == kIOReturnSuccess);
    master.master_channel = 149;
    assert(config.setMasterChannel(&master) == kIOReturnSuccess);
    for (uint32_t bad : {0u, 13u, 256u, 0xffffffffu}) {
        master.master_channel = bad;
        assert(config.setMasterChannel(&master) == kIOReturnBadArgument);
    }
    assert(config.readMasterChannel(&masterReply) == kIOReturnSuccess);
    assert(masterReply.version == 1 && masterReply.master_channel == 149);
    master.version = 2;
    master.master_channel = 6;
    assert(config.setMasterChannel(&master) == kIOReturnBadArgument);
    assert(config.setMasterChannel(nullptr) == kIOReturnBadArgument);
    assert(config.readMasterChannel(nullptr) == kIOReturnBadArgument);
    assert(config.readMasterChannel(&masterReply) == kIOReturnSuccess && masterReply.master_channel == 149);

    apple80211_awdl_secondary_master_channel secondary = {1, 44}, secondaryReply = {};
    assert(config.readSecondaryMasterChannel(&secondaryReply) == kIOReturnNotReady);
    assert(config.setSecondaryMasterChannel(&secondary) == kIOReturnSuccess);
    secondary.secondary_master_channel = 153;
    assert(config.setSecondaryMasterChannel(&secondary) == kIOReturnBadArgument);
    assert(config.readSecondaryMasterChannel(&secondaryReply) == kIOReturnSuccess);
    assert(secondaryReply.version == 1 && secondaryReply.secondary_master_channel == 44);
    secondary.secondary_master_channel = 0;
    assert(config.setSecondaryMasterChannel(&secondary) == kIOReturnSuccess);
    assert(config.readSecondaryMasterChannel(&secondaryReply) == kIOReturnSuccess);
    assert(secondaryReply.secondary_master_channel == 0);

    apple80211_awdl_sync_state state = {}, stateReply = {};
    assert(config.readSyncState(&stateReply) == kIOReturnSuccess);
    assert(stateReply.version == 1 && stateReply.state == 1);
#if __IO80211_TARGET == __MAC_26_0
    state.address[5] = 0x7a;
    state.flags = 0x12345678;
    state.driver_flags = 3;
    assert(stateReply.flags == 0 && stateReply.driver_flags == 0);
    // Exercise the same marshalled offsets used by the native MI consumer.
    uint8_t payload[3] = {1, 2, 3};
    apple80211_awdl_oob_request oob = {};
    const void *pointer = payload;
    const uint16_t payloadLength = sizeof(payload);
    std::memcpy(reinterpret_cast<uint8_t *>(&oob) + 0x28, &payloadLength, sizeof(payloadLength));
    std::memcpy(reinterpret_cast<uint8_t *>(&oob) + 0x30, &pointer, sizeof(pointer));
    assert(oob.data_len == sizeof(payload) && oob.payload == payload);
#endif
    state.state = 3;
    assert(config.setSyncState(&state) == kIOReturnSuccess);
    state.state = 4;
    assert(config.setSyncState(&state) == kIOReturnBadArgument);
    assert(config.readSyncState(&stateReply) == kIOReturnSuccess && stateReply.state == 3);

#if __IO80211_TARGET == __MAC_26_0
    assert(stateReply.address[5] == 0x7a && stateReply.flags == 0x12345678 && stateReply.driver_flags == 3);
#endif

    apple80211_awdl_election_rssi_thresholds thresholds = {0, 1, 2, 3}, thresholdsReply = {};
    assert(config.electionRssiThresholds.set(&thresholds) == kIOReturnSuccess);
    assert(config.electionRssiThresholds.read(&thresholdsReply) == kIOReturnSuccess);
    assert(thresholdsReply.version == 1 && thresholdsReply.unk3 == 3);
    apple80211_awdl_min_rate rate = {0, 12}, rateReply = {};
    assert(config.minRate.set(&rate) == kIOReturnSuccess);
    assert(config.minRate.read(&rateReply) == kIOReturnSuccess);
    assert(rateReply.version == 1 && rateReply.min_rate == 12);
}
"""
with tempfile.TemporaryDirectory(prefix="mtk-awdl-config-") as temporary:
    directory = Path(temporary)
    (directory / "IOKit").mkdir()
    (directory / "Airport").mkdir()
    (directory / "Airport/apple80211_ioctl.h").touch()
    (directory / "IOKit/IOReturn.h").write_text(
        "#pragma once\nusing IOReturn = int;\n"
        "enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotReady, kIOReturnUnsupported };\n"
    )
    source = directory / "test.cpp"
    source.write_text(test)
    binary = directory / "test"
    for target in ("__MAC_26_0", "__MAC_15_2"):
        subprocess.run(["clang++", "-std=c++14", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-D__IO80211_TARGET=" + target,
                        "-I", str(directory), "-I", str(root / "AirportMtkWlan"),
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
        print("PASS: AWDL configuration and ABI for " + target)
