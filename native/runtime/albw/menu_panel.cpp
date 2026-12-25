// MENUPANEL1: in VR the lower screen's pages on a panel, only while one is open, all by gamepad. PWR_ALBW_VR_MENU (default on in VR; 0: everything as before).
//   Items (RT, the game's own Select) and Gear (LT, a touch on the game's Gear button) are the game's own pages with its own pause: we only show them.
//   The map (a short View tap) is ours: the panel shows the lower screen's map and the game is held by its own freeze, 0x14AE1C(*0x712468, 1 / 0).
// Game facts (USA; reading help: albw-native bb279d08 native/sdk/menu_control.c, GPL-2.0-or-later: facts only, no code taken):
//   ui = *(*0x7142C8 + 0x80), vtable 0x6F1690; u8 ui+0x78 = the page (0 map / walking, 3 Gear, 4 Items), u8 ui+0x9C its step.
//   freeze manager *0x712468, s8 +0x22 = the freeze's KIND (0 none): we freeze only from 0 and release only our own.
//   *(*0x70B728 + 0x44) = the running event. Area: u8 *0x709DF8 + 0x18 (course), u32 + 0x1C (area); 0x4EF004 ends a transition.
// Everything that changes the game runs on the game's thread (the hook at 0x14B610, which also runs during a freeze); input only leaves requests.
//   PWR_ALBW_VR_MENU_PLACE=<distance m>,<width m>,<bottom edge, degrees above eye level>   default 1.11,1.0,-30.9 (the owner's, run 58)
//   PWR_ALBW_VR_MENU_MOVE=0: while a page is open the right stick doesn't move the panel (default: up / down = higher / lower, right / left = nearer / further; kept for the session)
//   PWR_ALBW_VR_MENU_TEST_FAIL=<s>   (a test) the panel "fails" at that time of the test clock
#include "albw.h"
#include "cpu.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
double albw_test_clock(double t0);
uint32_t k_region_state(uint32_t addr);
int vr_xr_stage(void);
unsigned albw_state_loads(void);
int albw_frame_play(void);
int albw_touch_dimmed(void);
int albw_overlay_visible(void);
int albw_vr_scene_view(void);
float pica_fade(void);
void input_pad_recount(void);
void input_sticks(int* lx, int* ly, int* rx, int* ry);
void albw_game_freeze(CPU* c, uint32_t kind);
}

