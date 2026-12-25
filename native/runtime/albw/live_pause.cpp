// WORLDPAUSE1: PWR_ALBW_VR_LIVE_PAUSE (MENUPANEL1: on by default in VR with PWR_ALBW_VR_MENU; 0 = off; with it off nothing of it runs): the world stays drawn while the game is paused behind its own page (Items, Gear, ...).
// The game's pause has two separate steps (USA addresses, read off code.bin):
//   1. the freeze: 0x14AE1C(*0x712468, kind) -> manager +0x22, and the game task's calc tree held (task vtable 0x6D1DB4 +0x18 = 0x109630);
//   2. the kept picture: a page (vtable 0x6D7798) whose object at +0x74 copies the finished frame into textures (queue at *0x712F70 +0x1C4); once it is there (+0x50 == 2) the page's
//      step 0x26E024 calls 0x14B1D4(*0x712F70, 1, 0) = "do not draw the world" (bit 0 of +0x218/+0x21C/+0x220), shows itself (bit 2 of its +0x18 cleared) and counts +0x8C up.
// The hook is at the entry of the frame's end 0x14B370, whose tail branch leads to that step (the step itself is never seen by the dispatcher). It only marks the page as done (+0x8C = 1) while the game is frozen: the game's own test then skips step 2, so the world's draw goes on and the picture stays hidden.
// The freeze, the page and its closing (0x26DFF4: 0x14B1D4(.., 0, 1), a no-op then) are the game's own and untouched.
//   PWR_ALBW_VR_LIVE_PAUSE_LOG=1        (a test) every call of 0x14B1D4 and of the freeze; once a second the game task's steps, the actor steps, the freeze kind and the world-draw bits
//   PWR_ALBW_VR_FREEZE_TEST=<on>,<off>  (a test) the freeze alone, no page: 0x14AE1C(.., 1) at <on> s of the test clock if the kind is 0, 0x14AE1C(.., 0) at <off> s
#include "albw.h"
#include "cpu.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" double albw_test_clock(double t0);
extern "C" int albw_menu_on(void);
extern "C" unsigned albw_state_loads(void);
extern "C" uint32_t k_region_state(uint32_t addr);

