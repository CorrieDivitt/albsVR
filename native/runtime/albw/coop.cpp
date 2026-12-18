// Online co-op in the game (2026-12-17, the user: "see if we can add online co-op"; the connection: coop_net.cpp). Every
// player plays their own game; each copy sends its Link 30 times a second, and the others' Links are drawn here as more
// models of Link's own kind, in the same place of the same area, each in their own tunic's color.
//
// How the models are made and posed, and the game's structures that takes, are from ALBW (github.com/Benjifilly/ALBW, MIT:
// overrides/albw_coop.c, crates/zakuro/src/albw_coop.rs, albw_dye.rs; third_party/albw-coop/LICENSE), found for the European
// game; its routines' addresses are given here as the North American game has them (release.h translates), where each is
// the same code. On entry to the game's own update of Link's model (Player::updateModel):
//   - this player's Link is read: his place, his two animations and where they are, his gear, his model's final transform;
//   - each other player's Link gets a model of his own, in a heap of this file's, with the animations, gear, tunic and
//     transform that came for him, a little behind (Remote::Advance) so it moves evenly;
//   - the sword and shield in his hands are models apart, made from the ones this game has loaded;
//   - all of them go before the area does (End).
// What this file keeps about those models is in the game's memory (kBlock), so a save state brings back the records its
// models belong to. Nothing of another player's touches this game: no collision and no hits; his sounds are only played.
//
// PWR_COOP_HOST=1, PWR_COOP_JOIN=<code or address>, PWR_COOP_JOIN_FILE=<path with the code>, PWR_COOP_MODE=0|1|2,
// PWR_COOP_NAME=<name>: in a room from the start (tests; PWR_COOP_PUBLIC=1 the room listed, PWR_COOP_ANY=1 any public room joined); PWR_COOP_LOG=1: what is sent and drawn, each second.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "coop.h"
#include "coop_foes.h"
#include "coop_net.h"
#include "coop_share.h"
#include "cpu.h"
#include "release.h"
#include "albw/overlay.h"
#include "albw/presentation.h"

extern "C" {
uint32_t k_region_state(uint32_t addr);
void k_add_region(uint32_t base, uint32_t size, uint32_t perm, uint32_t state);
int k_region_list(uint32_t* base, uint32_t* size, uint32_t* state, int max);
void albw_single_layout(float ww, float wh, float top[4], float panel[4]);
int albw_crossing_now(void);                     // screen.cpp: a fissure's swirl fills the view
int albw_camera_view(float m[12], float* cot);   // screen.cpp: the world camera's axes and place, and its cotangent
}

namespace P = ALBW::Presentation;

