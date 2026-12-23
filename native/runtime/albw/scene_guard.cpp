// OBJFIX: the guard of the game's scene command list (on unless PWR_ALBW_SCENE_GUARD=0).
// The game writes each frame's scene into one of two buffers of 0x57000 bytes (object *(S+0x40), S = *0x70B960; USA code.bin, see bufdiag.cpp for the offsets)
// and never looks at the end. The neighbour copies' draw items overran it and wiped the other half's record (BUFDIAG1: the sky-blue picture). Here an item of
// OURS (its model in the neighbour block) is not drawn when it could reach into the part kept for the game's items. A game item is never refused. A refused
// item's draw routine (the item's vtable +8) returns 0, the game's own "not drawn" answer (the walk 0x130160 / 0x1304F0 then keeps its previous item).
// Two levels:
//  - the plan: before each list's items are drawn, from the items in the walk's array and the bytes per item measured on the lists before: whole units (one area's small objects, or one area's land) are left out, the farthest areas'
//    objects first, then the farthest land, never an area next to Link; a unit comes back only after it has fitted with room to spare for a second (hysteresis);
//  - the hard stop (the safety net): at each of our items, the write pointer against the end minus the reserve for the game's items still to come.
// PWR_ALBW_SCENE_GUARD_LOG=1: one line a second with the list's bytes.
#include "albw.h"
#include "cpu.h"
#include "release.h"
#include "scene_guard.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
uint32_t k_region_state(uint32_t addr);
int rt_add_call_hook(uint32_t pc, void (*fn)(CPU*));
int rt_has_code(uint32_t pc);
unsigned albw_neighbour_frame(void);
}

