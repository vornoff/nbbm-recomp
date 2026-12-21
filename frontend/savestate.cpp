/* Save states, rewind and run-ahead (see savestate.h). */
#include "savestate.h"
#include "fm_state.h"
#include "settings.h"

#include "miniz.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include "platform.h"
#ifndef _WIN32
#include <dlfcn.h>
#include <link.h>
#endif

namespace nbbm {

namespace {

struct Region { uint8_t *p; size_t n; };
std::vector<Region> regions;
std::vector<std::pair<size_t, std::string>> names;   /* offset in a state -> variable (tests) */
size_t region_bytes = 0;
uint64_t layout = 0;

const uint32_t MAGIC = 0x5453424eu;   /* "NBST" */
const uint32_t FORMAT = 1;
const int W = 320, H = 240;

uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
    return h;
}

/* variables that are not part of the state: constant while playing, or rebuilt every frame */
bool excluded(const std::string &name)
{
    /* the sound programs are loaded when the game is opened (frontend/core.c), before any state is taken */
    /* function-local statics: GCC names them gfx.3, TinyCC gfx */
    static const char *const whole[] = { "rom", "samples", "sound_rom", "gfx_file", "video_frames",
                                         "completed", "drawing", "replay", "gfx", "rgb", "pixels", "priority",
                                         "loaded" };
    static const char *const local[] = { "gfx.", "rgb.", "pixels.", "priority.", "loaded." };
    if (name.empty() || name[0] == '_') return true;
    for (const char *w : whole) if (name == w) return true;
    for (const char *l : local) if (name.compare(0, strlen(l), l) == 0) return true;
    return false;
}

void fm_blob(std::vector<uint8_t> &out)
{
#ifdef NBBM_WITH_FM
    fm_state_save(out);
#else
    out.clear();
#endif
}
bool fm_restore(const uint8_t *p, size_t n)
{
#ifdef NBBM_WITH_FM
    return fm_state_load(p, n);
#else
    return n == 0;
#endif
}

} // namespace

/* the few ELF-64 structures read here (a game library on Linux, a relocatable object on Windows) */
struct EHdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff;
              uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct SHdr { uint32_t name, type; uint64_t flags, addr, offset, size; uint32_t link, info; uint64_t align, entsize; };
struct Sym { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; };
enum { SHT_SYMTAB_ = 2, SHF_WRITE_ = 1, STT_OBJECT_ = 1, STB_GLOBAL_ = 1, ET_REL_ = 1 };

/* Linux: libgame.so carries its symbol table, addresses are offsets from the load address.
   Windows: game.dll has none; the relocatable object game.o it was linked from does. The DLL exports every
   global (tcc -rdynamic): each writable section's load address follows from its globals, and all of them
   must agree, else the layout is not the one assumed here and save states stay off. */
bool state_attach(void *lib, const std::string &lib_path, std::string &error)
{
    regions.clear();
    region_bytes = 0;
#ifdef _WIN32
    const std::string elf_path = lib_path.substr(0, lib_path.rfind('.')) + ".o";
#else
    const std::string &elf_path = lib_path;
    link_map *lm = nullptr;
    if (dlinfo(lib, RTLD_DI_LINKMAP, &lm) || !lm) { error = "no link map for the game library"; return false; }
#endif
    std::vector<uint8_t> f;
    if (FILE *fp = fopen(elf_path.c_str(), "rb")) {
        fseek(fp, 0, SEEK_END);
        f.resize((size_t)ftell(fp));
        fseek(fp, 0, SEEK_SET);
        if (fread(f.data(), 1, f.size(), fp) != f.size()) f.clear();
        fclose(fp);
    }
    if (f.size() < sizeof(EHdr)) { error = "cannot read " + elf_path; return false; }
    auto *eh = (const EHdr *)f.data();
    if (memcmp(eh->ident, "\177ELF", 4) || eh->ident[4] != 2 || eh->shentsize != sizeof(SHdr) ||
        eh->shoff + (size_t)eh->shnum * sizeof(SHdr) > f.size()) {
        error = elf_path + " is not a 64-bit ELF file";
        return false;
    }
    auto *sh = (const SHdr *)(f.data() + eh->shoff);
    struct Obj { uint64_t at, size; std::string name; };
    struct Entry { const Sym *s; std::string name; };
    std::vector<Entry> syms;
    for (unsigned i = 0; i < eh->shnum; i++) {
        if (sh[i].type != SHT_SYMTAB_ || sh[i].link >= eh->shnum) continue;
        const SHdr &strs = sh[sh[i].link];
        auto *sym = (const Sym *)(f.data() + sh[i].offset);
        size_t n = sh[i].size / sizeof(Sym);
        for (size_t k = 0; k < n; k++)
            if (sym[k].shndx && sym[k].shndx < eh->shnum && (sh[sym[k].shndx].flags & SHF_WRITE_))
                syms.push_back({ &sym[k], (const char *)f.data() + strs.offset + sym[k].name });
    }
    std::vector<uint64_t> base(eh->shnum, 0);
    std::vector<char> known(eh->shnum, 0);
#ifdef _WIN32
    if (eh->type != ET_REL_) { error = elf_path + " is not a relocatable object"; return false; }
    for (auto &e : syms) {
        if ((e.s->info >> 4) != STB_GLOBAL_) continue;
        void *p = plat_dlsym(lib, e.name.c_str());
        if (!p) continue;
        uint64_t b = (uint64_t)(uintptr_t)p - e.s->value;
        if (known[e.s->shndx] && base[e.s->shndx] != b) { error = "the game library's layout differs from " + elf_path; return false; }
        base[e.s->shndx] = b;
        known[e.s->shndx] = 1;
    }
#else
    (void)lib;
    for (unsigned i = 0; i < eh->shnum; i++) { base[i] = (uint64_t)lm->l_addr; known[i] = 1; }
#endif
    std::vector<Obj> objs;
    for (auto &e : syms) {
        const Sym &s = *e.s;
        if ((s.info & 15) != STT_OBJECT_ || !s.size || excluded(e.name)) continue;
        if (!known[s.shndx]) { error = "cannot locate the data of " + e.name; return false; }
        objs.push_back({ base[s.shndx] + s.value, s.size, e.name });
    }
    if (objs.empty()) { error = "the game library has no symbol table"; return false; }
    std::sort(objs.begin(), objs.end(), [](const Obj &a, const Obj &b) { return a.at < b.at; });
    uint64_t h = 1469598103934665603ull;
    names.clear();
    for (auto &o : objs) {
        names.push_back({ region_bytes, o.name });
        h = fnv(h, o.name.data(), o.name.size());
        h = fnv(h, &o.size, sizeof o.size);
        uint8_t *p = (uint8_t *)(uintptr_t)o.at;
        if (!regions.empty() && regions.back().p + regions.back().n == p) regions.back().n += o.size;
        else regions.push_back({ p, o.size });
        region_bytes += o.size;
    }
    layout = h;
    rewind_reset();
    return true;
}