namespace {
constexpr uint32_t kPageStep = 0x0014B370u, kPages = 0x0070B800u, kSkipWorld = 0x0014B1D4u, kFreeze = 0x0014AE1Cu, kRenderCalc = 0x0014B610u, kTaskCalc = 0x001E30D0u, kActors = 0x004C5100u;
constexpr uint32_t kManager = 0x00712468u, kRenderer = 0x00712F70u;
constexpr uint32_t kCancel = 0x0012C790u, kShut = 0x001B6B38u;
bool g_live, g_log, g_ours;
double g_on_at = -1, g_off_at = -1, g_next;
unsigned g_task, g_render, g_actor, g_kept;

bool Heap(uint32_t a) { return a >= 0x00100000u && k_region_state(a); }
int Kind() { const uint32_t m = rd32(kManager); return Heap(m) ? static_cast<int>(static_cast<int8_t>(rd8(m + 0x22))) : -1; }

float Link(uint32_t o) { const uint32_t d = rd32(0x0070FB60u), p = Heap(d) ? rd32(d + 0x1Cu) : 0; float v = 0; if (Heap(p)) { const uint32_t w = rd32(p + o); std::memcpy(&v, &w, 4); } return v; }

void Call(CPU* c, uint32_t at, uint32_t r0, uint32_t r1) {   // on the game's thread, below the hooked function's frame
    CPU k = *c;
    k.r[0] = r0; k.r[1] = r1;
    k.r[13] = (c->r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC; k.r[15] = at; k.thumb = 0;
    rt_run(&k);
}

// The page we marked (+0x8C) never finishes opening: the game's manager waits for it to be shown (state +0xD = 1, "opening"), and the menu's own close asks only a page that is open (3).
// It would stay open inside, keep its picture, and ignore the next opening. When the freeze ends it gets the game's own cancel, the pair the game calls to close a page in any state
// (0x12C790 then 0x1B6B38: state back to 0, the picture let go). +0x8C itself needs no restoring: the game sets it to 0 at each opening (0x26DF78) and leaves it 1 after closing.
uint32_t g_marked;
unsigned g_loads;

void PageStep(CPU* c) {
    if (const unsigned l = albw_state_loads(); l != g_loads) {   // a loaded state has its own page
        g_loads = l; g_marked = 0;
        // a state saved with Items or Gear open carries our mark (+0x8C = 1, still opening): the page is marked again, so that its closing cleans it up
        const uint32_t pages = rd32(kPages), page = Heap(pages) ? rd32(pages + 0x1434u) : 0;
        if (Kind() > 0 && Heap(page) && rd8(page + 0x0Du) == 1 && rd8(page + 0x8Cu) == 1) {
            g_marked = page;
            std::fprintf(stderr, "live pause: the loaded state has the page %08x marked: it is ours to close (freeze kind %d)\n", page, Kind());
        }
    }
    if (Kind() == 0 && g_marked) {
        const uint32_t pages = rd32(kPages), page = Heap(pages) ? rd32(pages + 0x1434u) : 0, was = g_marked;
        g_marked = 0;
        if (page == was && Heap(page) && rd8(page + 0x0Du) == 1) {
            Call(c, kCancel, page, 0);
            Call(c, kShut, page, 0);
            std::fprintf(stderr, "live pause: the freeze ended: the page %08x, still opening, closed by the game's own calls (state now %u %u)\n", page, rd8(page + 0x0Du), rd8(page + 0x0Eu));
        } else std::fprintf(stderr, "live pause: the freeze ended: the page %08x left alone (now %08x, state %u)\n", was, page, Heap(page) ? rd8(page + 0x0Du) : 0);
        return;
    }
    if (Kind() <= 0) return;
    const uint32_t pages = rd32(kPages);
    if (!Heap(pages)) return;
    const uint32_t page = rd32(pages + 0x1434u);
    if (!Heap(page)) return;
    const uint32_t pic = rd32(page + 0x74u);
    if (!Heap(pic) || rd8(pic + 0x50u) != 2 || rd8(page + 0x8Cu) != 0) return;
    wr8(page + 0x8Cu, 1);
    g_marked = page;
    g_kept++;
    std::fprintf(stderr, "live pause: %u: the kept picture is ready (page %08x) and is left out: the world stays drawn (freeze kind %d)\n", g_kept, page, Kind());
}

void SetFreeze(CPU* c, uint32_t kind) { Call(c, kFreeze, rd32(kManager), kind); }

void RenderCalc(CPU* c) {
    g_render++;
    const double t = albw_test_clock(0);
    if (g_on_at >= 0 && t >= g_on_at) {
        g_on_at = -1;
        if (Kind() == 0) { SetFreeze(c, 1); g_ours = true; }
        std::fprintf(stderr, "live pause: freeze test: %s at %.2f s, kind now %d\n", g_ours ? "frozen" : "NOT frozen (kind was not 0)", t, Kind());
    }
    if (g_off_at >= 0 && t >= g_off_at) {
        g_off_at = -1;
        if (g_ours && Kind() == 1) SetFreeze(c, 0);
        g_ours = false;
        std::fprintf(stderr, "live pause: freeze test: released at %.2f s, kind now %d\n", t, Kind());
    }
    if (!g_log || t < g_next) return;
    g_next = t + 1;
    const uint32_t r = rd32(kRenderer);
    std::fprintf(stderr, "live pause: t %.2f kind %d, last second: render steps %u, game task steps %u, actor steps %u; Link %.2f %.2f; world-draw bits %08x %08x %08x %08x\n", t, Kind(), g_render, g_task, g_actor, Link(0), Link(8),
                 rd32(r + 0x214u), rd32(r + 0x218u), rd32(r + 0x21Cu), rd32(r + 0x220u));
    g_render = g_task = g_actor = 0;
    const uint32_t scene = Heap(0x007142C8u) ? rd32(0x007142C8u) : 0, ui = Heap(scene) ? rd32(scene + 0x80u) : 0, pages = rd32(kPages);
    const uint32_t page = Heap(pages) ? rd32(pages + 0x1434u) : 0, pic = Heap(page) ? rd32(page + 0x74u) : 0;
    if (Heap(ui) && Heap(page) && Heap(pic)) std::fprintf(stderr, "live pause: t %.2f ui page %u step %u; kept-picture page %08x state %u %u +8c %u flags %x +80 %u, picture %u\n", t, rd8(ui + 0x78u), rd8(ui + 0x9Cu), page,
                 rd8(page + 0x0Du), rd8(page + 0x0Eu), rd8(page + 0x8Cu), rd32(page + 0x18u), rd32(page + 0x80u), rd8(pic + 0x50u));
}
}  // namespace

extern "C" int albw_live_pause_on(void) { return g_live ? 1 : 0; }   // pica_vk.c: the page's dark edge is left out with it
// menu_panel.cpp: the map's freeze and its release, on the game's thread
extern "C" void albw_game_freeze(CPU* c, uint32_t kind) { SetFreeze(c, kind); }

extern "C" void albw_live_pause_install(void) {
    const char* e = std::getenv("PWR_ALBW_VR_LIVE_PAUSE"); g_live = e && *e ? *e == '1' : albw_menu_on() != 0;   // MENUPANEL1: on with the menu panel
    e = std::getenv("PWR_ALBW_VR_LIVE_PAUSE_LOG"); g_log = e && *e == '1';
    e = std::getenv("PWR_ALBW_VR_FREEZE_TEST"); if (e && std::sscanf(e, "%lf,%lf", &g_on_at, &g_off_at) != 2) g_on_at = g_off_at = -1;
    if (!g_live && !g_log && g_on_at < 0) return;
    // the code expected there: ldrb r0,[r0,#0x50] at 26E040; push {r4} at 14B1D4; push {r4-r6,lr} at 14AE1C; ldrsb r1,[r0,#0xd] at 12C790; push {r4-r6,lr} at 1B6B38
    if (rd32(kPageStep) != 0xE92D4010u || rd32(0x0026E040u) != 0xE5D00050u || rd32(kSkipWorld) != 0xE52D4004u || rd32(kFreeze) != 0xE92D4070u || rd32(kCancel) != 0xE1D010DDu || rd32(kShut) != 0xE92D4070u) {
        std::fprintf(stderr, "live pause: NOT installed: not the code expected (%08x %08x %08x)\n", rd32(0x0026E040u), rd32(kSkipWorld), rd32(kFreeze));
        return;
    }
    int ok = 1;
    if (g_live) ok &= rt_add_call_hook(kPageStep, PageStep);
    if (g_log || g_on_at >= 0) ok &= rt_add_call_hook(kRenderCalc, RenderCalc);
    if (g_log) {
        ok &= rt_add_call_hook(kTaskCalc, [](CPU*) { g_task++; });
        ok &= rt_add_call_hook(kActors, [](CPU*) { g_actor++; });
        ok &= rt_add_call_hook(kSkipWorld, [](CPU* c) { std::fprintf(stderr, "live pause: t %.2f 14B1D4(skip world %u, list too %u) from %08x, kind %d\n", albw_test_clock(0), c->r[1], c->r[2], c->r[14], Kind()); });
        ok &= rt_add_call_hook(kFreeze, [](CPU* c) { std::fprintf(stderr, "live pause: t %.2f 14AE1C(kind %d) from %08x, kind was %d\n", albw_test_clock(0), static_cast<int>(c->r[1]), c->r[14], Kind()); });
    }
    std::fprintf(stderr, "live pause: %s (PWR_ALBW_VR_LIVE_PAUSE=%d)%s%s\n", ok ? "installed" : "NOT installed fully: hook table full", g_live ? 1 : 0, g_log ? ", log" : "", g_on_at >= 0 ? ", freeze test" : "");
}
