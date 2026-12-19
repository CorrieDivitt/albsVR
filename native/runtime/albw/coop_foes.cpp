// Online co-op's shared enemies (2026-12-17; rebuilt on 2026-12-18 from what the game's own code and its hit records show).
// Two copies in the same area of the co-op save have the same enemies, and each enemy can be named in both alike: its kind
// and the spot it started from. On that:
//   - damage: each copy counts what its player has taken off each enemy since he came into the area, and which of them died,
//     and sends the totals again and again. Every blow that took something off also goes out as the game wrote it down (the
//     enemy's hit record), and another copy lays that very record where its own game looks for one, so the enemy flinches,
//     is thrown back and dies in its own way there too. Without a record (lost, or late), the health is set plainly;
//   - movement: the copy of the player nearest an enemy moves it, and sends where it is, which way it faces and what it
//     plays; the other copies follow that. Enemies the game keeps active at any distance (the large ones, bosses among them)
//     are each copy's own to move, and none of them ends plainly: only by a blow, as its fight expects.
// Each copy keeps its own drops, its own enemy shots and the rest of what an enemy sets off.
//
// PWR_COOP_FOES=list: the area's enemies in the log every five seconds (and their spots); =off: nothing shared (tests).
// PWR_COOP_HIT=<s>:<damage>[,...]: at that time on the state's clock, the nearest enemy loses that much (tests).
// PWR_COOP_NEAR=<s>[:<kind>]: at that time, Link stands right beside the nearest enemy (of that kind) (tests: blows).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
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

// ---- the game (North American addresses; release.h finds the European and Japanese ones), as its code has them ----
//   0x52FBA0  an actor from its handle: the world's actor list (+0x3DBBC) holds a table (+4) up to its end (+0xC), the slot is
//             the handle's top ten bits, and the actor there is the one only while its handle (+0x2CC) is that and it is not
//             gone (+0x2D7)
//   0x4F70A8  an enemy's hurt routine, in each enemy's update. 0x14E2A0, which it calls for the enemy's body and shield, fills
//             the enemy's hit record (+0x43C) when something touched them; a record whose first word is set takes its damage
//             (+0x30, the low half) off the health (+0x508), and the enemy starts dying as that runs out
//   0x4F499C  an enemy's end, once it has died: it leaves what it carries when r1 is set, and is gone (+0x2D7)
//   0x4F48F0  an enemy's step: its place (+0x3D0) moves by +0x3DC and its heading (+0x3E8) turns by +0x4FC; +0x368 has the place
//             it had before
//   0x4FBFBC  sets an enemy's animation: its animations (+0x418) count them at +4, list them at +8, and the playing one's record
//             is at +0x14 (its number first)
//   0x14F794  whether an actor is close enough to be active: always when its range (+0x3AC) is below zero. 0x14E138 keeps the
//             answer, the other way round, at +0x3CD
//   an actor's profile (+0x2D0): its kind (+8) and name (+0x10: "EnemySoldierGreat")
//   the event manager's +0x44: the event running (a story scene, Link falling), 0 when none
// What a hit record holds, from the game's own (a spin attack's on a Great Soldier, 2026-12-18): +0 what touched it (0x20),
// +4 the toucher's handle (Link's is 1), +8 the way it was struck, +0x14 where, +0x20 the attack (its damage at +0x30), +0x38
// how, +0x3C where again: 0x48 bytes in all.
constexpr GameAddr kWorld{0x00706E20u}, kPlayerData{0x0070FB60u}, kEvents{0x0070B728u};
constexpr GameAddr kHurt{0x004F70A8u}, kTouch{0x0014E2A0u}, kEnd{0x004F499Cu}, kStep{0x004F48F0u}, kAnimate{0x004FBFBCu};
constexpr uint32_t kActorList = 0x0003DBBCu;
constexpr uint32_t OStart = 0x08, OHandle = 0x2CC, OProfile = 0x2D0, OGone = 0x2D7, OBefore = 0x368, ORange = 0x3AC, OAway = 0x3CD,
                   OPlace = 0x3D0, OMoved = 0x3DC, OHeading = 0x3E8, OAnims = 0x418, ORecord = 0x43C, OHealth = 0x508, OFull = 0x50A;
