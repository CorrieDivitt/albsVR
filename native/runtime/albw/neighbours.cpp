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
#include <memory>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "cpu.h"
#include "release.h"
#include "albw/presentation.h"
#include "scene_guard.h"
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
extern "C" int albw_vr_title_map(float p[3]);   // vr_camera.cpp (CAMERAS): the title scene runs: the whole map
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
constexpr GameAddr kSetLightSet{0x004CE804u};      // (model, base, 0, 1): every material's light set = its file light_set + base; model+0x15c = base
const GameAddr kCalls[] = {kMainLoop, kExpHeapCreate, kSetCurrentHeap, kNew, kNewBchResource, kBchSetUp, kModelResource, kModelCreate, kWorldMatrix, kSetLightSet};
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
// (OBJ2) the objects of the slots: a table of 8-byte entries, below
// (ANIM2: the last 4 KB of the objects' range, kBlock+0x6000..0x7000, are the animation table below: 2048 object entries are plenty (<= 512 models + their resources))
constexpr uint32_t kObjTab = kBlock + 0x2000u, kObjMax = 0x4000u / 8u;
constexpr uint32_t kAnimTab = kBlock + 0x6000u, kAnimMax = 0x1000u / 8u;
static_assert(kObjTab + kObjMax * 8u <= kAnimTab, "the objects' table ends where the animation table begins");
static_assert(kAnimTab + kAnimMax * 8u <= kBlock + 0x7000u, "the animation table ends where the draw array begins");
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
// PWR_ALBW_NEIGHBOUR_OBJECTS=1 (OBJ2, default off): the area's Mass objects (stage System TYP 9: grass, lawn shrubs, pots, hammer pegs, rocks, trees) as look-only models in the copies
struct MassInst { int id; float x, y, z, rx, ry, rz; };   // (stage SRT: translation, rotation in degrees)
struct Area { int course, scene; float x, z, hx, hz; std::string model, archive; int wood = -1; uint32_t bytes = 0;   // (wood: kWoods' place, scene -1)
              float px = 0.f, py = 0.f, pz = 0.f;   // the course's place of the area (the stage's own coordinates start there; x, z = this + the terrain's offset)
              std::vector<MassInst> mass; uint32_t objheap = 0;
              std::vector<MassInst> stat; };   // (OBJS2: the stage's TileTornados and Signboards, Objs TYP 1/3 with FLG 0; its heap is in objheap)   // (OBJ2: the Mass units of the stage; the heap its objects want on top of the terrain's)
// (MASS3: stage ID -> model BCH World/Actor/<name>.bch, in ActorCommon.szs or the area's own archive; lean = the profile's RotaionScale (+0x134). OBJ2, read off the game's own models in the scene list
// (PWR_ALBW_OBJ_GAMELIST, FieldLight27): arg18 = the create argument's +0x18 (1 for grass: 00237A7C makes its models with their own material states, the others' 00238858/004D548C pass 0 and share the resource's);
// layer = the byte the model carries (+0x16a): 0x24 grass and hammer pegs, 0xC4 (the create value) lawn shrubs and pots, 0 = left as created (rocks and trees: not in FieldLight27, unverified))
struct ObjKind { int id; const char* name; bool common; float lean; uint32_t arg18; uint32_t layer; };
constexpr ObjKind kObjKinds[] = {{51, "GrassLight", true, 0.f, 1, 0x24}, {118, "LawnLight", false, .3f, 0, 0}, {89, "PotLight", true, .6f, 0, 0}, {106, "HammerStopLight", false, .6f, 0, 0x24},
                                 {69, "RockSLight", true, 0.f, 0, 0}, {110, "TreeLight", false, 0.f, 0, 0}, {256, "TreeApple", false, 0.f, 0, 0}};
const ObjKind* KindOf(int id) { for (const ObjKind& k : kObjKinds) if (k.id == id) return &k; return nullptr; }
// OBJS2 (PWR_ALBW_NEIGHBOUR_OBJECTS_STATIC=1, default off, needs PWR_ALBW_NEIGHBOUR_OBJECTS=1): the stage's own placed Objs (TYP 1/3) MojTileTornado (stage ID 303, factory 301) and MojSignboard (stage ID 120,
// factory 277) as look-only models. Read off the USA code (game facts): TileTornado ctor 002810A0:0x2811cc-0x28124c = 0014E428(actor, a=1, b=0, c=0, store=1, e=0, f=0) -> 0014DF18, whose create argument
// has +0x18 = a, +0x38 = 1, +0x39 = 0xC4, resource = the actor's list b, model c; then vt+0x10(0x24), flags |= 0x40000000, matrix 004D8AEC from the actor's angle and position, scale from the actor, 004CEAF0.
// Signboard ctor 001C3D30:0x1c3f1c-0x1c3f74 (when 001E6AF8() == 0): twice 0014E428(actor, a=0, b=0, c=model index by name, ...) (Signboard_Upper, then Signboard_Lower), no layer call, flags |= 0x40000000,
// the same matrix. So TileTornado makes +0x18 = 1 and layer 0x24, Signboard +0x18 = 0 and the layer it was created with. (Not copied: the tail of 0014DF18, which sets model flag 0x100000 from the actor's own tables.)
// The stage ID is the entry's "ID" in the Objs list (MASS3 stageid_to_factory.txt). Lean: the profile's RotaionScale (Signboard 0.5, TileTornado 0).
constexpr ObjKind kStatKinds[] = {{303, "TileTornado", false, 0.f, 1, 0x24}, {120, "Signboard", false, .5f, 0, 0}};
const ObjKind* StatKindOf(int id) { for (const ObjKind& k : kStatKinds) if (k.id == id) return &k; return nullptr; }
bool IsStatId(int id) { return StatKindOf(id) != nullptr; }
const ObjKind* AnyKindOf(int id) { const ObjKind* k = KindOf(id); return k ? k : StatKindOf(id); }
bool ObjMgrOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS"); const bool on = e && *e == '1';
    std::fprintf(stderr, "albw: neighbour objects: PWR_ALBW_NEIGHBOUR_OBJECTS=%d (1: the copies of the areas near Link get their Mass objects as models)\n", on ? 1 : 0); return on; }(); return v; }
bool ObjSwapOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_SWAP_TEST"); const bool on = e && *e == '1';
    if (on) std::fprintf(stderr, "albw: neighbour objects: PWR_ALBW_OBJ_SWAP_TEST=1: the swap test's copy of the current area gets its objects too\n"); return on; }(); return v; }
bool ObjOn() { return ObjMgrOn() || ObjSwapOn(); }
// OBJS2: PWR_ALBW_NEIGHBOUR_OBJECTS_STATIC=1 (default off; only with PWR_ALBW_NEIGHBOUR_OBJECTS=1): the stage's TileTornados and Signboards too. Off: nothing of it runs.
bool ObjStaticOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS_STATIC"); const bool want = e && *e == '1';
    const bool on = want && ObjMgrOn();
    if (want) std::fprintf(stderr, "albw: neighbour objects: PWR_ALBW_NEIGHBOUR_OBJECTS_STATIC=1: %s\n", on ? "the stage's TileTornados and Signboards (FLG 0) are look-only models in the copies too" : "IGNORED, PWR_ALBW_NEIGHBOUR_OBJECTS=1 is not set");
    return on; }(); return v; }
// PWR_ALBW_NEIGHBOUR_OBJECTS_KINDS=51,118,... : only those stage IDs (default: all seven)
bool KindWanted(int id) {
    static const std::set<int> only = [] { std::set<int> r; const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS_KINDS"); if (e) for (const char* c = e; *c;) { r.insert(std::atoi(c)); while (*c && *c != ',') c++; if (*c) c++; }
        if (!r.empty()) { std::fprintf(stderr, "albw: neighbour objects: only the kinds"); for (int k : r) std::fprintf(stderr, " %d", k); std::fprintf(stderr, "\n"); } return r; }();
    return only.empty() || only.count(id) != 0;
}
// the areas whose Mass objects are drawn: those whose square is within this many units of Link (PWR_ALBW_NEIGHBOUR_OBJECTS_RADIUS, default 48: the ring round a 32x32 area from anywhere in it, its corner areas included)
float ObjRadius() { static const float v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS_RADIUS"); return e && *e ? static_cast<float>(std::atof(e)) : 48.f; }(); return v; }
constexpr uint32_t kObjHeapPerModel = 3072u;   // (a guess for the heap budget; the log's "heap used" measures it)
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

// ActorCommon.szs (the shared actors' models: grass, pots, rocks), decompressed once
struct CommonSarc { std::vector<uint8_t> arc; std::map<uint32_t, std::pair<uint32_t, uint32_t>> files; uint32_t key = 0; bool ok = false; };
const CommonSarc& Common() {
    static const CommonSarc c = [] {
        CommonSarc s;
        const std::vector<uint8_t> szs = RomFile("Archive/ActorCommon.szs");
        s.arc = Yaz0(szs.data(), szs.size());
        s.ok = Sarc(s.arc, s.files, s.key);
        std::fprintf(stderr, "albw: neighbour objects: ActorCommon.szs %s (%zu bytes unpacked, %zu files)\n", s.ok ? "read" : "NOT read", s.arc.size(), s.files.size());
        return s;
    }();
    return c;
}
// the bytes of a kind's model BCH (World/Actor/<name>.bch): in ActorCommon or in the area's own archive; false when there is none
bool KindBytes(const ObjKind& k, const std::vector<uint8_t>& area_arc, const std::map<uint32_t, std::pair<uint32_t, uint32_t>>& area_files, uint32_t area_key, std::vector<uint8_t>* out, uint32_t* size) {
    const CommonSarc& c = Common();
    const std::vector<uint8_t>& arc = k.common ? c.arc : area_arc;
    const auto& files = k.common ? c.files : area_files;
    const std::string path = std::string("World/Actor/") + k.name + ".bch";
    const auto f = files.find(SarcHash(path, k.common ? c.key : area_key));
    if (f == files.end()) return false;
    if (size) *size = f->second.second - f->second.first;
    if (out) out->assign(arc.begin() + f->second.first, arc.begin() + f->second.second);
    return true;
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
uint32_t HeapSizeFor(uint32_t n, uint32_t extra = 0) {
    uint64_t want;
    if (HeapLoose()) want = static_cast<uint64_t>(n) * 3 / 2 + 0x80000u;
    else {
        want = static_cast<uint64_t>(n) * 5 / 4 + 0x40000u;
        const auto it = g_heap_used.find(n);
        if (it != g_heap_used.end()) want = std::max<uint64_t>(want, static_cast<uint64_t>(it->second) + 0x10000u);
    }
    want += extra;   // (OBJ2: the Mass objects' resources and models, 0 with the switch off)
    const uint32_t r = static_cast<uint32_t>((want + 0xFFFFu) & ~0xFFFFull);
    return r > kSlotSize ? kSlotSize : r;
}

void TreeFillBuild(const std::vector<Area>& list);   // TREEFILL (tree_fill_nb.inc)
void WallEndBuild(const std::vector<Area>& list);   // WALLEND (wall_end.inc)
void StraightBuild(const std::vector<Area>& list);   // STRAIGHT2 (straighten.inc)
// OBJAB (objects_nb.inc, included before FrameHook)
void NobjRead(const Byaml& stage, const std::string& archive, const std::string& terrain, float px, float py, float pz, const std::vector<uint8_t>& arc,
              const std::map<uint32_t, std::pair<uint32_t, uint32_t>>& files, uint32_t key);
void StoryApply(const CPU& at, int i, const Area& a, uint32_t model);
void NobjDrop(const CPU& at, const char* why);
uint32_t NobjReserve();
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
            std::vector<MassInst> mass, stat;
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
                int yt; uint32_t yv;   // OBJ2: the Mass units: System entries with TYP 9 and a stage ID of a kind we know (MASS3)
                if (ObjOn() && stage.Get(stage.Root(), "System", yt, yv) && yt == 0xC0)
                    for (const auto& [et2, ev2] : stage.Items(yv)) {
                        int tt, it2, st2; uint32_t tv, iv2, sv2;
                        if (et2 != 0xC1 || !stage.Get(ev2, "TYP", tt, tv) || static_cast<int32_t>(tv) != 9 || !stage.Get(ev2, "ID", it2, iv2) || !KindOf(static_cast<int32_t>(iv2)) ||
                            !stage.Get(ev2, "SRT", st2, sv2)) continue;
                        const auto srt = stage.Items(sv2);
                        if (srt.size() < 9) continue;
                        float f[9];
                        for (int k = 0; k < 9; k++) f[k] = Byaml::Num(srt[k].first, srt[k].second);
                        mass.push_back({static_cast<int32_t>(iv2), f[6], f[7], f[8], f[3], f[4], f[5]});
                    }
                if (ObjStaticOn() && stage.Get(stage.Root(), "Objs", yt, yv) && yt == 0xC0)   // OBJS2: the placed TileTornados and Signboards: TYP 1 or 3, FLG all 0 (no spawn condition), an SRT
                    for (const auto& [et2, ev2] : stage.Items(yv)) {
                        int tt, it2, st2, ft; uint32_t tv, iv2, sv2, fv;
                        if (et2 != 0xC1 || !stage.Get(ev2, "ID", it2, iv2) || !StatKindOf(static_cast<int32_t>(iv2)) || !KindWanted(static_cast<int32_t>(iv2)) ||
                            !stage.Get(ev2, "TYP", tt, tv) || (static_cast<int32_t>(tv) != 1 && static_cast<int32_t>(tv) != 3) || !stage.Get(ev2, "SRT", st2, sv2)) continue;
                        if (!stage.Get(ev2, "FLG", ft, fv) || ft != 0xC0) continue;
                        bool zero = true;
                        for (const auto& fi : stage.Items(fv)) zero = zero && fi.second == 0;
                        if (!zero) continue;
                        const auto srt = stage.Items(sv2);
                        if (srt.size() < 9) continue;
                        float f[9];
                        for (int k = 0; k < 9; k++) f[k] = Byaml::Num(srt[k].first, srt[k].second);
                        stat.push_back({static_cast<int32_t>(iv2), f[6], f[7], f[8], f[3], f[4], f[5]});
                    }
            }
            Area a;
            a.course = c.number;
            a.scene = number - 1;
            a.px = Byaml::Num(pos[0].first, pos[0].second); a.py = Byaml::Num(pos[1].first, pos[1].second); a.pz = Byaml::Num(pos[2].first, pos[2].second);
            a.x = a.px + ox;
            a.z = a.pz + oz;
            { const std::vector<uint8_t> sb = RomFile("World/Byaml/" + name + "_stage.byaml"); NobjRead(Byaml(sb), name, own[0], a.px, a.py, a.pz, arc, files, key); }   // OBJAB
            a.mass = std::move(mass);
            a.stat = std::move(stat);
            {   // the heap its objects want: the BCHs of its kinds (x1.5 for the resource and set-up) and each model's own
                std::set<int> kinds;
                for (const MassInst& m : a.mass) kinds.insert(m.id);
                uint64_t extra = 0;
                for (int id : kinds) { uint32_t sz = 0; if (KindBytes(*KindOf(id), arc, files, key, nullptr, &sz)) extra += static_cast<uint64_t>(sz) * 3 / 2 + 0x2000u; }
                for (const MassInst& m : a.mass) extra += kObjHeapPerModel;
                std::set<int> skinds;   // (OBJS2: and the statics': the kind's BCH and 3 KB for each of its models, a Signboard has two)
                for (const MassInst& m : a.stat) skinds.insert(m.id);
                for (int id : skinds) { uint32_t sz = 0; if (KindBytes(*StatKindOf(id), arc, files, key, nullptr, &sz)) extra += static_cast<uint64_t>(sz) * 3 / 2 + 0x2000u; }
                for (const MassInst& m : a.stat) extra += kObjHeapPerModel * (m.id == 120 ? 2u : 1u);
                a.objheap = static_cast<uint32_t>(std::min<uint64_t>(extra, 0x500000u));
            }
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
        for (const auto& a : keep) if (a.course == cn) { total += a.bytes; heaps += HeapSizeFor(a.bytes, a.objheap); biggest = std::max<uint64_t>(biggest, a.bytes); cnt++; }
        std::fprintf(stderr, "albw: neighbours: course %d: %d areas, terrain %.2f MB (largest %.2f MB), heaps %.2f MB of the block's %.2f MB\n", cn, cnt, total / 1048576.0, biggest / 1048576.0,
                     heaps / 1048576.0, (kBlockSize - (kHeaps - kBlock)) / 1048576.0);
    }
    for (int i = 0; i < static_cast<int>(std::size(kWoods)); i++) {   // (last: a state's slots know the areas by their places here)
        const Wood& w = kWoods[i];
        for (size_t k = 0; k < keep.size(); k++) {
            if (keep[k].wood >= 0 || keep[k].course != w.course || keep[k].archive != kWoodFrom[w.course]) continue;
            Area a = keep[k];
            a.scene = -1; a.wood = i; a.mass.clear(); a.stat.clear(); a.objheap = 0;
            a.x = (w.x0 + w.x1) / 2; a.z = (w.z0 + w.z1) / 2; a.hx = (w.x1 - w.x0) / 2; a.hz = (w.z1 - w.z0) / 2;
            keep.push_back(a);
            break;
        }
    }
    TreeFillBuild(keep);   // TREEFILL (nothing unless PWR_ALBW_TREE_FILL=1 or PWR_ALBW_TREE_SKIP=1)
    WallEndBuild(keep);    // WALLEND (nothing with PWR_ALBW_WALL_END=0)
    StraightBuild(keep);   // STRAIGHT2
    std::lock_guard<std::mutex> g(areas_lock);
    areas = std::move(keep);
    on_map = std::move(layout);
    areas_state = 2;
}

