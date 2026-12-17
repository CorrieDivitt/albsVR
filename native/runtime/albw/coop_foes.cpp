// Online co-op's shared enemies (2026-12-17). In the same area of the co-op save, the same enemy is the one of the same kind,
// place in the area's list and starting point in every game; those have what the area's own list does, so nothing else is sent
// to tell them apart. Shared are:
//   - what they lost: each copy tells how much its player took from each enemy since he came in, and which died. The others take
//     it from theirs as a blow of their own game's (Strike: it flinches, and dies as it does), or plainly when that can't be done;
//   - where they are: the copy of the nearest player drives an enemy, which therefore goes for whom it is closest to. The others
//     keep it where that copy has it, with its animation (Move). A boss is not driven: each game has its own, with what it lost
//     shared, as their fights are tied to their rooms.
// What enemies drop, shoot or set off stays each game's own.
// What makes an actor an enemy, its fields and how a blow is made are from ALBW (github.com/Benjifilly/ALBW, MIT:
// overrides/albw_enemy.c, crates/zakuro/src/albw_enemy.rs; third_party/albw-coop/LICENSE), given here as the North American
// game has them.
//
// PWR_COOP_FOES=list: the enemies of the area in the log, every five seconds; =off: not shared (tests).
// PWR_COOP_HIT=<s>:<damage>[,...]: from that time on the state's clock, the nearest enemy loses that much (tests).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include "coop.h"
#include "coop_foes.h"
#include "coop_net.h"
#include "cpu.h"
#include "release.h"

extern "C" {
uint32_t k_region_state(uint32_t addr);
int k_abandoned(void);
unsigned albw_state_loads(void);
double albw_test_clock(double);
}

