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
// models belong to. Nothing of another player's touches this game: no collision, no hits, no sounds.
//
// PWR_COOP_HOST=1, PWR_COOP_JOIN=<code or address>, PWR_COOP_JOIN_FILE=<path with the code>, PWR_COOP_MODE=0|1|2,
// PWR_COOP_NAME=<name>: in a room from the start (tests); PWR_COOP_LOG=1: what is sent and drawn, each second.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "coop.h"
#include "coop_net.h"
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
enum : uint8_t { InPlay = 1, Merged = 2, Paused = 4 };
struct State {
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
};
#pragma pack(pop)
static_assert(sizeof(State) <= CoopNet::kStateMax, "a state too large for a message");

bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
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
constexpr uint32_t kBlock = 0x18200000u, kBlockSize = 0x00200000u, kMagic = 0x32504F43u;   // "COP2"
constexpr int kSlots = CoopNet::kPlayers - 1;
struct SlotRec {                 // a drawn Link, in the block
    uint32_t heap, model, owner, handle, body, shown;  // his heap, his model; the Link it was made beside; on screen
    uint32_t started[2];                               // the animation starts applied
    uint32_t held[2], held_variant[2], held_shown[2];
    uint32_t tunic, tunic_wait;                        // his tunic's textures made; frames until they are tried again
    uint32_t wait, fails;                              // frames until a model that could not be made is tried again
};
constexpr uint32_t kRecs = kBlock + 0x40, kRecSize = 0x80, kWork = kBlock + 0x400, kTunics = kBlock + 0x1000, kTunicSize = 0x21000u,
                   kHeapsAt = kBlock + 0x80000u, kHeapSize = 0x80000u;
static_assert(sizeof(SlotRec) <= kRecSize && kSlots * kRecSize + 0x40 <= 0x400 && 0x1000 + kSlots * kTunicSize <= 0x80000 &&
              0x80000 + kSlots * kHeapSize <= kBlockSize, "the block's layout");