namespace {
constexpr uint32_t kBlockLo = 0x18800000u, kBlockHi = 0x1C000000u;   // neighbours.cpp's kBlock
// The reserve (BUFDIAG1's measured numbers, and this file's own log): the game's items are 427-431 bytes on average (98-116 of them; more while two areas are
// loaded), ours 304-330; a list's other bytes are under 400.
// (600 bytes and 16 KB of slack were tried first: the plan then had 257 KB for our items, where the table view's own 771 items take 254 KB)
constexpr uint32_t kGameItem = 500u;     // kept for each game item still to come (the average plus 16 %; one of 3.7 KB has been seen: the tail holds it)
constexpr uint32_t kGameSpare = 8u;      // and for this many more game items than were seen
constexpr uint32_t kTail = 0x2000u;      // and for the list's end and the small blocks the walk copies between layers
constexpr uint32_t kOursItemFloor = 0x1000u;   // an item of ours is taken to need this much at least (or the largest one seen)
constexpr uint32_t kSlack = 0x2000u;     // the plan stays this far below the hard stop
constexpr uint32_t kHyst = 0x3000u;      // a unit comes back when it fits with this much to spare ...
constexpr unsigned kBackFrames = 60, kBackAgainFrames = 600;   // ... for this many lists (longer when it was left out again soon after coming back)
constexpr float kDefaultBytes = 340.f;   // per item of ours before one of the unit's has been measured

bool Off() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_SCENE_GUARD"); return e && *e == '0'; }(); return v; }
bool StatsLog() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_SCENE_GUARD_LOG"); return e && *e == '1'; }(); return v; }

std::mutex g_lock;
std::atomic<unsigned> g_land_out[512];   // per area: the frame (+ 1) an item of its land was last refused (NATIVE4: its record waits)
void LandOut(int key) { if (key >= 0 && !(key & 1) && key / 2 < 512) g_land_out[key / 2].store(albw_neighbour_frame() + 1); }
bool Ok(uint32_t a, uint32_t n = 4) { return a >= 0x00100000u && k_region_state(a) && k_region_state(a + n - 1); }
uint32_t R(uint32_t a) { return Ok(a) ? rd32(a) : 0u; }
bool InBlock(uint32_t p) { return p >= kBlockLo && p < kBlockHi; }
uint32_t SceneS() { const uint32_t s = R(Rel(0x0070B960u)); return Ok(s, 0x2890) ? s : 0u; }
uint32_t SceneObj() { const uint32_t s = SceneS(); return s ? R(s + 0x40) : 0u; }
uint32_t BufSize() { const uint32_t v = R(Rel(0x0069C64Cu)); return v >= 0x10000u && v <= 0x400000u ? v : 0x57000u; }   // (the game's table of list sizes)
uint32_t FindRec(uint32_t name) {
    if (!name) return 0;
    uint32_t r = R(Rel(0x0079CAB8u) + 0x1Cu + 4u * (name & 0x1Fu));
    for (int i = 0; i < 64 && r && Ok(r, 0x44); i++) { if (rd32(r) == name) return r; r = rd32(r + 0x40); }
    return 0;
}

// the slots, asked for once a frame
AlbwGuardSlot g_slots[64];
int g_nslots;
unsigned g_slots_frame = ~0u;
void Slots() {
    const unsigned f = albw_neighbour_frame();
    if (f == g_slots_frame) return;
    const int n = albw_neighbour_guard_slots(g_slots, 64);
    if (n >= 0) { g_nslots = n; g_slots_frame = f; }
}

struct Unit {
    uint32_t n = 0, hard = 0, skipped = 0;   // this list: its items, those the hard stop refused, those the plan left out
    uint64_t bytes = 0;                      // this list: the bytes of those drawn
    uint32_t last_n = 0;
    float bpi = kDefaultBytes, dist = 0;
    bool out = false, near_link = false, seen = false;
    unsigned fit = 0, back_at = 0, need_fit = kBackFrames;
    char name[24] = {};
};
std::map<int, Unit> g_units;             // key: area * 2 + (1: small objects, 0: land)
struct List {
    int half = -1;
    uint32_t start = 0, game_n = 0, ours_n = 0;
    uint64_t game_b = 0, ours_b = 0;
    uint32_t last_p = 0;                 // the pointer at the last drawn item's entry
    int last_class = -1;                 // 0 the game's, 1 ours
    int last_key = -1;
    uint32_t hard = 0, skipped = 0;
} g_list;
uint32_t g_prev_game_n = 0;
uint32_t g_walk_game_total = 0, g_walk_game_seen = 0;
uint32_t g_max_game_item = 0, g_max_ours_item = 0, g_peak_used = 0;
uint64_t g_hard_total = 0;
bool g_told_out = false;
std::string g_told_set;
unsigned g_told_frame = 0, g_stats_frame = 0;
bool g_told_zero[2];

void Credit(uint32_t now) {   // the bytes written since the last drawn item's entry are that item's
    List& l = g_list;
    if (!l.last_p || now < l.last_p || now - l.last_p >= 0x40000u) return;
    const uint32_t d = now - l.last_p;
    if (l.last_class == 1) { l.ours_b += d; if (l.last_key >= 0) g_units[l.last_key].bytes += d; g_max_ours_item = std::max(g_max_ours_item, d); }
    else if (l.last_class == 0) { l.game_b += d; g_max_game_item = std::max(g_max_game_item, d); }
    l.last_p = 0;
}

// the unit of an item of ours: which slot holds its model
int UnitOf(uint32_t item, uint32_t model) {
    Slots();
    const uint32_t a = InBlock(model) ? model : item;
    for (int i = 0; i < g_nslots; i++) {
        const AlbwGuardSlot& s = g_slots[i];
        if (a < s.base || a >= s.base + s.size) continue;
        const int key = s.area * 2 + (model != s.land ? 1 : 0);
        Unit& u = g_units[key];
        u.dist = s.dist; u.near_link = s.near_link != 0;
        if (!u.name[0]) std::memcpy(u.name, s.name, sizeof u.name);
        return key;
    }
    return -1;
}

void Refuse(CPU* c) {   // the routine returns 0 at once: not drawn
    c->r[0] = 0;
    c->thumb = c->r[14] & 1;
    c->r[15] = c->r[14] & ~1u;
}

void ItemHook(CPU* c) {   // an item's draw: r0 = the item, r2 = the command writer (its first word: the write pointer)
    const uint32_t item = c->r[0], writer = c->r[2], obj = SceneObj();
    if (!obj || !Ok(writer) || !Ok(obj + 0x28, 0x20)) return;
    const uint32_t p = rd32(writer), size = BufSize();
    int half = -1;
    for (int h = 0; h < 2; h++) { const uint32_t b = R(obj + 0x38 + 4 * h); if (b && p >= b && p - b < size + 0x380u) half = h; }
    if (half < 0) return;   // (another list: not the scene's)
    std::lock_guard<std::mutex> g(g_lock);
    List& l = g_list;
    const uint32_t start = R(obj + 0x38 + 4 * half);
    if (l.half != half || l.start != start) { l = List{}; l.half = half; l.start = start; for (auto& [k, u] : g_units) { u.n = u.hard = u.skipped = 0; u.bytes = 0; } }
    Credit(p);
    const uint32_t model = R(item + 0x8c);
    if (!InBlock(item) && !InBlock(model)) {
        l.game_n++; g_walk_game_seen++;
        l.last_p = p; l.last_class = 0; l.last_key = -1;
        return;
    }
    const int key = UnitOf(item, model);
    Unit* u = key >= 0 ? &g_units[key] : nullptr;
    if (u) u->n++;
    l.ours_n++;
    if (!Off()) {
        if (u && u->out && !u->near_link) { u->skipped++; l.skipped++; LandOut(key); Refuse(c); return; }
        const uint32_t in_walk = g_walk_game_total > g_walk_game_seen ? g_walk_game_total - g_walk_game_seen : 0u;
        const uint32_t in_list = g_prev_game_n > l.game_n ? g_prev_game_n - l.game_n : 0u;
        const uint32_t reserve = (std::max(in_walk, in_list) + kGameSpare) * kGameItem + kTail;
        const uint32_t item_room = std::max(kOursItemFloor, g_max_ours_item + 0x400u);
        if (static_cast<uint64_t>(p - start) + item_room + reserve > size) { if (u) u->hard++; l.hard++; LandOut(key); Refuse(c); return; }
    }
    l.last_p = p; l.last_class = 1; l.last_key = key;
}

void Plan(uint32_t size, uint32_t game_n);
// 0x130160(S, writer, ..): the array it draws is *(S+0x2888) = {count, capacity, data}. Its items are counted before any is drawn; for the scene's list the plan is made here
void WalkHook(CPU* c) {
    std::lock_guard<std::mutex> g(g_lock);
    g_walk_game_total = g_walk_game_seen = 0;
    const uint32_t S = c->r[0], writer = c->r[1], arr = R(S + 0x2888), obj = SceneObj();
    if (!obj || !Ok(writer) || !Ok(obj + 0x28, 0x20) || !Ok(arr, 12)) return;
    const uint32_t n = rd32(arr), data = rd32(arr + 8), p = rd32(writer), size = BufSize();
    if (!n || n > 4096u || !Ok(data, n * 4u)) return;
    bool scene = false;
    for (int h = 0; h < 2; h++) { const uint32_t b = R(obj + 0x38 + 4 * h); scene |= b && p >= b && p - b < size; }
    std::map<int, uint32_t> ours;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t item = rd32(data + 4 * i);
        if (!Ok(item + 0x8c)) continue;
        const uint32_t model = rd32(item + 0x8c);
        if (!InBlock(item) && !InBlock(model)) { g_walk_game_total++; continue; }
        const int key = UnitOf(item, model);
        if (key >= 0) ours[key]++;
    }
    if (!scene || ours.empty() || Off()) return;
    if (g_list.half >= 0 && p >= g_list.start && p - g_list.start < size) return;   // (a later walk into the same list: the plan stands)
    for (auto& [k, u] : g_units) { u.n = 0; u.hard = u.skipped = 0; u.bytes = 0; }
    for (const auto& [k, cnt] : ours) g_units[k].n = cnt;
    Plan(size, std::max(g_walk_game_total, g_prev_game_n));
}
void ListWalkHook(CPU*) { std::lock_guard<std::mutex> g(g_lock); g_walk_game_total = g_walk_game_seen = 0; }   // 0x1304F0 (a linked list: the last list's count stands)