namespace Foes {
namespace {

// ---- the game (USA addresses) ----
constexpr GameAddr kWorldMgr{0x00706E20u}, kPlayerData{0x0070FB60u}, kEventMgr{0x0070B728u};
constexpr GameAddr kSigA{0x004FB158u}, kSigB{0x004FC164u}, kMini1{0x006DBE00u}, kMini2{0x006DEDB0u}, kHitVt{0x006F0F80u};
constexpr GameAddr kStep{0x004F48F0u}, kHurt{0x004F70A8u}, kTouch{0x0014E2A0u}, kDie{0x004F499Cu}, kSetAnim{0x004FBFBCu}, kPrepare{0x004F8254u}, kCommit{0x004F7E8Cu};
constexpr GameAddr kTouches[] = {GameAddr{0x004F726Cu}, GameAddr{0x004F72A4u}, GameAddr{0x004F72D8u}, GameAddr{0x004F7324u}};   // (where kHurt asks what touched it)
constexpr uint32_t kActorTable = 0x0003DBC0u;
constexpr uint32_t AStart = 0x08, APlace = 0x58, AHandle = 0x2CC, AProfile = 0x2D0, AHiding = 0x2D7, ABefore = 0x368, ARadius = 0x3AC, ACulled = 0x3CD,
                   APos = 0x3D0, AMoved = 0x3DC, AYaw = 0x3E8, AAnim = 0x418, ABody = 0x430, AShield = 0x434, AHit = 0x43C, ASenses = 0x4B0,
                   ASpeedA = 0x4FC, ASpeedB = 0x504, AHealth = 0x508, AMost = 0x50A, AReady = 0x7B4;

bool Heap(uint32_t p) { return p >= 0x08000000u && p < 0x1F000000u && !(p & 3) && k_region_state(p) != 0; }
bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
float F(uint32_t a) { float v; std::memcpy(&v, g_mem + a, 4); return v; }
void PutF(uint32_t a, float v) { std::memcpy(g_mem + a, &v, 4); }
bool Fine(const float* v, float most) { for (int i = 0; i < 3; i++) if (!std::isfinite(v[i]) || std::fabs(v[i]) > most) return false; return true; }
int Health(uint32_t a) { return static_cast<int16_t>(rd16(a + AHealth)); }
void SetHealth(uint32_t a, int v) { wr16(a + AHealth, static_cast<uint32_t>(v) & 0xFFFF); }

struct Foe {
    uint32_t actor = 0, handle = 0;
    uint16_t kind = 0;
    bool boss = false, there = false, twins = false;   // twins: two at once can't be told apart (not shared)
    int health = 0, most = 0;
    uint16_t mine = 0;                        // what this player took from it
    bool killed = false;                      // it died here
    uint16_t taken[CoopNet::kPlayers]{};      // what the others did to it, taken already
    bool fell[CoopNet::kPlayers]{};
    int owed = 0, waits = 0;                  // the others' blows still to come: what they take (an amount: this player may hit it meanwhile)
    bool doomed = false;                      // it died in another game
    int driver = -1;                          // whose copy has it
    float to[3]{}, dist = 0;
    uint32_t yaw = 0;
    uint16_t anim = 0xFFFF;
    double to_at = 0;
    int age = 0;                              // frames since it was first here
};
std::unordered_map<uint32_t, Foe> foes;       // by what it is (Key)
std::unordered_map<uint32_t, uint32_t> by_actor;
struct Told { uint16_t lost = 0; bool dead = false; };
struct Their { int course = -1; uint32_t stage = 0; int visit = -1; std::unordered_map<uint32_t, Told> hurt; } theirs[CoopNet::kPlayers];

bool on_ = false, changed = false;
int self = -1, course = -1, visit = 0;
uint32_t stage = ~0u, killing = 0;
bool Owes(const Foe& f) { return f.owed > 0 || f.doomed; }
int After(const Foe& f, int health) { return f.doomed ? 0 : std::max(0, health - f.owed); }
uint32_t blow_actor = 0;                      // the enemy a blow is being put on (within kHurt)
bool blow_done = false;
double poses_at = 0, hurt_at = 0;

int Mode() {
    static const int m = [] { const char* e = std::getenv("PWR_COOP_FOES"); return !e ? 0 : !std::strcmp(e, "off") ? 2 : 1; }();
    return m;
}

bool IsFoe(uint32_t a) {
    const uint32_t vt = rd32(a);
    if (g_mem[a + AHiding] || (vt & 3) || vt < 0x006B0000u || vt >= 0x00705000u || vt == kMini1 || vt == kMini2) return false;
    return rd32(vt + 0x4C) == kSigA || rd32(vt + 0x6C) == kSigB;
}
uint32_t Key(uint32_t a, uint16_t kind) {
    uint32_t h = 2166136261u;
    const auto mix = [&](uint32_t v) { for (int i = 0; i < 4; i++) h = (h ^ (v >> (i * 8) & 255)) * 16777619u; };
    mix(static_cast<uint32_t>(kind) << 16 | rd16(a + APlace));
    for (uint32_t i = 0; i < 3; i++) mix(static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(F(a + AStart + i * 4), -1e5f, 1e5f) * 64.f))));
    return h ? h : 1;
}
uint16_t AnimOf(uint32_t a) {
    const uint32_t c = rd32(a + AAnim);
    if (!Heap(c) || rd32(c + 0x0C) == 0) return 0xFFFF;
    const uint32_t active = rd32(c + 0x14);
    return Heap(active) && rd32(active) < 512 ? static_cast<uint16_t>(rd32(active)) : 0xFFFF;
}

