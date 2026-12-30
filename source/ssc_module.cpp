// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Giuliano. Codec object, negotiation and stack hook design derived from CodecInjector
// by wxxsfxyzm (GPL-3.0), https://github.com/wxxsfxyzm/CodecInjector, modified for OnePlus 15 / Android 16 and 17.
//
// Samsung Seamless Codec for OnePlus 15. Tested firmware: 16.0.3.503, 17.0.1.203 and 17.0.2.301.
// Zygisk module: adds an SSC source codec to libbluetooth_jni.so inside com.android.bluetooth.
// Every address below is valid for one build of that library, selected by its GNU build ID. Other libraries are
// looked up by name and compared with these (finder.cpp).
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include "ssc_encoder.h"
#include "finder.h"
#include "fingerprints.h"
#include "zygisk.hpp"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "SSC15", __VA_ARGS__)
#define BOOT_ID "/proc/sys/kernel/random/boot_id"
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
// Virtual functions of a codec object. Android 16: select returns true on success. Android 17: a status, 0 on success.
struct CodecTable16 {
    void (*destroy)(void*); void (*delete_object)(void*);
    bool (*rtp_marker)(const void*); void (*abr)(void*, uint8_t); void (*hdt)(void*, bool);
    bool (*select)(void*, const uint8_t*, bool, uint8_t*);
    bool (*peer)(void*, const uint8_t*); bool (*init)(void*);
    bool (*yes)(const void*); void (*debug)(void*, int);
};
struct CodecTable17 {
    void (*destroy)(void*); void (*delete_object)(void*);
    int (*bitrate)(const void*); bool (*rtp_marker)(const void*); bool (*hardware_provider)(const void*);
    void (*abr)(void*, uint8_t); void (*hdt)(void*, bool); void (*lossless)(void*, bool);
    uint8_t (*select)(void*, const uint8_t*, bool, uint8_t*);
    bool (*peer)(void*, const uint8_t*); bool (*init)(void*); void (*debug)(void*, int);
};
constexpr int kIndex = 14;             // free source slot on this firmware
constexpr size_t kInfo = 45;
// The type Android sees. This firmware's software audio route and session setup accept only LHDC types;
// any other unknown type is refused or sent to the hardware encoder.
constexpr int kReportedType = 18;
// Field offsets of the codec object.
struct Layout { size_t object, config, capability, local, selectable, ota, peer_cap, peer_cfg; };
constexpr Layout kLayout16 = {0x238, 0x38, 0x70, 0xa8, 0xe0, 0x188, 0x1b5, 0x1e2};
constexpr Layout kLayout17 = {0x270, 0x38, 0x78, 0xb8, 0xf8, 0x1b8, 0x1e5, 0x212};
struct Build;
const Build* build;      // the running library, set once before anything else runs
Layout at_;              // its object layout
uintptr_t malloc_at, construct_at, destroy_at;

// ---- Modes ----
// bitrates: Samsung's steps for a good, busy and very busy link. tick: whole milliseconds of one frame, so that a
// timer tick normally carries exactly one packet.
struct Mode { const char* name; uint8_t flag, rate_bit, bits_bit, bits; int rate, bitrates[3], tick; };
constexpr int kModeCount = 4;
constexpr Mode kModes[kModeCount] = {
    {"44.1kHz/16", 0x20, 0x01, 0x01, 16, 44100, {192000, 128000, 88000}, 19},
    {"48kHz/24",   0x04, 0x02, 0x02, 24, 48000, {192000, 128000, 88000}, 18},
    {"96kHz/24",   0x02, 0x08, 0x02, 24, 96000, {584000, 291000, 152000}, 9},
    {"48kHz/16",   0x10, 0x02, 0x01, 16, 48000, {192000, 128000, 88000}, 18},
};
int wanted = 0;   // mode to use: the module's setting, or a later choice in Developer options
int current = -1;  // mode of the latest configuration
constexpr uint8_t kPrefix[9] = {9, 0, 0xff, 0x75, 0, 0, 0, 3, 1};
uintptr_t base;
template <class F> F at(uintptr_t v) { return reinterpret_cast<F>(base + v); }