namespace {

// ---- the game (USA addresses) ----
constexpr GameAddr kPlayerCalc{0x001DE420u}, kUpdateModel{0x001DC9C8u};
constexpr GameAddr kNew{0x0010BAB4u}, kSetHeap{0x0010983Cu}, kExpHeapCreate{0x0010CC7Cu}, kHeapLargest{0x0058035Cu};
constexpr GameAddr kBodyNew{0x0028C954u}, kBodySelect{0x0028C76Cu}, kBodyColor{0x0028C4CCu}, kBodyPlace{0x0028C068u},
    kBodySword{0x0028C45Cu}, kBodyShield{0x004CE9C4u}, kBodyGloves{0x0028C40Cu}, kBodyBoots{0x00169A40u},
    kBodyCalc{0x0028C010u}, kBodyShow{0x0028C02Cu}, kAnimEval{0x00168E9Cu};
constexpr GameAddr kModelNew{0x002C2D00u}, kModelCalc{0x004CEAF0u}, kModelList{0x004CF478u}, kModelMesh{0x004CEA18u}, kModelEnd{0x004D0A60u};
constexpr GameAddr kRoutines[] = {kPlayerCalc, kUpdateModel, kNew, kSetHeap, kExpHeapCreate, kHeapLargest, kBodyNew, kBodySelect,
    kBodyColor, kBodyPlace, kBodySword, kBodyShield, kBodyGloves, kBodyBoots, kBodyCalc, kBodyShow, kAnimEval, kModelNew, kModelCalc,
    kModelList, kModelMesh, kModelEnd};
constexpr GameAddr kHeaps{0x00715210u}, kSceneMgr{0x00709DF8u}, kPlayerData{0x0070FB60u}, kRenderer{0x0070B960u}, kTaskMgr{0x00712468u};
constexpr GameAddr kBodyVt{0x006DA424u}, kModelVt{0x006EBEF0u}, kExpHeapVt{0x006F7584u}, kSafeStringVt{0x006F5988u}, kDescB{0x006C57E0u},
    kTaskVt{0x006EF5D8u}, kSwordName{0x00434DB8u}, kShieldName{0x00434DD4u};
constexpr uint32_t kBodySize = 0x144;
constexpr uint32_t PBody = 0x600, PSword = 0x630, PShield = 0x658, PHandle = 0x2CC, PPos = 0x3D0, PYaw = 0x3E8, PHealth = 0x598, PInventory = 0x434;
constexpr uint32_t SmCourse = 0x18, SmStage = 0x1C, SmPending = 0x48;
constexpr uint16_t kAnimations = 0xB0, kNoAnimation = 0xFFFF;

// ---- what a player sends ----
#pragma pack(push, 1)
struct Layer { uint32_t index; float frame, previous, rate, length; };
struct Held { uint8_t variant, shown; float matrix[12], scale[3]; };
enum : uint8_t { InPlay = 1, Merged = 2, Paused = 4, Unseen = 8 };   // (Merged: a painting on a wall; Unseen: his model hidden)
enum : uint8_t { KindState = 0, KindThings = 1, KindSounds = 2 };   // (a message's first byte)
struct State {
    uint8_t kind;
    uint32_t frame;              // the sender's game frames, counted from its start
    uint8_t flags, course;
    uint32_t stage;
    uint8_t health, health_max;  // quarter hearts
    float pos[3];
    uint32_t yaw;
    uint16_t anim[2], fade[2];
    uint8_t started[2];          // changes each time that animation starts (again)
    uint8_t tunic, sword, sword_shown, shield, shield_shown, gloves, boots;
    uint8_t look, look_snap;
    float look_at[3], look_pace[2];
    float scale[3], matrix[12];
    Layer layer[2];
    Held held[2];
    uint32_t body_color, cap_color;   // the tunic's and the cap's (0: the game's own)
    // Merged: his painting, a flat model (matrix and scale are its own then): from the side or the front, its parts that show,
    // and its three animations (his pose, the outline, his eyes): which, where it is and how fast it goes
    uint8_t flat, flat_anim[3];
    uint16_t flat_parts;
    float flat_frame[3], flat_rate[3];
};
// What else of his shows, apart from his sword and shield: the tools in his hands, what he shot, threw or set down, what he
// carries. Each is one of the game's models, named (kNames), where it is.
struct Thing {
    uint8_t tool;                // a tool of Link's: its place among them (kTools), else 0
    uint8_t name;                // its model (kNames)
    uint16_t actor;              // the kind of actor it is (0 a tool's)
    uint16_t serial;             // the same thing from one message to the next
    uint8_t meshes;              // which of its parts show (0: all)
    int16_t turn[9], scale[3];   // its matrix without its place, in 1/2048; its scale, in 1/1024
    float pos[3];
};
constexpr int kThings = 24;
struct Things { uint8_t kind; uint32_t frame; uint8_t course; uint32_t stage; uint8_t count; Thing thing[kThings]; };
constexpr int kThingsHead = 11;
#pragma pack(pop)
static_assert(sizeof(Things) <= CoopNet::kStateMax && offsetof(Things, thing) == kThingsHead, "too many things for a message");
static_assert(sizeof(State) <= CoopNet::kStateMax, "a state too large for a message");

bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
std::atomic<uint32_t> frame_no{0};   // the game's frames (Player_calc's)
double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
bool Readable(uint32_t p) { return (p >= 0x1F000000u && p < 0x1F600000u) || (p >= 0x00100000u && k_region_state(p) != 0); }   // (video memory too)
bool Heap(uint32_t p) { return p >= 0x08000000u && p < 0x1F000000u && !(p & 3) && k_region_state(p) != 0; }
float F(uint32_t a) { float v; std::memcpy(&v, g_mem + a, 4); return v; }
void PutF(uint32_t a, float v) { std::memcpy(g_mem + a, &v, 4); }
bool Floats(const float* v, int n, float most) {
    for (int i = 0; i < n; i++) if (!std::isfinite(v[i]) || std::fabs(v[i]) > most) return false;
    return true;
}
bool MatrixOk(const float* m, const float* s) {
    for (int i = 0; i < 12; i++) if (!std::isfinite(m[i]) || std::fabs(m[i]) > (i % 4 == 3 ? 1e6f : 8.f)) return false;
    return Floats(s, 3, 8.f);
}
// a state from another copy, before anything of it reaches the game
bool Sane(State& s) {
    const auto anim = [](uint16_t a) { return a < kAnimations || a == kNoAnimation; };
    if (!(s.flags & InPlay)) return true;
    if (s.course > 32 || s.stage > 200 || !Floats(s.pos, 3, 1e6f) || !MatrixOk(s.matrix, s.scale)) return false;
    if (!anim(s.anim[0]) || !anim(s.anim[1]) || s.tunic > 2 || s.sword > 4 || s.shield > 2 || s.gloves > 3) return false;
    if (s.look && (!Floats(s.look_at, 3, 1e6f) || !Floats(s.look_pace, 2, 16.f))) return false;
    if (s.flat > 1 || !Floats(s.flat_frame, 3, 1e4f) || !Floats(s.flat_rate, 3, 32.f)) s.flags &= static_cast<uint8_t>(~Merged), s.flags |= Unseen;
    s.fade[0] = std::min<uint16_t>(s.fade[0], 60);
    s.fade[1] = std::min<uint16_t>(s.fade[1], 60);
    s.sword_shown = s.sword_shown != 0; s.shield_shown = s.shield_shown != 0; s.boots = s.boots != 0; s.look = s.look != 0; s.look_snap = s.look_snap != 0;
    for (Layer& l : s.layer) {
        if (l.index == 0xFFFFFFFFu) continue;
        if (l.index >= kAnimations || !Floats(&l.frame, 2, 1e4f) || !Floats(&l.rate, 1, 32.f) || !Floats(&l.length, 1, 1e4f)) return false;
    }
    for (int k = 0; k < 2; k++) if (s.held[k].shown && (s.held[k].variant >= (k ? 2 : 4) || !MatrixOk(s.held[k].matrix, s.held[k].scale))) s.held[k].shown = 0;
    return true;
}

// ---- calls into the game (from the hook, on its thread) ----
CPU at;   // the hook's registers (the stack to go below)
uint32_t CallS(uint32_t pc, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, const float* s0, const uint32_t* fifth) {
    CPU k = at;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = a2; k.r[3] = a3;
    k.r[13] = (at.r[13] - 0x200u) & ~7u;
    if (fifth) { k.r[13] -= 8; wr32(k.r[13], *fifth); }
    if (s0) std::memcpy(&k.s[0], s0, 4);
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc & ~1u;
    k.thumb = pc & 1;
    rt_run(&k);
    return k.r[0];
}
uint32_t Call(uint32_t pc, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) { return CallS(pc, a0, a1, a2, a3, nullptr, nullptr); }

// ---- this file's memory: part of the game's linear memory it never reaches (its 64 MB end at 0x18000000; neighbours.cpp's
// block starts at 0x18800000), where the GPU can read the tunics. Each other player's Link has a heap of his own in it, for
// all his models: the heap Link's own is in had room for one more Link (54 KB left by his house, 36 KB a Link, 2026-12-17) ----
constexpr uint32_t kBlock = 0x18200000u, kBlockSize = 0x00300000u, kMagic = 0x33504F43u;   // "COP3"
constexpr int kSlots = CoopNet::kPlayers - 1;
struct SlotRec {                 // a drawn Link, in the block
    uint32_t heap, model, owner, handle, body, shown;  // his heap, his model; the Link it was made beside; on screen
    uint32_t started[2];                               // the animation starts applied
    uint32_t held[2], held_variant[2], held_shown[2];
    uint32_t tunic, tunic_wait;                        // his tunic's textures made; frames until they are tried again
    uint32_t things_wait;                              // frames until a thing that could not be made is tried again
    uint32_t wait, fails;                              // frames until a model that could not be made is tried again
    uint32_t flat[2], flat_anim[2][3], flat_index[2][3], flat_parts[2];   // his painting's models (side, front), their animations, the parts shown
    uint32_t flat_dressed[2], flat_wait[2], flat_used;   // its textures found and made his own; frames until they are looked for again; the bytes they took
};
constexpr uint32_t kRecs = kBlock + 0x40, kRecSize = 0xC0, kWork = kBlock + 0x400, kTunics = kBlock + 0x1000, kTunicSize = 0x54000u,
                   kFlatTunic = 0x21000u, kHeapsAt = kBlock + 0x100000u, kHeapSize = 0x80000u;   // (his tunic's textures, then his painting's)
static_assert(sizeof(SlotRec) <= kRecSize && kSlots * kRecSize + 0x40 <= 0x400 && 0x1000 + kSlots * kTunicSize <= 0x100000 &&
              0x100000 + kSlots * kHeapSize <= kBlockSize, "the block's layout");
struct RowRec { uint32_t key, model, resource, shown, meshes, count; };   // a model of one of his things (kept and used again)
constexpr int kRows = kThings + 4;
constexpr uint32_t kRowsAt = kBlock + 0x600;
static_assert(0x600 + kSlots * kRows * sizeof(RowRec) <= 0x1000, "the block's layout");
RowRec Row(int slot, int i) { RowRec r; std::memcpy(&r, g_mem + kRowsAt + (slot * kRows + i) * sizeof r, sizeof r); return r; }
void SetRow(int slot, int i, const RowRec& r) { std::memcpy(g_mem + kRowsAt + (slot * kRows + i) * sizeof r, &r, sizeof r); }
SlotRec Rec(int i) { SlotRec r; std::memcpy(&r, g_mem + kRecs + i * kRecSize, sizeof r); return r; }
void SetRec(int i, const SlotRec& r) { std::memcpy(g_mem + kRecs + i * kRecSize, &r, sizeof r); }
bool BlockThere() { return k_region_state(kBlock) != 0 && rd32(kBlock) == kMagic; }
bool AnyBlock() { return k_region_state(kBlock) != 0 && (rd32(kBlock) & 0xFFFFFFu) == (kMagic & 0xFFFFFFu); }   // (one of an earlier build's, in a save state, too)
size_t Sweep(uint32_t lo, uint32_t hi, uint32_t heap);
bool MakeBlock() {
    static int free_ = -1;
    if (BlockThere()) return true;
    if (AnyBlock()) {   // an earlier build's layout: its models out of the scene first
        const size_t n = Sweep(kBlock, kBlock + kBlockSize, 0);
        std::fprintf(stderr, "[coop] this state was made in co-op by an earlier build: %zu models of it taken down\n", n);
        wr32(kBlock, 0);
        free_ = 1;   // (the memory there is this file's)
    }
    if (free_ < 0) {
        uint32_t base[256], size[256], state[256];
        const int n = k_region_list(base, size, state, 256);
        free_ = 1;
        for (int i = 0; i < n; i++) if (base[i] < kBlock + kBlockSize && base[i] + size[i] > kBlock) free_ = 0;
        if (!free_) std::fprintf(stderr, "[coop] the game has memory where the others' Links would go: they can't be drawn\n");
    }
    if (!free_) return false;
    if (k_region_state(kBlock) == 0) k_add_region(kBlock, kBlockSize, 3, 7);
    else for (uint32_t a = kBlock; a < kBlock + kBlockSize; a += 0x1000) if (k_region_state(a) == 0) { k_add_region(a, kBlock + kBlockSize - a, 3, 7); break; }   // (an earlier build's was smaller)
    std::memset(g_mem + kBlock, 0, 0x1000);
    wr32(kBlock, kMagic);
    return true;
}

// ---- this player's Link ----
struct Place { bool ok = false; int course = 0; uint32_t stage = 0; bool pending = false; uint32_t player = 0, body = 0; };
Place Here() {   // where he is, and his actor and model while he is in play
    Place h;
    const uint32_t sm = k_region_state(kSceneMgr) ? rd32(kSceneMgr) : 0, pd = k_region_state(kPlayerData) ? rd32(kPlayerData) : 0;
    const uint32_t tm = k_region_state(kTaskMgr) ? rd32(kTaskMgr) : 0;
    if (!Heap(sm) || !Heap(pd)) return h;
    h.course = g_mem[sm + SmCourse];
    h.stage = rd32(sm + SmStage);
    h.pending = g_mem[sm + SmPending] != 0xFF;
    h.player = rd32(pd + 0x10);
    if (!Heap(h.player) || !Heap(h.player + 0x6C0)) return h;
    // (the title's demo and the file select have a Link too: the game's own task runs only in play)
    const bool game = !Heap(tm) || (rd32(tm) == kTaskVt && g_mem[tm + 0x25] == 0);
    const int most = g_mem[h.player + PHealth + 1];
    h.body = rd32(h.player + PBody);
    h.ok = game && most >= 12 && most <= 80 && most % 4 == 0 && Heap(h.body) && rd32(h.body) == kBodyVt;
    return h;
}
bool MeshShown(uint32_t root, uint32_t mesh) {   // whether a mesh of a model shows
    const uint32_t flags = rd32(root + 0x28), count = rd32(root + 0x5C), table = rd32(root + 0x64);
    if (!Heap(flags) || !Heap(table) || mesh >= std::min(count, 1024u)) return true;
    const uint32_t object = rd32(table + mesh * 4), d = Heap(object) ? rd32(object + 0x90) : 0;
    if (!Heap(d)) return true;
    const uint32_t i = rd16(d + 4);
    return g_mem[flags + i / 8] >> (i % 8) & 1;
}
constexpr const char* kSwords[] = {"SwordA", "SwordB", "SwordC", "SwordD"};
constexpr const char* kShields[] = {"ShieldA", "ShieldB"};
int HeldVariant(int kind, uint32_t root, uint32_t* resource) {   // which sword or shield a model is, by its resource's name
    if (!Heap(root) || rd32(root) != kModelVt) return -1;
    const uint32_t res = rd32(root + 0x50), raw = Heap(res) ? rd32(res + 8) : 0, name = Heap(raw) ? rd32(raw + 0x84) : 0;
    if (name < 0x08000000u || !k_region_state(name)) return -1;
    if (resource) *resource = res;
    const int n = kind ? 2 : 4;
    for (int i = 0; i < n; i++) if (!std::strncmp(reinterpret_cast<const char*>(g_mem + name), kind ? kShields[i] : kSwords[i], 16)) return i;
    return -1;
}
// Link merged into a wall (found 2026-12-17 with WallLook): his controller (Player +0x604) keeps the wall's part of him at +0x28:
// from the side, then from the front (+0x28, +0x50), a flat model and its three animations (each: its kind, a count and
// the list of them, playing at +0xC, the one that plays at +0x14: which, its resource, its frame, the frame before, its rate,
// its length). The game draws the flat model into a texture and lays that on the wall; its matrix is his place on the wall
// and the wall's turn there, so for another player the flat model itself is drawn, a little off the wall (DrawFlat).
uint32_t WallOf(uint32_t player) { const uint32_t c = rd32(player + 0x604), w = Heap(c) ? rd32(c + 0x28) : 0; return Heap(w) ? w : 0; }
bool MeshShown(uint32_t root, uint32_t mesh);
void CaptureFlat(uint32_t player, State& s) {
    const uint32_t wall = WallOf(player);
    for (uint32_t v = 0; wall && v < 2; v++) {
        const uint32_t m = rd32(wall + 0x28 + v * 0x28);
        if (!Heap(m) || rd32(m) != kModelVt || g_mem[m + 0x30] != 1) continue;
        s.flags = static_cast<uint8_t>((s.flags | Merged) & ~Unseen);
        s.flat = static_cast<uint8_t>(v);
        std::memcpy(s.scale, g_mem + m + 0x74, 12);
        std::memcpy(s.matrix, g_mem + m + 0x80, 48);
        s.flat_parts = 0;
        for (uint32_t i = 0; i < std::min(rd32(m + 0x5C), 16u); i++) if (MeshShown(m, i)) s.flat_parts |= static_cast<uint16_t>(1u << i);
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t a = rd32(wall + 0x2C + v * 0x28 + k * 4), on = Heap(a) && rd32(a + 0x0C) == 1 ? rd32(a + 0x14) : 0;
            s.flat_anim[k] = 255;
            s.flat_frame[k] = s.flat_rate[k] = 0.f;
            if (!Heap(on) || rd32(on) > 15) continue;
            s.flat_anim[k] = static_cast<uint8_t>(rd32(on));
            s.flat_frame[k] = F(on + 8);
            s.flat_rate[k] = F(on + 16);
        }
        return;
    }
}
struct Track { bool known = false; uint16_t anim = kNoAnimation; float frame = 0, weight = 0; uint8_t started = 0; };
Track tracks[2];
bool Capture(const Place& h, State& s) {
    const uint32_t p = h.player, body = h.body, root = rd32(body + 0x10);
    if (!Heap(root)) return false;
    s.flags = InPlay;
    s.course = static_cast<uint8_t>(h.course);
    s.stage = h.stage;
    s.health = g_mem[p + PHealth];
    s.health_max = g_mem[p + PHealth + 1];
    std::memcpy(s.pos, g_mem + p + PPos, 12);
    s.yaw = rd32(p + PYaw);
    std::memcpy(s.scale, g_mem + root + 0x74, 12);
    std::memcpy(s.matrix, g_mem + root + 0x80, 48);
    if (g_mem[root + 0x30] != 1) s.flags |= Unseen;
    if (g_mem[p + 0x6BC] == 1) CaptureFlat(p, s);
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t entry = body + 0x3C + i * 0x20, a = rd32(entry + 0x10);
        uint16_t now = static_cast<uint16_t>(rd16(entry + 0x16));
        if (now >= kAnimations) now = kNoAnimation;
        s.anim[i] = now;
        s.layer[i].index = 0xFFFFFFFFu;
        float weight = 0.f, step = 0.f;
        uint32_t fade = 0;
        bool playing = false;
        if (Heap(a)) {
            fade = rd32(a + 0x78) <= 60 ? rd32(a + 0x78) : 0;
            weight = F(a + 0x88);
            step = F(a + 0x8C);
            const uint32_t active = rd32(a + 0x14);
            playing = rd32(a + 0x0C) == 1;
            if (playing && Heap(active) && rd32(active) < kAnimations) {
                s.layer[i].index = rd32(active);
                std::memcpy(&s.layer[i].frame, g_mem + active + 8, 16);
            }
        }
        const bool stepped = step > .001f && step < .999f;
        const auto frames = [&] { return static_cast<uint16_t>(std::clamp(std::lround(1.f / step), 1l, 60l)); };
        if (now == kNoAnimation || !playing) s.fade[i] = fade ? static_cast<uint16_t>(fade) : stepped ? frames() : 10;
        else s.fade[i] = fade ? static_cast<uint16_t>(fade) : weight > 0.f && stepped ? frames() : 0;
        // an animation started again with the same number (a second slash): its place went back (against the way it plays:
        // some play backward), not round its end; or a new fade began (the weight is the old pose's, going down to 0)
        Track& t = tracks[i];
        const float frame = s.layer[i].index == 0xFFFFFFFFu ? 0.f : s.layer[i].frame, rate = s.layer[i].rate, length = s.layer[i].length;
        const bool runs = s.layer[i].index != 0xFFFFFFFFu && length > 0.f;
        const bool back = rate < 0.f ? frame > t.frame + .001f && !(runs && t.frame <= length * .25f && frame >= length + rate * 2.5f - .5f)
                                     : frame < t.frame - .001f && !(runs && t.frame >= length * .75f && frame <= rate * 2.5f + .5f);
        if (!t.known || now != t.anim || (now != kNoAnimation && (weight > t.weight + .05f || back))) {
            t.started++;
            if (Trace() && i == 0) std::fprintf(stderr, "[coop] sent animation %u (start %u): frame %.2f after %.2f, rate %.2f of %.1f, fade %u, weight %.2f after %.2f, step %.3f\n", now, t.started, frame, t.frame, rate, length, fade, weight, t.weight, step);
        }
        t = {true, now, frame, weight, t.started};
        s.started[i] = t.started;
    }
    const uint32_t tunic = rd32(body + 0x18), ts = Heap(tunic) ? rd32(tunic + 0x14) : 0;
    const float shown = Heap(ts) ? F(ts + 8) : 0.f;
    s.tunic = shown >= 0.f && shown < 2.5f ? static_cast<uint8_t>(shown + .5f) : 0;
    const uint32_t sh = rd32(body + 0x20), ss = Heap(sh) ? rd32(sh + 0x14) : 0;
    const float shield = Heap(ss) ? F(ss + 8) : 0.f;
    s.shield = shield >= 0.f && shield < 2.5f ? static_cast<uint8_t>(shield + .5f) : 0;
    s.sword = static_cast<uint8_t>(std::min(rd32(p + PInventory), 4u));
    s.gloves = static_cast<uint8_t>(std::min(rd32(p + PInventory + 0x78), 3u));
    s.boots = rd32(p + PInventory + 0x80) != 0;
    s.sword_shown = MeshShown(root, rd32(body + 0xA4));
    s.shield_shown = MeshShown(root, rd32(body + 0xA8));
    s.look = g_mem[body + 0xCA] == 1;
    s.look_snap = g_mem[body + 0xCD] == 1;
    std::memcpy(s.look_at, g_mem + body + 0xD0, 12);
    std::memcpy(s.look_pace, g_mem + body + 0x11C, 8);
    for (int k = 0; k < 2; k++) {
        s.held[k].shown = 0;
        const uint32_t w = rd32(p + (k ? PShield : PSword)), r = Heap(w) ? rd32(w + 4) : 0;
        const int v = HeldVariant(k, r, nullptr);
        if (v < 0) continue;
        s.held[k].variant = static_cast<uint8_t>(v);
        s.held[k].shown = g_mem[r + 0x30] == 1;
        std::memcpy(s.held[k].matrix, g_mem + r + 0x80, 48);
        std::memcpy(s.held[k].scale, g_mem + r + 0x74, 12);
    }
    s.body_color = P::tunic_color[s.tunic].load(std::memory_order_relaxed);
    s.cap_color = P::cap_color[s.tunic].load(std::memory_order_relaxed);
    return Sane(s);
}