// ---- calls into the game (from the hook, on the game's thread) ----
extern "C" int albw_bufdiag_on(void);                        // bufdiag.cpp (BUFDIAG1)
extern "C" void albw_bufdiag_ours(uint32_t pc, int enter);
extern "C" void albw_bufdiag_point(const char* where);
extern "C" void albw_bufdiag_install(void);
thread_local int g_in_ours_call;   // (OBJFIX: this thread is inside one of our calls into the game)
uint32_t Call(const CPU& at, uint32_t pc, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    CPU k = at;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = a2; k.r[3] = a3;
    k.r[13] = (at.r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc & ~1u;
    k.thumb = pc & 1;
    const bool diag = albw_bufdiag_on() != 0;   // (BUFDIAG1: PWR_ALBW_BUFDIAG=1)
    if (diag) albw_bufdiag_ours(pc, 1);
    g_in_ours_call++;
    rt_run(&k);
    g_in_ours_call--;
    if (diag) albw_bufdiag_ours(pc, 0);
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
        std::memset(g_mem + kObjTab, 0, kObjMax * 8u);
        std::memset(g_mem + kAnimTab, 0, kAnimMax * 8u);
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
// ---- OBJ2: the objects' table: what each slot's objects are, in the block (so a save state brings it with the slots) ----
// kBlock+0x2000..0x7000 (20 KB, no other user: slot records +0..0x500, trees/ranges +0x800..0xC00, strings +0x1000..~0x1400, draw array +0x7000): 8-byte entries, the object's address,
// the slot + 1 (0 = free), what it is (a stage ID: a model; 0x8000 + a stage ID: the kind's BCH resource)
uint32_t ObjPtr(uint32_t k) { return rd32(kObjTab + k * 8u); }
uint32_t ObjSlot(uint32_t k) { return static_cast<uint32_t>(g_mem[kObjTab + k * 8u + 4] | g_mem[kObjTab + k * 8u + 5] << 8); }
uint32_t ObjType(uint32_t k) { return static_cast<uint32_t>(g_mem[kObjTab + k * 8u + 6] | g_mem[kObjTab + k * 8u + 7] << 8); }
bool ObjAdd(uint32_t ptr, int slot, uint32_t type) {
    for (uint32_t k = 0; k < kObjMax; k++) {
        if (ObjSlot(k)) continue;
        wr32(kObjTab + k * 8u, ptr);
        g_mem[kObjTab + k * 8u + 4] = static_cast<uint8_t>((slot + 1) & 0xFF); g_mem[kObjTab + k * 8u + 5] = static_cast<uint8_t>((slot + 1) >> 8);
        g_mem[kObjTab + k * 8u + 6] = static_cast<uint8_t>(type & 0xFF); g_mem[kObjTab + k * 8u + 7] = static_cast<uint8_t>(type >> 8);
        return true;
    }
    return false;
}
void ObjClear(uint32_t k) { std::memset(g_mem + kObjTab + k * 8u, 0, 8); }
// which: 0 all, 1 the Mass objects' entries only, 2 the statics' (OBJS2: TileTornado, Signboard) only
int ObjCountOf(int slot, int* res = nullptr, int which = 0) {
    int n = 0, r = 0;
    for (uint32_t k = 0; k < kObjMax; k++) {
        if (ObjSlot(k) != static_cast<uint32_t>(slot + 1)) continue;
        const bool st = IsStatId(static_cast<int>(ObjType(k) & 0x7FFF));
        if ((which == 1 && st) || (which == 2 && !st)) continue;
        if (ObjType(k) & 0x8000) r++; else n++;
    }
    if (res) *res = r;
    return n;
}
// ---- ANIM2 (PWR_ALBW_NEIGHBOUR_ANIM; default off): the terrain copies' material animations (water, ...) ----
// Game facts read off the USA code (research/albw-native @ bb279d08, ghidra_fallback/ghidra_analyzed5_v4, GPL-2.0+; facts only, the code below is our own): MapField's constructor 004D1E9C
// (:358-498) and per-frame method 004D14BC bind and advance the material animations of its terrain model. Shared ones: each material animation `a` of the global resource *(mgr+0x7728)
// (list {count +0xD4, data +0xDC}) that 0013388C(a, model) binds gets an entry of the global manager (004AD670; table mgr+0x7738, count +0x7730, capacity +0x7734, 0x1C bytes an entry: one
// frame state for every model); applied per frame by 006901E4(entry, model). Own ones: the area resource's list (same layout); per animation 0010BAB4(0xA8) -> 0016A2FC(o,1,x,1) ->
// 0016A2A4(o,0,a) -> 0016A02C(o,-1,-1,model) -> 0016898C(o,&play); per frame 00169A80(o) then 00168E9C(o,model,0). Both per-frame applies only when the byte model+0x30 is not 0.
// Slit materials (slit_on / slit_off): 004D18B4(model), only when the course byte is 0, 2 or 4.
// The decomp's DAT_ names of the literals are 0x28 below the USA code's: the USA pool words are 0x4D28A8 (the manager's global), 0x4D28AC / B0 / B4 (the play block's 1.0f, 0.0f, -1.0f), 0x4D28B8 (the scene manager's global),
// 0x4D1BCC / BD8 / BDC (the strings "slit_", "on", "off"); read off code.bin, checked at runtime (the log line).
// The animators and entries are kept in a table in the block (types below), cleared when the slot is freed (before its heap goes) or forgotten.
// PWR_ALBW_NEIGHBOUR_ANIM=log: only the load log (counts, nothing bound); =1: bound and advanced; unset / 0: nothing of it runs.
constexpr uint32_t kAnimOwn = 1, kAnimShared = 2;
uint32_t AnimPtr(uint32_t k) { return rd32(kAnimTab + k * 8u); }
uint32_t AnimSlot(uint32_t k) { return static_cast<uint32_t>(g_mem[kAnimTab + k * 8u + 4] | g_mem[kAnimTab + k * 8u + 5] << 8); }
uint32_t AnimType(uint32_t k) { return static_cast<uint32_t>(g_mem[kAnimTab + k * 8u + 6] | g_mem[kAnimTab + k * 8u + 7] << 8); }
bool AnimAdd(uint32_t ptr, int slot, uint32_t type) {
    for (uint32_t k = 0; k < kAnimMax; k++) {
        if (AnimSlot(k)) continue;
        wr32(kAnimTab + k * 8u, ptr);
        g_mem[kAnimTab + k * 8u + 4] = static_cast<uint8_t>((slot + 1) & 0xFF); g_mem[kAnimTab + k * 8u + 5] = static_cast<uint8_t>((slot + 1) >> 8);
        g_mem[kAnimTab + k * 8u + 6] = static_cast<uint8_t>(type & 0xFF); g_mem[kAnimTab + k * 8u + 7] = static_cast<uint8_t>(type >> 8);
        return true;
    }
    return false;
}
int AnimMode() {   // 0 off, 1 log only, 2 on
    static const int v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_ANIM"); int m = 0;
        if (e && *e && *e != '0') m = std::strcmp(e, "log") == 0 ? 1 : 2;
        if (m) std::fprintf(stderr, "albw: neighbours: PWR_ALBW_NEIGHBOUR_ANIM=%s: the copies' terrain material animations: %s\n", e, m == 1 ? "load log only, nothing bound" : "bound and advanced");
        return m; }();
    return v;
}
void AnimForget(int slot) { for (uint32_t k = 0; k < kAnimMax; k++) if (AnimSlot(k) == static_cast<uint32_t>(slot + 1)) std::memset(g_mem + kAnimTab + k * 8u, 0, 8); }   // (never destroyed: they live in the slot's heap, which goes whole)
void ObjForget(int slot) { AnimForget(slot); for (uint32_t k = 0; k < kObjMax; k++) if (ObjSlot(k) == static_cast<uint32_t>(slot + 1)) ObjClear(k); }   // (without destroying: their memory is not the game's any more)
// the slot's objects' destructors (the slot's heap current): the models first, then the resources they use
void ObjFreeEntries(const CPU& at, int slot, int* models_freed = nullptr) {
    int fm = 0;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t k = 0; k < kObjMax; k++) {
            if (ObjSlot(k) != static_cast<uint32_t>(slot + 1) || ((ObjType(k) & 0x8000) != 0) != (pass == 1)) continue;
            const uint32_t p = ObjPtr(k);
            if (p) VCall(at, p, pass == 0 ? 0 : 0x0C);   // (~Model; the resource's deleting destructor)
            fm += pass == 0;
            ObjClear(k);
        }
    if (models_freed) *models_freed = fm;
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
            ObjForget(i);
        }
    }
}

void SlotFree(const CPU& at, int i, const char* why) {
    SlotRec s = ReadSlot(i);
    if (s.area < 0) return;
    AnimForget(i);   // (ANIM2: before the heap goes: nothing applies an animator of a model that is being destroyed)
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = s.heap ? Call(at, kSetCurrentHeap, mgr, s.heap) : 0;
    int objs_freed = 0;
    if (s.heap) ObjFreeEntries(at, i, &objs_freed);   // (OBJ2: the objects before the terrain)
    else ObjForget(i);
    if (objs_freed && dbg > 0) std::fprintf(stderr, "albw: neighbour objects: slot %d: %d object models freed with the slot (%s)\n", i, objs_freed, why);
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
#include "tree_fill_nb.inc"   // TREEFILL
#include "wall_end.inc"       // WALLEND
#include "keep_land.inc"      // GEOMFIX
int CutToSquare(std::vector<uint8_t>& raw, const Area& a, bool in4) {   // (in4: EDGES1, Link in FieldLight4)
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0) { std::fprintf(stderr, "albw: neighbours: %s: %s\n", a.model.c_str(), bf.error); bch_free(&bf); return -1; }
    const auto wall_edits = WallEndCopy(raw, bf, a);   // WALLEND
    int dropped = 0;
    constexpr float kPieceMax = 8.f;
    // GEOMFIX: this area's places to keep past its square, and what was kept
    std::vector<const KeepRect*> rects;
    if (KeepLandOn()) {
        for (const KeepRect& r : kKeepLand)
            if (r.area == AreaNumber(a)) rects.push_back(r.area == kWestEnd.area && r.x0 == kWestEnd.x0 && WestEndOn() ? &kWestEnd : in4 && IsEastSlope(r) ? &kEastSlope4 : &r);
        for (const KeepRect& r : kMoatRows)   // SPOTFIX
            if (r.area == AreaNumber(a) && MoatKeepOn()) rects.push_back(&r);
    }
    int clouds = 0, cloud_tris = 0;   // SPOTFIX (kCloudOut)
    int kept = 0, rowed = 0;
    float kept_area = 0.f;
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
            bool cloud_out = false;   // SPOTFIX: a painted-cloud mesh left out of our copy (its triangles collapsed, as cut ones)
            for (const CloudOut& o : kCloudOut) {
                const char* name = m->material < md->material_count ? md->materials[m->material].name : nullptr;
                if (mi == 0 && o.area == AreaNumber(a) && o.mesh == k && name && std::strstr(name, "m_sp_vr_cloud")) cloud_out = CloudStripsOutOn();
            }
            clouds += cloud_out;
            std::vector<uint8_t> big(nv, 0), stays(nv, 0);   // (stays: GEOMFIX: a vertex not moved onto the edge)
            // GEOMFIX: nothing of a backdrop mesh (the two cloud rooms of FieldLight3 and 4 reach far past the square) or a painted cloud, no tree and no tree shadow
            bool keepable = !rects.empty();
            if (keepable) {
                const float reach = std::max(a.hx, a.hz) + 45.f;
                for (uint32_t i = 0; i < nv; i++) keepable &= std::fabs(vx[i]) <= reach && std::fabs(vz[i]) <= reach && vy[i] <= 90.f;
                const char* name = m->material < md->material_count ? md->materials[m->material].name : nullptr;
                if (name && (std::strstr(name, "Tree") || std::strstr(name, "shadow") || std::strstr(name, "m_sp_vr"))) keepable = false;   // (m_sp_vr*: painted clouds)
                if (keepable)
                    for (uint32_t i = 0; i < nv; i++) stays[i] = InKeep(rects, a.x + vx[i], vy[i], a.z + vz[i]);
            }
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                uint8_t* ix = raw.data() + (sm->indices - bf.data);
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    const uint32_t v[3] = {index(sm, t), index(sm, t + 1), index(sm, t + 2)};
                    if (TreeFillSpared(a, vx, vy, vz, v)) continue;   // TREEFILL
                    const float* b = &box[4 * static_cast<size_t>(UfFind(par, v[0]))];
                    float cx, cz;
                    if (b[1] - b[0] <= kPieceMax && b[3] - b[2] <= kPieceMax) { cx = (b[0] + b[1]) / 2; cz = (b[2] + b[3]) / 2; }
                    else {
                        const float tx[3] = {vx[v[0]], vx[v[1]], vx[v[2]]}, tz[3] = {vz[v[0]], vz[v[1]], vz[v[2]]};
                        big[v[0]] = big[v[1]] = big[v[2]] = 1;
                        cx = cz = TriOverlaps(tx, tz, a.hx, a.hz) ? 0.f : 1e30f;
                    }
                    if (!cloud_out && cx >= -a.hx && cx <= a.hx && cz >= -a.hz && cz <= a.hz) continue;
                    if (keepable && !cloud_out) {   // GEOMFIX: by the triangle's middle (a small piece: the piece's, as the cut)
                        const bool small = b[1] - b[0] <= kPieceMax && b[3] - b[2] <= kPieceMax;
                        const float px = small ? (b[0] + b[1]) / 2 : (vx[v[0]] + vx[v[1]] + vx[v[2]]) / 3, pz = small ? (b[2] + b[3]) / 2 : (vz[v[0]] + vz[v[1]] + vz[v[2]]) / 3;
                        const float py = (vy[v[0]] + vy[v[1]] + vy[v[2]]) / 3;
                        if (InKeep(rects, a.x + px, py, a.z + pz) && !LeftOut(AreaNumber(a), a.x + (vx[v[0]] + vx[v[1]] + vx[v[2]]) / 3, py, a.z + (vz[v[0]] + vz[v[1]] + vz[v[2]]) / 3)) {
                            stays[v[0]] = stays[v[1]] = stays[v[2]] = 1;
                            const float ux = vx[v[1]] - vx[v[0]], uy = vy[v[1]] - vy[v[0]], uz = vz[v[1]] - vz[v[0]], wx = vx[v[2]] - vx[v[0]], wy = vy[v[2]] - vy[v[0]], wz = vz[v[2]] - vz[v[0]];
                            const float n2 = std::sqrt((uy * wz - uz * wy) * (uy * wz - uz * wy) + (uz * wx - ux * wz) * (uz * wx - ux * wz) + (ux * wy - uy * wx) * (ux * wy - uy * wx));
                            if (n2 > 0.f) { kept++; kept_area += n2 / 2; }
                            continue;
                        }
                    }
                    for (uint32_t c = 1; c < 3; c++) {
                        const uint32_t e = t + c;
                        if (sm->index_16bit) { ix[2 * e] = static_cast<uint8_t>(v[0]); ix[2 * e + 1] = static_cast<uint8_t>(v[0] >> 8); }
                        else ix[e] = static_cast<uint8_t>(v[0]);
                    }
                    if (cloud_out) cloud_tris++; else dropped++;
                }
            }
            // LEDGEFIX: past the map's side edges a point keep_land left in place is still held to the area's own rows (kOwnRows, wall_end.inc)
            const OwnRow* row = nullptr;
            if (OwnRowsOn())
                for (const OwnRow& o : kOwnRows)
                    if (o.area == AreaNumber(a)) row = &o;
            if (!pa->fixed && !skinned && m->vertices && pa->scale != 0) {   // the ground's vertices past the square onto its edge
                uint8_t* vb = raw.data() + (m->vertices - bf.data);
                for (uint32_t i = 0; i < nv; i++) {
                    if (!big[i] || (stays[i] && !(row && std::fabs(a.x + vx[i]) >= 127.99f))) continue;
                    float p[4];
                    bch_vertex_attr(m, pa, i, p);
                    float lo[3] = {-a.hx, 0, -a.hz}, hi[3] = {a.hx, 0, a.hz};
                    if (stays[i]) { lo[0] = -1e9f; hi[0] = 1e9f; lo[2] = row->z0 - a.z; hi[2] = row->z1 - a.z; }   // LEDGEFIX
                    bool moved = false;
                    for (int c = 0; c < 3 && c < pa->components; c += 2) {
                        const float w = p[c] + m->position_offset[c];
                        if (w >= lo[c] && w <= hi[c]) continue;
                        const float edge = (w > hi[c] ? hi[c] : lo[c]) - m->position_offset[c];
                        float r = edge / pa->scale;
                        r = w > hi[c] ? std::floor(r) : std::ceil(r);
                        moved = true;
                        uint8_t* q = vb + static_cast<size_t>(i) * m->stride + pa->offset;
                        switch (pa->type) {
                        case BCH_TYPE_S8: reinterpret_cast<int8_t*>(q)[c] = static_cast<int8_t>(r); break;
                        case BCH_TYPE_U8: q[c] = static_cast<uint8_t>(r); break;
                        case BCH_TYPE_S16: { const int16_t v16 = static_cast<int16_t>(r); std::memcpy(q + 2 * c, &v16, 2); break; }
                        default: { const float f = edge / pa->scale; std::memcpy(q + 4 * c, &f, 4); break; }
                        }
                    }
                    rowed += stays[i] && moved;
                }
            }
        }
    }
    WallEndAgain(raw, wall_edits);   // WALLEND (H82; empty with PWR_ALBW_WALL_BLOCK=0)
    bch_free(&bf);
    if (clouds) std::fprintf(stderr, "albw: cloud strips: %s: %d mesh(es), %d triangles left out\n", a.archive.c_str(), clouds, cloud_tris);
    if (rowed) std::fprintf(stderr, "albw: own rows: %s: %d point(s) past the map's edge held to its own rows\n", a.archive.c_str(), rowed);
    if (!rects.empty()) std::fprintf(stderr, "albw: keep land: %s: %d triangles (area %.0f) kept past its square, %d cut\n", a.archive.c_str(), kept, kept_area, dropped);
    return dropped;
}

// What the game culls a mesh by: boxes (middle, half its size: six floats) one after another, the whole mesh's, then those of
// its halves, their halves and so on down to its parts' (2 x parts - 1 in all). Found by what the points say they are: where
// the first is, and each part's. False when they are not there
struct Boxes { size_t first = 0; std::vector<size_t> part; };
bool FindBoxes(const std::vector<uint8_t>& raw, const BchFile& bf, const BchMesh* m, Boxes& out, size_t from = 0) {   // (from: H83, the search's start)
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
    for (size_t at = from; at + nodes * 24 <= raw.size(); at += 4) {
        if (!is(at, want[parts])) continue;
        out.first = at;
        out.part.clear();
        for (size_t k = 0; k < nodes && out.part.size() < parts; k++)   // (the parts' in their order)
            if (is(at + k * 24, want[out.part.size()])) out.part.push_back(at + k * 24);
        if (out.part.size() == parts) return true;
    }
    return false;
}
#include "straighten.inc"     // STRAIGHT2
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
// OBJ2: the model BCHs an area's Mass objects use (by stage ID), read with its terrain on the worker and kept for the session (a few 100 KB an area)
struct ObjData { struct One { std::vector<uint8_t> bch; std::string model; std::vector<std::string> models; }; std::map<int, One> kind, stat; };   // (OBJS2: stat = the TileTornado/Signboard kinds, models = the model names in the order the game makes them)
std::mutex obj_lock;
std::map<std::string, std::shared_ptr<ObjData>> obj_cache;   // (obj_lock) by archive name
std::shared_ptr<ObjData> MakeObjData(const Area& a, const std::vector<uint8_t>& arc, const std::map<uint32_t, std::pair<uint32_t, uint32_t>>& files, uint32_t key) {
    auto d = std::make_shared<ObjData>();
    std::set<int> ids;
    for (const MassInst& m : a.mass) if (KindWanted(m.id)) ids.insert(m.id);
    for (int id : ids) {
        const ObjKind& k = *KindOf(id);
        ObjData::One one;
        if (!KindBytes(k, arc, files, key, &one.bch, nullptr)) { std::fprintf(stderr, "albw: neighbour objects: %s: kind %d (%s): no World/Actor/%s.bch in %s: its objects left out\n", a.archive.c_str(), id, k.name, k.name, k.common ? "ActorCommon" : "the area"); continue; }
        BchFile bf;
        std::memset(&bf, 0, sizeof bf);
        std::vector<uint8_t> copy = one.bch;
        if (bch_load(&bf, copy.data(), copy.size()) == 0 && bf.model_count > 0 && bf.models[0].name) one.model = bf.models[0].name;
        bch_free(&bf);
        if (one.model.empty()) { std::fprintf(stderr, "albw: neighbour objects: %s: kind %d (%s): the BCH has no model: left out\n", a.archive.c_str(), id, k.name); continue; }
        if (StraightOn()) StraightBytes(one.bch, nullptr, k.name, 0.f, 0.f, StraightNormals(), nullptr, StraightGroups());   // STRAIGHT4
        d->kind[id] = std::move(one);
    }
    std::set<int> sids;   // OBJS2: the statics' kinds
    for (const MassInst& m : a.stat) sids.insert(m.id);
    for (int id : sids) {
        const ObjKind& k = *StatKindOf(id);
        ObjData::One one;
        if (!KindBytes(k, arc, files, key, &one.bch, nullptr)) { std::fprintf(stderr, "albw: neighbour objects: %s: static kind %d (%s): no World/Actor/%s.bch in the area: its objects left out\n", a.archive.c_str(), id, k.name, k.name); continue; }
        BchFile bf;
        std::memset(&bf, 0, sizeof bf);
        std::vector<uint8_t> copy = one.bch;
        if (bch_load(&bf, copy.data(), copy.size()) == 0) {
            if (id == 120) {   // Signboard: Signboard_Upper, then Signboard_Lower (001C3D30), whichever order the BCH lists them
                for (const char* want : {"Signboard_Upper", "Signboard_Lower"})
                    for (int q = 0; q < bf.model_count; q++) if (bf.models[q].name && !std::strcmp(bf.models[q].name, want)) { one.models.push_back(want); break; }
                if (one.models.size() != 2) one.models.clear();
            } else if (bf.model_count > 0 && bf.models[0].name) one.models.push_back(bf.models[0].name);
        }
        bch_free(&bf);
        if (one.models.empty()) { std::fprintf(stderr, "albw: neighbour objects: %s: static kind %d (%s): the BCH has not the model(s) wanted: left out\n", a.archive.c_str(), id, k.name); continue; }
        if (StraightOn()) StraightBytes(one.bch, nullptr, k.name, 0.f, 0.f, StraightNormals(), nullptr, StraightGroups());   // STRAIGHT4
        d->stat[id] = std::move(one);
    }
    std::lock_guard<std::mutex> g(obj_lock);
    obj_cache[a.archive] = d;
    return d;
}
struct Prepared { std::vector<uint8_t> bch; int dropped = 0; double ms = 0; uint32_t trees = 0, trees_end = 0; int parts = 0; std::vector<int> counts; bool straight = false, in4 = false; };   // (trees: where their points are in it; parts: NATIVE2)
// NATIVE2 (PWR_ALBW_NATIVE_NB, default off; native_nb_game.inc, included before FrameHook)
bool NnArea(const std::string& archive);
std::vector<size_t> NnFindBoxes(const std::vector<uint8_t>& raw, const Area& a, int* indices, std::vector<int>* counts, int model = 0);
void NnOpenBoxes(std::vector<uint8_t>& raw, const std::vector<size_t>& at);
void NnLoaded(int i, const Area& a, const Prepared& p);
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
Prepared ReadTerrain(const Area& a, bool force_uncut = false) {
    Prepared r;
    r.straight = StraightOn();   // STRAIGHT2: set before any way out, or a read that fails would count as stale and be asked for every frame
    r.in4 = AreaNumber(a) == 3 && link_in_4;   // EDGES1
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
    std::vector<size_t> nn_boxes;   // (NATIVE2: found before the cut, which moves points; opened after it)
    if (NnArea(a.archive)) nn_boxes = NnFindBoxes(r.bch, a, &r.parts, &r.counts);
    // STRAIGHT2: after the cull boxes were found (they are found by the authored points), before the cut moves any
    if (r.straight && a.wood < 0) StraightBytes(r.bch, a.archive.c_str(), nullptr, a.x, a.z, StraightNormals(), nullptr, StraightGroups());
    if (a.wood >= 0) {
        r.dropped = MakeWood(r.bch, a);
        if (r.dropped < 0) r.bch.clear();
    } else r.dropped = (uncut || force_uncut) ? 0 : CutToSquare(r.bch, a, r.in4);
    if (!r.bch.empty() && a.wood < 0) MakeTwoSided(r.bch, a);   // GEOMFIX
    if (!r.bch.empty()) FindTrees(r);
    if (!r.bch.empty() && !nn_boxes.empty()) NnOpenBoxes(r.bch, nn_boxes);   // (NATIVE2: every part drawn, so all of it is recorded)
    if (!r.bch.empty() && a.wood < 0 && ObjOn() && (!a.mass.empty() || !a.stat.empty())) MakeObjData(a, arc, files, key);
    r.ms = Ms() - t0;
    return r;
}
// the objects' BCHs of an area (read with its terrain; read again here if it was not)
std::shared_ptr<ObjData> ObjDataFor(const Area& a) {
    { std::lock_guard<std::mutex> g(obj_lock); const auto it = obj_cache.find(a.archive); if (it != obj_cache.end()) return it->second; }
    const std::vector<uint8_t> szs = RomFile("Archive/" + a.archive + ".szs");
    const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
    uint32_t key = 0;
    if (!Sarc(arc, files, key)) return nullptr;
    return MakeObjData(a, arc, files, key);
}

