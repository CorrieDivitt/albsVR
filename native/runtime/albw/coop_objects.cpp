// Online co-op's shared things (2026-12-18, the user: "the enemies match but nothing else does"). Two copies in the same area of
// the co-op save have the same map, so each thing in it can be named in both alike, and what a player does to one is done to
// the other copy's by the game's own routines:
//   - what stands in groups (pots, skulls, rocks, bushes, grass, small trees, pegs): one object of the game keeps up to 96 of them, each with
//     its number in the map and a state. Each copy sends the numbers of those that no longer stand; another copy breaks its own
//     (with the game's sounds, shards and finds, its player's own), or takes it away quietly when it was picked up, or when this
//     player comes into the area later;
//   - things with named states (torches, levers, signs, gravestones, ice): sent as the state's number, with how often the thing left its
//     rest, so that a torch that has burnt down is not lit again by a copy where it burns a moment longer;
//   - what a saved flag remembers (chests, locked doors, cracked walls and floors, pieces of heart): the flag comes with the
//     shared progress (coop_share.cpp), but most of these look at it only as they are made. A chest is opened by its own routine;
//     the others are taken away and made anew from what the map said, as if the player had just come in;
//   - statues a player pushes: their place.
// What a player finds is his own; what must be found once (a chest's, a key) is counted in coop_share.cpp.
//
// PWR_COOP_OBJECTS=list: the area's objects in the log, and each change of their states; =off: nothing shared (tests).
// PWR_COOP_WARP=<s>:<course>/<area>[/<entrance>][,...], PWR_COOP_LINK=<s>:<x>/<y>/<z>[,...]: at that time on the state's clock the
// game goes there, Link stands there; PWR_COOP_TURN=<s>:<kind>:<state>[,...]: the first such thing turns to that state, as if this
// player had done it (tests).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "coop.h"
#include "coop_net.h"
#include "coop_objects.h"
#include "cpu.h"
#include "release.h"

extern "C" {
uint32_t k_region_state(uint32_t addr);
unsigned albw_state_loads(void);
double albw_test_clock(double);
}

