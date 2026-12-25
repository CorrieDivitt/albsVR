// NPC3: villagers the game hides because they are far from its own camera's axis, in VR (PWR_ALBW_NPC_FAR=1, default off):
// their models stay listed, so they are drawn where they stopped, and they are NOT run (the range test's answer is left as
// it is). 1: only villagers who have run at least once; 2: also those who never have (as the area placed them).
// PWR_ALBW_NPC_TRACE=1 (default off): log only. With all of these off nothing is hooked.
// PWR_ALBW_NPC_IDLE=1 (default off, only with NPC_FAR): a villager kept drawn and not run has his current animation
// advanced, one step a game tick, when it loops and is not a walk, run or dash and he holds nothing. Only the two calls
// the running villager's 0x4BC8D8 makes for that are made: 0x169A80(player) with no request waiting (which only moves the
// frame on) and 0x168E9C(player, model, 0) (the bones from the frame). No state, sound or place changes.
// PWR_ALBW_OBJ_FAR=1 (default off): the same keeping for still objects the game hides by distance alone: chests (vt+0x34
// 0x327280, the draw switch's return address 0x3272C4), heart pieces (0x3349D4, 0x334A14, only when actor+0x411) and hit
// switches (0x1C47AC, 0x1C47CC); and, with NPC_FAR, the Mountaineers, whose after-run is 0x4BC9C8. No enemies. While one
// is kept, what the game does because "the model is on" is held back: the chest's after-run request to the marker
// (0x26FC20 / 0x26F748) and the hit switch's after-run (0x1C4410 returns at once, as with the model off).
// PWR_ALBW_NPC_RUN (default on; =0: off): villagers (profile "Npc...", after-run 0x4BC9E8) past the distance limit RUN as if they
// were near, in VR, in the area Link is in: the limit actor+0x3AC is raised from the entry of the range test to the
// after-run of the same tick, then put back, so nothing of it stays in the actor (or in a state saved then). The room test,
// the event check 0x4ECEB0, +0x860 and +0x85E still count. (The game's own "no limit", -1, is written by vt+0x80 0x4BD5CC
// when it starts a villager on a path; it would skip the room test too.) NPC_FAR / NPC_IDLE see nothing out of range then.
// Tests only: PWR_ALBW_NPC_RUN_FLIP=<ticks> turns it off and on every so many ticks (off first); PWR_ALBW_NPC_RUN_LOG=1
// tells each villager's place and animation twice a second and the time their runs take.
// Facts read from the USA code.bin (research\evidence\NPC1, NPC2, CHEST1, NPCANIM); no code taken from elsewhere.
//   0x4BFD14 vt+0x34 of the villager classes: the range test, and on a change 0x4CF478(model, 0/1), +0x915 = 1 while out
//   0x4BC9E8 vt+0x20 (after the run), r1 = the run status (0 not run), every game tick
//   0x14F794: d2 = x*x + y*y of actor+0x3D0 in the game camera's view (*(*0x708998+0x18)+0x118), limit actor+0x3AC
#include "albw.h"
#include "cpu.h"
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

extern "C" {
uint32_t k_region_state(uint32_t addr);
int albw_vr2_on(void);               // vr_camera.cpp: the headset's (or the fake pose's) table view is live
unsigned albw_state_loads(void);     // state.c
}

