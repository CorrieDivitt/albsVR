// aLinkBetweenScreens: the terrain of the overworld areas around the current one, while the view shows past it.
//
// The game keeps one overworld area loaded (two while the screen scrolls to the next), and on the 3DS nothing else is
// ever seen. With a view wider than the 3DS's (16:9, 21:9) or the camera pulled back (DISPLAY's Camera zoom) the view
// reaches past the area's edge, where nothing is loaded: the sky's blue. albw-native (spacestate1/albw-native, MIT:
// native/NEIGHBOUR_TERRAIN.md, native/runtime/neighbour_terrain.c) draws the terrain model of each area around Link
// there, made as the game makes its own (actor MapField) but alone: no actor, collision, objects or people. Done here
// the same way, with its USA addresses (this port's game), calling the game's own functions from a hook:
//   - the areas: each overworld course's areas (World/Byaml/<course>_course.byaml SET[]: name, place), the terrain model
//     each holds (Archive/<area>.szs, World/MapActor/<model>.bch, not a "_low" copy of another's) and the model's place in
//     the area (World/Byaml/<area>_stage.byaml), read from the game's files at the first need (a worker thread) and
//     kept for the session (albw-native writes the same table from the ROM ahead of time: here it is never stored);
//   - per area ("slot"): a sead ExpHeap in a block of the game's linear memory this file keeps for itself (the top of
//     the linear range, far above what the game's 64 MB reach), the BCH bytes in it, the "bch" resource factory's
//     resource made from them and set up as the area loader sets up every BCH, the model by name, ModelFactory::create
//     with MapField's argument, the model placed at the area's centre; removed with the model's and the resource's
//     destructors (that heap current) and the block given back;
//   - once a frame, at the start of the game's frame (the framework's frame function its main loop 0x49AD58 calls each frame, on the game's main thread): the areas
//     wanted are those of the current course whose square reaches into the view around Link, nearest first, at most 8;
//     one is loaded a frame; all go at once when the course changes or, with a scene change pending, once the game's fade
//     has hidden them, before it takes its area down. The slots are kept in the block (so a save state brings back the slots its models are in).
// The forest round the Lost Woods (2026-12-19, #33): the Lost Woods' own land is bare along its south and east sides, where a
// 3DS never sees it, lower than the areas beside it and with its paths open; and west and north of that forest the world
// ends. There the forest goes on: more land of the same kind ("woods" below), each made from the bytes of the area with
// the same trees, its ground made one plate and its trees the one tree out of the middle of that forest, again and again
// on the pattern its trees stand in. Not while Link is in the Lost Woods, whose own land it covers.
// The game's own models win where both draw (pica_vk.c: a draw whose vertices are in the block is pushed back in depth),
// so the neighbours only fill what would be the sky.
// PWR_ALBW_NEIGHBOUR_WOODS=0: without the forest; PWR_ALBW_NEIGHBOURS=0: off; PWR_ALBW_NEIGHBOUR_LOG=1: what is wanted and loaded, each change.
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "cpu.h"
#include "release.h"
#include "albw/presentation.h"
extern "C" {
#include "../third_party/albw-native/bch.h"
uint8_t* albw_romfs_file(const char* path, size_t* size);   // layered_fs.cpp (malloc'd)
uint32_t k_region_state(uint32_t addr);
void k_add_region(uint32_t base, uint32_t size, uint32_t perm, uint32_t state);
int k_region_list(uint32_t* base, uint32_t* size, uint32_t* state, int max);
unsigned albw_state_loads(void);   // state.c
void albw_coop_frame(CPU* c);   // coop.cpp
float pica_fade(void);             // pica.c: how far the game has faded the top screen to black
extern "C" int albw_vr2_on(void);
extern "C" int albw_vr2_eye(void);   // vr_camera.cpp: the eye of the draw in hand (-1 none)   // vr_camera.cpp: VR stage 2/3 is writing the headset's fields
extern "C" int albw_vr2_tangents(int eye, float t[4], int culling);
void albw_capture_frame(unsigned frame);   // capture.cpp (H53)
unsigned albw_world_camera(float out[6]);   // screen.cpp: the world camera's place and the way back from what it looks at
}

namespace P = ALBW::Presentation;

namespace {

// ---- the game (the North American game's addresses, albw-native's; the running release's: release.h) ----
constexpr GameAddr kMainLoop{0x0049AD58u};         // sead's framework main loop: each frame its virtual +0x64 (the frame)
constexpr GameAddr kSceneMgr{0x00709DF8u};         // *: +0x18 s8 course, +0x1C s32 scene, +0x48 s8 scene change pending (-1 none)
constexpr GameAddr kHeapMgr{0x00715210u};          // *: sead::HeapMgr
constexpr GameAddr kPlayerData{0x0070FB60u};       // *: +0x1C Vec3* Link's place
constexpr GameAddr kSafeStringVt{0x006F5988u};     // sead::SafeString's vtable (a string object: vtable, chars)
constexpr GameAddr kExpHeapCreate{0x0010CC7Cu};    // ExpHeap::create(addr, size, SafeString* name, lock)
constexpr GameAddr kSetCurrentHeap{0x0010983Cu};   // HeapMgr::setCurrentHeap_(mgr, heap) -> the one before
constexpr GameAddr kNew{0x0010CF28u};              // operator new(size, heap, align)
constexpr GameAddr kNewBchResource{0x006893ECu};   // the "bch" factory's newResource(factory, heap, align)
constexpr GameAddr kBchSetUp{0x0023387Cu};         // the set-up the area loader gives every BCH (res, heap)
constexpr GameAddr kModelResource{0x00533400u};    // the model resource by name (res, SafeString*)
constexpr GameAddr kModelCreate{0x002C2D00u};      // ModelFactory::create(arg)
constexpr GameAddr kWorldMatrix{0x004CEAF0u};      // a model's world matrix from +0x80
const GameAddr kCalls[] = {kMainLoop, kExpHeapCreate, kSetCurrentHeap, kNew, kNewBchResource, kBchSetUp, kModelResource, kModelCreate, kWorldMatrix};
enum : uint32_t {
    SmCourse = 0x18, SmScene = 0x1C, SmPending = 0x48,
    MLocal = 0x80, MFlags = 0x164, MFlagMapField = 0x90000, MFlagDirty = 0x40000000,
    RData = 0x14, RSize = 0x18, RBufSize = 0x1C, RFlags = 0x20,
};

// ---- the block: a header (magic, the slots), strings and arguments, then the slots' heaps ----
constexpr uint32_t kBlock = 0x18800000u, kBlockSize = 0x03800000u;   // (VA; the linear range ends at 0x1C000000)
constexpr uint32_t kMagic = 0x5254424Eu;                               // "NBTR" (kept: a state from before the sized slots still reads)
constexpr int kSlots = 64;                                             // records; the flat game and PWR_ALBW_NEIGHBOUR_RANK=view use at most kViewSlots
constexpr int kViewSlots = 8;
constexpr uint32_t kSlotSize = 0x00680000u;                            // 6.5 MB a heap (FieldLight16, the largest: ~4.8 needed): the flat game's, and the cap
constexpr uint32_t kScratch = kBlock + 0x1000u, kHeaps = kBlock + 0x10000u;
// a slot: its area, its heap's objects, the frame it was freed, and the range of the block it holds (kept after it is freed for 3 frames)
struct SlotRec { int32_t area; uint32_t heap, res, model, freed_frame, base, size; };   // (in the block, little-endian as the game's)
uint32_t SlotAddr(int i) { return kBlock + 16u + static_cast<uint32_t>(i) * 20u; }
// (the first five fields are the record the base's states hold: 20 bytes; the range is in a table of its own at +0xA00. A slot
// of such a state has no range there: it is the fixed 6.5 MB slot i the old build made)
constexpr uint32_t kRangeTable = kBlock + 0xA00u;
SlotRec ReadSlot(int i) {
    SlotRec s{};
    std::memcpy(&s, g_mem + SlotAddr(i), 20);
    std::memcpy(&s.base, g_mem + kRangeTable + static_cast<uint32_t>(i) * 8u, 8);
    if (s.area >= 0 && !s.size && i < 8) { s.base = kHeaps + static_cast<uint32_t>(i) * kSlotSize; s.size = kSlotSize; }
    return s;
}
std::atomic<unsigned> slot_gen{1};   // (bumped by every write of a slot or its trees: the draws' lookup cache below)
// (H46) a stamp for each slot, new at every write of its record (a load, a free): the renderer's cache of a draw's vertices and indices lives as long as the stamp
std::atomic<uint32_t> slot_stamp[64];
std::atomic<uint32_t> stamp_ctr{1};
void WriteSlot(int i, const SlotRec& s) {
    slot_gen.fetch_add(1, std::memory_order_relaxed);
    if (i >= 0 && i < 64) slot_stamp[i].store(stamp_ctr.fetch_add(1, std::memory_order_relaxed), std::memory_order_relaxed);
    std::memcpy(g_mem + SlotAddr(i), &s, 20);
    std::memcpy(g_mem + kRangeTable + static_cast<uint32_t>(i) * 8u, &s.base, 8);
}
// where each slot's trees have their points (from, to): their draws are not held back behind the game's (albw_neighbour_draw).
// In the block too, so a save state brings them with the slots (one from before this has none: 0)
uint32_t TreesAddr(int i) { return kBlock + 0x800u + static_cast<uint32_t>(i) * 8u; }
void SetTrees(int i, uint32_t from, uint32_t to) { slot_gen.fetch_add(1, std::memory_order_relaxed); wr32(TreesAddr(i), from); wr32(TreesAddr(i) + 4, to); }

// ---- the areas ----
struct Area { int course, scene; float x, z, hx, hz; std::string model, archive; int wood = -1; uint32_t bytes = 0; };   // (wood: kWoods' place, scene -1)
std::mutex areas_lock;
std::vector<Area> areas;                 // (areas_lock)
std::set<std::pair<int, int>> on_map;    // (areas_lock) course and scene of every area in its course's layout (its SET)
std::atomic<int> areas_state{0};         // 0 not asked, 1 being read, 2 read
int dbg = -1;
// PWR_ALBW_NEIGHBOUR_LOG=1: draws counted per slot (and the others) since the frame hook last read them (pica.c: albw_neighbour_count, once per draw)
std::atomic<unsigned> slot_draws[64];
std::atomic<unsigned> other_draws{0};

// The woods: the square the trees' middles are in; the ground's height; a tree's place (every other row, 3 further, half a
// step on); a clearing across it (the path out of the Lost Woods' east side). The trees of the areas there stand so
struct Wood { int course; float x0, z0, x1, z1, y, tx, tz, gap0, gap1; };
constexpr Wood kWoods[] = {
    {0, -128.f, -81.5f, -96.f, -62.f, 3.f, -126.46f, -63.5f, 0.f, 0.f},      // the Lost Woods' south side, north of FieldLight8
    {0, -96.f, -81.5f, -64.f, -62.f, 3.f, -126.46f, -63.5f, 0.f, 0.f},       // ... and of FieldLight9
    {0, -80.f, -98.f, -62.5f, -81.f, 6.f, -62.96f, -85.f, 0.f, 0.f},         // its east side, west of FieldLight6
    {0, -80.f, -128.f, -62.5f, -98.f, 6.f, -62.96f, -122.5f, -121.5f, -116.f},   // ... and of FieldLight2
    {0, -80.f, -146.f, -49.5f, -128.f, 6.f, -62.96f, -128.5f, 0.f, 0.f},     // past the world's edge: north of FieldLight2
    {0, -160.f, -64.f, -126.f, -32.f, 3.f, -126.46f, -63.5f, 0.f, 0.f},     // west of FieldLight8
    {0, -160.f, -81.5f, -126.f, -64.f, 3.f, -126.46f, -63.5f, 0.f, 0.f},    // ... and north of that
    {1, -160.f, -64.f, -126.f, -32.f, 3.f, -126.46f, -63.5f, 0.f, 0.f},     // Lorule: west of FieldDark8, whose last ones lack their west side
    {1, -160.f, -81.5f, -126.f, -64.f, 3.f, -126.46f, -63.5f, 0.f, 0.f},
};
constexpr const char* kWoodFrom[2] = {"FieldLight8", "FieldDark8"};          // the area they are made from
constexpr float kWoodTreeX = -2.46f, kWoodTreeZ = -9.5f, kWoodGround = 3.f;  // its tree with others all round, its ground

uint32_t U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint32_t BE32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

std::vector<uint8_t> Yaz0(const uint8_t* b, size_t n) {
    std::vector<uint8_t> out;
    if (n < 16 || std::memcmp(b, "Yaz0", 4)) return out;
    const uint32_t size = BE32(b + 4);
    out.reserve(size);
    size_t i = 16;
    while (out.size() < size && i < n) {
        const uint8_t code = b[i++];
        for (int bit = 0; bit < 8 && out.size() < size && i < n; bit++) {
            if (code & (0x80 >> bit)) { out.push_back(b[i++]); continue; }
            if (i + 1 >= n) return {};
            const uint8_t b1 = b[i], b2 = b[i + 1];
            i += 2;
            const size_t dist = (size_t(b1 & 0xF) << 8 | b2) + 1;
            size_t cnt = b1 >> 4;
            if (!cnt) { if (i >= n) return {}; cnt = size_t(b[i++]) + 0x12; } else cnt += 2;
            if (dist > out.size()) return {};
            for (size_t k = 0; k < cnt && out.size() < size; k++) out.push_back(out[out.size() - dist]);
        }
    }
    return out;
}
// a little-endian SARC's files by their names' hashes, and the hash's key
bool Sarc(const std::vector<uint8_t>& d, std::map<uint32_t, std::pair<uint32_t, uint32_t>>& files, uint32_t& key) {
    if (d.size() < 0x20 || std::memcmp(d.data(), "SARC", 4)) return false;
    const uint32_t hdr = d[4] | d[5] << 8, data = U32(&d[0xC]);
    if (hdr + 12 > d.size() || std::memcmp(&d[hdr], "SFAT", 4)) return false;
    const uint32_t count = d[hdr + 6] | d[hdr + 7] << 8;
    key = U32(&d[hdr + 8]);
    for (uint32_t i = 0; i < count && hdr + 12 + 16 * i + 16 <= d.size(); i++) {
        const uint8_t* e = &d[hdr + 12 + 16 * i];
        const uint32_t s = data + U32(e + 8), t = data + U32(e + 12);
        if (s <= t && t <= d.size()) files[U32(e)] = {s, t};
    }
    return true;
}
uint32_t SarcHash(const std::string& name, uint32_t key) { uint32_t h = 0; for (unsigned char c : name) h = h * key + c; return h; }

// a little-endian BYAML (version 1): dictionaries, arrays, strings, numbers
struct Byaml {
    const std::vector<uint8_t>& b;
    std::vector<std::string> keys, strings;
    explicit Byaml(const std::vector<uint8_t>& d) : b(d) {
        if (b.size() < 16) return;
        keys = Table(U32(&b[4]));
        strings = Table(U32(&b[8]));
    }
    std::vector<std::string> Table(uint32_t o) const {
        std::vector<std::string> t;
        if (!o || o + 4 > b.size()) return t;
        const uint32_t n = U32(&b[o]) >> 8;
        for (uint32_t i = 0; i < n && o + 4 + 4 * i + 4 <= b.size(); i++) {
            const uint32_t s = o + U32(&b[o + 4 + 4 * i]);
            std::string v;
            for (uint32_t k = s; k < b.size() && b[k]; k++) v.push_back(static_cast<char>(b[k]));
            t.push_back(v);
        }
        return t;
    }
    uint32_t Root() const { return b.size() >= 16 ? U32(&b[12]) : 0; }
    // a dictionary's value for key: its type and raw value, false when none
    bool Get(uint32_t dict, const char* key, int& type, uint32_t& value) const {
        if (!dict || dict + 4 > b.size() || b[dict] != 0xC1) return false;
        const uint32_t n = U32(&b[dict]) >> 8;
        for (uint32_t i = 0; i < n && dict + 4 + 8 * i + 8 <= b.size(); i++) {
            const uint8_t* e = &b[dict + 4 + 8 * i];
            const uint32_t k = U32(e) & 0xFFFFFF;
            if (k < keys.size() && keys[k] == key) { type = e[3]; value = U32(e + 4); return true; }
        }
        return false;
    }
    // an array's entries (type, raw value)
    std::vector<std::pair<int, uint32_t>> Items(uint32_t arr) const {
        std::vector<std::pair<int, uint32_t>> v;
        if (!arr || arr + 4 > b.size() || b[arr] != 0xC0) return v;
        const uint32_t n = U32(&b[arr]) >> 8, vo = arr + 4 + ((n + 3) & ~3u);
        for (uint32_t i = 0; i < n && vo + 4 * i + 4 <= b.size(); i++) v.push_back({b[arr + 4 + i], U32(&b[vo + 4 * i])});
        return v;
    }
    std::string Str(int type, uint32_t v) const { return type == 0xA0 && v < strings.size() ? strings[v] : std::string(); }
    static float Num(int type, uint32_t v) { float f; std::memcpy(&f, &v, 4); return type == 0xD2 ? f : type == 0xD1 ? static_cast<float>(static_cast<int32_t>(v)) : 0.f; }
};

std::vector<uint8_t> RomFile(const std::string& path) {
    size_t n = 0;
    uint8_t* p = albw_romfs_file(path.c_str(), &n);
    std::vector<uint8_t> v;
    if (p) { v.assign(p, p + n); std::free(p); }
    return v;
}

// a slot's heap for terrain of n bytes: the bytes, the resource and the model made from them (measured, 2026-12-20: 1.05-1.6 times the bytes, 50 KB over at most; PWR_ALBW_NEIGHBOUR_LOG shows "heap used"),
// in 64 KB steps, never past kSlotSize
// H39: PWR_ALBW_NEIGHBOUR_HEAP=loose gives the old size (terrain x1.5 + 512 KB); the default (tight) is terrain x1.25 + 256 KB, or, once an area of that
// size has been loaded, what it measured (heap used + 64 KB), whichever is larger.
std::map<uint32_t, uint32_t> g_heap_used;   // terrain bytes -> measured heap use
bool HeapLoose() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_HEAP"); return e && std::strcmp(e, "loose") == 0; }();
    return v;
}
uint32_t HeapSizeFor(uint32_t n) {
    uint64_t want;
    if (HeapLoose()) want = static_cast<uint64_t>(n) * 3 / 2 + 0x80000u;
    else {
        want = static_cast<uint64_t>(n) * 5 / 4 + 0x40000u;
        const auto it = g_heap_used.find(n);
        if (it != g_heap_used.end()) want = std::max<uint64_t>(want, static_cast<uint64_t>(it->second) + 0x10000u);
    }
    const uint32_t r = static_cast<uint32_t>((want + 0xFFFFu) & ~0xFFFFull);
    return r > kSlotSize ? kSlotSize : r;
}

