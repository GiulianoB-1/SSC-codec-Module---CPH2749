#include "finder.h"

#include <elf.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "xz/xz.h"
}
#include "fingerprints.h"

namespace {
bool inside(const Library& l, uint64_t off, uint64_t n) { return off <= l.size && n <= l.size - off; }
template <class T> T get(const uint8_t* p) { T v; memcpy(&v, p, sizeof(v)); return v; }

bool header(const Library& l, Elf64_Ehdr* h) {
    if (l.size < sizeof(*h)) return false;
    memcpy(h, l.data, sizeof(*h));
    return !memcmp(h->e_ident, ELFMAG, SELFMAG) && h->e_ident[EI_CLASS] == ELFCLASS64 && h->e_ident[EI_DATA] == ELFDATA2LSB &&
           h->e_machine == EM_AARCH64 && h->e_phentsize == sizeof(Elf64_Phdr) && inside(l, h->e_phoff, h->e_phnum * sizeof(Elf64_Phdr));
}
// Finds a section by name. Every offset comes from the file, so every one is checked.
bool section(const Library& l, const char* name, uint32_t type, Elf64_Shdr* out) {
    Elf64_Ehdr h;
    if (!header(l, &h) || h.e_shentsize != sizeof(Elf64_Shdr) || !inside(l, h.e_shoff, h.e_shnum * sizeof(Elf64_Shdr)) || h.e_shstrndx >= h.e_shnum) return false;
    const auto names = get<Elf64_Shdr>(l.data + h.e_shoff + h.e_shstrndx * sizeof(Elf64_Shdr));
    if (!inside(l, names.sh_offset, names.sh_size)) return false;
    const size_t n = strlen(name) + 1;
    for (int i = 0; i < h.e_shnum; ++i) {
        const auto s = get<Elf64_Shdr>(l.data + h.e_shoff + i * sizeof(Elf64_Shdr));
        if (s.sh_type != type || s.sh_name > names.sh_size || n > names.sh_size - s.sh_name) continue;
        if (memcmp(l.data + names.sh_offset + s.sh_name, name, n)) continue;
        if (!inside(l, s.sh_offset, s.sh_size)) return false;
        *out = s;
        return true;
    }
    return false;
}

constexpr uint64_t kSeed = 0xcbf29ce484222325u, kPrime = 0x100000001b3u;
uint64_t mix(uint64_t h, uint64_t v) {
    for (int i = 0; i < 8; ++i) { h = (h ^ (v & 0xff)) * kPrime; v >>= 8; }
    return h;
}
// Compilers append build-specific suffixes to some names.
uint64_t hash_name(const char* s, size_t max) {
    uint64_t h = kSeed;
    for (size_t i = 0; i < max && s[i]; ++i) {
        if (s[i] == '.' && max - i > 6 && !strncmp(s + i, ".llvm.", 6)) break;
        h = (h ^ static_cast<uint8_t>(s[i])) * kPrime;
    }
    return h;
}

struct Func { uint64_t addr, name; uint32_t size; };
struct Names { Func* f; size_t n; };

// Unpacks the compressed symbol table Android keeps for crash reports.
uint8_t* unpack(const uint8_t* in, size_t in_size, size_t* out_size) {
    constexpr size_t kLimit = 64u << 20;
    xz_crc32_init();
    xz_dec* x = xz_dec_init(XZ_DYNALLOC, 16u << 20);
    if (!x) return nullptr;
    size_t cap = 8u << 20;
    auto* out = static_cast<uint8_t*>(malloc(cap));
    xz_buf b{}; b.in = in; b.in_size = in_size; b.out = out; b.out_size = cap;
    xz_ret r = out ? XZ_OK : XZ_MEM_ERROR;
    while (r == XZ_OK) {
        r = xz_dec_run(x, &b);
        if (r == XZ_OK && b.out_pos == cap) {
            if (cap >= kLimit) break;
            auto* bigger = static_cast<uint8_t*>(realloc(out, cap * 2));
            if (!bigger) break;
            out = bigger; cap *= 2; b.out = out; b.out_size = cap;
        } else if (r == XZ_OK && b.in_pos == in_size) break;
    }
    xz_dec_end(x);
    if (r != XZ_STREAM_END) { free(out); return nullptr; }
    *out_size = b.out_pos;
    return out;
}
void sift(Func* f, size_t i, size_t n) {
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= n) return;
        if (c + 1 < n && f[c + 1].addr > f[c].addr) ++c;
        if (f[i].addr >= f[c].addr) return;
        const Func t = f[i]; f[i] = f[c]; f[c] = t; i = c;
    }
}
bool read_names(const Library& debug, Names* out) {
    Elf64_Shdr sym, str;
    if (!section(debug, ".symtab", SHT_SYMTAB, &sym) || !section(debug, ".strtab", SHT_STRTAB, &str)) return false;
    const size_t n = sym.sh_size / sizeof(Elf64_Sym);
    auto* f = static_cast<Func*>(calloc(n ? n : 1, sizeof(Func)));
    if (!f) return false;
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto s = get<Elf64_Sym>(debug.data + sym.sh_offset + i * sizeof(Elf64_Sym));
        if (ELF64_ST_TYPE(s.st_info) != STT_FUNC || !s.st_value || s.st_name >= str.sh_size) continue;
        f[k++] = {s.st_value, hash_name(reinterpret_cast<const char*>(debug.data + str.sh_offset + s.st_name), str.sh_size - s.st_name), static_cast<uint32_t>(s.st_size)};
    }
    for (size_t i = k / 2; i-- > 0;) sift(f, i, k);
    for (size_t i = k; i-- > 1;) { const Func t = f[0]; f[0] = f[i]; f[i] = t; sift(f, 0, i); }
    *out = {f, k};
    return k > 0;
}
// The only function of that name, or null.
const Func* by_name(const Names& s, uint64_t name) {
    const Func* r = nullptr;
    for (size_t i = 0; i < s.n; ++i) if (s.f[i].name == name) { if (r && r->addr != s.f[i].addr) return nullptr; r = &s.f[i]; }
    return r;
}
// Identifies a call target by name. Several names can share one address; the smallest hash stands for all.
uint64_t name_at(const Names& s, uint64_t addr) {
    size_t lo = 0, hi = s.n;
    while (lo < hi) { const size_t m = (lo + hi) / 2; if (s.f[m].addr < addr) lo = m + 1; else hi = m; }
    uint64_t r = 0;
    for (; lo < s.n && s.f[lo].addr == addr; ++lo) if (!r || s.f[lo].name < r) r = s.f[lo].name;
    return r;
}