namespace {
constexpr uint32_t kRange = 0x4BFD14u, kAfterRun = 0x4BC9E8u, kModelOn = 0x4CF478u, kShadowOn = 0x151148u,
                   kCameraStep = 0x4ED740u, kActors = 0x4C5100u, kViewTurn = 0x3880E8u, kDrawTarget = 0x12FC20u;
// still objects (CHEST1): the draw switch's return addresses in the range methods, and what reads "model on" afterwards
constexpr uint32_t kChestOn = 0x3272C4u, kHeartOn = 0x334A14u, kSwitchOn = 0x1C47CCu,
                   kMark = 0x26FC20u, kMarkMove = 0x26F748u, kMarkFrom = 0x326D40u, kMarkMoveFrom = 0x326D78u, kSwitchAfter = 0x1C4410u,
                   kAfterRunMountaineer = 0x4BC9C8u, kAnimStep = 0x169A80u, kAnimBones = 0x168E9Cu;
constexpr uint32_t kVtChestL = 0x6DC414u, kVtChestS = 0x6DC4D4u, kVtHeart = 0x6E20E8u, kVtSwitch = 0x6CFB70u;

bool Mapped(uint32_t a) { return a >= 0x00100000u && k_region_state(a) != 0; }
uint32_t R32(uint32_t a) { return Mapped(a) ? rd32(a) : 0u; }
uint32_t R8(uint32_t a) { return Mapped(a) ? rd8(a) : 0u; }
int S16(uint32_t a) { return Mapped(a) ? static_cast<int16_t>(rd16(a)) : 0; }
float Fl(uint32_t a) { const uint32_t w = R32(a); float f; std::memcpy(&f, &w, 4); return f; }

// ---- the game's test, read without calling it ----
// 0x51D588 / 0x115CA8: the actor's place through the 3x4 view matrix; x*x + y*y
bool Distance2(uint32_t actor, float* d2) {
    const uint32_t mgr = R32(0x708998), cam = R32(mgr + 0x18);
    if (!Mapped(cam + 0x118)) return false;
    float out[2];
    for (int r = 0; r < 2; r++) {
        const uint32_t row = cam + 0x118 + 16u * r;
        out[r] = Fl(row) * Fl(actor + 0x3D0) + Fl(row + 4) * Fl(actor + 0x3D4) + Fl(row + 8) * Fl(actor + 0x3D8) + Fl(row + 12);
    }
    *d2 = out[0] * out[0] + out[1] * out[1];
    return true;
}
// 0x581C9C(*0x70C8E0, s16 actor+0x54)
bool RoomPasses(uint32_t actor) {
    const int room = S16(actor + 0x54);
    if (room < 0) return true;
    const uint32_t base = R32(R32(0x70C8E0) + 0x38);
    if (!base) return false;
    if (!R32(base + 0x15B3C)) return true;
    const int cur = S16(base + 0x15B40);
    if (cur < 0) return false;
    const uint32_t a = base + 0x183C + 0x50Cu * cur, b = base + 0x183C + 0x50Cu * room;
    return R32(a + 0x3C0) == R32(b + 0x3C0) || S16(a + 0x46) == S16(b + 0x46) || static_cast<int8_t>(R8(b + 0x2E4)) >= 1;
}
bool EventOn() { return R32(R32(0x70B728) + 0x44) != 0; }   // 0x4ECEB0

// ---- the trace ----
bool g_trace;
unsigned g_tick, g_lines;
constexpr unsigned kMaxLines = 40000;
struct Seen { unsigned runs = 0, skips = 0, last_told = 0; uint32_t state = ~0u, status = ~0u, tell = 0; };
std::map<uint32_t, Seen> g_seen;

bool Line() {
    if (g_lines == kMaxLines) { g_lines++; std::fprintf(stderr, "npctrace: %u lines written, no more\n", kMaxLines); }
    return g_lines < kMaxLines && (g_lines++, true);
}
const char* Name(uint32_t actor) {
    static char s[40];
    const uint32_t p = R32(actor + 0x2D0);
    uint32_t q = p + 0x10, v = R32(q);
    if (Mapped(v)) q = v;
    int n = 0;
    for (; n < 39 && Mapped(q + n); n++) { const char ch = static_cast<char>(R8(q + n)); if (ch < 0x20 || ch > 0x7E) break; s[n] = ch; }
    s[n] = 0;
    return n ? s : "?";
}
void Describe(uint32_t actor, const char* why) {
    if (!Line()) return;
    float d2 = -1; Distance2(actor, &d2);
    const Seen& s = g_seen[actor];
    const uint32_t m = R32(actor + 0x7A0), m2 = R32(actor + 0x7A4);
    std::fprintf(stderr, "npctrace: t %u %s actor %08x vt %08x name %s pos %.2f %.2f %.2f d2 %.1f limit %.1f room %d pass %d event %d | 860 %u 85e %u 915 %u 919 %u 2d6 %u 2d7 %u 471 %u | runs %u skips %u",
                 g_tick, why, actor, R32(actor), Name(actor), Fl(actor + 0x3D0), Fl(actor + 0x3D4), Fl(actor + 0x3D8), d2, Fl(actor + 0x3AC), S16(actor + 0x54), RoomPasses(actor) ? 1 : 0, EventOn() ? 1 : 0,
                 R8(actor + 0x860), R8(actor + 0x85E), R8(actor + 0x915), R8(actor + 0x919), R8(actor + 0x2D6), R8(actor + 0x2D7), R8(actor + 0x471), s.runs, s.skips);
    std::fprintf(stderr, " | model %08x on %d node %08x/%u fl %08x at %.2f %.2f %.2f model2 %08x on %d shadow %08x\n", m, static_cast<int>(R8(m + 0x30)), R32(m + 0x4C), R8(R32(m + 0x4C) + 4), R32(m + 0x164),
                 Fl(m + 0x8C), Fl(m + 0x9C), Fl(m + 0xAC), m2, static_cast<int>(R8(m2 + 0x30)), R32(actor + 0x78C));
}
void Matrix(const char* where) {
    static uint32_t last[2][12];
    static unsigned told;
    const uint32_t cam = R32(R32(0x708998) + 0x18), rcam = R32(R32(0x70B960) + 0x28D0);
    uint32_t now[2][12];
    for (int i = 0; i < 12; i++) { now[0][i] = R32(cam + 0x118 + 4 * i); now[1][i] = R32(rcam + 0x14 + 4 * i); }
    if (g_tick % 60 != 0 || told > 3000 || !Line()) return;
    told++;
    std::fprintf(stderr, "npctrace: t %u matrix at %s: game camera %08x", g_tick, where, cam);
    for (int i = 0; i < 12; i++) { float f; std::memcpy(&f, &now[0][i], 4); std::fprintf(stderr, " %.3f", f); }
    std::fprintf(stderr, " | render camera %08x", rcam);
    for (int i = 0; i < 12; i++) { float f; std::memcpy(&f, &now[1][i], 4); std::fprintf(stderr, " %.3f", f); }
    std::fprintf(stderr, "%s\n", std::memcmp(now[0], last[0], sizeof now[0]) ? " (game changed)" : "");
    std::memcpy(last, now, sizeof now);
}

void TraceRange(CPU* c) {
    const uint32_t a = c->r[0];
    Seen& s = g_seen[a];
    float d2 = 0; Distance2(a, &d2);
    const uint32_t state = (d2 > Fl(a + 0x3AC)) | (RoomPasses(a) << 1) | (R8(a + 0x860) << 2) | (R8(a + 0x85E) << 3) | (R8(a + 0x915) << 4) | (R8(a + 0x2D6) << 5) | (R8(a + 0x2D7) << 6) | (EventOn() << 7) | (R32(a) << 8);
    if (state != s.state || g_tick - s.last_told >= 120) { s.state = state; s.last_told = g_tick; Describe(a, "range"); }
}
void TraceAfterRun(CPU* c) {
    const uint32_t a = c->r[0], status = c->r[1];
    Seen& s = g_seen[a];
    if (status) s.runs++; else s.skips++;
    if (status != s.status) {
        s.status = status;
        s.tell = 8;
        if (Line()) std::fprintf(stderr, "npctrace: t %u after-run actor %08x %s r1 %u (lr %08x) 915 %u runs %u skips %u\n", g_tick, a, Name(a), status, c->r[14], R8(a + 0x915), s.runs, s.skips);
    }
    if (s.tell && std::strncmp(Name(a), "NpcSoldier", 10)) {   // the place, this tick and the 7 after
        s.tell--;
        if (Line()) std::fprintf(stderr, "npctrace: t %u place actor %08x %s r1 %u pos %.3f %.3f %.3f model at %.3f %.3f %.3f\n", g_tick, a, Name(a), status, Fl(a + 0x3D0), Fl(a + 0x3D4), Fl(a + 0x3D8),
                                 Fl(R32(a + 0x7A0) + 0x8C), Fl(R32(a + 0x7A0) + 0x9C), Fl(R32(a + 0x7A0) + 0xAC));
    }
}
void TraceModel(CPU* c, const char* what, uint32_t lo, uint32_t hi) {
    const uint32_t lr = c->r[14];
    if (lr < lo || lr >= hi) return;
    if (Line()) std::fprintf(stderr, "npctrace: t %u %s lr %08x object %08x r1 %u actor r4 %08x\n", g_tick, what, lr, c->r[0], c->r[1], c->r[4]);
}
// any other caller of the draw switch for a model of a traced actor
void TraceModelOther(CPU* c) {
    const uint32_t lr = c->r[14], m = c->r[0];
    if (lr >= kRange && lr < 0x4BFE10u) return;
    for (const auto& [a, s] : g_seen)
        if (s.state != ~0u && (R32(a + 0x7A0) == m || R32(a + 0x7A4) == m)) {
            if (Line()) std::fprintf(stderr, "npctrace: t %u model other lr %08x object %08x r1 %u of actor %08x %s\n", g_tick, lr, m, c->r[1], a, Name(a));
            return;
        }
}
// ---- PWR_ALBW_NPC_FAR: the models kept listed ----
constexpr uint32_t kRangeOff1 = 0x4BFDD4u, kRangeOff2 = 0x4BFDF8u, kRangeOffShadow = 0x4BFDACu, kRangeEnd = 0x4BFE10u;
struct Villager {
    uint32_t vt = 0, model = 0, seen = 0;
    bool ran = false;         // its run was let through at least once: it has been placed and posed by itself
    uint32_t kept[2] = {};    // models +0x7A0, +0x7A4 the range method switched off (0: none, or another caller owns it now)
    uint32_t shadow = 0;      // *(actor+0x78C), its shadow (0x151148 switches it), the same
    bool drawn = false;
    uint32_t ticked = 0;      // the step FarTick last saw him (a Mountaineer's after-run goes on into the villagers')
    uint32_t told = 0;        // what the log last said about his animation
    uint32_t was_state = 0;   // trace: run or not, hidden or not by the game
    int burst = 0;            // trace: ticks still to be logged one by one after that changed
    float was_frame = 0;      // trace: the animation's frame a tick ago
};
bool g_obj, g_idle;           // PWR_ALBW_OBJ_FAR, PWR_ALBW_NPC_IDLE
int g_far;                    // PWR_ALBW_NPC_FAR: 0, 1 or 2
bool g_in_ours;
std::map<uint32_t, Villager> g_folk;
uint32_t g_step;              // calls of the actor loop (one a game tick)
unsigned g_loads;

bool Tracked(const Villager& v) { return v.kept[0] || v.kept[1] || v.shadow; }
uint32_t ShadowOn(uint32_t s) { return R8(R32(s + 0x1C) + 0xA1); }

// why the actor's models may not be drawn; 0: distance alone keeps the game from drawing it
enum Why { kMay, kNeverRan, kRoom, kEvent, kOther };
Why Refused(uint32_t a, const Villager& v) {
    if (R8(a + 0x860) || R8(a + 0x85E) || R8(a + 0x2D7) || !R8(a + 0x2D6) || !R8(a + 0x915)) return kOther;
    if (!RoomPasses(a)) return kRoom;
    if (EventOn()) return kEvent;
    const float limit = Fl(a + 0x3AC);
    float d2 = 0;
    if (!(limit >= 0.f) || !Distance2(a, &d2) || !(d2 > limit)) return kOther;
    return v.ran || g_far == 2 ? kMay : kNeverRan;
}

// the game's own switches, called from a hook on its thread (as coop.cpp calls the game)
void CallGame(const CPU& at, uint32_t pc, uint32_t a0, uint32_t a1) {   // (r2 = 0)
    CPU k = at;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = 0;
    k.r[13] = (at.r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc;
    k.thumb = 0;
    g_in_ours = true;
    rt_run(&k);
    g_in_ours = false;
}

Villager& Of(uint32_t a) {
    if (g_loads != albw_state_loads()) { g_loads = albw_state_loads(); g_folk.clear(); }   // another state's memory
    Villager& v = g_folk[a];
    const uint32_t vt = R32(a), model = R32(a + 0x7A0);
    if (v.vt != vt || v.model != model || (v.seen && g_step - v.seen > 4)) v = Villager{vt, model};   // another actor there now
    v.seen = g_step;
    return v;
}

void FarTell() {
    static uint32_t last;
    if (g_step - last < 300) return;
    last = g_step;
    unsigned why[5] = {}, villagers = 0, kept = 0;
    for (const auto& [a, v] : g_folk) {
        if (g_step - v.seen > 4 || !Mapped(a + 0x915) || !R8(a + 0x915)) continue;
        villagers++;
        const Why w = Refused(a, v);
        if (w == kMay && v.drawn) kept++; else why[w]++;
    }
    if (villagers) std::fprintf(stderr, "albw: npc far: tick %u: %u villagers out of the game's range: %u drawn and not run; hidden: %u never run, %u room, %u event, %u hidden by the game otherwise or not kept\n",
                                g_step, villagers, kept, why[kNeverRan], why[kRoom], why[kEvent], why[kOther] + why[kMay]);
}

// ---- PWR_ALBW_NPC_IDLE ----
// An animation player: +0xC count and +0x14 entries (+0x18 / +0x20 a second list), 0x28 bytes each: +4 -> -> resource
// (+0 its name, +4 bit 0 loop), +8 frame, +0x10 step, +0x14 length, +0x1C the live loop flag, +0x25 held. +0x24 a request.
struct Anim {
    uint32_t entry = 0, loops = 0;
    char name[40] = "?";
    int loop = 0, res_loop = 0;
    float frame = 0, step = 0, length = 0;
};
Anim ReadAnim(uint32_t player) {
    Anim a;
    if (!Mapped(player + 0x24)) return a;
    a.entry = static_cast<int>(R32(player + 0xC)) > 0 ? R32(player + 0x14) : static_cast<int>(R32(player + 0x18)) > 0 ? R32(player + 0x20) : 0;
    if (!Mapped(a.entry + 0x25)) { a.entry = 0; return a; }
    const uint32_t res = R32(R32(a.entry + 4)), text = R32(res);
    for (int i = 0; i < 39 && Mapped(text + i); i++) {
        const char c = static_cast<char>(R8(text + i));
        a.name[i] = c >= 32 && c < 127 ? c : 0;
        a.name[i + 1] = 0;
        if (!a.name[i]) break;
    }
    a.loop = R8(a.entry + 0x1C) != 0; a.res_loop = R8(res + 4) & 1;
    a.frame = Fl(a.entry + 8); a.step = Fl(a.entry + 0x10); a.length = Fl(a.entry + 0x14); a.loops = R32(a.entry + 0x18);
    return a;
}
// null: it may be moved on; else why the villager stays as he is
const char* Frozen(uint32_t actor, uint32_t player, const Anim& a) {
    if (R32(actor + 0x7A4) && R32(actor + 0x8FC) != 0xFFFFu) return "holds something";
    if (!Mapped(player + 0x24)) return "no player";
    if (R32(player + 0x24)) return "a request waits";
    if (!a.entry) return "no animation";
    if (!a.loop) return "not looping";
    if (std::strstr(a.name, "walk") || std::strstr(a.name, "run") || std::strstr(a.name, "dash")) return "walking";
    return nullptr;
}
// one step for a villager kept drawn and not run
void Idle(const CPU& at, uint32_t actor, Villager& v) {
    const uint32_t model = R32(actor + 0x7A0), p = R32(actor + 0x7AC), p2 = R32(actor + 0x7B0);
    if (R8(model + 0x30) != 1) return;
    const Anim a = ReadAnim(p);
    const char* why = Frozen(actor, p, a);
    const uint32_t verdict = 1u + static_cast<uint32_t>(reinterpret_cast<uintptr_t>(why)) + a.entry * 31u + R32(R32(a.entry + 4));
    if (v.told != verdict) {
        v.told = verdict;
        static unsigned told;
        if (told < 200) {
            told++;
            std::fprintf(stderr, "albw: npc idle: %s (%08x): animation '%s' loop %d (resource %d) frame %.1f of %.1f step %.2f, +7a4 %08x +8fc %08x: %s%s\n", Name(actor), actor, a.name, a.loop, a.res_loop,
                         a.frame, a.length, a.step, R32(actor + 0x7A4), R32(actor + 0x8FC), why ? "left frozen: " : "advanced", why ? why : "");
        }
    }
    if (why) return;
    CallGame(at, kAnimStep, p, 0);
    CallGame(at, kAnimBones, p, model);
    // the second player (0x4BC8D8 runs it when +0x916), by the same rule
    if (!p2 || !R8(actor + 0x916)) return;
    const Anim b = ReadAnim(p2);
    if (Frozen(actor, p2, b)) return;
    CallGame(at, kAnimStep, p2, 0);
    CallGame(at, kAnimBones, p2, model);
}

// ---- PWR_ALBW_OBJ_FAR ----
struct Still {
    uint32_t vt = 0, model = 0;
};
std::map<uint32_t, Still> g_still;   // the actors whose model this keeps on against the game's distance answer
unsigned g_still_loads;

const char* StillKind(uint32_t lr) { return lr == kChestOn ? "chest" : lr == kHeartOn ? "heart piece" : "hit switch"; }
bool Kept(uint32_t a) {
    if (g_still_loads != albw_state_loads()) { g_still_loads = albw_state_loads(); g_still.clear(); }
    const auto it = g_still.find(a);
    return it != g_still.end() && R32(a) == it->second.vt;
}
// the draw switch from one of the three range methods: r4 the actor, r1 the range test's answer, asked every tick
void StillSwitch(CPU* c) {
    const uint32_t lr = c->r[14], obj = c->r[0], a = c->r[4];
    if (g_in_ours || (lr != kChestOn && lr != kHeartOn && lr != kSwitchOn) || !Mapped(a + 0x440)) return;
    const uint32_t vt = R32(a);
    const bool mine = lr == kChestOn ? (vt == kVtChestL || vt == kVtChestS) && obj == R32(a + 0x490)
                    : lr == kHeartOn ? vt == kVtHeart && obj == R32(a + 0x43C) && R8(a + 0x411)
                                     : vt == kVtSwitch && obj == R32(a + 0x42C);
    float d2 = 0;
    const float limit = Fl(a + 0x3AC);
    const bool keep = mine && !c->r[1] && albw_vr2_on() && R8(a + 0x2D6) && !R8(a + 0x2D7) && RoomPasses(a) && limit >= 0.f && Distance2(a, &d2) && d2 > limit;
    const bool was = Kept(a);
    static unsigned told;
    if (keep) {
        c->r[1] = 1;
        g_still[a] = Still{vt, obj};
        if (!was && told < 100) {
            told++;
            std::fprintf(stderr, "albw: obj far: %s (%08x vt %08x) at %.2f %.2f %.2f kept drawn, model %08x (d2 %.1f, limit %.1f)\n", StillKind(lr), a, vt, Fl(a + 0x3D0), Fl(a + 0x3D4), Fl(a + 0x3D8), obj, d2, limit);
        }
    } else if (was) {
        g_still.erase(a);
        if (told < 100) { told++; std::fprintf(stderr, "albw: obj far: %s (%08x) the game's again (its answer %u)\n", StillKind(lr), a, c->r[1]); }
    }
}
// The hooks below return from the function at once (r15 = r14): nothing of it runs, as with the model off.
void HoldMark(CPU* c, uint32_t from, const char* what) {
    if (g_in_ours || c->r[14] != from || !Kept(c->r[4])) return;
    c->r[15] = c->r[14];
    static unsigned told;
    if (told < 4) { told++; std::fprintf(stderr, "albw: obj far: chest (%08x): its after-run's marker %s held back\n", c->r[4], what); }
}
void HoldSwitchAfter(CPU* c) {
    if (g_in_ours || !Kept(c->r[0])) return;
    static unsigned told;
    if (told < 4) { told++; std::fprintf(stderr, "albw: obj far: hit switch (%08x): after-run held back\n", c->r[0]); }
    c->r[15] = c->r[14];
}

// the draw switch (0x4CF478, r0 model, r1 on) and the shadow's (0x151148): from the range method's "out" call they are
// left on when distance alone refuses; any other caller's word about a kept one ends our hold on it. (+0x78C is the shadow:
// in the pictures of 2026-12-22 running villagers have one and kept ones had none while it was left to the game.)
void FarSwitch(CPU* c, bool shadow) {
    if (g_in_ours) return;
    const uint32_t lr = c->r[14], obj = c->r[0], a = c->r[4];
    // (0x4BFDAC is also the range method's "on" call for the shadow: r1 tells them apart; and only for classes whose
    // after-run is the one the per-tick check below sits on)
    if (!c->r[1] && (shadow ? lr == kRangeOffShadow : lr == kRangeOff1 || lr == kRangeOff2) && Mapped(a + 0x915) && (R32(R32(a) + 0x20) == kAfterRun || (g_obj && R32(R32(a) + 0x20) == kAfterRunMountaineer)) && albw_vr2_on()) {
        Villager& v = Of(a);
        uint32_t& slot = shadow ? v.shadow : v.kept[lr == kRangeOff2];
        if ((shadow ? ShadowOn(obj) : R8(obj + 0x30)) != 1) { slot = 0; return; }   // something else has it off already
        slot = obj;
        if (Refused(a, v) != kMay) return;   // the game's call goes through; the tick's check may show it later
        c->r[1] = 1;                          // already on: the function returns at once
        v.drawn = true;
        static unsigned told;
        if (told < 24) { told++; std::fprintf(stderr, "albw: npc far: %s (%08x) kept drawn, %s %08x\n", Name(a), a, shadow ? "shadow" : "model", obj); }
        return;
    }
    const bool range = lr >= kRange && lr < kRangeEnd;
    for (auto& [actor, v] : g_folk) {
        if (shadow) {
            if (v.shadow == obj && (!range || actor == a)) v.shadow = 0;
        } else {
            for (uint32_t& m : v.kept)
                if (m == obj && (!range || actor == a)) m = 0;
        }
    }
}

// once a tick for each villager, after its run (or not): vt+0x20
void FarTick(CPU* c) {
    const uint32_t a = c->r[0], status = c->r[1];
    if (g_in_ours || !Mapped(a + 0x915)) return;
    Villager& v = Of(a);
    if (v.ticked == g_step + 1) return;
    v.ticked = g_step + 1;
    if (status) v.ran = true;
    FarTell();
    const uint32_t state = 1u + (status != 0) + 2u * (R8(a + 0x915) != 0);
    if (g_trace) {
        const Anim n = ReadAnim(R32(a + 0x7AC));
        if (v.was_state != state && v.was_state) {
            v.burst = 4;
            std::fprintf(stderr, "npcanim-change: t %u actor %08x %s state %u->%u anim '%s' frame %.3f->%.3f step %.3f of %.1f\n", g_step, a, Name(a), v.was_state, state, n.name, v.was_frame, n.frame, n.step, n.length);
        }
        v.was_state = state;
        v.was_frame = n.frame;
    }
    if (g_trace && (v.burst > 0 || (g_step + a / 16) % 15 == 0)) {
        if (v.burst > 0) v.burst--;
        const uint32_t p = R32(a + 0x7AC);
        const Anim n = ReadAnim(p);
        static unsigned lines;
        if (n.entry && lines < 20000) {
            lines++;
            std::fprintf(stderr, "npcanim: t %u actor %08x %s r1 %u 915 %u anim '%s' frame %.3f step %.3f loops %u at %.3f %.3f %.3f\n", g_step, a, Name(a), status, R8(a + 0x915), n.name, n.frame, n.step, n.loops,
                         Fl(a + 0x3D0), Fl(a + 0x3D4), Fl(a + 0x3D8));
        }
    }
    if (!Tracked(v)) return;
    if (!R8(a + 0x915)) { v.kept[0] = v.kept[1] = v.shadow = 0; v.drawn = false; return; }   // in range again: the game's
    const bool want = albw_vr2_on() && Refused(a, v) == kMay;
    const CPU at = *c;
    const uint32_t m[2] = {v.kept[0], v.kept[1]}, s = v.shadow;
    for (int i = 0; i < 2; i++)
        if (m[i] && m[i] == R32(a + 0x7A0 + 4 * i) && R8(m[i] + 0x30) != static_cast<uint32_t>(want)) CallGame(at, kModelOn, m[i], want);
    if (s && s == R32(a + 0x78C) && ShadowOn(s) != static_cast<uint32_t>(want)) CallGame(at, kShadowOn, s, want);
    v.drawn = want;
    if (g_idle && want && !status) Idle(at, a, v);
}

// ---- PWR_ALBW_NPC_RUN ----
constexpr float kNoLimit = 1e9f;
bool g_run, g_run_log;
unsigned g_run_flip;
uint32_t g_run_step;          // game ticks (the actor loop's calls)
uint32_t g_raised, g_raised_from;   // the actor whose limit is raised just now (0: none), and its own limit's bits
struct Runner { uint32_t vt = 0, runs = 0, seen = 0; float x = 0, z = 0, went = 0; };
std::map<uint32_t, Runner> g_runners;
struct RunSums { unsigned raised = 0, ran = 0, held = 0, ticks = 0, all = 0; double far_ms = 0, all_ms = 0; } g_sum;
std::chrono::steady_clock::time_point g_run_from;
uint32_t g_run_timed;

bool RunOn() { return albw_vr2_on() && (!g_run_flip || (g_run_step / g_run_flip) % 2 == 1); }
uint32_t Bits(float f) { uint32_t w; std::memcpy(&w, &f, 4); return w; }
void PutBack() {
    // (left alone when the run wrote a limit of its own, as 0x4BD5CC does)
    if (g_raised && R32(g_raised + 0x3AC) == Bits(kNoLimit)) wr32(g_raised + 0x3AC, g_raised_from);
    g_raised = 0;
}
// the range test's entry, r0 the actor
void RunRange(CPU* c) {
    PutBack();
    const uint32_t a = c->r[0];
    if (g_in_ours || !Mapped(a + 0x915) || R32(R32(a) + 0x20) != kAfterRun) return;
    if (g_run_log) { g_run_timed = a; g_run_from = std::chrono::steady_clock::now(); }
    if (!RunOn()) return;
    const float limit = Fl(a + 0x3AC);
    float d2 = 0;
    if (!(limit >= 0.f) || !Distance2(a, &d2) || !(d2 > limit)) return;   // the game lets it run by itself
    const bool npc = !std::strncmp(Name(a), "Npc", 3);
    Runner& r = g_runners[a];
    if (r.vt != R32(a) || g_run_step - r.seen > 600) {
        r = Runner{R32(a), 0, g_run_step, Fl(a + 0x3D0), Fl(a + 0x3D8), 0};
        static unsigned told;
        if (told < 200) {
            told++;
            std::fprintf(stderr, "albw: npc run: %s (%08x vt %08x) at %.2f %.2f %.2f is past its limit (d2 %.1f, limit %.1f): %s\n", Name(a), a, R32(a), Fl(a + 0x3D0), Fl(a + 0x3D4), Fl(a + 0x3D8), d2, limit,
                         npc ? "run from here on" : "left alone, no Npc profile");
        }
    }
    r.seen = g_run_step;
    if (!npc) return;
    g_raised = a;
    g_raised_from = Bits(limit);
    wr32(a + 0x3AC, Bits(kNoLimit));
}
// the after-run, r0 the actor, r1 the status (0: not run); before FarTick, which reads the limit
void RunAfter(CPU* c) {
    const uint32_t a = c->r[0], status = c->r[1];
    if (g_in_ours) return;
    const bool raised = g_raised == a && a;
    PutBack();
    if (raised) {
        Runner& r = g_runners[a];
        g_sum.raised++;
        if (status) { g_sum.ran++; r.runs++; } else g_sum.held++;
        const float dx = Fl(a + 0x3D0) - r.x, dz = Fl(a + 0x3D8) - r.z, d = dx * dx + dz * dz;
        if (d < 4.f) r.went += std::sqrt(d);
        r.x += dx; r.z += dz;
    }
    if (g_run_log && g_run_timed == a && a) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_run_from).count();
        g_run_timed = 0;
        g_sum.all++; g_sum.all_ms += ms;
        if (raised) g_sum.far_ms += ms;
        static unsigned lines;
        if ((g_run_step + a / 16) % 15 == 0 && lines < 30000 && Mapped(a + 0x7B0)) {
            lines++;
            const Anim n = ReadAnim(R32(a + 0x7AC));
            float d2 = 0; Distance2(a, &d2);
            std::fprintf(stderr, "npcrun: t %u on %d %s %08x raised %d status %u out %u at %.2f %.2f %.2f d2 %.0f anim '%s' frame %.1f event %d\n", g_run_step, RunOn() ? 1 : 0, Name(a), a, raised ? 1 : 0, status, R8(a + 0x915),
                         Fl(a + 0x3D0), Fl(a + 0x3D4), Fl(a + 0x3D8), d2, n.name, n.frame, EventOn() ? 1 : 0);
        }
    }
}
// once a game tick, before the actors
void RunStep() {
    PutBack();
    static bool was;
    const bool on = RunOn();
    const unsigned window = g_run_log ? 150 : 900;
    if (g_sum.ticks && (on != was || g_sum.ticks >= window)) {
        unsigned people = 0, ran = 0, moved = 0;
        for (auto& [a, r] : g_runners) {
            if (r.runs) { ran++; if (r.went > 0.1f) moved++; }
            if (r.vt && g_run_step - r.seen <= g_sum.ticks) people++;
            r.runs = 0; r.went = 0;
        }
        if (g_sum.raised || g_run_log) {
            std::fprintf(stderr, "albw: npc run: tick %u, %u ticks %s: %u far villagers seen, %u ran, %u of them moved; a tick: %.1f limits raised, %.1f ran, %.1f held by the game (event or other)", g_run_step, g_sum.ticks, was ? "ON" : "off",
                         people, ran, moved, double(g_sum.raised) / g_sum.ticks, double(g_sum.ran) / g_sum.ticks, double(g_sum.held) / g_sum.ticks);
            if (g_run_log) std::fprintf(stderr, "; range test to after-run: all %.1f villagers %.3f ms, the far ones %.3f ms", double(g_sum.all) / g_sum.ticks, g_sum.all_ms / g_sum.ticks, g_sum.far_ms / g_sum.ticks);
            std::fprintf(stderr, "\n");
        }
        g_sum = {};
    }
    was = on;
    g_run_step++;
    g_sum.ticks++;
}
}  // namespace