// ---- another player, as he is to be drawn this frame ----
struct Remote {
    std::deque<State> came;      // the newest last
    double play = 0;             // the sender's frame shown now
    double slack = 4;            // how far behind the newest that is kept: more when they come unevenly
    uint32_t last_came = 0;      // (frame_no when the last came)
    bool running = false, shown = false;
    State now{};
    void Clear() { came.clear(); running = shown = false; }
    static float Mix(float a, float b, float t) { return a + (b - a) * t; }
    static void Play(Layer& l, float frames) {   // on by that many frames, held at its end
        if (l.index == 0xFFFFFFFFu) return;
        l.frame = std::max(0.f, l.frame + l.rate * frames);
        if (l.length > 0.f) l.frame = std::min(l.frame, l.length);
        l.previous = l.frame;
    }
    bool Advance(uint32_t frame_no) {   // once a game frame; whether there is anything to draw
        const bool got = !came.empty() && running;
        if (came.empty()) return false;
        const double newest = came.back().frame;
        if (!running) { play = newest - slack; running = true; }
        else {
            const double off = newest - slack - play;
            if (std::fabs(off) > 45.0 && !(came.back().flags & Paused)) play = newest - slack;
            else play += 1.0 + std::clamp(off * .08, -.25, .25);
        }
        (void)got; (void)frame_no;
        while (came.size() > 2 && came[1].frame <= play) came.pop_front();
        const State& a = came.front();
        if (came.size() == 1 || a.frame >= play) {
            now = a;
            if (came.size() == 1 && play > a.frame && !(a.flags & Paused)) {   // nothing newer yet: on a little, then held
                const float late = static_cast<float>(std::min(play - a.frame, 3.0));
                for (Layer& l : now.layer) Play(l, late);
            }
            return true;
        }
        const State& b = came[1];
        if (a.course != b.course || a.stage != b.stage || !(a.flags & InPlay) || !(b.flags & InPlay) || ((a.flags ^ b.flags) & Merged)) { now = b; return true; }
        const float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1], dz = b.pos[2] - a.pos[2];
        if (dx * dx + dy * dy + dz * dz > 16.f) { now = b; return true; }   // (put elsewhere at once: never slid across)
        const float span = std::max(1.f, static_cast<float>(b.frame - a.frame)), t = std::clamp(static_cast<float>((play - a.frame) / span), 0.f, 1.f);
        now = t < .5f ? a : b;
        for (int i = 0; i < 3; i++) { now.pos[i] = Mix(a.pos[i], b.pos[i], t); now.scale[i] = Mix(a.scale[i], b.scale[i], t); }
        now.yaw = a.yaw + static_cast<uint32_t>(static_cast<int32_t>(static_cast<float>(static_cast<int32_t>(b.yaw - a.yaw)) * t));
        for (int i = 0; i < 12; i++) now.matrix[i] = Mix(a.matrix[i], b.matrix[i], t);
        for (int i = 0; i < 3; i++) now.flat_frame[i] = t < .5f ? a.flat_frame[i] + a.flat_rate[i] * t * span : b.flat_frame[i];
        for (int i = 0; i < 2; i++) {
            const Layer &la = a.layer[i], &lb = b.layer[i];
            if (la.index != 0xFFFFFFFFu && la.index == lb.index && la.length == lb.length && a.started[i] == b.started[i]) {
                float step = lb.frame - la.frame;
                const bool round = la.length > 0.f && std::fabs(step) > la.length * .5f && (step < 0.f) == (la.rate > 0.f);   // (past its end)
                if (round) step += step < 0.f ? la.length : -la.length;
                float f = la.frame + step * t;
                if (round) f += f >= la.length ? -la.length : f < 0.f ? la.length : 0.f;
                now.layer[i].frame = now.layer[i].previous = f;
            } else Play(now.layer[i], t < .5f ? t * span : 0.f);
            const Held &ha = a.held[i], &hb = b.held[i];
            if (ha.shown && hb.shown && ha.variant == hb.variant) {
                for (int k = 0; k < 12; k++) now.held[i].matrix[k] = Mix(ha.matrix[k], hb.matrix[k], t);
                for (int k = 0; k < 3; k++) now.held[i].scale[k] = Mix(ha.scale[k], hb.scale[k], t);
            }
        }
        return true;
    }
    void Came(const State& s, uint32_t frame_no) {
        if (!came.empty()) {
            const int32_t ahead = static_cast<int32_t>(s.frame - came.back().frame);
            if (ahead < -600 || ahead > 3600) Clear();   // (his copy started again)
            else if (ahead <= 0) {                       // late, out of order; or the same frame said again (paused)
                if (ahead == 0) came.back() = s;
                return;
            } else if (running && !(came.back().flags & Paused)) {
                // the gap since the last one, beyond what its frames take: that much further behind, coming back slowly
                const double gap = static_cast<double>(frame_no - last_came) - ahead;
                if (gap > 0) slack = std::min(14.0, std::max(slack, 3.0 + gap));
                else slack = std::max(4.0, slack - .06);
            }
        }
        last_came = frame_no;
        came.push_back(s);
        while (came.size() > 60) came.pop_front();
    }
};
Remote remotes[CoopNet::kPlayers];

// ---- the models ----
int SlotOf(int player, int self) { return player < self ? player : player - 1; }   // (the others, in order)

void Scrub(uint32_t model) {   // the renderer's list: no place left pointing at a model about to go
    const uint32_t r = rd32(kRenderer);
    if (!Heap(r)) return;
    const uint32_t used = rd32(r + 0x5C), cap = rd32(r + 0x60), arr = rd32(r + 0x64);
    if (used > cap || cap > 4096 || !Heap(arr)) return;
    for (uint32_t i = 0; i < used; i++) {
        const uint32_t n = rd32(arr + i * 4);
        if (Heap(n) && rd32(n) == model) { wr32(n, 0); g_mem[n + 4] = 1; }
    }
}
void HeldShow(SlotRec& r, int k, bool on) {
    if (!r.held[k] || r.held_shown[k] == (on ? 1u : 0u)) return;
    Call(kModelMesh, r.held[k], on, 0);
    Call(kModelList, r.held[k], on, 0);
    if (!on) wr32(r.held[k] + 0x134, 0);
    r.held_shown[k] = on;
}
// The scene's models that lie in a piece of this file's memory, out of it (the scene's own list is gone through, so one that
// went with its scene is never touched). How many there were.
size_t Sweep(uint32_t lo, uint32_t hi, uint32_t heap) {
    std::vector<uint32_t> mine;
    const uint32_t scene = rd32(kRenderer);
    if (!Heap(scene)) return 0;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    for (int guard = 0; n && n != head && guard < 100000 && Heap(n); guard++, n = rd32(n + 4))
        if (n - 0x10 >= lo && n - 0x10 < hi && rd32(n - 0x10) == kModelVt) mine.push_back(n - 0x10);
    if (mine.empty()) return 0;
    const uint32_t heaps = rd32(kHeaps), was = heap ? Call(kSetHeap, heaps, heap) : 0;
    for (const uint32_t m : mine) { Call(kModelMesh, m, 0, 0); Call(kModelList, m, 0, 0); }
    for (const uint32_t m : mine) { Call(kModelEnd, m); Scrub(m); }
    if (heap) Call(kSetHeap, heaps, was);
    return mine.size();
}
// His models away, all of them, while the scene they are in is there, then the heap with whatever else was in it
void End(int slot, SlotRec& r) {
    const uint32_t lo = kHeapsAt + slot * kHeapSize;
    if (r.heap) std::fprintf(stderr, "[coop] a Link taken down (%zu models)\n", Sweep(lo, lo + kHeapSize, r.heap));
    std::memset(g_mem + kRowsAt + slot * kRows * sizeof(RowRec), 0, kRows * sizeof(RowRec));
    r = SlotRec();
}
uint32_t Largest(uint32_t heap) {   // the largest block a heap has left, asked through its own method
    const uint32_t vt = Heap(heap) ? rd32(heap) : 0, ours = kExpHeapVt, fn = kHeapLargest;
    if (vt < 0x00100000u || vt >= 0x00800000u) return 0;
    for (uint32_t i = 0; i < 64; i++) if (rd32(ours + i * 4) == fn) { const uint32_t f = rd32(vt + i * 4); return rt_has_code(f) ? Call(f, heap, 4) : 0; }
    return 0;
}
uint32_t HeldMake(int k, uint32_t resource, uint32_t heap) {
    uint32_t need = 0x4000;
    for (uint32_t i = 0; i < 4; i++) { const uint32_t n = rd32(resource + 0x4C + i * 4); if (n > 0x20000) return 0; need += n; }
    const uint32_t r = rd32(kRenderer);
    if (!Heap(r) || rd32(r + 0x60) - rd32(r + 0x5C) < 4 || !rd32(r + 0x68) || Largest(heap) < need) return 0;
    const uint32_t d = kWork + 0x40;
    std::memset(g_mem + d, 0, 64);
    wr32(d, kSafeStringVt); wr32(d + 4, kDescB); wr32(d + 8, kSafeStringVt);
    wr32(d + 0x0C, k ? kShieldName : kSwordName);
    wr32(d + 0x10, resource);
    wr32(d + 0x18, 1);
    g_mem[d + 0x1C] = g_mem[d + 0x1D] = g_mem[d + 0x38] = 1;
    g_mem[d + 0x39] = 0xC4;
    const uint32_t m = Call(kModelNew, d);   // (his heap is the thread's now)
    if (!Heap(m) || rd32(m) != kModelVt) return 0;
    Call(kModelList, m, 0, 0);
    const uint32_t parts = std::min(rd32(m + 0x5C), 16u);
    for (uint32_t i = 0; i < std::max(parts, 1u); i++) Call(kModelMesh, m, 0, i);
    return m;
}
void HeldDraw(SlotRec& r, int k, const Place& h, const Held& want) {
    // the model this game has loaded of that sword or shield, else the nearest one
    const uint32_t w = rd32(h.player + (k ? PShield : PSword));
    int best = -1;
    uint32_t resource = 0;
    for (uint32_t i = 0; want.shown && Heap(w) && i < 4; i++) {
        uint32_t res = 0;
        const int v = HeldVariant(k, rd32(w + 0x1C + i * 4), &res);
        if (v >= 0 && (best < 0 || std::abs(v - want.variant) < std::abs(best - want.variant))) { best = v; resource = res; }
    }
    if (best < 0) { HeldShow(r, k, false); return; }
    if (r.held[k] && r.held_variant[k] != static_cast<uint32_t>(best)) {   // (another sword: its memory stays taken until his heap goes)
        HeldShow(r, k, false);
        Call(kModelEnd, r.held[k]);
        Scrub(r.held[k]);
        r.held[k] = 0;
    }
    if (!r.held[k]) {
        if (r.wait) return;
        r.held[k] = HeldMake(k, resource, r.heap);
        r.held_variant[k] = static_cast<uint32_t>(best);
        r.held_shown[k] = 0;
        if (!r.held[k]) {
            r.wait = 120;
            if (r.fails++ < 5) std::fprintf(stderr, "[coop] a %s could not be made (%u KB left)\n", k ? "shield" : "sword", Largest(r.heap) / 1024);
            return;
        }
    }
    const uint32_t m = r.held[k];
    std::memcpy(g_mem + m + 0x80, want.matrix, 48);
    std::memcpy(g_mem + m + 0x74, want.scale, 12);
    wr32(m + 0x164, rd32(m + 0x164) | 0x40000000u);
    PutF(m + 0x134, 1.f);
    Call(kModelCalc, m);
    HeldShow(r, k, true);
}