// ---- which ones are there ----
void Scan() {
    const uint32_t mgr = rd32(kWorldMgr);
    if (!Heap(mgr)) return;
    const uint32_t table = rd32(mgr + kActorTable), end = rd32(mgr + kActorTable + 8);
    if (!Heap(table) || end < table || end - table > 0x4000) return;
    for (auto& f : foes) f.second.there = f.second.twins = false;
    by_actor.clear();
    for (uint32_t s = table; s < end; s += 4) {
        const uint32_t a = rd32(s);
        if (!Heap(a) || !IsFoe(a)) continue;
        const uint32_t handle = rd32(a + AHandle), profile = rd32(a + AProfile);
        if (!handle || table + (handle >> 22) * 4 != s || !profile || (profile & 3) || k_region_state(profile) == 0) continue;
        const uint16_t kind = static_cast<uint16_t>(rd32(profile + 8));
        const uint32_t key = Key(a, kind);
        const auto [it, fresh] = foes.try_emplace(key);
        Foe& f = it->second;
        if (f.there) { f.twins = true; continue; }
        f.there = true;
        if (f.handle != handle) {   // new here, or again (what makes more of them made another)
            if (!fresh) {
                const Foe was = f;
                f = Foe();
                for (int p = 0; p < CoopNet::kPlayers; p++) {
                    const auto t = theirs[p].hurt.find(key);
                    if (t != theirs[p].hurt.end()) f.taken[p] = t->second.lost, f.fell[p] = t->second.dead;
                }
                f.there = true;
                f.twins = was.twins;
            }
            f.actor = a; f.handle = handle; f.kind = kind;
            f.boss = F(a + ARadius) < 0.f;
            f.health = Health(a);
            f.most = static_cast<int16_t>(rd16(a + AMost));
        }
        f.actor = a;
        f.age++;
        by_actor[a] = key;
    }
}
Foe* Of(uint32_t actor) {
    const auto it = by_actor.find(actor);
    if (it == by_actor.end()) return nullptr;
    Foe& f = foes[it->second];
    return f.there && !f.twins && rd32(actor + AHandle) == f.handle ? &f : nullptr;
}

// ---- what they lost ----
struct Attack { uint32_t desc[6], category, kind, flags; };   // (blows as Link's own are: ALBW's enm_profiles)
constexpr Attack kAttacks[] = {
    {{0x00000509u, 0, 0, 0, 0xFFFF0008u, 0x3F800000u}, 0, 0, 0x04000000u},
    {{0x00000509u, 0, 0, 0, 0xFFFF0010u, 0x3F800000u}, 0, 0, 0x24000000u},
    {{0x0000060Cu, 0, 0, 0, 0xFFFF0004u, 0x3F800000u}, 0, 0x20000u, 0},
    {{0x01070F0Cu, 0, 0, 0, 0xFFFF000Cu, 0x3F800000u}, 0xE0u, 0x8000u, 0},
    {{0x0000000Cu, 0, 0, 0, 0xFFFF0004u, 0x3F800000u}, 0, 0, 0}};