constexpr uint32_t RToucher = 0x04, RWhere = 0x14, RDamage = 0x30, RWhere2 = 0x3C, kRecordSize = 0x48;
constexpr int kRecordWords = kRecordSize / 4;

bool Heap(uint32_t p) { return p >= 0x08000000u && p < 0x1F000000u && !(p & 3) && k_region_state(p) != 0; }
bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
float F(uint32_t a) { float v; std::memcpy(&v, g_mem + a, 4); return v; }
void PutF(uint32_t a, float v) { std::memcpy(g_mem + a, &v, 4); }
void Place(uint32_t a, float out[3]) { for (uint32_t i = 0; i < 3; i++) out[i] = F(a + OPlace + i * 4); }
bool Plain(const float* v) { for (int i = 0; i < 3; i++) if (!std::isfinite(v[i]) || std::fabs(v[i]) > 1e5f) return false; return true; }
float Apart(const float* a, const float* b) { float d = 0; for (int i = 0; i < 3; i++) d += (a[i] - b[i]) * (a[i] - b[i]); return d; }
int Health(uint32_t a) { return static_cast<int16_t>(rd16(a + OHealth)); }
void SetHealth(uint32_t a, int v) { wr16(a + OHealth, static_cast<uint32_t>(v) & 0xFFFF); }
uint32_t Link() { const uint32_t pd = rd32(kPlayerData), p = Heap(pd) ? rd32(pd + 0x10) : 0; return Heap(p) ? p : 0; }
std::string Name(uint32_t profile) {   // a profile's name, "" when it has none
    const uint32_t t = rd32(profile + 0x10);
    std::string n;
    if (t < 0x00100000u || !k_region_state(t)) return n;
    for (uint32_t i = 0; i < 40 && g_mem[t + i] > 32 && g_mem[t + i] < 127; i++) n += static_cast<char>(g_mem[t + i]);
    return n;
}

// ---- the enemies here ----
struct Blow { uint32_t words[kRecordWords]; double at = 0; };   // a hit record, its places from the enemy's own
struct Foe {
    uint32_t actor = 0, handle = 0;
    uint16_t kind = 0;
    bool there = false, alike = false;   // alike: another one here has the same name in the game (neither is shared)
    bool always = false;                 // the game keeps it active at any distance: each copy moves its own
    int health = 0;                      // as last seen
    uint16_t took = 0;                   // what this player took off it, in all
    bool ended = false;                  // it died in this game
    uint16_t counted[CoopNet::kPlayers]{};   // of each other player's total, what is already counted in
    bool counted_end[CoopNet::kPlayers]{};
    int due = 0;                         // what the others took that this game has still to take off
    bool doomed = false;                 // it died in another game
    int frames_due = 0;                  // frames it has waited for a blow to bring that
    int mover = -1;                      // the player whose copy moves it
    float goal[3]{}, dist = 0;
    uint32_t heading = 0;
    uint16_t anim = 0xFFFF;
    double goal_at = 0;
    int frames = 0;                      // frames since it was first seen
};
std::unordered_map<uint32_t, Foe> foes;          // by its name (NameOf)
std::unordered_map<uint32_t, uint32_t> named;    // actor -> its name
std::unordered_set<uint32_t> hurt_seen;          // handles of the actors the game ran its hurt routine on in this area
std::unordered_map<uint32_t, Blow> blows;        // by enemy: the newest blow from another copy

struct Total { uint16_t took = 0; bool ended = false; };
struct Their { int course = -1; uint32_t stage = 0; int visit = -1; std::unordered_map<uint32_t, Total> totals; } theirs[CoopNet::kPlayers];

bool on_ = false, totals_changed = false;
int self = -1, course = -1, visit = 0;
uint32_t stage = ~0u;
double poses_sent = 0, totals_sent = 0;