// His tunic in his own colors: the game's three tunic textures (Link_Change, the texture animation of Link's model) copied into
// this file's block, a copy a player, and his model's tunic pointed at them; tunic_colors.cpp colors what lies there with
// that player's colors (albw_coop_tunic). The copies are the player's own game's, never stored.
constexpr uint32_t kTexture = 0xAA80u, kTextureSpan = 0xAB00u;
bool TunicNo(const char* why, uint32_t a = 0, uint32_t b = 0) {   // (said a few times: the Link then wears the game's, in this player's colors)
    static int told;
    if (told++ < 6 || Trace()) std::fprintf(stderr, "[coop] no tunic of his own yet: %s (%08x %08x)\n", why, a, b);
    return false;
}
bool TunicMake(int slot, uint32_t state) {
    const uint32_t res = rd32(state + 4), out = kTunics + slot * kTunicSize, tex = out + 0x800;
    if (!Heap(res) || rd32(res + 0x0C) != 1 || rd32(res + 0x14) != 3) return TunicNo("the resource", res, Heap(res) ? rd32(res + 0x14) : 0);
    const uint32_t raw = rd32(res), bind = rd32(res + 8), table = rd32(res + 0x10), name = Heap(raw) ? rd32(raw) : 0;
    if (!Heap(bind) || !Heap(table) || name < 0x08000000u || !k_region_state(name) || std::memcmp(g_mem + name, "Link_Change", 12)) return TunicNo("its name", raw, name);
    static constexpr uint32_t units[3][4] = {{0x82, 0x84, 0x85, 0x8E}, {0x92, 0x94, 0x95, 0x96}, {0x9A, 0x9C, 0x9D, 0x9E}};
    for (uint32_t f = 0; f < 3; f++) {
        const uint32_t d = rd32(table + f * 4), to = out + 0x100 + f * 0x200;
        if (!Heap(d)) return TunicNo("a texture", f, d);
        std::memcpy(g_mem + to, g_mem + d, 32);
        uint32_t pa = 0;
        for (uint32_t u = 0; u < 3; u++) {
            const uint32_t c = rd32(d + u * 8), cmd = to + 0x40 + u * 0x40;
            if ((c & 3) || !Readable(c) || rd32(c + 4) != (0xF0000u | units[u][0]) || rd32(c + 12) != (0x40000u | units[u][1]) || rd32(c + 20) != (0xF0000u | units[u][2]) ||
                rd32(c + 24) != 13 || (pa && pa != rd32(c + 16) << 3)) return TunicNo("its commands", f << 8 | u, c);   // (a 128 x 256 ETC1A4 texture, the same for its three units)
            pa = rd32(c + 16) << 3;
            std::memcpy(g_mem + cmd, g_mem + c, 48);
            wr32(cmd + 16, (tex + f * kTextureSpan + 0x0C000000u) >> 3);   // (linear memory's physical address)
            wr32(to + u * 8, cmd);
        }
        const uint32_t va = pa >= 0x18000000u && pa < 0x18600000u ? pa + 0x07000000u : pa >= 0x20000000u && pa < 0x28000000u ? pa - 0x0C000000u : 0;
        if (!va || !Readable(va)) return TunicNo("its place", pa, va);
        if (albw_tunic_texture(g_mem + va, 128, 256, 13) != static_cast<int>(8 + f + 1)) return TunicNo("its pixels", va, f);   // (not there yet: later)
        std::memcpy(g_mem + tex + f * kTextureSpan, g_mem + va, kTexture);
        wr32(out + 0x40 + f * 4, to);
    }
    std::memcpy(g_mem + out, g_mem + res, 24);
    wr32(out + 8, out + 0x30);
    wr32(out + 0x30, rd32(bind));
    wr32(out + 0x10, out + 0x40);
    wr32(state + 4, out);
    g_mem[state + 0x26] = 1;
    return true;
}

bool Beside(const SlotRec& r, const Place& h) {   // still the Link, and so the area, he was made beside
    return Heap(r.model) && rd32(r.model) == kBodyVt && r.owner == h.player && r.handle == rd32(h.player + PHandle) && r.body == h.body;
}
uint32_t Largest(uint32_t heap);
uint32_t HeldMake(int k, uint32_t resource, uint32_t heap);
void SetFrame(uint32_t a, float frame);
void ThingsHide(int slot);
constexpr GameAddr kAnimNew{0x0016A2FCu}, kAnimAdd{0x0016A2A4u}, kAnimBind{0x0016A02Cu}, kAnimSelect{0x0016898Cu}, kHeapAlloc{0x0010CF28u};
void FlatShow(SlotRec& r, uint32_t v, uint32_t parts) {   // parts: which show (0: hidden)
    if (!r.flat[v] || r.flat_parts[v] == parts) return;
    const uint32_t n = std::min(rd32(r.flat[v] + 0x5C), 16u);
    for (uint32_t i = 0; i < n; i++) Call(kModelMesh, r.flat[v], parts >> i & 1, i);
    if (!parts || !r.flat_parts[v]) Call(kModelList, r.flat[v], parts != 0, 0);
    if (!parts) wr32(r.flat[v] + 0x134, 0);
    r.flat_parts[v] = parts;
}
void BodyHide(SlotRec& r) {
    if (r.model && r.shown) {
        Call(kBodyShow, r.model, 0);
        wr32(r.model + 0x100, 0);
        for (const uint32_t o : {0x10u, 0x14u}) { const uint32_t m = rd32(r.model + o); if (Heap(m)) wr32(m + 0x134, 0); }
    }
    r.shown = 0;
}
// The painting in his tunic's colors. The outline's animation binds one of three pictures of the body and of the cap each time it
// runs (the wobble of the lines), by writing that picture's list of GPU commands into the model's material. So after the
// animations, each such list with the cloth on its texture (tunic_colors.cpp knows them) is replaced by one of his: the same
// commands with a copy of the texture, in his part of this file's block. A table there (a save state keeps it) for each side:
// the places in the model's materials, and each list met with its replacement.
struct Dress { uint32_t places, place[8], lists, of[12], with[12], texture[12], copy[12]; };
constexpr uint32_t kDressSize = 0x200;
static_assert(sizeof(Dress) <= kDressSize);
uint32_t ClothList(uint32_t c, uint32_t* w, uint32_t* h, uint32_t* bytes) {   // the texture a list of commands binds, when the cloth is on it
    if ((c & 3) || c < 0x08000000u || (c >= kBlock && c < kBlock + kBlockSize) || !Readable(c) || !Readable(c + 47)) return 0;
    const uint32_t reg = rd32(c + 4), fmt = rd32(c + 24) & 15, pa = rd32(c + 16) << 3;
    if ((reg != 0xF0082u && reg != 0xF0092u && reg != 0xF009Au) || (fmt != 13 && fmt != 4)) return 0;
    const uint32_t va = pa >= 0x18000000u && pa < 0x18600000u ? pa + 0x07000000u : pa >= 0x20000000u && pa < 0x28000000u ? pa - 0x0C000000u : 0;
    *w = rd32(c) >> 16 & 0x7FF;
    *h = rd32(c) & 0x7FF;
    if (!va || !Readable(va) || !(albw_tunic_texture(g_mem + va, *w, *h, static_cast<int>(fmt)) & 15)) return 0;
    *bytes = 0;
    for (uint32_t l = 0; l <= (rd32(c + 8) >> 16 & 15); l++) *bytes += std::max((*w >> l) * (*h >> l), 64u) * (fmt == 4 ? 2 : 1);
    return va;
}
void FlatDress(int slot, SlotRec& r, uint32_t v) {
    const uint32_t room = kTunics + slot * kTunicSize + kFlatTunic, end = kTunics + (slot + 1) * kTunicSize, at_ = room + v * kDressSize;
    Dress d;
    uint32_t w, h, bytes;
    if (!r.flat_dressed[v]) {   // the places, once (tried again while the textures are not there)
        if (r.flat_wait[v]) { r.flat_wait[v]--; return; }
        r.flat_wait[v] = 60;
        if (!r.flat_used) r.flat_used = 2 * kDressSize;
        std::memset(&d, 0, sizeof d);
        for (uint32_t a = kHeapsAt + slot * kHeapSize, stop = a + kHeapSize; a < stop && d.places < 8; a += 4)
            if (ClothList(rd32(a), &w, &h, &bytes)) d.place[d.places++] = a;
        if (!d.places) return;
        std::memcpy(g_mem + at_, &d, sizeof d);
        r.flat_dressed[v] = 1;
        if (Trace()) std::fprintf(stderr, "[coop] a painting's cloth: %u places\n", d.places);
    }
    std::memcpy(&d, g_mem + at_, sizeof d);
    for (uint32_t i = 0; i < std::min(d.places, 8u); i++) {
        const uint32_t c = rd32(d.place[i]);
        if (c >= kBlock && c < kBlock + kBlockSize) continue;   // (his already)
        uint32_t with = 0;
        for (uint32_t k = 0; k < std::min(d.lists, 12u); k++) if (d.of[k] == c) with = d.with[k];
        if (!with && d.lists < 12) {
            const uint32_t va = ClothList(c, &w, &h, &bytes);
            if (!va) continue;
            uint32_t copy = 0, next = room + r.flat_used;
            for (uint32_t k = 0; k < d.lists; k++) if (d.texture[k] == va) copy = d.copy[k];   // (its other units' lists share it)
            if (!copy) {
                copy = (next + 127) & ~127u;
                if (copy + bytes + 64 > end) continue;
                std::memcpy(g_mem + copy, g_mem + va, bytes);
                next = copy + bytes;
            }
            with = (next + 15) & ~15u;
            if (with + 48 > end) continue;
            std::memcpy(g_mem + with, g_mem + c, 48);
            wr32(with + 16, (copy + 0x0C000000u) >> 3);
            r.flat_used = with + 48 - room;
            d.of[d.lists] = c; d.with[d.lists] = with; d.texture[d.lists] = va; d.copy[d.lists] = copy;
            d.lists++;
            std::memcpy(g_mem + at_, &d, sizeof d);
            if (Trace()) std::fprintf(stderr, "[coop] a painting's texture is his own: %u x %u (%u KB used)\n", w, h, r.flat_used / 1024);
        }
        if (with) wr32(d.place[i], with);
    }
}
// His painting on a wall: this game's own flat Link again, made once for each side, its animations from the same lists
void DrawFlat(int slot, SlotRec& r, const Place& h, const State& s) {
    const uint32_t v = s.flat, wall = WallOf(h.player), from = wall ? rd32(wall + 0x28 + v * 0x28) : 0;
    FlatShow(r, v ^ 1, 0);
    if (!Heap(from) || rd32(from) != kModelVt) { FlatShow(r, v, 0); return; }
    const uint32_t heaps = rd32(kHeaps), was = Call(kSetHeap, heaps, r.heap);
    if (!r.flat[v] && !r.wait) {
        r.flat[v] = HeldMake(0, rd32(from + 0x50), r.heap);
        if (!r.flat[v]) { r.wait = 120; if (r.fails++ < 5) std::fprintf(stderr, "[coop] a painting could not be made (%u KB left)\n", Largest(r.heap) / 1024); }
        for (uint32_t k = 0; r.flat[v] && k < 3; k++) {
            const uint32_t own = rd32(wall + 0x2C + v * 0x28 + k * 4), count = Heap(own) ? rd32(own + 4) : 0, list = count ? rd32(own + 8) : 0;
            r.flat_anim[v][k] = 0;
            r.flat_index[v][k] = ~0u;
            if (!count || count > 16 || !Heap(list)) continue;
            const uint32_t a = Call(kHeapAlloc, 0xA8, r.heap, 4);
            if (!Heap(a)) continue;
            std::memset(g_mem + a, 0, 0xA8);
            Call(kAnimNew, a, count, 0, 1);
            for (uint32_t i = 0; i < count; i++) Call(kAnimAdd, a, i, rd32(list + i * 4));
            Call(kAnimBind, a, ~0u, ~0u, r.flat[v]);
            r.flat_anim[v][k] = a;
            if (Trace() && (rd32(a) != rd32(own) || rd32(a + 0x9C) != rd32(own + 0x9C)))
                std::fprintf(stderr, "[coop] a painting's animation %u: kind %u (the game's %u), %u values (%u)\n", k, rd32(a), rd32(own), rd32(a + 0x9C), rd32(own + 0x9C));
        }
        if (Trace() && r.flat[v]) std::fprintf(stderr, "[coop] a painting made, %s (%u KB left)\n", v ? "from the front" : "from the side", Largest(r.heap) / 1024);
    }
    if (const uint32_t m = r.flat[v]) {
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t a = r.flat_anim[v][k];
            if (!a || s.flat_anim[k] >= rd32(a + 4)) continue;
            if (r.flat_index[v][k] != s.flat_anim[k]) {   // another of them: from its start, at once
                const uint32_t sel = kWork + 0x1A0;
                std::memset(g_mem + sel, 0, 0x5C);
                wr32(sel, 1); wr32(sel + 4, 3); wr32(sel + 8, sel + 12);
                wr32(sel + 12, s.flat_anim[k]);
                PutF(sel + 20, 1.f); PutF(sel + 24, -1.f); PutF(sel + 28, 1.f);
                wr32(sel + 32, ~0u);
                Call(kAnimSelect, a, sel);
                r.flat_index[v][k] = s.flat_anim[k];
            }
            const uint32_t on = rd32(a + 0x14);
            if (rd32(a + 0x0C) != 1 || !Heap(on)) continue;
            SetFrame(a, std::clamp(s.flat_frame[k], 0.f, std::max(0.f, F(on + 20))));
            Call(kAnimEval, a, m, 0);
        }
        FlatDress(slot, r, v);
        float at_[12];
        std::memcpy(at_, s.matrix, 48);
        for (int i = 0; i < 3; i++) at_[i * 4 + 3] += at_[i * 4 + 2] * .03f;   // (off the wall, along its normal)
        std::memcpy(g_mem + m + 0x80, at_, 48);
        std::memcpy(g_mem + m + 0x74, s.scale, 12);
        wr32(m + 0x164, rd32(m + 0x164) | 0x40000000u);
        PutF(m + 0x134, 1.f);
        Call(kModelCalc, m);
        FlatShow(r, v, s.flat_parts ? s.flat_parts : 0xFFFFu);
    }
    Call(kSetHeap, heaps, was);
}
void Hide(int slot, SlotRec& r) {
    for (uint32_t v = 0; v < 2; v++) FlatShow(r, v, 0);
    for (int k = 0; k < 2; k++) HeldShow(r, k, false);
    ThingsHide(slot);
    BodyHide(r);
}
void Make(int slot, SlotRec& r, const Place& h) {
    const uint32_t lo = kHeapsAt + slot * kHeapSize;
    const uint32_t fails = r.fails;
    r = SlotRec();
    r.fails = fails;
    std::memset(g_mem + lo, 0, kHeapSize);
    wr32(kWork, kSafeStringVt);
    wr32(kWork + 4, kWork + 8);
    std::memcpy(g_mem + kWork + 8, "CoopLink", 9);
    const uint32_t heap = Call(kExpHeapCreate, lo, kHeapSize, kWork, 0);
    if (!Heap(heap) || rd32(heap) != kExpHeapVt) { r.wait = 120; if (r.fails++ < 5) std::fprintf(stderr, "[coop] no heap for a Link\n"); return; }
    const uint32_t heaps = rd32(kHeaps), was = Call(kSetHeap, heaps, heap), before = Largest(heap);
    const uint32_t mem = Call(kNew, kBodySize), m = Heap(mem) ? Call(kBodyNew, mem) : 0;
    Call(kSetHeap, heaps, was);
    r.heap = heap;
    if (!Heap(m) || rd32(m) != kBodyVt) {
        End(slot, r);
        r.wait = 120; r.fails = fails + 1;
        if (fails < 5) std::fprintf(stderr, "[coop] a Link could not be made\n");
        return;
    }
    for (uint32_t k = 0; k < 2; k++) {   // his animations' owner and values as Link's, without its listener (its sounds and effects are Link's)
        const uint32_t from = h.body + 0x3C + k * 0x20, to = m + 0x3C + k * 0x20;
        std::memcpy(g_mem + to, g_mem + from, 12);
        wr16(to + 0x14, rd16(from + 0x16));
        wr16(to + 0x16, 0xFFFF);
    }
    r.model = m;
    r.owner = h.player;
    r.handle = rd32(h.player + PHandle);
    r.body = h.body;
    r.shown = 2;   // (not known: shown or hidden by the first call)
    r.started[0] = r.started[1] = ~0u;
    std::fprintf(stderr, "[coop] a Link made (%u KB of his heap's %u)\n", (before - Largest(heap)) / 1024, before / 1024);
}
bool Layered(uint32_t a, const Layer& l) {   // an animation playing what came for it
    if (!Heap(a) || rd32(a + 0x0C) != 1) return false;
    const uint32_t on = rd32(a + 0x14);
    return Heap(on) && rd32(on) == l.index && F(on + 0x14) == l.length;
}
void SetFrame(uint32_t a, float frame) {
    const uint32_t on = rd32(a + 0x14);
    PutF(on + 8, frame); PutF(on + 12, frame); PutF(on + 16, 0.f);
    g_mem[on + 0x26] = 1;
}
void DrawLink(int slot, SlotRec& r, const Place& h, const State& s) {
    if (r.wait) r.wait--;
    if (!r.model) { if (!r.wait) Make(slot, r, h); if (!r.model) return; }
    if (s.flags & Merged) {   // a painting: his own model and what he holds out of sight
        BodyHide(r);
        for (int k = 0; k < 2; k++) HeldShow(r, k, false);
        DrawFlat(slot, r, h, s);
        return;
    }
    for (uint32_t v = 0; v < 2; v++) FlatShow(r, v, 0);
    if (s.flags & Unseen) { BodyHide(r); for (int k = 0; k < 2; k++) HeldShow(r, k, false); return; }
    const uint32_t m = r.model, heaps = rd32(kHeaps), was = Call(kSetHeap, heaps, r.heap);   // (what the game makes for him goes in his heap)
    bool began[2] = {}, stopped[2] = {};
    for (uint32_t k = 0; k < 2; k++) {
        const uint32_t e = m + 0x3C + k * 0x20;
        wr32(e + 0x1C, 0);
        const uint16_t want = s.anim[k], now = static_cast<uint16_t>(rd16(e + 0x16));
        wr16(e + 0x14, want);
        g_mem[e + 5] = g_mem[e + 6] = 0;
        if (want != now || r.started[k] != s.started[k]) {
            began[k] = true;
            if (Trace() && k == 0) std::fprintf(stderr, "[coop] drawn animation %u (start %u) for slot %d\n", want, s.started[k], slot);
            r.started[k] = s.started[k];
            wr32(e + 8, s.fade[k]);
            g_mem[e + 5] = want == now && want < kAnimations;
            g_mem[e + 6] = 1;
            stopped[k] = want == kNoAnimation && now != kNoAnimation;
        }
    }
    Call(kBodySelect, m);
    const uint32_t ta = rd32(m + 0x18), ts = Heap(ta) ? rd32(ta + 0x14) : 0;
    if (!r.tunic && Heap(ts)) {
        if (r.tunic_wait) r.tunic_wait--;
        else { r.tunic = TunicMake(slot, ts); r.tunic_wait = 30; }
    }
    const float frame = s.tunic;
    CallS(kBodyColor, m, 0, 0, 0, &frame, nullptr);

    const uint32_t anim[2] = {rd32(m + 0x4C), rd32(m + 0x6C)};
    bool ready[2];
    for (int k = 0; k < 2; k++) { ready[k] = !began[k] && Layered(anim[k], s.layer[k]); if (ready[k]) SetFrame(anim[k], s.layer[k].frame); }
    const uint32_t one = kWork + 0x80, pos = kWork + 0x90, zero = kWork + 0xA0;   // (scale 1, his place, a flag at 0)
    for (uint32_t i = 0; i < 3; i++) { PutF(one + i * 4, 1.f); PutF(pos + i * 4, s.pos[i]); }
    wr32(zero, 0);
    CallS(kBodyPlace, m, one, s.yaw, pos, nullptr, &zero);
    for (int k = 0; k < 2; k++) {   // an animation that stops fades in his time, not the game's 10 frames
        if (!stopped[k] || !s.fade[k] || s.fade[k] == 10 || !Heap(anim[k])) continue;
        const float step = 1.f / static_cast<float>(s.fade[k]);
        wr32(anim[k] + 0x78, s.fade[k]);
        PutF(anim[k] + 0x8C, step);
        PutF(anim[k] + 0x88, std::max(0.f, 1.f - step));
    }
    Call(kBodySword, m, s.sword, s.sword_shown);
    Call(kBodyShield, m, s.shield_shown, s.shield);
    Call(kBodyGloves, m, s.gloves);
    Call(kBodyBoots, m, s.boots);
    if (const uint32_t root = rd32(m + 0x10); Heap(root)) {   // the very transform his model had, jumps and falls in it
        std::memcpy(g_mem + root + 0x80, s.matrix, 48);
        std::memcpy(g_mem + root + 0x74, s.scale, 12);
        wr32(root + 0x164, rd32(root + 0x164) | 0x40000000u);
        for (int k = 0; k < 2; k++) {
            if (!Layered(anim[k], s.layer[k])) continue;
            const float made = F(rd32(anim[k] + 0x14) + 8);
            SetFrame(anim[k], s.layer[k].frame);
            if (ready[k] || made == s.layer[k].frame) continue;
            if (rd32(anim[k] + 0x78)) {   // (the placing stepped the fade already: not twice)
                const float fade = F(anim[k] + 0x88), step = F(anim[k] + 0x8C);
                if (step > 0.f && fade + step <= 1.05f) PutF(anim[k] + 0x88, std::min(1.f, fade + step));
            }
            Call(kAnimEval, anim[k], root, 0);
        }
    }
    // where he turns his head
    g_mem[m + 0xCA] = s.look;
    g_mem[m + 0xCD] = s.look && s.look_snap;
    if (s.look) {
        std::memcpy(g_mem + m + 0xD0, s.look_at, 12);
        std::memcpy(g_mem + m + 0x11C, s.look_pace, 8);
        wr32(m + 0x124, s.yaw);
        g_mem[m + 0xCB] = 1;
    }
    Call(kBodyCalc, m);
    if (r.shown != 1) { Call(kBodyShow, m, 1); r.shown = 1; }
    for (int k = 0; k < 2; k++) HeldDraw(r, k, h, s.held[k]);
    Call(kSetHeap, heaps, was);
}