// the units in the order they are left out: small objects before land, the farthest first (one already out counts as 4 farther: no swapping)
std::vector<std::pair<int, Unit*>> Order() {
    std::vector<std::pair<int, Unit*>> v;
    for (auto& [k, u] : g_units) if (!u.near_link && u.seen) v.push_back({k, &u});
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
        if ((a.first & 1) != (b.first & 1)) return (a.first & 1) > (b.first & 1);
        const float da = a.second->dist + (a.second->out ? 4.f : 0.f), db = b.second->dist + (b.second->out ? 4.f : 0.f);
        if (da != db) return da > db;
        return a.first < b.first;
    });
    return v;
}
float Demand(const Unit& u) { return static_cast<float>(u.n ? u.n : u.last_n) * u.bpi; }

void Learn() {   // after a list: the units' places and bytes per item brought up to date
    Slots();
    for (auto it = g_units.begin(); it != g_units.end();) {   // units of areas no longer loaded are forgotten
        Unit& u = it->second;
        u.seen = false;
        for (int i = 0; i < g_nslots; i++) if (g_slots[i].area == it->first / 2) { u.seen = true; u.dist = g_slots[i].dist; u.near_link = g_slots[i].near_link != 0; }
        if (!u.seen) { it = g_units.erase(it); continue; }
        const uint32_t drawn = u.n > u.hard + u.skipped ? u.n - u.hard - u.skipped : 0u;
        if (drawn && u.bytes) u.bpi = static_cast<float>(u.bytes) / static_cast<float>(drawn);
        if (u.n) u.last_n = u.n;
        ++it;
    }
}