// CAP3: PWR_ALBW_MODEL_CAP=<n> (at most 1536; 0 or 512 = the game's 512): the game's model array S+0x5C raised (hook below); its extra nodes and the moved pointer array live in the
// block's last 16 KB (kModelTail), which the heaps then do not use
constexpr uint32_t kModelCapMax = 1536u, kModelTailSize = 0x4000u, kModelTail = kBlock + kBlockSize - kModelTailSize;
constexpr uint32_t kModelNodes = kModelTail, kModelPtrs = kModelTail + 0x2000u;   // 1024 nodes of 8 bytes (8 KB); 1536 pointers (6 KB)
static_assert(kModelPtrs + kModelCapMax * 4u <= kModelTail + kModelTailSize, "the model cap's buffers fit the block's last 16 KB");
// OBJFIX: unset, with PWR_ALBW_NEIGHBOUR_OBJECTS=1, the default is 1024 and OUR objects are still held to 512: the room above is the game's (OBJINV1: during a
// crossing the two areas and our objects filled the 512 and 001300D4 silently refused the game's own bushes, tiles and paintings)
constexpr uint32_t kModelCapDefault = 1024u;
bool ModelCapExplicit() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_MODEL_CAP"); return e && *e; }(); return v; }
uint32_t ModelCapWant() { static const uint32_t v = [] { const char* e = std::getenv("PWR_ALBW_MODEL_CAP"); const int n = ModelCapExplicit() ? std::atoi(e) : ObjMgrOn() ? static_cast<int>(kModelCapDefault) : 0;
    const uint32_t w = n <= 512 ? 0u : static_cast<uint32_t>(std::min<int>(n, static_cast<int>(kModelCapMax)));
    if (w) std::fprintf(stderr, "albw: model cap: %u (%s; PWR_ALBW_MODEL_CAP=0 gives the game's 512): the game's model array raised%s; the block's last %u KB are kept for it\n", w,
                        ModelCapExplicit() ? "PWR_ALBW_MODEL_CAP" : "default with neighbour objects", ModelCapExplicit() ? "" : ", our objects still held to 512", kModelTailSize >> 10);
    else std::fprintf(stderr, "albw: model cap: the game's 512 (not raised)\n"); return w; }(); return v; }
bool g_model_cap_blocked = false;   // (OBJFIX: a loaded state has a slot where the raised array would go)
uint32_t BlockEnd() {   // (OBJFIX: a state saved with the array raised keeps its tail even with the switch off)
    const uint32_t S = rd32(Rel(0x0070B960u));
    const bool raised = S >= 0x00100000u && k_region_state(S) && k_region_state(S + 0x70) && rd32(S + 0x64) == kModelPtrs;
    if (const uint32_t r = NobjReserve()) return kBlock + kBlockSize - r;   // (OBJAB: the object template's heap and the model array's tail)
    return kBlock + kBlockSize - (ModelCapWant() || raised ? kModelTailSize : 0u);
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
    return at + size <= BlockEnd() ? at : 0;
}

// PWR_ALBW_NEIGHBOUR_LIGHTSET=1 (default off; LIGHT2): a copy's materials take light-set base 0 (the model's +0x15c is -1 at creation), the game's own terrain has 3.
// After the copy is made the game's 004CE804(model, base, 0, 1) is called, base = +0x15c of the game's own list-drawn terrain model (as SwapHide finds it), else 3.
bool LightSetOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_LIGHTSET"); const bool on = e && *e == '1';
    std::fprintf(stderr, "albw: neighbours: PWR_ALBW_NEIGHBOUR_LIGHTSET=%d (1: the copies bind the game's terrain light-set base)\n", on ? 1 : 0); return on; }(); return v; }
// +0x15c of the game's own terrain model (list-drawn, flag 0x2000000, not ours; a plausible base 0..15): true and *base when found
// the first materials' light-set words (state+0x20 of the 0x154-byte states at **(model+0x20), count at +4) and the file's own (params +0x54)
std::string LsWords(uint32_t model) {
    char b[160]; std::string r;
    const uint32_t st = rd32(model + 0x20);
    if (st < 0x00100000u || !k_region_state(st + 8)) return "no state";
    const uint32_t arr = rd32(st), cnt = rd32(st + 4);
    if (arr < 0x00100000u || !k_region_state(arr + 0x154)) return "no array";
    for (uint32_t i = 0; i < cnt && i < 5; i++) {
        const uint32_t w = arr + i * 0x154 + 0x20;
        if (!k_region_state(w + 2)) break;
        std::snprintf(b, sizeof b, " %u", static_cast<unsigned>(g_mem[w] | g_mem[w + 1] << 8)); r += b;
    }
    std::snprintf(b, sizeof b, " (of %u)", cnt); r += b;
    return r;
}
bool GameTerrainBase(int32_t* base, uint32_t* model_out, float wx, float wz) {
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene < 0x00100000u || !k_region_state(scene)) return false;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    const bool table = areas_state.load() == 2;   // (the list is not changed once read; no lock, as SlotFree)
    float best = 1e30f;
    bool found = false;
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) break;
        const uint32_t model = n - 0x10;
        n = rd32(n + 4);
        bool ours = false;
        for (int i = 0; i < kSlots; i++) ours |= ReadSlot(i).model == model && ReadSlot(i).area >= 0;
        if (ours || !k_region_state(model + 0x160)) continue;
        if (!(rd32(model + MFlags) & 0x2000000u)) continue;
        const int32_t b = static_cast<int32_t>(rd32(model + 0x15c));
        if (b < 0 || b > 15) continue;
        float t[3];
        std::memcpy(&t[0], g_mem + model + MLocal + 12, 4); std::memcpy(&t[2], g_mem + model + MLocal + 44, 4);
        if (table) {   // the game's terrain: its place is an area's centre (as SwapHide)
            bool centre = false;
            for (const Area& a : areas) centre |= a.wood < 0 && std::fabs(t[0] - a.x) <= 2.f && std::fabs(t[2] - a.z) <= 2.f;
            if (!centre) continue;
        }
        const float d = std::hypot(t[0] - wx, t[2] - wz);
        if (d < best) { best = d; *base = b; *model_out = model; found = true; }
    }
    return found;
}

// The one light-set binding of the copies (terrain and objects): the base of the game's own terrain nearest the area (else 3), and 004CE804(model, base, 0, 1)
int32_t LightSetBaseFor(const Area& a, bool* found, uint32_t* game_model = nullptr) {
    int32_t gb = 3; uint32_t gm = 0;
    const bool f = GameTerrainBase(&gb, &gm, a.x, a.z);
    if (found) *found = f;
    if (game_model) *game_model = gm;
    return gb;
}
int32_t AreaLightBase(const CPU& at, const Area& a);   // LIGHT3 (area_light.inc): the base of that area's own light, -1: none
void AreaLightFrame(const CPU& at);
void LightSetBind(const CPU& at, uint32_t model, int32_t base) { Call(at, kSetLightSet, model, static_cast<uint32_t>(base), 0, 1); }

// ---- ANIM2 (see AnimMode): the game's functions (USA addresses) ----
constexpr GameAddr kAnObjNew{0x0010BAB4u}, kAnCtor{0x0016A2FCu}, kAnSetAnim{0x0016A2A4u}, kAnBind{0x0016A02Cu}, kAnPlay{0x0016898Cu}, kAnAdvance{0x00169A80u}, kAnApply{0x00168E9Cu},
                   kAnShared{0x006901E4u}, kAnCanBind{0x0013388Cu}, kAnEntry{0x004AD670u}, kAnSlit{0x004D18B4u}, kAnMatName{0x00584BC4u};
bool AnimCodeOk() {
    static const bool v = [] {
        const GameAddr all[] = {kAnObjNew, kAnCtor, kAnSetAnim, kAnBind, kAnPlay, kAnAdvance, kAnApply, kAnShared, kAnCanBind, kAnEntry, kAnSlit, kAnMatName};
        for (const GameAddr& g : all) { const uint32_t pc = g; if (!pc || !rt_has_code(pc)) { std::fprintf(stderr, "albw: neighbours: anim: the game's code is not where albw-native has it (%06X): no animations\n", pc); return false; } }
        return true; }();
    return v;
}
// the pointer is a plausible object of the game's memory (a word of it readable)
bool AnimOkPtr(uint32_t p, uint32_t span = 4) { return p >= 0x00100000u && k_region_state(p) && k_region_state(p + span - 1); }
std::atomic<unsigned> anim_frame_calls{0};
double anim_frame_ms = 0, anim_own_ms = 0, anim_first_ms = 0, anim_second_ms = 0, anim_rest_ms = 0; unsigned anim_rest_n = 0;
// after the slot's terrain model was made (the slot's heap current, as the game's constructor has its own): count what the area's and the game's material animations bind to the model
// and (mode 2) bind them as MapField's constructor does; the slit materials hidden as the game does
void AnimLoad(const CPU& at, int i, const Area& a, uint32_t res, uint32_t mres, uint32_t model) {
    if (!AnimMode() || !AnimCodeOk() || !res || !model) return;
    const bool on = AnimMode() == 2;
    const uint32_t n = rd32(res + 0xD4), data = rd32(res + 0xDC);
    uint32_t chk0 = 0, chk1 = 0;
    if (AnimOkPtr(res + 0xD0)) { chk0 = rd32(res + 0xD0); if (AnimOkPtr(chk0)) chk1 = rd32(chk0); }
    const bool listok = n == 0 || (n <= 512 && AnimOkPtr(data, n * 4));
    // own: the area resource's list
    std::vector<uint32_t> own;
    if (listok) for (uint32_t k = 0; k < n; k++) {
        const uint32_t an = rd32(data + k * 4);
        if (!AnimOkPtr(an, 8)) continue;
        const uint32_t d = rd32(an);
        if (!AnimOkPtr(d, 8) || g_mem[d + 5] != 1) continue;
        if (Call(at, kAnCanBind, an, model) != 0) own.push_back(an);
    }
    // shared: the global manager's resource
    const uint32_t mgrp = rd32(Rel(0x004D28A8u)), mgr = AnimOkPtr(mgrp) ? rd32(mgrp) : 0;
    const uint32_t sres = AnimOkPtr(mgr + 0x7728, 4) ? rd32(mgr + 0x7728) : 0;
    const uint32_t sn = AnimOkPtr(sres + 0xD4) ? rd32(sres + 0xD4) : 0, sdata = AnimOkPtr(sres + 0xDC) ? rd32(sres + 0xDC) : 0;
    std::vector<uint32_t> shared;
    if (sres && sn <= 1024 && AnimOkPtr(sdata, sn * 4 + 4)) for (uint32_t k = 0; k < sn; k++) {
        const uint32_t an = rd32(sdata + k * 4);
        if (!AnimOkPtr(an, 8)) continue;
        const uint32_t d = rd32(an);
        if (!AnimOkPtr(d, 8) || g_mem[d + 5] != 1) continue;
        if (Call(at, kAnCanBind, an, model) != 0) shared.push_back(an);
    }
    // slit materials: the model's material names
    const uint32_t nmat = AnimOkPtr(model + 0x5C) ? rd32(model + 0x5C) : 0;
    const uint32_t pre = rd32(Rel(0x004D1BCCu)), lon = rd32(Rel(0x004D1BD8u)), loff = rd32(Rel(0x004D1BDCu));
    unsigned slit_on = 0, slit_off = 0;
    if (nmat <= 512 && AnimOkPtr(pre, 5) && std::memcmp(g_mem + pre, "slit_", 5) == 0 && AnimOkPtr(lon, 2) && AnimOkPtr(loff, 3)) for (uint32_t m = 0; m < nmat; m++) {
        const uint32_t nm = Call(at, kAnMatName, model, m);
        if (!AnimOkPtr(nm, 8) || std::memcmp(g_mem + nm, g_mem + pre, 5) != 0) continue;
        if (std::memcmp(g_mem + nm + 5, g_mem + lon, 2) == 0) slit_on++;
        else if (std::memcmp(g_mem + nm + 5, g_mem + loff, 3) == 0) slit_off++;
    }
    const uint32_t smgrp = rd32(Rel(0x004D28B8u)), smgr = AnimOkPtr(smgrp) ? rd32(smgrp) : 0;
    const int course = AnimOkPtr(smgr + 0x18) ? g_mem[smgr + 0x18] : -1;
    const bool gate = course == 0 || course == 2 || course == 4;
    const unsigned tcount = AnimOkPtr(mgr + 0x7730) ? rd32(mgr + 0x7730) : 0, tcap = AnimOkPtr(mgr + 0x7734) ? rd32(mgr + 0x7734) : 0;
    std::fprintf(stderr, "albw: neighbours: anim %s slot %d: res+0xD4=%u own=%zu shared=%zu slit=%u (on %u, off %u); res+0xD0 -> %08x -> %08x, model resource %08x: %s; global list %u, entry table %u of %u; course byte %d (gate %s, scene manager == %08x: %s); model+0x30 = %d; mode %s\n",
                 a.archive.c_str(), i, n, own.size(), shared.size(), slit_on + slit_off, slit_on, slit_off, AnimOkPtr(res + 0xD0) ? res + 0xD0 : 0u, chk0, mres, chk1 == mres ? "equal" : "NOT EQUAL", sn, tcount, tcap,
                 course, gate ? "open" : "closed", smgr, smgr == rd32(kSceneMgr) ? "the same as the scene manager" : "NOT the scene manager", AnimOkPtr(model + 0x30) ? g_mem[model + 0x30] : -1, on ? "bind" : "log only");
    if (on && (rd32(Rel(0x004D28ACu)) != 0x3F800000u || rd32(Rel(0x004D28B0u)) != 0u || rd32(Rel(0x004D28B4u)) != 0xBF800000u || !mgr)) { std::fprintf(stderr, "albw: neighbours: anim: the play block's literals are not as in the USA code (%08x %08x %08x, manager %08x): nothing bound\n", rd32(Rel(0x004D28ACu)), rd32(Rel(0x004D28B0u)), rd32(Rel(0x004D28B4u)), mgr); return; }
    if (!on || !listok) return;
    // the play block 0016898C reads (words: [0] count 1, [1] 3, [2] -> [3], [3] the entry: id 0, [4] 0x4D2888, [5] 0x4D2884, [6] 0x4D288C, [7] 0x4D2884, [8] byte 0xFF, [0x15] 10, [0x16] 0)
    const uint32_t play = kScratch + 0xA00u;   // (the scratch's tail: the strings and the create argument end well below 0x400)
    unsigned made = 0, skipped = 0;
    for (const uint32_t an : own) {
        std::memset(g_mem + play, 0, 0x80);
        wr32(play + 0x00, 1); wr32(play + 0x04, 3); wr32(play + 0x08, play + 0x0C); wr32(play + 0x0C, 0);
        wr32(play + 0x10, rd32(Rel(0x004D28B0u))); wr32(play + 0x14, rd32(Rel(0x004D28ACu))); wr32(play + 0x18, rd32(Rel(0x004D28B4u))); wr32(play + 0x1C, rd32(Rel(0x004D28ACu)));
        wr32(play + 0x20, 0xFF); wr32(play + 0x54, 10); wr32(play + 0x58, 0);
        uint32_t o = Call(at, kAnObjNew, 0xA8);
        if (!o) { skipped++; continue; }
        o = Call(at, kAnCtor, o, 1, 0, 1);
        if (!o) { skipped++; continue; }
        Call(at, kAnSetAnim, o, 0, an);
        Call(at, kAnBind, o, 0xFFFFFFFFu, 0xFFFFFFFFu, model);
        Call(at, kAnPlay, o, play);
        if (!AnimAdd(o, i, kAnimOwn)) { std::fprintf(stderr, "albw: neighbours: anim: the animation table is full: an animator of slot %d is not advanced\n", i); skipped++; continue; }
        made++;
    }
    unsigned sh = 0;
    for (const uint32_t an : shared) {
        uint32_t e = 0;
        for (uint32_t k = 0; k < tcount && AnimOkPtr(mgr + 0x7738) && AnimOkPtr(rd32(mgr + 0x7738), 0x1C); k++) { const uint32_t p = rd32(mgr + 0x7738) + k * 0x1C; if (rd32(p) == an) { e = p; break; } }
        if (!e) {
            const unsigned cnt = rd32(mgr + 0x7730), cap = rd32(mgr + 0x7734);
            if (cnt >= cap) { std::fprintf(stderr, "albw: neighbours: anim: the game's entry table is full (%u of %u): the shared animation %08x is not bound for slot %d\n", cnt, cap, an, i); skipped++; continue; }   // (the game would write through the null 004AD670 returns)
            e = Call(at, kAnEntry, mgr, an);
        }
        if (!e) { skipped++; continue; }
        if (!AnimAdd(e, i, kAnimShared)) { std::fprintf(stderr, "albw: neighbours: anim: the animation table is full: a shared animation of slot %d is not advanced\n", i); skipped++; continue; }
        sh++;
    }
    if (gate && slit_on + slit_off) {
        const uint32_t vis0 = rd32(model + 0x28);
        unsigned before_bits[3] = {2, 2, 2}; int nb = 0;   // (the slit materials' bits before the call)
        for (uint32_t m = 0; m < nmat && m < 512 && nb < 3; m++) {
            const uint32_t nm = Call(at, kAnMatName, model, m), mat = AnimOkPtr(rd32(model + 0x64) + m * 4) ? rd32(rd32(model + 0x64) + m * 4) : 0;
            if (!AnimOkPtr(nm, 8) || std::memcmp(g_mem + nm, "slit_", 5) != 0 || !AnimOkPtr(mat + 0x90) || !AnimOkPtr(rd32(mat + 0x90), 6)) continue;
            const unsigned node = g_mem[rd32(mat + 0x90) + 4] | g_mem[rd32(mat + 0x90) + 5] << 8;
            before_bits[nb++] = AnimOkPtr(vis0 + node / 8) ? (g_mem[vis0 + node / 8] >> (node & 7)) & 1 : 3;
        }
        Call(at, kAnSlit, model);
        std::fprintf(stderr, "albw: neighbours: anim %s slot %d: slit materials' visibility bits before the call: %u %u %u\n", a.archive.c_str(), i, before_bits[0], before_bits[1], before_bits[2]);
        std::fprintf(stderr, "albw: neighbours: anim %s slot %d: slit flag byte (*0x709C38) %d, model+0x28 %08x -> %08x\n", a.archive.c_str(), i, g_mem[Rel(0x00709C38u)], vis0, rd32(model + 0x28));
        if (dbg > 0) {   // (the visibility bit of each mesh node of the slit materials, ours and the game's own terrain model's of the same area when it is found)
            bool gf = false; uint32_t gm = 0; LightSetBaseFor(a, &gf, &gm);
            const uint32_t gvis = gf && AnimOkPtr(gm + 0x28) ? rd32(gm + 0x28) : 0, ovis = rd32(model + 0x28);
            auto bit = [](uint32_t v, unsigned node) { return AnimOkPtr(v + node / 8) ? (g_mem[v + node / 8] >> (node & 7)) & 1 : -1; };
            int diffs = 0, shown = 0;
            for (uint32_t m = 0; m < nmat && m < 512; m++) {
                const uint32_t mat = AnimOkPtr(rd32(model + 0x64) + m * 4) ? rd32(rd32(model + 0x64) + m * 4) : 0;
                if (!AnimOkPtr(mat + 0x90) || !AnimOkPtr(rd32(mat + 0x90), 6)) continue;
                const unsigned node = g_mem[rd32(mat + 0x90) + 4] | g_mem[rd32(mat + 0x90) + 5] << 8;
                const int o = bit(ovis, node), g = gvis ? bit(gvis, node) : -2;
                if (g != -2 && o != g) diffs++;
                const uint32_t nm = Call(at, kAnMatName, model, m);
                if (AnimOkPtr(nm, 8) && ((std::memcmp(g_mem + nm, "slit_", 5) == 0) || (g != -2 && o != g)) && shown++ < 12) std::fprintf(stderr, "albw: neighbours: anim slit material %u '%.8s' node %u: ours %d, the game's own model %d\n", m, g_mem + nm, node, o, g);
            }
            std::fprintf(stderr, "albw: neighbours: anim %s slot %d: game terrain model %08x (found %d): %d materials' visibility bits differ from ours\n", a.archive.c_str(), i, gm, gf ? 1 : 0, diffs);
        }
    }
    // as the constructor ends: each own animator advanced and applied once, each shared entry applied
    const uint8_t live = g_mem[model + 0x30];
    for (uint32_t k = 0; k < kAnimMax; k++) {
        if (AnimSlot(k) != static_cast<uint32_t>(i + 1)) continue;
        if (AnimType(k) == kAnimOwn) { Call(at, kAnAdvance, AnimPtr(k), 0, 0, 0); if (live) Call(at, kAnApply, AnimPtr(k), model, 0); }
        else if (live) Call(at, kAnShared, AnimPtr(k), model);
    }
    std::fprintf(stderr, "albw: neighbours: anim %s slot %d: %u own animators, %u shared entries bound, %u skipped, slit %s\n", a.archive.c_str(), i, made, sh, skipped, gate && slit_on + slit_off ? "hidden/shown (004D18B4)" : "untouched");
}
// every frame: what the game's per-frame method does for its own terrain model: own animators advanced and applied, shared entries applied (only while model+0x30 is set)
void AnimFrame(const CPU& at) {
    if (AnimMode() != 2 || !AnimCodeOk()) return;
    // PWR_ALBW_NEIGHBOUR_ANIM_EVERY=<n> (default 1: as the game): everything is applied every n-th frame only (the shared entries run on the game's global frame; each own animator is advanced n times at once, so
    // the speed stays); measured: the first two game calls of a frame cost ~5 ms together (cause not found), the rest ~5-8 us each, so the cost goes by the frames in which anything is applied
    static const unsigned every = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_ANIM_EVERY"); const unsigned v = e ? static_cast<unsigned>(std::max(1, std::atoi(e))) : 1u; if (v > 1) std::fprintf(stderr, "albw: neighbours: anim: the shared entries are applied every %u frames\n", v); return v; }();
    if (frame_no % every != 0) return;
    const bool shared_now = true;
    // PWR_ALBW_NEIGHBOUR_ANIM_RADIUS=<units> (default 0: every copy): only the copies whose square is within that many units of Link are animated (each own animator costs ~1 ms interpreted)
    static const float radius = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_ANIM_RADIUS"); const float v = e ? static_cast<float>(std::atof(e)) : 0.f; if (v > 0.f) std::fprintf(stderr, "albw: neighbours: anim: only the copies within %.0f units of Link are animated\n", v); return v; }();
    float lx = 0.f, lz = 0.f; bool have_link = false;
    if (radius > 0.f && areas_state.load() == 2) {
        const uint32_t pd = rd32(kPlayerData), ppos = pd >= 0x00100000u && k_region_state(pd) ? rd32(pd + 0x1C) : 0;
        if (ppos >= 0x00100000u && k_region_state(ppos + 8)) { std::memcpy(&lx, g_mem + ppos, 4); std::memcpy(&lz, g_mem + ppos + 8, 4); have_link = true; }
    }
    const double t0 = Ms();
    double t_own = 0;
    unsigned n_own = 0, n_sh = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) t_own = Ms() - t0;
        if (pass == 1 && !shared_now) break;
        for (uint32_t k = 0; k < kAnimMax; k++) {
            const uint32_t sl = AnimSlot(k);
            if (!sl || AnimType(k) != (pass == 0 ? kAnimOwn : kAnimShared)) continue;
            const SlotRec s = ReadSlot(static_cast<int>(sl) - 1);
            const uint32_t p = AnimPtr(k);
            if (s.area < 0 || !s.model || !AnimOkPtr(s.model + 0x30) || !AnimOkPtr(p)) continue;
            if (have_link && s.area < static_cast<int>(areas.size())) {   // (no areas_lock: the list stays as it is once read, as in SlotFree)
                const Area& ar = areas[s.area];
                const float dx = std::max(std::fabs(lx - ar.x) - ar.hx, 0.f), dz = std::max(std::fabs(lz - ar.z) - ar.hz, 0.f);
                if (dx * dx + dz * dz > radius * radius) continue;
            }
            const bool live = g_mem[s.model + 0x30] != 0;
            const double tc = Ms();
            if (pass == 0) { for (unsigned r = 0; r < every; r++) Call(at, kAnAdvance, p, 0, 0, 0); if (live) Call(at, kAnApply, p, s.model, 0); n_own++; }
            else if (live) { Call(at, kAnShared, p, s.model); n_sh++; }
            { const unsigned k_n = n_own + n_sh; const double dt = Ms() - tc; if (k_n == 1) anim_first_ms += dt; else if (k_n == 2) anim_second_ms += dt; else { anim_rest_ms += dt; anim_rest_n++; } }
        }
    }
    const double t1 = Ms() - t0;
    anim_frame_ms += t1; anim_own_ms += t_own;
    const unsigned c = ++anim_frame_calls;
    if (c % 600 == 0) { /* the last 600 frames; the sums are reset */ std::fprintf(stderr, "albw: neighbours: anim frame %u: %u own animators, %u shared entries applied this frame (every %u), %.3f ms a frame on average over the last %u frames, of it %.3f ms the own animators, %.3f ms the first call of a frame\n", frame_no, n_own, n_sh, every, anim_frame_ms / 600, 600u, anim_own_ms / 600, anim_first_ms / 600); std::fprintf(stderr, "albw: neighbours: anim calls: second call of a frame %.3f ms, the others %.4f ms each (%u)\n", anim_second_ms / 600, anim_rest_n ? anim_rest_ms / anim_rest_n : 0.0, anim_rest_n); anim_frame_ms = anim_own_ms = anim_first_ms = anim_second_ms = anim_rest_ms = 0; anim_rest_n = 0; }
}