const Attack& AttackFor(uint32_t a) {   // the first one it can be hurt by
    const uint32_t s = rd32(a + ASenses);
    if (s && !(s & 3) && k_region_state(s) != 0)
        for (const Attack& k : kAttacks) {
            const int how = static_cast<int8_t>(k.desc[0] >> 8);
            if (how >= 0 && how < 18 && (rd16(s + 0x0E + static_cast<uint32_t>(how) * 2) & 0xFF)) return k;
        }
    return kAttacks[0];
}
void Kill(Foe& f) {   // as it dies in this game, with what it leaves
    killing = f.actor;
    SetHealth(f.actor, 0);
    Coop::CallGame(kDie, f.actor, f.age > 60, 0, 0);   // (nothing from one that had died before this player came in)
    killing = 0;
    f.killed = true;
    f.health = 0;
}
void Strike(Foe& f) {   // the blow did not come about in its own way: plainly
    const int to = After(f, Health(f.actor));
    f.waits = 0;
    if (to <= 0 && f.boss) { SetHealth(f.actor, f.health = 1); return; }   // (a boss's end is its own game's, by a blow: that stays to come)
    f.owed = 0;
    f.doomed = false;
    if (to <= 0) { if (Trace()) std::fprintf(stderr, "[coop] enemy %u dies as another player's did\n", f.kind); Kill(f); return; }
    if (Trace()) std::fprintf(stderr, "[coop] enemy %u: %d to %d, without a blow\n", f.kind, Health(f.actor), to);
    SetHealth(f.actor, f.health = to);
}
void Lost() {
    for (auto& [key, f] : foes) {
        if (!f.there || f.twins) continue;
        const int now = Health(f.actor);
        if (now < f.health && f.health > 0) {
            f.mine = static_cast<uint16_t>(std::min(65535, f.mine + f.health - std::max(now, 0)));
            changed = true;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): this player took %d, %d of %d left\n", f.kind, key, f.health - now, now, f.most);
        }
        f.health = now;
        if (now <= 0) continue;
        int more = 0;
        bool dead = false;
        for (int p = 0; p < CoopNet::kPlayers; p++) {
            const Their& t = theirs[p];
            if (p == self || t.course != course || t.stage != stage) continue;
            const auto it = t.hurt.find(key);
            if (it == t.hurt.end()) continue;
            more += std::max(0, it->second.lost - f.taken[p]);
            f.taken[p] = std::max(f.taken[p], it->second.lost);
            if (it->second.dead && !f.fell[p]) { f.fell[p] = true; dead = true; }
        }
        if (more || dead) {
            f.owed += more;
            f.doomed = f.doomed || dead;
            f.waits = 0;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): the others took %d%s, %d of %d left\n", f.kind, key, more, dead ? " and it died" : "", After(f, now), f.most);
        }
        if (Owes(f) && ++f.waits > (g_mem[f.actor + ACulled] || f.age < 60 ? 1 : 20)) Strike(f);
    }
}

// ---- where they are ----
void Put(uint32_t a, const float pos[3], uint32_t yaw, bool jump) {
    for (uint32_t i = 0; i < 3; i++) {
        PutF(a + AMoved + i * 4, jump ? 0.f : pos[i] - F(a + APos + i * 4));
        PutF(a + APos + i * 4, pos[i]);
        if (jump) PutF(a + ABefore + i * 4, pos[i]);
    }
    wr32(a + AYaw, yaw);
    wr32(a + ASpeedA, 0);
    wr32(a + ASpeedB, 0);
}
bool Driven(const Foe& f) { return on_ && f.driver >= 0 && f.driver != self && !f.boss && f.health > 0 && Now() - f.to_at < .5; }
uint32_t CallFrom(const CPU* c, uint32_t pc, uint32_t a0, uint32_t a1) {   // (within a hook: below the stack in use there)
    CPU n = *c;
    n.r[0] = a0; n.r[1] = a1; n.r[2] = n.r[3] = 0;
    n.r[13] = (c->r[13] - 0x200u) & ~7u;
    n.r[14] = EXIT_MAGIC; n.r[15] = pc; n.thumb = 0;
    rt_run(&n);
    return n.r[0];
}
void Follow(const CPU* c_, Foe& f, const float from[3]) {   // toward where the other copy has it
    float pos[3], d2 = 0;
    for (int i = 0; i < 3; i++) d2 += (f.to[i] - from[i]) * (f.to[i] - from[i]);
    const bool jump = d2 > 9.f;
    if (Trace()) {
        static double told, sum, most;
        static int n;
        sum += std::sqrt(d2); most = std::max<double>(most, std::sqrt(d2)); n++;
        if (Now() - told > 2) { told = Now(); std::fprintf(stderr, "[coop] driven enemies %.2f from their places on average, %.2f at most (%d steps)\n", sum / n, most, n); sum = most = 0; n = 0; }
    }
    for (int i = 0; i < 3; i++) pos[i] = jump ? f.to[i] : from[i] + (f.to[i] - from[i]) * .34f;
    const uint32_t yaw = rd32(f.actor + AYaw);
    Put(f.actor, pos, jump ? f.yaw : yaw + static_cast<uint32_t>(static_cast<int32_t>(static_cast<float>(static_cast<int32_t>(f.yaw - yaw)) * .34f)), jump);
    if (f.anim == 0xFFFF || AnimOf(f.actor) == f.anim) return;
    const uint32_t c = rd32(f.actor + AAnim);
    if (Heap(c) && f.anim < rd32(c + 4) && Heap(rd32(c + 8)) && Heap(rd32(rd32(c + 8) + f.anim * 4u))) CallFrom(c_, kSetAnim, f.actor, f.anim);
}