namespace Objects {
namespace {

// ---- the game (North American addresses; release.h finds the European and Japanese ones), as its code has them ----
//   the world's actor list: coop_foes.cpp. An actor: +8 where it started, +0x2CC its handle, +0x2D0 its kind's profile (+8 its
//   number, +0x10 its name), +0x2D7 set: gone, and cleared away by the game; +0x3D0 its place. Its flags (0x588BF0 reads one,
//   0x588C14 sets one): their kinds in the bytes at +0x34, their numbers in the halves at +0x36; a chest sets the second
//   once it is open, a wall the first as it breaks
//   0x4C4884  makes an actor: (world, what it is to be, how): the second 0x2C4 bytes, the profile first, then the place; 0x4C43E0
//             puts one in the world's queue, to be made in its turn
//   a state machine (sead's): +4 the state's number, +8 how many there are, +0xC their names (0x24 bytes each, the text at +4),
//             +0x14 whose it is. 0x657070 changes the state: (machine, number), leaving the old one and entering the new as always
//   Link: +0x620 the handle of what he carries
//   0x326324  opens a chest: (chest, where to put what it holds); +0x475 set: open
//   groups: +0x478 how many, +0x480 each one's record in the map (its number first). Their updates (method 7) tell what they
//             keep for each: the table below, from each update's own code. 0x237288 cuts grass: (group, which, how: 1 a blade, 5
//             without a sound)
constexpr GameAddr kWorld{0x00706E20u}, kEvents{0x0070B728u}, kMake{0x004C4884u}, kQueue{0x004C43E0u}, kChange{0x00657070u}, kOpen{0x00326324u}, kCut{0x00237288u};
constexpr uint32_t kActorList = 0x0003DBBCu, kDescription = 0x2C4;
constexpr uint32_t OStart = 0x08, OFlagKinds = 0x34, OFlags = 0x36, OHandle = 0x2CC, OProfile = 0x2D0, OGone = 0x2D7, OPlace = 0x3D0, OOpened = 0x475,
                   OCount = 0x478, ORecords = 0x480, LCarried = 0x620;
constexpr uint32_t MNow = 4, MCount = 8, MStates = 0xC, MOwner = 0x14, kStateSize = 0x24;
constexpr uint32_t kScratch = 0x18200000u + 0xFE000;   // (coop.cpp's block: between its tunics and its heaps)

struct Group {
    GameAddr update;                     // the method that tells it
    uint32_t count, items, size;         // where its items' number and first one are, and an item's size
    uint32_t whole;                      // the states of one that stands, a bit each
    uint8_t broken, quiet;               // the states that break it, and take it away (0: through 0x237288)
    bool lifts;                          // a player can pick it up
};
constexpr Group kGroups[] = {
    {{0x004BA6BCu}, 0x620, 0x624, 0x104, 1u << 0 | 1u << 3, 1, 2, true},       // pots, skulls (3: it shakes)
    {{0x004D5FD4u}, 0x620, 0x624, 0x118, 1u << 0 | 1u << 1, 2, 2, true},       // rocks (1: it shakes)
    {{0x002395CCu}, 0x62C, 0x630, 0x0D8, 1u << 0, 1, 2, false},                // small trees
    {{0x00235ED4u}, 0x630, 0x634, 0x104, 1u << 0 | 1u << 1 | 1u << 3 | 1u << 4, 0, 0, true},   // bushes, grass, lawns
    {{0x0027C590u}, 0x624, 0x628, 0x028, 1u << 0, 1, 1, false},                // pegs
};
struct Turning { const char* kind; const char* rest; const char* news[3]; };   // (a kind by how its name begins)
constexpr Turning kTurning[] = {
    {"MojSwitchCandle", "Wait", {"Burn"}},
    {"MojSignboard", "Normal", {"Cut", "Fire", "Broken"}},
    {"MojTomb", "Close", {"Move", "Open"}},
    {"MojIceCube", "Wait", {"Melt"}},
    {"MojIcePillar", "Sleep", {"Melt", "Break"}},
    {"MojWindowSunlight", "Wait", {"Breaking", "Broken"}},
    {"MojSwitchPull", "Wait", {"End"}},
    {"MojSwitchTongue", "Wait", {"End"}},
};
constexpr const char* kRebuilt[] = {"MojWallBreak", "MojFloorBreak", "MojDoorKey", "MojDoorBoss", "MojDoorHyruleSmall", "MojDoorOre", "MojHeartPiece", "MojHeartContainer",
                                    "MojBoardFall", "MojBoardHook", "MojCubeBreak", "MojCurtain", "ObjKeySmall"};
constexpr const char* kPushed[] = {"MojPushPull", "MojWaterMoveStatue"};

bool Heap(uint32_t p) { return p >= 0x08000000u && p < 0x1F000000u && !(p & 3) && k_region_state(p) != 0; }
bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
int Mode() { static const int m = [] { const char* e = std::getenv("PWR_COOP_OBJECTS"); return !e ? 0 : !std::strcmp(e, "off") ? 2 : 1; }(); return m; }
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
float F(uint32_t a) { float v; std::memcpy(&v, g_mem + a, 4); return v; }
void PutF(uint32_t a, float v) { std::memcpy(g_mem + a, &v, 4); }
bool Begins(const std::string& name, const char* with) { return name.compare(0, std::strlen(with), with) == 0; }
std::string Text(uint32_t t) {
    std::string n;
    if (t < 0x00100000u || !k_region_state(t)) return n;
    for (uint32_t i = 0; i < 48 && g_mem[t + i] > 32 && g_mem[t + i] < 127; i++) n += static_cast<char>(g_mem[t + i]);
    return n;
}
std::string StateName(uint32_t m, uint32_t i) {   // without the "cState_" they all begin with
    const std::string n = Text(rd32(rd32(m + MStates) + i * kStateSize + 4));
    return Begins(n, "cState_") ? n.substr(7) : std::string();
}
uint32_t Machine(uint32_t a) {   // an actor's state machine (0: none)
    for (uint32_t m = a + 0x100; m < a + 0xA00 && k_region_state(m + 0x24); m += 4) {
        if (rd32(m + MOwner) != a) continue;
        const uint32_t n = rd32(m + MCount);
        if (n && n <= 100 && Heap(rd32(m + MStates)) && !StateName(m, 0).empty()) return m;
    }
    return 0;
}
uint32_t NameOf(uint32_t kind, uint32_t at) {   // a thing's name: its kind and where the map has it (at: that place), the same in every copy
    uint32_t h = 0x811C9DC5u;
    const auto add = [&](uint32_t v) { for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 0x01000193u; } };
    add(kind);
    for (uint32_t i = 0; i < 3; i++) add(static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(F(at + i * 4), -1e5f, 1e5f) * 32.f))));
    return h ? h : 1;
}