const uint8_t* code_at(const Library& l, uint64_t addr, uint64_t size) {
    Elf64_Ehdr h;
    if (!header(l, &h)) return nullptr;
    for (int i = 0; i < h.e_phnum; ++i) {
        const auto p = get<Elf64_Phdr>(l.data + h.e_phoff + i * sizeof(Elf64_Phdr));
        if (p.p_type != PT_LOAD || !(p.p_flags & PF_X) || addr < p.p_vaddr || addr - p.p_vaddr > p.p_filesz || size > p.p_filesz - (addr - p.p_vaddr)) continue;
        const uint64_t off = p.p_offset + (addr - p.p_vaddr);
        return inside(l, off, size) ? l.data + off : nullptr;
    }
    return nullptr;
}
int64_t extend(uint64_t v, int bits) { return static_cast<int64_t>(v << (64 - bits)) >> (64 - bits); }

// A log line number: a constant that ends up as a 32-bit value in a local variable.
bool is_line_number(const uint8_t* c, size_t i, size_t n) {
    const uint32_t w = get<uint32_t>(c + 4 * i), reg = w & 31;
    if ((w & 0xffe00000) != 0x52800000) return false;
    size_t k = i + 1;
    for (int left = 24; left > 0 && k < n; --left, ++k) {
        const uint32_t v = get<uint32_t>(c + 4 * k), base = v >> 5 & 31;
        if ((v & 0xfc000000) == 0x14000000) { k += extend(v & 0x3ffffff, 26) - 1; continue; }  // follow a jump
        if (((v & 0xffc00000) == 0xb9000000 || (v & 0xffe00c00) == 0xb8000000) && (v & 31) == reg) return base == 31 || base == 29;
        if ((v & 0x7f800000) == 0x52800000 && (v & 31) == reg) return false;
    }
    return false;
}
// Registers that hold the page of an address after one instruction, given those before it.
uint32_t step(uint32_t w, uint32_t pages) {
    const uint32_t rd = 1u << (w & 31);
    if ((w & 0x7c000000) == 0x14000000) return w >> 31 ? pages & ~0x3ffffu : pages;  // a call overwrites x0 to x17
    if ((w & 0xfffffc1f) == 0xd63f0000 || (w & 0xfffff800) == 0xd73f0800) return pages & ~0x3ffffu;  // indirect call
    if ((w & 0x9f000000) == 0x90000000) return pages | rd;                            // adrp
    const uint32_t op = w >> 25 & 15;
    if ((op & 14) == 10) return pages;                                                 // branches
    if ((op & 5) != 4) return op == 7 || op == 15 ? pages : pages & ~rd;               // arithmetic; vector registers
    if (w >> 26 & 1) return pages;                                                     // vector load or store
    if ((w & 0x3a000000) == 0x28000000) return w >> 22 & 1 ? pages & ~(rd | 1u << (w >> 10 & 31)) : pages;  // pairs
    if ((w & 0x3a000000) == 0x38000000) return w >> 22 & 3 ? pages & ~rd : pages;      // single registers
    return pages & ~rd;                                                                // exclusive and literal loads
}
// Hash of a function's instructions without what changes when code only moves: addresses of data and other functions
// (calls count by name) and log line numbers. Offsets into structures stay in, so a changed layout changes the hash.
uint64_t fingerprint(const Library& l, const Names& s, const Func& f) {
    const uint8_t* c = f.size >= 8 && !(f.size & 3) && !(f.addr & 3) && f.size < (1u << 20) ? code_at(l, f.addr, f.size) : nullptr;
    if (!c) return 0;
    const size_t n = f.size / 4;
    // Follow every path to learn where a register can hold a page. in[i]: before instruction i; top bit: reachable.
    constexpr uint32_t kSeen = 1u << 31;
    auto* in = static_cast<uint32_t*>(calloc(n + 1, 4));
    if (!in) return 0;
    in[0] = kSeen;
    uint32_t tables = 0;  // state at indirect jumps, whose targets are not known
    for (bool again = true; again;) {
        again = false;
        auto flow = [&](size_t to, uint32_t v) { if (to < n && (in[to] | v) != in[to]) { in[to] |= v; again = true; } };
        for (size_t i = 0; i < n; ++i) {
            const uint32_t w = get<uint32_t>(c + 4 * i);
            if (!in[i]) { if (!tables) continue; in[i] = tables; again = true; }
            const uint32_t v = step(w, in[i]) | kSeen;
            if ((w & 0xfc000000) == 0x14000000) { flow(i + extend(w & 0x3ffffff, 26), v); continue; }        // b
            if ((w & 0xfe1f0000) == 0xd61f0000 && (w >> 21 & 3) == 0) { if ((tables | v) != tables) { tables |= v; again = true; } continue; }  // br
            if ((w & 0xffe00000) == 0xd6400000) continue;                                                    // ret
            if ((w & 0xff000010) == 0x54000000 || (w & 0x7e000000) == 0x34000000) flow(i + extend(w >> 5 & 0x7ffff, 19), v);  // b.cond, cbz
            if ((w & 0x7e000000) == 0x36000000) flow(i + extend(w >> 5 & 0x3fff, 14), v);                    // tbz
            flow(i + 1, v);
        }
    }
    uint64_t h = mix(kSeed, f.size);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t w = get<uint32_t>(c + 4 * i);
        const uint64_t pc = f.addr + 4 * i;
        if ((w & 0x7c000000) == 0x14000000) {
            const uint64_t t = pc + extend(w & 0x3ffffff, 26) * 4;
            h = mix(mix(h, w & 0xfc000000), t >= f.addr && t < f.addr + f.size ? t - f.addr : name_at(s, t));
        } else if ((w & 0x1f000000) == 0x10000000) h = mix(h, w & 0x9f00001f);  // adr, adrp
        else if (((w & 0xffc00000) == 0x91000000 || (w & 0x3b000000) == 0x39000000) && in[i] >> (w >> 5 & 31) & 1 && (w >> 5 & 31) != 31)
            h = mix(h, w & ~(0xfffu << 10));  // the low half of an address
        else h = mix(h, is_line_number(c, i, n) ? w & ~(0xffffu << 5) : w);
    }
    free(in);
    return h ? h : 1;
}
}  // namespace