// the areas of both overworlds (worker thread)
void ReadAreas() {
    std::vector<Area> got;
    std::set<std::pair<int, int>> layout;
    static const struct { const char* course; int number; char letter; } kCourses[] = {{"FieldLight", 0, 'o'}, {"FieldDark", 1, 'u'}};
    for (const auto& c : kCourses) {
        const std::vector<uint8_t> cb = RomFile(std::string("World/Byaml/") + c.course + "_course.byaml");
        if (cb.empty()) { std::fprintf(stderr, "albw: neighbours: no %s_course.byaml\n", c.course); continue; }
        const Byaml course(cb);
        int t; uint32_t v;
        if (!course.Get(course.Root(), "SET", t, v) || t != 0xC0) continue;
        for (const auto& [et, ev] : course.Items(v)) {
            if (et != 0xC1) continue;
            int nt, pt; uint32_t nv, pv;
            if (!course.Get(ev, "NME", nt, nv) || !course.Get(ev, "POS", pt, pv) || pt != 0xC0) continue;
            const std::string name = course.Str(nt, nv);
            if (name.rfind(c.course, 0) != 0) continue;
            const int number = std::atoi(name.c_str() + std::strlen(c.course));
            if (number >= 1) layout.insert({c.number, number - 1});
            const auto pos = course.Items(pv);
            if (number < 1 || pos.size() < 3) continue;
            // the area's own terrain model: a fld_<letter>_XX named in its archive, stored as World/MapActor/<name>.bch
            const std::vector<uint8_t> szs = RomFile("Archive/" + name + ".szs");
            const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
            std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
            uint32_t key = 0;
            if (!Sarc(arc, files, key)) continue;
            std::vector<std::string> own;
            const std::string pre = std::string("fld_") + c.letter + "_";
            for (size_t i = 0; i + pre.size() + 3 < arc.size(); i++) {
                if (std::memcmp(&arc[i], pre.data(), pre.size())) continue;
                const char* h = reinterpret_cast<const char*>(&arc[i + pre.size()]);
                if (!std::isxdigit(static_cast<unsigned char>(h[0])) || !std::isxdigit(static_cast<unsigned char>(h[1])) || h[2] != 0) continue;
                const std::string m = pre + std::string(h, 2);
                if (files.count(SarcHash("World/MapActor/" + m + ".bch", key)) && std::find(own.begin(), own.end(), m) == own.end()) own.push_back(m);
            }
            if (own.size() != 1) { if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s: %zu terrain models, left out\n", name.c_str(), own.size()); continue; }
            // its place in the area (the stage file; 0 but for the 4th areas)
            float ox = 0.f, oz = 0.f;
            {
                const std::vector<uint8_t> sb = RomFile("World/Byaml/" + name + "_stage.byaml");
                const Byaml stage(sb);
                int ot; uint32_t ov;
                bool ok = false;
                if (stage.Get(stage.Root(), "Objs", ot, ov) && ot == 0xC0)
                    for (const auto& [it, iv] : stage.Items(ov)) {
                        int mt, st; uint32_t mv, sv;
                        if (it != 0xC1 || !stage.Get(iv, "NME", mt, mv) || stage.Str(mt, mv) != own[0] || !stage.Get(iv, "SRT", st, sv)) continue;
                        const auto srt = stage.Items(sv);
                        if (srt.size() < 9) break;
                        float f[9];
                        for (int k = 0; k < 9; k++) f[k] = Byaml::Num(srt[k].first, srt[k].second);
                        ok = std::fabs(f[0] - 1) < 1e-3f && std::fabs(f[1] - 1) < 1e-3f && std::fabs(f[2] - 1) < 1e-3f &&
                             std::fabs(f[3]) < 1e-3f && std::fabs(f[4]) < 1e-3f && std::fabs(f[5]) < 1e-3f;
                        ox = f[6]; oz = f[8];
                        break;
                    }
                if (!ok) { if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s: %s not placed plainly, left out\n", name.c_str(), own[0].c_str()); continue; }
            }
            Area a;
            a.course = c.number;
            a.scene = number - 1;
            a.x = Byaml::Num(pos[0].first, pos[0].second) + ox;
            a.z = Byaml::Num(pos[2].first, pos[2].second) + oz;
            const auto half = [](float v) { return static_cast<long>(std::lround(v)) % 32 == 0 ? 32.f : 16.f; };
            a.hx = half(a.x); a.hz = half(a.z);
            a.model = own[0];
            a.archive = name;
            { const auto mf = files.find(SarcHash("World/MapActor/" + own[0] + ".bch", key)); a.bytes = mf != files.end() ? mf->second.second - mf->second.first : 0; }
            got.push_back(a);
        }
    }
    // a model two areas of a course name (an alternate version of an area) is left out
    std::vector<Area> keep;
    for (const auto& a : got) {
        int same = 0;
        for (const auto& b : got) same += b.course == a.course && b.model == a.model;
        if (same == 1) keep.push_back(a);
    }
    std::sort(keep.begin(), keep.end(), [](const Area& p, const Area& q) { return p.course != q.course ? p.course < q.course : p.scene < q.scene; });
    std::fprintf(stderr, "albw: neighbours: %zu overworld areas read from the game's files\n", keep.size());
    for (int cn = 0; cn < 2; cn++) {
        uint64_t total = 0, heaps = 0, biggest = 0; int cnt = 0;
        for (const auto& a : keep) if (a.course == cn) { total += a.bytes; heaps += HeapSizeFor(a.bytes); biggest = std::max<uint64_t>(biggest, a.bytes); cnt++; }
        std::fprintf(stderr, "albw: neighbours: course %d: %d areas, terrain %.2f MB (largest %.2f MB), heaps %.2f MB of the block's %.2f MB\n", cn, cnt, total / 1048576.0, biggest / 1048576.0,
                     heaps / 1048576.0, (kBlockSize - (kHeaps - kBlock)) / 1048576.0);
    }
    for (int i = 0; i < static_cast<int>(std::size(kWoods)); i++) {   // (last: a state's slots know the areas by their places here)
        const Wood& w = kWoods[i];
        for (size_t k = 0; k < keep.size(); k++) {
            if (keep[k].wood >= 0 || keep[k].course != w.course || keep[k].archive != kWoodFrom[w.course]) continue;
            Area a = keep[k];
            a.scene = -1; a.wood = i;
            a.x = (w.x0 + w.x1) / 2; a.z = (w.z0 + w.z1) / 2; a.hx = (w.x1 - w.x0) / 2; a.hz = (w.z1 - w.z0) / 2;
            keep.push_back(a);
            break;
        }
    }
    std::lock_guard<std::mutex> g(areas_lock);
    areas = std::move(keep);
    on_map = std::move(layout);
    areas_state = 2;
}

// ---- calls into the game (from the hook, on the game's thread) ----
uint32_t Call(const CPU& at, uint32_t pc, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    CPU k = at;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = a2; k.r[3] = a3;
    k.r[13] = (at.r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc & ~1u;
    k.thumb = pc & 1;
    rt_run(&k);
    return k.r[0];
}
uint32_t VCall(const CPU& at, uint32_t obj, uint32_t slot, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    return Call(at, rd32(rd32(obj) + slot), obj, a1, a2, a3);
}
// a SafeString in the scratch area at `at` for the chars written after it
uint32_t PutString(uint32_t& at, const std::string& s) {
    const uint32_t obj = at, chars = at + 8;
    wr32(obj, kSafeStringVt);
    wr32(obj + 4, chars);
    std::memcpy(g_mem + chars, s.c_str(), s.size() + 1);
    at = (chars + static_cast<uint32_t>(s.size()) + 1 + 7) & ~7u;
    return obj;
}

bool BlockFree() {   // no memory of the game's in the block (checked once: the game's 64 MB keep far below it)
    static int ok = -1;
    if (ok >= 0) return ok != 0;
    uint32_t base[256], size[256], state[256];
    const int n = k_region_list(base, size, state, 256);
    ok = 1;
    for (int i = 0; i < n; i++)
        if (base[i] < kBlock + kBlockSize && base[i] + size[i] > kBlock) {
            std::fprintf(stderr, "albw: neighbours: the game has memory at %08x (%x bytes), where they would go: none\n", base[i], size[i]);
            ok = 0;
        }
    return ok != 0;
}
bool Ready() {
    if (!BlockFree()) return false;
    if (k_region_state(kBlock) == 0) k_add_region(kBlock, kBlockSize, 3, 7);   // (again after a state loaded without it)
    if (rd32(kBlock) != kMagic) {   // the block new (or not this file's): its slots free
        wr32(kBlock, kMagic);
        for (int i = 0; i < kSlots; i++) { WriteSlot(i, SlotRec{-1, 0, 0, 0, 0, 0, 0}); SetTrees(i, 0, 0); }
    }
    return true;
}

unsigned frame_no = 0;
unsigned area_change_frame = ~0u;   // (PWR_ALBW_NEIGHBOUR_VRAMLOG: the frame of the last area change)
// PWR_ALBW_NEIGHBOUR_VRAMLOG=1 (diagnostic H31, off unless set): the game's VRAM banks (the allocator 001B7C24 bumps +8 of the block at self+0x20 / +0x24; the block:
// +0 base, +4 size, +8 next free). self is *(*literal 0x00233F24): the object the BCH set-up 0x0023387C allocates raw data from (bank 0x20000 / 0x30000).
bool VramLogOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_VRAMLOG"); const bool on = e && *e == '1'; if (on) std::fprintf(stderr, "albw: neighbours: PWR_ALBW_NEIGHBOUR_VRAMLOG=1: VRAM ranges of our draws watched, bank pointers logged\n"); return on; }(); return v; }
void BankLog(const char* why) {
    if (!VramLogOn()) return;
    const uint32_t g = rd32(Rel(0x00233F24u)), self = g ? rd32(g) : 0;
    if (!self) { std::fprintf(stderr, "albw: neighbours: VRAMLOG banks (%s) frame %u: literal %08x -> global %08x -> self %08x (not usable)\n", why, frame_no, Rel(0x00233F24u), g, self); return; }
    const uint32_t a = rd32(self + 0x20), b = rd32(self + 0x24);
    std::fprintf(stderr, "albw: neighbours: VRAMLOG banks (%s) frame %u: self %08x; bank A(0x20000) blk %08x: base %08x size %08x next %08x limit %08x; bank B(0x30000) blk %08x: base %08x size %08x next %08x limit %08x; 0x233F28 -> %08x, 0x233F34 -> %08x\n",
                 why, frame_no, self, a, a ? rd32(a) : 0, a ? rd32(a + 4) : 0, a ? rd32(a + 8) : 0, a ? rd32(a) + rd32(a + 4) : 0,
                 b, b ? rd32(b) : 0, b ? rd32(b + 4) : 0, b ? rd32(b + 8) : 0, b ? rd32(b) + rd32(b + 4) : 0,
                 rd32(rd32(Rel(0x00233F28u))), rd32(rd32(Rel(0x00233F34u))));
}
// PWR_ALBW_NEIGHBOUR_NOREUSE=1 (a test, off unless set): within one course a loaded area's range is never freed and never given to another area: an area
// that does not fit is skipped (logged) instead of evicting one. The ranges (and the slots' records of them) are let go only once the course is left.
uint64_t noreuse_release = 0;   // (NOREUSE: slots of a state kept from the base's fixed 6.5 MB layout, freed once to be made again: their ranges are let go after 3 frames, they are no area's)
bool NoReuse() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_NOREUSE"); const bool on = e && *e == '1'; if (on) std::fprintf(stderr, "albw: neighbours: PWR_ALBW_NEIGHBOUR_NOREUSE=1: no area is unloaded and no range reused within a course\n"); return on; }(); return v; }
struct FreedRange { uint32_t base, size, frame; int area; };
std::vector<FreedRange> freed_ranges;   // (instrumentation: freed ranges, to log when one is reused, to line up with pica.c's jump-cap summary)

// a model in the scene's model list (*0x70B960 +0x50: sead list nodes {prev, next}, the model's node at its +0x10)
bool InScene(uint32_t model) {
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene < 0x00100000u || !k_region_state(scene)) return false;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) return false;
        if (n - 0x10 == model) return true;
        n = rd32(n + 4);
    }
    return false;
}
// after a state loaded: the slots whose models its scene does not hold (a state from before they were made, or from
// another build) are forgotten, never destroyed (their memory is not the game's any more)
void CheckAfterLoad() {
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0) continue;
        const bool ok = s.size && s.heap >= s.base && s.heap < s.base + s.size && s.model && InScene(s.model);
        if (!ok) {
            if (dbg > 0 && (s.heap || s.model)) std::fprintf(stderr, "albw: neighbours: slot %d forgotten after a state loaded (its model not in the scene)\n", i);
            WriteSlot(i, SlotRec{-1, 0, 0, 0, 0, 0, 0});
            SetTrees(i, 0, 0);
        }
    }
}