size_t state_bytes() { return region_bytes; }

void state_normalize()
{
    static std::vector<uint8_t> fm;
    fm_blob(fm);
    fm_restore(fm.data(), fm.size());
}

void state_names(FILE *f)
{
    for (auto &e : names) fprintf(f, "%zu %s\n", e.first, e.second.c_str());
    fprintf(f, "%zu fm\n", region_bytes);
}

std::string state_name_at(size_t offset)
{
    if (offset >= region_bytes) return "fm";
    std::string n = "?";
    size_t at = 0;
    for (auto &e : names) if (e.first <= offset) { n = e.second; at = e.first; }
    return n + "+" + std::to_string(offset - at);
}

void state_keep(std::vector<uint8_t> &raw)
{
    static std::vector<uint8_t> fm;
    fm_blob(fm);
    raw.resize(region_bytes + 4 + fm.size());
    uint8_t *d = raw.data();
    for (auto &r : regions) { memcpy(d, r.p, r.n); d += r.n; }
    uint32_t n = (uint32_t)fm.size();
    memcpy(d, &n, 4);
    if (n) memcpy(d + 4, fm.data(), n);
}

bool state_put_back(const std::vector<uint8_t> &raw)
{
    if (raw.size() < region_bytes + 4) return false;
    uint32_t n;
    memcpy(&n, raw.data() + region_bytes, 4);
    if (raw.size() != region_bytes + 4 + n) return false;
    if (!fm_restore(raw.data() + region_bytes + 4, n)) return false;
    const uint8_t *s = raw.data();
    for (auto &r : regions) { memcpy(r.p, s, r.n); s += r.n; }
    return true;
}

/* ---------- files ---------- */
struct Header { uint32_t magic, format; uint64_t layout; int64_t when; uint32_t raw, packed; };

std::string state_slot_path(int slot) { return data_dir() + "/states/slot" + std::to_string(slot) + ".state"; }

bool state_save(int slot, const uint8_t *picture, std::string &error)
{
    std::vector<uint8_t> raw;
    state_keep(raw);
    std::vector<uint8_t> body(raw.begin(), raw.end());
    body.insert(body.end(), picture, picture + W * H * 3);
    mz_ulong packed = mz_compressBound((mz_ulong)body.size());
    std::vector<uint8_t> z(packed);
    if (mz_compress2(z.data(), &packed, body.data(), (mz_ulong)body.size(), 1) != MZ_OK) { error = "compression failed"; return false; }
    Header hd{ MAGIC, FORMAT, layout, (int64_t)time(nullptr), (uint32_t)raw.size(), (uint32_t)packed };
    std::string path = state_slot_path(slot), tmp = path + ".tmp";
    make_dirs(data_dir() + "/states");
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) { error = "cannot write " + path; return false; }
    bool ok = fwrite(&hd, sizeof hd, 1, f) == 1 && fwrite(z.data(), 1, packed, f) == packed;
    ok = fclose(f) == 0 && ok;
    if (!ok || plat_rename(tmp.c_str(), path.c_str())) { remove(tmp.c_str()); error = "cannot write " + path; return false; }
    return true;
}