bool read_build_id(const Library& l, uint8_t* id) {
    Elf64_Ehdr h;
    if (!header(l, &h)) return false;
    for (int i = 0; i < h.e_phnum; ++i) {
        const auto p = get<Elf64_Phdr>(l.data + h.e_phoff + i * sizeof(Elf64_Phdr));
        if (p.p_type != PT_NOTE || !inside(l, p.p_offset, p.p_filesz)) continue;
        for (uint64_t o = 0; o + 12 <= p.p_filesz;) {
            const uint8_t* q = l.data + p.p_offset + o;
            const uint64_t name = (get<uint32_t>(q) + 3ull) & ~3ull, desc = get<uint32_t>(q + 4);
            if (name > p.p_filesz || desc > p.p_filesz || o + 12 + name + desc > p.p_filesz) break;
            if (get<uint32_t>(q + 8) == 3 && desc == 16 && name == 4 && !memcmp(q + 12, "GNU", 4)) { memcpy(id, q + 12 + name, 16); return true; }
            o += 12 + name + ((desc + 3) & ~3ull);
        }
    }
    return false;
}

void find_functions(const Library& l, Found* out) {
    out->match = MATCH_NONE;
    Elf64_Shdr packed;
    if (!section(l, ".gnu_debugdata", SHT_PROGBITS, &packed)) { out->reason = WHY_NO_NAMES; return; }
    size_t size = 0;
    uint8_t* debug = unpack(l.data + packed.sh_offset, packed.sh_size, &size);
    if (!debug) { out->reason = WHY_UNPACK; return; }
    Names names{};
    if (!read_names({debug, size}, &names)) { out->reason = WHY_SYMBOLS; free(debug); free(names.f); return; }
    free(debug);
    uint8_t reason = WHY_MISSING;
    for (int k = 0; k < kFamilyCount && out->match != MATCH_OK; ++k) {
        const Family& fam = kFamilies[k];
        uint32_t addr[kMaxHooks + 3];
        bool ok = fam.hooks <= kMaxHooks;
        for (int i = 0; ok && i < fam.count; ++i) {
            const Func* f = by_name(names, fam.prints[i].name);
            if (!f) { ok = false; break; }
            if (fingerprint(l, names, *f) != fam.prints[i].code) { ok = false; reason = WHY_CHANGED; break; }
            if (i < fam.hooks + 3) addr[i] = static_cast<uint32_t>(f->addr);
        }
        if (!ok) continue;
        memcpy(out->addr, addr, fam.hooks * 4);
        out->malloc_at = addr[fam.hooks]; out->construct_at = addr[fam.hooks + 1]; out->destroy_at = addr[fam.hooks + 2];
        out->family = k; out->match = MATCH_OK; reason = WHY_OK;
    }
    out->reason = reason;
    free(names.f);
}