void SlotFree(const CPU& at, int i, const char* why) {
    SlotRec s = ReadSlot(i);
    if (s.area < 0) return;
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = s.heap ? Call(at, kSetCurrentHeap, mgr, s.heap) : 0;
    if (s.model) VCall(at, s.model, 0);        // ~Model: out of the scene, the render list, the list draws
    if (s.res) VCall(at, s.res, 0x0C);         // the resource's deleting destructor
    if (s.heap) Call(at, kSetCurrentHeap, mgr, prev);
    if (dbg > 0 && areas_state.load() == 2) {   // (no areas_lock: FrameHook holds it here, and the list stays as it is once read)
        std::fprintf(stderr, "albw: neighbours: %s unloaded (%s) from slot %d (%u KB, range %08x, frame %u)\n", s.area < static_cast<int>(areas.size()) ? areas[s.area].archive.c_str() : "?", why, i, s.size >> 10, s.base, frame_no);
    }
    WriteSlot(i, SlotRec{-1, 0, 0, 0, frame_no, s.base, s.size});
    SetTrees(i, 0, 0);
    if (s.size) { freed_ranges.push_back({s.base, s.size, frame_no, s.area}); if (freed_ranges.size() > 64) freed_ranges.erase(freed_ranges.begin()); }
}

// ---- a terrain model cut to its area's square (albw-native's clip_to_square): a model reaches a few units past its
// square (what the game shows while it scrolls to the next area), and drawn there it showed through the game's own
// ground where that writes no depth (the sand below Link's house tinted green by the area south of it, 2026-12-09).
// Per connected piece of a mesh (triangles joined by shared vertices, or touching): a small one (8 units across at most: a tree, a
// rock, a fence) is kept or dropped whole by its middle, so nothing on the edge is sliced; a large one (the ground) per
// triangle, kept when it overlaps the square, then its vertices past the square moved onto the edge. A dropped triangle
// becomes degenerate (its three indices the first vertex). ----
// ---- diagnostics for the slabs in the headset (H22, 2026-12-20; all off unless set) ----
// PWR_ALBW_NEIGHBOUR_TINT=1: each area's draws take the colour of a palette by its index in the area table (shown by the fragment shader, pica.frag u.tint),
// the palette logged at each load. PWR_ALBW_NEIGHBOUR_CHECK=1: a sample of each slot's draws (pica.c pica_neighbour_check: the vertices through the game's
// shader), the model's matrix words against what they were at load, and where the buffers of a draw are.
bool TintOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_TINT"); return e && *e == '1'; }(); return v; }
bool CheckOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_CHECK"); return e && *e == '1'; }(); return v; }
struct Colour { const char* name; float r, g, b; };
constexpr Colour kPalette[12] = {{"red", 1, 0, 0}, {"green", 0, 1, 0}, {"blue", 0, .25f, 1}, {"yellow", 1, 1, 0}, {"magenta", 1, 0, 1}, {"cyan", 0, 1, 1},
                                 {"orange", 1, .5f, 0}, {"white", 1, 1, 1}, {"purple", .5f, 0, 1}, {"pink", 1, .55f, .75f}, {"lime-yellow", .6f, 1, 0}, {"teal", 0, .6f, .5f}};
constexpr uint32_t kSnapAt = 0x80, kSnapLen = 0xC0;   // the model's words kept: its local matrix and what follows
struct Snap { bool ok = false; uint8_t load[kSnapLen], rep[kSnapLen]; };
Snap snaps[64];
struct Acc { bool active = false; unsigned frame = 0, next = 0, draws = 0; uint64_t verts = 0; float ndc[6], obj[6]; uint32_t bad_w = 0, far_ndc = 0; std::string srcs; };
Acc accs[64];
std::mutex acc_lock;
int SlotOfVa(uint32_t va) {
    if (va < kHeaps || va >= kBlock + kBlockSize) return -1;
    // (H45) the draws of a frame ask 5 times each, ~1000 draws: the last answer is kept (for the slot table as it was: slot_gen, and the frame)
    struct Last { uint32_t lo = 0, hi = 0; int slot = -1; unsigned gen = 0, frame = ~0u; };
    static thread_local Last last;
    if (va >= last.lo && va < last.hi && last.gen == slot_gen.load(std::memory_order_relaxed) && last.frame == frame_no) return last.slot;
    for (int i = 0; i < kSlots && i < 64; i++) {
        const SlotRec s = ReadSlot(i);
        if (!s.size || va < s.base || va >= s.base + s.size) continue;
        last.lo = s.base; last.hi = s.base + s.size; last.slot = s.area >= 0 ? i : -1; last.gen = slot_gen.load(std::memory_order_relaxed); last.frame = frame_no;
        return last.slot;
    }
    return -1;
}
void LogPalette(int ai, const Area& a) {
    if (TintOn()) std::fprintf(stderr, "albw: neighbours: TINT: area %d %s (course %d scene %d) -> %s\n", ai, a.archive.c_str(), a.course, a.scene, kPalette[ai % 12].name);
}
void LogMatrix(const char* why, int i, const Snap& sn, const uint8_t* now) {
    const SlotRec s = ReadSlot(i);
    float lm[12], ln[12]; std::memcpy(lm, sn.load, 48); std::memcpy(ln, now, 48);
    int ndiff = 0; for (uint32_t k = 0; k < kSnapLen; k += 4) ndiff += std::memcmp(sn.load + k, now + k, 4) != 0;
    const char* nm = s.area >= 0 && s.area < static_cast<int>(areas.size()) ? areas[s.area].archive.c_str() : "?";
    std::fprintf(stderr, "albw: neighbours: CHECK %s frame %u: slot %d %s model %08x local at load t (%.2f %.2f %.2f), now t (%.2f %.2f %.2f), diag now (%.3f %.3f %.3f), %d of %u words differ from load\n",
                 why, frame_no, i, nm, s.model, lm[3], lm[7], lm[11], ln[3], ln[7], ln[11], ln[0], ln[5], ln[10], ndiff, kSnapLen / 4);
}
// at a load: the model's words as the area table placed it
void SnapTake(int i, uint32_t model) {
    if (!CheckOn() || i < 0 || i >= 64) return;
    std::memcpy(snaps[i].load, g_mem + model + kSnapAt, kSnapLen); std::memcpy(snaps[i].rep, snaps[i].load, kSnapLen); snaps[i].ok = true;
    accs[i] = Acc{};
    LogMatrix("load", i, snaps[i], snaps[i].load);
}
// each frame (areas_lock held): a model's words that moved, a sample's line; at an area change every slot's matrix
void CheckFrame(bool area_change, float lx, float lz) {
    if (!CheckOn()) return;
    if (area_change) std::fprintf(stderr, "albw: neighbours: CHECK area change at frame %u: Link at (%.1f, %.1f); the areas and matrices in use\n", frame_no, lx, lz);
    for (int i = 0; i < kSlots && i < 64; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || !s.model || !snaps[i].ok) continue;
        uint8_t now[kSnapLen]; std::memcpy(now, g_mem + s.model + kSnapAt, kSnapLen);
        if (area_change) {
            const Area& a = areas[s.area];
            std::fprintf(stderr, "albw: neighbours: CHECK   slot %d area %d %s origin (%.1f, %.1f) half (%.1f, %.1f) tint %s\n", i, s.area, a.archive.c_str(), a.x, a.z, a.hx, a.hz, kPalette[s.area % 12].name);
            LogMatrix("matrices", i, snaps[i], now);
        } else if (std::memcmp(now, snaps[i].rep, kSnapLen)) { LogMatrix("MATRIX MOVED", i, snaps[i], now); std::memcpy(snaps[i].rep, now, kSnapLen); }
        std::lock_guard<std::mutex> g(acc_lock);
        Acc& ac = accs[i];
        if (!ac.active || frame_no <= ac.frame || !ac.draws) continue;
        const Area& a = areas[s.area];
        float m[12]; std::memcpy(m, now, 48);
        // attribute 0 as fetched (before the shader's scale, if any) plus the model's translation: a guess at the world place, x and z against the area's square
        const float wx0 = ac.obj[0] + m[3], wx1 = ac.obj[1] + m[3], wz0 = ac.obj[4] + m[11], wz1 = ac.obj[5] + m[11];
        const float mx = a.hx * .5f, mz = a.hz * .5f;
        const bool out_sq = wx0 < a.x - a.hx - mx || wx1 > a.x + a.hx + mx || wz0 < a.z - a.hz - mz || wz1 > a.z + a.hz + mz;
        const bool out_view = ac.bad_w || ac.far_ndc;
        std::fprintf(stderr, "albw: neighbours: CHECK sample frame %u slot %d %s: %u draws %llu verts; ndc x [%.2f %.2f] y [%.2f %.2f] w [%.1f %.1f], %u w<=0, %u |ndc|>8%s; obj x [%.1f %.1f] y [%.1f %.1f] z [%.1f %.1f] + model t (%.1f %.1f %.1f) = world x [%.1f %.1f] z [%.1f %.1f] against square x [%.1f %.1f] z [%.1f %.1f]%s; buffers: %s\n",
                     ac.frame, i, a.archive.c_str(), ac.draws, static_cast<unsigned long long>(ac.verts), ac.ndc[0], ac.ndc[1], ac.ndc[2], ac.ndc[3], ac.ndc[4], ac.ndc[5], ac.bad_w, ac.far_ndc, out_view ? " (FAR)" : "",
                     ac.obj[0], ac.obj[1], ac.obj[2], ac.obj[3], ac.obj[4], ac.obj[5], m[3], m[7], m[11], wx0, wx1, wz0, wz1, a.x - a.hx, a.x + a.hx, a.z - a.hz, a.z + a.hz,
                     out_sq ? " (OUT of square)" : "", ac.srcs.c_str());
        ac.active = false; ac.draws = 0; ac.next = frame_no + 60;
    }
}

bool TriOverlaps(const float* x, const float* z, float hx, float hz) {
    if (std::max({x[0], x[1], x[2]}) < -hx || std::min({x[0], x[1], x[2]}) > hx ||
        std::max({z[0], z[1], z[2]}) < -hz || std::min({z[0], z[1], z[2]}) > hz) return false;
    for (int i = 0; i < 3; i++) {
        const int j = (i + 1) % 3, k = (i + 2) % 3;
        const float nx = z[j] - z[i], nz = x[i] - x[j];
        const float d = nx * x[i] + nz * z[i], dk = nx * x[k] + nz * z[k], r = std::fabs(nx) * hx + std::fabs(nz) * hz;
        if (dk >= d ? r < d : -r > d) return false;
    }
    return true;
}
uint32_t UfFind(std::vector<uint32_t>& p, uint32_t x) { while (p[x] != x) x = p[x] = p[p[x]]; return x; }
int CutToSquare(std::vector<uint8_t>& raw, const Area& a) {
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0) { std::fprintf(stderr, "albw: neighbours: %s: %s\n", a.model.c_str(), bf.error); bch_free(&bf); return -1; }
    int dropped = 0;
    constexpr float kPieceMax = 8.f;
    for (int mi = 0; mi < bf.model_count; mi++) {
        const BchModel* md = &bf.models[mi];
        std::vector<float> bones(static_cast<size_t>(md->bone_count + 1) * 12);
        bch_bone_world(md, reinterpret_cast<float(*)[12]>(bones.data()));
        for (int k = 0; k < md->mesh_count; k++) {
            const BchMesh* m = &md->meshes[k];
            const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            const uint32_t nv = m->vertex_count;
            if (!pa || !nv) continue;
            std::vector<float> vx(nv), vy(nv), vz(nv), box(static_cast<size_t>(nv) * 4);
            std::vector<uint32_t> par(nv);
            bool skinned = false;
            for (uint32_t i = 0; i < nv; i++) {
                float p[4];
                bch_vertex_attr(m, pa, i, p);
                vx[i] = p[0] + m->position_offset[0];
                vy[i] = p[1] + m->position_offset[1];
                vz[i] = p[2] + m->position_offset[2];
                par[i] = i;
            }
            const auto index = [&](const BchSubMesh* sm, uint32_t e) {
                const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                const uint32_t v = sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                return v < nv ? v : 0u;
            };
            for (int si = 0; si < m->submesh_count; si++) {   // rigid sub-meshes: their vertices in their bone's space
                const BchSubMesh* sm = &m->submeshes[si];
                skinned |= sm->skinning != 0;
                if (sm->skinning == 2 && sm->bone_count && sm->bones[0] < md->bone_count) {
                    const float* w = &bones[static_cast<size_t>(sm->bones[0]) * 12];
                    for (uint32_t e = 0; e < sm->index_count; e++) {
                        const uint32_t v = index(sm, e);
                        float p[4];
                        bch_vertex_attr(m, pa, v, p);
                        for (int q = 0; q < 3; q++) p[q] += m->position_offset[q];
                        vx[v] = w[0] * p[0] + w[1] * p[1] + w[2] * p[2] + w[3];
                        vy[v] = w[4] * p[0] + w[5] * p[1] + w[6] * p[2] + w[7];
                        vz[v] = w[8] * p[0] + w[9] * p[1] + w[10] * p[2] + w[11];
                    }
                }
            }
            for (int si = 0; si < m->submesh_count; si++) {   // the pieces: each triangle's vertices joined
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    const uint32_t r0 = UfFind(par, index(sm, t)), r1 = UfFind(par, index(sm, t + 1));
                    par[r1] = r0;
                    par[UfFind(par, index(sm, t + 2))] = r0;
                }
            }
            for (uint32_t i = 0; i < nv; i++) { box[4 * i] = box[4 * i + 2] = 1e30f; box[4 * i + 1] = box[4 * i + 3] = -1e30f; }
            for (uint32_t i = 0; i < nv; i++) {
                float* b = &box[4 * static_cast<size_t>(UfFind(par, i))];
                b[0] = std::min(b[0], vx[i]); b[1] = std::max(b[1], vx[i]);
                b[2] = std::min(b[2], vz[i]); b[3] = std::max(b[3], vz[i]);
            }
            {   // small pieces that touch, joined: a tree's crown is in parts with the same points at their seams and no
                // vertex shared, and each kept or dropped by its own middle, slivers of it lay over the trees at the edge (#9)
                std::map<std::array<int32_t, 3>, uint32_t> at;
                for (uint32_t i = 0; i < nv; i++) {
                    uint32_t a1 = UfFind(par, i);
                    const std::array<int32_t, 3> key{static_cast<int32_t>(std::lround(vx[i] * 64.f)), static_cast<int32_t>(std::lround(vy[i] * 64.f)),
                                                     static_cast<int32_t>(std::lround(vz[i] * 64.f))};
                    const auto [it, first] = at.try_emplace(key, i);
                    if (first) continue;
                    const uint32_t b1 = UfFind(par, it->second);
                    if (a1 == b1) continue;
                    float *ba = &box[4 * static_cast<size_t>(a1)], *bb = &box[4 * static_cast<size_t>(b1)];
                    const float u[4] = {std::min(ba[0], bb[0]), std::max(ba[1], bb[1]), std::min(ba[2], bb[2]), std::max(ba[3], bb[3])};
                    if (u[1] - u[0] > kPieceMax || u[3] - u[2] > kPieceMax) continue;   // (the ground, a row of trees: as they are)
                    par[a1] = b1;
                    std::copy(u, u + 4, bb);
                }
            }
            std::vector<uint8_t> big(nv, 0);
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                uint8_t* ix = raw.data() + (sm->indices - bf.data);
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    const uint32_t v[3] = {index(sm, t), index(sm, t + 1), index(sm, t + 2)};
                    const float* b = &box[4 * static_cast<size_t>(UfFind(par, v[0]))];
                    float cx, cz;
                    if (b[1] - b[0] <= kPieceMax && b[3] - b[2] <= kPieceMax) { cx = (b[0] + b[1]) / 2; cz = (b[2] + b[3]) / 2; }
                    else {
                        const float tx[3] = {vx[v[0]], vx[v[1]], vx[v[2]]}, tz[3] = {vz[v[0]], vz[v[1]], vz[v[2]]};
                        big[v[0]] = big[v[1]] = big[v[2]] = 1;
                        cx = cz = TriOverlaps(tx, tz, a.hx, a.hz) ? 0.f : 1e30f;
                    }
                    if (cx >= -a.hx && cx <= a.hx && cz >= -a.hz && cz <= a.hz) continue;
                    for (uint32_t c = 1; c < 3; c++) {
                        const uint32_t e = t + c;
                        if (sm->index_16bit) { ix[2 * e] = static_cast<uint8_t>(v[0]); ix[2 * e + 1] = static_cast<uint8_t>(v[0] >> 8); }
                        else ix[e] = static_cast<uint8_t>(v[0]);
                    }
                    dropped++;
                }
            }
            if (!pa->fixed && !skinned && m->vertices && pa->scale != 0) {   // the ground's vertices past the square onto its edge
                uint8_t* vb = raw.data() + (m->vertices - bf.data);
                for (uint32_t i = 0; i < nv; i++) {
                    if (!big[i]) continue;
                    float p[4];
                    bch_vertex_attr(m, pa, i, p);
                    const float lim[3] = {a.hx, 0, a.hz};
                    for (int c = 0; c < 3 && c < pa->components; c += 2) {
                        const float w = p[c] + m->position_offset[c];
                        if (w >= -lim[c] && w <= lim[c]) continue;
                        const float edge = (w > 0 ? lim[c] : -lim[c]) - m->position_offset[c];
                        float r = edge / pa->scale;
                        r = w > 0 ? std::floor(r) : std::ceil(r);
                        uint8_t* q = vb + static_cast<size_t>(i) * m->stride + pa->offset;
                        switch (pa->type) {
                        case BCH_TYPE_S8: reinterpret_cast<int8_t*>(q)[c] = static_cast<int8_t>(r); break;
                        case BCH_TYPE_U8: q[c] = static_cast<uint8_t>(r); break;
                        case BCH_TYPE_S16: { const int16_t v16 = static_cast<int16_t>(r); std::memcpy(q + 2 * c, &v16, 2); break; }
                        default: { const float f = edge / pa->scale; std::memcpy(q + 4 * c, &f, 4); break; }
                        }
                    }
                }
            }
        }
    }
    bch_free(&bf);
    return dropped;
}

