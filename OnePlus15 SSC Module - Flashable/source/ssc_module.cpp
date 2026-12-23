// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Giuliano. Codec object, negotiation and stack hook design derived from CodecInjector
// by wxxsfxyzm (GPL-3.0), https://github.com/wxxsfxyzm/CodecInjector, modified for OnePlus 15 / Android 16.
//
// Samsung Seamless Codec for OnePlus 15, firmware CPH2749_16.0.3.503(EX01) only.
// Zygisk module: adds an SSC source codec to libbluetooth_jni.so inside com.android.bluetooth.
// Every address below is valid for one build of that library, checked by its GNU build ID.
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ssc_encoder.h"
#include "zygisk.hpp"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "SSC15", __VA_ARGS__)
#define MODDIR "/data/adb/modules/ssc_oneplus15"
#define EXPORT __attribute__((visibility("default")))

namespace {

// ---- Stack types (layouts read from the phone's library) ----
struct BtHdr { uint16_t event, len, offset, layer_specific; };
struct Peer { bool edr, edr3; uint16_t mtu; };
using Read = uint32_t (*)(uint8_t*, uint32_t);
using Enqueue = bool (*)(BtHdr*, size_t, uint32_t);
struct Encoder {
    void (*init)(const Peer*, void*, Read, Enqueue);
    void (*cleanup)(); void (*reset)(); void (*flush)();
    uint64_t (*interval_ms)(); int (*max_frame)();
    void (*send_frames)(uint64_t); void (*set_queue)(size_t);
};
struct CodecTable {
    void (*destroy)(void*); void (*delete_object)(void*);
    bool (*rtp_marker)(const void*); void (*abr)(void*, uint8_t); void (*hdt)(void*, bool);
    bool (*select)(void*, const uint8_t*, bool, uint8_t*);
    bool (*peer)(void*, const uint8_t*); bool (*init)(void*);
    bool (*yes)(const void*); void (*debug)(void*, int);
};
constexpr int kIndex = 14;             // free source slot on this firmware
constexpr size_t kObject = 0x238, kInfo = 45;
// The type Android sees. This firmware's software audio route and session setup accept only LHDC types;
// any other unknown type is refused or sent to the hardware encoder.
constexpr int kReportedType = 18;
constexpr size_t kConfig = 0x38, kCapability = 0x70, kLocal = 0xa8, kSelectable = 0xe0;
constexpr size_t kOta = 0x188, kPeerCap = 0x1b5, kPeerCfg = 0x1e2;

// ---- Modes ----
struct Mode { const char* name; uint8_t flag, rate_bit, bits_bit, bits; int rate, bitrate, tick; };
constexpr Mode kModes[] = {
    {"44.1kHz/16", 0x20, 0x01, 0x01, 16, 44100, 192000, 20},
    {"48kHz/24",   0x04, 0x02, 0x02, 24, 48000, 192000, 20},
    {"96kHz/24",   0x02, 0x08, 0x02, 24, 96000, 584000, 10},
};
int wanted = 0;
constexpr uint8_t kPrefix[9] = {9, 0, 0xff, 0x75, 0, 0, 0, 3, 1};
uintptr_t base;
template <class F> F at(uintptr_t v) { return reinterpret_cast<F>(base + v); }

bool is_ssc(const uint8_t* c) { return c && !memcmp(c, kPrefix, 9); }
// The mode a configuration selects.
const Mode& mode_of(const uint8_t* c) {
    return kModes[(c[9] & 0x04) ? 1 : (c[9] & 0x02) ? 2 : 0];
}
bool offers(const uint8_t* peer, int m) {
    if (m == 2 && (peer[9] & 0x01)) return false;
    return peer[9] & kModes[m].flag;
}
// Chooses the wanted mode, or 44.1 kHz when the earbuds do not offer it.
int choose(const uint8_t* peer) {
    if (!is_ssc(peer)) return -1;
    if (offers(peer, wanted)) return wanted;
    return offers(peer, 0) ? 0 : -1;
}

// ---- Encoder ----
constexpr size_t kHeadroom = 23, kAlloc = 20000;
struct {
    ssc_encoder* enc; const Mode* mode; Read read; Enqueue enqueue;
    uint8_t pcm[SSC_ENC_FRAME_SAMPLES * 6]; int32_t wide[SSC_ENC_FRAME_SAMPLES * 2];
    size_t pending; uint32_t frame_bytes, timestamp; uint64_t last_us, credit; bool clock;
    uint32_t sent, rejected, empty;
} st;
int tick = 20;

void enc_cleanup() {
    if (st.enc) { LOG("encoder stopped: %u packets, %u rejected", st.sent, st.rejected); ssc_encoder_destroy(st.enc); }
    memset(&st, 0, sizeof(st));
}
void enc_init(const Peer* peer, void* codec, Read read, Enqueue enqueue) {
    enc_cleanup();
    if (!peer || !codec || !read || !enqueue) { LOG("encoder: missing arguments"); return; }
    const uint8_t* cfg = static_cast<uint8_t*>(codec) + kOta;
    if (!is_ssc(cfg)) { LOG("encoder: not an SSC configuration"); return; }
    const Mode& m = mode_of(cfg);
    const int bitrate = (cfg[9] & 8) || m.rate == 96000 ? m.bitrate : 128000;
    const int bytes = ssc_encoder_frame_bytes(m.rate, bitrate);
    if (bytes <= 0 || peer->mtu < bytes + 12) { LOG("encoder: MTU %d too small", peer->mtu); return; }
    st.enc = ssc_encoder_create(m.rate);
    if (!st.enc) return;
    st.mode = &m; st.read = read; st.enqueue = enqueue; st.frame_bytes = bytes; tick = m.tick;
    st.rejected = 0;
    LOG("encoder started: %s, %d bps, frame %d, MTU %d", m.name, bitrate, bytes, peer->mtu);
}
void enc_reset() { st.pending = 0; st.credit = 0; st.clock = false; }
uint64_t enc_interval() { return tick; }
int enc_max_frame() { return st.enc ? st.frame_bytes : 484; }
void enc_queue(size_t) {}
void enc_send(uint64_t now) {
    if (!st.enc) return;
    const uint64_t frame = static_cast<uint64_t>(SSC_ENC_FRAME_SAMPLES) * 1000000u;
    uint64_t elapsed = tick * 1000u;
    if (st.clock) elapsed = now >= st.last_us ? now - st.last_us : 0;
    st.clock = true; st.last_us = now;
    if (elapsed > 100000) elapsed = 100000;
    st.credit += elapsed * st.mode->rate;
    if (st.credit > 4 * frame) st.credit = 4 * frame;
    const bool wide = st.mode->bits == 24;
    const size_t need = SSC_ENC_FRAME_SAMPLES * (wide ? 6 : 4);
    while (st.credit >= frame) {
        for (int i = 0; i < 16 && st.pending < need; ++i) {
            uint32_t want = need - st.pending, got = st.read(st.pcm + st.pending, want);
            if (!got && ++st.empty % 250 == 100) LOG("no audio from the system yet (%u empty reads, %u packets)", st.empty, st.sent);
            if (!got || got > want) return;
            st.pending += got;
        }
        if (st.pending != need) return;
        auto* p = at<BtHdr* (*)(size_t)>(0xe9cdd8)(kAlloc);  // osi_malloc
        if (!p) return;
        uint8_t* data = reinterpret_cast<uint8_t*>(p + 1);
        memset(p, 0, sizeof(*p) + kHeadroom + SSC_ENC_MAX_FRAME_BYTES);
        const int bitrate = ssc_encoder_bitrate(st.mode->rate == 96000 ? 584000
                            : st.frame_bytes == 484 ? 192000 : 128000);
        int n;
        if (wide) {
            for (int i = 0; i < SSC_ENC_FRAME_SAMPLES * 2; ++i) {
                const uint8_t* s = st.pcm + 3 * i;
                st.wide[i] = static_cast<int32_t>((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24) >> 8;
            }
            n = ssc_encode_s32(st.enc, st.wide, 24, bitrate, 0, data + kHeadroom, SSC_ENC_MAX_FRAME_BYTES);
        } else {
            n = ssc_encode(st.enc, reinterpret_cast<int16_t*>(st.pcm), bitrate, 0, data + kHeadroom, SSC_ENC_MAX_FRAME_BYTES);
        }
        st.pending = 0; st.credit -= frame;
        if (n < 0) n = 0;
        p->offset = kHeadroom; p->len = n; p->layer_specific = 1;
        memcpy(data, &st.timestamp, 4);
        st.timestamp += SSC_ENC_FRAME_SAMPLES;
        if (!st.enqueue(p, 1, need)) { ++st.rejected; return; }
        if (++st.sent == 1 || st.sent % 3000 == 0) LOG("%u SSC packets queued (%u rejected)", st.sent, st.rejected);
    }
}
const Encoder kEncoder = {enc_init, enc_cleanup, enc_reset, enc_reset, enc_interval, enc_max_frame, enc_send, enc_queue};

// ---- Codec object ----
void put32(void* o, size_t off, uint32_t v) { memcpy(static_cast<uint8_t*>(o) + off, &v, 4); }
void set_audio(void* o, size_t off, const Mode& m) {
    put32(o, off, kReportedType); put32(o, off + 8, m.rate_bit); put32(o, off + 12, m.bits_bit); put32(o, off + 16, 2);
}
void set_info(void* o, size_t off, const uint8_t* src) {
    uint8_t* d = static_cast<uint8_t*>(o) + off;
    memset(d, 0, kInfo); memcpy(d, src, 10);
}
void make(uint8_t* out, uint8_t flags) { memcpy(out, kPrefix, 9); out[9] = flags; }
uint8_t local_flags() { return 0x28 | kModes[wanted].flag; }

bool obj_init(void* o) {
    uint8_t cap[10]; make(cap, local_flags());
    set_audio(o, kLocal, kModes[wanted]); set_info(o, kOta, cap);
    return true;
}
bool obj_peer(void* o, const uint8_t* peer) {
    int m = choose(peer);
    if (m < 0) return false;
    set_audio(o, kSelectable, kModes[m]); set_info(o, kPeerCap, peer);
    return true;
}
// This firmware's setCodecConfig returns true on success, unlike Android 17's status code.
bool obj_select(void* o, const uint8_t* peer, bool capability, uint8_t* out) {
    if (!is_ssc(peer)) return false;
    int m = capability ? choose(peer) : static_cast<int>(&mode_of(peer) - kModes);
    if (m < 0 || !offers(peer, m)) return false;
    uint8_t cfg[10]; make(cfg, kModes[m].flag | (peer[9] & 8));
    set_info(out, 0, cfg); set_info(o, kOta, cfg); set_info(o, kPeerCfg, peer); set_audio(o, kConfig, kModes[m]); set_audio(o, kCapability, kModes[m]);
    LOG("SSC selected: %s (earbuds offer 0x%02x, configuration 0x%02x)", kModes[m].name, peer[9], cfg[9]);
    return true;
}
void obj_destroy(void* o) { at<void (*)(void*)>(0xb6e588)(o); }
void obj_delete(void* o) { obj_destroy(o); free(o); }
bool no(const void*) { return false; }
bool yes(const void*) { return true; }
void abr(void*, uint8_t) {}
void hdt(void*, bool) {}
void debug(void*, int) {}
const CodecTable kTable = {obj_destroy, obj_delete, no, abr, hdt, obj_select, obj_peer, obj_init, yes, debug};

// ---- Hooks: each replaces the instruction after the function's landing pad ----
enum { CREATE, INDEX, VALID, INITCFG, IFACE, HEADER, STAMP, TYPE_EQ, EQUAL, BITRATE, RATE, BITS, CHANNELS, ADJUST, NAME, HOOKS };
void* orig[HOOKS];
template <class R, class... A> R call(int h, A... a) { return reinterpret_cast<R (*)(A...)>(orig[h])(a...); }

void* h_create(int index, int priority) {
    if (index != kIndex) return call<void*>(CREATE, index, priority);
    void* o = calloc(1, kObject);
    if (!o) return nullptr;
    struct { uint8_t b[24]; } name{};  // libc++ short string
    name.b[0] = 6; memcpy(name.b + 1, "SSC", 3);
    at<void (*)(void*, int, uint64_t, const void*, int)>(0xb6e428)(o, kIndex, 0x00000001030075ffULL, &name, priority);
    *static_cast<const CodecTable**>(o) = &kTable;
    obj_init(o);
    LOG("SSC codec added, mode %s", kModes[wanted].name);
    return o;
}
int h_index(const uint8_t* c) { return is_ssc(c) ? kIndex : call<int>(INDEX, c); }
bool h_valid(const uint8_t* c) { return is_ssc(c) || call<bool>(VALID, c); }
bool h_initcfg(int index, uint8_t* cfg) {
    if (index != kIndex) return call<bool>(INITCFG, index, cfg);
    memset(cfg, 0, kInfo); make(cfg, local_flags());
    return true;
}
const Encoder* h_iface(const uint8_t* c) { return is_ssc(c) ? &kEncoder : call<const Encoder*>(IFACE, c); }
bool h_header(const uint8_t* c, BtHdr* p, uint16_t n) { return is_ssc(c) || call<bool>(HEADER, c, p, n); }
bool h_stamp(const uint8_t* c, const uint8_t* d, uint32_t* t) {
    if (!is_ssc(c)) return call<bool>(STAMP, c, d, t);
    memcpy(t, d, 4); return true;
}
bool h_type_eq(const uint8_t* a, const uint8_t* b) {
    return is_ssc(a) || is_ssc(b) ? is_ssc(a) && is_ssc(b) : call<bool>(TYPE_EQ, a, b);
}
bool h_equal(const uint8_t* a, const uint8_t* b) {
    return is_ssc(a) || is_ssc(b) ? is_ssc(a) && is_ssc(b) && a[9] == b[9] : call<bool>(EQUAL, a, b);
}
int h_bitrate(const uint8_t* c) { return is_ssc(c) ? mode_of(c).bitrate : call<int>(BITRATE, c); }
int h_rate(const uint8_t* c) { return is_ssc(c) ? mode_of(c).rate : call<int>(RATE, c); }
int h_bits(const uint8_t* c) { return is_ssc(c) ? mode_of(c).bits : call<int>(BITS, c); }
int h_channels(const uint8_t* c) { return is_ssc(c) ? 2 : call<int>(CHANNELS, c); }
bool h_adjust(uint8_t* c) { return is_ssc(c) || call<bool>(ADJUST, c); }
const char* h_name(const uint8_t* c) { return is_ssc(c) ? "SSC" : call<const char*>(NAME, c); }

struct Hook { uint32_t addr, second; void* fn; };
// `second` is the expected instruction at addr + 4. CREATE is last: without it the others are inert.
const struct { int id; Hook h; } kHooks[HOOKS] = {
    {INDEX,    {0xb81e6c, 0xb8403009, (void*)h_index}},
    {VALID,    {0xb811c0, 0xb8403009, (void*)h_valid}},
    {INITCFG,  {0xb81ff8, 0x71003c1f, (void*)h_initcfg}},
    {IFACE,    {0xb81ce0, 0xb8403009, (void*)h_iface}},
    {HEADER,   {0xb81c38, 0xb8403009, (void*)h_header}},
    {STAMP,    {0xb81b90, 0xb8403009, (void*)h_stamp}},
    {TYPE_EQ,  {0xb814fc, 0xf800865e, (void*)h_type_eq}},
    {EQUAL,    {0xb816dc, 0xf800865e, (void*)h_equal}},
    {BITRATE,  {0xb818b4, 0xb8403009, (void*)h_bitrate}},
    {RATE,     {0xb8195c, 0xb8403009, (void*)h_rate}},
    {BITS,     {0xb81a04, 0xb8403009, (void*)h_bits}},
    {CHANNELS, {0xb81aac, 0xb8403009, (void*)h_channels}},
    {ADJUST,   {0xb81dc4, 0xb8403009, (void*)h_adjust}},
    {NAME,     {0xb81450, 0xb8403009, (void*)h_name}},
    {CREATE,   {0xb6e5b8, 0xf800865e, (void*)h_create}},
};
constexpr uint32_t kBtiC = 0xd503245f;
constexpr uint8_t kBuildId[16] = {0x6a,0x9e,0x63,0xb7,0x68,0xa3,0x21,0x55,0x7d,0x2c,0xff,0x92,0xc8,0xae,0x24,0xf0};

uint32_t branch(uintptr_t from, uintptr_t to) {
    return 0x14000000u | ((static_cast<uint32_t>((to - from) >> 2)) & 0x03ffffffu);
}
void sync_code(uintptr_t start, size_t size) {
    for (uintptr_t p = start & ~15ul; p < start + size; p += 16) asm volatile("dc cvau, %0" ::"r"(p));
    asm volatile("dsb ish");
    for (uintptr_t p = start & ~15ul; p < start + size; p += 16) asm volatile("ic ivau, %0" ::"r"(p));
    asm volatile("dsb ish\nisb");
}

// Near memory for the stubs, within a direct branch of the library.
uint8_t* near_page(size_t page) {
    for (uintptr_t d = 0x100000; d < 0x5000000; d += 0x40000) {
        void* p = mmap(reinterpret_cast<void*>((base - d) & ~(page - 1)), page, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return nullptr;
        const intptr_t gap = static_cast<intptr_t>(base + 0xba0000) - reinterpret_cast<intptr_t>(p);
        if (gap > -0x7000000 && gap < 0x7000000) return static_cast<uint8_t*>(p);
        munmap(p, page);
    }
    return nullptr;
}

bool install() {
    for (auto& e : kHooks) {
        const uint32_t* f = at<const uint32_t*>(e.h.addr);
        if (f[0] != kBtiC || f[1] != e.h.second) { LOG("unexpected code at %x (already hooked?), leaving Bluetooth untouched", e.h.addr); return false; }
    }
    const size_t page = sysconf(_SC_PAGESIZE);
    uint8_t* stubs = near_page(page);
    if (!stubs) { LOG("no memory near the library"); return false; }
    // Per hook: 16 bytes jumping to the replacement, 8 bytes running the original.
    for (int i = 0; i < HOOKS; ++i) {
        const Hook& h = kHooks[i].h;
        uint32_t* s = reinterpret_cast<uint32_t*>(stubs + 32 * i);
        s[0] = 0x58000051;  // ldr x17, #8
        s[1] = 0xd61f0220;  // br x17
        memcpy(s + 2, &h.fn, 8);
        s[4] = h.second;
        s[5] = branch(reinterpret_cast<uintptr_t>(s + 5), base + h.addr + 8);
        orig[kHooks[i].id] = s + 4;
    }
    sync_code(reinterpret_cast<uintptr_t>(stubs), 32 * HOOKS);
    if (mprotect(stubs, page, PROT_READ | PROT_EXEC)) { LOG("stub mprotect: %d", errno); return false; }
    // Replace whole pages with patched private copies; the library file mapping is never written.
    uintptr_t done[HOOKS]; int pages = 0;
    for (int i = 0; i < HOOKS; ++i) {
        const uintptr_t pg = (base + kHooks[i].h.addr + 4) & ~(page - 1);
        bool seen = false;
        for (int k = 0; k < pages; ++k) seen |= done[k] == pg;
        if (seen) continue;
        done[pages++] = pg;
        uint8_t* copy = static_cast<uint8_t*>(mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (copy == MAP_FAILED) return false;
        memcpy(copy, reinterpret_cast<void*>(pg), page);
        for (int k = 0; k < HOOKS; ++k) {
            const uintptr_t a = base + kHooks[k].h.addr + 4;
            if ((a & ~(page - 1)) != pg) continue;
            const uint32_t b = branch(a, reinterpret_cast<uintptr_t>(stubs + 32 * k));
            memcpy(copy + (a - pg), &b, 4);
        }
        sync_code(reinterpret_cast<uintptr_t>(copy), page);
        if (mprotect(copy, page, PROT_READ | PROT_EXEC) ||
            mremap(copy, page, page, MREMAP_MAYMOVE | MREMAP_FIXED, reinterpret_cast<void*>(pg)) == MAP_FAILED) {
            LOG("could not patch page: %d", errno);
            return false;
        }
        sync_code(pg, page);
    }
    return true;
}

int find_library(dl_phdr_info* info, size_t, void* out) {
    const char* n = info->dlpi_name;
    const size_t len = n ? strlen(n) : 0;
    constexpr char kLib[] = "/libbluetooth_jni.so";
    if (len < sizeof(kLib) - 1 || strcmp(n + len - (sizeof(kLib) - 1), kLib)) return 0;
    int result = 2;  // present, wrong build
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE) continue;
        const uint8_t* p = reinterpret_cast<const uint8_t*>(info->dlpi_addr + ph.p_vaddr);
        const uint8_t* end = p + ph.p_memsz;
        while (p + 12 <= end) {
            uint32_t h[3]; memcpy(h, p, 12);
            const uint8_t* desc = p + 12 + ((h[0] + 3) & ~3u);
            if (desc + h[1] > end) break;
            if (h[2] == 3 && h[1] == 16 && !memcmp(desc, kBuildId, 16)) result = 1;
            p = desc + ((h[1] + 3) & ~3u);
        }
    }
    if (result == 1) base = info->dlpi_addr;
    *static_cast<int*>(out) = result;
    return 1;
}

void* watch(void*) {
    for (int i = 0; i < 60000; ++i) {
        int found = 0;
        dl_iterate_phdr(find_library, &found);
        if (found == 2) { LOG("different Bluetooth library build, module inactive"); return nullptr; }
        if (found == 1) { LOG("install %s", install() ? "ok" : "failed"); return nullptr; }
        usleep(1000);
    }
    LOG("Bluetooth library did not load");
    return nullptr;
}

class SscModule : public zygisk::ModuleBase {
    zygisk::Api* api_; JNIEnv* env_; bool active_ = false;
public:
    void onLoad(zygisk::Api* api, JNIEnv* env) override { api_ = api; env_ = env; }
    void preAppSpecialize(zygisk::AppSpecializeArgs* args) override {
        const char* n = args->nice_name ? env_->GetStringUTFChars(args->nice_name, nullptr) : nullptr;
        const bool bluetooth = n && !strcmp(n, "com.android.bluetooth");
        if (n) env_->ReleaseStringUTFChars(args->nice_name, n);
        if (bluetooth) {
            int fd = api_->connectCompanion();
            uint8_t m = 0xff;
            if (fd >= 0) { if (read(fd, &m, 1) != 1) m = 0xff; close(fd); }
            if (m < 3) { wanted = m; active_ = true; } else LOG("module paused (mode %d)", m);
        }
        if (!active_) api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }
    void postAppSpecialize(const zygisk::AppSpecializeArgs*) override {
        if (!active_) return;
        pthread_t t;
        if (!pthread_create(&t, nullptr, watch, nullptr)) pthread_detach(t);
    }
    void preServerSpecialize(zygisk::ServerSpecializeArgs*) override { api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY); }
};

// Root side: gives the mode, and pauses the module after 5 Bluetooth starts within 90 seconds.
void companion(int client) {
    uint8_t m = 1;  // 48 kHz / 24-bit unless the mode file says otherwise
    int fd = open(MODDIR "/mode", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { char c = '0'; if (read(fd, &c, 1) == 1 && c >= '0' && c <= '2') m = c - '0'; close(fd); }
    int64_t starts[5]{};
    fd = open(MODDIR "/starts", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) {
        if (pread(fd, starts, sizeof(starts), 0) != sizeof(starts)) memset(starts, 0, sizeof(starts));
        timespec now{}; clock_gettime(CLOCK_BOOTTIME, &now);
        for (int i = 0; i < 4; ++i) starts[i] = starts[i + 1];
        starts[4] = now.tv_sec + 1;
        if (pwrite(fd, starts, sizeof(starts), 0) != sizeof(starts)) m = 0xff;
        close(fd);
        bool ordered = starts[0] > 0;
        for (int i = 0; i < 4; ++i) ordered &= starts[i] <= starts[i + 1];
        if (ordered && starts[4] - starts[0] < 90) {
            fd = open(MODDIR "/paused", O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
            if (fd >= 0) close(fd);
        }
    } else m = 0xff;
    if (!access(MODDIR "/paused", F_OK)) m = 0xff;
    write(client, &m, 1);
}
}  // namespace

REGISTER_ZYGISK_MODULE(SscModule)
REGISTER_ZYGISK_COMPANION(companion)

#ifdef SSC_TEST
extern "C" EXPORT int ssc_test_install(uintptr_t b, int m) { base = b; wanted = m; return install(); }
#endif