#pragma pack(push, 1)
struct PosesMsg { uint8_t kind, course; uint32_t stage; uint8_t n; struct { uint32_t key; float pos[3]; uint16_t yaw, anim; float dist; } of[48]; };
struct HurtMsg { uint8_t kind, course; uint32_t stage; uint8_t visit, n; struct { uint32_t key; uint16_t lost; uint8_t dead; } of[160]; };
#pragma pack(pop)
static_assert(sizeof(PosesMsg) <= CoopNet::kStateMax && sizeof(HurtMsg) <= CoopNet::kStateMax, "too long for a message");

void Drive(const float me[3], bool able, const Other* others) {   // whose each is, and where this player's are
    const double now = Now();
    const bool any = std::any_of(others, others + CoopNet::kPlayers, [](const Other& o) { return o.here; });
    PosesMsg m{};
    m.kind = KindPoses; m.course = static_cast<uint8_t>(course); m.stage = stage;
    const bool due = now - poses_at > .03;
    for (auto& [key, f] : foes) {
        if (!f.there || f.twins || f.boss || f.health <= 0) { f.driver = -1; continue; }
        const float pos[3] = {F(f.actor + APos), F(f.actor + APos + 4), F(f.actor + APos + 8)};
        if (!Fine(pos, 1e5f)) continue;
        const auto away = [&](const float* p) { return (p[0] - pos[0]) * (p[0] - pos[0]) + (p[1] - pos[1]) * (p[1] - pos[1]) + (p[2] - pos[2]) * (p[2] - pos[2]); };
        const float mine = able ? away(me) : 1e30f;
        f.dist = mine;
        const bool held = f.driver >= 0 && f.driver != self && others[f.driver].here && now - f.to_at < .5;
        if (held) {   // another's: this player's when he is clearly closer
            if (!g_mem[f.actor + ACulled] && mine < away(others[f.driver].pos) * .5f) { f.driver = self; if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): driven here\n", f.kind, key); }
        } else f.driver = self;
        if (f.driver != self || !due || !any || m.n >= 48 || g_mem[f.actor + ACulled]) continue;   // (one that stands still far from this view is nobody's)
        auto& o = m.of[m.n++];
        o.key = key;
        std::memcpy(o.pos, pos, 12);
        o.yaw = static_cast<uint16_t>(rd32(f.actor + AYaw) >> 16);
        o.anim = AnimOf(f.actor);
        o.dist = mine;
    }
    if (due) { poses_at = now; if (m.n) CoopNet::Send(&m, static_cast<int>(offsetof(PosesMsg, of) + m.n * sizeof m.of[0])); }
    if (now - hurt_at > (changed ? .05 : .5)) {
        hurt_at = now;
        changed = false;
        HurtMsg u{};
        u.kind = KindHurt; u.course = static_cast<uint8_t>(course); u.stage = stage; u.visit = static_cast<uint8_t>(visit);
        for (const auto& [key, f] : foes)
            if ((f.mine || f.killed) && u.n < 160) { u.of[u.n].key = key; u.of[u.n].lost = f.mine; u.of[u.n].dead = f.killed; u.n++; }
        CoopNet::Send(&u, static_cast<int>(offsetof(HurtMsg, of) + u.n * sizeof u.of[0]));
    }
}