int Mode() {
    static const int m = [] { const char* e = std::getenv("PWR_COOP_FOES"); return !e ? 0 : !std::strcmp(e, "off") ? 2 : 1; }();
    return m;
}
bool Owing(const Foe& f) { return f.due > 0 || f.doomed; }
int Left(const Foe& f, int health) { return f.doomed ? 0 : std::max(0, health - f.due); }
uint32_t NameOf(uint32_t a, uint16_t kind) {   // its kind and the spot it started from, the same in every copy
    uint32_t h = 0x811C9DC5u;
    const auto add = [&](uint32_t v) { for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 0x01000193u; } };
    add(kind);
    for (uint32_t i = 0; i < 3; i++) add(static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(F(a + OStart + i * 4), -1e5f, 1e5f) * 32.f))));
    return h ? h : 1;
}
uint16_t Playing(uint32_t a) {   // the animation it plays, 0xFFFF when it can't be told
    const uint32_t s = rd32(a + OAnims);
    if (!Heap(s)) return 0xFFFF;
    const uint32_t rec = rd32(s + 0x14);
    if (!Heap(rec)) return 0xFFFF;
    const uint32_t n = rd32(rec);
    return n < rd32(s + 4) && n < 0xFFFF ? static_cast<uint16_t>(n) : 0xFFFF;
}

void Look() {   // through the game's actors: the enemies, and which of them are which
    const uint32_t world = rd32(kWorld);
    if (!Heap(world)) return;
    const uint32_t first = rd32(world + kActorList + 4), end = rd32(world + kActorList + 0xC);
    if (!Heap(first) || end < first || end - first > 0x4000) return;
    for (auto& [n, f] : foes) f.there = f.alike = false;
    named.clear();
    for (uint32_t slot = first; slot < end; slot += 4) {
        const uint32_t a = rd32(slot);
        if (!Heap(a) || g_mem[a + OGone]) continue;
        const uint32_t handle = rd32(a + OHandle), profile = rd32(a + OProfile);
        if (!handle || first + (handle >> 22) * 4 != slot || !hurt_seen.count(handle)) continue;   // (an enemy: the game hurts it)
        if (profile < 0x00100000u || (profile & 3) || !k_region_state(profile)) continue;
        const std::string name = Name(profile);
        if (name.compare(0, 5, "Enemy") != 0 && name.compare(0, 4, "Boss") != 0) continue;
        const uint16_t kind = static_cast<uint16_t>(rd32(profile + 8));
        const uint32_t n = NameOf(a, kind);
        auto [it, fresh] = foes.try_emplace(n);
        Foe& f = it->second;
        if (f.there) { f.alike = true; continue; }
        if (!fresh && f.handle != handle) {   // made again (by what makes more of them): a new one under the same name
            const bool alike = f.alike;
            f = Foe();
            f.alike = alike;
            for (int p = 0; p < CoopNet::kPlayers; p++) {
                const auto t = theirs[p].totals.find(n);
                if (t != theirs[p].totals.end()) f.counted[p] = t->second.took, f.counted_end[p] = t->second.ended;
            }
        }
        if (fresh || f.handle != handle) {
            f.handle = handle; f.kind = kind;
            f.health = Health(a);
            f.always = F(a + ORange) < 0.f;
        }
        f.there = true;
        f.actor = a;
        f.frames++;
        named[a] = n;
    }
    for (auto& [a, n] : named) if (foes[n].alike) foes[n].there = false;
}
Foe* Of(uint32_t actor) {
    const auto it = named.find(actor);
    if (it == named.end()) return nullptr;
    Foe& f = foes[it->second];
    return f.there && rd32(actor + OHandle) == f.handle ? &f : nullptr;
}