bool SlotLoad(const CPU& at, int i, uint32_t base, uint32_t size, int ai, const Area& a, const Prepared& p) {
    if (p.bch.empty()) return false;
    const std::vector<uint8_t>& bch = p.bch;
    const uint32_t n = static_cast<uint32_t>(bch.size());
    const int dropped = p.dropped;
    const double t1 = Ms();
    if (n + 0x40000u > size) { std::fprintf(stderr, "albw: neighbours: %s's terrain (%u bytes) does not fit a slot\n", a.archive.c_str(), n); return false; }
    uint32_t scratch = kScratch;
    if (dbg > 0 || ObjOn()) std::memset(g_mem + base, 0, size);   // (so the heap's use can be measured below; OBJ2: and the objects' fit checked)
    ObjForget(i);   // (OBJ2: nothing of an earlier use of the slot's number stays in the table)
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
    uint32_t model = 0, mres_an = 0;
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
        mres_an = mres;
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
            if (model && LightSetOn()) {
                bool found = false; uint32_t gm = 0;
                int32_t gb = LightSetBaseFor(a, &found, &gm);   // (the one binding, shared with the objects below)
                if (const int32_t ab = AreaLightBase(at, a); ab >= 0) { gb = ab; found = true; }   // LIGHT3
                const int32_t before = static_cast<int32_t>(rd32(model + 0x15c));
                const std::string w0 = LsWords(model);
                LightSetBind(at, model, gb);
                std::fprintf(stderr, "albw: neighbours: lightset %s model %08x +0x15c %d -> %d (game terrain +0x15c %d%s)\n", a.archive.c_str(), model, before,
                             static_cast<int32_t>(rd32(model + 0x15c)), found ? gb : -1, found ? "" : ": game terrain not found yet, used 3");
                (void)gm;
                if (dbg > 0) std::fprintf(stderr, "albw: neighbours: lightset words of %08x: before%s, after%s\n", model, w0.c_str(), LsWords(model).c_str());
            }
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
        StoryApply(at, i, a, model);   // (OBJAB: rifts and before/after pieces; PWR_ALBW_NEIGHBOUR_STORY=0: nothing)
        if (a.wood < 0 && AnimMode()) AnimLoad(at, i, a, res, mres_an, model);   // (ANIM2: off unless PWR_ALBW_NEIGHBOUR_ANIM is set; the slot's heap is current)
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
    NnLoaded(i, a, p);
    return true;
}

