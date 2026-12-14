from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
out = Path(__file__).resolve().parent
src = (root / "SimpleMtkWlan/hal_mwx/MtkMwx.cpp").read_text()


def extract_fn(sig: str) -> str:
    idx = src.index(sig)
    start = src.index("{", idx)
    depth = 0
    for i in range(start, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[idx : i + 1]
    raise RuntimeError(f"Unmatched braces for {sig}")


load_fw_fn = extract_fn("int\nmwx_load_firmware(struct mwx_softc *sc)")
sem_ctrl_fn = extract_fn("int\nmwx_mcu_patch_sem_ctrl(struct mwx_softc *sc, int semget)")

assert "resetOnTimeout = false" in src or ", false);" in sem_ctrl_fn, \
    "mwx_mcu_patch_sem_ctrl must pass resetOnTimeout=false to avoid async mwx_reset mid-attach"
assert "preinit hardware init returned EAGAIN" in src, \
    "mwx_preinit must retry mwx_init_hardware on EAGAIN"

harness = r"""
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define __packed __attribute__((packed))
#define MWX_HW_MT7921 0
#define MWX_HW_MT7922 1
#define MT_CONN_ON_MISC 0x1
#define MT_TOP_MISC2_FW_N9_RDY 0x3
#define MT7921_ROM_PATCH "mwx-mt7961_patch_mcu_1_2_hdr"
#define MT7921_FIRMWARE_WM "mwx-mt7961_ram_code_1"
#define MT7922_ROM_PATCH "mwx-mt7922_patch_mcu_1_1_hdr"
#define MT7922_FIRMWARE_WM "mwx-mt7922_ram_code_1"
#define MT7920_ROM_PATCH "mwx-mt7961_patch_mcu_1a_2_hdr"
#define MT7920_FIRMWARE_WM "mwx-mt7961_ram_code_1a"
#define PATCH_SEC_TYPE_MASK 0xffff
#define PATCH_SEC_TYPE_INFO 0x2
#define MCU_CMD_FW_SCATTER 0xee
#define MCU_CMD_PATCH_SEM_CONTROL 0x10
#define MWX_FW_CHUNK_SIZE 4096
#define FW_FEATURE_OVERRIDE_ADDR 0x1
#define FW_FEATURE_NON_DL 0x2
#define FW_START_OVERRIDE 0x1
#define M_DEVBUF 0
#define DEVNAME(sc) "mwx0"
#define MWX_DEV_LOG(...) ((void)0)
#define DPRINTF(...) ((void)0)

typedef unsigned char u_char;

static inline uint32_t htole32(uint32_t x) { return x; }
static inline uint32_t le32toh(uint32_t x) { return x; }
static inline uint32_t be32toh(uint32_t x) { return __builtin_bswap32(x); }
static inline uint32_t htobe32(uint32_t x) { return __builtin_bswap32(x); }

struct mwx_patch_hdr {
    char build_date[16];
    char platform[4];
    uint32_t hw_sw_ver;
    uint32_t patch_ver;
    uint16_t checksum;
    uint16_t reserved;
    struct {
        uint32_t patch_ver;
        uint32_t subsys;
        uint32_t feature;
        uint32_t n_region;
        uint32_t crc;
        uint32_t reserved[11];
    } desc;
} __packed;

struct mwx_patch_sec {
    uint32_t type;
    uint32_t offs;
    uint32_t size;
    union {
        uint32_t spec[13];
        struct {
            uint32_t addr;
            uint32_t len;
            uint32_t sec_key_idx;
            uint32_t align_len;
            uint32_t reserved[9];
        } info;
    };
} __packed;

struct mwx_fw_trailer {
    uint8_t chip_id;
    uint8_t eco_code;
    uint8_t n_region;
    uint8_t format_ver;
    uint8_t format_flag;
    uint8_t reserved[2];
    char fw_ver[10];
    char build_date[15];
    uint32_t crc;
} __packed;

struct mwx_fw_region {
    uint32_t decomp_crc;
    uint32_t decomp_len;
    uint32_t decomp_blk_sz;
    uint8_t reserved[4];
    uint32_t addr;
    uint32_t len;
    uint8_t feature_set;
    uint8_t reserved1[15];
} __packed;

struct mwx_softc {
    int sc_hwtype = MWX_HW_MT7921;
    int sc_detaching = 0;
    bool sc_is_mt7920 = false;
};

struct State {
    std::vector<int> sem_wait_rvs;
    std::vector<uint32_t> sem_vals;
    size_t sem_idx = 0;
    int sem_get_calls = 0;
    int sem_rel_calls = 0;
    int patch_dl_calls = 0;
    int patch_start_calls = 0;
    int wm_dl_calls = 0;
    int fw_start_calls = 0;
    int delay_calls = 0;
    int alloc_count = 0;
    int free_count = 0;
    bool saw_reset_on_timeout_true = false;
    std::string last_patch;
    std::string last_wm;
} g;

static uint32_t mwx_read(struct mwx_softc *, uint32_t) { return 0; }
static uint32_t mwx_get_data_mode(struct mwx_softc *, uint32_t) { return 0; }
static uint32_t mwx_mcu_gen_dl_mode(uint8_t) { return 0; }
static void delay(int) { g.delay_calls++; }

static int loadfirmware(const char *name, u_char **buf, size_t *len) {
    g.alloc_count++;
    if (strstr(name, "patch")) {
        g.last_patch = name;
        size_t total = sizeof(mwx_patch_hdr) + sizeof(mwx_patch_sec) + 16;
        u_char *p = (u_char *)calloc(1, total);
        auto *hdr = (mwx_patch_hdr *)p;
        hdr->desc.n_region = htobe32(1);
        auto *sec = (mwx_patch_sec *)(p + sizeof(mwx_patch_hdr));
        sec->type = htobe32(PATCH_SEC_TYPE_INFO);
        sec->offs = htobe32((uint32_t)(sizeof(mwx_patch_hdr) + sizeof(mwx_patch_sec)));
        sec->info.addr = htobe32(0x900000);
        sec->info.len = htobe32(16);
        *buf = p;
        *len = total;
        return 0;
    }
    g.last_wm = name;
    size_t total = 16 + sizeof(mwx_fw_region) + sizeof(mwx_fw_trailer);
    u_char *p = (u_char *)calloc(1, total);
    auto *fwhdr = (mwx_fw_trailer *)(p + total - sizeof(mwx_fw_trailer));
    fwhdr->n_region = 1;
    auto *reg = (mwx_fw_region *)((u_char *)fwhdr - sizeof(mwx_fw_region));
    reg->addr = htole32(0x100000);
    reg->len = htole32(16);
    *buf = p;
    *len = total;
    return 0;
}

static void free(void *p, int, size_t) {
    g.free_count++;
    std::free(p);
}

static int mwx_mcu_send_msg(struct mwx_softc *, uint32_t cmd, void *data, size_t, int *seq) {
    assert(cmd == MCU_CMD_PATCH_SEM_CONTROL);
    uint32_t op = *(uint32_t *)data;
    if (op == 1)
        g.sem_get_calls++;
    else
        g.sem_rel_calls++;
    *seq = 1;
    return 0;
}

static int mwx_mcu_wait_resp_int(struct mwx_softc *, uint32_t, int, uint32_t *val, bool resetOnTimeout = true) {
    if (resetOnTimeout)
        g.saw_reset_on_timeout_true = true;
    size_t idx = g.sem_idx < g.sem_wait_rvs.size() ? g.sem_idx : g.sem_wait_rvs.size() - 1;
    int rv = g.sem_wait_rvs[idx];
    if (val)
        *val = g.sem_vals[idx];
    g.sem_idx++;
    return rv;
}

static int mwx_mcu_init_download(struct mwx_softc *, uint32_t addr, uint32_t, uint32_t) {
    if (addr == 0x900000)
        g.patch_dl_calls++;
    else
        g.wm_dl_calls++;
    return 0;
}

static int mwx_mcu_send_firmware(struct mwx_softc *, int, u_char *, size_t, size_t) { return 0; }
static int mwx_mcu_start_patch(struct mwx_softc *) { g.patch_start_calls++; return 0; }
static int mwx_mcu_start_firmware(struct mwx_softc *, uint32_t, uint32_t) { g.fw_start_calls++; return 0; }
static int mwx_poll(struct mwx_softc *, uint32_t, uint32_t, uint32_t, int) { return 0; }

int mwx_mcu_patch_sem_ctrl(struct mwx_softc *sc, int semget);

""" + load_fw_fn + "\n\n" + sem_ctrl_fn + r"""

int main() {
    mwx_softc sc;

    // 1. Contention (PATCH_NOT_DL_SEM_FAIL x3) then acquired -> uploads patch, releases sem, uploads WM
    g = State{};
    g.sem_wait_rvs = {0, 0, 0, 0, 0};
    g.sem_vals     = {0, 0, 0, 2, 3}; // FAIL x3, SUCCESS, REL_SUCCESS
    assert(mwx_load_firmware(&sc) == 0);
    assert(g.sem_get_calls == 4);
    assert(g.sem_rel_calls == 1);
    assert(g.patch_dl_calls == 1);
    assert(g.patch_start_calls == 1);
    assert(g.wm_dl_calls == 1);
    assert(g.fw_start_calls == 1);
    assert(g.alloc_count == g.free_count);
    assert(!g.saw_reset_on_timeout_true);

    // 2. Contention (x2) then PATCH_IS_DL (already downloaded by BT) -> skips patch & release, uploads WM
    g = State{};
    g.sem_wait_rvs = {0, 0, 0};
    g.sem_vals     = {0, 0, 1}; // FAIL x2, PATCH_IS_DL
    assert(mwx_load_firmware(&sc) == 0);
    assert(g.sem_get_calls == 3);
    assert(g.sem_rel_calls == 0);
    assert(g.patch_dl_calls == 0);
    assert(g.patch_start_calls == 0);
    assert(g.wm_dl_calls == 1);
    assert(g.fw_start_calls == 1);
    assert(g.alloc_count == g.free_count);

    // 3. Persistent contention exhausts 10 attempts cleanly without releasing or leaking
    g = State{};
    g.sem_wait_rvs = {0};
    g.sem_vals     = {0}; // always PATCH_NOT_DL_SEM_FAIL
    assert(mwx_load_firmware(&sc) == EAGAIN);
    assert(g.sem_get_calls == 10);
    assert(g.sem_rel_calls == 0);
    assert(g.delay_calls == 9);
    assert(g.alloc_count == g.free_count);

    // 4. ETIMEDOUT returns immediately without resetOnTimeout=true so mwx_init_hardware recovers cleanly
    g = State{};
    g.sem_wait_rvs = {ETIMEDOUT};
    g.sem_vals     = {0};
    assert(mwx_load_firmware(&sc) == ETIMEDOUT);
    assert(g.sem_get_calls == 1);
    assert(g.sem_rel_calls == 0);
    assert(!g.saw_reset_on_timeout_true);
    assert(g.alloc_count == g.free_count);

    // 5. Detaching stops retry loop immediately
    sc.sc_detaching = 1;
    g = State{};
    g.sem_wait_rvs = {0};
    g.sem_vals     = {0};
    assert(mwx_load_firmware(&sc) == EAGAIN);
    assert(g.sem_get_calls == 1);
    assert(g.delay_calls == 0);

    // 6. MT7920 selects 1a firmware blobs while reusing MT7921 path
    sc = mwx_softc{};
    sc.sc_is_mt7920 = true;
    g = State{};
    g.sem_wait_rvs = {0, 0};
    g.sem_vals     = {2, 3}; // SUCCESS, REL_SUCCESS
    assert(mwx_load_firmware(&sc) == 0);
    assert(g.last_patch == MT7920_ROM_PATCH);
    assert(g.last_wm == MT7920_FIRMWARE_WM);
    assert(g.alloc_count == g.free_count);

    std::puts("OK: firmware semaphore retry & PATCH_IS_DL tests passed");
    return 0;
}
"""

cpp = out / "test-firmware-semaphore.cpp"
exe = out / "test-firmware-semaphore"
cpp.write_text(harness)
subprocess.run(["clang++", "-std=gnu++14", "-Wall", "-Wextra", "-Wno-sign-compare", "-o", str(exe), str(cpp)], check=True)
subprocess.run([str(exe)], check=True)