// ---- the things in and from his hands ----
// The tools Link holds (Player +0x630: a wrapper each, its model at +4): its place, the model's name
struct Tool { uint8_t at; const char* name; };
constexpr Tool kTools[] = {{1, "RodFire"}, {2, "RodSand"}, {3, "RodIce"}, {4, "Bow"}, {5, "Arrow"}, {6, "Hammer"}, {7, "Tornado"}, {8, "Shooter"},
    {9, "Boomerang"}, {11, "Kandelaar"}, {12, "Net"}, {13, "Bottle"}, {14, "Bell"}, {15, "HintGlasses"}, {16, "FruitEscape"}, {17, "FruitStop"},
    {18, "FinR"}, {19, "FinL"}, {20, "Package"}, {21, "AppleRed"}, {22, "AppleGreen"}, {23, "Paper"}, {24, "Branch"}};
// The models that may be drawn for another player, by name (a message says which by its place here: only ever add at the end)
constexpr const char* kNames[] = {"", "RodFire", "RodSand", "RodIce", "Bow", "Arrow", "Hammer", "Tornado", "Shooter", "Boomerang", "Kandelaar", "Net",
    "Bottle", "Bell", "HintGlasses", "FruitEscape", "FruitStop", "FinR", "FinL", "Package", "AppleRed", "AppleGreen", "Paper", "Branch",
    "BombS", "BombR", "BombM", "IceS", "BombIce", "BombL", "LightArrow", "Hook", "Chain", "SandPillar", "SandPillarHalf", "LaveGround", "Icicle",
    "EfFlamePillar", "EfFlamePillarLv1", "EfFlamePillarLv2", "Ef_Tornado", "PotLight", "PotDark", "PotSkull", "PotShop", "PotMagic", "PotMagicS",
    "GrassLight", "LawnLight", "GrassDark", "LawnDark", "RockSLight", "RockLLight", "RockSDark", "RockLDark", "Kokko", "KokkoWhite", "KokkoBlack", "Honekko"};