void FreeAll(const CPU& at, const char* why) {
    NobjDrop(at, why);   // (OBJAB)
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
    if (it != prepared.end() && it->second.straight != StraightOn()) prepared.erase(it);   // STRAIGHT2: read before the switch
    else if (it != prepared.end() && it->second.in4 != (link_in_4 && ai < static_cast<int>(areas.size()) && AreaNumber(areas[ai]) == 3)) prepared.erase(it);   // EDGES1: read before Link crossed
    else if (it != prepared.end()) { out = std::move(it->second); prepared.erase(it); return true; }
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

// ---- the game's per-frame draw-item array (H56b/H56c) ----
// S = *0x70B960 (the render task). Its first draw array is a pointer array {count +0x1870, capacity +0x1874, data +0x1878} whose inline storage S+0x187C holds 512 item
// pointers (S's constructor 0x132A20 via 0x10B3EC). The add 0x12F880 does `if (count < capacity) data[count++] = item;` and drops the item silently when it is full;
// the frame's build 0x1312BC resets the count and adds every model's mesh element, then the walk 0x1309A4 -> 0x130160 sorts the array (0x48C428, in place) and draws
// each item (0x170558 per sub-mesh). Our neighbour copies filled the 512 (who-total 513 in 35 of 36 captured frames) and the game's own late items (the terrain's
// sub-meshes 10 and 11, actors) were dropped. PWR_ALBW_DRAW_CAP=<n> (default 2048 with VR neighbours on while VR stage 2/3 is active, else 0 = the game's 512; at most
// 2048): at each entry of 0x1312BC, when the array is still the inline one (capacity 0x200, data S+0x187C), its items are copied to kDrawArea and the data pointer is
// written FIRST, then the capacity (a walk never sees a capacity larger than the storage). Re-done after every new S (area change) and every state load (the array
// is the inline one again). Switch 0 with a raised array in a loaded state: put back inline. The counters (drops, items offered, layer 2, GX list sizes) run always.
// The area: the block's +0x7000..+0x9000 (8 KB = 2048 items). Block layout (all users in this file): +0..0x500 slot records, +0x800..0xC00 trees and ranges, +0x1000..
// ~0x1400 the strings of PutString (kScratch: "NeighbourTerrain", the model's name, the ModelCreateArg: < 300 bytes), +0x9000..0x10000 the registry (kRegArea), +0x10000.. heaps.
// The block is a region of the guest's memory (k_add_region), so a save state holds the buffer with the array that points into it.
constexpr uint32_t kDrawArea = kBlock + 0x7000u, kDrawAreaMax = 2048u;
static_assert(kDrawArea + kDrawAreaMax * 4u <= kBlock + 0x9000u, "the draw area ends where the registry's begins");
constexpr uint32_t kInlineCap = 0x200u;
// the entry words of the add (0x12F880) and of the build (0x1312BC): if they differ the cap is not raised (and no drop is counted)
constexpr uint32_t kAddWord0 = 0xE92D4070u, kAddWord1 = 0xE1A05000u;   // (push {r4-r6, lr}; mov r5, r0: read from the running game, H56c)
bool g_draw_hooks_ok = false;
std::atomic<uint64_t> g_draw_drops{0};
std::atomic<uint32_t> g_cmd_total{0}, g_cmd_peak_list{0};
uint32_t g_draw_last_offered = 0, g_draw_last_cap = 0;
int DrawWantEnv() { static const int v = [] { const char* e = std::getenv("PWR_ALBW_DRAW_CAP"); return e && *e ? std::atoi(e) : -1; }(); return v; }
uint32_t DrawWant() {
    static const bool vr_switch = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOURS_VR"); const char* f = std::getenv("PWR_ALBW_NEIGHBOURS"); return !(e && *e == '0') && !(f && *f == '0'); }();
    const int env = DrawWantEnv();
    if (env >= 0) return static_cast<uint32_t>(std::min<int>(env, static_cast<int>(kDrawAreaMax)));
    return vr_switch && albw_vr2_on() ? kDrawAreaMax : 0u;
}
// NATIVE2: the models whose items are kept out of the scene list (their land drawn by our renderer); set by NnFrame, empty with PWR_ALBW_NATIVE_NB unset
uint32_t nn_out[64]; int nn_nout; uint64_t nn_kept_out;
void DrawAddHook(CPU* c) {   // at each add 0x12F880 (r0 = S, r1 = the item): a refused one is counted
    if (nn_nout && c->r[1] >= 0x00100000u && k_region_state(c->r[1] + 0x8cu)) {   // (NATIVE2)
        const uint32_t model = rd32(c->r[1] + 0x8cu);
        for (int i = 0; i < nn_nout; i++) if (nn_out[i] == model) {   // the add returns at once, as it does when the array is full
            nn_kept_out++; c->thumb = c->r[14] & 1; c->r[15] = c->r[14] & ~1u; return; }
    }
    const uint32_t s = c->r[0];
    if (s < 0x00100000u || !k_region_state(s + 0x1878)) return;
    if (static_cast<int32_t>(rd32(s + 0x1870)) >= static_cast<int32_t>(rd32(s + 0x1874))) {
        const uint64_t n = g_draw_drops.fetch_add(1) + 1;
        if (n == 1) std::fprintf(stderr, "albw: draw list: FIRST DROP (frame %u): count %u of capacity %u, the item %08x is not drawn\n", frame_no, rd32(s + 0x1870), rd32(s + 0x1874), c->r[1]);
    }
}
void DrawBuildHook(CPU* c) {   // at each entry of 0x1312BC
    const uint32_t S = rd32(Rel(0x0070B960u));
    if (S < 0x00100000u || !k_region_state(S) || !k_region_state(S + 0x2090)) return;
    static unsigned calls, raises, told_s;
    static uint64_t drops_seen, drops_at_log;
    static uint32_t max_items, max_l2, l2_cap, frame_total_peak, list_peak, items_seen;
    const uint32_t arr = S + 0x1870u;
    const uint32_t num = rd32(arr), cap = rd32(arr + 4), data = rd32(arr + 8);
    if (c->r[0] != S && told_s++ < 3) std::fprintf(stderr, "albw: draw list: NOTE 0x1312BC's r0 %08x is not *0x70B960 %08x\n", c->r[0], S);
    // the previous frame's array: the count it ended with plus what was refused since the last entry
    const uint64_t dr = g_draw_drops.load();
    const uint32_t offered = num + static_cast<uint32_t>(dr - drops_seen);
    drops_seen = dr;
    g_draw_last_offered = offered; g_draw_last_cap = cap;
    if (offered > max_items) max_items = offered;
    if (offered > 0) items_seen++;
    { const uint32_t l2 = rd32(S + 0x207C), l2c = rd32(S + 0x2080); if (l2 <= 0x10000u && l2 > max_l2) max_l2 = l2; l2_cap = l2c; }
    { const uint32_t t = g_cmd_total.exchange(0); if (t > frame_total_peak) frame_total_peak = t; const uint32_t p = g_cmd_peak_list.load(); if (p > list_peak) list_peak = p; }
    if (++calls % 120 == 0) {
        std::fprintf(stderr, "albw: draw list: max items %u (cap %u), drops %llu (%llu in the last 120 frames), layer2 max %u/%u, cmd buffer peak %u bytes in one GX list, %u bytes of lists in a frame / size not found (frame %u)\n",
                     max_items, cap, static_cast<unsigned long long>(dr), static_cast<unsigned long long>(dr - drops_at_log), max_l2, l2_cap, list_peak, frame_total_peak, frame_no);
        drops_at_log = dr; max_items = 0; max_l2 = 0; frame_total_peak = 0; list_peak = 0; g_cmd_peak_list.store(0);
    }
    const uint32_t want = DrawWant();
    if (!g_draw_hooks_ok || num > cap || cap > 0x10000u) return;
    if (want <= kInlineCap) {
        // switch off with an array an earlier run left raised (a loaded state): back to the inline storage, the data pointer first, then the capacity
        if (DrawWantEnv() == 0 && cap > kInlineCap && data == kDrawArea && num <= kInlineCap) {
            std::memcpy(g_mem + S + 0x187Cu, g_mem + data, static_cast<size_t>(num) * 4);
            wr32(arr + 8, S + 0x187Cu); wr32(arr + 4, kInlineCap);
            std::fprintf(stderr, "albw: draw cap: %u -> 512 (PWR_ALBW_DRAW_CAP=0), moved %08x -> S+0x187C (%08x), %u in use (S %08x, frame %u)\n", cap, data, S + 0x187Cu, num, S, frame_no);
        }
        return;
    }
    if (cap != kInlineCap || data != S + 0x187Cu || !Ready()) return;
    static bool proved;
    if (!proved) {
        proved = true;
        bool zero = true;
        for (uint32_t i = 0; i < kDrawAreaMax * 4u; i += 4) zero = zero && rd32(kDrawArea + i) == 0;
        std::fprintf(stderr, "albw: draw cap: the buffer is the block's %08x..%08x (kBlock+0x7000, 8 KB: no other user of that range; registry at +0x9000, strings at +0x1000..); all zero before the first use: %s\n",
                     kDrawArea, kDrawArea + kDrawAreaMax * 4u, zero ? "yes" : "NO");
    }
    std::memcpy(g_mem + kDrawArea, g_mem + data, static_cast<size_t>(num) * 4);
    wr32(arr + 8, kDrawArea);
    wr32(arr + 4, want);
    raises++;
    std::fprintf(stderr, "albw: draw cap: 512 -> %u, moved S+0x187C (%08x) -> %08x, %u in use (S %08x, raise %u, frame %u)\n", want, data, kDrawArea, num, S, raises, frame_no);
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

// ---- OBJ2: the Mass objects of the neighbour copies (PWR_ALBW_NEIGHBOUR_OBJECTS=1, default off; PWR_ALBW_NEIGHBOUR_OBJECTS_KINDS, _RADIUS, PWR_ALBW_OBJ_SWAP_TEST) ----
// Look-only models made as the game makes its Mass units' (00237A7C:73-85 and its twins 00238858, 004D548C): ModelFactory::create with the 0014DF18 argument (+0x10 the model resource, +0x18 = 1,
// +0x38 = 1 (read off the code: strb #1, [sp,#0x38]; the OBJ1 note's 0 is not there), +0x39 = 0xC4, the heaps 0 = the current one, which is the slot's), then flags |= 0x40000000, the matrix from the
// stage's SRT, scale 1, 004CEAF0, and the model's virtual +0x10 (the layer byte +0x16a, bits 19.. of each sub-mesh's flags) = 0x24 (the terrain keeps the 0xC4 it was created with).
// No actor, collision, cutting or drops; the GrassHole animation is not bound. The models are in the slot's heap, in the slot's records (table above), and go with the slot.
// The lean (LEAN3): the profile's factor to model+0x134 (+0x138 = 1), 004CEAF0 called every frame for the leaning kinds; PWR_ALBW_NO_LEAN=1: no factor.
bool NoLean();
// the light-set base (+0x15c) the game's own Mass models carry: a scene model, not ours, flagged 0x4000000 (the 0023328C table: Mass models only), base 0..15; the last seen is kept (a copy far from
// Link has no Mass model of the game's near it)
int32_t GameMassBase(bool* found, uint32_t* game_model = nullptr) {
    static int32_t last = 0;
    bool f = false;
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene >= 0x00100000u && k_region_state(scene)) {
        const uint32_t head = scene + 0x50;
        uint32_t n = rd32(head + 4);
        for (int guard = 0; n && n != head && guard < 100000 && !f; guard++) {
            if (n < 0x00100000u || !k_region_state(n)) break;
            const uint32_t model = n - 0x10;
            n = rd32(n + 4);
            if (!k_region_state(model + 0x170) || !(rd32(model + MFlags) & 0x4000000u)) continue;
            const int32_t b = static_cast<int32_t>(rd32(model + 0x15c));
            if (b < 0 || b > 15) continue;
            bool ours = false;
            for (uint32_t k = 0; k < kObjMax && !ours; k++) ours = ObjSlot(k) && ObjPtr(k) == model;
            if (ours) continue;
            last = b; f = true;
            if (game_model) *game_model = model;
        }
    }
    if (found) *found = f;
    return last;
}
uint32_t SceneS() { const uint32_t S = rd32(Rel(0x0070B960u)); return S >= 0x00100000u && k_region_state(S) && k_region_state(S + 0x2090) ? S : 0; }
// room in the render task's model array (S+0x5C: count, S+0x60: capacity 512, S+0x64 data, S+0x68 the free node, 001300D4): 0 when full
uint32_t ModelRoom(uint32_t* count = nullptr, uint32_t* cap = nullptr) {
    const uint32_t S = SceneS();
    if (!S) return 0;
    const uint32_t c = rd32(S + 0x5C), m = rd32(S + 0x60), head = rd32(S + 0x68);
    if (count) *count = c;
    if (cap) *cap = m;
    // OBJAB: PWR_ALBW_OBJ_ROOM=1 (default): all of the raised array counts (the margin below is still kept for the game); 0: ours held to the game's 512 (OBJFIX)
    static const bool full = [] { const char* e = std::getenv("PWR_ALBW_OBJ_ROOM"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: model cap: PWR_ALBW_OBJ_ROOM=%d: our objects' room counted up to %s\n", on ? 1 : 0, on ? "the array's real size" : "512"); return on; }();
    const uint32_t ours_m = !full && !ModelCapExplicit() && m > 512u ? 512u : m;
    return !head || c >= ours_m ? 0u : ours_m - c;
}
unsigned ObjMargin() {   // (model-array entries left for the game; OBJFIX: 128 when the cap should be raised and cannot be: a crossing was 60 models short with 48)
    static const int env = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS_MARGIN"); return e ? std::max(0, std::atoi(e)) : -1; }();
    return env >= 0 ? static_cast<unsigned>(env) : g_model_cap_blocked ? 128u : 48u;
}
uint32_t HeapUsedBytes(uint32_t base, uint32_t size) {   // (the heap was zeroed at its load: up to the last byte written)
    uint32_t e = size & ~7u;
    while (e >= 8) { uint64_t w; std::memcpy(&w, g_mem + base + e - 8, 8); if (w) break; e -= 8; }
    return e;
}
std::atomic<unsigned> obj_lean_calls{0};
double obj_lean_ms = 0;
unsigned obj_told_models = 0;
uint32_t obj_tried[64];   // (the slot stamp an attach was tried at: not again until the slot is made again)

int ObjAttach(const CPU& at, int i, const Area& a) {
    const SlotRec s = ReadSlot(i);
    if (s.area < 0 || !s.heap || !s.size || a.wood >= 0 || a.mass.empty()) return -1;
    if (ObjCountOf(i, nullptr, 1) > 0) return 0;
    const std::shared_ptr<ObjData> d = ObjDataFor(a);
    if (!d || d->kind.empty()) { std::fprintf(stderr, "albw: neighbour objects: %s slot %d: no model BCHs for its %zu Mass units\n", a.archive.c_str(), i, a.mass.size()); return 0; }
    const double t0 = Ms();
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, s.heap);
    bool found = false; uint32_t gm = 0;
    const int32_t gb = LightSetOn() ? GameMassBase(&found, &gm) : 0;   // (the game's Mass models' base, not its terrain's: 0 in FieldLight27, the terrain 3/12/15)
    const bool lean_on = !NoLean();
    std::map<int, int> want, made;
    for (const MassInst& m : a.mass) if (d->kind.count(m.id)) want[m.id]++;
    int models = 0, res = 0, fails = 0, rotated = 0;
    const char* stop = nullptr;
    uint32_t used = HeapUsedBytes(s.base, s.size), data_first = 0;
    const unsigned margin = ObjMargin();
    for (const auto& [id, one] : d->kind) {
        if (stop) break;
        const ObjKind& kd = *KindOf(id);
        const uint32_t n = static_cast<uint32_t>(one.bch.size());
        if (used + n * 2 + 0x8000u > s.size) { stop = "slot heap full"; break; }
        const uint32_t data = Call(at, kNew, n, s.heap, 0x80);
        const uint32_t r = data ? Call(at, kNewBchResource, 0, s.heap, 4) : 0;
        if (!r) { fails++; stop = "no resource"; break; }
        if (!data_first) data_first = data;
        std::memcpy(g_mem + data, one.bch.data(), n);
        wr32(r + RData, data);
        wr32(r + RSize, n);
        wr32(r + RBufSize, n);
        wr32(r + RFlags, rd32(r + RFlags) & ~1u);   // (the heap owns the bytes)
        if (!ObjAdd(r, i, 0x8000u | static_cast<uint32_t>(id))) { VCall(at, r, 0x0C); stop = "objects' table full"; break; }
        VCall(at, r, 0x18, data, n, s.heap);        // doCreate_
        Call(at, kBchSetUp, r, s.heap);
        uint32_t scratch = kScratch;
        const uint32_t mres = Call(at, kModelResource, r, PutString(scratch, one.model));
        if (!mres) { std::fprintf(stderr, "albw: neighbour objects: %s slot %d: kind %d (%s): the model '%s' was not found in its BCH\n", a.archive.c_str(), i, id, kd.name, one.model.c_str()); fails++; continue; }
        res++;
        const uint32_t arg = (scratch + 15) & ~15u;
        uint32_t es = arg + 64;
        const uint32_t empty = PutString(es, "");
        for (const MassInst& m : a.mass) {
            if (m.id != id) continue;
            if ((made[id] & 7) == 0) { used = HeapUsedBytes(s.base, s.size); if (used + 0x14000u > s.size) { stop = "slot heap full"; break; } }
            if (ModelRoom() <= margin) { stop = "model array S+0x5C full (margin kept for the game)"; break; }
            std::memset(g_mem + arg, 0, 64);   // the argument 0014DF18 builds for a Mass unit
            wr32(arg + 0x00, rd32(empty)); wr32(arg + 0x04, rd32(empty + 4));
            wr32(arg + 0x08, rd32(empty)); wr32(arg + 0x0C, rd32(empty + 4));
            wr32(arg + 0x10, mres);
            wr32(arg + 0x18, kd.arg18);
            g_mem[arg + 0x38] = 1;
            g_mem[arg + 0x39] = 0xC4;
            const uint32_t model = Call(at, kModelCreate, arg);
            if (!model) { fails++; continue; }
            if (!ObjAdd(model, i, static_cast<uint32_t>(id))) { VCall(at, model, 0); stop = "objects' table full"; break; }
            wr32(model + MFlags, rd32(model + MFlags) | MFlagDirty);
            const float ax = m.rx * 0.01745329252f, ay = m.ry * 0.01745329252f, az = m.rz * 0.01745329252f;
            const float sa = std::sin(ax), ca = std::cos(ax), sb = std::sin(ay), cb = std::cos(ay), sc = std::sin(az), cc = std::cos(az);
            const float mat[12] = {cb * cc, sa * sb * cc - ca * sc, ca * sb * cc + sa * sc, a.px + m.x,
                                   cb * sc, sa * sb * sc + ca * cc, ca * sb * sc - sa * cc, a.py + m.y,
                                   -sb, sa * cb, ca * cb, a.pz + m.z};
            rotated += m.rx != 0.f || m.rz != 0.f;
            std::memcpy(g_mem + model + MLocal, mat, sizeof mat);
            wr32(model + MFlags, rd32(model + MFlags) | MFlagDirty);
            const float one_f = 1.f;
            std::memcpy(g_mem + model + 0x74, &one_f, 4); std::memcpy(g_mem + model + 0x78, &one_f, 4); std::memcpy(g_mem + model + 0x7C, &one_f, 4);
            if (lean_on && kd.lean > 0.f) std::memcpy(g_mem + model + 0x134, &kd.lean, 4);   // (+0x138 stays 0.5, as the game's models have it)
            if (LightSetOn()) LightSetBind(at, model, gb);
            Call(at, kWorldMatrix, model);
            if (kd.layer) VCall(at, model, 0x10, kd.layer);   // (the layer the game gives these models)
            made[id]++; models++;
            if (obj_told_models < 8) {
                obj_told_models++;
                const uint32_t fl = rd32(model + MFlags);
                std::fprintf(stderr, "albw: neighbour objects: model %08x kind %d (%s) at %.2f %.2f %.2f: model-array node (+0x4C) %08x, registry index (+0x13c) %d, flags %08x (list-drawn table 0x2000000: %s, table 0023328C 0x4000000: %s), layer byte %02x, light base (+0x15c) %d, lean +0x134 %.2f\n",
                             model, id, kd.name, mat[3], mat[7], mat[11], rd32(model + 0x4C), static_cast<int32_t>(rd32(model + 0x13c)), fl, fl & 0x2000000u ? "yes" : "no", fl & 0x4000000u ? "yes" : "no",
                             g_mem[model + 0x16a], static_cast<int32_t>(rd32(model + 0x15c)), *reinterpret_cast<const float*>(g_mem + model + 0x134));
            }
        }
    }
    Call(at, kSetCurrentHeap, mgr, prev);
    char kinds[256]; size_t kl = 0; kinds[0] = 0;
    for (const auto& [id, w] : want) kl += static_cast<size_t>(std::snprintf(kinds + kl, sizeof kinds - kl, " %d:%d/%d", id, made[id], w));
    uint32_t cnt = 0, cap = 0; ModelRoom(&cnt, &cap);
    std::fprintf(stderr, "albw: neighbour objects: %s slot %d: %d/%zu models (%s ), %d resources, heap used %u KB of %u KB (terrain+objects), %d failed, %d rotated about x/z, %.1f ms, model array S+0x5C %u of %u%s%s\n", a.archive.c_str(), i, models, a.mass.size(),
                 kinds + (kinds[0] == ' ' ? 1 : 0), res, (HeapUsedBytes(s.base, s.size) + 1023) >> 10, s.size >> 10, fails, rotated, Ms() - t0, cnt, cap, stop ? "; STOPPED: " : "", stop ? stop : "");
    if (data_first && LightSetOn()) std::fprintf(stderr, "albw: neighbour objects: slot %d light base %d (%s)\n", i, gb, found ? "the game's own Mass models'" : "no game Mass model seen yet: 0");
    return models;
}
// ---- OBJS2: the stage's TileTornados and Signboards (PWR_ALBW_NEIGHBOUR_OBJECTS_STATIC=1; default off) ----
// Their light-set base is not the Mass objects' (LightType 1 against 0): it is read off the game's own model of the same kind, found by its place (the game's model at the stage's x, z of a static of
// that kind), every 10 frames while the game has one. Until one is seen a copy's statics take the base of their slot's terrain model. The scan and the rebind are in LightSetRecheck.
struct StatCell { float x, z; int id; };
std::map<std::pair<int, int>, std::vector<StatCell>> stat_cells;
bool stat_cells_built = false;
std::map<int, int32_t> stat_base;   // kind id -> the base the game's own model of it carries (last seen)
unsigned StatReserve() { static const unsigned v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS_STATIC_RESERVE"); return e ? static_cast<unsigned>(std::max(0, std::atoi(e))) : 64u; }(); return v; }   // (model-array entries kept for the Mass objects)
void StatBuildCells() {
    if (stat_cells_built || areas_state.load() != 2) return;
    stat_cells_built = true;
    for (const Area& a : areas) for (const MassInst& m : a.stat) { const float x = a.px + m.x, z = a.pz + m.z; stat_cells[{static_cast<int>(std::floor(x / 2.f)), static_cast<int>(std::floor(z / 2.f))}].push_back({x, z, m.id}); }
}
int32_t StatBaseFor(int id, uint32_t terrain_model, bool* found) {
    const auto it = stat_base.find(id);
    if (found) *found = it != stat_base.end();
    if (it != stat_base.end()) return it->second;
    const int32_t t = terrain_model && k_region_state(terrain_model + 0x160) ? static_cast<int32_t>(rd32(terrain_model + 0x15c)) : 0;
    return t >= 0 && t <= 15 ? t : 0;
}
// the kind (stage ID) of the static the stage puts at x, z (0 when none)
int StatIdAt(float x, float z) {
    const int cx = static_cast<int>(std::floor(x / 2.f)), cz = static_cast<int>(std::floor(z / 2.f));
    for (int dx = -1; dx <= 1; dx++) for (int dz = -1; dz <= 1; dz++) {
        const auto it = stat_cells.find({cx + dx, cz + dz});
        if (it == stat_cells.end()) continue;
        for (const StatCell& c : it->second) if (std::fabs(c.x - x) < 0.05f && std::fabs(c.z - z) < 0.05f) return c.id;
    }
    return 0;
}
// the game's own models in the scene list that stand where one of our statics does: their kind and base
void StatBaseScan() {
    StatBuildCells();
    if (stat_cells.empty()) return;
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene < 0x00100000u || !k_region_state(scene)) return;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    std::map<int, std::map<int32_t, int>> seen;
    std::map<int, uint32_t> example;
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) break;
        const uint32_t model = n - 0x10;
        n = rd32(n + 4);
        if (!k_region_state(model + 0x170)) continue;
        float t[3];
        std::memcpy(&t[0], g_mem + model + MLocal + 12, 4); std::memcpy(&t[1], g_mem + model + MLocal + 28, 4); std::memcpy(&t[2], g_mem + model + MLocal + 44, 4);
        if (!(std::fabs(t[0]) < 1e5f) || !(std::fabs(t[2]) < 1e5f)) continue;
        const int hit = StatIdAt(t[0], t[2]);
        if (!hit) continue;
        bool ours = false;
        for (uint32_t k = 0; k < kObjMax && !ours; k++) ours = ObjSlot(k) && ObjPtr(k) == model;
        for (int i = 0; i < kSlots && !ours; i++) ours = ReadSlot(i).area >= 0 && ReadSlot(i).model == model;
        if (ours) continue;
        const int32_t b = static_cast<int32_t>(rd32(model + 0x15c));
        if (b < 0 || b > 15) continue;
        seen[hit][b]++;
        if (!example.count(hit)) example[hit] = model;
    }
    for (const auto& [id, hist] : seen) {
        int32_t best = hist.begin()->first;
        for (const auto& [b, c] : hist) if (c > hist.at(best)) best = b;
        const auto it = stat_base.find(id);
        if (it != stat_base.end() && it->second == best) continue;
        std::string h;
        for (const auto& [b, c] : hist) h += " base " + std::to_string(b) + ":" + std::to_string(c);
        const uint32_t m = example[id];
        std::fprintf(stderr, "albw: neighbour objects: static light base: the game's own %s models carry%s; used %d (was %d); example %08x layer %02x flags %08x frame %u\n", StatKindOf(id)->name, h.c_str(), best,
                     it != stat_base.end() ? it->second : -1, m, g_mem[m + 0x16a], rd32(m + MFlags), frame_no);
        stat_base[id] = best;
    }
}
unsigned stat_told_models = 0;
uint32_t stat_tried[64];   // (the slot stamp an attach was tried at)
// the static models of the slot's area: as ObjAttach (the same create argument, matrix, flags, lean), one or two models per place (the Signboard has an upper and a lower), +0x18 / layer per kind
int ObjAttachStatic(const CPU& at, int i, const Area& a) {
    const SlotRec s = ReadSlot(i);
    if (s.area < 0 || !s.heap || !s.size || a.wood >= 0 || a.stat.empty()) return -1;
    if (ObjCountOf(i, nullptr, 2) > 0) return 0;
    const std::shared_ptr<ObjData> d = ObjDataFor(a);
    if (!d || d->stat.empty()) { std::fprintf(stderr, "albw: neighbour objects: static %s slot %d: no model BCHs for its %zu TileTornado/Signboard places\n", a.archive.c_str(), i, a.stat.size()); return 0; }
    const double t0 = Ms();
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, s.heap);
    const bool lean_on = !NoLean();
    std::map<int, int> want, made;
    int models = 0, res = 0, fails = 0, wanted = 0;
    const char* stop = nullptr;
    uint32_t used = HeapUsedBytes(s.base, s.size);
    const unsigned margin = ObjMargin();
    for (const auto& [id, one] : d->stat) {
        if (stop) break;
        const ObjKind& kd = *StatKindOf(id);
        for (const MassInst& m : a.stat) if (m.id == id) want[id] += static_cast<int>(one.models.size());
        wanted += want[id];
        const uint32_t n = static_cast<uint32_t>(one.bch.size());
        if (used + n * 2 + 0x8000u > s.size) { stop = "slot heap full"; break; }
        const uint32_t data = Call(at, kNew, n, s.heap, 0x80);
        const uint32_t r = data ? Call(at, kNewBchResource, 0, s.heap, 4) : 0;
        if (!r) { fails++; stop = "no resource"; break; }
        std::memcpy(g_mem + data, one.bch.data(), n);
        wr32(r + RData, data);
        wr32(r + RSize, n);
        wr32(r + RBufSize, n);
        wr32(r + RFlags, rd32(r + RFlags) & ~1u);   // (the heap owns the bytes)
        if (!ObjAdd(r, i, 0x8000u | static_cast<uint32_t>(id))) { VCall(at, r, 0x0C); stop = "objects' table full"; break; }
        VCall(at, r, 0x18, data, n, s.heap);        // doCreate_
        Call(at, kBchSetUp, r, s.heap);
        uint32_t scratch = kScratch;
        std::vector<uint32_t> mres;
        for (const std::string& nm : one.models) mres.push_back(Call(at, kModelResource, r, PutString(scratch, nm)));
        bool all = true;
        for (uint32_t mr : mres) all = all && mr;
        if (!all) { std::fprintf(stderr, "albw: neighbour objects: static %s slot %d: kind %d (%s): a model was not found in its BCH\n", a.archive.c_str(), i, id, kd.name); fails++; continue; }
        res++;
        const uint32_t arg = (scratch + 15) & ~15u;
        uint32_t es = arg + 64;
        const uint32_t empty = PutString(es, "");
        bool found = false;
        const int32_t gb = LightSetOn() ? StatBaseFor(id, s.model, &found) : 0;
        for (const MassInst& m : a.stat) {
            if (m.id != id) continue;
            if (stop) break;
            for (size_t q = 0; q < mres.size(); q++) {
                if ((made[id] & 7) == 0) { used = HeapUsedBytes(s.base, s.size); if (used + 0x14000u > s.size) { stop = "slot heap full"; break; } }
                if (ModelRoom() <= margin) { stop = "model array S+0x5C full (margin kept for the game)"; break; }
                std::memset(g_mem + arg, 0, 64);
                wr32(arg + 0x00, rd32(empty)); wr32(arg + 0x04, rd32(empty + 4));
                wr32(arg + 0x08, rd32(empty)); wr32(arg + 0x0C, rd32(empty + 4));
                wr32(arg + 0x10, mres[q]);
                wr32(arg + 0x18, kd.arg18);
                g_mem[arg + 0x38] = 1;
                g_mem[arg + 0x39] = 0xC4;
                const uint32_t model = Call(at, kModelCreate, arg);
                if (!model) { fails++; continue; }
                if (!ObjAdd(model, i, static_cast<uint32_t>(id))) { VCall(at, model, 0); stop = "objects' table full"; break; }
                const float ax = m.rx * 0.01745329252f, ay = m.ry * 0.01745329252f, az = m.rz * 0.01745329252f;
                const float sa = std::sin(ax), ca = std::cos(ax), sb = std::sin(ay), cb = std::cos(ay), sc = std::sin(az), cc = std::cos(az);
                const float mat[12] = {cb * cc, sa * sb * cc - ca * sc, ca * sb * cc + sa * sc, a.px + m.x,
                                       cb * sc, sa * sb * sc + ca * cc, ca * sb * sc - sa * cc, a.py + m.y,
                                       -sb, sa * cb, ca * cb, a.pz + m.z};
                std::memcpy(g_mem + model + MLocal, mat, sizeof mat);
                wr32(model + MFlags, rd32(model + MFlags) | MFlagDirty);
                const float one_f = 1.f;
                std::memcpy(g_mem + model + 0x74, &one_f, 4); std::memcpy(g_mem + model + 0x78, &one_f, 4); std::memcpy(g_mem + model + 0x7C, &one_f, 4);
                if (lean_on && kd.lean > 0.f) std::memcpy(g_mem + model + 0x134, &kd.lean, 4);
                if (LightSetOn()) LightSetBind(at, model, gb);
                Call(at, kWorldMatrix, model);
                if (kd.layer) VCall(at, model, 0x10, kd.layer);
                made[id]++; models++;
                if (stat_told_models < 6) {
                    stat_told_models++;
                    const uint32_t fl = rd32(model + MFlags);
                    std::fprintf(stderr, "albw: neighbour objects: static model %08x kind %d (%s) part %zu at %.2f %.2f %.2f: model-array node (+0x4C) %08x, registry index (+0x13c) %d, flags %08x, layer byte %02x, light base (+0x15c) %d (%s), lean +0x134 %.2f\n",
                                 model, id, kd.name, q, mat[3], mat[7], mat[11], rd32(model + 0x4C), static_cast<int32_t>(rd32(model + 0x13c)), fl, g_mem[model + 0x16a], static_cast<int32_t>(rd32(model + 0x15c)),
                                 found ? "the game's own model's" : "no game model seen yet: the terrain's", *reinterpret_cast<const float*>(g_mem + model + 0x134));
                }
            }
        }
    }
    Call(at, kSetCurrentHeap, mgr, prev);
    char kinds[256]; size_t kl = 0; kinds[0] = 0;
    for (const auto& [id, w] : want) kl += static_cast<size_t>(std::snprintf(kinds + kl, sizeof kinds - kl, " %s:%d", StatKindOf(id)->name, made[id]));
    uint32_t cnt = 0, cap = 0; ModelRoom(&cnt, &cap);
    std::fprintf(stderr, "albw: neighbour objects: static %s slot %d: %d/%d models (%s ), %d resources, heap used %u KB of %u KB (terrain+objects), %d failed, %.1f ms, model array S+0x5C %u of %u%s%s\n", a.archive.c_str(), i, models, wanted,
                 kinds + (kinds[0] == ' ' ? 1 : 0), res, (HeapUsedBytes(s.base, s.size) + 1023) >> 10, s.size >> 10, fails, Ms() - t0, cnt, cap, stop ? "; STOPPED: " : "", stop ? stop : "");
    return models;
}
void ObjDetach(const CPU& at, int i, const char* why) {
    const SlotRec s = ReadSlot(i);
    if (s.area < 0 || !s.heap || ObjCountOf(i) == 0) return;
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, s.heap);
    int freed = 0;
    ObjFreeEntries(at, i, &freed);
    Call(at, kSetCurrentHeap, mgr, prev);
    std::fprintf(stderr, "albw: neighbour objects: slot %d: %d object models freed (%s), heap high-water %u KB\n", i, freed, why, (HeapUsedBytes(s.base, s.size) + 1023) >> 10);
}
// each frame: the leaning kinds' matrix redone with the current camera (the game calls 004CEAF0 every frame for its Mass models)
void ObjLeanFrame(const CPU& at) {
    if (!ObjOn() || NoLean()) return;
    // the lean depends on the manager's angle, axis and forward (S+0x2B80, +0x2B68, +0x2B74, as 0051E5F8/0051E8AC read them): redone only when they change (a call is ~100 us interpreted)
    const uint32_t S = SceneS();
    if (!S) return;
    static uint32_t last[7]; static bool have;
    uint32_t now[7] = {rd32(S + 0x2B80), rd32(S + 0x2B68), rd32(S + 0x2B6C), rd32(S + 0x2B70), rd32(S + 0x2B74), rd32(S + 0x2B78), rd32(S + 0x2B7C)};
    static uint32_t last_attach_objs;
    uint32_t nobj = 0;
    for (uint32_t k = 0; k < kObjMax; k++) nobj += ObjSlot(k) != 0;
    if (have && !std::memcmp(now, last, sizeof now) && nobj == last_attach_objs) return;
    std::memcpy(last, now, sizeof now); have = true; last_attach_objs = nobj;
    const double t0 = Ms();
    unsigned n = 0;
    for (uint32_t k = 0; k < kObjMax; k++) {
        if (!ObjSlot(k) || (ObjType(k) & 0x8000)) continue;
        const ObjKind* kd = AnyKindOf(static_cast<int>(ObjType(k)));
        if (!kd || kd->lean <= 0.f || !ObjPtr(k)) continue;
        Call(at, kWorldMatrix, ObjPtr(k));
        n++;
    }
    obj_lean_calls += n;
    obj_lean_ms += Ms() - t0;
}
// every 5 s: the game's own models in the scene list by layer byte (+0x16a) and light base (+0x15c): which base its Mass models (layer 0x24) bind, against our terrain's and objects'
void ObjGameLog() {
    if (!ObjOn() || frame_no % 300 != 0) return;
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene < 0x00100000u || !k_region_state(scene)) return;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    std::map<std::pair<int, int>, int> hist;
    std::map<std::pair<int, int>, uint32_t> first;
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) break;
        const uint32_t model = n - 0x10;
        n = rd32(n + 4);
        if (!k_region_state(model + 0x170)) continue;
        bool ours = false;
        for (uint32_t k = 0; k < kObjMax && !ours; k++) ours = ObjSlot(k) && ObjPtr(k) == model;
        for (int i = 0; i < kSlots && !ours; i++) ours = ReadSlot(i).area >= 0 && ReadSlot(i).model == model;
        if (ours) continue;
        const std::pair<int, int> key{g_mem[model + 0x16a], static_cast<int32_t>(rd32(model + 0x15c))};
        if (!hist[key]++) first[key] = model;
    }
    std::fprintf(stderr, "albw: neighbour objects: the game's own scene models by (layer byte, light base +0x15c) at frame %u:", frame_no);
    for (const auto& [key, c] : hist) std::fprintf(stderr, " (%02x,%d):%d", key.first, key.second, c);
    std::fprintf(stderr, "\n");
    static const unsigned gamelist_at = [] { const char* e = std::getenv("PWR_ALBW_OBJ_GAMELIST"); const int v = e ? std::atoi(e) : 0; return v > 1 ? static_cast<unsigned>(v) : 600u; }();   // (=1: frame 600; = a frame number: that one, a multiple of 300)
    if (std::getenv("PWR_ALBW_OBJ_GAMELIST") && frame_no == gamelist_at) {
        if (ObjStaticOn()) StatBuildCells();   // (a diagnostic: the game's layer 0x24 models by place, to tell which of our kinds each is)
        uint32_t q = rd32(head + 4);
        for (int guard = 0; q && q != head && guard < 100000; guard++) {
            const uint32_t model = q - 0x10;
            q = rd32(q + 4);
            if (!k_region_state(model + 0x170)) continue;
            float t[3], sc[3]; std::memcpy(&t[0], g_mem + model + MLocal + 12, 4); std::memcpy(&t[1], g_mem + model + MLocal + 28, 4); std::memcpy(&t[2], g_mem + model + MLocal + 44, 4);
            const int sid = ObjStaticOn() && std::fabs(t[0]) < 1e5f && std::fabs(t[2]) < 1e5f ? StatIdAt(t[0], t[2]) : 0;   // (OBJS2: a model where the stage puts a TileTornado/Signboard: listed whatever its layer)
            if (!sid && g_mem[model + 0x16a] != 0x24 && !(g_mem[model + 0x16a] == 0xC4 && rd32(model + 0x15c) == 0)) continue;
            std::memcpy(sc, g_mem + model + 0x74, 12);
            std::fprintf(stderr, "albw: neighbour objects: GAMELIST%s layer %02x %08x at %.2f %.2f %.2f scale %.2f lightbase %d flags %08x lean134 %.2f 138 %.2f words%s\n", sid == 303 ? " STATIC TileTornado" : sid == 120 ? " STATIC Signboard" : "", g_mem[model + 0x16a], model, t[0], t[1], t[2], sc[0], static_cast<int32_t>(rd32(model + 0x15c)), rd32(model + MFlags),
                         *reinterpret_cast<const float*>(g_mem + model + 0x134), *reinterpret_cast<const float*>(g_mem + model + 0x138), LsWords(model).c_str());
        }
    }
    for (const auto& [key, m] : first)
        if (key.first == 0x24 || key.first == 0xC4) std::fprintf(stderr, "albw: neighbour objects:   example (%02x,%d) model %08x flags %08x light words%s\n", key.first, key.second, m, rd32(m + MFlags), LsWords(m).c_str());
}
// once a second: totals, and where the models are registered (model array, layer 2, the 0023328C table, the draw array)
void ObjStatLog() {
    ObjGameLog();
    if (!ObjOn() || frame_no % 60 != 0) return;
    std::map<int, int> by_kind; std::set<uint32_t> slots; int res = 0;
    for (uint32_t k = 0; k < kObjMax; k++) { if (!ObjSlot(k)) continue; if (ObjType(k) & 0x8000) res++; else { by_kind[static_cast<int>(ObjType(k))]++; slots.insert(ObjSlot(k)); } }
    if (by_kind.empty() && frame_no % 600 != 0) return;
    char kinds[256]; size_t kl = 0; kinds[0] = 0; int total = 0;
    for (const auto& [id, c] : by_kind) { kl += static_cast<size_t>(std::snprintf(kinds + kl, sizeof kinds - kl, " %d:%d", id, c)); total += c; }
    uint32_t cnt = 0, cap = 0; ModelRoom(&cnt, &cap);
    const uint32_t S = SceneS();
    uint32_t G = 0; char t23[160] = "n/a";
    if (RegWorld(G)) {
        const uint32_t stride = rd32(Rel(0x0023336Cu));
        size_t o = 0; t23[0] = 0;
        for (int h = 0; h < 2; h++) {
            const uint32_t base = G + static_cast<uint32_t>(h) * stride * 4u;
            if (!k_region_state(base + 0x1624)) continue;
            const uint32_t n = rd32(base + 0x161c), room = rd32(base + 0x1620), arr = rd32(base + 0x1624);
            uint32_t used = 0;
            if (n <= 4096 && arr >= 0x00100000u && k_region_state(arr + n * 0x38u)) for (uint32_t q = 0; q < n; q++) used += g_mem[arr + q * 0x38u + 0x34] != 0;
            o += static_cast<size_t>(std::snprintf(t23 + o, sizeof t23 - o, "%shalf %d %u used of %u (count %u)", h ? "; " : "", h, used, room, n));
        }
    }
    std::fprintf(stderr, "albw: neighbour objects: 1 s (frame %u): %d models (%s ) in %zu slots, %d resources; lean calls %u (%.2f ms); model array S+0x5C %u of %u, layer 2 S+0x207C %u of %u, table 0023328C: %s; draw array %u of %u, drops so far %llu\n",
                 frame_no, total, kinds + (kinds[0] == ' ' ? 1 : 0), slots.size(), res, obj_lean_calls.exchange(0), obj_lean_ms, cnt, cap, S ? rd32(S + 0x207C) : 0u, S ? rd32(S + 0x2080) : 0u, t23,
                 S ? rd32(S + 0x1870) : 0u, S ? rd32(S + 0x1874) : 0u, static_cast<unsigned long long>(g_draw_drops.load()));
    obj_lean_ms = 0;
}
// ---- OBJRANK1: nearest area first (PWR_ALBW_NEIGHBOUR_OBJECTS_EVICT, default 1 with PWR_ALBW_NEIGHBOUR_OBJECTS=1; 0 = the earlier behaviour) ----
// 1. A waiting (nearer) area makes room by detaching the objects of the FARTHEST attached areas, each farther than it by more than kEvictGap units, never a nearer or equal one, never the
//    XOVER2 handover's area; only if the farther ones' models together make it fit; at most one such cycle per kEvictCool frames (no swapping back and forth).
// 2. Link's position is read from the player data (pd+0x1C) the moment the game's scene is the new area, but for some frames it is still the previous room's (run 33b: 0.1 3.7 on leaving the house, the
//    area being FieldLight11). It counts as known only when it lies within the game's current area's square (+ kKnownSlack); until then ObjManage returns before ranking.
bool ObjEvictOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OBJECTS_EVICT"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: neighbour objects: PWR_ALBW_NEIGHBOUR_OBJECTS_EVICT=%d (1: a nearer area waiting for room detaches farther areas' objects; Link's position must lie in the game's area before ranking)\n", on ? 1 : 0); return on; }(); return v; }
int HoAreaNow();   // (defined after XOVER2's state)
int g_game_area = -1;   // (the areas[] index of the game's own current area, set by the caller each frame; -1 unknown)
bool ObjLinkKnown(float lx, float lz) {
    constexpr float kKnownSlack = 4.f;
    static unsigned skipped; static bool told_skip;
    const bool ok = g_game_area < 0 || g_game_area >= static_cast<int>(areas.size()) ||
                    (std::fabs(lx - areas[g_game_area].x) <= areas[g_game_area].hx + kKnownSlack && std::fabs(lz - areas[g_game_area].z) <= areas[g_game_area].hz + kKnownSlack);
    if (!ok) { skipped++; if (!told_skip) { told_skip = true; std::fprintf(stderr, "albw: neighbour objects: Link position %.1f %.1f is not in the game's area %s yet (frame %u): not ranking or attaching\n", lx, lz, areas[g_game_area].archive.c_str(), frame_no); } }
    else if (told_skip) { told_skip = false; std::fprintf(stderr, "albw: neighbour objects: Link position %.1f %.1f is in the game's area now (frame %u, %u frames skipped): ranking from here\n", lx, lz, frame_no, skipped); skipped = 0; }
    return ok;
}
uint32_t wait_need[64], stat_wait[64];   // (models an area waits for room for; 0 = not waiting. The statics' likewise)
float g_link_x, g_link_z;
bool ObjEvictFor(const CPU& at, int w, const Area& wa, float wd, uint32_t need) {
    constexpr float kEvictGap = 8.f; constexpr unsigned kEvictCool = 30, kEvictWait = 60, kEvictSettle = 90;   // (a crossing makes room by itself within some frames: run e1 threw out 7 areas for 10 models that came back at once)
    static unsigned last_evict = 0, wait_since[64];
    if (!wait_need[w]) { wait_since[w] = frame_no; return false; }   // (first frame of waiting: the clock starts)
    if (frame_no - wait_since[w] < kEvictWait) return false;
    if (HoAreaNow() >= 0 || frame_no - area_change_frame < kEvictSettle) return false;   // (a crossing: the game's old area is still in the model array, room comes by itself)
    if (frame_no - last_evict < kEvictCool && last_evict) return false;
    // the attached areas farther than the waiting one by more than the gap, farthest first
    const float R = ObjRadius(); (void)R;
    std::vector<std::pair<float, int>> far_;
    int total_far = 0;
    for (int i = 0; i < kSlots; i++) {
        if (i == w) continue;
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || s.area >= static_cast<int>(areas.size()) || s.area == HoAreaNow()) continue;
        const int n = ObjCountOf(i, nullptr, 1) + ObjCountOf(i, nullptr, 2);
        if (n <= 0) continue;
        const Area& a = areas[s.area];
        const float ox = std::max(std::fabs(a.x - g_link_x) - a.hx, 0.f), oz = std::max(std::fabs(a.z - g_link_z) - a.hz, 0.f), d = std::hypot(ox, oz);
        if (d <= wd + kEvictGap) continue;
        far_.push_back({d, i}); total_far += n;
    }
    if (far_.empty()) return false;
    if (ModelRoom() + static_cast<uint32_t>(total_far) < need + ObjMargin()) return false;   // (even all of them would not make it fit: nothing is thrown away for nothing)
    std::sort(far_.begin(), far_.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    for (const auto& [d, i] : far_) {
        if (ModelRoom() >= need + ObjMargin()) break;
        const Area& fa = areas[ReadSlot(i).area];
        std::fprintf(stderr, "albw: neighbour objects: %s (%.1f units) detached to make room for %s (%.1f units)\n", fa.archive.c_str(), d, wa.archive.c_str(), wd);
        ObjDetach(at, i, "to make room for a nearer area");
        obj_tried[i] = 0; wait_need[i] = 0; stat_tried[i] = 0; stat_wait[i] = 0;
    }
    last_evict = frame_no ? frame_no : 1;
    return true;
}
// the neighbour copies near Link get their objects, those far lose them (areas_lock held, the areas list read). Nearest first, one slot a frame, all of an area or none:
// the model array (512, S+0x5C) is the limit, and half an area's grass is worse than none; an area that did not fit waits until there is room (a slot freed)
bool NobjMassOurs();   // (OBJMORE, objects_nb.inc: the Mass objects of every loaded area drawn by our renderer)
void ObjManage(const CPU& at, float lx, float lz) {
    if (!ObjMgrOn()) return;
    const bool mass_ours = NobjMassOurs();   // (OBJMORE: then none is attached as a model)
    g_link_x = lx; g_link_z = lz;
    if (ObjEvictOn() && !ObjLinkKnown(lx, lz)) return;   // (OBJRANK1: Link's position is not the new area's yet: nothing ranked or attached)
    static bool told;
    const float R = ObjRadius();
    if (!told) { told = true; std::fprintf(stderr, "albw: neighbour objects: radius %.1f units from Link (PWR_ALBW_NEIGHBOUR_OBJECTS_RADIUS), model-array margin %u\n", R, ObjMargin()); }
    static std::string told_set;
    std::string set;
    std::vector<std::pair<float, int>> want, wants;   // (wants: the slots whose statics are to come, OBJS2)
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || s.area >= static_cast<int>(areas.size())) { wait_need[i] = 0; stat_wait[i] = 0; continue; }
        const Area& a = areas[s.area];
        if (a.wood >= 0 || (a.mass.empty() && a.stat.empty())) continue;
        const float ox = std::max(std::fabs(a.x - lx) - a.hx, 0.f), oz = std::max(std::fabs(a.z - lz) - a.hz, 0.f), d = std::hypot(ox, oz);
        const bool has = ObjCountOf(i, nullptr, 1) > 0, has_stat = ObjCountOf(i, nullptr, 2) > 0;
        if (has || has_stat) set += a.archive + " ";
        if ((has || has_stat) && d > R * 1.25f + 8.f) { ObjDetach(at, i, "out of the radius"); obj_tried[i] = 0; wait_need[i] = 0; stat_tried[i] = 0; stat_wait[i] = 0; continue; }
        if (mass_ours && has) { ObjDetach(at, i, "OBJMORE: our renderer draws the Mass objects"); obj_tried[i] = 0; wait_need[i] = 0; stat_tried[i] = 0; stat_wait[i] = 0; continue; }   // (a state's, or the fallback's left over)
        if (d > R) continue;
        if (!mass_ours && !has && !a.mass.empty() && !(obj_tried[i] == slot_stamp[i].load() && !wait_need[i])) want.push_back({d, i});
        if (!has_stat && !a.stat.empty() && stat_tried[i] != slot_stamp[i].load()) wants.push_back({d, i});
    }
    std::sort(want.begin(), want.end());
    bool attached = false;
    for (const auto& [d, i] : want) {
        const SlotRec s = ReadSlot(i);
        const Area& a = areas[s.area];
        uint32_t need = 0;
        for (const MassInst& m : a.mass) need += KindWanted(m.id);
        if (ModelRoom() < need + ObjMargin() && ObjEvictOn() && ObjEvictFor(at, i, a, d, need)) {}   // (OBJRANK1: farther areas' objects went, room is there now)
        if (ModelRoom() < need + ObjMargin()) {
            if (wait_need[i] != need) { wait_need[i] = need; obj_tried[i] = slot_stamp[i].load(); std::fprintf(stderr, "albw: neighbour objects: %s slot %d (%.1f units from Link): its %u models do not fit the model array now (room %u, margin %u): it waits\n", a.archive.c_str(), i, d, need, ModelRoom(), ObjMargin()); }
            continue;   // (a farther one with fewer models may still fit)
        }
        wait_need[i] = 0;
        obj_tried[i] = slot_stamp[i].load();
        ObjAttach(at, i, a);
        if (set.find(a.archive + " ") == std::string::npos) set += a.archive + " ";
        attached = true;
        break;
    }
    // OBJS2: the statics come in a frame without a Mass attach, and only with the Mass objects' reserve left over
    if (!attached && !wants.empty() && ObjStaticOn()) {
        std::sort(wants.begin(), wants.end());
        for (const auto& [d, i] : wants) {
            const SlotRec s = ReadSlot(i);
            const Area& a = areas[s.area];
            uint32_t need = 0;
            for (const MassInst& m : a.stat) need += m.id == 120 ? 2u : 1u;
            if (ModelRoom() < need + ObjMargin() + StatReserve()) {
                if (stat_wait[i] != need) { stat_wait[i] = need; std::fprintf(stderr, "albw: neighbour objects: static %s slot %d (%.1f units from Link): its %u models do not fit the model array now (room %u, margin %u + reserve %u): it waits\n", a.archive.c_str(), i, d, need, ModelRoom(), ObjMargin(), StatReserve()); }
                continue;
            }
            stat_wait[i] = 0;
            stat_tried[i] = slot_stamp[i].load();
            ObjAttachStatic(at, i, a);
            if (set.find(a.archive + " ") == std::string::npos) set += a.archive + " ";
            break;
        }
    }
    if (set != told_set) { told_set = set; std::fprintf(stderr, "albw: neighbour objects: areas with objects now (frame %u, Link %.1f %.1f): %s\n", frame_no, lx, lz, set.c_str()); }
}