// Length and type first: other codecs may pass shorter elements.
bool is_ssc(const uint8_t* c) { return c && c[0] == 9 && c[2] == 0xff && !memcmp(c, kPrefix, 9); }
// The mode a configuration selects.
const Mode& mode_of(const uint8_t* c) {
    return kModes[(c[9] & 0x04) ? 1 : (c[9] & 0x02) ? 2 : (c[9] & 0x10) ? 3 : 0];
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
constexpr size_t kHeadroom = 23, kTail = 64;
// Bitrate steps. The stack holds about six packets before its transmit queue starts to grow, so a queue that is not
// empty at a tick already means the link is behind. The way back up takes longer each time it fails.
constexpr int kGraceMs = 1000, kBusyMs = 50, kSevereMs = 30, kWaitMs = 4000, kMaxWaitMs = 32000, kRelapseMs = 10000,
              kSettleMs = 150,  // after a step down, before judging the next one
              kFullMs = 70;     // queued audio that skips the settling time
constexpr size_t kSevereQueue = 4;
struct Ladder {
    int top, level, grace, busy, severe, clean, wait, since_up;
    void start(int first) { *this = {first, first, 0, 0, 0, 0, kWaitMs, kRelapseMs}; }
    void pause() { grace = busy = severe = clean = 0; }  // a new stream: keeps the level
    // One report of the transmit queue per tick. Returns true when the level changed.
    bool report(size_t queue, int ms) {
        if (grace < kGraceMs) { grace += ms; return false; }
        if (since_up < kRelapseMs) since_up += ms;
        busy = queue ? busy + ms : 0;
        severe = queue >= kSevereQueue || severe < 0 ? severe + ms : 0;
        clean = queue ? 0 : clean + ms;
        const int target = severe >= kSevereMs || (queue >= kSevereQueue && queue * ms >= kFullMs) ? 2 : busy >= kBusyMs ? 1 : 0;
        if (target > level) {
            if (since_up < kRelapseMs) wait = wait * 2 < kMaxWaitMs ? wait * 2 : kMaxWaitMs;
            else if (level == top) wait = kWaitMs;
            since_up = kRelapseMs;
            level = target; busy = clean = 0; severe = -kSettleMs;
            return true;
        }
        if (level > top && clean >= wait) { --level; clean = since_up = 0; return true; }
        return false;
    }
};
struct {
    ssc_encoder* enc; const Mode* mode; Read read; Enqueue enqueue;
    uint8_t pcm[SSC_ENC_FRAME_SAMPLES * 6]; int32_t wide[SSC_ENC_FRAME_SAMPLES * 2];
    size_t pending; uint32_t frame_bytes, timestamp; uint64_t last_us, credit; bool clock;
    uint32_t sent, rejected, empty, lowered; Ladder ladder;
} st;
int tick = 18;

void enc_cleanup() {
    if (st.enc) { LOG("encoder stopped: %u packets, %u rejected, bitrate lowered %u times", st.sent, st.rejected, st.lowered); ssc_encoder_destroy(st.enc); }
    memset(&st, 0, sizeof(st));
}
void enc_init(const Peer* peer, void* codec, Read read, Enqueue enqueue) {
    enc_cleanup();
    if (!peer || !codec || !read || !enqueue) { LOG("encoder: missing arguments"); return; }
    const uint8_t* cfg = static_cast<uint8_t*>(codec) + at_.ota;
    if (!is_ssc(cfg)) { LOG("encoder: not an SSC configuration"); return; }
    const Mode& m = mode_of(cfg);
    const int first = (cfg[9] & 8) || m.rate == 96000 ? 0 : 1, bitrate = m.bitrates[first];
    const int bytes = ssc_encoder_frame_bytes(m.rate, bitrate);
    if (bytes <= 0 || peer->mtu < bytes + 12) { LOG("encoder: MTU %d too small", peer->mtu); return; }
    st.enc = ssc_encoder_create(m.rate);
    if (!st.enc) return;
    st.mode = &m; st.read = read; st.enqueue = enqueue; st.frame_bytes = bytes; tick = m.tick;
    st.ladder.start(first);
    LOG("encoder started: %s, %d bps, frame %d, MTU %d", m.name, bitrate, bytes, peer->mtu);
}
void enc_reset() { st.pending = 0; st.credit = 0; st.clock = false; st.ladder.pause(); }
uint64_t enc_interval() { return tick; }
int enc_max_frame() { return st.enc ? st.frame_bytes : 484; }
void enc_queue(size_t queue) {  // called at every tick, before enc_send
    if (!st.enc) return;
    const int before = st.ladder.level;
    if (!st.ladder.report(queue, tick)) return;
    const int now = st.ladder.level;
    if (now > before) ++st.lowered;
    LOG("bitrate %d -> %d bps (%s, queue %u)", st.mode->bitrates[before], st.mode->bitrates[now],
        now > before ? "link busy" : "link recovered", static_cast<unsigned>(queue));
}
void enc_send(uint64_t now) {
    if (!st.enc) return;
    const uint64_t frame = static_cast<uint64_t>(SSC_ENC_FRAME_SAMPLES) * 1000000u;
    uint64_t elapsed = tick * 1000u;
    if (st.clock) elapsed = now >= st.last_us ? now - st.last_us : 0;
    else st.credit = frame / 2;  // half a frame ahead, so that timer jitter never skips or doubles a packet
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
        auto* p = at<BtHdr* (*)(size_t)>(malloc_at)(sizeof(BtHdr) + kHeadroom + st.frame_bytes + kTail);  // osi_malloc
        if (!p) return;
        uint8_t* data = reinterpret_cast<uint8_t*>(p + 1);
        memset(p, 0, sizeof(*p) + kHeadroom + st.frame_bytes + kTail);
        const int bitrate = st.mode->bitrates[st.ladder.level];
        int n;
        if (wide) {
            for (int i = 0; i < SSC_ENC_FRAME_SAMPLES * 2; ++i) {
                const uint8_t* s = st.pcm + 3 * i;
                st.wide[i] = static_cast<int32_t>((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24) >> 8;
            }
            n = ssc_encode_s32(st.enc, st.wide, 24, bitrate, 0, data + kHeadroom, st.frame_bytes);
        } else {
            n = ssc_encode(st.enc, reinterpret_cast<int16_t*>(st.pcm), bitrate, 0, data + kHeadroom, st.frame_bytes);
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
void set_audio(void* o, size_t off, uint32_t rates, uint32_t bits) {
    put32(o, off, kReportedType); put32(o, off + 8, rates); put32(o, off + 12, bits); put32(o, off + 16, 2);
}
void set_audio(void* o, size_t off, const Mode& m) { set_audio(o, off, m.rate_bit, m.bits_bit); }
// Everything a set of flags offers, so that Developer options can list it.
void set_offers(void* o, size_t off, const uint8_t* info) {
    uint32_t rates = 0, bits = 0;
    for (int m = 0; m < kModeCount; ++m) if (offers(info, m)) { rates |= kModes[m].rate_bit; bits |= kModes[m].bits_bit; }
    set_audio(o, off, rates, bits);
}
void set_info(void* o, size_t off, const uint8_t* src) {
    uint8_t* d = static_cast<uint8_t*>(o) + off;
    memset(d, 0, kInfo); memcpy(d, src, 10);
}
void make(uint8_t* out, uint8_t flags) { memcpy(out, kPrefix, 9); out[9] = flags; }
uint8_t local_flags() { return 0x28 | kModes[wanted].flag; }

bool obj_init(void* o) {
    uint8_t cap[10]; make(cap, local_flags());
    uint8_t all[10]; make(all, 0x3e);
    set_offers(o, at_.local, all); set_info(o, at_.ota, cap);
    return true;
}
bool obj_peer(void* o, const uint8_t* peer) {
    if (choose(peer) < 0) return false;
    set_offers(o, at_.selectable, peer); set_info(o, at_.peer_cap, peer);
    return true;
}
bool obj_select(void* o, const uint8_t* peer, bool capability, uint8_t* out) {
    if (!is_ssc(peer)) return false;
    int m = capability ? choose(peer) : static_cast<int>(&mode_of(peer) - kModes);
    if (m < 0 || !offers(peer, m)) return false;
    uint8_t cfg[10]; make(cfg, kModes[m].flag | (peer[9] & 8));
    set_info(out, 0, cfg); set_info(o, at_.ota, cfg); set_info(o, at_.peer_cfg, peer); set_audio(o, at_.config, kModes[m]); set_audio(o, at_.capability, kModes[m]);
    current = m;
    LOG("SSC selected: %s (earbuds offer 0x%02x, configuration 0x%02x)", kModes[m].name, peer[9], cfg[9]);
    return true;
}
void obj_destroy(void* o) { at<void (*)(void*)>(destroy_at)(o); }
void obj_delete(void* o) { obj_destroy(o); free(o); }
// The A2DP status for "not supported".
uint8_t obj_select17(void* o, const uint8_t* peer, bool capability, uint8_t* out) {
    return obj_select(o, peer, capability, out) ? 0 : 0xc3;
}
int obj_bitrate(const void* o) {
    const uint8_t* cfg = static_cast<const uint8_t*>(o) + at_.ota;
    return is_ssc(cfg) ? mode_of(cfg).bitrates[0] : 0;
}
bool no(const void*) { return false; }
bool yes(const void*) { return true; }
void abr(void*, uint8_t) {}
void hdt(void*, bool) {}
void debug(void*, int) {}
const CodecTable16 kTable16 = {obj_destroy, obj_delete, no, abr, hdt, obj_select, obj_peer, obj_init, yes, debug};
const CodecTable17 kTable17 = {obj_destroy, obj_delete, obj_bitrate, no, no, abr, hdt, hdt, obj_select17, obj_peer, obj_init, debug};
const void* table;

// ---- Hooks ----
enum { CREATE, INDEX, VALID, INITCFG, IFACE, HEADER, STAMP, TYPE_EQ, EQUAL, BITRATE, RATE, BITS, CHANNELS, ADJUST, NAME, SUPPORTED, USER, SINK, USERCFG, HOOKS };
void* orig[HOOKS];
template <class R, class... A> R call(int h, A... a) { return reinterpret_cast<R (*)(A...)>(orig[h])(a...); }

void* new_codec(int priority) {
    void* o = calloc(1, at_.object);
    if (!o) return nullptr;
    struct { uint8_t b[24]; } name{};  // libc++ short string
    name.b[0] = 6; memcpy(name.b + 1, "SSC", 3);
    at<void (*)(void*, int, uint64_t, const void*, int)>(construct_at)(o, kIndex, 0x00000001030075ffULL, &name, priority);
    *static_cast<const void**>(o) = table;
    obj_init(o);
    LOG("SSC codec added, mode %s", kModes[wanted].name);
    return o;
}
void* h_create(int index, int priority) {
    return index == kIndex ? new_codec(priority) : call<void*>(CREATE, index, priority);
}
// Android 17: OnePlus's factory for the slots the stock one does not know. The caller runs init and lists the codec.
void h_create17(int index, void** out, int priority) {
    if (index == kIndex) *out = new_codec(priority); else call<void>(CREATE, index, out, priority);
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
int h_bitrate(const uint8_t* c) { return is_ssc(c) ? mode_of(c).bitrates[0] : call<int>(BITRATE, c); }
int h_rate(const uint8_t* c) { return is_ssc(c) ? mode_of(c).rate : call<int>(RATE, c); }
int h_bits(const uint8_t* c) { return is_ssc(c) ? mode_of(c).bits : call<int>(BITS, c); }
int h_channels(const uint8_t* c) { return is_ssc(c) ? 2 : call<int>(CHANNELS, c); }
bool h_adjust(uint8_t* c) { return is_ssc(c) || call<bool>(ADJUST, c); }
// Asked only when the earbuds start the connection and choose the configuration. Returns an A2DP status, 0 for yes.
uint8_t h_supported(const uint8_t* c) {
    if (!is_ssc(c)) return call<uint8_t>(SUPPORTED, c);
    const uint8_t rate = c[9] & 0x37;  // a configuration names exactly one rate
    const bool ok = rate == 0x20 || rate == 0x10 || rate == 0x04 || rate == 0x02;
    LOG("earbuds request configuration 0x%02x: %s", c[9], ok ? "accepted" : "not supported");
    return ok ? 0 : 0xc3;
}

// ---- Developer options ----
// Android knows SSC as LHDC, so a choice made there names the real LHDC codec, which the earbuds do not have. For such a
// request only, the endpoint search falls back to SSC, and the choice then goes to the SSC codec object.
bool searching;
bool h_user(void* co, const void* address, const uint32_t* user, bool* restart) {
    searching = user[0] == kReportedType;
    const bool ok = call<bool>(USER, co, address, user, restart);
    searching = false;
    return ok;
}
void* h_sink(void* cache, void* peer, int index, uint8_t protection) {
    void* sink = call<void*>(SINK, cache, peer, index, protection);
    if (searching && index == kReportedType && !sink) sink = call<void*>(SINK, cache, peer, kIndex, protection);
    searching = false;  // the first search belongs to the request, later ones to the normal codec selection
    return sink;
}
// Android sends one changed value together with the old other one, which can name a pair that SSC does not have.
// The changed value then decides.
int resolve(const uint8_t* peer, uint32_t rates, uint32_t bits) {
    const int now = current >= 0 && offers(peer, current) ? current : choose(peer);
    if (now < 0) return -1;
    const bool same_rate = !rates || (rates & kModes[now].rate_bit), same_bits = !bits || (bits & kModes[now].bits_bit);
    if (same_rate && same_bits) return now;
    constexpr int kOrder[kModeCount] = {1, 3, 2, 0};  // 48 kHz first
    for (int m : kOrder) if (offers(peer, m) && (!rates || (rates & kModes[m].rate_bit)) && (!bits || (bits & kModes[m].bits_bit))) return m;
    for (int m : kOrder) if (offers(peer, m) && (same_rate ? bits & kModes[m].bits_bit : rates & kModes[m].rate_bit)) return m;
    return now;
}
bool h_usercfg(void* codecs, const uint32_t* user, const void* params, const uint8_t* peer, uint8_t* result, bool* input,
               bool* output, bool* updated) {
    int m;
    if (user[0] != kReportedType || !is_ssc(peer) || (m = resolve(peer, user[2], user[3])) < 0)
        return call<bool>(USERCFG, codecs, user, params, peer, result, input, output, updated);
    alignas(8) uint32_t copy[16]{};
    memcpy(copy, user, at_.capability - at_.config);  // the size of the structure on this firmware
    copy[0] = kIndex; copy[2] = kModes[m].rate_bit; copy[3] = kModes[m].bits_bit; copy[4] = 2;
    const int before = wanted;
    wanted = m;
    const bool ok = call<bool>(USERCFG, codecs, copy, params, peer, result, input, output, updated);
    if (!ok) wanted = before;
    LOG("Android asks for rate 0x%x, bits 0x%x: %s %s", user[2], user[3], kModes[m].name, ok ? "accepted" : "refused");
    return ok;
}
const char* h_name(const uint8_t* c) { return is_ssc(c) ? "SSC" : call<const char*>(NAME, c); }

struct Hook { int id; uint32_t addr, first, second; void* fn; };
constexpr uint32_t kBti = 0xd503245f, kPac = 0xd503233f;
// The first two instructions of every function are checked before anything is changed.
// CREATE is last: without it the others are inert.
const Hook kHooks16[] = {
    {INDEX,    0xb81e6c, kBti, 0xb8403009, (void*)h_index},
    {VALID,    0xb811c0, kBti, 0xb8403009, (void*)h_valid},
    {INITCFG,  0xb81ff8, kBti, 0x71003c1f, (void*)h_initcfg},
    {IFACE,    0xb81ce0, kBti, 0xb8403009, (void*)h_iface},
    {HEADER,   0xb81c38, kBti, 0xb8403009, (void*)h_header},
    {STAMP,    0xb81b90, kBti, 0xb8403009, (void*)h_stamp},
    {TYPE_EQ,  0xb814fc, kBti, 0xf800865e, (void*)h_type_eq},
    {EQUAL,    0xb816dc, kBti, 0xf800865e, (void*)h_equal},
    {BITRATE,  0xb818b4, kBti, 0xb8403009, (void*)h_bitrate},
    {RATE,     0xb8195c, kBti, 0xb8403009, (void*)h_rate},
    {BITS,     0xb81a04, kBti, 0xb8403009, (void*)h_bits},
    {CHANNELS, 0xb81aac, kBti, 0xb8403009, (void*)h_channels},
    {ADJUST,   0xb81dc4, kBti, 0xb8403009, (void*)h_adjust},
    {NAME,     0xb81450, kBti, 0xb8403009, (void*)h_name},
    {SUPPORTED,0xb812bc, kBti, 0xb8403009, (void*)h_supported},
    {CREATE,   0xb6e5b8, kBti, 0xf800865e, (void*)h_create},
    {USER,     0x9756f8, kBti, 0xf800865e, (void*)h_user},
    {SINK,     0x97cd18, kBti, 0xf800865e, (void*)h_sink},
    {USERCFG,  0xb7159c, kBti, 0xf800865e, (void*)h_usercfg},
};
// Android 17 merged several vendor functions into the general ones, gave the codec object its own bitrate function
// and asks setCodecOtaConfig alone when the earbuds choose the configuration (no BITRATE or SUPPORTED).
const Hook kHooks17[] = {
    {INDEX,    0xaa08d8, kPac, 0xf800865e, (void*)h_index},
    {VALID,    0xa9ff14, kPac, 0xf800865e, (void*)h_valid},
    {INITCFG,  0xaa0a1c, kBti, 0x2a0003e8, (void*)h_initcfg},
    {IFACE,    0xaa0590, kPac, 0xf800865e, (void*)h_iface},
    {HEADER,   0xaa0424, kPac, 0xf800865e, (void*)h_header},
    {STAMP,    0x99c394, kPac, 0xf800865e, (void*)h_stamp},
    {TYPE_EQ,  0xaa01b8, kPac, 0xf800865e, (void*)h_type_eq},
    {EQUAL,    0x997f60, kPac, 0xf800865e, (void*)h_equal},
    {RATE,     0x99bc38, kPac, 0xf800865e, (void*)h_rate},
    {BITS,     0x99be80, kPac, 0xf800865e, (void*)h_bits},
    {CHANNELS, 0x99c094, kPac, 0xf800865e, (void*)h_channels},
    {ADJUST,   0xaa076c, kPac, 0xf800865e, (void*)h_adjust},
    {NAME,     0x99b16c, kBti, 0x39400009, (void*)h_name},
    {CREATE,   0x731844, kPac, 0xf800865e, (void*)h_create17},
    {USER,     0x7abd60, kPac, 0xf800865e, (void*)h_user},
    {SINK,     0x7b0400, kPac, 0xf800865e, (void*)h_sink},
    {USERCFG,  0x99a304, kPac, 0xf800865e, (void*)h_usercfg},
};
// The same functions as in 17.0.1.203, instruction for instruction, at new addresses.
const Hook kHooks17b[] = {
    {INDEX,    0xaa2a04, kPac, 0xf800865e, (void*)h_index},
    {VALID,    0xaa2040, kPac, 0xf800865e, (void*)h_valid},
    {INITCFG,  0xaa2b48, kBti, 0x2a0003e8, (void*)h_initcfg},
    {IFACE,    0xaa26bc, kPac, 0xf800865e, (void*)h_iface},
    {HEADER,   0xaa2550, kPac, 0xf800865e, (void*)h_header},
    {STAMP,    0x99e4ac, kPac, 0xf800865e, (void*)h_stamp},
    {TYPE_EQ,  0xaa22e4, kPac, 0xf800865e, (void*)h_type_eq},
    {EQUAL,    0x99a078, kPac, 0xf800865e, (void*)h_equal},
    {RATE,     0x99dd50, kPac, 0xf800865e, (void*)h_rate},
    {BITS,     0x99df98, kPac, 0xf800865e, (void*)h_bits},
    {CHANNELS, 0x99e1ac, kPac, 0xf800865e, (void*)h_channels},
    {ADJUST,   0xaa2898, kPac, 0xf800865e, (void*)h_adjust},
    {NAME,     0x99d284, kBti, 0x39400009, (void*)h_name},
    {CREATE,   0x732fdc, kPac, 0xf800865e, (void*)h_create17},
    {USER,     0x7ade54, kPac, 0xf800865e, (void*)h_user},
    {SINK,     0x7b24f4, kPac, 0xf800865e, (void*)h_sink},
    {USERCFG,  0x99c41c, kPac, 0xf800865e, (void*)h_usercfg},
};
struct Build {
    const char* firmware; uint8_t id[16]; uintptr_t malloc_at, construct_at, destroy_at;
    const Layout* layout; const void* table; const Hook* hooks; int count;
};
const Build kBuilds[] = {
    {"16.0.3.503", {0x6a,0x9e,0x63,0xb7,0x68,0xa3,0x21,0x55,0x7d,0x2c,0xff,0x92,0xc8,0xae,0x24,0xf0},
     0xe9cdd8, 0xb6e428, 0xb6e588, &kLayout16, &kTable16, kHooks16, sizeof(kHooks16) / sizeof(Hook)},
    {"17.0.1.203", {0xbd,0x31,0xf1,0xd7,0xb0,0x73,0x5d,0xfa,0xf9,0xac,0x22,0xbe,0x2e,0x16,0x68,0x86},
     0xf7524c, 0x9977d4, 0x9978f4, &kLayout17, &kTable17, kHooks17, sizeof(kHooks17) / sizeof(Hook)},
    {"17.0.2.301", {0x8e,0x51,0xbb,0x20,0x8f,0xa7,0x35,0xfc,0x59,0x71,0x20,0xd6,0xd2,0x4e,0x25,0x9e},
     0xf773fc, 0x9998ec, 0x999a0c, &kLayout17, &kTable17, kHooks17b, sizeof(kHooks17b) / sizeof(Hook)},
};
// A library that is not in the list, but whose functions the root helper found and checked. Family k is build k.
Found found;
Hook found_hooks[kMaxHooks];
Build found_build;
static_assert(kFamilyCount == 2 && kFamilies[0].hooks == sizeof(kHooks16) / sizeof(Hook) && kFamilies[1].hooks == sizeof(kHooks17) / sizeof(Hook));
const Build* use_found(const uint8_t* id) {
    if (found.match != MATCH_OK || found.family >= kFamilyCount || memcmp(id, found.id, 16)) return nullptr;
    found_build = kBuilds[found.family];
    for (int i = 0; i < found_build.count; ++i) { found_hooks[i] = found_build.hooks[i]; found_hooks[i].addr = found.addr[i]; }
    memcpy(found_build.id, id, 16);
    found_build.hooks = found_hooks;
    found_build.malloc_at = found.malloc_at; found_build.construct_at = found.construct_at; found_build.destroy_at = found.destroy_at;
    return &found_build;
}
const Build* known(const uint8_t* id) {
    for (auto& b : kBuilds) if (!memcmp(id, b.id, 16)) return &b;
    return nullptr;
}
void use(const Build& b) {
    build = &b; at_ = *b.layout; table = b.table;
    malloc_at = b.malloc_at; construct_at = b.construct_at; destroy_at = b.destroy_at;
}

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
        const intptr_t gap = static_cast<intptr_t>(base + 0x9a0000) - reinterpret_cast<intptr_t>(p);
        if (gap > -0x7000000 && gap < 0x7000000) return static_cast<uint8_t*>(p);
        munmap(p, page);
    }
    return nullptr;
}

bool install() {
    const Hook* hooks = build->hooks;
    const int count = build->count;
    for (int i = 0; i < count; ++i) {
        const uint32_t* f = at<const uint32_t*>(hooks[i].addr);
        if (f[0] != hooks[i].first || f[1] != hooks[i].second) { LOG("unexpected code at %x (already hooked?), leaving Bluetooth untouched", hooks[i].addr); return false; }
    }
    const size_t page = sysconf(_SC_PAGESIZE);
    uint8_t* stubs = near_page(page);
    if (!stubs) { LOG("no memory near the library"); return false; }
    // The first instruction is replaced: it signs the return address or marks a landing pad, so it has to run only on
    // the way to the original. The patched pages are not guarded, so indirect calls may land on the branch.
    // Per hook: 16 bytes jumping to the replacement, 8 bytes running the original.
    for (int i = 0; i < count; ++i) {
        const Hook& h = hooks[i];
        uint32_t* s = reinterpret_cast<uint32_t*>(stubs + 32 * i);
        s[0] = 0x58000051;  // ldr x17, #8
        s[1] = 0xd61f0220;  // br x17
        memcpy(s + 2, &h.fn, 8);
        s[4] = h.first;
        s[5] = branch(reinterpret_cast<uintptr_t>(s + 5), base + h.addr + 4);
        orig[h.id] = s + 4;
    }
    sync_code(reinterpret_cast<uintptr_t>(stubs), 32 * count);
    if (mprotect(stubs, page, PROT_READ | PROT_EXEC)) { LOG("stub mprotect: %d", errno); return false; }
    // Replace whole pages with patched private copies; the library file mapping is never written.
    uintptr_t done[HOOKS]; int pages = 0;
    for (int i = 0; i < count; ++i) {
        const uintptr_t pg = (base + hooks[i].addr) & ~(page - 1);
        bool seen = false;
        for (int k = 0; k < pages; ++k) seen |= done[k] == pg;
        if (seen) continue;
        done[pages++] = pg;
        uint8_t* copy = static_cast<uint8_t*>(mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (copy == MAP_FAILED) return false;
        memcpy(copy, reinterpret_cast<void*>(pg), page);
        for (int k = 0; k < count; ++k) {
            const uintptr_t a = base + hooks[k].addr;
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
            if (h[2] == 3 && h[1] == 16) {
                const Build* b = known(desc);
                if (!b) b = use_found(desc);
                if (b) { use(*b); result = 1; }
            }
            p = desc + ((h[1] + 3) & ~3u);
        }
    }
    if (result == 1) base = info->dlpi_addr;
    *static_cast<int*>(out) = result;
    return 1;
}

// Bluetooth's library is opened by the app's main thread, through libnativeloader. Hooking that one call means the module
// needs no thread of its own: Zygisk still changes the module's memory after postAppSpecialize, and code running
// meanwhile crashes. It also means the library is patched before Bluetooth runs anything in it.
using OpenFn = void* (*)(const char*, int, const void*);
OpenFn real_open;
int installed;

void* open_library(const char* path, int flags, const void* info) {
    constexpr char kLib[] = "libbluetooth_jni.so";
    const size_t len = path ? strlen(path) : 0;
    // A tail call keeps the caller's return address, which the linker uses to choose a namespace.
    if (len < sizeof(kLib) - 1 || strcmp(path + len - (sizeof(kLib) - 1), kLib))
        [[clang::musttail]] return real_open(path, flags, info);
    void* handle = real_open(path, flags, info);
    if (!handle || __atomic_exchange_n(&installed, 1, __ATOMIC_ACQ_REL)) return handle;
    const int saved = errno;
    int found = 0;
    dl_iterate_phdr(find_library, &found);
    if (found == 1) LOG("firmware %s%s, install %s", build == &found_build ? "like " : "", build->firmware, install() ? "ok" : "failed");
    else LOG("%s, module inactive", found ? "this Bluetooth library is not supported" : "Bluetooth library not found");
    errno = saved;
    return handle;
}

// Reads one line of /proc/self/maps: "start-end perms offset major:minor inode   path".
bool parse_map(const char* line, const char* name, dev_t* dev, ino_t* inode) {
    const size_t len = strlen(line), n = strlen(name);
    if (len <= n || strcmp(line + len - n, name) || line[len - n - 1] != '/') return false;
    const char* p = line;
    for (int i = 0; i < 3; ++i) { p = strchr(p, ' '); if (!p) return false; ++p; }
    char* end;
    const unsigned long major = strtoul(p, &end, 16);
    if (*end != ':') return false;
    const unsigned long minor = strtoul(end + 1, &end, 16);
    if (*end != ' ') return false;
    *dev = makedev(major, minor);
    *inode = strtoul(end, nullptr, 10);
    return *inode != 0;
}

bool find_file(const char* name, dev_t* dev, ino_t* inode) {
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char text[2048]; size_t have = 0; bool found = false;
    while (!found) {
        const ssize_t n = read(fd, text + have, sizeof(text) - 1 - have);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        have += n; text[have] = 0;
        char* line = text;
        while (char* nl = strchr(line, '\n')) {
            *nl = 0;
            if ((found = parse_map(line, name, dev, inode))) break;
            line = nl + 1;
        }
        have = strlen(line);
        memmove(text, line, have);
        if (have == sizeof(text) - 1) have = 0;  // no line is this long
    }
    close(fd);
    return found;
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
            if (fd >= 0) {
                if (read(fd, &m, 1) != 1) m = 0xff;
                size_t have = 0;
                while (have < sizeof(found)) {
                    const ssize_t n = read(fd, reinterpret_cast<uint8_t*>(&found) + have, sizeof(found) - have);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) break;
                    have += n;
                }
                if (have != sizeof(found)) found.match = MATCH_NONE;
                close(fd);
            }
            if (m < kModeCount) { wanted = m; active_ = true; } else LOG("module paused (mode %d)", m);
        }
        if (active_) {
            dev_t dev; ino_t inode;
            active_ = find_file("libnativeloader.so", &dev, &inode);
            if (active_) {
                api_->pltHookRegister(dev, inode, "android_dlopen_ext", reinterpret_cast<void*>(open_library), reinterpret_cast<void**>(&real_open));
                const bool committed = api_->pltHookCommit();
                LOG("mode %d, library hook %s", wanted, committed && real_open ? "ok" : "failed");
                if (real_open) return;  // hooked, so the module has to stay loaded whatever the result says
                active_ = false;
            } else LOG("libnativeloader not found, module inactive");
        }
        api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }
    void preServerSpecialize(zygisk::ServerSpecializeArgs*) override { api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY); }
};

