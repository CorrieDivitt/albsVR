// BUFDIAG1: PWR_ALBW_BUFDIAG=1 (off unless set; off = no hook is made and the game runs as without this file). Looks only: nothing here writes guest memory.
// The game's scene command list is double-buffered (the object *(S+0x40), S = *0x70B960: made by 0x2FE7B4 with 0x57000 bytes and 0x20 requests a half). Read off the
// USA code.bin: object +0x28/+0x2C the lists' names, +0x30/+0x34 the write pointer at each half's end, +0x38/+0x3C its buffer's start, +0x44 the half being written.
// A list record (0x44 bytes, found by name through 0x79CAB8+0x1C): +0 name, +4 buffer, +8 size, +0xC used, +0x18 request array (0x1C bytes each, right after the
// buffer), +0x1C its room, +0x20 requests used, +0x40 next. 0x715480 = the bound list's write pointer.
#include "albw.h"
#include "cpu.h"
#include "release.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

extern "C" {
uint32_t k_region_state(uint32_t addr);
int rt_add_call_hook(uint32_t pc, void (*fn)(CPU*));
int rt_has_code(uint32_t pc);
unsigned albw_neighbour_frame(void);
}

namespace {
constexpr uint32_t kBlockLo = 0x18800000u, kBlockHi = 0x1C000000u;   // neighbours.cpp's kBlock: a model or item there is ours
constexpr uint32_t kBufSize = 0x57000u, kRecBytes = 0x44u;
constexpr uint32_t kWatch[] = {0x00, 0x04, 0x08, 0x18, 0x1C, 0x40};   // the record words that do not change while the game runs normally
constexpr int kWatchN = 6;

std::mutex g_lock;
int g_in_ours;          // (the depth of our own calls into the game)
struct Half { uint32_t rec = 0, name = 0, base = 0, w[kWatchN] = {}; bool looked_bad = false, zero_told = false, crossed = false;
              uint32_t used = 0, reqs = 0, said_used = ~0u, said_reqs = ~0u; unsigned said_frame = 0; uint32_t peak = 0, peak_reqs = 0; } g_half[2];
uint32_t g_obj;
char g_last_where[64] = "start";
uint32_t g_last_ctx_ptr, g_last_glob_ptr;
// the walk that draws the items
uint32_t g_ctx;                 // the walk's command writer (its first word: the write pointer)
int g_walk_half = -1;           // the half whose list is bound at the walk's start (-1: the walk writes another list)
unsigned g_changes;             // record changes told in full (the first 8)
uint32_t g_item_ptr;            // the pointer at the previous item's entry (0: none)
int g_item_ours = -1;           // that item's class: 1 ours, 0 the game's, -1 the walk's own start
uint32_t g_item, g_item_model;
struct Tally { uint64_t ours_b, game_b, setup_b; uint32_t ours_n, game_n, else_n; } g_tally;
uint32_t g_q_ours, g_q_game, g_qlast_ours, g_qlast_game, g_refused_draw_ours, g_refused_draw_game, g_peak_queued;
uint32_t g_item_fns[8]; int g_item_fn_n;
struct Pending { uint32_t rec, size, reqs; unsigned frame; bool set; } g_pending;
unsigned g_sec_told[4] = {~0u, ~0u, ~0u, ~0u};
unsigned g_last_sum;

unsigned Frame() { return albw_neighbour_frame(); }
bool Ok(uint32_t a, uint32_t n = 4) { return a >= 0x00100000u && k_region_state(a) && k_region_state(a + n - 1); }
uint32_t R(uint32_t a) { return Ok(a) ? rd32(a) : 0u; }
bool Ours(uint32_t p) { return p >= kBlockLo && p < kBlockHi; }
uint32_t SceneS() { const uint32_t s = R(Rel(0x0070B960u)); return Ok(s, 0x2090) ? s : 0u; }

uint32_t FindRec(uint32_t name) {
    if (!name) return 0;
    uint32_t r = R(Rel(0x0079CAB8u) + 0x1Cu + 4u * (name & 0x1Fu));
    for (int i = 0; i < 64 && r && Ok(r, kRecBytes); i++) { if (rd32(r) == name) return r; r = rd32(r + 0x40); }
    return 0;
}
void Hex(const char* what, uint32_t a, uint32_t n) {
    if (!Ok(a, n)) { std::fprintf(stderr, "albw: bufdiag:   %s %08x: not readable\n", what, a); return; }
    char s[64 * 9 + 1]; size_t l = 0; s[0] = 0;
    for (uint32_t i = 0; i < n && l + 10 < sizeof s; i += 4) l += static_cast<size_t>(std::snprintf(s + l, sizeof s - l, " %08x", rd32(a + i)));
    std::fprintf(stderr, "albw: bufdiag:   %s %08x:%s\n", what, a, s);
}

// The two halves' records compared with what they held; called (with the lock) at every place we see the game. ctx: the walk's pointer now (0: not in an item).
void Check(const char* where, uint32_t ctx_ptr) {
    const uint32_t glob = R(Rel(0x00715480u));
    if (g_pending.set) {
        g_pending.set = false;
        std::fprintf(stderr, "albw: bufdiag: storage 5FF850(size %x, requests %x) of frame %u: result record %08x +4 = %08x +8 = %x +18 = %08x (seen at %s)\n",
                     g_pending.size, g_pending.reqs, g_pending.frame, g_pending.rec, R(g_pending.rec + 4), R(g_pending.rec + 8), R(g_pending.rec + 0x18), where);
    }
    for (int h = 0; h < 2; h++) {
        Half& x = g_half[h];
        if (!x.rec) continue;
        bool diff = false;
        for (int k = 0; k < kWatchN; k++) diff |= R(x.rec + kWatch[k]) != x.w[k];
        const uint32_t found = FindRec(x.name);
        const bool bad = found != x.rec;
        if ((diff || (bad && !x.looked_bad)) && g_changes < 8) {
            g_changes++;
            const bool span_ctx = g_last_ctx_ptr && ctx_ptr && g_last_ctx_ptr < x.rec + kRecBytes && ctx_ptr > x.rec;
            const bool span_glob = g_last_glob_ptr && glob && g_last_glob_ptr < x.rec + kRecBytes && glob > x.rec && glob - g_last_glob_ptr < 0x100000u;
            std::fprintf(stderr, "albw: bufdiag: RECORD CHANGE frame %u half %c record %08x seen at [%s], still unchanged at [%s]; walk pointer %08x -> %08x, bound-list pointer %08x -> %08x; the record lies inside the span written between them: %s; lookup by name %08x gives %08x\n",
                         Frame(), 'A' + h, x.rec, where, g_last_where, g_last_ctx_ptr, ctx_ptr, g_last_glob_ptr, glob, span_ctx ? "yes (walk)" : span_glob ? "yes (bound list)" : "no", x.name, found);
            for (int k = 0; k < kWatchN; k++) {
                const uint32_t v = R(x.rec + kWatch[k]);
                if (v != x.w[k]) std::fprintf(stderr, "albw: bufdiag:   half %c record +%x: %08x -> %08x (frame %u)\n", 'A' + h, kWatch[k], x.w[k], v, Frame());
                x.w[k] = v;
            }
            Hex("record", x.rec, kRecBytes);
            Hex("32 bytes before it", x.rec - 32u, 32);
            if (g_item) std::fprintf(stderr, "albw: bufdiag:   last item %08x model %08x (%s)\n", g_item, g_item_model, g_item_ours == 1 ? "ours" : "the game's");
        }
        x.looked_bad = bad;
        const uint32_t live = found ? found : x.rec;
        if (!x.zero_told && (R(x.rec + 4) == 0 || R(live + 4) == 0)) {
            x.zero_told = true;
            std::fprintf(stderr, "albw: bufdiag: LIST-ZERO frame %u half %c: the list's buffer address is 0 (seen at %s; record %08x, lookup %08x); last used A %u B %u bytes, items queued game %u ours %u (frame before: game %u ours %u), requests A %u B %u\n",
                         Frame(), 'A' + h, where, x.rec, found, g_half[0].used, g_half[1].used, g_q_game, g_q_ours, g_qlast_game, g_qlast_ours, g_half[0].reqs, g_half[1].reqs);
        }
    }
    std::snprintf(g_last_where, sizeof g_last_where, "%s", where);
    if (ctx_ptr) g_last_ctx_ptr = ctx_ptr;
    g_last_glob_ptr = glob;
}

// the object's two records latched (again when the object or a name changes)
void Latch(uint32_t obj) {
    const uint32_t n0 = R(obj + 0x28), n1 = R(obj + 0x2C);
    if (obj == g_obj && g_half[0].rec && g_half[1].rec && g_half[0].name == n0 && g_half[1].name == n1) return;
    const uint32_t r0 = FindRec(n0), r1 = FindRec(n1);
    if (!r0 || !r1 || R(r0 + 8) != kBufSize || R(r1 + 8) != kBufSize || !R(r0 + 4) || !R(r1 + 4)) return;
    g_obj = obj;
    for (int h = 0; h < 2; h++) {
        Half& x = g_half[h];
        x = Half{};
        x.rec = h ? r1 : r0; x.name = h ? n1 : n0; x.base = R(x.rec + 4);
        for (int k = 0; k < kWatchN; k++) x.w[k] = R(x.rec + kWatch[k]);
        std::fprintf(stderr, "albw: bufdiag: lists: frame %u S %08x object *(S+0x40) %08x half %c: name %u record %08x buffer %08x (+4) size %x (+8) requests %08x room %u; object +%x = %08x\n",
                     Frame(), SceneS(), obj, 'A' + h, x.name, x.rec, x.base, R(x.rec + 8), R(x.rec + 0x18), R(x.rec + 0x1C), 0x38 + 4 * h, R(obj + 0x38 + 4 * h));
    }
}
uint32_t SceneObj() { const uint32_t S = SceneS(); return S ? R(S + 0x40) : 0u; }

void Point(const char* where) { std::lock_guard<std::mutex> g(g_lock); Check(where, 0); }

// 0x2FE918(object): a finished half is about to be queued
void QueueHook(CPU* c) {
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t obj = c->r[0];
    if (!obj || obj != SceneObj()) return;
    Latch(obj);
    Check("2FE918 queue", 0);
    if (!g_half[0].rec) return;
    const int h = 1 - static_cast<int>(rd8(obj + 0x44) & 1);
    Half& x = g_half[h];
    const uint32_t end = R(obj + 0x30 + 4 * h), start = R(obj + 0x38 + 4 * h);
    x.used = end - start;
    x.reqs = R(x.rec + 0x20);
    if (start && x.used < 0x1000000u && x.used > x.peak) x.peak = x.used;
    if (x.reqs < 0x10000u && x.reqs > x.peak_reqs) x.peak_reqs = x.reqs;
    const unsigned f = Frame();
    if (R(x.rec + 4) != x.base) {   // the record no longer describes the list: the object's words mean nothing
        x.used = 0; x.reqs = 0;
        if (f - x.said_frame >= 60) { x.said_frame = f; std::fprintf(stderr, "albw: bufdiag: end frame %u half %c: DEAD (record +4 %08x, was %08x)\n", f, 'A' + h, R(x.rec + 4), x.base); }
    } else if (x.used != x.said_used || x.reqs != x.said_reqs || f - x.said_frame >= 60) {
        x.said_used = x.used; x.said_reqs = x.reqs; x.said_frame = f;
        const uint64_t items_b = g_tally.ours_b + g_tally.game_b;
        std::fprintf(stderr, "albw: bufdiag: end frame %u half %c: used %u (end %08x - start %08x; record+C %u) requests %u/%u | A +4 %08x +8 %x | B +4 %08x +8 %x | drawn items game %u (%llu B) ours %u (%llu B) elsewhere %u, walk starts %llu B, rest %lld B | queued game %u ours %u, refused game %u ours %u\n",
                     f, 'A' + h, x.used, end, start, R(x.rec + 0xC), x.reqs, R(x.rec + 0x1C), R(g_half[0].rec + 4), R(g_half[0].rec + 8), R(g_half[1].rec + 4), R(g_half[1].rec + 8),
                     g_tally.game_n, static_cast<unsigned long long>(g_tally.game_b), g_tally.ours_n, static_cast<unsigned long long>(g_tally.ours_b), g_tally.else_n,
                     static_cast<unsigned long long>(g_tally.setup_b), static_cast<long long>(x.used) - static_cast<long long>(items_b + g_tally.setup_b), g_q_game, g_q_ours, g_refused_draw_game, g_refused_draw_ours);
    }
    g_tally = Tally{};
    g_item_ptr = 0; g_item = g_item_model = 0; g_item_ours = -1; g_walk_half = -1;
}

// the bytes written since the last item (or the walk's start) credited to it
void Credit(uint32_t now) {
    if (!g_item_ptr || now < g_item_ptr || now - g_item_ptr >= 0x40000u) return;
    const uint32_t d = now - g_item_ptr;
    if (g_item_ours == 1) g_tally.ours_b += d; else if (g_item_ours == 0) g_tally.game_b += d; else g_tally.setup_b += d;
}
// the write pointer of the walk when the walk writes one of the two halves (else 0)
uint32_t WalkPtr(int& h) {
    h = g_walk_half;
    if (h < 0 || !g_ctx || !Ok(g_ctx)) return 0;
    const uint32_t p = rd32(g_ctx), b = g_half[h].base;
    return b && p >= b && p - b < 0x200000u ? p : 0;
}
void ItemHook(CPU* c) {   // each item's draw (its vtable +8): r0 = the item
    std::lock_guard<std::mutex> g(g_lock);
    int h = 0;
    const uint32_t p = WalkPtr(h), item = c->r[0];
    Check("item draw", p);
    if (!p) { g_tally.else_n++; return; }
    Half& x = g_half[h];
    if (!x.crossed && p > x.base + kBufSize) {
        x.crossed = true;
        std::fprintf(stderr, "albw: bufdiag: PASSED THE END frame %u half %c: write pointer %08x is %u bytes past buffer %08x + 0x57000 (the request array starts there); the item before: %08x model %08x (%s); queued game %u ours %u\n",
                     Frame(), 'A' + h, p, p - x.base - kBufSize, x.base, g_item, g_item_model, g_item_ours == 1 ? "ours" : g_item_ours == 0 ? "the game's" : "walk start", g_q_game, g_q_ours);
    }
    Credit(p);
    const uint32_t model = R(item + 0x8c);
    g_item = item; g_item_model = model; g_item_ptr = p;
    g_item_ours = Ours(item) || Ours(model) ? 1 : 0;
    if (g_item_ours) g_tally.ours_n++; else g_tally.game_n++;
}
void WalkHook(CPU* c) {   // 0x130160 / 0x1304F0: r1 = the command writer
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t obj = SceneObj();
    if (obj) Latch(obj);
    g_ctx = c->r[1];
    const uint32_t bound = R(Rel(0x0079CAB8u) + 0x9Cu);
    g_walk_half = bound && bound == g_half[0].rec ? 0 : bound && bound == g_half[1].rec ? 1 : -1;
    int h = 0;
    const uint32_t p = WalkPtr(h);
    Check("walk start", p);
    g_item_ptr = p; g_item_ours = -1; g_item = g_item_model = 0;
}
void DrawAdd(CPU* c) {   // 0x12F880(S, item)
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t S = c->r[0], item = c->r[1];
    if (!Ok(S + 0x1870, 12)) return;
    const bool ours = g_in_ours > 0 || Ours(item) || Ours(R(item + 0x8c));
    if (static_cast<int32_t>(rd32(S + 0x1870)) >= static_cast<int32_t>(rd32(S + 0x1874))) {
        if (ours) g_refused_draw_ours++; else g_refused_draw_game++;
        if (g_sec_told[0] != Frame() / 60) { g_sec_told[0] = Frame() / 60; std::fprintf(stderr, "albw: bufdiag: refused (first this second): draw array: item %08x (%s), count %u of %u, frame %u\n", item, ours ? "ours" : "the game's", rd32(S + 0x1870), rd32(S + 0x1874), Frame()); }
        return;
    }
    if (ours) g_q_ours++; else g_q_game++;
    // the item's draw routine watched from the first item that has it
    const uint32_t vt = R(item), fn = vt ? R(vt + 8) : 0;
    if (!fn || (fn & 1)) return;
    for (int i = 0; i < g_item_fn_n; i++) if (g_item_fns[i] == fn) return;
    if (g_item_fn_n < 8 && rt_has_code(fn)) {
        g_item_fns[g_item_fn_n++] = fn;
        const int ok = rt_add_call_hook(fn, ItemHook);
        std::fprintf(stderr, "albw: bufdiag: item draw routine %08x watched: %s\n", fn, ok ? "yes" : "NO (no hook left)");
    }
}
void BuildHook(CPU*) {   // 0x1312BC: the frame's draw list is built anew
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t obj = SceneObj();
    if (obj) Latch(obj);
    Check("1312BC build", 0);
    if (g_q_ours + g_q_game > g_peak_queued) g_peak_queued = g_q_ours + g_q_game;
    g_qlast_ours = g_q_ours; g_qlast_game = g_q_game; g_q_ours = g_q_game = 0;
    g_refused_draw_ours = g_refused_draw_game = 0;
    const uint32_t S = SceneS();
    if (S) {
        const uint32_t n = R(S + 0x207C), cap = R(S + 0x2080);
        if (cap && n >= cap && g_sec_told[1] != Frame() / 60) { g_sec_told[1] = Frame() / 60; std::fprintf(stderr, "albw: bufdiag: full (first this second): layer 2 S+0x207C: %u of %u (its add is not hooked: whose entry is refused is not known), frame %u\n", n, cap, Frame()); }
    }
    if (Frame() - g_last_sum >= 60) {
        g_last_sum = Frame();
        std::fprintf(stderr, "albw: bufdiag: 1 s frame %u: peak used A %u B %u (of %u), peak requests A %u B %u, peak items queued %u, layer 2 %u/%u, model array %u/%u\n",
                     Frame(), g_half[0].peak, g_half[1].peak, kBufSize, g_half[0].peak_reqs, g_half[1].peak_reqs, g_peak_queued, S ? R(S + 0x207C) : 0u, S ? R(S + 0x2080) : 0u, S ? R(S + 0x5C) : 0u, S ? R(S + 0x60) : 0u);
        g_half[0].peak = g_half[1].peak = g_half[0].peak_reqs = g_half[1].peak_reqs = g_peak_queued = 0;
    }
}
void Refused(int which, const char* table, uint32_t model, uint32_t n, uint32_t room) {
    const bool ours = g_in_ours > 0 || Ours(model);
    if (g_sec_told[which] == Frame() / 60) return;
    g_sec_told[which] = Frame() / 60;
    std::fprintf(stderr, "albw: bufdiag: refused (first this second): %s: model %08x (%s), count %u of %u, frame %u\n", table, model, ours ? "ours" : "the game's", n, room, Frame());
}
void ModelAdd(CPU* c) {   // 0x1300D4(S, model)
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t S = c->r[0];
    if (!Ok(S + 0x5C, 16)) return;
    if (static_cast<int32_t>(rd32(S + 0x5C)) >= static_cast<int32_t>(rd32(S + 0x60))) Refused(2, "model array S+0x5C", c->r[1], rd32(S + 0x5C), rd32(S + 0x60));
}
void TableAdd(CPU* c) {   // 0x23328C(tables, model): two halves, entries 0x38 bytes, used flag +0x34
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t G = c->r[0], stride = R(Rel(0x0023336Cu));
    for (uint32_t h = 0; h < 2; h++) {
        const uint32_t base = G + h * stride * 4u;
        if (!Ok(base + 0x161C, 12)) return;
        const uint32_t n = rd32(base + 0x161C), room = rd32(base + 0x1620), arr = rd32(base + 0x1624);
        if (n < room || n > 4096u || !Ok(arr, n ? n * 0x38u : 4u)) continue;
        bool any_free = false;
        for (uint32_t i = 0; i < n && !any_free; i++) any_free = rd8(arr + i * 0x38u + 0x34) == 0;
        if (!any_free) Refused(3, "table 0023328C", c->r[1], n, room);
    }
}
void RegAdd(CPU* c) {   // 0x2335E0(.., model): the registry; entries 0x70 bytes, used flag +0x6C (the game then shares the last index)
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t g0 = R(Rel(0x00170890u)), G = g0 ? R(g0) : 0u, stride = R(Rel(0x00233824u));
    if (!G) return;
    static unsigned told = ~0u;
    for (uint32_t h = 0; h < 2; h++) {
        const uint32_t t = G + 0x10u + h * stride * 4u;
        if (!Ok(t + 0x80, 12)) return;
        const uint32_t n = rd32(t + 0x80), room = rd32(t + 0x84), arr = rd32(t + 0x88);
        if (n < room || n > 4096u || !Ok(arr, n ? n * 0x70u : 4u)) continue;
        bool any_free = false;
        for (uint32_t i = 0; i < n && !any_free; i++) any_free = rd8(arr + i * 0x70u + 0x6C) == 0;
        if (!any_free && told != Frame() / 60) { told = Frame() / 60; std::fprintf(stderr, "albw: bufdiag: refused (first this second): model registry: model %08x (%s), count %u of %u, frame %u\n", c->r[1], g_in_ours > 0 || Ours(c->r[1]) ? "ours" : "the game's", n, room, Frame()); }
    }
}
void StorageHook(CPU* c) {   // 0x5FF850(size, requests) on the bound list
    std::lock_guard<std::mutex> g(g_lock);
    Check("5FF850 storage", 0);
    const uint32_t rec = R(Rel(0x0079CAB8u) + 0x9Cu);
    std::fprintf(stderr, "albw: bufdiag: storage 5FF850(size %x, requests %x) called: frame %u, bound record %08x (name %u, +4 %08x +8 %x), lr %08x\n",
                 c->r[0], c->r[1], Frame(), rec, R(rec), R(rec + 4), R(rec + 8), c->r[14]);
    g_pending = {rec, c->r[0], c->r[1], Frame(), rec != 0};
}

struct Fn { uint32_t pc; void (*fn)(CPU*); };
const Fn kHooks[] = {
    {0x002FE918u, QueueHook}, {0x00130160u, WalkHook}, {0x001304F0u, WalkHook}, {0x0012F880u, DrawAdd}, {0x001312BCu, BuildHook}, {0x001300D4u, ModelAdd},
    {0x0023328Cu, TableAdd}, {0x002335E0u, RegAdd}, {0x005FF850u, StorageHook},
    // the game's own writers of the bound list and its requests, only as further places to look at the records
    {0x005FF104u, [](CPU*) { Point("5FF104 split"); }}, {0x005FF760u, [](CPU*) { Point("5FF760 clear"); }}, {0x005FEF5Cu, [](CPU*) { Point("5FEF5C"); }},
    {0x005FFF7Cu, [](CPU*) { Point("5FFF7C"); }}, {0x005FFDC0u, [](CPU*) { Point("5FFDC0"); }},
    {0x002FE9CCu, [](CPU*) { Point("2FE9CC"); }}, {0x002FEA3Cu, [](CPU*) { Point("2FEA3C"); }}, {0x001309A4u, [](CPU*) { Point("1309A4"); }},
};
}   // namespace