constexpr int kNameCount = static_cast<int>(sizeof kNames / sizeof *kNames);
// Actors (their profile's number): what Link shoots, throws or makes, and what he may carry
enum : uint16_t { AArrow = 35, AHook = 39, ABoomerangA = 53, ABoomerangC = 55, AGrass = 57, AGrassDark = 58, APot = 43, ASkull = 44, ALawn = 319, ABomb = 110, AIceBlock = 56 };
bool Shot(uint16_t a) {
    switch (a) {
    case 25: case 27: case 28: case 29: case AArrow: case AHook: case 46: case 49: case ABoomerangA: case 54: case ABoomerangC: case AIceBlock: case ABomb: case 111: case 112: case 143: return true;
    default: return false;
    }
}
bool Carried(uint16_t a) {
    switch (a) {
    case 42: case APot: case ASkull: case AGrass: case AGrassDark: case 59: case 60: case 61: case 62: case 86: case 95: case 96: case 113: case 114: return true;
    default: return false;
    }
}
constexpr GameAddr kWorldMgr{0x00706E20u}, kProfiles{0x00727C28u}, kModelVtB{0x006DBB44u}, kModelVtC{0x006F7DF0u};
constexpr GameAddr kSoundStart{0x0019A014u}, kSoundPlay{0x0014DBF4u}, kHeapFree{0x0010CEE0u};
constexpr uint32_t kActorTable = 0x0003DBC0u, AProfile = 0x2D0, AHiding = 0x2D7, PCarry = 0x620;
bool Static(uint32_t p) { return p >= 0x00100000u && p < 0x007B0000u && !(p & 3); }
bool ModelOk(uint32_t m) { if (!Heap(m)) return false; const uint32_t v = rd32(m); return v == kModelVt || v == kModelVtB || v == kModelVtC; }
const char* ResourceName(uint32_t res) {   // a model resource's name in the game's memory, "" when it has none
    const uint32_t raw = Heap(res) ? rd32(res + 8) : 0, name = Heap(raw) ? rd32(raw + 0x84) : 0;
    return name >= 0x08000000u && name < 0x1F000000u && k_region_state(name) && k_region_state(name + 23) ? reinterpret_cast<const char*>(g_mem + name) : "";
}
int NameOf(uint32_t res) {
    const char* n = ResourceName(res);
    for (int i = 1; i < kNameCount; i++) if (!std::strncmp(n, kNames[i], 24)) return i;
    return 0;
}
int ActorKind(uint32_t actor) {
    const uint32_t p = rd32(actor + AProfile);
    return Static(p) || Heap(p) ? static_cast<int>(rd32(p + 8)) : -1;
}
void PutThing(Thing& t, uint32_t model) {   // where a model is
    const float* m = reinterpret_cast<const float*>(g_mem + model + 0x80);
    for (int i = 0, k = 0; i < 12; i++) {
        float v;
        std::memcpy(&v, m + i, 4);
        if (i % 4 == 3) t.pos[i / 4] = v;
        else t.turn[k++] = static_cast<int16_t>(std::lround(std::clamp(v, -15.9f, 15.9f) * 2048.f));
    }
    for (uint32_t i = 0; i < 3; i++) t.scale[i] = static_cast<int16_t>(std::lround(std::clamp(F(model + 0x74 + i * 4), 0.f, 31.f) * 1024.f));
    const uint32_t count = std::clamp(rd32(model + 0x5C), 1u, 8u);
    unsigned on = 0;
    for (uint32_t i = 0; i < count; i++) on |= MeshShown(model, i) ? 1u << i : 0u;
    t.meshes = on == (1u << count) - 1 ? 0 : static_cast<uint8_t>(on);
}
struct Mine { uint32_t actor, handle; uint16_t serial; bool own; uint32_t seen; };   // actors near Link already judged his or not
std::vector<Mine> mine_actors;
std::vector<uint32_t> carried;   // handles he has carried (thrown ones are still his)
uint16_t next_serial;
int FindThings(const Place& h, Thing* out) {
    static uint32_t scan;
    scan++;
    int n = 0;
    for (const Tool& tool : kTools) {
        const uint32_t w = rd32(h.player + PSword + tool.at * 4), m = Heap(w) ? rd32(w + 4) : 0;
        if (n == 6 || !Heap(m) || rd32(m) != kModelVt || g_mem[m + 0x30] != 1) continue;
        const int name = NameOf(rd32(m + 0x50));
        if (!name || std::strcmp(kNames[name], tool.name)) continue;
        Thing t{};
        t.tool = tool.at;
        t.name = static_cast<uint8_t>(name);
        PutThing(t, m);
        out[n++] = t;
    }
    const uint32_t wm = rd32(kWorldMgr);
    if (!Heap(wm) || !Heap(wm + kActorTable)) return n;
    const uint32_t table = rd32(wm + kActorTable), end = rd32(wm + kActorTable + 8), carry = rd32(h.player + PCarry);
    if (!Heap(table) || end <= table || end - table > 0x4000) return n;
    if (carry && std::find(carried.begin(), carried.end(), carry) == carried.end()) { carried.push_back(carry); if (carried.size() > 8) carried.erase(carried.begin()); }
    float at_link[3];
    std::memcpy(at_link, g_mem + h.player + PPos, 12);
    for (uint32_t p = table; p < end && n < kThings; p += 4) {
        const uint32_t a = rd32(p);
        if (!Heap(a)) continue;
        const int kind = ActorKind(a);
        if (kind < 25 || kind > 143 || (!Shot(static_cast<uint16_t>(kind)) && !Carried(static_cast<uint16_t>(kind)))) continue;
        const uint32_t handle = rd32(a + PHandle);
        if (!handle || g_mem[a + AHiding]) continue;
        auto it = std::find_if(mine_actors.begin(), mine_actors.end(), [&](const Mine& m) { return m.actor == a && m.handle == handle; });
        const bool held = std::find(carried.begin(), carried.end(), handle) != carried.end();
        if (it == mine_actors.end()) {   // new: his when it began beside him (enemies shoot and pots stand elsewhere)
            float from[3];
            std::memcpy(from, g_mem + a + 8, 12);
            const float dx = from[0] - at_link[0], dz = from[2] - at_link[2], d = dx * dx + dz * dz;
            const bool near = kind == AArrow || kind == AHook || (kind >= ABoomerangA && kind <= ABoomerangC) || kind == 143 ? d < 3.5f * 3.5f
                              : kind == ABomb ? g_mem[a + 0x6B4] == 0 : d < 14.f * 14.f;
            if (!++next_serial) next_serial = 1;
            mine_actors.push_back({a, handle, next_serial, Shot(static_cast<uint16_t>(kind)) && std::isfinite(d) && near, scan});
            it = mine_actors.end() - 1;
        }
        it->seen = scan;
        if (!it->own && !held) continue;
        if (kind == ABomb && g_mem[a + 0x500] > 5) continue;   // (gone off)
        const uint16_t serial = it->serial;
        uint32_t model = 0;
        int name = 0;
        for (uint32_t o = 0x400; o <= 0x640 && !name; o += 4) { const uint32_t m = rd32(a + o); if (ModelOk(m)) { model = m; name = NameOf(rd32(m + 0x50)); } }
        if (!name || g_mem[model + 0x30] != 1) continue;
        Thing t{};
        t.name = static_cast<uint8_t>(name);
        t.actor = static_cast<uint16_t>(kind);
        t.serial = serial;
        PutThing(t, model);
        out[n++] = t;
        if (kind == AHook) {   // its chain
            const uint32_t links = rd32(a + 0x52C);
            for (uint32_t i = 0; Heap(links) && i < 9 && n < kThings; i++) {
                const uint32_t m = rd32(links + i * 4);
                if (!ModelOk(m) || g_mem[m + 0x30] != 1 || std::strcmp(kNames[NameOf(rd32(m + 0x50))], "Chain")) continue;
                Thing c{};
                c.name = static_cast<uint8_t>(NameOf(rd32(m + 0x50)));
                c.actor = AHook;
                c.serial = static_cast<uint16_t>(0x8000u | i);
                PutThing(c, m);
                out[n++] = c;
            }
        }
    }
    mine_actors.erase(std::remove_if(mine_actors.begin(), mine_actors.end(), [&](const Mine& m) { return scan - m.seen > 30; }), mine_actors.end());
    return n;
}
void SendThings(const Place& h, const State& s, uint32_t frame) {
    static int empty = 99;   // (nothing more: said a few times, then no more messages)
    Things m;
    m.kind = KindThings;
    m.frame = frame;
    m.course = s.course;
    m.stage = s.stage;
    const int n = s.flags & Merged ? 0 : FindThings(h, m.thing);
    m.count = static_cast<uint8_t>(n);
    empty = n ? 0 : empty + 1;
    if (empty > 6) return;
    if (Trace()) {
        static std::string last;
        std::string now;
        for (int i = 0; i < n; i++) now += std::string(" ") + kNames[m.thing[i].name] + (m.thing[i].actor ? "*" : "");
        if (now != last) std::fprintf(stderr, "[coop] sent things:%s\n", now.empty() ? " none" : now.c_str());
        last = now;
    }
    CoopNet::Send(&m, kThingsHead + n * static_cast<int>(sizeof(Thing)));
}
std::deque<Things> things_came[CoopNet::kPlayers];
void ThingsCame(int p, const std::vector<uint8_t>& raw) {
    Things m{};
    if (raw.size() < static_cast<size_t>(kThingsHead) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.count > kThings || raw.size() != kThingsHead + m.count * sizeof(Thing)) return;
    for (int i = 0; i < m.count; i++) {
        Thing& t = m.thing[i];
        if (!t.name || t.name >= kNameCount || t.tool > 24 || !Floats(t.pos, 3, 1e6f)) return;
        if (t.tool ? t.actor != 0 : !Shot(t.actor) && !Carried(t.actor)) return;
    }
    auto& q = things_came[p];
    if (!q.empty() && static_cast<int32_t>(m.frame - q.back().frame) <= 0) { if (q.back().frame - m.frame > 600u) q.clear(); else return; }
    q.push_back(m);
    while (q.size() > 60) q.pop_front();
}
// The model resource of that name in this game, where a thing of that kind has it (0: not loaded here)
bool Named(uint32_t res, int name) {
    if (!Heap(res) || std::strncmp(ResourceName(res), kNames[name], 24)) return false;
    const uint32_t raw = rd32(res + 8);
    return g_mem[raw] == 0 || g_mem[raw] == 2;
}
uint32_t ToolResource(const Place& h, int at_, int name) {
    const uint32_t w = rd32(h.player + PSword + at_ * 4), m = Heap(w) ? rd32(w + 4) : 0;
    const uint32_t res = Heap(m) && rd32(m) == kModelVt ? rd32(m + 0x50) : 0;
    return Named(res, name) ? res : 0;
}
uint32_t ProfileResource(int kind, int name) {   // among the models the game loaded for a kind of actor
    const uint32_t p = rd32(kProfiles + static_cast<uint32_t>(kind) * 4);
    if (!Static(p) || rd32(p + 8) != static_cast<uint32_t>(kind)) return 0;
    for (uint32_t g = 0; g < 8; g++) {
        const uint32_t group = rd32(p + 0x1C8 + g * 4);
        if (!Heap(group) || !Heap(group + 0xD0)) continue;
        const uint32_t count = rd32(group + 0xC8), table = rd32(group + 0xD0);
        if (!Heap(table) || count > 8) continue;
        for (uint32_t i = 0; i < count; i++) if (Named(rd32(table + i * 4), name)) return rd32(table + i * 4);
    }
    return 0;
}
uint32_t Resource(const Place& h, const Thing& t) {
    struct Known { uint32_t owner, res; int name, actor, tool; };
    static std::vector<Known> known;   // (found in this area already; looked at again each time: Named)
    for (auto it = known.begin(); it != known.end();) {
        if (it->owner != h.player) { it = known.erase(it); continue; }
        if (it->name == t.name && it->actor == t.actor && it->tool == t.tool) { if (Named(it->res, t.name)) return it->res; it = known.erase(it); continue; }
        ++it;
    }
    uint32_t res = 0;
    if (t.tool) res = ToolResource(h, t.tool, t.name);
    else if (t.actor == AArrow) res = ToolResource(h, 5, t.name);
    else if (t.actor >= ABoomerangA && t.actor <= ABoomerangC) res = ToolResource(h, 9, t.name);
    else if (t.actor == AHook) {   // (in the hookshot's own archive, beside its model)
        const uint32_t w = rd32(h.player + PSword + 8 * 4), m = Heap(w) ? rd32(w + 4) : 0, shooter = Heap(m) ? rd32(m + 0x50) : 0;
        for (uint32_t i = 0; Heap(shooter) && !res && i < 16; i++)
            if (rd32(shooter - 0x40 + i * 4) == shooter) for (uint32_t k = 1; k < 4 && !res; k++) { const uint32_t c = rd32(shooter - 0x40 + (i + k) * 4); if (Named(c, t.name)) res = c; }
    }
    if (!res && !t.tool) res = ProfileResource(t.actor, t.name);
    for (const int other : {static_cast<int>(APot), static_cast<int>(ASkull), static_cast<int>(AIceBlock), static_cast<int>(ALawn)})
        if (!res && !t.tool && (Carried(t.actor) || t.actor == 111)) res = ProfileResource(other, t.name);
    if (!res && !t.tool) {   // from one standing in the area
        const uint32_t wm = rd32(kWorldMgr), table = Heap(wm) ? rd32(wm + kActorTable) : 0, end = table ? rd32(wm + kActorTable + 8) : 0;
        for (uint32_t p = table; Heap(table) && p < end && end - table <= 0x4000 && !res; p += 4) {
            const uint32_t a = rd32(p);
            if (!Heap(a) || ActorKind(a) != t.actor) continue;
            for (uint32_t o = 0x400; o <= 0x640 && !res; o += 4) { const uint32_t m = rd32(a + o); if (ModelOk(m) && Named(rd32(m + 0x50), t.name)) res = rd32(m + 0x50); }
        }
    }
    if (res) known.push_back({h.player, res, t.name, t.actor, t.tool});
    return res;
}
void RowShow(RowRec& r, uint32_t meshes) {   // meshes: which parts show (0: hidden)
    if (!r.model || (meshes ? r.shown && r.meshes == meshes : !r.shown)) return;
    for (uint32_t i = 0; i < r.count; i++) Call(kModelMesh, r.model, meshes >> i & 1, i);
    if (!meshes || !r.shown) Call(kModelList, r.model, meshes != 0, 0);
    if (!meshes) wr32(r.model + 0x134, 0);
    r.shown = meshes != 0;
    r.meshes = meshes;
}
void ThingsHide(int slot) {
    for (int i = 0; i < kRows; i++) { RowRec r = Row(slot, i); if (r.model && r.shown) { RowShow(r, 0); SetRow(slot, i, r); } }
}
void DrawThings(int slot, SlotRec& s, const Place& h, int player, double play) {
    auto& q = things_came[player];
    while (q.size() > 1 && q[1].frame <= play) q.pop_front();
    bool used[kRows] = {};
    if (s.things_wait) s.things_wait--;
    const Things* a = q.empty() ? nullptr : &q.front();
    if (a && (a->course != h.course || a->stage != h.stage || (a->frame > play + 2 && q.size() == 1) || play - a->frame > 60.0)) a = nullptr;
    const Things* b = a && q.size() > 1 && q[1].course == a->course && q[1].stage == a->stage ? &q[1] : nullptr;
    const float t = b && b->frame > a->frame ? std::clamp(static_cast<float>((play - a->frame) / (b->frame - a->frame)), 0.f, 1.f) : 0.f;
    const uint32_t heaps = rd32(kHeaps), was = Call(kSetHeap, heaps, s.heap);
    for (int n = 0; a && n < a->count; n++) {
        const Thing& x = a->thing[n];
        const uint32_t res = Resource(h, x);
        if (!res) {
            static std::vector<int> told;
            if (std::find(told.begin(), told.end(), x.name) == told.end() && told.size() < 20) { told.push_back(x.name); std::fprintf(stderr, "[coop] %s is not loaded in this area here: another player's is not drawn\n", kNames[x.name]); }
            continue;
        }
        const uint32_t key = static_cast<uint32_t>(x.tool) << 24 | static_cast<uint32_t>(x.name) << 16 | x.actor;
        int at_ = -1, empty = -1, spare = -1;
        for (int i = 0; i < kRows && at_ < 0; i++) {
            const RowRec r = Row(slot, i);
            if (!r.model) { if (empty < 0) empty = i; }
            else if (!used[i] && r.key == key && r.resource == res) at_ = i;
            else if (!used[i]) spare = i;
        }
        if (at_ < 0) {
            if (s.things_wait) continue;
            if (empty < 0 && spare >= 0) {   // no place left: a model not used now goes
                RowRec r = Row(slot, spare);
                RowShow(r, 0);
                Call(kModelEnd, r.model);
                Scrub(r.model);
                Call(kHeapFree, s.heap, r.model);
                SetRow(slot, spare, RowRec());
                empty = spare;
            }
            if (empty < 0) continue;
            RowRec r{};
            r.model = HeldMake(0, res, s.heap);
            if (!r.model) { s.things_wait = 120; if (s.fails++ < 5) std::fprintf(stderr, "[coop] %s could not be made (%u KB left)\n", kNames[x.name], Largest(s.heap) / 1024); continue; }
            r.key = key;
            r.resource = res;
            r.count = std::clamp(rd32(r.model + 0x5C), 1u, 8u);
            SetRow(slot, empty, r);
            at_ = empty;
            if (Trace()) std::fprintf(stderr, "[coop] %s made for slot %d (%u KB left)\n", kNames[x.name], slot, Largest(s.heap) / 1024);
        }
        used[at_] = true;
        RowRec r = Row(slot, at_);
        const Thing* y = nullptr;   // the same one in the next message: on the way to it
        for (int i = 0; b && i < b->count && !y; i++) {
            const Thing& c = b->thing[i];
            if (c.tool != x.tool || c.name != x.name || c.actor != x.actor || c.serial != x.serial) continue;
            const float dx = c.pos[0] - x.pos[0], dy = c.pos[1] - x.pos[1], dz = c.pos[2] - x.pos[2];
            if (dx * dx + dy * dy + dz * dz < 25.f) y = &c;
        }
        for (uint32_t i = 0, k = 0; i < 12; i++) {
            const bool place = i % 4 == 3;
            float v = place ? x.pos[i / 4] : x.turn[k] / 2048.f;
            if (y) v += ((place ? y->pos[i / 4] : y->turn[k] / 2048.f) - v) * t;
            if (!place) k++;
            PutF(r.model + 0x80 + i * 4, v);
        }
        for (uint32_t i = 0; i < 3; i++) PutF(r.model + 0x74 + i * 4, x.scale[i] / 1024.f);
        wr32(r.model + 0x164, rd32(r.model + 0x164) | 0x40000000u);
        PutF(r.model + 0x134, 1.f);
        Call(kModelCalc, r.model);
        RowShow(r, x.meshes ? x.meshes & ((1u << r.count) - 1) : (1u << r.count) - 1);
        SetRow(slot, at_, r);
    }
    for (int i = 0; i < kRows; i++) { if (used[i]) continue; RowRec r = Row(slot, i); if (r.model && r.shown) { RowShow(r, 0); SetRow(slot, i, r); } }
    Call(kSetHeap, heaps, was);
}