// ---- damage ----
void Finish(Foe& f) {   // as it would end once dead: gone, with its drops unless it was dead before this player came
    SetHealth(f.actor, 0);
    Coop::CallGame(kEnd, f.actor, f.frames > 60, 0, 0);
    f.ended = true;
    f.health = 0;
}
void Settle(Foe& f) {   // no blow came to bring the others' damage: plainly
    const int to = Left(f, Health(f.actor));
    f.frames_due = 0;
    if (to <= 0 && f.always) { SetHealth(f.actor, f.health = 1); return; }   // (that one's end waits for a blow)
    f.due = 0;
    f.doomed = false;
    if (Trace()) std::fprintf(stderr, "[coop] enemy %u: %d to %d without a blow\n", f.kind, Health(f.actor), to);
    if (to <= 0) Finish(f);
    else SetHealth(f.actor, f.health = to);
}
void Count() {   // what this player took, and what the others did
    for (auto& [n, f] : foes) {
        if (!f.there) continue;
        const int now = Health(f.actor);
        if (now < f.health && f.health > 0) {
            f.took = static_cast<uint16_t>(std::min(65535, f.took + f.health - std::max(now, 0)));
            totals_changed = true;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): -%d here, %d left\n", f.kind, n, f.health - now, now);
        }
        f.health = now;
        if (now <= 0) continue;
        int more = 0;
        bool died = false;
        for (int p = 0; p < CoopNet::kPlayers; p++) {
            const Their& t = theirs[p];
            if (p == self || t.course != course || t.stage != stage) continue;
            const auto it = t.totals.find(n);
            if (it == t.totals.end()) continue;
            if (it->second.took > f.counted[p]) more += it->second.took - f.counted[p], f.counted[p] = it->second.took;
            if (it->second.ended && !f.counted_end[p]) f.counted_end[p] = died = true;
        }
        if (more || died) {
            f.due += more;
            f.doomed = f.doomed || died;
            f.frames_due = 0;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): -%d by the others%s, %d to be left\n", f.kind, n, more, died ? ", and dead" : "", Left(f, now));
        }
        if (Owing(f) && ++f.frames_due > (g_mem[f.actor + OAway] || f.frames < 60 ? 1 : 20)) Settle(f);   // (one out of range is never hurt)
    }
}

// ---- blows: this player's go out as the game wrote them; the others' are laid in this game's record ----
#pragma pack(push, 1)
struct BlowMsg { uint8_t kind, course; uint32_t stage; uint8_t n; struct { uint32_t name; uint16_t serial; uint32_t words[kRecordWords]; } of[4]; };
#pragma pack(pop)
static_assert(sizeof(BlowMsg) <= CoopNet::kStateMax, "too long for a message");
struct Sent { uint32_t name; uint16_t serial; uint32_t words[kRecordWords]; double at; };
std::deque<Sent> sent;   // this player's newest blows, sent a few times
uint16_t serial = 0;
double blows_sent = 0;

void Keep(uint32_t a, uint32_t name, uint32_t rec) {   // a blow of this player's that took something off
    Sent s{name, ++serial, {}, Now()};
    std::memcpy(s.words, g_mem + rec, kRecordSize);
    float at[3]; Place(a, at);
    for (const uint32_t o : {RWhere, RWhere2})
        for (uint32_t i = 0; i < 3; i++) { float v; std::memcpy(&v, reinterpret_cast<uint8_t*>(s.words) + o + i * 4, 4); v -= at[i]; std::memcpy(reinterpret_cast<uint8_t*>(s.words) + o + i * 4, &v, 4); }
    sent.push_back(s);
    while (sent.size() > 4) sent.pop_front();
    blows_sent = 0;
    if (Trace()) std::fprintf(stderr, "[coop] blow %u on enemy %08x: %u, kept for the others\n", s.serial, name, rd32(rec + RDamage) & 0xFFFF);
}
void SendBlows() {
    while (!sent.empty() && Now() - sent.front().at > .4) sent.pop_front();
    if (sent.empty() || Now() - blows_sent < .1) return;
    blows_sent = Now();
    BlowMsg m{};
    m.kind = KindBlow; m.course = static_cast<uint8_t>(course); m.stage = stage;
    for (const Sent& s : sent) { auto& o = m.of[m.n++]; o.name = s.name; o.serial = s.serial; std::memcpy(o.words, s.words, kRecordSize); }
    CoopNet::Send(&m, static_cast<int>(offsetof(BlowMsg, of) + m.n * sizeof m.of[0]));
}