// ---- the area's things ----
struct Thing {
    uint32_t handle = 0, name = 0, machine = 0;
    std::string kind;
    const Group* group = nullptr;
    const Turning* turning = nullptr;
    bool rebuilt = false, chest = false, pushed = false;
    int state = -2;                       // (as last seen)
    int frames = 0;                       // since it is there: an area's rooms come one by one
    uint32_t rest = 0, news = 0;          // its states, a bit each
    uint8_t turns = 0;                    // how often it left its rest (or was pushed) since this player came in
    float place[3]{};
    double put_at = 0;
};
std::unordered_map<uint32_t, Thing> things;                           // by actor
std::unordered_map<uint32_t, std::vector<uint8_t>> made;              // what each was made from, by name
std::unordered_set<uint32_t> standing_not, taken;                     // the group items that no longer stand here, and those of them picked up
struct Flag { uint32_t kind, index; };
std::vector<Flag> flags;                                              // came with the shared progress, not looked at yet
struct Again { uint32_t name; int frames; };
std::vector<Again> again;                                             // taken away, to be made anew

struct Turned { uint8_t state = 0, turns = 0; };
struct Pushed_ { float place[3]{}; uint8_t turns = 0; };
struct Their {
    int course = -1; uint32_t stage = 0; int visit = -1;
    std::unordered_map<uint32_t, bool> items;                         // (true: picked up)
    std::unordered_map<uint32_t, Turned> turned;
    std::unordered_map<uint32_t, Pushed_> pushed;
} theirs[CoopNet::kPlayers];

bool on_ = false, changed = false, picks_up = false;
int self = -1, course = -1, visit = 0, frames_here = 0;
uint32_t stage = ~0u;
double sent = 0;

uint32_t Item(uint32_t a, const Group& g, uint32_t i) {   // a group's item (0: not there)
    const uint32_t first = rd32(a + g.items);
    return Heap(first) && i < rd32(a + g.count) && k_region_state(first + i * g.size) ? first + i * g.size : 0;
}
uint32_t Number(uint32_t a, uint32_t i) {   // its number in the map (0: none)
    const uint32_t list = rd32(a + ORecords);
    if (!Heap(list) || i >= rd32(a + OCount)) return 0;
    const uint32_t r = rd32(list + i * 4);
    return Heap(r) ? rd32(r) & 0x7FFF : 0;
}