// ---- the sounds Link and his things make ----
// Caught as the game starts one at a place (kSoundStart: the sound's object, its actor's handle at +0x38, its place at +0x14's +0x6C;
// its name), told by name, and played there in the others' games as his pose reaches that frame. Each is said in a few
// messages, numbered, so a lost one does not lose it. Not the ones that are this player's alone (menus, music, pickups).
struct Heard { uint16_t id; uint32_t frame; float pos[3]; std::string name; int said = 0; };
std::deque<Heard> sounds_mine, sounds_came[CoopNet::kPlayers];
uint16_t sound_id, sound_last[CoopNet::kPlayers];
bool sound_known[CoopNet::kPlayers], replaying = false;
bool SoundOk(const std::string& n) {
    if (n.size() < 4 || n.size() > 48 || n.compare(0, 3, "SE_")) return false;
    for (const char c : n) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    for (const char* p : {"SE_SYS_", "SE_UI_", "SE_MENU_", "SE_MSG_", "SE_BGM_", "SE_HEART_ALERT", "SE_PL_HEART_ALERT", "SE_LOW_HP", "SE_RUPEE_", "SE_GET_",
                          "SE_ITEM_GET", "SE_EVENT_", "SE_MAP_", "SE_CAMERA_", "SE_PAUSE_", "SE_TEXT_"}) if (!n.compare(0, std::strlen(p), p)) return false;
    return true;
}
uint32_t ActorOf(uint32_t handle) {
    const uint32_t wm = rd32(kWorldMgr), table = Heap(wm) && Heap(wm + kActorTable) ? rd32(wm + kActorTable) : 0;
    const uint32_t a = table + (handle >> 22) * 4;
    if (!handle || !Heap(table) || a >= rd32(wm + kActorTable + 8)) return 0;
    const uint32_t actor = rd32(a);
    return Heap(actor) && rd32(actor + PHandle) == handle ? actor : 0;
}
void SoundHook(CPU* c) {
    if (replaying || !CoopNet::OthersHere()) return;
    const uint32_t sound = c->r[0], str = c->r[1];
    if (!Heap(sound) || (str & 3) || !Readable(str)) return;
    const uint32_t actor = ActorOf(rd32(sound + 0x38)), text = rd32(str + 4);
    const Place h = Here();
    if (!actor || !h.ok || !Readable(text) || !Readable(text + 48)) return;
    if (actor != h.player) {
        const auto it = std::find_if(mine_actors.begin(), mine_actors.end(), [&](const Mine& m) { return m.actor == actor && m.own; });
        if (it == mine_actors.end() && std::find(carried.begin(), carried.end(), rd32(actor + PHandle)) == carried.end()) return;
    }
    const char* t = reinterpret_cast<const char*>(g_mem + text);
    Heard e;
    e.name.assign(t, strnlen(t, 49));
    if (!SoundOk(e.name)) return;
    const uint32_t in = rd32(sound + 0x14);
    std::memcpy(e.pos, g_mem + (Heap(in) ? in + 0x6C : actor + PPos), 12);
    if (!Floats(e.pos, 3, 1e6f)) return;
    e.id = ++sound_id;
    e.frame = frame_no.load(std::memory_order_relaxed);
    if (Trace()) std::fprintf(stderr, "[coop] sent sound %s (%u)\n", e.name.c_str(), e.id);
    sounds_mine.push_back(e);
    while (sounds_mine.size() > 16) sounds_mine.pop_front();
}
void SendSounds(const Place& h, uint32_t frame) {
    while (!sounds_mine.empty() && (sounds_mine.front().said >= 4 || frame - sounds_mine.front().frame > 60)) sounds_mine.pop_front();
    if (sounds_mine.empty()) return;
    std::vector<uint8_t> m{KindSounds, static_cast<uint8_t>(h.course), static_cast<uint8_t>(h.stage), 0};
    const auto put = [&](const void* d, size_t n) { const auto* p = static_cast<const uint8_t*>(d); m.insert(m.end(), p, p + n); };
    for (Heard& e : sounds_mine) {
        if (m.size() + 19 + e.name.size() > 1000) break;
        put(&e.id, 2); put(&e.frame, 4); put(e.pos, 12);
        m.push_back(static_cast<uint8_t>(e.name.size()));
        put(e.name.data(), e.name.size());
        m[3]++;
        e.said++;
    }
    CoopNet::Send(m.data(), static_cast<int>(m.size()));
}
void SoundsCame(int p, const std::vector<uint8_t>& m) {
    if (m.size() < 4) return;
    size_t o = 4;
    for (int i = 0; i < m[3]; i++) {
        Heard e;
        if (o + 19 > m.size()) return;
        std::memcpy(&e.id, &m[o], 2); std::memcpy(&e.frame, &m[o + 2], 4); std::memcpy(e.pos, &m[o + 6], 12);
        const size_t n = m[o + 18];
        if (o + 19 + n > m.size()) return;
        e.name.assign(reinterpret_cast<const char*>(&m[o + 19]), n);
        o += 19 + n;
        if (sound_known[p] && static_cast<int16_t>(e.id - sound_last[p]) <= 0 && static_cast<int16_t>(e.id - sound_last[p]) > -200) continue;   // (had)
        sound_known[p] = true;
        sound_last[p] = e.id;
        if (!SoundOk(e.name) || !Floats(e.pos, 3, 1e6f)) continue;
        e.said = m[1] << 8 | m[2];   // (the area it was in)
        sounds_came[p].push_back(e);
        while (sounds_came[p].size() > 24) sounds_came[p].pop_front();
    }
}
void PlaySounds(const Place& h, int p, double play) {
    auto& q = sounds_came[p];
    for (int n = 0; !q.empty() && n < 6; n++) {
        const Heard& e = q.front();
        if (e.frame > play + .5 && e.frame - play < 60.0) break;
        if (e.said == (h.course << 8 | static_cast<int>(h.stage & 255)) && play - e.frame < 30.0) {
            const uint32_t s = kWork + 0x140, pos = kWork + 0x150, text = kWork + 0x160;
            wr32(s, kSafeStringVt);
            wr32(s + 4, text);
            std::memcpy(g_mem + pos, e.pos, 12);
            std::memcpy(g_mem + text, e.name.c_str(), e.name.size() + 1);
            replaying = true;
            Call(kSoundPlay, h.player, s, pos, 0);
            replaying = false;
            if (Trace()) std::fprintf(stderr, "[coop] played sound %s (%u)\n", e.name.c_str(), e.id);
        }
        q.pop_front();
    }
}

// PWR_COOP_WALL=1 (a look at how the game keeps a merged Link): his place, the controller and the wall object's words as they change
void WallLook(const Place& h) {
    static const bool on = std::getenv("PWR_COOP_WALL") != nullptr;
    static uint32_t n;
    static const bool always = on && *std::getenv("PWR_COOP_WALL") == '2';
    if (!on || (!always && g_mem[h.player + 0x6BC] != 1) || n++ % 40) return;
    const uint32_t ctl = rd32(h.player + 0x604), wall = Heap(ctl) ? rd32(ctl + 0x28) : 0;
    std::fprintf(stderr, "[wall] link at %.3f %.3f %.3f yaw %08x, controller %08x, wall %08x\n", F(h.player + PPos), F(h.player + PPos + 4), F(h.player + PPos + 8), rd32(h.player + PYaw), ctl, wall);
    const auto dump = [](const char* what, uint32_t a, uint32_t words) {
        for (uint32_t i = 0; i < words; i += 8) {
            std::fprintf(stderr, "[wall] %s +%03x:", what, i * 4);
            for (uint32_t k = i; k < i + 8 && k < words; k++) { const uint32_t v = rd32(a + k * 4); const float f = F(a + k * 4); if (std::isfinite(f) && std::fabs(f) > 1e-4f && std::fabs(f) < 1e5f) std::fprintf(stderr, " %.4f", f); else std::fprintf(stderr, " %08x", v); }
            std::fputc('\n', stderr);
        }
    };
    if (!Heap(wall)) return;
    dump("wall", wall, 48);
    const uint32_t variant = rd32(wall + 0x24), flat = variant < 2 ? rd32(wall + 0x28 + variant * 0x28) : 0, fresco = rd32(wall + 8);
    if (ModelOk(flat)) { std::fprintf(stderr, "[wall] flat model %08x: %s, shown %u, %u parts\n", flat, ResourceName(rd32(flat + 0x50)), g_mem[flat + 0x30], rd32(flat + 0x5C)); dump("flat", flat + 0x74, 16); }
    if (Heap(fresco) && !always) dump("surface", fresco, 96);
    for (uint32_t v = 0; v < 2; v++) for (uint32_t k = 0; k < 3; k++) {
        const uint32_t a = rd32(wall + 0x2C + v * 0x28 + k * 4);
        if (!Heap(a)) continue;
        char what[16];
        std::snprintf(what, sizeof what, "anim%u.%u", v, k);
        dump(what, a, 40);
        const uint32_t act = rd32(a + 0x14);
        if (Heap(act)) { dump("  active", act, 12); const uint32_t res = rd32(act + 4); if (Heap(res)) { dump("  resource", res, 8); const uint32_t raw = rd32(res), name = Heap(raw) ? rd32(raw) : 0; if (Readable(name)) std::fprintf(stderr, "[wall]   named %.24s\n", reinterpret_cast<const char*>(g_mem + name)); } }
        for (const uint32_t o : {0x00u, 0x04u, 0x08u, 0x10u, 0x18u, 0x1Cu}) { const uint32_t t = rd32(a + o); if (Heap(t)) { std::fprintf(stderr, "[wall]   list at +%02x:", o); for (uint32_t i = 0; i < 14; i++) { const uint32_t e = rd32(t + i * 4), raw = Heap(e) ? rd32(e) : 0, name = Heap(raw) ? rd32(raw) : 0; std::fprintf(stderr, " %08x%s%.16s", e, Readable(name) && std::isalpha(g_mem[name]) ? "=" : "", Readable(name) && std::isalpha(g_mem[name]) ? reinterpret_cast<const char*>(g_mem + name) : ""); } std::fputc('\n', stderr); } }
    }
}