SlotRec Rec(int i) { SlotRec r; std::memcpy(&r, g_mem + kRecs + i * kRecSize, sizeof r); return r; }
void SetRec(int i, const SlotRec& r) { std::memcpy(g_mem + kRecs + i * kRecSize, &r, sizeof r); }
bool BlockThere() { return k_region_state(kBlock) != 0 && rd32(kBlock) == kMagic; }
bool MakeBlock() {
    static int free_ = -1;
    if (BlockThere()) return true;
    if (free_ < 0) {
        uint32_t base[256], size[256], state[256];
        const int n = k_region_list(base, size, state, 256);
        free_ = 1;
        for (int i = 0; i < n; i++) if (base[i] < kBlock + kBlockSize && base[i] + size[i] > kBlock) free_ = 0;
        if (!free_) std::fprintf(stderr, "[coop] the game has memory where the others' Links would go: they can't be drawn\n");
    }
    if (!free_) return false;
    if (k_region_state(kBlock) == 0) k_add_region(kBlock, kBlockSize, 3, 7);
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
struct Track { bool known = false; uint16_t anim = kNoAnimation; float frame = 0, weight = 0; uint8_t started = 0; };
Track tracks[2];
bool Capture(const Place& h, State& s) {
    const uint32_t p = h.player, body = h.body, root = rd32(body + 0x10);
    if (!Heap(root)) return false;
    s.flags = InPlay;
    const float speed = F(p + 0x5B0);
    if (speed >= 0.f && speed < 1.f && g_mem[p + 0x6BC] == 1) s.flags |= Merged;
    s.course = static_cast<uint8_t>(h.course);
    s.stage = h.stage;
    s.health = g_mem[p + PHealth];
    s.health_max = g_mem[p + PHealth + 1];
    std::memcpy(s.pos, g_mem + p + PPos, 12);
    s.yaw = rd32(p + PYaw);
    std::memcpy(s.scale, g_mem + root + 0x74, 12);
    std::memcpy(s.matrix, g_mem + root + 0x80, 48);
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
        if (a.course != b.course || a.stage != b.stage || !(a.flags & InPlay) || !(b.flags & InPlay)) { now = b; return true; }
        const float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1], dz = b.pos[2] - a.pos[2];
        if (dx * dx + dy * dy + dz * dz > 16.f) { now = b; return true; }   // (put elsewhere at once: never slid across)
        const float span = std::max(1.f, static_cast<float>(b.frame - a.frame)), t = std::clamp(static_cast<float>((play - a.frame) / span), 0.f, 1.f);
        now = t < .5f ? a : b;
        for (int i = 0; i < 3; i++) { now.pos[i] = Mix(a.pos[i], b.pos[i], t); now.scale[i] = Mix(a.scale[i], b.scale[i], t); }
        now.yaw = a.yaw + static_cast<uint32_t>(static_cast<int32_t>(static_cast<float>(static_cast<int32_t>(b.yaw - a.yaw)) * t));
        for (int i = 0; i < 12; i++) now.matrix[i] = Mix(a.matrix[i], b.matrix[i], t);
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
// His models away, all of them, while the scene they are in is there: whichever of the scene's models lie in his heap (the
// scene's own list, so one that went with its scene is never touched), then the heap with whatever else was in it.
void End(int slot, SlotRec& r) {
    const uint32_t lo = kHeapsAt + slot * kHeapSize, scene = rd32(kRenderer);
    std::vector<uint32_t> mine;
    if (r.heap && Heap(scene)) {
        const uint32_t head = scene + 0x50;
        uint32_t n = rd32(head + 4);
        for (int guard = 0; n && n != head && guard < 100000 && Heap(n); guard++, n = rd32(n + 4))
            if (n - 0x10 >= lo && n - 0x10 < lo + kHeapSize && rd32(n - 0x10) == kModelVt) mine.push_back(n - 0x10);
    }
    if (!mine.empty()) {
        const uint32_t heaps = rd32(kHeaps), was = Call(kSetHeap, heaps, r.heap);
        for (const uint32_t m : mine) { Call(kModelMesh, m, 0, 0); Call(kModelList, m, 0, 0); }
        for (const uint32_t m : mine) { Call(kModelEnd, m); Scrub(m); }
        Call(kSetHeap, heaps, was);
    }
    if (r.heap) std::fprintf(stderr, "[coop] a Link taken down (%zu models)\n", mine.size());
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
    for (uint32_t i = 0; i < 4; i++) { const uint32_t n = rd32(resource + 0x4C + i * 4); if (n > 0x10000) return 0; need += n; }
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
    Call(kModelMesh, m, 0, 0);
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
void Hide(SlotRec& r) {
    for (int k = 0; k < 2; k++) HeldShow(r, k, false);
    if (!r.model || !r.shown) { r.shown = 0; return; }
    Call(kBodyShow, r.model, 0);
    wr32(r.model + 0x100, 0);
    for (const uint32_t o : {0x10u, 0x14u}) { const uint32_t m = rd32(r.model + o); if (Heap(m)) wr32(m + 0x134, 0); }
    r.shown = 0;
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

// ---- for the screen (the overlay's thread) ----
struct Seen { bool here = false, in_play = false, merged = false, paused = false; int course = 0; uint32_t stage = 0; float pos[3]{}; int health = 0, most = 0; unsigned color = 0; };
std::mutex seen_lock;
Seen seen[CoopNet::kPlayers];
Place seen_place;                // this player's, as last drawn

std::atomic<uint32_t> frame_no{0};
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
    if (!on && !BlockThere()) return;
    const uint32_t frame = frame_no.load(std::memory_order_relaxed);
    static uint32_t done = ~0u;
    const Place h = Here();
    if (done == frame || !h.ok || c->r[0] != h.player) return;   // (once a frame)
    done = frame;
    at = *c;
    hook_at.store(Now(), std::memory_order_relaxed);
    if (on) {
        State s{};
        if (Capture(h, s)) {
            s.frame = frame;
            std::lock_guard<std::mutex> g(sent_lock);
            last_sent = s;
            if (frame & 1) CoopNet::Send(&s, sizeof s);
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
        if (!room || p == st.self || !st.players[p].here) { o.Clear(); continue; }
        std::vector<uint8_t> raw;
        while (CoopNet::Take(p, raw)) {
            State s;
            if (raw.size() != sizeof s) continue;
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
        const bool draw = (s.flags & InPlay) && !(s.flags & Merged) && s.course == h.course && s.stage == h.stage && !h.pending;
        if (tell) std::fprintf(stderr, "[coop] %s: frame %u (shown %.1f, %.1f behind), area %d/%u, at %.2f %.2f %.2f, animations %u %u, flags %u%s\n", st.players[p].name.c_str(),
                               o.came.back().frame, o.play, o.slack, s.course, s.stage, s.pos[0], s.pos[1], s.pos[2], s.anim[0], s.anim[1], s.flags, draw ? ", drawn" : "");
        if (!draw || i < 0 || i >= kSlots) continue;
        used[i] = true;
        SlotRec r = Rec(i);
        if (r.heap && !Beside(r, h)) End(i, r);
        DrawLink(i, r, h, s);
        SetRec(i, r);
    }
    for (int i = 0; i < kSlots; i++) {
        if (used[i]) continue;
        SlotRec r = Rec(i);
        if (!r.heap) continue;
        if (!room || h.pending || !Beside(r, h)) End(i, r);   // (nobody to draw him for, or his area is going)
        else Hide(r);
        SetRec(i, r);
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
        if (host || join || file) {
            CoopNet::Settings s;
            if (const char* e = std::getenv("PWR_COOP_MODE")) s.mode = std::atoi(e);
            if (const char* e = std::getenv("PWR_COOP_NAME")) s.name = e;
            char b[64] = "";
            for (int i = 0; file && i < 600 && !b[0]; i++) {   // (written by the copy that hosts)
                if (std::FILE* f = std::fopen(file, "r")) { if (!std::fgets(b, sizeof b, f)) b[0] = 0; std::fclose(f); }
                if (!b[0]) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (host) CoopNet::Host(s);
            else CoopNet::Join(s, file ? b : join);
        }
    }
    if (!CoopNet::Active() || now - hook_at.load(std::memory_order_relaxed) < .25 || now - said < .5) return;
    said = now;
    const Place h = Here();
    std::lock_guard<std::mutex> g(sent_lock);
    State s = last_sent;
    if (!s.frame) s.frame = 1;
    if (h.ok && !h.pending && (s.flags & InPlay) && s.course == h.course && s.stage == h.stage) s.flags |= Paused;
    else s.flags = 0;
    CoopNet::Send(&s, sizeof s);
}

extern "C" void albw_coop_install(void) {
    for (const uint32_t pc : kRoutines)
        if (!pc || !rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where online co-op expects it (%06X): the others' Links can't be drawn\n", pc); return; }
    installed = rt_add_call_hook(kPlayerCalc, CalcHook) && rt_add_call_hook(kUpdateModel, UpdateHook);
    if (!installed) std::fprintf(stderr, "[coop] no hook left: the others' Links can't be drawn\n");
}
extern "C" void albw_coop_stop(void) { CoopNet::Shutdown(); }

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
        const float d[3] = {s.pos[0] - m[3], s.pos[1] + 1.2f - m[7], s.pos[2] - 1.f - m[11]};   // (past his head up the view: the camera looks down, 20 degrees off straight)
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