bool running = false;       // the game's routine runs from its own hook (whose dispatch would call the hook again)
uint32_t laying = 0;        // the enemy a blow of the others' is to be laid on (in its hurt routine)
bool laid = false;
void Run(CPU* c) {   // the routine itself, then back to its caller
    const uint32_t back = c->r[14];
    CPU k = *c;
    k.r[14] = EXIT_MAGIC;
    const bool was = running;
    running = true;
    rt_run(&k);
    running = was;
    *c = k;
    c->r[14] = back;
    c->r[15] = back & ~1u;
    c->thumb = back & 1;
}
void HurtHook(CPU* c) {
    if (running) return;
    const uint32_t a = c->r[0];
    hurt_seen.insert(rd32(a + OHandle));
    if (!on_) return;
    Foe* f = Of(a);
    if (!f || Health(a) <= 0) return;
    const uint32_t name = named[a];
    const auto b = blows.find(name);
    const bool lay = Owing(*f) && f->frames >= 60 && b != blows.end() && Now() - b->second.at < 2.0;
    const int before = Health(a), to = Left(*f, before);
    if (lay) SetHealth(a, to > 0 ? 0x2000 : 1);   // (the blow's own damage is not the others': only whether it ends it counts)
    laying = lay ? a : 0;
    laid = false;
    Run(c);
    laying = 0;
    if (k_abandoned() || !(f = Of(a))) return;
    const uint32_t rec = rd32(a + ORecord);
    if (!lay) {
        if (Health(a) < before && Heap(rec) && rd32(rec)) Keep(a, name, rec);
        return;
    }
    if (!laid) {   // (this game's own touch came first: the others' waits)
        if (Health(a) > 0) SetHealth(a, to > 0 ? std::max(0, before - (0x2000 - Health(a))) : before);
        return;
    }
    if (Trace()) std::fprintf(stderr, "[coop] enemy %u: the others' blow laid, %d to %d (%d)\n", f->kind, before, to, Health(a));
    if (to > 0) SetHealth(a, to);
    f->health = Health(a);
    if (to > 0 || f->health <= 0) f->due = 0, f->doomed = false, f->frames_due = 0;   // (else it took nothing from that blow: it ends plainly)
}
void TouchHook(CPU* c) {   // within the hurt routine: when nothing of this game's touched it, the others' blow did
    static bool touching;
    if (!laying || c->r[0] != laying || laid || touching) return;
    const uint32_t a = laying;
    touching = true;
    Run(c);
    touching = false;
    if (k_abandoned()) return;
    const uint32_t rec = rd32(a + ORecord), link = Link();
    const auto b = blows.find(named[a]);
    if (!Heap(rec) || rd32(rec) || !link || b == blows.end()) return;
    std::memcpy(g_mem + rec, b->second.words, kRecordSize);
    float at[3]; Place(a, at);
    for (const uint32_t o : {RWhere, RWhere2}) for (uint32_t i = 0; i < 3; i++) PutF(rec + o + i * 4, F(rec + o + i * 4) + at[i]);
    wr32(rec + RToucher, rd32(link + OHandle));   // (a Link of this game's struck it)
    laid = true;
}
void EndHook(CPU* c) {   // one died in this game
    const uint32_t a = c->r[0];
    if (!on_) return;
    Foe* f = Of(a);
    if (!f || f->ended) return;
    f->ended = true;
    totals_changed = true;
    if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x) died here%s\n", f->kind, named[a], c->r[1] ? ", leaving its drops" : "");
}

// ---- movement ----
void Put(uint32_t a, const float to[3], uint32_t heading, bool jump) {
    for (uint32_t i = 0; i < 3; i++) {
        PutF(a + OMoved + i * 4, jump ? 0.f : to[i] - F(a + OPlace + i * 4));   // (what it moved this frame)
        PutF(a + OPlace + i * 4, to[i]);
        if (jump) PutF(a + OBefore + i * 4, to[i]);   // (no sweep through what lies between)
    }
    wr32(a + OHeading, heading);
}
bool Moved(const Foe& f) { return on_ && f.mover >= 0 && f.mover != self && !f.always && f.health > 0 && Now() - f.goal_at < .5; }
void StepHook(CPU* c) {   // its step done, one another copy moves goes toward where that copy has it
    if (running || !on_) return;
    const uint32_t a = c->r[0];
    Foe* f = Of(a);
    if (!f || !Moved(*f)) return;
    float from[3]; Place(a, from);
    Run(c);
    if (k_abandoned() || !(f = Of(a)) || !Plain(from)) return;
    const bool jump = Apart(from, f->goal) > 9.f;
    float to[3];
    for (int i = 0; i < 3; i++) to[i] = jump ? f->goal[i] : from[i] + (f->goal[i] - from[i]) * .34f;
    const uint32_t h = rd32(a + OHeading);
    Put(a, to, jump ? f->heading : h + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int32_t>(f->heading - h) * .34f)), jump);
    if (Trace()) {
        static double told, sum, most; static int n;
        const double d = std::sqrt(Apart(from, f->goal)); sum += d; most = std::max(most, d); n++;
        if (Now() - told > 2) { told = Now(); std::fprintf(stderr, "[coop] moved enemies %.2f off on average, %.2f at most (%d steps)\n", sum / n, most, n); sum = most = 0; n = 0; }
    }
    if (f->anim == 0xFFFF || Playing(a) == f->anim) return;
    const uint32_t s = rd32(a + OAnims);
    if (!Heap(s) || f->anim >= rd32(s + 4) || !Heap(rd32(s + 8)) || !Heap(rd32(rd32(s + 8) + f->anim * 4u))) return;
    CPU k = *c;   // (its animation as the other copy plays it, through the game's own setter)
    k.r[0] = a; k.r[1] = f->anim; k.r[2] = k.r[3] = 0;
    k.r[13] = (c->r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC; k.r[15] = kAnimate; k.thumb = 0;
    rt_run(&k);
}