// ---- in the game's own routines ----
void Run(CPU* c) {   // the routine itself, within its hook; then back to its caller
    const uint32_t back = c->r[14];
    CPU k = *c;
    k.r[14] = EXIT_MAGIC;
    rt_run(&k);
    *c = k;
    c->r[14] = back;
    c->r[15] = back & ~1u;
    c->thumb = back & 1;
}
bool within = false;   // (a routine run from its own hook)
void StepHook(CPU* c) {   // an enemy moves: one another copy drives goes where that has it
    if (within || !on_) return;
    const uint32_t a = c->r[0];
    Foe* f = Of(a);
    if (!f || !Driven(*f)) return;
    const float from[3] = {F(a + APos), F(a + APos + 4), F(a + APos + 8)};
    within = true;
    Run(c);
    within = false;
    if (k_abandoned()) return;
    f = Of(a);
    if (f && Fine(from, 1e5f)) Follow(c, *f, from);
}
void HurtHook(CPU* c) {   // an enemy sees to what touched it: another player's blow comes in here
    if (within || !on_) return;
    const uint32_t a = c->r[0];
    Foe* f = Of(a);
    if (!f || !Owes(*f) || f->age < 60 || Health(a) <= 0) return;
    blow_actor = a;
    blow_done = false;
    const int before = Health(a), to = After(*f, before);
    SetHealth(a, to > 0 ? 0x2000 : 1);   // (the blow's own strength is not the other player's: it must not end one that lives on)
    within = true;
    Run(c);
    within = false;
    blow_actor = 0;
    if (k_abandoned()) return;
    f = Of(a);
    if (!f || !blow_done) {   // (nothing, or a blow of this player's own at the same moment)
        if (Heap(a) && Health(a) > 0) SetHealth(a, to > 0 ? std::max(0, before - (0x2000 - Health(a))) : before);
        return;
    }
    if (before < f->health) f->mine = static_cast<uint16_t>(std::min(65535, f->mine + f->health - before)), changed = true;   // (this player's own, not seen to yet)
    f->owed = 0;
    f->doomed = false;
    if (Trace()) std::fprintf(stderr, "[coop] enemy %u struck for another player: %d to %d\n", f->kind, before, to);
    SetHealth(a, to);
    f->health = to;
}
void TouchHook(CPU* c) {   // what touched it: nothing of this game's, so the blow
    const uint32_t a = c->r[0], box = c->r[1], from = c->r[14] & ~1u;
    if (!blow_actor || a != blow_actor || blow_done) return;
    if (std::none_of(std::begin(kTouches), std::end(kTouches), [&](const GameAddr& t) { return t == from; })) return;
    const uint32_t sp = c->r[13];
    Run(c);
    if (k_abandoned()) return;
    const uint32_t body = rd32(a + ABody), shield = rd32(a + AShield), rec = rd32(a + AHit);
    if (box != body && (body != 0 || box != shield)) return;
    if (!Heap(rec) || rd32(rec) != 0) return;
    const uint32_t pd = rd32(kPlayerData), player = Heap(pd) ? rd32(pd + 0x10) : 0;
    if (!Heap(player)) return;
    const Attack& k = AttackFor(a);
    const uint32_t hit = (sp - 0x400u) & ~7u, desc = hit + 0x48;   // (on the stack, below what is in use and above the calls' own)
    std::memset(g_mem + hit, 0, 0x60);
    std::memcpy(g_mem + desc, k.desc, sizeof k.desc);
    float pos[3] = {F(a + APos), F(a + APos + 4), F(a + APos + 8)}, way[3] = {pos[0] - F(player + APos), 0.f, pos[2] - F(player + APos + 8)};
    const float len = std::sqrt(way[0] * way[0] + way[2] * way[2]);
    if (!Fine(pos, 1e5f)) return;
    if (len > .01f && std::isfinite(len)) way[0] /= len, way[2] /= len;
    else way[2] = -1.f;
    wr32(hit, kHitVt);
    for (uint32_t i = 0; i < 3; i++) { PutF(hit + 0x04 + i * 4, way[i]); PutF(hit + 0x10 + i * 4, pos[i]); PutF(hit + 0x3C + i * 4, pos[i] - way[i]); }
    wr32(hit + 0x20, k.category); wr32(hit + 0x24, k.kind); wr32(hit + 0x28, rd32(player + AHandle)); wr32(hit + 0x2C, desc); wr32(hit + 0x30, k.flags);
    const auto call = [&](uint32_t pc) {
        CPU n = *c;
        n.r[0] = a; n.r[1] = hit; n.r[2] = n.r[3] = 0;
        n.r[13] = hit - 0x40;
        n.r[14] = EXIT_MAGIC; n.r[15] = pc; n.thumb = 0;
        rt_run(&n);
        return n.r[0];
    };
    if (call(kPrepare) != 1 || k_abandoned()) return;
    if (rd32(a + AReady) == 0 || rd32(rec) != 0) return;
    call(kCommit);
    blow_done = true;
}
void DieHook(CPU* c) {
    const uint32_t a = c->r[0];
    if (!on_ || a == killing) return;
    Foe* f = Of(a);
    if (!f || f->killed) return;
    f->killed = true;
    changed = true;
    if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x) died here (leaves something: %u)\n", f->kind, by_actor[a], c->r[1]);
}