// before a list is drawn: which units are left out of it (u.n: their items in the walk about to run)
void Plan(uint32_t size, uint32_t game_n) {
    const unsigned f = albw_neighbour_frame();
    for (auto& [k, u] : g_units) { u.seen = true; if (u.near_link && u.out) { u.out = false; u.fit = 0; } }
    const int64_t budget = static_cast<int64_t>(size) - static_cast<int64_t>((game_n + kGameSpare) * kGameItem) - kTail - kSlack;
    float want = 0;
    for (auto& [k, u] : g_units) if (!u.out) want += static_cast<float>(u.n) * u.bpi;
    const auto order = Order();
    if (want > static_cast<float>(budget)) {
        for (const auto& [k, u] : order) {
            if (want <= static_cast<float>(budget) - kHyst / 2) break;
            if (u->out || !u->n) continue;
            u->out = true; u->fit = 0;
            u->need_fit = u->back_at && f - u->back_at < 300u ? kBackAgainFrames : kBackFrames;
            want -= static_cast<float>(u->n) * u->bpi;
        }
    } else {
        for (auto it = order.rbegin(); it != order.rend(); ++it) {   // the most wanted of those out comes back first
            Unit& u = *it->second;
            if (!u.out) continue;
            if (want + Demand(u) <= static_cast<float>(budget) - kHyst) { if (++u.fit >= u.need_fit) { u.out = false; u.fit = 0; u.back_at = f; } }
            else u.fit = 0;
            break;
        }
    }
}

void Tell(uint32_t used, uint32_t size) {
    const unsigned f = albw_neighbour_frame();
    uint32_t out_items = g_list.hard + g_list.skipped;
    std::string objs, land, hard;
    for (auto& [k, u] : g_units) {
        if (u.out) { std::string& s = k & 1 ? objs : land; const std::string one = std::string(" ") + u.name; if ((s + " ").find(one + " ") == std::string::npos) s += one; }
        if (u.hard) { hard += " "; hard += u.name; hard += k & 1 ? "(objects)" : "(land)"; }
    }
    const bool out = out_items > 0;
    const std::string set = "objects:" + objs + "; land:" + land;
    if ((out != g_told_out || (out && set != g_told_set)) && f - g_told_frame >= 60) {
        g_told_out = out; g_told_set = set; g_told_frame = f;
        if (out)
            std::fprintf(stderr, "albw: scene guard: LEAVING OUT (frame %u): %u of our %u items (%u by the plan, %u by the hard stop%s%s); the plan's areas: %s; list %u of %u bytes, game %u items %llu bytes\n",
                         f, out_items, g_list.ours_n, g_list.skipped, g_list.hard, hard.empty() ? "" : ":", hard.c_str(), set.c_str(), used, size, g_list.game_n, static_cast<unsigned long long>(g_list.game_b));
        else
            std::fprintf(stderr, "albw: scene guard: leaving nothing out again (frame %u): list %u of %u bytes, our %u items, game %u items\n", f, used, size, g_list.ours_n, g_list.game_n);
    }
    if (StatsLog() && f - g_stats_frame >= 60) {
        g_stats_frame = f;
        std::fprintf(stderr, "albw: scene guard: 1 s frame %u: used %u (peak %u) of %u; game %u items %llu B (largest item %u); ours %u items %llu B (largest %u), left out %u plan %u hard (%llu hard since start)\n",
                     f, used, g_peak_used, size, g_list.game_n, static_cast<unsigned long long>(g_list.game_b), g_max_game_item, g_list.ours_n, static_cast<unsigned long long>(g_list.ours_b),
                     g_max_ours_item, g_list.skipped, g_list.hard, static_cast<unsigned long long>(g_hard_total));
        g_peak_used = 0;
    }
}