// ---- PWR_ALBW_SWAP_TEST (SK-NB, 2026-12-22; a test, all off unless set) ----
// Does our copy of an area's terrain look different from the game's own because of light 0's direction, or for another reason? With
// PWR_ALBW_SWAP_TEST=1 and PWR_ALBW_SWAP_MODE=copy|copylight (game = no swap, the game's own terrain), a fresh copy of the CURRENT area's terrain is loaded at its own
// place (SlotLoad, as a neighbour's, but uncut) once the area has been in play 90 frames; 45 frames later (the copy is then pushed behind the game's own, whose draws
// pica.c noted: their light 0 direction regs 0x144/0x145 per mesh) the game's own terrain model of the area (list-drawn, flag 0x2000000, local translation = the area's
// centre) gets +0x164 bit 0x1000, which the game's own draw-list build (0x1312BC) skips. PWR_ALBW_SWAP_LIGHT=1 (or mode copylight): pica.c writes the game's
// 0x144/0x145 of the same mesh (same index count and first texture) into the copy's draws. Needs no PWR_ALBW_NEIGHBOURS. Use PWR_ALBW_NEIGHBOUR_PUSH=0 so the copy is not pushed back.
struct SwapCfg { bool on = false, light = false; int mode = 0; };
const SwapCfg& Swap() {
    static const SwapCfg c = [] {
        SwapCfg s;
        const char* t = std::getenv("PWR_ALBW_SWAP_TEST"); const char* m = std::getenv("PWR_ALBW_SWAP_MODE"); const char* l = std::getenv("PWR_ALBW_SWAP_LIGHT");
        if (t && *t == '1') {
            s.mode = m && !std::strcmp(m, "game") ? 0 : m && !std::strcmp(m, "copylight") ? 2 : 1;
            s.on = s.mode != 0;
            s.light = s.on && (s.mode == 2 || (l && *l == '1'));
            std::fprintf(stderr, "albw: swap test: PWR_ALBW_SWAP_TEST=1 mode %s: %s, light %s (PWR_ALBW_SWAP_MODE=game|copy|copylight, PWR_ALBW_SWAP_LIGHT=1)\n",
                         s.mode == 0 ? "game" : s.mode == 2 ? "copylight" : "copy", s.on ? "our copy of the current area is made and the game's own terrain hidden" : "nothing changed", s.light ? "overridden by the game's" : "our copy's own");
        }
        return s;
    }();
    return c;
}
int swap_slot = -1, swap_ai = -1, swap_course = -9, swap_scene = -9;
unsigned swap_loaded = 0, swap_retry = 0;
std::set<uint32_t> swap_hidden_seen;
unsigned SwapDelay() { static const unsigned v = [] { const char* e = std::getenv("PWR_ALBW_SWAP_DELAY"); return e ? static_cast<unsigned>(std::max(0, std::atoi(e))) : 45u; }(); return v; }   // (frames the game's own terrain stays after the copy is made; a test: both in one frame's lists)
// the game's terrain model(s) of the area out of the draws: returns how many were hidden now (or already)
int SwapHide(const Area& a, unsigned frame_log) {
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene < 0x00100000u || !k_region_state(scene)) return -1;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    int hidden = 0, listed = 0, cand = 0;
    char note[512] = ""; size_t nl = 0;
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) break;
        const uint32_t model = n - 0x10;
        n = rd32(n + 4);
        listed++;
        bool ours = false;
        for (int i = 0; i < kSlots; i++) ours |= ReadSlot(i).model == model && ReadSlot(i).area >= 0;
        if (ours || !k_region_state(model + MFlags)) continue;
        const uint32_t fl = rd32(model + MFlags);
        if (!(fl & 0x2000000u)) continue;
        float t[3];
        std::memcpy(&t[0], g_mem + model + MLocal + 12, 4); std::memcpy(&t[1], g_mem + model + MLocal + 28, 4); std::memcpy(&t[2], g_mem + model + MLocal + 44, 4);
        cand++;
        if (nl < sizeof note - 80) nl += static_cast<size_t>(std::snprintf(note + nl, sizeof note - nl, " [%08x fl %08x t %.1f %.1f %.1f]", model, fl, t[0], t[1], t[2]));
        if (std::fabs(t[0] - a.x) > 2.f || std::fabs(t[2] - a.z) > 2.f) continue;
        if (!(fl & 0x1000u)) wr32(model + MFlags, fl | 0x1000u);
        hidden++;
        { static unsigned toldw; if (toldw++ % 200 == 0) std::fprintf(stderr, "albw: swap test: game terrain %08x +0x15c %d +0x160 %08x light words%s (frame %u)\n", model, static_cast<int32_t>(rd32(model + 0x15c)), rd32(model + 0x160), LsWords(model).c_str(), frame_no); }
        if (swap_hidden_seen.insert(model).second)
            std::fprintf(stderr, "albw: swap test: HID the game's list-drawn model %08x of %s (flags %08x -> %08x, translation %.1f %.1f %.1f; the area's centre %.1f %.1f), frame %u\n", model, a.archive.c_str(), fl, rd32(model + MFlags), t[0], t[1], t[2], a.x, a.z, frame_no);
    }
    if (frame_log % 120 == 0) std::fprintf(stderr, "albw: swap test: frame %u: %d models in the scene list, %d list-drawn, %d of them hidden (bit 0x1000 set, skipped by 0x1312BC)%s%s\n", frame_no, listed, cand, hidden, hidden ? "" : "; candidates:", hidden ? "" : note);
    return hidden;
}
void SwapFrame(const CPU& at) {
    const SwapCfg& cfg = Swap();
    if (!cfg.on || !Ready()) return;
    const uint32_t sm = rd32(kSceneMgr);
    const bool have = sm >= 0x00100000u && k_region_state(sm);
    const int course = have ? static_cast<int8_t>(g_mem[sm + SmCourse]) : -1, scene = have ? static_cast<int32_t>(rd32(sm + SmScene)) : -1, pending = have ? static_cast<int8_t>(g_mem[sm + SmPending]) : 0;
    static int last_c = -9, last_s = -9;
    static unsigned stable_from = 0;
    if (course != last_c || scene != last_s) { last_c = course; last_s = scene; stable_from = frame_no; }
    const bool play = have && (course == 0 || course == 1) && pending == -1;
    if (swap_slot >= 0 && ReadSlot(swap_slot).area != swap_ai) swap_slot = -1;   // (forgotten: a state loaded)
    if (swap_slot >= 0 && (!play || course != swap_course || scene != swap_scene)) {
        std::lock_guard<std::mutex> g(areas_lock);
        std::fprintf(stderr, "albw: swap test: leaving %s%d: our copy freed (frame %u)\n", swap_course ? "FieldDark" : "FieldLight", swap_scene + 1, frame_no);
        SlotFree(at, swap_slot, "swap test: the area changed");
        swap_slot = -1; swap_hidden_seen.clear();
    }
    if (!play) return;
    if (swap_slot < 0) {
        if (frame_no - stable_from < 90 || frame_no < swap_retry) return;
        if (areas_state.load() == 0 && !areas_state.exchange(1)) std::thread(ReadAreas).detach();
        if (areas_state.load() != 2) return;
        std::lock_guard<std::mutex> g(areas_lock);
        int ai = -1;
        for (int i = 0; i < static_cast<int>(areas.size()); i++) if (areas[i].course == course && areas[i].scene == scene && areas[i].wood < 0) ai = i;
        if (ai < 0) { std::fprintf(stderr, "albw: swap test: %s%d is not in the area table: no copy\n", course ? "FieldDark" : "FieldLight", scene + 1); swap_retry = frame_no + 100000; return; }
        uint32_t av, rc, rr;
        if (RegAvail(av, rc, rr) && av < 4) { std::fprintf(stderr, "albw: swap test: model registry full (%u of %u): no copy\n", rc, rr); swap_retry = frame_no + 600; return; }
        const Area& a = areas[ai];
        Prepared p = ReadTerrain(a, true);
        if (p.bch.empty()) { std::fprintf(stderr, "albw: swap test: %s: no terrain bytes\n", a.archive.c_str()); swap_retry = frame_no + 600; return; }
        const uint32_t size = HeapSizeFor(static_cast<uint32_t>(p.bch.size()), a.objheap), base = AllocRange(size);
        int free_i = -1;
        for (int i = 0; i < kSlots && free_i < 0; i++) { const SlotRec s = ReadSlot(i); if (s.area < 0 && frame_no - s.freed_frame > 3 && !s.size) free_i = i; }
        for (int i = 0; i < kSlots && free_i < 0 && std::getenv("PWR_ALBW_SWAP_REUSE"); i++) { const SlotRec s = ReadSlot(i); if (s.area < 0 && frame_no - s.freed_frame > 3) free_i = i; }   // (OBJS2, PWR_ALBW_SWAP_REUSE=1: a slot freed earlier by this test is used again, for the third copy of a run)
        if (!base || free_i < 0) { std::fprintf(stderr, "albw: swap test: no range or slot for %s (heap wanted %u KB, range %08x, free slot %d, frame %u)\n", a.archive.c_str(), size >> 10, base, free_i, frame_no); swap_retry = frame_no + 600; return; }
        if (!SlotLoad(at, free_i, base, size, ai, a, p)) { std::fprintf(stderr, "albw: swap test: %s did not load\n", a.archive.c_str()); swap_retry = frame_no + 600; return; }
        swap_slot = free_i; swap_ai = ai; swap_course = course; swap_scene = scene; swap_loaded = frame_no; swap_hidden_seen.clear();
        if (ObjSwapOn()) { ObjAttach(at, free_i, a); if (ObjStaticOn()) ObjAttachStatic(at, free_i, a); }   // (OBJ2: the copy's objects at their own places; pica.c skips the game's draws of the same meshes with the terrain's)
        std::fprintf(stderr, "albw: swap test: LOADED a fresh uncut copy of %s (%s, %zu bytes) in slot %d at %.1f %.1f, frame %u; the game's own terrain is hidden 45 frames later\n", a.archive.c_str(), a.model.c_str(), p.bch.size(), free_i, a.x, a.z, frame_no);
        return;
    }
    if (frame_no - swap_loaded >= SwapDelay()) {
        std::lock_guard<std::mutex> g(areas_lock);
        SwapHide(areas[swap_ai], frame_no - swap_loaded);
    }
}