static bool read_state(int slot, Header &hd, std::vector<uint8_t> *body)
{
    FILE *f = fopen(state_slot_path(slot).c_str(), "rb");
    if (!f) return false;
    bool ok = fread(&hd, sizeof hd, 1, f) == 1 && hd.magic == MAGIC && hd.format == FORMAT;
    if (ok && body) {
        std::vector<uint8_t> z(hd.packed);
        ok = fread(z.data(), 1, z.size(), f) == z.size();
        mz_ulong n = (mz_ulong)hd.raw + W * H * 3;
        body->resize(n);
        ok = ok && mz_uncompress(body->data(), &n, z.data(), (mz_ulong)z.size()) == MZ_OK && n == body->size();
    }
    fclose(f);
    return ok;
}

bool state_load(int slot, uint8_t *picture, std::string &error)
{
    Header hd;
    std::vector<uint8_t> body;
    if (!read_state(slot, hd, &body)) { error = "slot " + std::to_string(slot) + " is empty or damaged"; return false; }
    if (hd.layout != layout) { error = "saved by another launcher version"; return false; }
    std::vector<uint8_t> raw(body.begin(), body.begin() + hd.raw);
    if (!state_put_back(raw)) { error = "the state does not fit this game"; return false; }
    memcpy(picture, body.data() + hd.raw, W * H * 3);
    rewind_reset();
    return true;
}

bool state_info(int slot, time_t &when)
{
    Header hd;
    if (!read_state(slot, hd, nullptr) || hd.layout != layout) return false;
    when = (time_t)hd.when;
    return true;
}

int state_latest()
{
    int best = 0;
    time_t newest = 0, t;
    for (int s = 1; s <= STATE_SLOTS; s++)
        if (state_info(s, t) && t >= newest) { newest = t; best = s; }
    return best;
}

/* ---------- rewind ---------- */
namespace {
std::vector<uint8_t> last;                   /* the newest state */
std::deque<std::vector<uint32_t>> deltas;    /* newest at the back: XOR to the state before */
size_t delta_bytes = 0;
const size_t BUDGET = 192u << 20;

/* XOR of two equal-sized states as words: pairs (zero words skipped, literal words) followed by the literals */
void encode(const uint32_t *a, const uint32_t *b, size_t n, std::vector<uint32_t> &out)
{
    out.clear();
    size_t i = 0;
    while (i < n) {
        size_t z = i;
        while (z < n && a[z] == b[z]) z++;
        size_t l = z;
        while (l < n && (a[l] != b[l] || (l + 1 < n && a[l + 1] != b[l + 1]))) l++;
        out.push_back((uint32_t)(z - i));
        out.push_back((uint32_t)(l - z));
        for (size_t k = z; k < l; k++) out.push_back(a[k] ^ b[k]);
        i = l;
    }
}
void xor_apply(uint32_t *s, const std::vector<uint32_t> &d)
{
    size_t i = 0, k = 0;
    while (k + 1 < d.size()) {
        i += d[k++];
        uint32_t n = d[k++];
        for (uint32_t j = 0; j < n; j++) s[i++] ^= d[k++];
    }
}
} // namespace

void rewind_reset() { last.clear(); deltas.clear(); delta_bytes = 0; }

bool rewind_record()
{
    std::vector<uint8_t> now;
    state_keep(now);
    now.resize((now.size() + 3) & ~size_t(3), 0);
    if (!last.empty() && last.size() == now.size()) {
        std::vector<uint32_t> d;
        encode((const uint32_t *)now.data(), (const uint32_t *)last.data(), now.size() / 4, d);
        d.shrink_to_fit();
        delta_bytes += d.size() * 4;
        deltas.push_back(std::move(d));
        while (delta_bytes > BUDGET && !deltas.empty()) { delta_bytes -= deltas.front().size() * 4; deltas.pop_front(); }
    } else {
        deltas.clear();
        delta_bytes = 0;
    }
    last.swap(now);
    return true;
}

bool rewind_step()
{
    if (deltas.empty() || last.empty()) return false;
    xor_apply((uint32_t *)last.data(), deltas.back());
    delta_bytes -= deltas.back().size() * 4;
    deltas.pop_back();
    std::vector<uint8_t> raw(last.begin(), last.begin() + (long)(region_bytes + 4));
    uint32_t n;
    memcpy(&n, raw.data() + region_bytes, 4);
    raw.insert(raw.end(), last.begin() + (long)(region_bytes + 4), last.begin() + (long)(region_bytes + 4 + n));
    return state_put_back(raw);
}

double rewind_seconds(double fps) { return deltas.size() / fps; }
size_t rewind_bytes() { return delta_bytes + last.size(); }

} // namespace nbbm