// ---- tests ----
void Tests(const float me[3]) {
    static const char* script = std::getenv("PWR_COOP_HIT");
    static double listed;
    if (Mode() == 1 && Now() - listed > 5) {
        listed = Now();
        for (const auto& [key, f] : foes)
            if (f.there) std::fprintf(stderr, "[coop] enemy %u (%08x)%s%s: %d of %d, at %.2f %.2f %.2f, animation %d%s, driver %d\n", f.kind, key, f.boss ? " boss" : "", f.twins ? " twins" : "", Health(f.actor), f.most,
                                      F(f.actor + APos), F(f.actor + APos + 4), F(f.actor + APos + 8), AnimOf(f.actor), g_mem[f.actor + ACulled] ? ", out of view" : "", f.driver);
    }
    if (!script || !*script) return;
    char* end;
    const double when = std::strtod(script, &end);
    if (*end != ':' || albw_test_clock(0) < when) return;
    const int n = static_cast<int>(std::strtol(end + 1, &end, 10));
    script = *end == ',' ? end + 1 : "";
    Foe* best = nullptr;
    float near_ = 1e30f;
    for (auto& [key, f] : foes) {
        if (!f.there || f.twins || Health(f.actor) <= 0) continue;
        const float dx = F(f.actor + APos) - me[0], dz = F(f.actor + APos + 8) - me[2];
        if (dx * dx + dz * dz < near_) near_ = dx * dx + dz * dz, best = &f;
    }
    if (!best) { std::fprintf(stderr, "[coop] test: no enemy to hit\n"); return; }
    const int to = std::max(0, Health(best->actor) - n);
    std::fprintf(stderr, "[coop] test: enemy %u from %d to %d\n", best->kind, Health(best->actor), to);
    if (to) SetHealth(best->actor, to);
    else { SetHealth(best->actor, 0); Coop::CallGame(kDie, best->actor, 1, 0, 0); }
}

}  // namespace