// Root side: gives the mode, and pauses the module after 5 Bluetooth starts within 90 seconds of one boot.
constexpr char kLibrary[] = "/system/lib64/libbluetooth_jni.so";
void save(const char* path, const void* data, size_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    write(fd, data, size);
    close(fd);
}
// Runs as root, outside Bluetooth. Looks up an unknown library once and remembers the answer until the library changes.
void look_up(Found* out) {
    memset(out, 0, sizeof(*out));
    int fd = open(kLibrary, O_RDONLY | O_CLOEXEC);
    struct stat st{};
    void* map = fd >= 0 && !fstat(fd, &st) && st.st_size > 0 ? mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    char text[64]; int n;
    const Library lib{static_cast<const uint8_t*>(map), static_cast<size_t>(st.st_size)};
    if (map == MAP_FAILED) out->reason = WHY_ELF;
    else if (!read_build_id(lib, out->id)) out->reason = WHY_NO_ID;
    if (out->reason) n = snprintf(text, sizeof(text), "unsupported %d\n", out->reason);
    else if (const Build* b = known(out->id)) n = snprintf(text, sizeof(text), "known %s\n", b->firmware);
    else {
        Found saved;
        fd = open(MODDIR "/library", O_RDONLY | O_CLOEXEC);
        const bool same = fd >= 0 && read(fd, &saved, sizeof(saved)) == sizeof(saved) && !memcmp(saved.id, out->id, 16);
        if (fd >= 0) close(fd);
        if (same) *out = saved;
        else { find_functions(lib, out); save(MODDIR "/library", out, sizeof(*out)); }
        if (out->match == MATCH_OK) n = snprintf(text, sizeof(text), "like %s\n", kBuilds[out->family].firmware);
        else n = snprintf(text, sizeof(text), "unsupported %d\n", out->reason);
        LOG("new Bluetooth library: %s", text);
    }
    if (map != MAP_FAILED) munmap(map, st.st_size);
    save(MODDIR "/firmware", text, n);
}