// What the game culls a mesh by: boxes (middle, half its size: six floats) one after another, the whole mesh's, then those of
// its halves, their halves and so on down to its parts' (2 x parts - 1 in all). Found by what the points say they are: where
// the first is, and each part's. False when they are not there
struct Boxes { size_t first = 0; std::vector<size_t> part; };
bool FindBoxes(const std::vector<uint8_t>& raw, const BchFile& bf, const BchMesh* m, Boxes& out) {
    using Box = std::array<float, 6>;
    const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
    const size_t parts = static_cast<size_t>(m->submesh_count);
    std::vector<Box> want(parts + 1, Box{1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f});   // (least and most; the last: the whole)
    for (size_t s = 0; s < parts; s++) {
        const uint8_t* ix = raw.data() + (m->submeshes[s].indices - bf.data);
        for (uint32_t e = 0; e < m->submeshes[s].index_count; e++) {
            float p[4];
            bch_vertex_attr(m, pa, m->submeshes[s].index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e], p);
            for (const size_t w : {s, parts})
                for (int c = 0; c < 3; c++) { want[w][c] = std::min(want[w][c], p[c]); want[w][3 + c] = std::max(want[w][3 + c], p[c]); }
        }
    }
    const size_t nodes = 2 * parts - 1;
    const auto is = [&](size_t at, const Box& w) {
        float b[6];
        std::memcpy(b, &raw[at], 24);
        bool ok = true;
        for (int c = 0; c < 3; c++) ok = ok && std::fabs(b[c] - (w[c] + w[3 + c]) / 2) < .01f && std::fabs(b[3 + c] - (w[3 + c] - w[c]) / 2) < .01f;
        return ok;
    };
    for (size_t at = 0; at + nodes * 24 <= raw.size(); at += 4) {
        if (!is(at, want[parts])) continue;
        out.first = at;
        out.part.clear();
        for (size_t k = 0; k < nodes && out.part.size() < parts; k++)   // (the parts' in their order)
            if (is(at + k * 24, want[out.part.size()])) out.part.push_back(at + k * 24);
        if (out.part.size() == parts) return true;
    }
    return false;
}
// A wood out of its area's land: the points and triangles there are written over, as many as fit, the rest shut. The land's
// ground (grass: places, texture places, colors) becomes the square, the color as under trees but in the clearing; the trees'
// mesh, the one with the most points, the one tree on each of its places. The trees made, or -1
int MakeWood(std::vector<uint8_t>& raw, const Area& a) {
    const Wood& w = kWoods[a.wood];
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0 || bf.model_count < 1) { bch_free(&bf); return -1; }
    const BchModel* md = &bf.models[0];
    const BchMesh *trees = nullptr, *grass = nullptr;
    const auto plain = [](const BchMesh* m, uint32_t stride) {   // (places as three floats, as they are)
        const BchAttrib* p = bch_mesh_attr(m, BCH_ATTR_POSITION);
        bool ok = p && !p->fixed && p->type == BCH_TYPE_F32 && p->components == 3 && p->scale == 1.f && p->offset == 0 && m->stride == stride && m->vertices;
        for (int c = 0; c < 3; c++) ok = ok && m->position_offset[c] == 0.f;
        for (int s = 0; s < m->submesh_count; s++) ok = ok && m->submeshes[s].primitive == 0 && m->submeshes[s].skinning == 0;
        return ok;
    };
    for (int k = 0; k < md->mesh_count; k++) {
        const BchMesh* m = &md->meshes[k];
        if (!trees || m->vertex_count > trees->vertex_count) trees = m;
        const char* name = m->material < md->material_count ? md->materials[m->material].name : nullptr;
        if (name && !std::strcmp(name, "m_o_grassA")) grass = m;
    }
    const BchAttrib* color = grass ? bch_mesh_attr(grass, BCH_ATTR_COLOR) : nullptr;
    const BchAttrib* uv = grass ? bch_mesh_attr(grass, BCH_ATTR_TEXCOORD0) : nullptr;
    const bool known = trees && grass && trees != grass && plain(trees, 32) && plain(grass, 28) && grass->vertex_count >= 12 && color && !color->fixed &&
                       color->type == BCH_TYPE_U8 && uv && !uv->fixed && uv->type == BCH_TYPE_F32 && uv->scale == 1.f;
    if (!known) { std::fprintf(stderr, "albw: neighbours: %s's land is not made as expected: no forest from it\n", a.archive.c_str()); bch_free(&bf); return -1; }
    const auto index = [&](const BchSubMesh* sm, uint32_t e) {
        const uint8_t* ix = raw.data() + (sm->indices - bf.data);
        return sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : static_cast<uint32_t>(ix[e]);
    };
    const auto set_index = [&](const BchSubMesh* sm, uint32_t e, uint32_t v) {
        uint8_t* ix = raw.data() + (sm->indices - bf.data);
        if (sm->index_16bit) { ix[2 * e] = static_cast<uint8_t>(v); ix[2 * e + 1] = static_cast<uint8_t>(v >> 8); } else ix[e] = static_cast<uint8_t>(v);
    };
    // the one tree: the pieces (triangles with corners at the same places) about its middle
    const uint32_t nv = trees->vertex_count, st = trees->stride;
    uint8_t* tv = raw.data() + (trees->vertices - bf.data);
    const auto at = [&](uint32_t v) { std::array<float, 3> p; std::memcpy(p.data(), tv + static_cast<size_t>(v) * st, 12); return p; };
    std::vector<uint32_t> par(nv);
    std::map<std::array<int32_t, 3>, uint32_t> places;
    for (uint32_t i = 0; i < nv; i++) {
        const auto p = at(i);
        par[i] = places.try_emplace({static_cast<int32_t>(std::lround(p[0] * 64.f)), static_cast<int32_t>(std::lround(p[1] * 64.f)), static_cast<int32_t>(std::lround(p[2] * 64.f))}, i).first->second;
    }
    uint32_t room = 0;   // (triangles)
    for (int s = 0; s < trees->submesh_count; s++) {
        const BchSubMesh* sm = &trees->submeshes[s];
        room += sm->index_count / 3;
        for (uint32_t e = 0; e + 2 < sm->index_count; e += 3) {
            if (index(sm, e) >= nv || index(sm, e + 1) >= nv || index(sm, e + 2) >= nv) { bch_free(&bf); return -1; }
            const uint32_t r0 = UfFind(par, index(sm, e));
            par[UfFind(par, index(sm, e + 1))] = r0;
            par[UfFind(par, index(sm, e + 2))] = r0;
        }
    }
    std::vector<std::array<float, 4>> box(nv, {1e30f, -1e30f, 1e30f, -1e30f});
    for (uint32_t i = 0; i < nv; i++) {
        const auto p = at(i);
        auto& b = box[UfFind(par, i)];
        b = {std::min(b[0], p[0]), std::max(b[1], p[0]), std::min(b[2], p[2]), std::max(b[3], p[2])};
    }
    const auto of_tree = [&](uint32_t v) {
        const auto& b = box[UfFind(par, v)];
        return std::hypot((b[0] + b[1]) / 2 - kWoodTreeX, (b[2] + b[3]) / 2 - kWoodTreeZ) < 1.75f && b[0] > kWoodTreeX - 2.75f && b[1] < kWoodTreeX + 2.75f &&
               b[2] > kWoodTreeZ - 2.75f && b[3] < kWoodTreeZ + 2.75f;
    };
    std::vector<uint8_t> points;                  // (its points' bytes, and its triangles by them)
    std::vector<uint32_t> tris;
    std::map<uint32_t, uint32_t> mine;
    for (int s = 0; s < trees->submesh_count; s++)
        for (uint32_t e = 0; e < trees->submeshes[s].index_count / 3 * 3; e++) {
            const uint32_t v = index(&trees->submeshes[s], e);
            if (!of_tree(v)) continue;            // (a triangle's corners are of one piece: all three or none)
            const auto [it, first] = mine.try_emplace(v, static_cast<uint32_t>(mine.size()));
            if (first) points.insert(points.end(), tv + static_cast<size_t>(v) * st, tv + static_cast<size_t>(v + 1) * st);
            tris.push_back(it->second);
        }
    const uint32_t np = static_cast<uint32_t>(mine.size()), nt = static_cast<uint32_t>(tris.size()) / 3;
    if (nt < 100 || nt > 400) { std::fprintf(stderr, "albw: neighbours: %s: the tree is not where it was (%u triangles): no forest from it\n", a.archive.c_str(), nt); bch_free(&bf); return -1; }
    // where they stand, those nearest the land Link walks first (there may be more than fit)
    std::vector<std::array<float, 3>> stand;
    for (int j = -60; j <= 60; j++) {
        const float z = w.tz + 3.f * static_cast<float>(j);
        if (z < w.z0 || z >= w.z1 || (z > w.gap0 && z < w.gap1)) continue;
        for (int i = -60; i <= 60; i++) {
            const float x = w.tx + 3.f * static_cast<float>(i) + (j & 1 ? 1.5f : 0.f);
            if (x >= w.x0 && x < w.x1) stand.push_back({std::hypot(std::max(-128.f - x, 0.f), std::max(-128.f - z, 0.f)), x - a.x, z - a.z});
        }
    }
    std::stable_sort(stand.begin(), stand.end(), [](const auto& p, const auto& q) { return p[0] < q[0]; });
    const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(stand.size()), std::min(nv / np, room / nt));
    std::sort(stand.begin(), stand.begin() + n, [](const auto& p, const auto& q) { return p[2] != q[2] ? p[2] < q[2] : p[1] < q[1]; });   // (by rows: a part's trees side by side)
    Boxes tb, gb;
    if (!FindBoxes(raw, bf, trees, tb) || !FindBoxes(raw, bf, grass, gb)) {
        std::fprintf(stderr, "albw: neighbours: %s: what its land is culled by was not found: no forest from it\n", a.archive.c_str());
        bch_free(&bf);
        return -1;
    }
    const float all[6] = {0.f, kWoodGround + 2.f, 0.f, a.hx + 2.f, 2.1f, a.hz + 2.f};
    for (size_t k = 0; k < tb.part.size() * 2 - 1; k++) std::memcpy(&raw[tb.first + k * 24], all, 24);
    for (size_t k = 0; k < gb.part.size() * 2 - 1; k++) std::memcpy(&raw[gb.first + k * 24], all, 24);
    for (uint32_t k = 0; k < n; k++)
        for (uint32_t i = 0; i < np; i++) {
            uint8_t* q = tv + static_cast<size_t>(k * np + i) * st;
            std::memcpy(q, &points[static_cast<size_t>(i) * st], st);
            float p[3];
            std::memcpy(p, q, 12);
            p[0] += stand[k][1] - kWoodTreeX; p[2] += stand[k][2] - kWoodTreeZ;
            std::memcpy(q, p, 12);
        }
    uint32_t put = 0;
    for (int s = 0; s < trees->submesh_count; s++) {
        const uint32_t from = put / nt;
        for (uint32_t e = 0; e + 2 < trees->submeshes[s].index_count; e += 3, put++)
            for (uint32_t c = 0; c < 3; c++) set_index(&trees->submeshes[s], e + c, put < n * nt ? put / nt * np + tris[put % nt * 3 + c] : 0u);
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};   // the part's own box: about its trees (one with none: out of every view)
        for (uint32_t k = from; k < n && k * nt < put; k++)
            for (int c = 0; c < 2; c++) { lo[c] = std::min(lo[c], stand[k][1 + c]); hi[c] = std::max(hi[c], stand[k][1 + c]); }
        const bool any = lo[0] <= hi[0];
        const float own[6] = {any ? (lo[0] + hi[0]) / 2 : 0.f, any ? kWoodGround + 2.f : -1000.f, any ? (lo[1] + hi[1]) / 2 : 0.f,
                              any ? (hi[0] - lo[0]) / 2 + 2.f : 0.f, any ? 2.1f : 0.f, any ? (hi[1] - lo[1]) / 2 + 2.f : 0.f};
        std::memcpy(&raw[tb.part[static_cast<size_t>(s)]], own, 24);
    }
    // the ground: a strip from side to side, its points by twos at these z
    struct Edge { float z; uint8_t light; };
    constexpr uint8_t kUnder = 102;   // (the game's own under its trees)
    std::vector<Edge> edges{{w.z0, kUnder}, {w.z1, kUnder}};
    if (w.gap1 != w.gap0) edges = {{w.z0, kUnder}, {w.gap0 - .5f, kUnder}, {w.gap0 + .5f, 255}, {w.gap1 + .5f, 255}, {w.gap1 + 1.5f, kUnder}, {w.z1, kUnder}};
    uint8_t* gv = raw.data() + (grass->vertices - bf.data);
    for (size_t i = 0; i < edges.size() * 2; i++) {
        const float x = i & 1 ? w.x1 : w.x0, z = edges[i / 2].z;
        const float p[3] = {x - a.x, kWoodGround, z - a.z}, q[2] = {x * .5f, z * -.5f};   // (its texture's places, as the areas have them)
        uint8_t* v = gv + i * grass->stride;
        std::memcpy(v, p, 12);
        std::memcpy(v + uv->offset, q, 8);
        std::memset(v + color->offset, edges[i / 2].light, 3);
        v[color->offset + 3] = 255;
    }
    for (int k = 0; k < md->mesh_count; k++) {
        const BchMesh* m = &md->meshes[k];
        if (m == trees) continue;
        uint32_t quad = 0;
        for (int s = 0; s < m->submesh_count; s++)
            for (uint32_t e = 0; e + 2 < m->submeshes[s].index_count; e += 3, quad++) {
                static constexpr uint8_t kCorners[2][3] = {{0, 2, 3}, {0, 3, 1}};
                const bool on = m == grass && quad < (edges.size() - 1) * 2;
                for (uint32_t c = 0; c < 3; c++) set_index(&m->submeshes[s], e + c, on ? quad / 2 * 2 + kCorners[quad & 1][c] : 0u);
            }
    }
    bch_free(&bf);
    return static_cast<int>(n);
}

double Ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// an area's terrain bytes, cut (a worker thread: Prepare); empty when they cannot be read
struct Prepared { std::vector<uint8_t> bch; int dropped = 0; double ms = 0; uint32_t trees = 0, trees_end = 0; };   // (trees: where their points are in it)
void FindTrees(Prepared& p) {
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, p.bch.data(), p.bch.size()) == 0 && bf.model_count > 0)
        for (int k = 0; k < bf.models[0].mesh_count; k++) {
            const BchMesh* m = &bf.models[0].meshes[k];
            const char* name = m->material < bf.models[0].material_count ? bf.models[0].materials[m->material].name : nullptr;
            if (!name || !m->vertices || (std::strcmp(name, "m_o_TreeLight") && std::strcmp(name, "m_u_TreeDark"))) continue;
            p.trees = static_cast<uint32_t>(m->vertices - bf.data);
            p.trees_end = p.trees + m->vertex_count * m->stride;
        }
    bch_free(&bf);
}
Prepared ReadTerrain(const Area& a) {
    Prepared r;
    const double t0 = Ms();
    // World/MapActor/<model>.bch from Archive/<area>.szs
    const std::vector<uint8_t> szs = RomFile("Archive/" + a.archive + ".szs");
    const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
    uint32_t key = 0;
    if (!Sarc(arc, files, key)) return r;
    const auto f = files.find(SarcHash("World/MapActor/" + a.model + ".bch", key));
    if (f == files.end()) return r;
    r.bch.assign(arc.begin() + f->second.first, arc.begin() + f->second.second);
    static const bool uncut = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_CUT"); return e && *e == '0'; }();
    if (a.wood >= 0) {
        r.dropped = MakeWood(r.bch, a);
        if (r.dropped < 0) r.bch.clear();
    } else r.dropped = uncut ? 0 : CutToSquare(r.bch, a);
    if (!r.bch.empty()) FindTrees(r);
    r.ms = Ms() - t0;
    return r;
}

// a free range of `size` bytes in the block's heaps (first fit among the slots' ranges; a slot freed in the last 3 frames still holds its own); 0 when none
uint32_t AllocRange(uint32_t size) {
    std::vector<std::pair<uint32_t, uint32_t>> used;
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.size && (s.area >= 0 || NoReuse() || frame_no - s.freed_frame <= 3)) used.push_back({s.base, s.base + s.size});
    }
    std::sort(used.begin(), used.end());
    uint32_t at = kHeaps;
    for (const auto& u : used) {
        if (u.first >= at + size) break;
        at = std::max(at, u.second);
    }
    return at + size <= kBlock + kBlockSize ? at : 0;
}

bool SlotLoad(const CPU& at, int i, uint32_t base, uint32_t size, int ai, const Area& a, const Prepared& p) {
    if (p.bch.empty()) return false;
    const std::vector<uint8_t>& bch = p.bch;
    const uint32_t n = static_cast<uint32_t>(bch.size());
    const int dropped = p.dropped;
    const double t1 = Ms();
    if (n + 0x40000u > size) { std::fprintf(stderr, "albw: neighbours: %s's terrain (%u bytes) does not fit a slot\n", a.archive.c_str(), n); return false; }
    uint32_t scratch = kScratch;
    if (dbg > 0) std::memset(g_mem + base, 0, size);   // (so the heap's use can be measured below)
    const uint32_t heap = Call(at, kExpHeapCreate, base, size, PutString(scratch, "NeighbourTerrain"), 0);
    if (!heap) return false;
    if (dbg > 0) for (size_t k = freed_ranges.size(); k-- > 0; ) {   // (instrumentation: a freed range taken again)
        const FreedRange f = freed_ranges[k];
        if (base < f.base + f.size && f.base < base + size) {
            std::fprintf(stderr, "albw: neighbours: range %08x+%x (area %d freed at frame %u) reused at frame %u by %s, range %08x+%x (%u frames later)\n", f.base, f.size, f.area, f.frame, frame_no, a.archive.c_str(), base, size, frame_no - f.frame);
            freed_ranges.erase(freed_ranges.begin() + static_cast<std::ptrdiff_t>(k));
        }
    }
    SlotRec s{ai, heap, 0, 0, 0, base, size};
    WriteSlot(i, s);
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, heap);
    const uint32_t data = Call(at, kNew, n, heap, 0x80);
    const uint32_t res = data ? Call(at, kNewBchResource, 0, heap, 4) : 0;
    uint32_t model = 0;
    if (res) {
        std::memcpy(g_mem + data, bch.data(), n);
        SetTrees(i, data + p.trees, data + p.trees_end);
        s.res = res;
        WriteSlot(i, s);
        wr32(res + RData, data);
        wr32(res + RSize, n);
        wr32(res + RBufSize, n);
        wr32(res + RFlags, rd32(res + RFlags) & ~1u);   // (the heap owns the bytes)
        VCall(at, res, 0x18, data, n, heap);            // doCreate_
        BankLog("before our BCH set-up");
        Call(at, kBchSetUp, res, heap);
        if (VramLogOn()) { BankLog("after our BCH set-up"); std::fprintf(stderr, "albw: neighbours: VRAMLOG set-up of %s done at frame %u\n", a.archive.c_str(), frame_no); }
        const uint32_t mres = Call(at, kModelResource, res, PutString(scratch, a.model));
        if (mres) {   // the ModelCreateArg MapField builds
            const uint32_t arg = (scratch + 15) & ~15u;
            std::memset(g_mem + arg, 0, 64);
            uint32_t es = arg + 64;
            const uint32_t empty = PutString(es, "");
            wr32(arg + 0x00, rd32(empty)); wr32(arg + 0x04, rd32(empty + 4));
            wr32(arg + 0x08, rd32(empty)); wr32(arg + 0x0C, rd32(empty + 4));
            wr32(arg + 0x10, mres);
            wr32(arg + 0x18, 1);
            for (uint32_t h = 0x20; h <= 0x2C; h += 4) wr32(arg + h, heap);
            g_mem[arg + 0x38] = 1;
            g_mem[arg + 0x39] = 0xC4;
            model = Call(at, kModelCreate, arg);
        }
    }
    if (model) {
        s.model = model;
        WriteSlot(i, s);
        wr32(model + MFlags, rd32(model + MFlags) | MFlagMapField);
        const float m[12] = {1, 0, 0, a.x, 0, 1, 0, a.wood >= 0 ? kWoods[a.wood].y - kWoodGround : 0.f, 0, 0, 1, a.z};
        std::memcpy(g_mem + model + MLocal, m, sizeof m);
        wr32(model + MFlags, rd32(model + MFlags) | MFlagDirty);
        Call(at, kWorldMatrix, model);
        SnapTake(i, model);
        LogPalette(ai, a);
    }
    Call(at, kSetCurrentHeap, mgr, prev);
    uint32_t used_bytes = 0;
    if (a.wood < 0 && model) {   // the heap's use: up to the last byte written (the heap was zeroed before); once after the load (always: H39-2, the guard below is not a log switch)
        uint32_t e = size;
        while (e > 0 && g_mem[base + e - 1] == 0) e--;
        used_bytes = e;
    }
    if (a.wood < 0 && model) {   // H39: the measured use feeds the next load's size (with the log only: as before); near full is loud, full fails safe, always
        if (dbg > 0 && used_bytes > g_heap_used[n]) g_heap_used[n] = used_bytes;
        if (used_bytes + 0x8000u >= size) {
            std::fprintf(stderr, "albw: neighbours: HEAP NEAR FULL %s: used %u of %u bytes\n", a.archive.c_str(), used_bytes, size);
            if (used_bytes >= size) {
                std::fprintf(stderr, "albw: neighbours: HEAP FULL %s: freed and skipped\n", a.archive.c_str());
                SlotFree(at, i, "heap full");
                return false;
            }
        }
    }
    if (!model) {
        std::fprintf(stderr, "albw: neighbours: %s: its %s failed\n", a.archive.c_str(), res ? "model" : "resource");
        SlotFree(at, i, "failed");
        return false;
    }
    if (dbg > 0 && a.wood >= 0) std::fprintf(stderr, "albw: neighbours: forest %d (%d trees) at %.0f %.0f; %.1f ms reading and making it (a worker), %.1f ms the game's set-up\n", a.wood, dropped, a.x, a.z, p.ms, Ms() - t1);
    else if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s loaded (%s, %u bytes) at %.0f %.0f, %d triangles past its %.0fx%.0f square cut; %.1f ms reading and cutting (a worker), %.1f ms the game's set-up\n", a.archive.c_str(), a.model.c_str(), n, a.x, a.z,
                              dropped, 2 * a.hx, 2 * a.hz, p.ms, Ms() - t1);
    if (dbg > 0 && a.wood < 0) std::fprintf(stderr, "albw: neighbours: %s slot %d: heap %u KB, heap used %u KB (%.2f times the %u KB of terrain)\n", a.archive.c_str(), i, size >> 10, (used_bytes + 1023) >> 10,
                                            n ? static_cast<double>(used_bytes) / n : 0.0, n >> 10);
    return true;
}

void FreeAll(const CPU& at, const char* why) {
    for (int i = 0; i < kSlots; i++) if (ReadSlot(i).area >= 0) SlotFree(at, i, why);
}

std::map<int, unsigned> retry_at;   // an area that failed: not tried again before then

// H24: draws that read a buffer outside the block (pica.c nb_guard: skipped there) are reported per slot, and the frame hook frees the slot and loads the area again
// later. PWR_ALBW_NEIGHBOUR_GUARD=0 turns the check off. PWR_ALBW_NEIGHBOUR_RETRY=<frames> (default 120): how long before the retry.
std::mutex bad_lock;
struct BadSlot { bool set = false; char what[24] = ""; uint32_t addr = 0; };
BadSlot bad_slots[64];

// the areas' bytes read and cut ahead on a worker thread, so the game's thread only makes the model (0.5-3 ms; the
// reading and cutting took 2-8 ms an area there)
std::mutex prep_lock;
std::condition_variable prep_cv;
std::deque<int> prep_queue;            // (prep_lock) areas asked for
std::set<int> prep_busy;               // (prep_lock) asked for or being read
std::map<int, Prepared> prepared;      // (prep_lock) read and cut
bool prep_started = false;
void PrepWorker() {
    for (;;) {
        int ai;
        {
            std::unique_lock<std::mutex> g(prep_lock);
            prep_cv.wait(g, [] { return !prep_queue.empty(); });
            ai = prep_queue.front();
            prep_queue.pop_front();
        }
        Area a;
        { std::lock_guard<std::mutex> g(areas_lock); if (ai < 0 || ai >= static_cast<int>(areas.size())) continue; a = areas[ai]; }
        Prepared p = ReadTerrain(a);
        std::lock_guard<std::mutex> g(prep_lock);
        prepared[ai] = std::move(p);
        prep_busy.erase(ai);
    }
}
// area ai's bytes if read (taken), else asked for (false)
bool TakePrepared(int ai, Prepared& out) {
    std::lock_guard<std::mutex> g(prep_lock);
    if (!prep_started) { prep_started = true; std::thread(PrepWorker).detach(); }
    const auto it = prepared.find(ai);
    if (it != prepared.end()) { out = std::move(it->second); prepared.erase(it); return true; }
    if (!prep_busy.count(ai)) { prep_busy.insert(ai); prep_queue.push_back(ai); prep_cv.notify_one(); }
    return false;
}
// the bytes kept for areas no longer wanted are let go (a few kept: an area left and come back to)
void TrimPrepared(const std::vector<std::pair<float, int>>& wanted) {
    std::lock_guard<std::mutex> g(prep_lock);
    for (auto it = prepared.begin(); it != prepared.end();) {
        bool want = false;
        for (const auto& w : wanted) want |= w.second == it->first;
        it = want || prepared.size() <= 4 ? std::next(it) : prepared.erase(it);
    }
}