void Frame(const Share::Spot& h, bool on, int self_, const float me[3], bool able, const Other* others, uint32_t) {
    static unsigned loads;
    const bool reload = loads != albw_state_loads();
    loads = albw_state_loads();
    if (reload || h.course != course || h.stage != stage || self_ != self || on != on_) {   // another area: all as it finds them
        foes.clear();
        by_actor.clear();
        course = h.course; stage = h.stage; self = self_;
        visit = (visit + 1) & 255;
        changed = true;
    }
    on_ = on && Mode() != 2;
    if (!on_ && Mode() != 1) return;
    Scan();
    const bool scene = rd32(rd32(kEventMgr) + 0x44) != 0;   // (one of the story's, or Link falls: what the others did waits until it is over)
    if (Trace()) { static bool was; if (scene != was) std::fprintf(stderr, "[coop] enemies: a scene %s (health %d)\n", scene ? "begins: the others' blows wait" : "is over", g_mem[h.player + 0x598]); was = scene; }
    if (on_ && !scene) {
        Lost();
        Drive(me, able, others);
        for (auto& [key, f] : foes)   // (one out of this view stands still in this game: put there plainly)
            if (f.there && !f.twins && Driven(f) && g_mem[f.actor + ACulled]) Put(f.actor, f.to, f.yaw, true);
    }
    Tests(me);
}
void Came(int p, const std::vector<uint8_t>& raw) {
    if (!on_ || raw.size() < 8 || p == self) return;
    if (raw[0] == KindHurt) {
        HurtMsg m{};
        if (raw.size() < offsetof(HurtMsg, of) || raw.size() > sizeof m) return;
        std::memcpy(&m, raw.data(), raw.size());
        if (m.n > 160 || raw.size() != offsetof(HurtMsg, of) + m.n * sizeof m.of[0]) return;
        Their& t = theirs[p];
        if (t.course != m.course || t.stage != m.stage || t.visit != m.visit) {   // he came in (again): his enemies were whole
            t.hurt.clear();
            for (auto& f : foes) f.second.taken[p] = 0, f.second.fell[p] = false;
        }
        t.course = m.course; t.stage = m.stage; t.visit = m.visit;
        for (int i = 0; i < m.n; i++) t.hurt[m.of[i].key] = {m.of[i].lost, m.of[i].dead != 0};
        return;
    }
    PosesMsg m{};
    if (raw.size() < offsetof(PosesMsg, of) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.n > 48 || raw.size() != offsetof(PosesMsg, of) + m.n * sizeof m.of[0] || m.course != course || m.stage != stage) return;
    for (int i = 0; i < m.n; i++) {
        const auto& o = m.of[i];
        const auto it = foes.find(o.key);
        if (it == foes.end() || !it->second.there || it->second.twins) continue;
        Foe& f = it->second;
        float pos[3], dist;
        std::memcpy(pos, o.pos, 12);
        std::memcpy(&dist, &o.dist, 4);
        if (!Fine(pos, 1e5f) || !std::isfinite(dist)) continue;
        if (f.driver == self && !g_mem[f.actor + ACulled]) {   // both have it: the closer one, the lower number when it is close
            if (f.dist < dist * .8f || (f.dist <= dist * 1.25f && self < p)) continue;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): driven by player %d\n", f.kind, o.key, p);
        } else if (f.driver != p && f.driver != self && f.driver >= 0 && Now() - f.to_at < .5) {
            if (p > f.driver) continue;
        }
        f.driver = p;
        std::memcpy(f.to, pos, 12);
        f.yaw = static_cast<uint32_t>(o.yaw) << 16;
        f.anim = o.anim;
        f.to_at = Now();
    }
}
void Gone(int p) { theirs[p] = Their(); for (auto& f : foes) if (f.second.driver == p) f.second.driver = -1; }

void Install() {
    if (!Share::On() && Mode() != 1) return;
    for (const uint32_t pc : {static_cast<uint32_t>(kStep), static_cast<uint32_t>(kHurt), static_cast<uint32_t>(kTouch), static_cast<uint32_t>(kDie), static_cast<uint32_t>(kSetAnim), static_cast<uint32_t>(kPrepare), static_cast<uint32_t>(kCommit)})
        if (!rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where shared enemies expect it (%06X)\n", pc); return; }
    if (!rt_add_call_hook(kStep, StepHook) || !rt_add_call_hook(kHurt, HurtHook) || !rt_add_call_hook(kTouch, TouchHook) || !rt_add_call_hook(kDie, DieHook)) std::fprintf(stderr, "[coop] no hook left for shared enemies\n");
}

}  // namespace Foes