void Look() {
    const uint32_t world = rd32(kWorld);
    if (!Heap(world)) return;
    const uint32_t first = rd32(world + kActorList + 4), end = rd32(world + kActorList + 0xC);
    if (!Heap(first) || end < first || end - first > 0x4000) return;
    for (auto it = things.begin(); it != things.end();) {
        if (g_mem[it->first + OGone] || rd32(it->first + OHandle) != it->second.handle) {
            if (Mode() == 1) std::fprintf(stderr, "[objects] %s %08x gone\n", it->second.kind.c_str(), it->first);
            it = things.erase(it);
        } else ++it;
    }
    for (uint32_t slot = first; slot < end; slot += 4) {
        const uint32_t a = rd32(slot);
        if (!Heap(a) || g_mem[a + OGone]) continue;
        const uint32_t handle = rd32(a + OHandle), profile = rd32(a + OProfile);
        if (!handle || first + (handle >> 22) * 4 != slot || things.count(a) || profile < 0x00100000u || (profile & 3) || !k_region_state(profile)) continue;
        Thing t;
        t.handle = handle;
        t.kind = Text(rd32(profile + 0x10));
        t.name = NameOf(rd32(profile + 8), a + OStart);
        std::memcpy(t.place, g_mem + a + OPlace, 12);
        if (Begins(t.kind, "Mass") && k_region_state(rd32(a) + 0x1C)) {
            const uint32_t update = rd32(rd32(a) + 0x1C);
            for (const Group& g : kGroups) if (update == g.update) t.group = &g;
        }
        for (const Turning& k : kTurning) if (Begins(t.kind, k.kind)) t.turning = &k;
        for (const char* k : kRebuilt) t.rebuilt = t.rebuilt || Begins(t.kind, k);
        for (const char* k : kPushed) t.pushed = t.pushed || Begins(t.kind, k);
        t.chest = Begins(t.kind, "MojTreasureBox");
        if (t.turning || Mode() == 1) t.machine = Machine(a);
        for (uint32_t i = 0; t.machine && t.turning && i < std::min(rd32(t.machine + MCount), 32u); i++) {
            const std::string n = StateName(t.machine, i);
            if (n == t.turning->rest) t.rest |= 1u << i;
            for (const char* w : t.turning->news) if (w && n == w) t.news |= 1u << i;
        }
        if (Mode() == 1) {
            std::string states;
            for (uint32_t i = 0; t.machine && i < rd32(t.machine + MCount); i++) states += " " + StateName(t.machine, i);
            std::fprintf(stderr, "[objects] %s kind %u %08x (%08x) at %.2f %.2f %.2f, flags %u:%u %u:%u:%s\n", t.kind.c_str(), rd32(profile + 8), a, t.name, t.place[0], t.place[1], t.place[2],
                         g_mem[a + OFlagKinds], rd16(a + OFlags), g_mem[a + OFlagKinds + 1], rd16(a + OFlags + 2), states.c_str());
        }
        things.emplace(a, t);
    }
}

void Mine() {   // what is not as the map has it here
    for (auto& [a, t] : things) {
        t.frames++;
        if (t.group) {
            const uint32_t n = std::min(rd32(a + t.group->count), 256u);
            for (uint32_t i = 0; i < n; i++) {
                const uint32_t at = Item(a, *t.group, i), id = Number(a, i);
                if (!at || !id) continue;
                const uint8_t s = g_mem[at];
                if (s < 32 && (t.group->whole >> s & 1)) continue;
                if (!standing_not.insert(id).second) continue;
                if (t.group->lifts && picks_up) taken.insert(id);
                changed = true;
                if (Trace()) std::fprintf(stderr, "[coop] %s %u %s (state %u)\n", t.kind.c_str(), id, taken.count(id) ? "picked up" : "no longer stands", s);
            }
        }
        if (t.machine) {
            const int s = static_cast<int8_t>(g_mem[t.machine + MNow]);
            if (s != t.state) {
                if (Mode() == 1 && s >= 0) std::fprintf(stderr, "[objects] %.2f %s %08x: %s\n", albw_test_clock(0), t.kind.c_str(), a, StateName(t.machine, static_cast<uint32_t>(s)).c_str());
                if (t.turning && s >= 0 && s < 32 && (t.news >> s & 1) && (t.state < 0 || t.rest >> t.state & 1) && t.turns < 255) t.turns++, changed = true;
                t.state = s;
            }
        }
        if (t.pushed) {
            float d = 0;
            for (uint32_t i = 0; i < 3; i++) d += std::fabs(F(a + OPlace + i * 4) - t.place[i]);
            if (d > .004f && std::isfinite(d)) {
                std::memcpy(t.place, g_mem + a + OPlace, 12);
                if (Now() - t.put_at > .3 && t.turns < 255) t.turns += t.turns == 0 || Now() - t.put_at > 1.5, t.put_at = 0, changed = true;
            }
        }
    }
}