namespace {
constexpr uint32_t kFrame = 0x0014B610u, kFreeze = 0x0014AE1Cu, kAreaEnd = 0x004EF004u;
constexpr uint32_t kScene = 0x007142C8u, kUiTable = 0x006F1690u, kFreezeMgr = 0x00712468u, kEvents = 0x0070B728u, kStage = 0x00709DF8u;
enum { PageNone, PageItems, PageGear, PageMap };
const char* const kName[] = {"none", "items", "gear", "map"};

std::atomic<int> g_page{PageNone};
std::atomic<int> g_want_map{0}, g_want_gear{0};
std::atomic<const char*> g_close_why{nullptr};
std::atomic<bool> g_frozen{false};        // our freeze is on (or being set)
std::atomic<double> g_tap_until{0}, g_shown{0};
std::atomic<unsigned> g_closes{0};        // map closes: the held buttons stay hidden (albw_menu_hold)
std::atomic<unsigned> g_loaded{0};
std::atomic<float> g_bottom{99.f};        // the panel's bottom edge, degrees above eye level (99: not placed yet)
uint32_t g_mgr, g_ui;                     // at the map's opening
double g_opened, g_area_t = -100;
uint32_t g_area = 0xFFFFFFFFu;
bool g_area_running;
double g_fail_at = -1;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool Heap(uint32_t a) { return a >= 0x00100000u && k_region_state(a); }
uint32_t Ptr(uint32_t at) { return Heap(at) ? rd32(at) : 0; }
uint32_t Ui() {
    const uint32_t scene = Ptr(kScene), ui = Heap(scene) ? Ptr(scene + 0x80u) : 0;
    return Heap(ui) && rd32(ui) == kUiTable ? ui : 0;
}
int Kind(uint32_t mgr) { return Heap(mgr) ? static_cast<int>(static_cast<int8_t>(rd8(mgr + 0x22u))) : -1; }

// why the map and Gear may not open now (nullptr: they may). ours: the map is up, its own freeze is no reason
const char* Refusal(bool ours) {
    const uint32_t ui = Ui(), mgr = Ptr(kFreezeMgr);
    if (!ui || !albw_frame_play()) return "not in normal play";
    if (albw_overlay_visible()) return "the settings are open";
    if (rd8(ui + 0x78u) != 0 || rd8(ui + 0x9Cu) != 0) return "a page of the lower screen is open or changing";
    if (Kind(mgr) != (ours ? 1 : 0)) return "the game is paused or frozen";
    const uint32_t ev = Ptr(kEvents);
    if (Heap(ev) && rd32(ev + 0x44u) != 0) return "an event is running";
    if (albw_touch_dimmed()) return "dimmed (a dialog or the pause)";
    if (albw_vr_scene_view()) return "a story, opening or title view";
    if (pica_fade() > 0.5f) return "faded out";
    if (g_area_running) return "an area change is running";
    return nullptr;
}

void Publish(int page) {
    const int was = g_page.exchange(page);
    if (was == page) return;
    if (was == PageItems || was == PageGear) std::fprintf(stderr, "menu: %s closed (the game's page is %s now)\n", kName[was], kName[page]);
    if (page == PageItems || page == PageGear) std::fprintf(stderr, "menu: %s opened (the game's page)\n", kName[page]);
    input_pad_recount();   // held D-pad: the zoom's or the game's
}

void CloseMap(CPU* c, const char* why) {
    if (g_page.load() != PageMap) return;
    const uint32_t mgr = Ptr(kFreezeMgr);
    g_closes.fetch_add(1);   // (before the game runs again)
    if (g_frozen.load() && mgr == g_mgr && Kind(mgr) == 1) { albw_game_freeze(c, 0); std::fprintf(stderr, "menu: map closed (%s), the game goes on (freeze kind %d)\n", why, Kind(mgr)); }
    else std::fprintf(stderr, "menu: map closed (%s), the freeze is not ours any more and is left alone (kind %d)\n", why, Kind(mgr));
    g_frozen.store(false);
    Publish(PageNone);
}

void Frame(CPU* c) {
    static unsigned loads_seen;
    const double now = Now();
    if (const unsigned l = g_loaded.load(); l != loads_seen) {   // a state was loaded: nothing of ours is in it
        loads_seen = l;
        g_area = 0xFFFFFFFFu; g_area_running = false;
        g_want_map = 0; g_want_gear = 0;
    }
    const uint32_t st = Ptr(kStage);
    if (Heap(st)) {
        const uint32_t area = rd8(st + 0x18u) << 8 | (rd32(st + 0x1Cu) & 0xFFu);
        if (g_area != 0xFFFFFFFFu && area != g_area) { g_area_running = true; g_area_t = now; }
        g_area = area;
    }
    if (g_area_running && now - g_area_t > 2.0) g_area_running = false;
    const bool close_asked = g_close_why.load() != nullptr;
    const char* asked = g_close_why.exchange(nullptr);
    const bool want_map = g_want_map.exchange(0) != 0, want_gear = g_want_gear.exchange(0) != 0;
    const uint32_t ui = Ui();
    const int page = ui ? rd8(ui + 0x78u) : 0;

    if (g_page.load() == PageMap) {
        const char* why = nullptr;
        if (close_asked) why = asked;
        else if (Ptr(kFreezeMgr) != g_mgr || ui != g_ui) why = "the game's manager or lower screen changed";
        else if ((why = Refusal(true)) != nullptr) {}
        else if (now - g_opened > 1.5 && now - g_shown.load() > 1.5) why = "the panel is not showing (failed, or the headset session ended)";
        if (why) CloseMap(c, why);
        return;
    }
    Publish(page == 4 ? PageItems : page == 3 ? PageGear : PageNone);
    if (want_gear) {
        if (const char* why = Refusal(false)) std::fprintf(stderr, "menu: gear refused: %s\n", why);
        else { g_tap_until.store(now + 0.12); std::fprintf(stderr, "menu: gear asked for (LT): a touch on the game's Gear button\n"); }
    }
    if (want_map) {
        if (const char* why = Refusal(false)) std::fprintf(stderr, "menu: map refused: %s\n", why);
        else {
            g_mgr = Ptr(kFreezeMgr); g_ui = ui; g_opened = now;
            g_frozen.store(true);   // (before the call: a quick save in between is refused)
            albw_game_freeze(c, 1);
            if (Kind(g_mgr) != 1) { g_frozen.store(false); std::fprintf(stderr, "menu: map refused: the freeze did not take (kind %d)\n", Kind(g_mgr)); return; }
            Publish(PageMap);
            std::fprintf(stderr, "menu: map opened (View tap), the game is paused (freeze kind 1)\n");
        }
    }
}
}  // namespace