#ifdef FINDER_TOOL
// Build machine only. finder dump <library> <names file>: prints "name-hash fingerprint name". finder check <library>.
#include <stdio.h>
#include <string>
int main(int argc, char** argv) {
    FILE* f = fopen(argv[2], "rb"); std::string d; char buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) d.append(buf, n);
    fclose(f);
    Library l{reinterpret_cast<const uint8_t*>(d.data()), d.size()};
    if (argc > 3) {
        Elf64_Shdr p; size_t size; Names names{};
        if (!section(l, ".gnu_debugdata", SHT_PROGBITS, &p)) return 1;
        uint8_t* debug = unpack(l.data + p.sh_offset, p.sh_size, &size);
        if (!debug || !read_names({debug, size}, &names)) return 1;
        FILE* t = fopen(argv[3], "r"); char line[4096];
        while (fgets(line, sizeof(line), t)) {
            line[strcspn(line, "\n")] = 0;
            const uint64_t h = hash_name(line, sizeof(line)); const Func* g = by_name(names, h);
            printf("%016llx %016llx %llx %s\n", (unsigned long long)h, (unsigned long long)(g ? fingerprint(l, names, *g) : 0), (unsigned long long)(g ? g->addr : 0), line);
        }
        return 0;
    }
    Found r{};
    const bool id = read_build_id(l, r.id);
    if (id) find_functions(l, &r);
    printf("id %d %02x%02x match %d family %d reason %d", id, r.id[0], r.id[1], r.match, r.family, r.reason);
    if (r.match) { for (int i = 0; i < kFamilies[r.family].hooks; ++i) printf(" %x", r.addr[i]); printf(" | %x %x %x", r.malloc_at, r.construct_at, r.destroy_at); }
    printf("\n");
}
#endif