// ---- what the others did, done here ----
void Break(uint32_t a, const Thing& t, uint32_t i, bool quiet) {
    const Group& g = *t.group;
    if (g.broken) g_mem[Item(a, g, i)] = quiet ? g.quiet : g.broken;
    else Coop::CallGame(kCut, a, i, quiet ? 5 : 1, 0);
}
void Theirs() {
    for (int p = 0; p < CoopNet::kPlayers; p++) {
        const Their& w = theirs[p];
        if (p == self || w.course != course || w.stage != stage) continue;
        for (auto& [a, t] : things) {
            const bool late = t.frames < 90;   // (this player just came to it: what was broken before makes no noise)
            if (t.group && !w.items.empty()) {
                const uint32_t n = std::min(rd32(a + t.group->count), 256u);
                for (uint32_t i = 0; i < n; i++) {
                    const uint32_t id = Number(a, i);
                    if (!id || standing_not.count(id)) continue;
                    const auto it = w.items.find(id);
                    const uint32_t at = it == w.items.end() ? 0 : Item(a, *t.group, i);
                    if (!at) continue;
                    standing_not.insert(id);
                    if (it->second) taken.insert(id);
                    changed = true;
                    if (g_mem[at] < 32 && (t.group->whole >> g_mem[at] & 1)) Break(a, t, i, late || it->second);
                    if (Trace()) std::fprintf(stderr, "[coop] %s %u %s by player %d\n", t.kind.c_str(), id, it->second ? "taken" : "broken", p);
                }
            }
            if (t.turning && t.machine) {
                const auto it = w.turned.find(t.name);
                if (it != w.turned.end() && it->second.turns > t.turns) {
                    const uint8_t s = it->second.state;
                    t.turns = it->second.turns;
                    changed = true;
                    if (s < rd32(t.machine + MCount) && s < 32 && (t.news >> s & 1) && t.state >= 0 && (t.rest >> t.state & 1)) {
                        Coop::CallGame(kChange, t.machine, s, 0, 0);
                        t.state = static_cast<int8_t>(g_mem[t.machine + MNow]);
                        if (Trace()) std::fprintf(stderr, "[coop] %s: %s, as with player %d\n", t.kind.c_str(), StateName(t.machine, s).c_str(), p);
                    }
                }
            }
            if (t.pushed) {
                const auto it = w.pushed.find(t.name);
                if (it != w.pushed.end() && (it->second.turns > t.turns || (it->second.turns == t.turns && t.put_at > 0))) {
                    for (uint32_t i = 0; i < 3; i++) {
                        const float from = F(a + OPlace + i * 4), to = it->second.place[i];
                        PutF(a + OPlace + i * 4, late || std::fabs(to - from) > 1.5f ? to : from + (to - from) * .4f);
                        t.place[i] = F(a + OPlace + i * 4);
                    }
                    t.turns = it->second.turns;
                    t.put_at = Now();
                }
            }
        }
    }
}
void Flags() {   // the flags that came: whose they are here, and that one done with
    for (const Flag& f : flags) {
        for (auto& [a, t] : things) {
            const auto has = [&](uint32_t i) { return g_mem[a + OFlagKinds + i] == f.kind && rd16(a + OFlags + i * 2) == f.index; };
            if (!(t.chest ? has(1) : t.rebuilt && (has(0) || has(1)))) continue;   // (a wall has its one flag first)
            if (t.chest) {
                if (g_mem[a + OOpened]) continue;
                if (Trace()) std::fprintf(stderr, "[coop] %s opened, as another player did\n", t.kind.c_str());
                Coop::CallGame(kOpen, a, kScratch, 0, 0);
            } else if (made.count(t.name)) {
                if (Trace()) std::fprintf(stderr, "[coop] %s made anew: another player is done with it\n", t.kind.c_str());
                g_mem[a + OGone] = 1;
                again.push_back({t.name, 3});
            }
        }
    }
    flags.clear();
    for (auto it = again.begin(); it != again.end();) {
        if (--it->frames > 0) { ++it; continue; }   // (the game has cleared the old one away)
        std::memcpy(g_mem + kScratch, made[it->name].data(), kDescription);
        Coop::CallGame(kQueue, rd32(kWorld), kScratch, 0, 0);
        it = again.erase(it);
    }
}

void MakeHook(CPU* c) {   // an actor is made: what from, for those that may be made anew
    const uint32_t d = c->r[1], profile = d >= 0x08000000u && k_region_state(d) ? rd32(d) : 0;
    if (profile < 0x00100000u || (profile & 3) || !k_region_state(profile)) return;
    const std::string kind = Text(rd32(profile + 0x10));
    for (const char* k : kRebuilt) {
        if (!Begins(kind, k)) continue;
        if (made.size() > 512) made.clear();
        made[NameOf(rd32(profile + 8), d + 4)].assign(g_mem + d, g_mem + d + kDescription);
        return;
    }
}