// ---- PWR_ALBW_NO_LEAN=1 (default off): the objects' and characters' backward lean at its source (LEAN3) ----
// The game leans every model back by one global lean object, set each frame at 0x12FDD0 (r0 = the object, r1 = the camera's pitch): lean = maxLean * (pitch - lo) / (hi - lo)
// with maxLean = the float at 0x70B970 (30 degrees as a binary angle, 0x4DAAAAAB; set by the static initialiser 0x5A5A6C), lo = 0x70B974, hi = 0x70B978; the angle goes to
// object+0x2B80, its matrix to +0x2B84, the on flag is +0x2C18. With the switch on, the hook at the entry of 0x12FDD0 writes 0.0f over maxLean before every call (so a state that
// brings 30 back is corrected at once), and logs the object's +0x2B80 / +0x2C18 once a second. Off: no hook, nothing written.
bool NoLean() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NO_LEAN"); return e && *e == '1'; }(); return v; }
uint32_t lean_mgr = 0;
void LeanHook(CPU* c) {
    const uint32_t a = Rel(0x0070B970u);
    static unsigned told;
    const uint32_t before = rd32(a);
    if (before != 0) {
        wr32(a, 0);
        if (told++ < 4) std::fprintf(stderr, "albw: no lean: maxLean word at %08x was %08x (%.1f as a float), now %08x (frame %u, lo %08x hi %08x, mgr %08x)\n", a, before, *reinterpret_cast<const float*>(&before), rd32(a), frame_no, rd32(a + 4), rd32(a + 8), c->r[0]);
    }
    lean_mgr = c->r[0];
}
void LeanLog() {
    if (!NoLean() || frame_no % 60 != 0) return;
    const uint32_t m = lean_mgr;
    if (m < 0x00100000u || !k_region_state(m + 0x2C18)) { std::fprintf(stderr, "albw: no lean: frame %u: the lean object not seen yet (0x12FDD0 not called)\n", frame_no); return; }
    std::fprintf(stderr, "albw: no lean: frame %u: lean object %08x +0x2B80 angle %08x, +0x2C18 flag %02x, maxLean word %08x (PWR_ALBW_NO_LEAN=1)\n", frame_no, m, rd32(m + 0x2B80), g_mem[m + 0x2C18], rd32(Rel(0x0070B970u)));
}

// The game gives its terrain its base some frames after the model is made (-1 at first, later 3, in one run 15), so the copies' base is re-checked every 10 frames:
// a copy whose +0x15c differs from the game terrain's (when that is known) gets 004CE804 again. Logged at each change.
void LightSetRecheck(const CPU& at) {
    if (!LightSetOn() || frame_no % 10 != 0) return;
    if (ObjStaticOn()) StatBaseScan();   // (OBJS2: the base of the game's own TileTornados and Signboards)
    int32_t gb = 3; uint32_t gm = 0;
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || !s.model || !k_region_state(s.model + 0x160) || areas_state.load() != 2 || s.area >= static_cast<int>(areas.size())) continue;
        if (!GameTerrainBase(&gb, &gm, areas[s.area].x, areas[s.area].z)) continue;
        const int32_t cur = static_cast<int32_t>(rd32(s.model + 0x15c));
        if (cur != gb && AreaLightBase(at, areas[s.area]) < 0) {   // (LIGHT3: else AreaLightFrame's)
            LightSetBind(at, s.model, gb);
            std::fprintf(stderr, "albw: neighbours: lightset recheck slot %d model %08x +0x15c %d -> %d (game terrain %08x +0x15c %d, frame %u)\n", i, s.model, cur, static_cast<int32_t>(rd32(s.model + 0x15c)), gm, gb, frame_no);
        }
        int rebound = 0, rebound_stat = 0;   // (OBJ2: the slot's objects take the base of the game's own Mass models)
        const int32_t mb = GameMassBase(nullptr);
        for (uint32_t k = 0; k < kObjMax; k++) {
            if (ObjSlot(k) != static_cast<uint32_t>(i + 1) || (ObjType(k) & 0x8000) || !ObjPtr(k)) continue;
            const int tid = static_cast<int>(ObjType(k));
            if (IsStatId(tid)) {   // (OBJS2: the statics take the base of the game's own model of their kind, once one has been seen)
                const auto sb = stat_base.find(tid);
                if (sb == stat_base.end() || static_cast<int32_t>(rd32(ObjPtr(k) + 0x15c)) == sb->second) continue;
                LightSetBind(at, ObjPtr(k), sb->second);
                rebound_stat++;
                continue;
            }
            if (static_cast<int32_t>(rd32(ObjPtr(k) + 0x15c)) == mb) continue;
            LightSetBind(at, ObjPtr(k), mb);
            rebound++;
        }
        if (rebound) std::fprintf(stderr, "albw: neighbour objects: lightset recheck slot %d: %d object models -> base %d (frame %u)\n", i, rebound, mb, frame_no);
        if (rebound_stat) std::fprintf(stderr, "albw: neighbour objects: lightset recheck slot %d: %d static models -> the game's own bases (frame %u)\n", i, rebound_stat, frame_no);
    }
}

// the add 0x1300D4 (r0 = S, r1 = the model): on the first add of an S whose array is still the inline one (cap 512, data S+0x1070) the array is raised. Order (CAP2): the extra nodes linked onto the
// free list head S+0x68 first, then the pointer array copied and S+0x64 written, the capacity S+0x60 LAST (an empty free list with count < cap makes the game store NULL and the sweep write address 0).
constexpr uint32_t kModelAddWord0 = 0xE1A02000u, kModelAddWord1 = 0xE280005Cu;
bool g_model_hook_ok = false;
void ModelCapRaise(CPU* c) {
    const uint32_t want = ModelCapWant();
    if (!want || !g_model_hook_ok) return;
    const uint32_t S = c->r[0];
    if (S < 0x00100000u || !k_region_state(S + 0x70) || S != rd32(Rel(0x0070B960u)) || !k_region_state(S + 0x1070)) return;
    const uint32_t count = rd32(S + 0x5C), cap = rd32(S + 0x60), data = rd32(S + 0x64);
    if (cap != 512u || data != S + 0x1070u || count > 512u) return;
    static uint32_t told_slot_frame = ~0u;
    for (int i = 0; i < kSlots; i++) {   // a loaded state with a slot in the reserved range: not raised
        const SlotRec s = ReadSlot(i);
        if (s.size && s.base + s.size > kModelTail) {
            g_model_cap_blocked = true;
            if (told_slot_frame != frame_no / 600) { told_slot_frame = frame_no / 600; std::fprintf(stderr, "albw: model cap: NOT RAISED: slot %d (%08x+%x) of the loaded state reaches into the reserved last 16 KB %08x; instead %u entries are kept for the game (frame %u)\n", i, s.base, s.size, kModelTail, ObjMargin(), frame_no); }
            return;
        }
    }
    g_model_cap_blocked = false;
    const uint32_t extra = want - 512u;
    uint32_t head = rd32(S + 0x68);
    for (uint32_t k = extra; k-- > 0; ) {   // node k -> node k+1 ... -> the old head
        const uint32_t n = kModelNodes + k * 8u;
        wr32(n, head); wr32(n + 4, 0);
        head = n;
    }
    wr32(S + 0x68, head);
    std::memcpy(g_mem + kModelPtrs, g_mem + data, static_cast<size_t>(count) * 4);
    wr32(S + 0x64, kModelPtrs);
    wr32(S + 0x60, want);
    static unsigned raises;
    std::fprintf(stderr, "albw: model cap: 512 -> %u, pointer array S+0x1070 (%08x) -> %08x, %u in use, %u extra nodes linked at %08x..%08x onto the free list (S %08x, raise %u, frame %u)\n", want, data, kModelPtrs, count, extra,
                 kModelNodes, kModelNodes + extra * 8u, S, ++raises, frame_no);
}
// the add 0x1300D4 (r0 = S, r1 = the model): the raise first, then a refused add is said (OBJFIX: always, at most one line a second each for ours and the game's)
void ModelAddHook(CPU* c) {
    ModelCapRaise(c);
    const uint32_t S = c->r[0];
    if (S < 0x00100000u || !k_region_state(S + 0x70) || S != rd32(Rel(0x0070B960u))) return;
    if (static_cast<int32_t>(rd32(S + 0x5C)) < static_cast<int32_t>(rd32(S + 0x60))) return;
    const uint32_t model = c->r[1];
    const int ours = g_in_ours_call > 0 || (model >= kBlock && model < kBlock + kBlockSize) ? 1 : 0;
    static unsigned long long total[2]; static unsigned told[2]; static bool any[2];
    total[ours]++;
    if (any[ours] && frame_no - told[ours] < 60) return;
    any[ours] = true; told[ours] = frame_no;
    std::fprintf(stderr, "albw: model array: REFUSED add, %s model %08x: %u of %u in use (frame %u; %llu of this kind refused since the start)\n", ours ? "OUR" : "the game's", model, rd32(S + 0x5C), rd32(S + 0x60), frame_no, total[ours]);
}
void ModelCapLog() {   // once a second: the count against the cap
    if (!ModelCapWant() || frame_no % 60 != 0) return;
    uint32_t cnt = 0, cap = 0;
    ModelRoom(&cnt, &cap);
    std::fprintf(stderr, "albw: model cap: frame %u: %u models of cap %u (data %08x)\n", frame_no, cnt, cap, SceneS() ? rd32(SceneS() + 0x64) : 0u);
}

// ---- XOVER2: PWR_ALBW_NEIGHBOUR_HANDOVER=1 (default off) ----
// When Link crosses into another area, our copy of the area just left is built at once (no LEFT_DELAY wait) but kept NOT DRAWN (model flag 0x1000 on its terrain and objects,
// the bit the game's draw-list build 0x1312BC skips) until the game stops drawing that area: the end of its transition, 004EF004 (-> 004C4FF8 -> 004ECDE8 deleting the old
// tag's actors, MapField included; USA addresses, donor albw-native decomp/ghidra_fallback + albw-decomp-ai, game facts). The hook on 004EF004 shows the copy at its entry (the deletion
// is within that call, before the frame's draw); a copy not shown 120 frames after the crossing is shown anyway.
bool HandoverOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_HANDOVER"); const bool on = e && *e && *e != '0';
        if (on) std::fprintf(stderr, "albw: neighbours: PWR_ALBW_NEIGHBOUR_HANDOVER=1: the copy of the area just left is built at once and shown when the game's own old area is taken down (004EF004), LEFT_DELAY not used\n"); return on; }();
    return v;
}
void NobjLeft();   // H80 (objects_nb.inc)
struct Handover { int area = -1; unsigned start = 0, built_at = 0; bool built = false; } ho;
std::atomic<unsigned> ho_trigger_frame{0};
int HoAreaNow() { return ho.area >= 0 ? ho.area : -1; }   // (OBJRANK1) the area of the handover being built or hidden
unsigned ho_hidden_n = 0, ho_hidden_stat = 0;   // (OBJS2: what the last HoSetHidden touched: the models, and the statics among them)
void HoSetHidden(int i, bool hide) {
    const SlotRec s = ReadSlot(i);
    ho_hidden_n = ho_hidden_stat = 0;
    auto f = [&](uint32_t m) {
        if (m < 0x00100000u || !k_region_state(m + MFlags)) return;
        const uint32_t fl = rd32(m + MFlags);
        wr32(m + MFlags, hide ? (fl | 0x1000u) : (fl & ~0x1000u));
        ho_hidden_n++;
    };
    f(s.model);
    for (uint32_t k = 0; k < kObjMax; k++) if (ObjSlot(k) == static_cast<uint32_t>(i + 1) && !(ObjType(k) & 0x8000) && ObjPtr(k)) { f(ObjPtr(k)); ho_hidden_stat += IsStatId(static_cast<int>(ObjType(k))); }
}
int HoSlot() { for (int i = 0; i < kSlots; i++) if (ho.area >= 0 && ReadSlot(i).area == ho.area) return i; return -1; }
void HoShow(const char* trigger) {
    const int slot = HoSlot();
    if (slot >= 0) HoSetHidden(slot, false);
    NobjLeft();   // H80: and its still objects, within this frame
    if (areas_state.load() == 2 && ho.area < static_cast<int>(areas.size()))
        std::fprintf(stderr, "albw: neighbours: handover %s copy %s, shown frame %u (trigger %s; crossing frame %u)\n", areas[ho.area].archive.c_str(),
                     ho.built ? ("built frame " + std::to_string(ho.built_at)).c_str() : "not built", frame_no, trigger, ho.start);
    ho.area = -1; ho.built = false;
}
void OldAreaDeleteHook(CPU*) {   // 004EF004 entered: the end of the area transition
    ho_trigger_frame = frame_no;
    if (dbg > 0) std::fprintf(stderr, "albw: neighbours: handover: 004EF004 entered at frame %u (the game's area change was at frame %u, pending handover %s)\n", frame_no, area_change_frame, ho.area >= 0 ? "yes" : "no");
    if (ho.area >= 0 && ho.built && frame_no >= ho.start) HoShow("004EF004 at its entry");
}
// each frame, after the loads and the objects: a built copy is hidden (objects attached later too); shown on the trigger or the timeout
void HoStep() {
    if (ho.area < 0) return;
    const int slot = HoSlot();
    const unsigned trig = ho_trigger_frame.load();
    if (slot < 0) {
        if (ho.built) { std::fprintf(stderr, "albw: neighbours: handover: the copy's slot was freed before it was shown (frame %u)\n", frame_no); ho.area = -1; ho.built = false; return; }
        if (frame_no - ho.start > 120) { std::fprintf(stderr, "albw: neighbours: handover: the copy was not built within 120 frames of the crossing (frame %u)\n", frame_no); ho.area = -1; }
        return;
    }
    if (!ho.built) { ho.built = true; ho.built_at = frame_no; }
    if (trig && trig >= ho.start) { HoShow("004EF004 entered before the copy was built"); return; }
    if (frame_no - ho.start > 120) { std::fprintf(stderr, "albw: neighbours: handover: 004EF004 did not fire within 120 frames of the crossing: shown anyway\n"); HoShow("timeout 120 frames"); return; }
    HoSetHidden(slot, true);
    if (ObjStaticOn()) {   // (OBJS2: say when the number of hidden models changes: the statics must be among them)
        static unsigned last_n = ~0u, last_s = ~0u;
        if (ho_hidden_n != last_n || ho_hidden_stat != last_s) { last_n = ho_hidden_n; last_s = ho_hidden_stat; std::fprintf(stderr, "albw: neighbours: handover: %u models of the copy hidden (flag 0x1000), %u of them static TileTornado/Signboard (frame %u)\n", ho_hidden_n, ho_hidden_stat, frame_no); }
    }
}