// ---- the game's list-drawn model registry (H34/H35) ----
// One table per double-buffer half (G + half*stride*4 + 0x10: count +0x80, room +0x84, entries' address +0x88, 0x70 bytes an entry), grown by the add function
// 0x2335E0 (the model constructor 0x4CE0BC calls it; the index goes to model+0x13c) while count < room; room is 48 (the half's constructor 0x2334E0 makes 0x30 entries
// inline, with the element constructor at the literal 0x2335AC). When it is full the add returns the LAST index and re-initialises it: two live models share it, and the
// game's new area models draw each other's index ranges (spikes). Our copies of the neighbouring areas each make models: with ~40 of them the 48 filled.
// PWR_ALBW_NEIGHBOUR_REG_MARGIN=<n> (default 8; 0 = no guard): no copy is made while fewer entries than that are left. PWR_ALBW_REGISTRY_CAP=<n> (default 128 with VR
// neighbours on, else the game's 48; 0 = the game's; at most 128): the tables moved at run time into our block (kRegArea), their entries made by the game's own
// constructor, the room field raised. Every user of the table goes by the count, room and address fields (the draw 0x170558, 0x232C04, 0x232D34, 0x1B7D64 ...).
constexpr uint32_t kRegArea = kBlock + 0x9000u, kRegHalf = 0x3800u, kRegMax = 128u;   // (the scratch area's last 28 KB: its strings are far smaller)
uint32_t RegTab(uint32_t G, int h) { return G + 0x10u + static_cast<uint32_t>(h * static_cast<int>(rd32(Rel(0x00233824u))) * 4); }
bool RegWorld(uint32_t& G) { const uint32_t g = rd32(Rel(0x00170890u)); G = g >= 0x00100000u && k_region_state(g) ? rd32(g) : 0; return G >= 0x00100000u && k_region_state(G); }
unsigned RegMargin() { static const unsigned v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_REG_MARGIN"); return e ? static_cast<unsigned>(std::max(0, std::atoi(e))) : 8u; }(); return v; }
uint32_t RegWant() {
    static const int env = [] { const char* e = std::getenv("PWR_ALBW_REGISTRY_CAP"); return e && *e ? std::atoi(e) : -1; }();
    static const bool vr_switch = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOURS_VR"); const char* f = std::getenv("PWR_ALBW_NEIGHBOURS"); return !(e && *e == '0') && !(f && *f == '0'); }();
    if (env >= 0) return static_cast<uint32_t>(std::min<int>(env, static_cast<int>(kRegMax)));
    return vr_switch && albw_vr2_on() ? kRegMax : 0u;
}
// entries a new model can have in the emptier half: room - count, and the freed entries within the count (the add takes those first)
bool RegAvail(uint32_t& avail, uint32_t& count, uint32_t& room) {
    uint32_t G;
    if (!RegWorld(G)) return false;
    avail = ~0u; count = room = 0;
    for (int h = 0; h < 2; h++) {
        const uint32_t t = RegTab(G, h), n = rd32(t + 0x80), r = rd32(t + 0x84), b = rd32(t + 0x88);
        if (r == 0 || r > 4096 || n > r || b < 0x00100000u || !k_region_state(b)) return false;
        uint32_t freed = 0;
        for (uint32_t i = 0; i < n; i++) if (rd8(b + i * 0x70 + 0x6c) == 0) freed++;
        const uint32_t a = r - n + freed;
        if (a < avail) { avail = a; count = n; room = r; }
    }
    return true;
}
void RegRaise(const CPU& at) {
    const uint32_t want = RegWant();
    uint32_t G;
    if (want <= 48 || !RegWorld(G) || !Ready()) return;
    for (int h = 0; h < 2; h++) {
        const uint32_t t = RegTab(G, h), n = rd32(t + 0x80), r = rd32(t + 0x84), b = rd32(t + 0x88);
        if (r == 0 || r >= want || n > r || b < 0x00100000u || (b >= kRegArea && b < kRegArea + 2 * kRegHalf)) continue;
        const uint32_t nb = kRegArea + static_cast<uint32_t>(h) * kRegHalf, ctor = rd32(Rel(0x002335ACu));
        std::memset(g_mem + nb, 0, kRegHalf);
        std::memcpy(g_mem + nb, g_mem + b, static_cast<size_t>(n) * 0x70);
        if (ctor) for (uint32_t i = n; i < want; i++) Call(at, ctor, nb + i * 0x70);
        wr32(t + 0x88, nb);
        wr32(t + 0x84, want);
        std::fprintf(stderr, "albw: registry: half %d: room raised %u -> %u (entries moved from %08x to %08x, %u in use, constructor %08x)\n", h, r, want, b, nb, n, ctor);
    }
}
void RegHook(CPU* c) {   // at each add (0x2335E0): the room raised before the first one after VR is on; a full table is said, loudly
    RegRaise(*c);
    static unsigned told;
    uint32_t G;
    if (!RegWorld(G)) return;
    for (int h = 0; h < 2; h++) {
        const uint32_t t = RegTab(G, h), n = rd32(t + 0x80), r = rd32(t + 0x84), b = rd32(t + 0x88);
        if (n < r || r == 0 || r > 4096 || b < 0x00100000u || !k_region_state(b)) continue;
        bool any_free = false;
        for (uint32_t i = 0; i < n && !any_free; i++) any_free = rd8(b + i * 0x70 + 0x6c) == 0;
        if (!any_free && told++ < 20)
            std::fprintf(stderr, "albw: REGISTRY FULL: half %d: count %u of room for %u, no free entry: the model being made (%08x, frame %u) will SHARE the last index %u with a live model\n", h, n, r, c->r[1], frame_no, r - 1);
    }
}
void RegLog(const char* why) {
    uint32_t a, n, r;
    if (RegAvail(a, n, r)) std::fprintf(stderr, "albw: registry: %s (frame %u): count %u of room for %u, %u available (half with the fewest)\n", why, frame_no, n, r, a);
}

// ---- PWR_ALBW_NEIGHBOUR_LOD (H45): cheap level of detail for the neighbours' draws ----
// The GX thread's cost is per index drawn (pica_sw_draw walks each draw's index buffer, the renderer gathers its vertices), ~1075 draws a frame with the
// neighbours. A neighbour draw whose size on the screen is under PWR_ALBW_NEIGHBOUR_LOD_ANG (radians across, default 0.004: ~4 px at 1100 px/radian)
// is not drawn. Its size: the half diagonal of its position box (cached, read once per draw buffers) over its distance from the head (the world camera's place).
// PWR_ALBW_NEIGHBOUR_LOD=off|on (default on while VR stage 2/3 writes the camera). PWR_ALBW_NEIGHBOUR_LODLOG=1: one line each 120 frames.
float lod_head[3];
std::atomic<int> lod_head_frame{-1000};
struct LodB { uint32_t ia, n; int area; float c[3], r; bool ok, set; };
LodB lod_cache[65536];   // (open addressing, 8 probes: ~1100 draws need ~1100 places)
bool LodWanted() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_LOD"); const bool on = !(e && (!std::strcmp(e, "off") || *e == '0'));
        std::fprintf(stderr, "albw: neighbours: LOD %s (PWR_ALBW_NEIGHBOUR_LOD=off|on, PWR_ALBW_NEIGHBOUR_LOD_ANG=<radians>)\n", on ? "on while the VR camera is written" : "off"); return on; }();
    return v;
}
float LodAng() { static const float v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_LOD_ANG"); return e ? static_cast<float>(std::atof(e)) : .004f; }(); return v; }
bool LodLogOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_LODLOG"); return e && *e == '1'; }(); return v; }

void FrameHook(CPU* c) {
    frame_no++;
    albw_capture_frame(frame_no);   // H53 (capture.cpp; PWR_ALBW_CAPTURE=1, otherwise one flag test)
    { float cam[6]; if (albw_world_camera(cam)) { std::memcpy(lod_head, cam, sizeof lod_head); lod_head_frame.store(static_cast<int>(frame_no)); } }
    albw_coop_frame(c);   // (coop.cpp: the other players' swords and shields go before their area does)
    static const bool off = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOURS"); return e && *e == '0'; }();
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_NEIGHBOUR_LOG") != nullptr;
    if (off || !Ready()) return;
    if (NoReuse()) {   // the ranges kept for the course are let go when the course is left (any other state of the game's scene), 4 frames after their areas were freed
        static int last_cur = -2; static bool reset_due = false;
        const uint32_t sm0 = rd32(kSceneMgr);
        const int cur = sm0 >= 0x00100000u && k_region_state(sm0) && (g_mem[sm0 + SmCourse] == 0 || g_mem[sm0 + SmCourse] == 1) ? static_cast<int>(g_mem[sm0 + SmCourse]) : -1;
        if (cur != last_cur) { last_cur = cur; reset_due = true; }
        bool left = false;
        for (int i = 0; i < kSlots && (reset_due || noreuse_release); i++) {
            const SlotRec s = ReadSlot(i);
            if (s.area >= 0 || !s.size || !(reset_due || (noreuse_release >> i & 1))) continue;
            if (frame_no - s.freed_frame > 3) { noreuse_release &= ~(1ull << i); WriteSlot(i, SlotRec{-1, 0, 0, 0, 0, 0, 0}); SetTrees(i, 0, 0); } else left = true;
        }
        if (!left) reset_due = false;
    }
    {   static unsigned loads = albw_state_loads();
        if (loads != albw_state_loads()) { loads = albw_state_loads(); CheckAfterLoad(); } }
    const CPU at = *c;
    RegRaise(at);
    // how far the view reaches past the 3DS's: the camera pulled back (Camera zoom below 1) and the view wider
    const float zoom = P::world_zoom.load(std::memory_order_relaxed);
    float out = zoom > .05f && zoom < 1.f ? 1.f / zoom : 1.f;
    // VR (stage 2/3): the 3DS's view is forced (P::original), but the headset's field reaches far past it. PWR_ALBW_NEIGHBOURS_VR=0
    // turns this off (the base's behaviour: no land round the area in VR). The view's reach is the headset's widest tangent (the
    // rendered field, not the culling margin) over the 3DS's own (tan 10 degrees up, 5:3 across), as the zoom is for the flat game.
    static const bool vr_switch = [] {
        const char* e = std::getenv("PWR_ALBW_NEIGHBOURS_VR");
        const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: neighbours: VR neighbours %s (PWR_ALBW_NEIGHBOURS_VR=0 turns it off)\n", on ? "on when VR stage 2/3 is active" : "off");
        return on;
    }();
    const bool vr_on = vr_switch && albw_vr2_on();
    float vr_tan_h = 0.f, vr_tan_v = 0.f;
    if (vr_on) {
        for (int eye = 0; eye < 2; eye++) {
            float t[4];
            if (!albw_vr2_tangents(eye, t, 0)) continue;
            vr_tan_h = std::max(vr_tan_h, std::max(std::fabs(t[0]), std::fabs(t[1])));
            vr_tan_v = std::max(vr_tan_v, std::max(std::fabs(t[2]), std::fabs(t[3])));
        }
        const float scale = std::max(vr_tan_h / (.17633f * (400.f / 240.f)), vr_tan_v / .17633f);
        if (scale > out) out = scale;
        static int told;
        if (told++ == 0) std::fprintf(stderr, "albw: neighbours: VR reach %.2f times the 3DS's view (tangents across %.3f, up %.3f)\n", out, vr_tan_h, vr_tan_v);
    }
    const bool original = P::original.load(std::memory_order_relaxed) && !vr_on;   // (the VR view is the 3DS's, but not as far)
    // ...and taller: a view narrower than its floor (16:10 with widescreen, 4:3 mode) keeps that width and shows more
    // above and below. Counted by its own aspect alone, a 16:10 view at zoom 1 (narrower than the 3DS's 5:3) took the land
    // away: the sky's blue along the view's top (#9, 2026-12-14, 1920x1200 an eye)
    const float aspect = P::view_aspect.load(std::memory_order_relaxed), floor_aspect = P::ViewFloor();
    const float wide = std::max(1.f, std::max(aspect, floor_aspect) / (400.f / 240.f));
    const float tall = aspect > .1f ? std::max(1.f, floor_aspect / aspect) : 1.f;
    const uint32_t sm = rd32(kSceneMgr), pd = rd32(kPlayerData);
    const bool have = sm >= 0x00100000u && k_region_state(sm) && pd >= 0x00100000u && k_region_state(pd);
    const int course = have ? static_cast<int8_t>(g_mem[sm + SmCourse]) : -1;
    const int pending = have ? static_cast<int8_t>(g_mem[sm + SmPending]) : 0;
    // Octoball Derby's batting (FieldDark38) is a field of its own, not in the world's layout, seen from behind the batter
    // with nothing round it but trees and the sky: Lorule Castle, the area north of the place it copies, stood in the middle
    // of it (2026-12-12, the user's zelda10.png, the 3DS's picture)
    const bool batting = have && course == 1 && static_cast<int32_t>(rd32(sm + SmScene)) == 37;
    const bool on = have && (course == 0 || course == 1) && pending == -1 && (out > 1.01f || wide > 1.01f || tall > 1.01f) && !batting &&
                    !original;
    if (dbg > 0 && frame_no % 600 == 1)
        std::fprintf(stderr, "albw: neighbours: frame %u: course %d scene %d pending %d, view %.2f x %.2f wide x %.2f tall, areas %d\n", frame_no, course,
                     have ? static_cast<int32_t>(rd32(sm + SmScene)) : -9, pending, out, wide, tall, areas_state.load());
    // leaving the area (through a door, with Irene, a minigame's): the land stays till the game's fade has hidden it. The game
    // takes the area down some 14 frames after the screen is black; taken away as soon as the change was pending, the land
    // round the area went to the sky's blue for the whole fade, and for a door's opening before it (2026-12-12)
    static unsigned leaving_since = 0;
    const bool leaving = have && (course == 0 || course == 1) && pending != -1 && !batting && !original;
    if (!leaving) leaving_since = frame_no;
    else if (pica_fade() < .95f && frame_no - leaving_since < 120) return;
    if (!on) { FreeAll(at, "off the overworld, a scene change, Octoball Derby, or the 3DS's view"); return; }
    if (areas_state.load() == 0 && !areas_state.exchange(1)) std::thread(ReadAreas).detach();
    if (areas_state.load() != 2) return;
    const uint32_t ppos = rd32(pd + 0x1C);
    if (ppos < 0x00100000u || !k_region_state(ppos)) return;
    float lx, ly, lz;
    std::memcpy(&lx, g_mem + ppos, 4);
    std::memcpy(&ly, g_mem + ppos + 4, 4);
    std::memcpy(&lz, g_mem + ppos + 8, 4);
    const int scene = static_cast<int32_t>(rd32(sm + SmScene));
    std::lock_guard<std::mutex> g(areas_lock);
    // A field of its own, not in its course's layout (FieldLight41-45, FieldDark38 Octoball Derby's batting, FieldDark41-43):
    // Link's place there is no place on the world map, and the land drawn round it was another part of the world's. In
    // the ending's bridge in the sky (FieldLight43) Hyrule's land stood as white heaps over Link along the view's bottom
    // (2026-12-16, the user's state).
    static int off_map_told = -1;
    if (!on_map.count({course, scene})) {
        if (off_map_told != course * 1000 + scene) {
            off_map_told = course * 1000 + scene;
            std::fprintf(stderr, "albw: neighbours: %s%d is a field of its own, not on the world map: no land drawn round it\n",
                         course ? "FieldDark" : "FieldLight", scene + 1);
        }
        FreeAll(at, "a field not on the world map");
        return;
    }
    off_map_told = -1;
    // PWR_ALBW_NEIGHBOUR_HOLD=<frames> (default 0: off): after the game's area changes, our copy of the area Link has entered stays (drawn behind the game's
    // own by the depth push) for that many frames, so it is there while the game's own terrain for the new area is not yet drawn. PWR_ALBW_NEIGHBOUR_LOG=1:
    // one line a frame for 120 frames after each change.
    static const unsigned hold_frames = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_HOLD"); const unsigned v = e ? static_cast<unsigned>(std::max(0, std::atoi(e))) : 0u;
        if (v) std::fprintf(stderr, "albw: neighbours: PWR_ALBW_NEIGHBOUR_HOLD=%u: our copy of the area entered is kept that many frames\n", v); return v; }();
    static int held_area = -1, last_course = -1, last_scene = -1, log_left = 0, log_n = 0, left_area = -1;
    static unsigned held_until = 0, left_until = 0;
    // PWR_ALBW_NEIGHBOUR_LEFT_DELAY=<frames> (default 60, 0: off): our copy of the area the game has just left is not made before then (H24: made while the game
    // was still taking its own copy down, its model drew from the game's VRAM, which the game then reused)
    static const unsigned left_delay = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_LEFT_DELAY"); return e ? static_cast<unsigned>(std::max(0, std::atoi(e))) : 60u; }();
    const bool area_changed_now = course != last_course || scene != last_scene;
    if (course != last_course || scene != last_scene) {
        left_area = -1;
        if (last_course >= 0 && left_delay && last_course == course) {
            for (int i = 0; i < static_cast<int>(areas.size()); i++) if (areas[i].course == last_course && areas[i].scene == last_scene && areas[i].wood < 0) left_area = i;
            left_until = frame_no + left_delay;
            if (dbg > 0 && left_area >= 0) std::fprintf(stderr, "albw: neighbours: %s (the area just left) is not loaded before frame %u (PWR_ALBW_NEIGHBOUR_LEFT_DELAY=%u)\n", areas[left_area].archive.c_str(), left_until, left_delay);
        }
        last_course = course; last_scene = scene;
        area_change_frame = frame_no; BankLog("area change"); RegLog("area change");
        held_area = -1;
        for (int i = 0; i < static_cast<int>(areas.size()); i++) if (areas[i].course == course && areas[i].scene == scene && areas[i].wood < 0) held_area = i;
        held_until = hold_frames ? frame_no + hold_frames : 0;
        log_left = dbg > 0 ? 120 : 0; log_n = 0;
        if (dbg > 0) std::fprintf(stderr, "albw: neighbours: xing: area change at frame %u: the game's area is now %s%d (hold %u frames: %s)\n", frame_no, course ? "FieldDark" : "FieldLight", scene + 1,
                                  hold_frames, hold_frames && held_area >= 0 ? "on" : "off");
    }
    CheckFrame(area_changed_now, lx, lz);
    if (frame_no % 60 == 0) BankLog("periodic");
    const bool holding = held_area >= 0 && frame_no < held_until;
    if (log_left > 0) {
        log_left--;
        int slot = -1;
        for (int i = 0; i < kSlots; i++) if (held_area >= 0 && ReadSlot(i).area == held_area) slot = i;
        const unsigned ours = slot >= 0 && slot < 64 ? slot_draws[slot].exchange(0) : 0, others = other_draws.exchange(0);
        for (int i = 0; i < 64; i++) if (i != slot) slot_draws[i] = 0;   // (the other neighbours' draws are not this line's)
        std::fprintf(stderr, "albw: neighbours: xing frame %u (+%d): game's area %s%d, our copy %s (slot %d), our draws since the last line %u, the game's own (all non-block draws) %u%s\n",
                     frame_no, log_n++, course ? "FieldDark" : "FieldLight", scene + 1, slot >= 0 ? "loaded+drawn" : "not loaded", slot, ours, others, holding ? ", held" : "");
    }
    // the ground the camera sees: the middle of its view at Link's height, and half the view's size there (the game's
    // camera: 20 degrees up, 5:3). Not always about Link: the game holds it at the area's edges, and takes it elsewhere
    // in its scenes (Gulley calling Link back to the house, with the sky's blue at the view's left: #9)
    float cam[6], vx = lx, vz = lz, half_x = 0.f, half_z = 0.f;
    static unsigned cam_seen, cam_frame;
    if (const unsigned seen = albw_world_camera(cam); seen != cam_seen) { cam_seen = seen; cam_frame = frame_no; }
    if (cam_seen && frame_no - cam_frame < 10 && cam[4] > .5f && cam[1] > ly) {   // (one that looks down)
        const float d = (cam[1] - ly) / cam[4];
        if (d < 80.f) {
            vx = cam[0] - cam[3] * d;
            vz = cam[2] - cam[5] * d;
            half_z = d * .17633f * out * tall;             // (tan 10 degrees)
            half_x = half_z * (400.f / 240.f) * wide;
        }
    }
    // wanted: this course's other areas whose square reaches into that view or about Link, with the land a little further
    // on (it is there before it shows), those nearest first.
    // PWR_ALBW_NEIGHBOUR_RANK=view (the base's way, and always without VR stage 2/3): nearest the view's middle, which moves with
    // the head, at most kViewSlots of 6.5 MB, one freed the moment it is not wanted. =link (VR, the default): nearest Link, which does
    // not; the heaps are cut to the terrain's size so all fit; an area goes only when it falls well past the reach (x1.3 and
    // 8 units), or when the block is full and a nearer one wants its room. PWR_ALBW_NEIGHBOUR_REACH=all: every area of the course.
    static const bool rank_link = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_RANK"); return !(e && !std::strcmp(e, "view")); }();
    static const bool reach_all = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_REACH"); return e && !std::strcmp(e, "all"); }();
    const bool link_mode = vr_on && rank_link;
    static bool told_mode;
    if (!told_mode && vr_on) { told_mode = true; std::fprintf(stderr, "albw: neighbours: ranking by distance from %s%s (PWR_ALBW_NEIGHBOUR_RANK=link|view, PWR_ALBW_NEIGHBOUR_REACH=all)\n", link_mode ? "Link" : "the view's middle", link_mode && reach_all ? ", reach: the whole course" : ""); }
    const float reach_x = 16.f * out * wide * 1.15f, reach_z = 16.f * out * tall * 1.25f;
    constexpr float kAhead = 8.f;
    static const bool woods = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_WOODS"); return !e || *e != '0'; }();
    std::vector<std::pair<float, int>> cand;
    std::vector<float> dist(areas.size(), 1e30f);   // (from Link in link mode: the ranking; loaded or not)
    std::vector<char> hold(areas.size(), 0);        // (link mode: not to be freed yet)
    for (int i = 0; i < static_cast<int>(areas.size()); i++) {
        const Area& a = areas[i];
        if (a.course != course || a.scene == scene || (a.wood >= 0 && (!woods || (course == 0 && scene == 0)))) continue;   // (scene 0: the Lost Woods)
        if (link_mode) {
            const float ox = std::max(std::fabs(a.x - lx) - a.hx, 0.f), oz = std::max(std::fabs(a.z - lz) - a.hz, 0.f);
            dist[i] = ox * ox + oz * oz;
            const bool wanted = reach_all || (std::fabs(a.x - lx) < reach_x + a.hx && std::fabs(a.z - lz) < reach_z + a.hz);
            hold[i] = reach_all || (std::fabs(a.x - lx) < reach_x * 1.3f + a.hx + 8.f && std::fabs(a.z - lz) < reach_z * 1.3f + a.hz + 8.f);
            if (wanted) cand.push_back({dist[i], i});
            continue;
        }
        const float dx = a.x - lx, dz = a.z - lz;
        const float ox = std::max(std::fabs(a.x - vx) - a.hx, 0.f), oz = std::max(std::fabs(a.z - vz) - a.hz, 0.f);   // from the view's middle to its square
        const bool in_view = half_x > 0.f && ox < half_x + kAhead && oz < half_z + kAhead;
        if (!in_view && (std::fabs(dx) >= reach_x + a.hx || std::fabs(dz) >= reach_z + a.hz)) continue;
        cand.push_back({ox * ox + oz * oz, i});
    }
    std::sort(cand.begin(), cand.end());
    std::vector<char> in_budget(areas.size(), 0);
    if (link_mode) {   // what fits the block, nearest first (3 MB left for the gaps between ranges); the rest are not asked for
        uint32_t room = kBlockSize - (kHeaps - kBlock) - 0x300000u, want_n = static_cast<uint32_t>(cand.size());
        std::vector<std::pair<float, int>> fit;
        for (const auto& w : cand) {
            const uint32_t need = HeapSizeFor(areas[w.second].bytes);
            if (need > room) continue;
            room -= need;
            fit.push_back(w);
            in_budget[w.second] = 1;
        }
        static uint32_t told_fit = ~0u;
        if (dbg > 0 && fit.size() != told_fit) { told_fit = static_cast<uint32_t>(fit.size()); std::fprintf(stderr, "albw: neighbours: %u areas wanted, %zu fit the block (nearest Link first)\n", want_n, fit.size()); }
        cand = std::move(fit);
    }
    if (!link_mode && cand.size() > static_cast<size_t>(kViewSlots)) {
        static size_t told_over;
        if (dbg > 0 && cand.size() != told_over) std::fprintf(stderr, "albw: neighbours: %zu areas wanted, only %d slots: the farthest %zu not loaded\n", cand.size(), kViewSlots, cand.size() - kViewSlots);
        told_over = cand.size();
        cand.resize(kViewSlots);
    }
    int n_loaded = 0;
    uint32_t bytes_loaded = 0;
    for (int i = 0; i < kSlots; i++) { const SlotRec s = ReadSlot(i); if (s.area >= 0) { n_loaded++; bytes_loaded += s.size; } }
    if (dbg > 0 && vr_on) {
        static size_t told_n = ~size_t(0);
        static int told_loaded = -1;
        if (cand.size() != told_n || n_loaded != told_loaded) {
            told_n = cand.size(); told_loaded = n_loaded;
            std::fprintf(stderr, "albw: neighbours: VR %s: %zu areas wanted, %d loaded, %.2f MB of heaps used of the block's %.2f MB (frame %u)\n", link_mode ? "link" : "view", cand.size(), n_loaded,
                         bytes_loaded / 1048576.0, (kBlockSize - (kHeaps - kBlock)) / 1048576.0, frame_no);
        }
    }
    {   // a slot a draw found reading outside the block: freed, tried again later (H24)
        static const unsigned retry_frames = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_RETRY"); return e ? static_cast<unsigned>(std::max(1, std::atoi(e))) : 120u; }();
        for (int i = 0; i < kSlots && i < 64; i++) {
            BadSlot b;
            { std::lock_guard<std::mutex> g2(bad_lock); b = bad_slots[i]; bad_slots[i].set = false; }
            if (!b.set) continue;
            const SlotRec s = ReadSlot(i);
            if (s.area < 0 || s.area >= static_cast<int>(areas.size())) continue;
            std::fprintf(stderr, "albw: neighbours: %s slot %d: buffer outside the block (%s, %08x), retry in %u frames\n", areas[s.area].archive.c_str(), i, b.what, b.addr, retry_frames);
            retry_at[s.area] = frame_no + retry_frames;
            SlotFree(at, i, "a buffer outside the block");
        }
    }
    // what is no longer wanted goes (link mode: only what is well past the reach)
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0) continue;
        if (link_mode && s.size == kSlotSize) { SlotFree(at, i, "a 6.5 MB slot of the base's, made again to its size"); noreuse_release |= 1ull << i; continue; }   // (a state kept from the view mode)
        bool keep = s.area < static_cast<int>(areas.size());
        if (keep && link_mode) keep = hold[s.area] != 0;
        else if (keep) { keep = false; for (const auto& w : cand) keep |= w.second == s.area; }
        if (!keep && holding && s.area == held_area) continue;   // (PWR_ALBW_NEIGHBOUR_HOLD)
        if (!keep && !NoReuse()) SlotFree(at, i, link_mode ? "well past the reach" : "out of view");
    }
    // the nearest wanted area not loaded, one a frame, into a range free for 3 frames (the game's last command list may
    // still read the bytes of one freed now)
    for (const auto& w : cand) {
        bool loaded = false;
        int free_i = -1;
        for (int i = 0; i < kSlots; i++) {
            const SlotRec s = ReadSlot(i);
            if (s.area == w.second) loaded = true;
            if (s.area < 0 && free_i < 0 && frame_no - s.freed_frame > 3 && (!NoReuse() || !s.size)) free_i = i;
            if (!link_mode && i + 1 == kViewSlots) break;   // (the base's eight)
        }
        if (loaded) continue;
        if (free_i < 0) break;
        if (retry_at.count(w.second) && frame_no < retry_at[w.second]) continue;
        if (w.second == left_area && frame_no < left_until) continue;   // (the area the game has just left: later)
        if (const unsigned margin = RegMargin()) {   // the game's model registry has room for the copy's models (H35)
            uint32_t av, rc, rr;
            if (RegAvail(av, rc, rr) && av < margin) {
                static std::set<int> told_reg;
                if (told_reg.insert(w.second).second || (dbg > 0 && frame_no % 600 == 0))
                    std::fprintf(stderr, "albw: neighbours: registry full: count %u of %u (%u available, margin %u), %s not loaded\n", rc, rr, av, margin, areas[w.second].archive.c_str());
                continue;
            }
        }
        Prepared p;
        if (!TakePrepared(w.second, p)) continue;   // (asked for: a later frame; the next nearest may be ready)
        const uint32_t size = link_mode ? HeapSizeFor(static_cast<uint32_t>(p.bch.size())) : kSlotSize;
        const uint32_t base = p.bch.empty() ? 0 : AllocRange(size);
        if (!p.bch.empty() && !base) {   // the block is full: the farthest loaded one past this one makes room (its range is held 3 frames), else this one waits
            { std::lock_guard<std::mutex> g2(prep_lock); prepared[w.second] = std::move(p); }
            int far_i = -1; float far_d = -1.f;   // (the farthest loaded one that is not in the set that fits; never one that is)
            for (int i = 0; i < kSlots; i++) {
                const SlotRec s = ReadSlot(i);
                if (s.area >= 0 && s.area < static_cast<int>(dist.size()) && !in_budget[s.area] && dist[s.area] > far_d) { far_d = dist[s.area]; far_i = i; }
            }
            static unsigned told_full;
            if (dbg > 0 && frame_no - told_full > 300) { told_full = frame_no; std::fprintf(stderr, "albw: neighbours: the block has no range for %s (%d loaded, %.2f MB): %s\n", areas[w.second].archive.c_str(), n_loaded, bytes_loaded / 1048576.0, far_i >= 0 ? "a loaded one that is not wanted goes" : "it waits (fragmented?)"); }
            if (NoReuse()) {   // (nothing is evicted: this area is skipped, and asked for again when the course is left and come back to)
                static unsigned told_skip[512];
                const unsigned n = static_cast<unsigned>(w.second) & 511u;
                if (told_skip[n] == 0 || frame_no - told_skip[n] > 600) { told_skip[n] = frame_no; std::fprintf(stderr, "albw: neighbours: NOREUSE: %s does not fit the block (%d loaded, %.2f MB): skipped, nothing evicted (frame %u)\n", areas[w.second].archive.c_str(), n_loaded, bytes_loaded / 1048576.0, frame_no); }
                continue;
            }
            if (far_i >= 0 && link_mode) SlotFree(at, far_i, "no room for a wanted area");
            continue;
        }
        if (!SlotLoad(at, free_i, base, size, w.second, areas[w.second], p)) {
            retry_at[w.second] = frame_no + 600;
            if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s did not load (bytes %zu); not tried again for 600 frames\n", areas[w.second].archive.c_str(), p.bch.size());
        }
        break;
    }
    for (const auto& w : cand) { bool loaded = false; for (int i = 0; i < kSlots; i++) loaded |= ReadSlot(i).area == w.second;
        if (!loaded) { std::lock_guard<std::mutex> g2(prep_lock); if (!prepared.count(w.second) && !prep_busy.count(w.second)) { prep_busy.insert(w.second); prep_queue.push_back(w.second); prep_cv.notify_one(); } } }
    TrimPrepared(cand);
}