void QueueHook(CPU* c) {   // 0x2FE918(object): a finished half is about to be queued
    const uint32_t obj = c->r[0];
    if (!obj || obj != SceneObj() || !Ok(obj + 0x28, 0x20)) return;
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t size = BufSize();
    for (int h = 0; h < 2; h++) {   // a record wiped: always said
        const uint32_t rec = FindRec(R(obj + 0x28 + 4 * h)), start = R(obj + 0x38 + 4 * h);
        const bool zero = start && (!rec || !R(rec + 4));
        if (zero && !g_told_zero[h]) std::fprintf(stderr, "albw: scene guard: LIST-ZERO frame %u half %c: the scene list's record is wiped (buffer %08x, record %08x)\n", albw_neighbour_frame(), 'A' + h, start, rec);
        g_told_zero[h] = zero;
    }
    const int half = g_list.half;
    if (half < 0 || half != 1 - static_cast<int>(rd8(obj + 0x44) & 1)) return;   // (no item drawn into the half now queued)
    const uint32_t end = R(obj + 0x30 + 4 * half), used = end - g_list.start;
    if (used >= 0x1000000u) return;
    Credit(end);
    g_peak_used = std::max(g_peak_used, used);
    g_hard_total += g_list.hard;
    Learn();
    Tell(used, size);
    g_prev_game_n = g_list.game_n;
    g_list.half = -1;
}

uint32_t g_fns[8];
int g_fn_n;
void Watch(uint32_t fn) {
    if (!fn || (fn & 1)) return;
    for (int i = 0; i < g_fn_n; i++) if (g_fns[i] == fn) return;
    if (g_fn_n >= 8 || !rt_has_code(fn)) return;
    g_fns[g_fn_n++] = fn;
    if (!rt_add_call_hook(fn, ItemHook)) std::fprintf(stderr, "albw: scene guard: item draw routine %08x NOT watched (no hook left): items of this kind are not guarded\n", fn);
    else std::fprintf(stderr, "albw: scene guard: item draw routine %08x watched\n", fn);
}
void DrawAdd(CPU* c) {   // 0x12F880(S, item): an item class not seen before has its draw routine watched
    const uint32_t item = c->r[1];
    const uint32_t vt = R(item), fn = vt ? R(vt + 8) : 0;
    Watch(fn);
}
}   // namespace

extern "C" int albw_scene_guard_land_out(int area) {
    if (area < 0 || area >= 512) return 0;
    const unsigned v = g_land_out[area].load();
    return v && albw_neighbour_frame() + 1 - v < 120u;
}

extern "C" void albw_scene_guard_install(void) {
    const uint32_t queue = Rel(0x002FE918u), walk = Rel(0x00130160u), list = Rel(0x001304F0u), add = Rel(0x0012F880u);
    if (!rt_has_code(queue) || !rt_has_code(walk) || !rt_has_code(list) || !rt_has_code(add) || !rt_add_call_hook(queue, QueueHook) || !rt_add_call_hook(walk, WalkHook) ||
        !rt_add_call_hook(list, ListWalkHook) || !rt_add_call_hook(add, DrawAdd)) {
        std::fprintf(stderr, "albw: scene guard: NOT on: the game's routines are not where expected or no hook is left\n");
        return;
    }
    std::fprintf(stderr, "albw: scene guard: %s (PWR_ALBW_SCENE_GUARD=0 turns it off): the game's scene list of %u bytes; reserve %u per game item still to come (+%u items) + %u\n",
                 Off() ? "OFF: watching only, nothing is left out" : "on", BufSize(), kGameItem, kGameSpare, kTail);
}