// ---- messages ----
#pragma pack(push, 1)
struct Head { uint8_t kind, course; uint32_t stage; uint8_t visit; uint16_t items; uint8_t turned, pushed; };
struct TurnedMsg { uint32_t name; uint8_t state, turns; };
struct PushedMsg { uint32_t name; float place[3]; uint8_t turns; };
#pragma pack(pop)
constexpr size_t kMostItems = 380, kMostTurned = 30, kMostPushed = 10;
static_assert(sizeof(Head) + kMostItems * 2 + kMostTurned * sizeof(TurnedMsg) + kMostPushed * sizeof(PushedMsg) <= CoopNet::kStateMax, "too long for a message");

void Send() {
    if (Now() - sent < (changed ? .05 : .5)) return;
    sent = Now();
    changed = false;
    static std::vector<uint8_t> m;
    m.resize(sizeof(Head));
    Head h{KindObjects, static_cast<uint8_t>(course), stage, static_cast<uint8_t>(visit), 0, 0, 0};
    const auto add = [&](const void* p, size_t n) { m.insert(m.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    for (const uint32_t id : standing_not) {
        if (h.items >= kMostItems) break;
        const uint16_t v = static_cast<uint16_t>(id | (taken.count(id) ? 0x8000u : 0));
        add(&v, 2);
        h.items++;
    }
    for (const auto& [a, t] : things) if (t.turning && t.machine && t.turns && h.turned < kMostTurned) {
        const TurnedMsg o{t.name, static_cast<uint8_t>(g_mem[t.machine + MNow]), t.turns};
        add(&o, sizeof o);
        h.turned++;
    }
    for (const auto& [a, t] : things) if (t.pushed && t.turns && h.pushed < kMostPushed) {
        PushedMsg o{t.name, {}, t.turns};
        std::memcpy(o.place, t.place, 12);
        add(&o, sizeof o);
        h.pushed++;
    }
    std::memcpy(m.data(), &h, sizeof h);
    CoopNet::Send(m.data(), static_cast<int>(m.size()));
}

// ---- tests ----
void Tests(uint32_t link) {
    static const char *warp = std::getenv("PWR_COOP_WARP"), *stand = std::getenv("PWR_COOP_LINK"), *turn = std::getenv("PWR_COOP_TURN");
    char* end;
    if (warp && *warp) {
        const double when = std::strtod(warp, &end);
        if (*end == ':' && albw_test_clock(0) >= when) {
            uint32_t to[4] = {};
            for (int i = 0; i < 3 && (i == 0 || *end == '/'); i++) to[i] = static_cast<uint32_t>(std::strtol(end + 1, &end, 10));
            std::memcpy(g_mem + kScratch, to, sizeof to);
            if (Coop::CallGame(GameAddr{0x004EF418u}, rd32(GameAddr{0x00709DF8u}), kScratch, 0, 0)) {   // (not while Link walks in: again)
                warp = *end == ',' ? end + 1 : "";
                std::fprintf(stderr, "[objects] %.2f test: to area %u/%u by entrance %u\n", albw_test_clock(0), to[0], to[1], to[2]);
            }
        }
    }
    if (turn && *turn) {
        const double when = std::strtod(turn, &end);
        char kind[48] = "", state[32] = "";
        int used = 0;
        if (*end == ':' && albw_test_clock(0) >= when && std::sscanf(end, ":%47[^:]:%31[^,]%n", kind, state, &used) == 2) {
            turn = end[used] == ',' ? end + used + 1 : "";
            for (auto& [a, t] : things) {
                const uint32_t m = t.kind == kind ? Machine(a) : 0;
                uint32_t i = 0;
                while (m && i < rd32(m + MCount) && StateName(m, i) != state) i++;
                if (!m || i >= rd32(m + MCount) || g_mem[m + MNow] == i) continue;
                std::fprintf(stderr, "[objects] %.2f test: %s to %s\n", albw_test_clock(0), kind, state);
                Coop::CallGame(kChange, m, i, 0, 0);
                break;
            }
        }
    }
    if (stand && *stand) {
        const double when = std::strtod(stand, &end);
        if (*end == ':' && albw_test_clock(0) >= when) {
            for (uint32_t i = 0; i < 3 && (i == 0 || *end == '/'); i++) PutF(link + OPlace + i * 4, std::strtof(end + 1, &end));
            stand = *end == ',' ? end + 1 : "";
            std::fprintf(stderr, "[objects] %.2f test: Link put at %.2f %.2f %.2f\n", albw_test_clock(0), F(link + OPlace), F(link + OPlace + 4), F(link + OPlace + 8));
        }
    }
}

}  // namespace

void FlagCame(uint32_t kind, uint32_t index) { if (Mode() != 2) flags.push_back({kind, index}); }

void Frame(const Share::Spot& h, bool on, int self_, uint32_t) {
    static unsigned loads;
    Tests(h.player);
    const bool reloaded = loads != albw_state_loads();
    loads = albw_state_loads();
    if (reloaded || h.course != course || h.stage != stage || self_ != self || on != on_) {   // another area: all anew
        if (reloaded || h.course != course || h.stage != stage) frames_here = 0;
        if (reloaded) made.clear();   // (what those point to was this game's before the state)
        things.clear(); standing_not.clear(); taken.clear(); flags.clear(); again.clear();
        course = h.course; stage = h.stage; self = self_; on_ = on;
        visit = (visit + 1) & 255;
        changed = true;
        if (Mode() == 1) std::fprintf(stderr, "[objects] area %d/%u\n", course, stage);
    }
    if ((!on_ && Mode() != 1) || Mode() == 2) return;
    frames_here++;
    Look();
    {   // (as he picks one up, it is in his hands the frame it no longer stands)
        static uint32_t was;
        const uint32_t carried = rd32(h.player + LCarried);
        picks_up = carried != 0 && was == 0;
        was = carried;
    }
    Mine();
    if (!on_) return;
    if (rd32(rd32(kEvents) + 0x44) == 0 && frames_here > 5) {   // (a story scene runs: after it)
        Flags();
        Theirs();
    }
    Send();
}
void Came(int p, const std::vector<uint8_t>& raw) {
    Head h;
    if (!on_ || p == self || raw.size() < sizeof h) return;
    std::memcpy(&h, raw.data(), sizeof h);
    if (h.items > kMostItems || h.turned > kMostTurned || h.pushed > kMostPushed || raw.size() != sizeof h + h.items * 2u + h.turned * sizeof(TurnedMsg) + h.pushed * sizeof(PushedMsg)) return;
    Their& t = theirs[p];
    t.course = h.course; t.stage = h.stage; t.visit = h.visit;
    t.items.clear(); t.turned.clear(); t.pushed.clear();
    const uint8_t* at = raw.data() + sizeof h;
    for (int i = 0; i < h.items; i++, at += 2) { uint16_t v; std::memcpy(&v, at, 2); t.items[v & 0x7FFFu] = v >> 15; }
    for (int i = 0; i < h.turned; i++, at += sizeof(TurnedMsg)) { TurnedMsg m; std::memcpy(&m, at, sizeof m); t.turned[m.name] = {m.state, m.turns}; }
    for (int i = 0; i < h.pushed; i++, at += sizeof(PushedMsg)) {
        PushedMsg m;
        std::memcpy(&m, at, sizeof m);
        Pushed_ o;
        std::memcpy(o.place, m.place, 12);
        o.turns = m.turns;
        if (std::isfinite(o.place[0]) && std::isfinite(o.place[1]) && std::isfinite(o.place[2])) t.pushed[m.name] = o;
    }
}
void Gone(int p) { theirs[p] = Their(); }

void Install() {
    if (!Share::On() && Mode() != 1) return;
    for (const uint32_t pc : {static_cast<uint32_t>(kMake), static_cast<uint32_t>(kQueue), static_cast<uint32_t>(kChange), static_cast<uint32_t>(kOpen), static_cast<uint32_t>(kCut)})
        if (!rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where shared things expect it (%06X)\n", pc); return; }
    if (!rt_add_call_hook(kMake, MakeHook)) std::fprintf(stderr, "[coop] no hook left for shared things\n");
}
}  // namespace Objects