// the main loop, entered once: its frame function (the framework's virtual +0x64) hooked
void MainLoopHook(CPU* c) {
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_NEIGHBOUR_LOG") != nullptr;
    static bool done = false;
    if (done) return;
    done = true;
    const uint32_t self = c->r[0], vt = self >= 0x00100000u && k_region_state(self) ? rd32(self) : 0;
    const uint32_t fn = vt ? rd32(vt + 0x64) : 0;
    if (!fn || !rt_has_code(fn) || !rt_add_call_hook(fn & ~1u, FrameHook))
        std::fprintf(stderr, "albw: neighbours: the game's frame function was not found (%08x): the view past the area stays as the game has it\n", fn);
    else if (dbg > 0) std::fprintf(stderr, "albw: neighbours: the game's frame: %06X\n", fn);
}

}  // namespace

extern "C" unsigned albw_neighbour_frame(void) { return frame_no; }   // pica.c: the frame count, for its log
extern "C" unsigned albw_neighbour_area_change_frame(void) { return area_change_frame; }   // pica.c (VRAMLOG)
// pica.c (VRAMLOG): the slot (loaded area) whose block range holds va, or -1; its area's name in name
extern "C" int albw_neighbour_slot_info(uint32_t va, char* name, size_t n) {
    const int i = SlotOfVa(va);
    name[0] = 0;
    if (i < 0) return -1;
    const int ai = ReadSlot(i).area;
    if (areas_state.load() == 2 && ai >= 0 && ai < static_cast<int>(areas.size())) std::snprintf(name, n, "%s", areas[ai].archive.c_str());
    return i;
}