#include "native_nb_game.inc"   // NATIVE2: the game-thread side of our own renderer of neighbour land
#include "objects_nb.inc"       // OBJAB: the copies' story state and every area's still objects
#include "area_light.inc"       // LIGHT3: every next-door area in its own light
// STRAIGHT2: our copies of a listed area, and of a listed actor's model, are made again (the game's own models are seen to as they are drawn)
// (switched: false after a state loaded. Our models' records are ours, not the state's, so only the land copies the state brought are looked at; with the
// option off a copy is left as it is, as without this code, unless it holds straight points from a session that had it on)
bool StraightInSlot(const SlotRec& s) {
    if (!straight_ready.load() || !s.size) return false;
    for (const StraightMesh& m : straight_game)
        for (size_t o = 0; o + m.now.size() <= s.size; o += 4) {
            if (!std::memcmp(g_mem + s.base + o, m.now.data(), m.now.size())) return true;
            for (const std::vector<uint8_t>& k : m.known) if (!std::memcmp(g_mem + s.base + o, k.data(), k.size())) return true;
        }
    return false;
}
}  // namespace
static void PaintFrame();   // CASTLE3 (paint.inc)
static void PaintInstall();
namespace {
void StraightReload(const CPU& at, const char* why, bool switched) {
    int slots = 0, models = 0;
    if (switched) { std::lock_guard<std::mutex> g(obj_lock); obj_cache.clear(); }   // STRAIGHT4: the copies' attached object models are read again
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || areas_state.load() != 2 || s.area >= static_cast<int>(areas.size())) continue;
        const Area& a = areas[s.area];
        const bool attached = switched && ((!a.mass.empty() && ObjMgrOn() && !NobjMassOurs()) || (!a.stat.empty() && ObjStaticOn()));
        if (attached || (StraightArea(a.archive) && (switched || StraightSwitchable() || StraightInSlot(s)))) { SlotFree(at, i, "straighten: made again"); slots++; }
    }
    for (int k = 0; switched && k < kNobjN; k++)
        for (const StraightRule& r : kStraightRules)
            if (r.actor && !std::strcmp(r.actor, kNobjKinds[k].bch ? kNobjKinds[k].bch : kNobjKinds[k].name) && (nobj_state[k].state == 1 || nobj_loaded == k)) {   // (nobj_loaded: being recorded with the old shape)
                if (nobj_loaded == k) NobjDrop(at, "straighten");
                nobj_state[k].state = 0; models++;
                break;
            }
    if (slots || models) std::fprintf(stderr, "albw: straighten: %s: %d land copies and %d models of ours made again (frame %u)\n", why, slots, models, frame_no);
}

// GLITCH3: copies the renderer's guard refused a mesh of (pica_vk_native.inc, nn_guard): made again, each area three times at most (counted anew after a quiet
// minute); after that the copy stays without the refused meshes. A template model is taken down and made again the same way
std::atomic<uint32_t> nn_bad_stamp[64];
std::atomic<int> nn_bad_template{0};
void NnBadFrame(const CPU& at) {
    struct Tries { int n = 0; unsigned last = 0; };
    static std::map<int, Tries> tries;   // (by area; a template's kind: -1 - kind)
    const auto again = [](Tries& t) { if (t.n && frame_no - t.last > 3600) t.n = 0; t.last = frame_no; return t.n < 3 ? ++t.n : 0; };
    for (int i = 0; i < kSlots && i < 64; i++) {
        const uint32_t ask = nn_bad_stamp[i].exchange(0);
        const SlotRec s = ReadSlot(i);
        if (!ask || ask != slot_stamp[i].load() || s.area < 0 || s.area >= static_cast<int>(areas.size())) continue;
        const int n = again(tries[s.area]);
        std::fprintf(stderr, "albw: guard: %s slot %d: %s (frame %u)\n", areas[s.area].archive.c_str(), i, n ? ("a bad mesh: the copy is made again, time " + std::to_string(n) + " of 3").c_str() : "made again 3 times already: it stays, without the bad meshes", frame_no);
        if (n) SlotFree(at, i, "guard: a bad mesh");
    }
    if (nn_bad_template.exchange(0) && nobj_loaded >= 0) {
        const int k = nobj_loaded, n = again(tries[-1 - k]);
        std::fprintf(stderr, "albw: guard: the %s template: %s (frame %u)\n", kNobjKinds[k].name, n ? ("a bad mesh: it is made again, time " + std::to_string(n) + " of 3").c_str() : "made again 3 times already: left to its own time limit", frame_no);
        if (n) NobjDrop(at, "guard: a bad mesh");
    }
}

void FrameHook(CPU* c) {
    frame_no++;
    PaintFrame();   // CASTLE3
    albw_bufdiag_point("frame start");   // (nothing unless PWR_ALBW_BUFDIAG=1)
    albw_capture_frame(frame_no);   // H53 (capture.cpp; PWR_ALBW_CAPTURE=1, otherwise one flag test)
    { float cam[6]; if (albw_world_camera(cam)) { std::memcpy(lod_head, cam, sizeof lod_head); lod_head_frame.store(static_cast<int>(frame_no)); } }
    albw_coop_frame(c);   // (coop.cpp: the other players' swords and shields go before their area does)
    static const bool off = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOURS"); return e && *e == '0'; }();
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_NEIGHBOUR_LOG") != nullptr;
    LeanLog();
    AreaLightFrame(*c);   // LIGHT3
    LightSetRecheck(*c);
    ObjLeanFrame(*c);   // (OBJ2: nothing unless PWR_ALBW_NEIGHBOUR_OBJECTS=1 or PWR_ALBW_OBJ_SWAP_TEST=1)
    ObjStatLog();
    SwapFrame(*c);   // (PWR_ALBW_SWAP_TEST: nothing unless set; independent of PWR_ALBW_NEIGHBOURS)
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
        if (loads != albw_state_loads()) { loads = albw_state_loads(); CheckAfterLoad(); NnStateLoaded(*c); StraightReload(*c, "a state loaded", false); } }
    {   static unsigned switched;   // STRAIGHT2
        if (switched != straight_switches.load()) { switched = straight_switches.load(); StraightReload(*c, "switched", true); } }
    const CPU at = *c;
    RegRaise(at);
    AnimFrame(at);   // (ANIM2: nothing unless PWR_ALBW_NEIGHBOUR_ANIM=1)
    StoryCheck(at);  // (OBJAB)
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
    else if (pica_fade() < .95f && frame_no - leaving_since < 120) { if (NnFadeKeep()) nn_ran.store(frame_no); return; }   // (FLASHFIX: our renderer's land stays through the fade too)
    if (!on) { FreeAll(at, "off the overworld, a scene change, Octoball Derby, or the 3DS's view"); return; }
    if (areas_state.load() == 0 && !areas_state.exchange(1)) std::thread(ReadAreas).detach();
    if (areas_state.load() != 2) return;
    const uint32_t ppos = rd32(pd + 0x1C);
    if (ppos < 0x00100000u || !k_region_state(ppos)) return;
    float lx, ly, lz;
    std::memcpy(&lx, g_mem + ppos, 4);
    std::memcpy(&ly, g_mem + ppos + 4, 4);
    std::memcpy(&lz, g_mem + ppos + 8, 4);
    float title_at[3]; const bool title = vr_on && albw_vr_title_map(title_at) != 0;   // CAMERAS
    if (title) { lx = title_at[0]; ly = title_at[1]; lz = title_at[2]; }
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
        if (last_course >= 0 && HandoverOn() && last_course == course) {   // XOVER2: built at once, hidden till the game's old area is taken down (HoStep)
            if (ho.area >= 0) HoShow("superseded by another crossing");
            for (int i = 0; i < static_cast<int>(areas.size()); i++) if (areas[i].course == last_course && areas[i].scene == last_scene && areas[i].wood < 0) { ho.area = i; ho.start = frame_no; ho.built = false; }
            if (dbg > 0 && ho.area >= 0) std::fprintf(stderr, "albw: neighbours: handover: %s (the area just left) is built at once and hidden till the game takes it down (frame %u)\n", areas[ho.area].archive.c_str(), frame_no);
        } else if (last_course >= 0 && left_delay && last_course == course) {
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
    if (const bool in4 = course == 0 && scene == 3 && EastSlopeOn(); in4 != link_in_4) {   // EDGES1: our copy of FieldLight3 is another one while Link is in FieldLight4
        link_in_4 = in4;
        for (int i = 0; i < kSlots; i++) { const int ai = ReadSlot(i).area; if (ai >= 0 && ai < static_cast<int>(areas.size()) && AreaNumber(areas[ai]) == 3) SlotFree(at, i, "Link went in or out of FieldLight4"); }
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
    static const bool reach_env = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_REACH"); return e && !std::strcmp(e, "all"); }();
    const bool reach_all = reach_env || title;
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
        uint32_t room = kBlockSize - (ModelCapWant() ? kModelTailSize : 0u) - (kHeaps - kBlock) - 0x300000u, want_n = static_cast<uint32_t>(cand.size());
        std::vector<std::pair<float, int>> fit;
        for (const auto& w : cand) {
            const uint32_t need = HeapSizeFor(areas[w.second].bytes, areas[w.second].objheap);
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
    NnBadFrame(*c);   // GLITCH3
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
        const uint32_t size = link_mode ? HeapSizeFor(static_cast<uint32_t>(p.bch.size()), areas[w.second].objheap) : kSlotSize;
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
    g_game_area = -1;
    for (int i = 0; i < static_cast<int>(areas.size()); i++) if (areas[i].course == course && areas[i].scene == scene && areas[i].wood < 0) g_game_area = i;
    ObjManage(at, lx, lz);
    HoStep();
    NnFrame();   // (NATIVE2: the land the renderer has recorded is hidden from the game's lists)
    NobjFrame(at, lx, lz);   // (OBJAB: after the loads and the crossing's hide)
    ModelCapLog();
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

// NATIVE2 (pica_vk_native.inc, the GX thread): va in the land bytes of a selected area's live copy: its slot, the slot's stamp, the range of its BCH and the parts to record
extern "C" int albw_nn_slot(uint32_t va, int* slot, uint32_t* stamp, uint32_t* lo, uint32_t* hi, int* parts, char* name, size_t n) {
    if (va < kHeaps || va >= kBlock + kBlockSize) return 0;
    const int i = SlotOfVa(va);
    if (i < 0 || i >= 64) return 0;
    const uint32_t st = nn_slot[i].ours.load();
    if (!st || st != slot_stamp[i].load()) return 0;
    const SlotRec s = ReadSlot(i);
    if (s.area < 0 || !s.res) return 0;
    const uint32_t data = rd32(s.res + RData), len = rd32(s.res + RSize);
    if (va < data || va >= data + len) return 0;
    *slot = i; *stamp = st; *lo = data; *hi = data + len; *parts = nn_slot[i].parts.load();
    std::snprintf(name, n, "%s", nn_slot[i].name);
    return 1;
}
// ... its record is whole: hide its land model (stamp 0: show it). 1 while the slot still holds that copy
extern "C" int albw_nn_hide(int slot, uint32_t stamp) {
    if (slot < 0 || slot >= 64) return 0;
    nn_slot[slot].hide.store(stamp);
    return 1;
}
extern "C" int albw_nn_bad(int slot, uint32_t stamp) {   // GLITCH3 (slot -1: the template model)
    if (slot < 0) nn_bad_template.store(1);
    else if (slot < 64) nn_bad_stamp[slot].store(stamp);
    return 1;
}
// LIGHT3: the slot's colours are to be taken again (the renderer's question, each list); done: they were
extern "C" uint32_t albw_nn_relight(int slot) { return slot >= 0 && slot < 64 ? al_ask[slot].load() : 0; }
extern "C" void albw_nn_relit(int slot, uint32_t stamp, int left) { if (slot >= 0 && slot < 64) { al_left[slot].store(left); al_ask[slot].compare_exchange_strong(stamp, 0); } }
extern "C" int albw_nn_live(int slot, uint32_t stamp) { return slot >= 0 && slot < 64 && slot_stamp[slot].load() == stamp && ReadSlot(slot).area >= 0 && frame_no - nn_ran.load() <= 5; }
extern "C" int albw_nn_held(int slot, uint32_t stamp) { return slot >= 0 && slot < 64 && slot_stamp[slot].load() == stamp && ReadSlot(slot).area >= 0; }   // (as above, looked after or not)
// (the area Link is in is not excluded here: the renderer leaves out, list by list, what the game draws of a copy itself)
extern "C" int albw_nn_guarded(int slot) { if (slot < 0 || slot >= 64) return 0; const SlotRec s = ReadSlot(slot); return s.area >= 0 && albw_scene_guard_land_out(s.area); }
extern "C" int albw_nn_counts(int slot, int* out, int max) {
    if (slot < 0 || slot >= 64) return 0;
    const int n = std::min(nn_slot[slot].ncounts.load(), max);
    for (int i = 0; i < n; i++) out[i] = nn_slot[slot].counts[i];
    return n;
}

#include "tree_fill_api.inc"   // TREEFILL
#include "wall_end_api.inc"    // WALLEND
#include "straighten_api.inc"  // STRAIGHT2
#include "room_open.inc"       // ROOMWALL
#include "paint.inc"           // CASTLE3
#include "objects_nb_api.inc"  // OBJAB
extern "C" int albw_swap_on(void) { return Swap().on ? 1 : 0; }        // pica.c (PWR_ALBW_SWAP_TEST)
extern "C" int albw_swap_hidden(void) { return Swap().on && swap_slot >= 0 && frame_no - swap_loaded >= SwapDelay() ? 1 : 0; }   // pica.c: the game's own draws of the copy's meshes are skipped
extern "C" int albw_swap_light_on(void) { return Swap().light ? 1 : 0; }
extern "C" unsigned albw_neighbour_frame(void) { return frame_no; }   // pica.c: the frame count, for its log
extern "C" unsigned albw_neighbour_xing_mark(void) { return area_change_frame * 65536u + ho_trigger_frame.load(); }   // video.c (PWR_TEST_SHOT_XING, a test)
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

// scene_guard.cpp (OBJFIX): the loaded copies, how far each is from Link, and which are next to him (within 8 units, or touching the game's current area)
extern "C" int albw_neighbour_guard_slots(AlbwGuardSlot* out, int max) {
    if (areas_state.load() != 2) return 0;
    std::unique_lock<std::mutex> g(areas_lock, std::try_to_lock);
    if (!g.owns_lock()) return -1;
    float lx = 0, lz = 0;
    bool have = false;
    const uint32_t pd = rd32(kPlayerData);
    if (pd >= 0x00100000u && k_region_state(pd)) {
        const uint32_t p = rd32(pd + 0x1C);
        if (p >= 0x00100000u && k_region_state(p)) { std::memcpy(&lx, g_mem + p, 4); std::memcpy(&lz, g_mem + p + 8, 4); have = true; }
    }
    const Area* cur = g_game_area >= 0 && g_game_area < static_cast<int>(areas.size()) ? &areas[g_game_area] : nullptr;
    int n = 0;
    for (int i = 0; i < kSlots && n < max; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || !s.size || s.area >= static_cast<int>(areas.size())) continue;
        const Area& a = areas[s.area];
        AlbwGuardSlot& o = out[n++];
        o.base = s.base; o.size = s.size; o.land = s.model; o.area = s.area;
        o.dist = have ? std::hypot(std::max(std::fabs(a.x - lx) - a.hx, 0.f), std::max(std::fabs(a.z - lz) - a.hz, 0.f)) : 0.f;
        const bool touches = cur && a.course == cur->course && std::fabs(a.x - cur->x) <= a.hx + cur->hx + 1.f && std::fabs(a.z - cur->z) <= a.hz + cur->hz + 1.f;
        o.near_link = !have || o.dist <= 8.f || touches ? 1 : 0;
        std::snprintf(o.name, sizeof o.name, "%s%s", a.archive.c_str(), a.wood >= 0 ? "-woods" : "");
    }
    return n;
}

// screen.cpp (at the start): the frame hook, where the game's code is as albw-native knows it
extern "C" void albw_cmd_note(uint32_t size) {   // gsp.c, each ProcessCommandList: the list's size in bytes (H56c: the GX command buffer's use)
    g_cmd_total.fetch_add(size, std::memory_order_relaxed);
    uint32_t p = g_cmd_peak_list.load(std::memory_order_relaxed);
    while (size > p && !g_cmd_peak_list.compare_exchange_weak(p, size, std::memory_order_relaxed)) {}
}
// capture.cpp: the draw array as the last build entry saw it (items offered = those added plus those refused), the capacity, the refusals so far
extern "C" void albw_draw_list_state(uint32_t* offered, uint32_t* cap, unsigned long long* drops) {
    *offered = g_draw_last_offered; *cap = g_draw_last_cap; *drops = g_draw_drops.load();
}
extern "C" void albw_neighbours_install(void) {
    if (NoLean()) {   // LEAN3
        const uint32_t f = Rel(0x0012FDD0u);
        if (rt_has_code(f) && rt_add_call_hook(f, LeanHook)) std::fprintf(stderr, "albw: no lean: PWR_ALBW_NO_LEAN=1: the game's lean (maxLean at 0x70B970) is zeroed before each 0x12FDD0\n");
        else std::fprintf(stderr, "albw: no lean: PWR_ALBW_NO_LEAN=1 but 0x12FDD0 could not be hooked\n");
    }
    {   // H56c: the draw array's counters (always) and its raise (PWR_ALBW_DRAW_CAP; hooks only where the game's code has the words they were written for)
        const uint32_t add = Rel(0x0012F880u), build = Rel(0x001312BCu);
        const bool code = rt_has_code(add) && rt_has_code(build);
        const bool words = code && rd32(add) == kAddWord0 && rd32(add + 4) == kAddWord1 && rd32(build) == 0xE92D4FF0u && rd32(build + 4) == 0xE3510000u;
        if (!words) std::fprintf(stderr, "albw: draw list: the add 0x12F880 / the build 0x1312BC are not as expected (words %08x %08x / %08x %08x, code %d): no draw cap, no drop counter\n",
                                 code ? rd32(add) : 0u, code ? rd32(add + 4) : 0u, code ? rd32(build) : 0u, code ? rd32(build + 4) : 0u, code ? 1 : 0);
        else if (rt_add_call_hook(add, DrawAddHook) && rt_add_call_hook(build, DrawBuildHook)) {
            g_draw_hooks_ok = true;
            std::fprintf(stderr, "albw: draw list: the per-frame draw array watched (drops counted always; PWR_ALBW_DRAW_CAP=<n> raises its 512, default %u with VR neighbours on, 0 = the game's 512)\n", kDrawAreaMax);
        } else std::fprintf(stderr, "albw: draw list: no hook left\n");
    }
    for (const uint32_t pc : kCalls)
        if (!pc || !rt_has_code(pc)) {
            std::fprintf(stderr, "albw: neighbours: the game's code is not where albw-native has it (%06X): the view past the area stays as the game has it\n", pc);
            return;
        }
    if (rt_add_call_hook(Rel(0x002335E0u), RegHook)) std::fprintf(stderr, "albw: registry: the model registry's add watched (PWR_ALBW_NEIGHBOUR_REG_MARGIN, PWR_ALBW_REGISTRY_CAP)\n");
    {   // CAP3, OBJFIX: watched always (refused adds are said), raised when wanted
        const uint32_t f = Rel(0x001300D4u);
        const bool code = rt_has_code(f), words = code && rd32(f) == kModelAddWord0 && rd32(f + 4) == kModelAddWord1;
        if (words && rt_add_call_hook(f, ModelAddHook)) { g_model_hook_ok = true; std::fprintf(stderr, "albw: model cap: the model array's add 0x1300D4 watched (refused adds are logged)\n"); ModelCapWant(); }
        else std::fprintf(stderr, "albw: model cap: 0x1300D4 is not as expected (words %08x %08x, code %d): the array is not raised\n", code ? rd32(f) : 0u, code ? rd32(f + 4) : 0u, code ? 1 : 0);
    }
    if (HandoverOn()) {
        const uint32_t f = Rel(0x004EF004u);
        if (rt_has_code(f) && rt_add_call_hook(f, OldAreaDeleteHook)) std::fprintf(stderr, "albw: neighbours: handover: the end of the game's area transition (004EF004) watched\n");
        else std::fprintf(stderr, "albw: neighbours: handover: 004EF004 could not be hooked: the copy is shown 120 frames after the crossing\n");
    }
    if (rt_add_call_hook(kMainLoop, MainLoopHook)) std::fprintf(stderr, "albw: neighbours: the terrain around the area drawn where the view reaches past it\n");
    albw_bufdiag_install();   // BUFDIAG1 (nothing unless PWR_ALBW_BUFDIAG=1); after ours
    albw_scene_guard_install();   // OBJFIX; after bufdiag, so bufdiag sees an item before the guard refuses it
    PaintInstall();   // CASTLE3
}