// ---- for the screen (the overlay's thread) ----
struct Seen { bool here = false, in_play = false, merged = false, paused = false; int course = 0; uint32_t stage = 0; float pos[3]{}; int health = 0, most = 0; unsigned color = 0; };
std::mutex seen_lock;
Seen seen[CoopNet::kPlayers];
Place seen_place;                // this player's, as last drawn

std::atomic<double> hook_at{0.0};   // when the game last updated Link
State last_sent{};                  // (sent_lock)
std::mutex sent_lock;
bool installed = false;

unsigned TunicColor(const State& s) {   // for his name
    constexpr unsigned own[3] = {0x1F8A1C, 0x1A5FE0, 0xD3203C};
    return s.body_color ? s.body_color & 0xFFFFFF : own[s.tunic];
}

void CalcHook(CPU*) { frame_no.fetch_add(1, std::memory_order_relaxed); }
void UpdateHook(CPU* c) {
    const bool on = CoopNet::Active();
    if (!on && !AnyBlock() && !Share::On()) return;
    const uint32_t frame = frame_no.load(std::memory_order_relaxed);
    static uint32_t done = ~0u;
    const Place h = Here();
    if (done == frame || !h.ok || c->r[0] != h.player) return;   // (once a frame)
    done = frame;
    at = *c;
    hook_at.store(Now(), std::memory_order_relaxed);
    WallLook(h);
    {
        const CoopNet::Status st = CoopNet::GetStatus();
        if (!h.pending) Share::Frame({h.player, h.course, h.stage}, on && st.phase == CoopNet::InRoom, st.self, frame);
    }
    if (on) {
        State s{};
        if (Capture(h, s)) {
            s.kind = KindState;
            s.frame = frame;
            std::lock_guard<std::mutex> g(sent_lock);
            last_sent = s;
            if (frame & 1) {
                CoopNet::Send(&s, sizeof s);
                SendThings(h, s, frame);
                SendSounds(h, frame);
            }
        }
    }
    if (!MakeBlock()) return;
    const double began = Now();
    static double busy;
    static int frames;
    const CoopNet::Status st = CoopNet::GetStatus();
    const bool room = on && st.phase == CoopNet::InRoom;
    bool used[kSlots] = {};
    Seen now[CoopNet::kPlayers];
    static double told;
    const bool tell = Trace() && Now() - told >= 1.0;
    if (tell) {
        told = Now();
        if (frames) std::fprintf(stderr, "[coop] the others took %.0f us a frame\n", busy / frames * 1e6);
        busy = frames = 0;
    }
    for (int p = 0; p < CoopNet::kPlayers; p++) {
        Remote& o = remotes[p];
        if (!room || p == st.self || !st.players[p].here) { o.Clear(); things_came[p].clear(); sounds_came[p].clear(); Share::Gone(p); Foes::Gone(p); continue; }
        std::vector<uint8_t> raw;
        while (CoopNet::Take(p, raw)) {
            State s;
            if (raw.empty()) continue;
            if (raw[0] == KindThings) { ThingsCame(p, raw); continue; }
            if (raw[0] == KindSounds) { SoundsCame(p, raw); continue; }
            if (raw[0] >= Foes::KindPoses) { if (Share::With(p) == 1) Foes::Came(p, raw); continue; }
            if (raw[0] >= Share::KindFlags) { Share::Came(p, raw); continue; }
            if (raw[0] != KindState || raw.size() != sizeof s) continue;
            std::memcpy(&s, raw.data(), sizeof s);
            if (Sane(s)) o.Came(s, frame);
        }
        const bool any = o.Advance(frame);
        now[p].here = true;
        if (!any) continue;
        const State& s = o.now;
        now[p].in_play = s.flags & InPlay; now[p].merged = s.flags & Merged; now[p].paused = s.flags & Paused;
        now[p].course = s.course; now[p].stage = s.stage; now[p].health = s.health; now[p].most = s.health_max; now[p].color = TunicColor(s);
        std::memcpy(now[p].pos, s.pos, 12);
        const int i = SlotOf(p, st.self);
        P::coop_tunic[i] = s.body_color;
        P::coop_cap[i] = s.cap_color;
        const bool draw = (s.flags & InPlay) && s.course == h.course && s.stage == h.stage && !h.pending;
        if (tell) std::fprintf(stderr, "[coop] %s: frame %u (shown %.1f, %.1f behind), area %d/%u, at %.2f %.2f %.2f, animations %u %u, flags %u%s\n", st.players[p].name.c_str(),
                               o.came.back().frame, o.play, o.slack, s.course, s.stage, s.pos[0], s.pos[1], s.pos[2], s.anim[0], s.anim[1], s.flags, draw ? ", drawn" : "");
        if (!draw || i < 0 || i >= kSlots) continue;
        used[i] = true;
        SlotRec r = Rec(i);
        if (r.heap && !Beside(r, h)) End(i, r);
        DrawLink(i, r, h, s);
        if (r.heap) DrawThings(i, r, h, p, o.play);
        PlaySounds(h, p, o.play);
        SetRec(i, r);
    }
    for (int i = 0; i < kSlots; i++) {
        if (used[i]) continue;
        SlotRec r = Rec(i);
        if (!r.heap) continue;
        if (!room || h.pending || !Beside(r, h)) End(i, r);   // (nobody to draw him for, or his area is going)
        else Hide(i, r);
        SetRec(i, r);
    }
    {   // the enemies, with those in this area who share progress
        Foes::Other near_[CoopNet::kPlayers];
        for (int p = 0; p < CoopNet::kPlayers; p++) {
            near_[p].here = now[p].here && now[p].in_play && !now[p].paused && now[p].course == h.course && now[p].stage == h.stage && Share::With(p) == 1;
            std::memcpy(near_[p].pos, now[p].pos, 12);
        }
        float me[3];
        std::memcpy(me, g_mem + h.player + PPos, 12);
        if (!h.pending) Foes::Frame({h.player, h.course, h.stage}, room && Share::On() && P::coop_enemies, st.self, me, g_mem[h.player + PHealth] != 0, near_, frame);
    }
    busy += Now() - began;
    frames++;
    std::lock_guard<std::mutex> g(seen_lock);
    for (int p = 0; p < CoopNet::kPlayers; p++) seen[p] = now[p];
    seen_place = h;
}

}  // namespace

// neighbours.cpp, at the start of each of the game's frames, on its thread: the others' Links go before the area they are drawn in does
// (a scene change under way), or with the Link they were made beside
extern "C" void albw_coop_frame(CPU* c) {
    if (!installed || !BlockThere()) return;
    const Place h = Here();
    for (int i = 0; i < kSlots; i++) {
        SlotRec r = Rec(i);
        if (!r.heap || (h.ok && !h.pending && Beside(r, h))) continue;
        at = *c;
        End(i, r);
        SetRec(i, r);
    }
}

// main.c, each of its ticks: the room asked for by the test switches; and while the game does not update Link (a menu, a
// loading, the title), what the others are told
extern "C" void albw_coop_tick(void) {
    static bool first = true;
    static double start, said;
    const double now = Now();
    if (first) {
        first = false;
        start = now;
        const char *host = std::getenv("PWR_COOP_HOST"), *join = std::getenv("PWR_COOP_JOIN"), *file = std::getenv("PWR_COOP_JOIN_FILE");
        if (file && !*file) file = nullptr;
        if (host && !*host) host = nullptr;   // (a test script's empty switch: off)
        if (host || join || file) {
            CoopNet::Settings s;
            if (const char* e = std::getenv("PWR_COOP_MODE")) s.mode = std::atoi(e);
            if (const char* e = std::getenv("PWR_COOP_NAME")) s.name = e;
            char b[64] = "";
            for (int i = 0; file && i < 600 && !b[0]; i++) {   // (written by the copy that hosts)
                if (std::FILE* f = std::fopen(file, "r")) { if (!std::fgets(b, sizeof b, f)) b[0] = 0; std::fclose(f); }
                if (!b[0]) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (std::getenv("PWR_COOP_PUBLIC")) s.listed = true;
            if (host) CoopNet::Host(s);
            else if (std::getenv("PWR_COOP_ANY")) CoopNet::JoinAny(s);
            else CoopNet::Join(s, file ? b : join);
        }
    }
    if (!CoopNet::Active() || now - hook_at.load(std::memory_order_relaxed) < .25 || now - said < .5) return;
    said = now;
    const Place h = Here();
    std::lock_guard<std::mutex> g(sent_lock);
    State s = last_sent;
    s.kind = KindState;
    if (!s.frame) s.frame = 1;
    if (h.ok && !h.pending && (s.flags & InPlay) && s.course == h.course && s.stage == h.stage) s.flags |= Paused;
    else s.flags = 0;
    CoopNet::Send(&s, sizeof s);
}

extern "C" void albw_coop_install(void) {
    for (const uint32_t pc : kRoutines)
        if (!pc || !rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where online co-op expects it (%06X): the others' Links can't be drawn\n", pc); return; }
    installed = rt_add_call_hook(kPlayerCalc, CalcHook) && rt_add_call_hook(kUpdateModel, UpdateHook);
    if (installed && rt_has_code(kSoundStart) && rt_has_code(kSoundPlay)) rt_add_call_hook(kSoundStart, SoundHook);
    else std::fprintf(stderr, "[coop] the others' sounds are left out\n");
    if (!installed) std::fprintf(stderr, "[coop] no hook left: the others' Links can't be drawn\n");
    else { Share::Install(); Foes::Install(); }
}
extern "C" void albw_coop_stop(void) { CoopNet::Shutdown(); }
uint32_t Coop::CallGame(uint32_t pc, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { return Call(pc, a0, a1, a2, a3); }

// tunic_colors.cpp: whose tunic a texture in this file's block is (1 to 3; 0: not there)
extern "C" int albw_coop_tunic(uint32_t va) {
    return va >= kTunics && va < kTunics + kSlots * kTunicSize ? static_cast<int>((va - kTunics) / kTunicSize) + 1 : 0;
}

// ---- for the overlay ----
namespace Coop {
std::vector<Tag> Tags(float width, float height) {
    std::vector<Tag> out;
    if (!CoopNet::OthersHere() || albw_crossing_now() || Now() - hook_at.load(std::memory_order_relaxed) > 1.0) return out;
    float m[12], cot = 0.f, top[4], panel[4];
    if (!albw_camera_view(m, &cot) || cot <= 0.f) return out;
    albw_single_layout(width, height, top, panel);
    const CoopNet::Status st = CoopNet::GetStatus();
    std::lock_guard<std::mutex> g(seen_lock);
    for (int p = 0; p < CoopNet::kPlayers; p++) {
        const Seen& s = seen[p];
        if (!s.here || !s.in_play || !st.players[p].here || s.course != seen_place.course || s.stage != seen_place.stage || seen_place.pending) continue;
        const float d[3] = {s.pos[0] - m[3], s.pos[1] + (s.merged ? 2.2f : 1.2f) - m[7], s.pos[2] - (s.merged ? 1.1f : 1.f) - m[11]};   // (past his head up the view: the camera looks down, 20 degrees off straight)
        const float x = d[0] * m[0] + d[1] * m[4] + d[2] * m[8], y = d[0] * m[1] + d[1] * m[5] + d[2] * m[9], z = -(d[0] * m[2] + d[1] * m[6] + d[2] * m[10]);
        Tag t;
        t.name = st.players[p].name;
        t.color = s.color;
        t.paused = s.paused;
        const float fx = cot * x / std::max(std::fabs(z), .01f) / P::NativeAspect * P::ViewScale(), fy = cot * y / std::max(std::fabs(z), .01f) * P::ViewScaleV();
        t.x = top[0] + top[2] * (.5f + .5f * fx);
        t.y = top[1] + top[3] * (.5f - .5f * fy);
        t.on_screen = z > 0.f && std::fabs(fx) < 1.f && fy < .98f && fy > -1.1f;
        if (!t.on_screen) {   // toward him, at the view's edge
            const float sx = z > 0.f ? fx : -fx, sy = z > 0.f ? fy : -fy, k = 1.f / std::max({std::fabs(sx), std::fabs(sy), .01f});
            t.dx = sx; t.dy = -sy;
            t.x = top[0] + top[2] * (.5f + .46f * sx * k);
            t.y = top[1] + top[3] * (.5f - .42f * sy * k);
        }
        out.push_back(t);
    }
    return out;
}
Where WhereIs(int player) {
    Where w;
    if (player < 0 || player >= CoopNet::kPlayers) return w;
    std::lock_guard<std::mutex> g(seen_lock);
    const Seen& s = seen[player];
    w.in_play = s.here && s.in_play;
    w.course = s.course;
    w.stage = static_cast<int>(s.stage);
    w.same_area = w.in_play && s.course == seen_place.course && s.stage == seen_place.stage;
    w.health = s.health;
    w.health_max = s.most;
    return w;
}
}  // namespace Coop