// pica_sw.c (PWR_ALBW_DRAWDUMP, H33): slot i's record as text (area name or "freed"/"empty", base, size); 0 past the last slot
extern "C" int albw_neighbour_slot_text(int i, char* out, size_t n) {
    if (i < 0 || i >= kSlots) return 0;
    const SlotRec s = ReadSlot(i);
    const char* name = !s.size ? "empty" : s.area >= 0 && areas_state.load() == 2 && s.area < static_cast<int>(areas.size()) ? areas[s.area].archive.c_str() : s.area >= 0 ? "?" : "freed";
    std::snprintf(out, n, "%s base %08x size %x", name, s.base, s.size);
    return 1;
}

// pica.c (PWR_PICA_JUMP_LOG): what the block holds at va, as text; 1 inside the block, else 0. No lock: only reads (the records and the area list are
// as the frame hook left them; a torn read could name the wrong area in a log line, nothing else)
extern "C" int albw_neighbour_lookup(uint32_t va, char* out, size_t n) {
    if (va < kBlock || va >= kBlock + kBlockSize) return 0;
    if (va < kHeaps) { std::snprintf(out, n, "block header"); return 1; }
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (!s.size || va < s.base || va >= s.base + s.size) continue;
        const char* name = s.area >= 0 && areas_state.load() == 2 && s.area < static_cast<int>(areas.size()) ? areas[s.area].archive.c_str() : s.area >= 0 ? "?" : "freed";
        if (s.area >= 0) std::snprintf(out, n, "%s slot %d range %08x+%x, +%x in", name, i, s.base, s.size, va - s.base);
        else std::snprintf(out, n, "FREED slot %d range %08x+%x (freed at frame %u, now frame %u), +%x in", i, s.base, s.size, s.freed_frame, frame_no, va - s.base);
        return 1;
    }
    std::snprintf(out, n, "no slot holds it (unallocated heap space)");
    return 1;
}

// pica.c: a draw whose vertices are in the block (a neighbour's terrain): drawn behind the game's own. 2: its trees, drawn
// where they stand: one by the border leans over it, and behind the game's ground it was cut off there (#33)
extern "C" int albw_neighbour_draw(uint32_t va) {
    if (va < kHeaps || va >= kBlock + kBlockSize) return 0;
    struct Last { uint32_t lo = 0, hi = 0, tf = 0, tt = 0; unsigned gen = 0, frame = ~0u; };   // (H45: the last slot found, as SlotOfVa keeps)
    static thread_local Last last;
    if (va >= last.lo && va < last.hi && last.gen == slot_gen.load(std::memory_order_relaxed) && last.frame == frame_no) return va >= last.tf && va < last.tt ? 2 : 1;
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (!s.size || va < s.base || va >= s.base + s.size) continue;
        last.lo = s.base; last.hi = s.base + s.size; last.tf = rd32(TreesAddr(i)); last.tt = rd32(TreesAddr(i) + 4); last.gen = slot_gen.load(std::memory_order_relaxed); last.frame = frame_no;
        return va >= last.tf && va < last.tt ? 2 : 1;
    }
    return 1;
}

// pica_vk.c (PWR_VK_NB_CACHE, H46): the live slot holding va: its stamp (new at each load or free of the slot), its range [lo, hi) and the frames since a draw first
// saw this stamp (the data is whole by then); 0 when no live slot holds va. GX thread only (the table is rebuilt when the slot table or the frame changes)
extern "C" int albw_neighbour_slot_stamp(uint32_t va, uint32_t* stamp, uint32_t* lo, uint32_t* hi, unsigned* age) {
    if (va < kHeaps || va >= kBlock + kBlockSize) return 0;
    struct Tab { unsigned gen = 0, frame = ~0u; int n = 0; uint32_t lo[64], hi[64]; int idx[64]; };
    static thread_local Tab t;
    static uint32_t seen_stamp[64]; static unsigned seen_frame[64];
    const unsigned g = slot_gen.load(std::memory_order_relaxed);
    if (t.gen != g || t.frame != frame_no) {
        t.n = 0; t.gen = g; t.frame = frame_no;
        for (int i = 0; i < kSlots && i < 64; i++) {
            const SlotRec s = ReadSlot(i);
            if (!s.size || s.area < 0) continue;
            t.lo[t.n] = s.base; t.hi[t.n] = s.base + s.size; t.idx[t.n] = i; t.n++;
        }
    }
    for (int k = 0; k < t.n; k++) {
        if (va < t.lo[k] || va >= t.hi[k]) continue;
        const int i = t.idx[k];
        const uint32_t st = slot_stamp[i].load(std::memory_order_relaxed);
        if (seen_stamp[i] != st) { seen_stamp[i] = st; seen_frame[i] = frame_no; }
        *stamp = st; *lo = t.lo[k]; *hi = t.hi[k]; *age = frame_no - seen_frame[i];
        return 1;
    }
    return 0;
}

// pica.c (nb_guard): a draw of the slot holding va read a buffer (what) at addr, outside the block
extern "C" void albw_neighbour_bad(uint32_t va, const char* what, uint32_t addr) {
    const int i = SlotOfVa(va);
    if (i < 0) return;
    std::lock_guard<std::mutex> g(bad_lock);
    if (bad_slots[i].set) return;
    bad_slots[i].set = true; bad_slots[i].addr = addr;
    std::snprintf(bad_slots[i].what, sizeof bad_slots[i].what, "%s", what);
}

// pica.c: once per draw (va: the draw's buffer in the block, or 0 for the game's own); counted for PWR_ALBW_NEIGHBOUR_LOG
extern "C" void albw_neighbour_count(uint32_t va) {
    if (dbg <= 0) return;
    if (va >= kHeaps && va < kBlock + kBlockSize)
        for (int i = 0; i < kSlots && i < 64; i++) { const SlotRec s = ReadSlot(i); if (s.size && va >= s.base && va < s.base + s.size) { slot_draws[i]++; return; } }
    other_draws++;
}

// pica.c (nb_lod): 1 when the neighbour draw whose buffer is at va (index buffer at ia, n indices) is not to be drawn (see PWR_ALBW_NEIGHBOUR_LOD)
extern "C" int pica_lod_bounds(float c[3], float* r);   // pica_sw.c
extern "C" int albw_neighbour_lod(uint32_t va, uint32_t ia, uint32_t n) {
    static const bool log_on = LodLogOn();
    static unsigned last_log = 0, nd[3], ni[3], bd[10], bi[10], bsd[10];
    static unsigned long long nidx[3], bidx[10], total_cost;
    (void)total_cost;
    const bool want = LodWanted() && albw_vr2_on();
    if (!want && !log_on) return 0;
    const int slot = SlotOfVa(va);
    if (slot < 0 || areas_state.load() != 2) return 0;
    const int ai = ReadSlot(slot).area;
    if (ai < 0 || ai >= static_cast<int>(areas.size())) return 0;
    const unsigned h0 = ((ia >> 2) * 2654435761u ^ n * 40503u ^ static_cast<unsigned>(ai) * 97u) >> 8;
    LodB* bp = nullptr;
    for (unsigned k = 0; k < 8 && !bp; k++) { LodB& e = lod_cache[(h0 + k) & 65535u]; if (e.set && e.ia == ia && e.n == n && e.area == ai) bp = &e; }
    if (!bp) {
        LodB* slot_ = &lod_cache[h0 & 65535u];
        for (unsigned k = 0; k < 8; k++) { LodB& e = lod_cache[(h0 + k) & 65535u]; if (!e.set) { slot_ = &e; break; } }
        slot_->set = true; slot_->ia = ia; slot_->n = n; slot_->area = ai;
        slot_->ok = pica_lod_bounds(slot_->c, &slot_->r) && slot_->r < 400.f;
        bp = slot_;
    }
    const LodB& b = *bp;
    if (log_on && frame_no / 120 != last_log) {
        last_log = frame_no / 120;
        std::fprintf(stderr, "albw: neighbours: LOD (frame %u, head %.1f %.1f %.1f): draws by angular size (rad across: <.0025 <.005 <.01 <.02 <.04 <.08 <.16 more) / indices (x1000) / skipped now:", frame_no, lod_head[0], lod_head[1], lod_head[2]);
        for (int i = 0; i < 8; i++) std::fprintf(stderr, " [%u/%llu/%u]", bd[i], bidx[i] / 1000, bsd[i]);
        std::fprintf(stderr, "\n");
        std::memset(bd, 0, sizeof bd); std::memset(bidx, 0, sizeof bidx); std::memset(bsd, 0, sizeof bsd);
    }
    (void)nd; (void)ni; (void)nidx; (void)bi;
    if (!b.ok || frame_no - static_cast<unsigned>(lod_head_frame.load()) > 30) return 0;
    const Area& a = areas[ai];
    const float dx = a.x + b.c[0] - lod_head[0], dy = b.c[1] - lod_head[1], dz = a.z + b.c[2] - lod_head[2];
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (d < b.r * 2.f + 4.f) return 0;   // (about the head: always drawn)
    const float ang = 2.f * b.r / d;
    int k = 0; for (float t = .0025f; k < 7 && ang >= t; t *= 2.f) k++;
    bd[k]++; bidx[k] += n;
    if (log_on) { static unsigned dd[8], eye_d[3]; static unsigned long long di[8]; static unsigned lastp;
        int q = 0; for (float t = 16.f; q < 7 && d >= t; t *= 2.f) q++;
        dd[q]++; di[q] += n; { const int e = albw_vr2_eye(); eye_d[e < 0 || e > 1 ? 2 : e]++; }
        if (frame_no / 120 != lastp) { lastp = frame_no / 120;
            std::fprintf(stderr, "albw: neighbours: LOD by distance from the head (<16 <32 <64 <128 <256 <512 <1024 more) draws/indices(x1000): ");
            for (int i = 0; i < 8; i++) { std::fprintf(stderr, " [%u/%llu]", dd[i], di[i] / 1000); dd[i] = 0; di[i] = 0; }
            std::fprintf(stderr, "; draws by eye left/right/other: %u/%u/%u (all over 120 frames, the far ones only)\n", eye_d[0], eye_d[1], eye_d[2]); eye_d[0] = eye_d[1] = eye_d[2] = 0; } }
    const bool skip = want && ang < LodAng();
    if (skip) bsd[k]++;
    return skip ? 1 : 0;
}

// pica.c (PWR_ALBW_NEIGHBOUR_TINT): the colour of the area that holds the draw's buffer at va; 0 if none
extern "C" int albw_neighbour_tint(uint32_t va, float out[4]) {
    const int i = SlotOfVa(va);
    if (i < 0) return 0;
    const int ai = ReadSlot(i).area;
    out[0] = kPalette[ai % 12].r; out[1] = kPalette[ai % 12].g; out[2] = kPalette[ai % 12].b; out[3] = 1.f;
    return 1;
}

// pica.c (PWR_ALBW_NEIGHBOUR_CHECK): is a sample of this draw wanted: a slot's first 16 draws of a frame, one such frame in 60. Called from the draw's thread
extern "C" int albw_neighbour_check_due(uint32_t va) {
    const int i = SlotOfVa(va);
    if (i < 0) return 0;
    std::lock_guard<std::mutex> g(acc_lock);
    Acc& ac = accs[i];
    if (!ac.active) { if (frame_no < ac.next) return 0; ac = Acc{}; ac.active = true; ac.frame = frame_no; ac.next = 0;
                      for (int k = 0; k < 3; k++) { ac.ndc[2 * k] = ac.obj[2 * k] = 1e30f; ac.ndc[2 * k + 1] = ac.obj[2 * k + 1] = -1e30f; } }
    return ac.draws < 16;
}
extern "C" void albw_neighbour_check_report(uint32_t va, uint32_t count, const float ndc[6], const float obj[6], uint32_t bad_w, uint32_t far_ndc, const char* srcs) {
    const int i = SlotOfVa(va);
    if (i < 0) return;
    std::lock_guard<std::mutex> g(acc_lock);
    Acc& ac = accs[i];
    if (!ac.active) return;
    ac.draws++; ac.verts += count; ac.bad_w += bad_w; ac.far_ndc += far_ndc;
    for (int k = 0; k < 3; k++) { ac.ndc[2 * k] = std::min(ac.ndc[2 * k], ndc[2 * k]); ac.ndc[2 * k + 1] = std::max(ac.ndc[2 * k + 1], ndc[2 * k + 1]);
                                  ac.obj[2 * k] = std::min(ac.obj[2 * k], obj[2 * k]); ac.obj[2 * k + 1] = std::max(ac.obj[2 * k + 1], obj[2 * k + 1]); }
    if (ac.srcs.find(srcs) == std::string::npos) ac.srcs += std::string(ac.srcs.empty() ? "" : " | ") + srcs;
}

// screen.cpp (at the start): the frame hook, where the game's code is as albw-native knows it
extern "C" void albw_neighbours_install(void) {
    for (const uint32_t pc : kCalls)
        if (!pc || !rt_has_code(pc)) {
            std::fprintf(stderr, "albw: neighbours: the game's code is not where albw-native has it (%06X): the view past the area stays as the game has it\n", pc);
            return;
        }
    if (rt_add_call_hook(Rel(0x002335E0u), RegHook)) std::fprintf(stderr, "albw: registry: the model registry's add watched (PWR_ALBW_NEIGHBOUR_REG_MARGIN, PWR_ALBW_REGISTRY_CAP)\n");
    if (rt_add_call_hook(kMainLoop, MainLoopHook)) std::fprintf(stderr, "albw: neighbours: the terrain around the area drawn where the view reaches past it\n");
}