extern "C" int albw_bufdiag_on(void) {
    static const int on = [] { const char* e = std::getenv("PWR_ALBW_BUFDIAG"); return e && *e == '1' ? 1 : 0; }();
    return on;
}
// neighbours.cpp: around each of our own calls into the game (before: enter = 1)
extern "C" void albw_bufdiag_ours(uint32_t pc, int enter) {
    std::lock_guard<std::mutex> g(g_lock);
    char s[48];
    std::snprintf(s, sizeof s, "%s our call of %08x", enter ? "before" : "after", pc);
    Check(s, 0);
    g_in_ours += enter ? 1 : -1;
}
// neighbours.cpp: each game frame, and at the end of its hooks (after ours have run)
extern "C" void albw_bufdiag_point(const char* where) { if (albw_bufdiag_on()) Point(where); }

// neighbours.cpp, after its own hooks (so these see what ours have raised)
extern "C" void albw_bufdiag_install(void) {
    if (!albw_bufdiag_on()) return;
    int ok = 0, no = 0;
    for (const Fn& h : kHooks) {
        const uint32_t pc = Rel(h.pc);
        if (rt_has_code(pc) && rt_add_call_hook(pc, h.fn)) ok++;
        else { no++; std::fprintf(stderr, "albw: bufdiag: %08x not hooked\n", pc); }
    }
    std::fprintf(stderr, "albw: bufdiag: PWR_ALBW_BUFDIAG=1: on, %d routines watched, %d not (looks only, writes nothing)\n", ok, no);
}