#pragma pack(push, 1)
struct PosesMsg { uint8_t kind, course; uint32_t stage; uint8_t n; struct { uint32_t name; float pos[3]; uint16_t heading, anim; float dist; } of[48]; };
struct TotalsMsg { uint8_t kind, course; uint32_t stage; uint8_t visit, n; struct { uint32_t name; uint16_t took; uint8_t ended; } of[160]; };
#pragma pack(pop)
static_assert(sizeof(PosesMsg) <= CoopNet::kStateMax && sizeof(TotalsMsg) <= CoopNet::kStateMax, "too long for a message");

void Share(const float me[3], bool able, const Other* others) {   // who moves each, where this player's are, and the totals
    const double now = Now();
    const bool anyone = std::any_of(others, others + CoopNet::kPlayers, [](const Other& o) { return o.here; });
    PosesMsg m{};
    m.kind = KindPoses; m.course = static_cast<uint8_t>(course); m.stage = stage;
    const bool time = now - poses_sent > .03;
    for (auto& [n, f] : foes) {
        if (!f.there || f.always || f.health <= 0) { f.mover = -1; continue; }
        float at[3]; Place(f.actor, at);
        if (!Plain(at)) continue;
        const float mine = able ? Apart(me, at) : 1e30f;
        f.dist = mine;
        const bool theirs_ = f.mover >= 0 && f.mover != self && others[f.mover].here && now - f.goal_at < .5;
        if (!theirs_) f.mover = self;
        else if (!g_mem[f.actor + OAway] && mine < Apart(others[f.mover].pos, at) * .5f) {   // (taken over when this player is much nearer)
            f.mover = self;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): moved here now\n", f.kind, n);
        }
        if (f.mover != self || !time || !anyone || m.n >= 48 || g_mem[f.actor + OAway]) continue;   // (one out of range stands still: nobody's)
        auto& o = m.of[m.n++];
        o.name = n;
        std::memcpy(o.pos, at, 12);
        o.heading = static_cast<uint16_t>(rd32(f.actor + OHeading) >> 16);
        o.anim = Playing(f.actor);
        o.dist = mine;
    }
    if (time) { poses_sent = now; if (m.n) CoopNet::Send(&m, static_cast<int>(offsetof(PosesMsg, of) + m.n * sizeof m.of[0])); }
    if (now - totals_sent > (totals_changed ? .05 : .5)) {
        totals_sent = now;
        totals_changed = false;
        TotalsMsg t{};
        t.kind = KindHurt; t.course = static_cast<uint8_t>(course); t.stage = stage; t.visit = static_cast<uint8_t>(visit);
        for (const auto& [n, f] : foes)
            if ((f.took || f.ended) && t.n < 160) { auto& o = t.of[t.n++]; o.name = n; o.took = f.took; o.ended = f.ended; }
        CoopNet::Send(&t, static_cast<int>(offsetof(TotalsMsg, of) + t.n * sizeof t.of[0]));
    }
    SendBlows();
}