extern "C" void albw_npc_far_install(void) {
    const char* e = std::getenv("PWR_ALBW_NPC_TRACE");
    g_trace = e && *e == '1';
    const char* f = std::getenv("PWR_ALBW_NPC_FAR");
    g_far = f && (*f == '1' || *f == '2') ? *f - '0' : 0;
    const char* o = std::getenv("PWR_ALBW_OBJ_FAR");
    g_obj = o && *o == '1';
    const char* i = std::getenv("PWR_ALBW_NPC_IDLE");
    g_idle = i && *i == '1' && g_far;
    const char* u = std::getenv("PWR_ALBW_NPC_RUN");
    g_run = !(u && *u == '0');
    if (!g_run) std::fprintf(stderr, "albw: npc run: off (PWR_ALBW_NPC_RUN=0)\n");
    if (!g_trace && !g_far && !g_obj && !g_run) return;
    // the functions' first instructions as the USA game has them
    if (rd32(kRange) != 0xE92D4070u || rd32(kAfterRun) != 0xE92D4070u || rd32(kModelOn) != 0xE92D41F0u || rd32(kShadowOn) != 0xE590001Cu) {
        std::fprintf(stderr, "albw: npc: NOT installed: the villagers' functions are not as expected (%08x %08x %08x)\n", rd32(kRange), rd32(kAfterRun), rd32(kModelOn));
        return;
    }
    if (g_obj && (rd32(0x327280) != 0xE92D4070u || rd32(kChestOn - 4) != 0xEB06A06Cu || rd32(0x3349D4) != 0xE92D4070u || rd32(kHeartOn - 4) != 0xEB066A98u ||
                  rd32(0x1C47AC) != 0xE92D4070u || rd32(kSwitchOn - 4) != 0xEB0C2B2Au || rd32(kMarkFrom - 4) != 0xEBFD23B7u || rd32(kMarkMoveFrom - 4) != 0xEBFD2273u ||
                  rd32(kMark) != 0xE92D41F0u || rd32(kMarkMove) != 0xE1D0C0D8u || rd32(kSwitchAfter) != 0xE590242Cu || rd32(kAfterRunMountaineer) != 0xE92D4070u)) {
        std::fprintf(stderr, "albw: obj far: NOT installed: the objects' functions are not as expected\n");
        g_obj = false;
    }
    if (g_idle && (rd32(kAnimStep) != 0xE92D47F0u || rd32(kAnimBones) != 0xE92D4FF0u || rd32(0x169E48) != 0xED940A22u)) {
        std::fprintf(stderr, "albw: npc idle: NOT installed: the animation functions are not as expected\n");
        g_idle = false;
    }
    if (g_run) {   // (before FarTick on the same address: the limit is the actor's own again when that reads it)
        const char* w = std::getenv("PWR_ALBW_NPC_RUN_FLIP");
        const char* l = std::getenv("PWR_ALBW_NPC_RUN_LOG");
        g_run_flip = w ? static_cast<unsigned>(std::strtoul(w, nullptr, 10)) : 0u;
        g_run_log = l && *l == '1';
        const bool set = rt_add_call_hook(kRange, RunRange) && rt_add_call_hook(kAfterRun, RunAfter) && rt_add_call_hook(kActors, [](CPU*) { RunStep(); });
        std::fprintf(stderr, "albw: npc run: on (PWR_ALBW_NPC_RUN=0: off): in VR, villagers past the game's distance limit run as if they were near (%s)\n", set ? "hooks set" : "NOT working: hook table full");
    }
    if (g_obj) {
        const bool set = rt_add_call_hook(kModelOn, StillSwitch) && rt_add_call_hook(kMark, [](CPU* c) { HoldMark(c, kMarkFrom, "request"); }) &&
                         rt_add_call_hook(kMarkMove, [](CPU* c) { HoldMark(c, kMarkMoveFrom, "move"); }) && rt_add_call_hook(kSwitchAfter, HoldSwitchAfter) &&
                         (!g_far || rt_add_call_hook(kAfterRunMountaineer, FarTick));
        std::fprintf(stderr, "albw: obj far: PWR_ALBW_OBJ_FAR=1: in VR, chests, heart pieces and hit switches the game hides only for their distance stay drawn and are not run; Mountaineers %s (%s)\n",
                     g_far ? "kept like the villagers" : "not (needs PWR_ALBW_NPC_FAR)", set ? "hooks set" : "NOT working: hook table full");
    }
    if (g_far) {
        const bool set = rt_add_call_hook(kAfterRun, FarTick) && rt_add_call_hook(kModelOn, [](CPU* c) { FarSwitch(c, false); }) &&
                         rt_add_call_hook(kShadowOn, [](CPU* c) { FarSwitch(c, true); }) && rt_add_call_hook(kActors, [](CPU*) { g_step++; });
        if (g_idle) std::fprintf(stderr, "albw: npc idle: PWR_ALBW_NPC_IDLE=1: villagers kept drawn and not run have their looping animation moved on (not walk, run, dash; not with something in hand)\n");
        std::fprintf(stderr, "albw: npc far: PWR_ALBW_NPC_FAR=%d: in VR, villagers the game hides only for their distance from its camera stay drawn and are not run%s (%s)\n", g_far,
                     g_far == 2 ? ", those who have never run too" : " (those who have run at least once)", set ? "hooks set" : "NOT working: hook table full");
    }
    if (!g_trace) return;
    bool ok = rt_add_call_hook(kRange, TraceRange) && rt_add_call_hook(kAfterRun, TraceAfterRun) &&
              rt_add_call_hook(kModelOn, [](CPU* c) { TraceModel(c, "model switch", kRange, 0x4BFE10u); TraceModelOther(c); }) &&
              rt_add_call_hook(kShadowOn, [](CPU* c) { TraceModel(c, "+78c switch", kRange, 0x4BFE10u); }) &&
              rt_add_call_hook(kActors, [](CPU*) {
                  g_tick++; Matrix("actors 4C5100");
                  static bool ev; if (EventOn() != ev) { ev = !ev; if (Line()) std::fprintf(stderr, "npctrace: t %u event %s\n", g_tick, ev ? "on" : "off"); }
              }) &&
              rt_add_call_hook(kDrawTarget, [](CPU* c) { static unsigned at; if (c->r[2] == 0 && at != g_tick) { at = g_tick; Matrix("draw 12FC20"); } }) &&
              rt_add_call_hook(kCameraStep, [](CPU*) { Matrix("camera 4ED740"); }) &&
              rt_add_call_hook(kViewTurn, [](CPU*) { Matrix("turn 3880E8"); });
    std::fprintf(stderr, "albw: npc: PWR_ALBW_NPC_TRACE=1: villagers' range test, after-run, draw switch and camera matrices logged (%s)\n", ok ? "hooks set" : "hook table full");
}