void companion(int client) {
    uint8_t m = 1;  // 48 kHz / 24-bit unless the mode file says otherwise
    int fd = open(MODDIR "/mode", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { char c = '0'; if (read(fd, &c, 1) == 1 && c >= '0' && c < '0' + kModeCount) m = c - '0'; close(fd); }
    // The clock counts from boot, so starts of an earlier boot must not be compared with this one.
    struct { int64_t starts[5]; char boot[36]; char pad[4]; } log{};
    int64_t (&starts)[5] = log.starts;
    char boot[36]{};
    fd = open(BOOT_ID, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { if (read(fd, boot, sizeof(boot)) != sizeof(boot)) memset(boot, 0, sizeof(boot)); close(fd); }
    fd = open(MODDIR "/starts", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) {
        if (pread(fd, &log, sizeof(log), 0) != sizeof(log) || memcmp(log.boot, boot, sizeof(boot))) memset(&log, 0, sizeof(log));
        memcpy(log.boot, boot, sizeof(boot));
        timespec now{}; clock_gettime(CLOCK_BOOTTIME, &now);
        for (int i = 0; i < 4; ++i) starts[i] = starts[i + 1];
        starts[4] = now.tv_sec + 1;
        if (pwrite(fd, &log, sizeof(log), 0) != sizeof(log)) m = 0xff;
        close(fd);
        bool ordered = starts[0] > 0;
        for (int i = 0; i < 4; ++i) ordered &= starts[i] <= starts[i + 1];
        if (ordered && starts[4] - starts[0] < 90) {
            fd = open(MODDIR "/paused", O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
            if (fd >= 0) close(fd);
        }
    } else m = 0xff;
    if (!access(MODDIR "/paused", F_OK)) m = 0xff;
    Found f;
    look_up(&f);
    write(client, &m, 1);
    write(client, &f, sizeof(f));
}
}  // namespace

REGISTER_ZYGISK_MODULE(SscModule)
REGISTER_ZYGISK_COMPANION(companion)

#ifdef SSC_TEST
extern "C" EXPORT void ssc_test_lookup(const uint8_t* d, size_t n, Found* f) { memset(f, 0, sizeof(*f)); if (read_build_id({d, n}, f->id)) find_functions({d, n}, f); }
extern "C" EXPORT int ssc_test_found(uintptr_t b, int m, const Found* f) { found = *f; const Build* x = use_found(f->id); if (!x) return 0; base = b; wanted = m; use(*x); return install(); }
extern "C" EXPORT void* ssc_test_open(void* real, const char* p, int f, const void* i, int again) { real_open = reinterpret_cast<OpenFn>(real); if (!again) installed = 0; return open_library(p, f, i); }
extern "C" EXPORT int ssc_test_find(const char* n, dev_t* d, ino_t* i) { return find_file(n, d, i); }
extern "C" EXPORT int ssc_test_install(uintptr_t b, int m, int which) { base = b; wanted = m; use(kBuilds[which]); return install(); }
#endif