// ---- tests ----
Foe* Nearest(const float me[3], int kind) {
    Foe* best = nullptr;
    float d = 1e30f;
    for (auto& [n, f] : foes) {
        if (!f.there || Health(f.actor) <= 0 || (kind >= 0 && f.kind != kind)) continue;
        float at[3]; Place(f.actor, at);
        const float e = (at[0] - me[0]) * (at[0] - me[0]) + (at[2] - me[2]) * (at[2] - me[2]);
        if (e < d) d = e, best = &f;
    }
    return best;
}
void Tests(const float me[3]) {
    static double listed;
    if (Mode() == 1 && Now() - listed > 5) {
        listed = Now();
        for (const auto& [n, f] : foes) {
            if (!f.there) continue;
            const uint32_t a = f.actor;
            std::fprintf(stderr, "[coop] enemy %u %s (%08x)%s: %d of %d, at %.2f %.2f %.2f from %.2f %.2f %.2f, animation %d%s, moved by %d\n", f.kind, Name(rd32(a + OProfile)).c_str(), n,
                         f.always ? ", always active" : "", Health(a), static_cast<int16_t>(rd16(a + OFull)), F(a + OPlace), F(a + OPlace + 4), F(a + OPlace + 8),
                         F(a + OStart), F(a + OStart + 4), F(a + OStart + 8), Playing(a), g_mem[a + OAway] ? ", out of range" : "", f.mover);
        }
    }
    static const char* near_ = std::getenv("PWR_COOP_NEAR");
    if (near_ && *near_ && albw_test_clock(0) >= std::atof(near_)) {
        const char* k = std::strchr(near_, ':');
        Foe* f = Nearest(me, k ? std::atoi(k + 1) : -1);
        const uint32_t link = Link();
        near_ = "";
        if (f && link) {
            float at[3]; Place(f->actor, at);
            PutF(link + OPlace, at[0]); PutF(link + OPlace + 4, at[1]); PutF(link + OPlace + 8, at[2] - .6f);
            std::fprintf(stderr, "[coop] test: Link beside enemy %u\n", f->kind);
        }
    }
    static const char* script = std::getenv("PWR_COOP_HIT");
    if (!script || !*script) return;
    char* end;
    const double when = std::strtod(script, &end);
    if (*end != ':' || albw_test_clock(0) < when) return;
    const int n = static_cast<int>(std::strtol(end + 1, &end, 10));
    script = *end == ',' ? end + 1 : "";
    Foe* f = Nearest(me, -1);
    if (!f) { std::fprintf(stderr, "[coop] test: no enemy to hit\n"); return; }
    const int to = std::max(0, Health(f->actor) - n);
    std::fprintf(stderr, "[coop] test: enemy %u from %d to %d\n", f->kind, Health(f->actor), to);
    if (to) SetHealth(f->actor, to);
    else { SetHealth(f->actor, 0); Coop::CallGame(kEnd, f->actor, 1, 0, 0); }
}

}  // namespace