extern "C" int albw_menu_on(void) {
    static int v = -1;
    if (v < 0) { const char* e = std::getenv("PWR_ALBW_VR_MENU"); v = vr_xr_stage() >= 2 && !(e && *e == '0'); }
    return v;
}
extern "C" int albw_menu_page(void) { return g_page.load(std::memory_order_relaxed); }
extern "C" int albw_menu_freeze_ours(void) { return g_frozen.load() ? 1 : 0; }
extern "C" void albw_menu_ask_map(void) { g_want_map = 1; }
extern "C" void albw_menu_ask_gear(void) { g_want_gear = 1; }
extern "C" void albw_menu_ask_close(const char* why) { if (g_page.load() == PageMap) g_close_why.store(why); }
extern "C" int albw_menu_tap(int* x, int* y) {
    if (Now() >= g_tap_until.load()) return 0;
    *x = 112; *y = 225;   // the Gear button, in both of the row's layouts (albw/screen.cpp)
    return 1;
}
extern "C" void albw_menu_panel_shown(void) { g_shown.store(Now()); }
extern "C" int albw_menu_panel_broken(void) { return g_fail_at >= 0 && albw_test_clock(0) >= g_fail_at; }
// state.c, with every guest thread parked: the loaded game has its own freeze state; ours is forgotten and nothing is written to the game
extern "C" void albw_menu_state_loaded(void) {
    if (g_page.load() == PageMap) { g_closes.fetch_add(1); std::fprintf(stderr, "menu: map closed (a state was loaded): our freeze forgotten, nothing written to the game\n"); }
    g_frozen.store(false);
    g_page.store(PageNone);
    g_close_why.store(nullptr);
    g_loaded.fetch_add(1);
    input_pad_recount();
}
// input.c, each sample: every button held when the map closed stays hidden until it comes up
extern "C" void albw_menu_hold(uint32_t* buttons) {
    static unsigned seen; static uint32_t hide;
    if (const unsigned n = g_closes.load(); n != seen) { seen = n; hide = *buttons & 0x000FFFFFu; }   // (buttons; not the circle pad nor the touch)
    hide &= *buttons;
    *buttons &= ~hide;
}
// the panel's place: distance, width (m), and the middle's angle BELOW eye level (albw_vr2_lower_place's sense), for a picture of aspect height / width
// pica_vk.c: how far down the HUD panel (the game's descriptions) goes while a page is open: its top edge a degree under our panel, never higher than its own place
extern "C" float albw_menu_hud_down(float dist, float width, float down) {
    const float b = g_bottom.load();
    if (g_page.load() == PageNone || b > 90.f) return down;
    return std::fmin(50.f, std::fmax(down, std::atan2(0.3f * width, dist) * 57.29578f + 1.f - std::round(b * 2.f) * 0.5f));
}
extern "C" void albw_menu_place(float aspect, float* dist, float* width, float* down) {
    static float d = 1.11f, w = 1.0f, b = -30.9f;   // (the owner's place, run 58)
    static bool read;
    if (!read) {
        read = true;
        float a, c, e;
        if (const char* s = std::getenv("PWR_ALBW_VR_MENU_PLACE"); s && *s) {
            if (std::sscanf(s, "%f,%f,%f", &a, &c, &e) == 3 && a > 0.3f && a < 10.f && c > 0.2f && c < 5.f && e > -45.f && e < 45.f) { d = a; w = c; b = e; }
            else std::fprintf(stderr, "menu: PWR_ALBW_VR_MENU_PLACE not understood (<distance>,<width>,<bottom edge degrees>)\n");
        }
        std::fprintf(stderr, "menu: panel %.2f m away, %.2f x %.2f m, bottom edge %.1f deg above eye level\n", d, w, w * aspect, b);
    }
    static const bool move = [] { const char* s = std::getenv("PWR_ALBW_VR_MENU_MOVE"); return !(s && s[0] == '0'); }();
    static double last; static bool moving;
    const double now = Now(), dt = std::fmin(now - last, 0.05); last = now;
    int lx, ly, rx, ry; input_sticks(&lx, &ly, &rx, &ry);
    const auto part = [](int v) { const float x = v / 32767.f; return std::fabs(x) < 0.3f ? 0.f : (x > 0 ? x - 0.3f : x + 0.3f) / 0.7f; };
    const float px = part(rx), py = part(ry);
    if (move && (px != 0 || py != 0)) {   // full tilt: 20 degrees and 0.5 m a second
        moving = true;
        b = std::fmax(-40.f, std::fmin(30.f, b + py * 20.f * static_cast<float>(dt)));
        d = std::fmax(0.5f, std::fmin(3.f, d - px * 0.5f * static_cast<float>(dt)));
    } else if (moving) {
        moving = false;
        std::fprintf(stderr, "menu: panel moved: %.2f m away, bottom edge %.1f deg above eye level (to keep it: PWR_ALBW_VR_MENU_PLACE=%.2f,%.2f,%.1f)\n", d, b, d, w, b);
    }
    g_bottom.store(b);
    *dist = d; *width = w;
    *down = -std::atan2(std::tan(b * 0.0174532925f) * d + 0.5f * w * aspect, d) * 57.29578f;
}
extern "C" void albw_menu_install(void) {
    if (vr_xr_stage() < 2) return;
    if (!albw_menu_on()) { std::fprintf(stderr, "menu: off (PWR_ALBW_VR_MENU=0)\n"); return; }
    if (const char* e = std::getenv("PWR_ALBW_VR_MENU_TEST_FAIL"); e && *e) g_fail_at = std::atof(e);
    if (rd32(kFreeze) != 0xE92D4070u || !rt_add_call_hook(kFrame, Frame)) {
        std::fprintf(stderr, "menu: the map is NOT available (not the code expected, or no hook left)\n");
        return;
    }
    rt_add_call_hook(kAreaEnd, [](CPU*) { g_area_running = false; });
    std::fprintf(stderr, "menu: on (PWR_ALBW_VR_MENU=0: off): RT items, LT gear, View tap the paused map\n");
}