void Frame(const Share::Spot& h, bool on, int self_, const float me[3], bool able, const Other* others, uint32_t) {
    static unsigned loads;
    const bool reloaded = loads != albw_state_loads();
    loads = albw_state_loads();
    if (reloaded || h.course != course || h.stage != stage || self_ != self || on != on_) {   // another area: all anew
        foes.clear(); named.clear(); hurt_seen.clear(); blows.clear(); sent.clear();
        course = h.course; stage = h.stage; self = self_;
        visit = (visit + 1) & 255;
        totals_changed = true;
    }
    on_ = on && Mode() != 2;
    if (!on_ && Mode() != 1) return;
    Look();
    const bool event = rd32(rd32(kEvents) + 0x44) != 0;   // (what the others did waits while it runs)
    if (Trace()) { static bool was; if (event != was) std::fprintf(stderr, "[coop] enemies: an event %s\n", event ? "runs: the others' damage waits" : "is over"); was = event; }
    if (on_ && !event) {
        Count();
        Share(me, able, others);
        for (auto& [n, f] : foes)   // (one out of range takes no step: put where it is plainly)
            if (f.there && Moved(f) && g_mem[f.actor + OAway]) Put(f.actor, f.goal, f.heading, true);
    }
    Tests(me);
}
void Came(int p, const std::vector<uint8_t>& raw) {
    if (!on_ || raw.size() < 8 || p == self) return;
    if (raw[0] == KindHurt) {
        TotalsMsg m{};
        if (raw.size() < offsetof(TotalsMsg, of) || raw.size() > sizeof m) return;
        std::memcpy(&m, raw.data(), raw.size());
        if (m.n > 160 || raw.size() != offsetof(TotalsMsg, of) + m.n * sizeof m.of[0]) return;
        Their& t = theirs[p];
        if (t.course != m.course || t.stage != m.stage || t.visit != m.visit) {   // he came in (again): to him they were whole
            t.totals.clear();
            for (auto& [n, f] : foes) f.counted[p] = 0, f.counted_end[p] = false;
        }
        t.course = m.course; t.stage = m.stage; t.visit = m.visit;
        for (int i = 0; i < m.n; i++) t.totals[m.of[i].name] = {m.of[i].took, m.of[i].ended != 0};
        return;
    }
    if (raw[0] == KindBlow) {
        BlowMsg m{};
        if (raw.size() < offsetof(BlowMsg, of) || raw.size() > sizeof m) return;
        std::memcpy(&m, raw.data(), raw.size());
        if (m.n > 4 || raw.size() != offsetof(BlowMsg, of) + m.n * sizeof m.of[0] || m.course != course || m.stage != stage) return;
        for (int i = 0; i < m.n; i++) {
            float w[6];
            std::memcpy(w, reinterpret_cast<const uint8_t*>(m.of[i].words) + RWhere, 12);
            std::memcpy(w + 3, reinterpret_cast<const uint8_t*>(m.of[i].words) + RWhere2, 12);
            if (!m.of[i].words[0] || !Plain(w) || !Plain(w + 3)) continue;
            Blow& b = blows[m.of[i].name];
            std::memcpy(b.words, m.of[i].words, kRecordSize);
            b.at = Now();
        }
        return;
    }
    PosesMsg m{};
    if (raw[0] != KindPoses || raw.size() < offsetof(PosesMsg, of) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.n > 48 || raw.size() != offsetof(PosesMsg, of) + m.n * sizeof m.of[0] || m.course != course || m.stage != stage) return;
    for (int i = 0; i < m.n; i++) {
        const auto& o = m.of[i];
        const auto it = foes.find(o.name);
        if (it == foes.end() || !it->second.there) continue;
        Foe& f = it->second;
        float pos[3], dist;
        std::memcpy(pos, o.pos, 12);
        std::memcpy(&dist, &o.dist, 4);
        if (!Plain(pos) || !std::isfinite(dist)) continue;
        if (f.mover == self && !g_mem[f.actor + OAway]) {   // both move it: the nearer one (the lower number when it is close)
            if (f.dist < dist * .8f || (f.dist <= dist * 1.25f && self < p)) continue;
            if (Trace()) std::fprintf(stderr, "[coop] enemy %u (%08x): moved by player %d now\n", f.kind, o.name, p);
        } else if (f.mover != p && f.mover != self && f.mover >= 0 && Now() - f.goal_at < .5 && p > f.mover) continue;
        f.mover = p;
        std::memcpy(f.goal, pos, 12);
        f.heading = static_cast<uint32_t>(o.heading) << 16;
        f.anim = o.anim;
        f.goal_at = Now();
    }
}
void Gone(int p) { theirs[p] = Their(); for (auto& [n, f] : foes) if (f.mover == p) f.mover = -1; }

void Install() {
    if (!Share::On() && Mode() != 1) return;
    for (const uint32_t pc : {static_cast<uint32_t>(kHurt), static_cast<uint32_t>(kTouch), static_cast<uint32_t>(kEnd), static_cast<uint32_t>(kStep), static_cast<uint32_t>(kAnimate)})
        if (!rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where shared enemies expect it (%06X)\n", pc); return; }
    if (!rt_add_call_hook(kHurt, HurtHook) || !rt_add_call_hook(kTouch, TouchHook) || !rt_add_call_hook(kEnd, EndHook) || !rt_add_call_hook(kStep, StepHook))
        std::fprintf(stderr, "[coop] no hook left for shared enemies\n");
}

}  // namespace Foes
