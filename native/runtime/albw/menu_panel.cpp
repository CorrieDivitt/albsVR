// MENUPANEL1: in VR the lower screen's pages on a panel, only while one is open, all by gamepad. PWR_ALBW_VR_MENU (default on in VR; 0: everything as before).
//   Items (RT, the game's own Select) and Gear (LT, a touch on the game's Gear button) are the game's own pages with its own pause: we only show them.
//   The map (a short View tap) is ours: the panel shows the lower screen's map and the game is held by its own freeze, 0x14AE1C(*0x712468, 1 / 0).
// Game facts (USA; reading help: albw-native bb279d08 native/sdk/menu_control.c, GPL-2.0-or-later: facts only, no code taken):
//   ui = *(*0x7142C8 + 0x80), vtable 0x6F1690; u8 ui+0x78 = the page (0 map / walking, 3 Gear, 4 Items), u8 ui+0x9C its step.
//   freeze manager *0x712468, s8 +0x22 = the freeze's KIND (0 none): we freeze only from 0 and release only our own.
//   *(*0x70B728 + 0x44) = the running event. Area: u8 *0x709DF8 + 0x18 (course), u32 + 0x1C (area); 0x4EF004 ends a transition.
//   PWR_ALBW_VR_MAP_LIVE (default on; 0: the paused picture only, as before): the game's own map goes on while the freeze holds the world, all by gamepad (map_pad.inc).
//   PWR_ALBW_VR_MAP_LIVE_LOG=1 (a test): the map's fields four times a second.
//   PWR_ALBW_VR_MENU_SWITCH (default on; 0: LT / RT in Items and Gear as before): in Items RT = the map, LT = Gear; in Gear LT = the map, RT = Items (the button that opens a page leaves
//   it for the map, the other goes to the other page). The page is closed the game's own way (B, given to the game by us), then the map is opened or the tab touched. No pad button reaches the game meanwhile.
// Everything that changes the game runs on the game's thread (the hook at 0x14B610, which also runs during a freeze); input only leaves requests.
//   PWR_ALBW_VR_MENU_PLACE=<distance m>,<width m>,<bottom edge, degrees above eye level>   default 1.11,1.0,-30.9 (the owner's, run 58)
//   PWR_ALBW_VR_MENU_MOVE=0: while a page is open the right stick doesn't move the panel (default: up / down = higher / lower, right / left = nearer / further; kept for the session)
//   PWR_ALBW_VR_MENU_TEST_FAIL=<s>   (a test) the panel "fails" at that time of the test clock
//   PWR_ALBW_VR_MENU_TEST_STALL=<s>  (a test) with the map up, once from that time: the game's thread held 2 s, no panel frame counted meanwhile
#include "albw.h"
#include "cpu.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

extern "C" {
double albw_test_clock(double t0);
uint32_t k_region_state(uint32_t addr);
int vr_xr_stage(void);
unsigned albw_state_loads(void);
int albw_frame_play(void);
int albw_touch_dimmed(void);
int albw_overlay_visible(void);
int albw_overlay_naming(void);
int albw_overlay_launcher_mode(void);
int albw_coop_busy(void);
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
// MAPPAD: from the map to the game's Gear or Items page (LT / RT, or A on a tab): the map is closed, then the tab is touched. The page stays "map" meanwhile: the panel stays, no button reaches the game
std::atomic<int> g_want_switch{0};        // PageGear / PageItems asked for
std::atomic<bool> g_switching{false};     // the freeze is released, the game's page not open yet
std::atomic<int> g_tap_x{112};
int g_then, g_switch_frames;
bool g_switch_tapped;
double g_switch_at;
// MAPPAD2: from Items or Gear onwards (LT / RT): the page is closed by the game's own B first
std::atomic<int> g_want_leave{0};         // 1 + (LT) asked for
std::atomic<bool> g_press_b{false};       // the B made here (input.c)
std::atomic<bool> g_give_up{false};       // B / Select / Start while switching: to play
bool g_leaving, g_switch_menu = true;
int g_leave_frames, g_closed_frames;
double g_tapped_at;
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
double g_stall_at = -1;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool Heap(uint32_t a) { return a >= 0x00100000u && k_region_state(a); }
uint32_t Ptr(uint32_t at) { return Heap(at) ? rd32(at) : 0; }
uint32_t Ui() {
    const uint32_t scene = Ptr(kScene), ui = Heap(scene) ? Ptr(scene + 0x80u) : 0;
    return Heap(ui) && rd32(ui) == kUiTable ? ui : 0;
}
int Kind(uint32_t mgr) { return Heap(mgr) ? static_cast<int>(static_cast<int8_t>(rd8(mgr + 0x22u))) : -1; }

// why the map and Gear may not open now (nullptr: they may). ours: the map is up, its own freeze is no reason
const char* Refusal(bool ours, bool over_settings = false) {   // over_settings: asked for the settings' own pause
    const uint32_t ui = Ui(), mgr = Ptr(kFreezeMgr);
    if (!ui || !albw_frame_play()) return "not in normal play";
    if (!over_settings && albw_overlay_visible()) return "the settings are open";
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

// MAPLIVE1: the map itself goes on (zoom, scroll, pins, pin menu) while our freeze holds the game.
// The game's two gates (USA, read off code.bin), both by the freeze kind (manager +0x22):
//   input: 0x19ADE8(*0x7124F0, channel) clears channels 0 and 1 while the kind isn't 0; channel 3 always gets the pad and the touch. A page reads the channel in its u8 +0x70.
//   step:  0x12E878 steps a page of the list only with kind 0 or bit 0x40 of its +0x18.
// The game's own Items page passes them with +0x18 |= 0x40, +0x70 = 3 (0x43CFFC) and gives both back at its closing (0x43CFA8). The same is done here, for the lower screen, the pin's
// menu (scene +0xA0) and the three dragged pins (scene +0xA4..), which are pages of their own; what they had before is kept and put back.
// The pages the zoom opens (scene +0x90..+0x9C the edge arrows, +0xB0..+0xD4) only get the step: zoomed in, the map takes the zoom button only once +0xB0 has finished opening (0x58D8C8, asked at 0x44B758).
struct Kept { uint32_t at; uint8_t channel; bool flag; } g_kept[19];
int g_kept_n;
bool g_live, g_live_log;

void MapLive(bool on) {
    if (!g_live) return;
    if (!on) {
        for (int i = 0; i < g_kept_n; i++) {
            const Kept& k = g_kept[i];
            if (!Heap(k.at)) continue;
            if (!k.flag) wr32(k.at + 0x18u, rd32(k.at + 0x18u) & ~0x40u);
            if (k.channel != 3 && rd8(k.at + 0x70u) == 3) wr8(k.at + 0x70u, k.channel);
        }
        g_kept_n = 0;
        return;
    }
    const uint32_t scene = Ptr(kScene);
    g_kept_n = 0;
    for (uint32_t o = 0x8Cu; o <= 0xD4u; o += 4) {   // (0x8C stands for the lower screen itself, +0x80)
        const uint32_t a = o == 0x8Cu ? g_ui : Ptr(scene + o);
        if (!Heap(a)) continue;
        const bool input = o == 0x8Cu || (o >= 0xA0u && o <= 0xACu);
        g_kept[g_kept_n++] = {a, static_cast<uint8_t>(rd8(a + 0x70u)), (rd32(a + 0x18u) & 0x40u) != 0};
        if (g_live_log) std::fprintf(stderr, "map live: scene +%x page %08x (table %08x) channel %u%s, flags %x\n", o, a, rd32(a), rd8(a + 0x70u), input ? " -> 3" : "", rd32(a + 0x18u));
        wr32(a + 0x18u, rd32(a + 0x18u) | 0x40u);
        if (input) wr8(a + 0x70u, 3);
    }
    std::fprintf(stderr, "map live: %d pages go on during the freeze\n", g_kept_n);
}

float F(uint32_t at) { const uint32_t w = rd32(at); float v; std::memcpy(&v, &w, 4); return v; }
extern std::atomic<float> g_px, g_py;
void MapLog() {
    static double next;
    const double t = albw_test_clock(0);
    if (!g_live_log || t < next) return;
    next = t + 0.25;
    const uint32_t scene = Ptr(kScene), ui = Ui(), m = Heap(ui) ? Ptr(ui + 0x154u) : 0, touch = Ptr(0x0070B850u);
    if (!Heap(m) || !Heap(touch)) return;
    const uint32_t n = rd32(touch + 0x18u), top = n && n < 64 ? Ptr(Ptr(touch + 0x20u) + 4 * (n - 1)) : 0;
    std::fprintf(stderr, "map log: pointer %.1f %.1f\n", g_px.load(), g_py.load());
    std::fprintf(stderr, "map log: t %.2f kind %d page %u step %u | map %08x state %d (was %d) pins left %d scroll %.1f %.1f target %.1f %.1f | touch pages %u top %08x ch %u | pin menu %u %u drag", t, Kind(Ptr(kFreezeMgr)),
                 rd8(ui + 0x78u), rd8(ui + 0x9Cu), m, static_cast<int8_t>(rd8(m + 0x15Cu)), static_cast<int8_t>(rd8(m + 0x15Du)), static_cast<int8_t>(rd8(m + 0x208u)), F(m + 0x248u), F(m + 0x24Cu), F(m + 0x250u), F(m + 0x254u),
                 n, top, Heap(top) ? rd8(top + 0x70u) : 99, rd8(Ptr(scene + 0xA0u) + 0x0Du), rd8(Ptr(scene + 0xA0u) + 0x0Eu));
    for (int i = 0; i < 3; i++) std::fprintf(stderr, " %d", static_cast<int8_t>(rd8(Ptr(scene + 0xA4u + 4 * i) + 0xB4u)));
    std::fprintf(stderr, " | arrows"); for (int i = 0; i < 4; i++) std::fprintf(stderr, " %u%u", rd8(Ptr(m + 0x188u + 4 * i) + 0x0Du), rd8(Ptr(m + 0x188u + 4 * i) + 0x0Eu));
    if (const uint32_t z = Ptr(scene + 0xB0u); Heap(z)) std::fprintf(stderr, " b0 %u%u", rd8(z + 0x0Du), rd8(z + 0x0Eu));
    const uint32_t b = Ptr(m + 0x20Cu), ba = Heap(b) ? Ptr(b + 0x14u) : 0;
    if (Heap(ba)) std::fprintf(stderr, " | zoom button on %u hold %u done %u area %08x %04x | touch at %.0f %.0f", rd8(b + 0x5Du), rd8(b + 0x5Eu), rd8(b + 0x5Fu), rd32(ba + 4), rd16(ba + 0x16u), F(touch + 0x10u), F(touch + 0x14u));
    const uint32_t count = rd32(m + 0x1ACu), list = Ptr(m + 0x1B4u);
    for (uint32_t i = 0; i < count && i < 20 && Heap(list); i++) {
        const uint32_t p = Ptr(list + 4 * i);
        if (Heap(p) && rd8(p + 0x6Cu)) std::fprintf(stderr, " | pin %u state %u at %.1f %.1f colour %u", i, rd8(p + 0x6Cu), F(p + 0x90u), F(p + 0x94u), rd8(p + 0x98u));
    }
    for (uint32_t i = 0; i < 40; i++) {
        const uint32_t p = scene + 0x136u + 6 * i;
        if (rd16(p + 4) & 0xFFu) std::fprintf(stderr, " | stored %u: %d %d %u", i, static_cast<int16_t>(rd16(p)), static_cast<int16_t>(rd16(p + 2)), rd16(p + 4) & 0xFFu);
    }
    std::fputc('\n', stderr);
}

void CloseMap(CPU* c, const char* why);
// a cancel while the map is still closing for Gear or Items: no page after it
void NoPage(const char* why) {
    if (!g_then) return;
    g_then = 0;
    std::fprintf(stderr, "menu: the switch is given up (%s): back to play\n", why);
}
#include "map_pad.inc"

bool OpenMap(CPU* c, uint32_t ui, double now, const char* how) {
    g_mgr = Ptr(kFreezeMgr); g_ui = ui; g_opened = now; g_then = 0;
    g_frozen.store(true);   // (before the call: a quick save in between is refused)
    albw_game_freeze(c, 1);
    if (Kind(g_mgr) != 1) { g_frozen.store(false); std::fprintf(stderr, "menu: map refused: the freeze did not take (kind %d)\n", Kind(g_mgr)); return false; }
    MapLive(true);
    if (g_live) PadReset();
    Publish(PageMap);
    std::fprintf(stderr, "menu: map opened (%s), the game is paused (freeze kind 1)\n", how);
    return true;
}

// MAPPAD2: a switch is over (arrived, or given up): what is still held stays hidden from the game until it comes up
void SwitchEnd(int page) {
    g_switching = false; g_leaving = false; g_then = 0;
    g_press_b = false; g_give_up = false;
    g_closes.fetch_add(1);
    Publish(page);
}

// MAPPAD / MAPPAD2: each game frame between one page and the next
void Switching(CPU* c, uint32_t ui, int page, double now) {
    g_switch_frames++;
    if (g_give_up.exchange(false) && g_then) { g_then = 0; std::fprintf(stderr, "menu: the switch is given up (B, Select, Start or the pad gone): back to play\n"); }
    const char* const to = g_then == PageGear ? "Gear" : g_then == PageItems ? "Items" : g_then == PageMap ? "the map" : "play";
    const bool open = page == 3 || page == 4;
    if (g_leaving) {   // the game's page is still up: B, again if it was not taken (a page still opening)
        if (open) {
            g_press_b = g_leave_frames++ % 24 < 6;
            if (now - g_switch_at > 1.5) { std::fprintf(stderr, "menu: switch to %s refused: the page did not close\n", to); SwitchEnd(page == 4 ? PageItems : PageGear); }
            return;
        }
        g_press_b = false; g_leaving = false; g_closed_frames = 0; g_switch_at = now;
        std::fprintf(stderr, "menu: the page closed %d frames after the press, on to %s\n", g_switch_frames, to);
    }
    if (open) {
        if (!g_then) { g_leaving = true; g_leave_frames = 0; g_switch_at = now; return; }   // (given up after the tab was touched: close it again)
        std::fprintf(stderr, "menu: the %s page opened %d frames (%.0f ms) after the last one closed\n", page == 4 ? "Items" : "Gear", g_switch_frames, (now - g_switch_at) * 1000.0);
        SwitchEnd(page == 4 ? PageItems : PageGear);
        return;
    }
    if (!g_then) {
        if (!g_switch_tapped || now - g_switch_at > 0.7) SwitchEnd(PageNone);
        return;
    }
    const char* why = Refusal(false);
    // (live_pause.cpp has to see the freeze gone once. The paused picture (not live) also waits for the Gear / Items row to be back: frozen at once it would keep the half-closed page)
    if (++g_closed_frames < (!g_live && g_then == PageMap ? 40 : 4) && !why) why = "the last page is only just closed";
    if (g_then == PageMap) {
        if (!why) {
            std::fprintf(stderr, "menu: back to the map, %d frames after the press\n", g_switch_frames);
            SwitchEnd(OpenMap(c, ui, now, "from the game's page") ? PageMap : PageNone);
            return;
        }
    } else if (!why && (!g_switch_tapped || now - g_tapped_at > 0.2)) {   // (a tab just after a page's closing is not always taken: touched again)
        g_tapped_at = now;
        g_tap_x = g_then == PageGear ? 112 : 240;
        g_tap_until.store(now + 0.12);
        g_switch_tapped = true;
    }
    if (now - g_switch_at > 1.5) {
        std::fprintf(stderr, "menu: switch to %s refused: %s\n", to, g_switch_tapped ? "the game did not open it" : why ? why : "not possible here");
        SwitchEnd(PageNone);
    }
}

void CloseMap(CPU* c, const char* why) {
    if (g_page.load() != PageMap) return;
    if (g_live) {
        std::fprintf(stderr, "map: longest frame gap while it was up %.0f ms\n", g_pad.gap * 1000.0);
        PadReset();
    }
    const uint32_t mgr = Ptr(kFreezeMgr);
    g_closes.fetch_add(1);   // (before the game runs again)
    if (g_live && g_ui && Ui() == g_ui && rd8(g_ui + 0x78u) != 0) {   // MAPLIVE1: the game's own page was opened from the live map: the freeze and the page's channel are its own from here
        g_kept[0].at = 0;
        MapLive(false);
        g_then = 0;
        std::fprintf(stderr, "menu: map closed: the game's own page %u takes over (freeze kind %d)\n", rd8(g_ui + 0x78u), Kind(mgr));
        g_frozen.store(false);
        Publish(PageNone);
        return;
    }
    MapLive(false);
    if (g_frozen.load() && mgr == g_mgr && Kind(mgr) == 1) { albw_game_freeze(c, 0); std::fprintf(stderr, "menu: map closed (%s), the game goes on (freeze kind %d)\n", why, Kind(mgr)); }
    else g_then = 0, std::fprintf(stderr, "menu: map closed (%s), the freeze is not ours any more and is left alone (kind %d)\n", why, Kind(mgr));
    g_frozen.store(false);
    if (g_then) {
        g_switching = true; g_switch_tapped = false; g_switch_frames = 0; g_switch_at = Now();
        g_leaving = false; g_give_up = false; g_closed_frames = 3;
        return;
    }
    Publish(PageNone);
}

// SETPAUSE: in VR the game stands still while the port's settings menu (Select + Start, F1) is open, by the same freeze as the map's: the world is still drawn and follows the head.
//   PWR_ALBW_VR_SETTINGS_PAUSE=1 (default in VR) | 0: the game runs on under the menu, as before.
// Only from normal play and only from no freeze (the reasons the map may not open, a fade, a co-op room; the name box and the launcher are not the settings); the one we set is the one we release.
// It stays until the menu closes, also with the pad pulled out or the headset out of focus (the player can't react then); F1 and a pad plugged in again still close the menu.
// A quick save asked for while it is on releases it first and is made a few game frames later, so no state is saved frozen.
std::atomic<bool> g_set_frozen{false};    // our freeze for the menu is on (or being set)
std::atomic<int> g_save{0};               // a quick save waiting: 1 asked for, 2 the game is running again, make it
std::atomic<double> g_save_at{0};
bool g_set_pause;
uint32_t g_set_mgr;

void SettingsPause(CPU* c) {
    static const char *latch, *told;
    static int ready;
    if (!g_set_pause) return;
    const bool open = albw_overlay_visible() && !albw_overlay_naming() && !albw_overlay_launcher_mode();
    if (!open) { latch = told = nullptr; ready = 0; }
    const bool saving = g_save.load() != 0;
    if (g_set_frozen.load()) {
        const char* why = !open ? "the menu closed" : albw_coop_busy() ? "a co-op room" : saving ? "a quick save is wanted" : nullptr;
        const uint32_t mgr = Ptr(kFreezeMgr);
        if (mgr != g_set_mgr || Kind(mgr) != 1) {
            std::fprintf(stderr, "settings pause: the freeze is not ours any more and is left alone (kind %d)\n", Kind(mgr));
            g_set_frozen.store(false);
        } else if (why) {
            albw_game_freeze(c, 0);
            std::fprintf(stderr, "settings pause: released (%s), the game goes on (freeze kind %d)\n", why, Kind(mgr));
            g_set_frozen.store(false);
            ready = 0;
        }
        return;
    }
    if (g_save.load() == 1) {   // a few game frames without the freeze, then the state is taken
        static int frames;
        if (++frames >= 4) { frames = 0; g_save.store(2); }
    }
    if (!open || saving) return;
    const char* why = latch;
    if (!why && albw_coop_busy()) why = "in a co-op room";
    if (!why && (g_page.load() != PageNone || g_switching.load())) why = "a page or the map is up";
    if (!why) why = Refusal(false, true);
    if (!why && pica_fade() > 0.02f) why = "a fade";
    if (why) {
        ready = 0;
        if (why != told) std::fprintf(stderr, "settings pause: not frozen: %s\n", why);
        told = why;
        return;
    }
    if (++ready < 4) return;   // (after a page or the map: the game, and live_pause.cpp, see the freeze gone first)
    ready = 0;
    told = nullptr;
    g_set_mgr = Ptr(kFreezeMgr);
    g_set_frozen.store(true);   // (before the call: a quick save in between waits)
    albw_game_freeze(c, 1);
    if (Kind(g_set_mgr) != 1) { g_set_frozen.store(false); latch = "the freeze did not take"; std::fprintf(stderr, "settings pause: the freeze did not take (kind %d)\n", Kind(g_set_mgr)); return; }
    std::fprintf(stderr, "settings pause: the settings menu is open, the game is paused (freeze kind 1)\n");
}

// the game's area changes, for the refusals
void AreaWatch(double now) {
    const uint32_t st = Ptr(kStage);
    if (Heap(st)) {
        const uint32_t area = rd8(st + 0x18u) << 8 | (rd32(st + 0x1Cu) & 0xFFu);
        if (g_area != 0xFFFFFFFFu && area != g_area) { g_area_running = true; g_area_t = now; }
        g_area = area;
    }
    if (g_area_running && now - g_area_t > 2.0) g_area_running = false;
}

void Frame(CPU* c) {
    static unsigned loads_seen;
    if (g_stall_at >= 0 && g_page.load() == PageMap && albw_test_clock(0) >= g_stall_at) {   // (a test)
        g_stall_at = -1;
        const double seen = g_shown.load();
        std::fprintf(stderr, "menu: test: the game's thread held 2000 ms\n");
        std::this_thread::sleep_for(std::chrono::seconds(2));
        g_shown.store(seen);
    }
    const double now = Now();
    static double last_frame;
    if (now - last_frame > 0.5) {   // after a stall the panel gets its 1.5 s again: the game may run before the headset's thread has sent a frame
        if (last_frame > 0 && g_page.load() == PageMap) std::fprintf(stderr, "menu: %.1f s without a game frame, the map stays: the panel gets 1.5 s again\n", now - last_frame);
        g_opened = now;
    }
    last_frame = now;
    MapLog();
    if (const unsigned l = g_loaded.load(); l != loads_seen) {   // a state was loaded: nothing of ours is in it
        loads_seen = l;
        g_area = 0xFFFFFFFFu; g_area_running = false;
        g_want_map = 0; g_want_gear = 0; g_kept_n = 0;
        g_switching = false; g_then = 0;
        g_leaving = false; g_press_b = false; g_want_leave = 0; g_give_up = false;
        PadReset();
    }
    AreaWatch(now);
    SettingsPause(c);
    const bool close_asked = g_close_why.load() != nullptr;
    const char* asked = g_close_why.exchange(nullptr);
    const bool want_map = g_want_map.exchange(0) != 0, want_gear = g_want_gear.exchange(0) != 0;
    const uint32_t ui = Ui();
    const int page = ui ? rd8(ui + 0x78u) : 0;

    const int want_switch = g_want_switch.exchange(0), want_leave = g_want_leave.exchange(0);
    if (g_switching) { Switching(c, ui, page, now); return; }
    if (want_leave && (page == 3 || page == 4)) {   // MAPPAD2: LT / RT on the game's page
        const bool left = want_leave == 2;
        g_then = page == 4 ? (left ? PageGear : PageMap) : (left ? PageMap : PageItems);   // (page 4 Items, 3 Gear)
        Publish(page == 4 ? PageItems : PageGear);
        g_switching = true; g_leaving = true; g_give_up = false; g_switch_tapped = false; g_switch_frames = g_leave_frames = 0; g_switch_at = now;
        std::fprintf(stderr, "menu: %s in %s: on to %s\n", left ? "LT" : "RT", page == 4 ? "Items" : "Gear", g_then == PageMap ? "the map" : g_then == PageGear ? "Gear" : "Items");
        return;
    }
    if (g_page.load() == PageMap) {
        const char* why = nullptr;
        const char* to = nullptr;
        if (want_switch && !close_asked && !g_pad.closing) {
            g_then = want_switch;
            to = want_switch == PageGear ? "for Gear" : "for Items";
            if (g_live) g_pad.closing = to;
        }
        if (close_asked && g_live) { NoPage(asked); if (!g_pad.closing) g_pad.closing = asked; }   // (MAPPAD: what runs is ended first)
        else if (close_asked) why = asked;
        if (!why && to && !g_live) why = to;
        if (why) {}
        else if (Ptr(kFreezeMgr) != g_mgr || ui != g_ui) why = "the game's manager or lower screen changed";
        else if ((why = Refusal(true)) != nullptr) {}
        else if (now - g_opened > 1.5 && now - g_shown.load() > 1.5) {
            const char* gone = "the panel is not showing (failed, or the headset session ended)";
            if (!g_live) why = gone;
            else if (!g_pad.closing) g_pad.closing = gone;
        }
        if (why) {
            if (why != to) g_then = 0;   // (closed for another reason: no page after it)
            CloseMap(c, why);
        } else if (g_live) PadFrame(c);
        return;
    }
    Publish(page == 4 ? PageItems : page == 3 ? PageGear : PageNone);
    if (want_gear) {
        if (const char* why = Refusal(false)) std::fprintf(stderr, "menu: gear refused: %s\n", why);
        else { g_tap_x = 112; g_tap_until.store(now + 0.12); std::fprintf(stderr, "menu: gear asked for (LT): a touch on the game's Gear button\n"); }
    }
    if (want_map) {
        if (const char* why = Refusal(false)) std::fprintf(stderr, "menu: map refused: %s\n", why);
        else OpenMap(c, ui, now, "Select tap");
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
    *x = g_tap_x.load(); *y = 225;   // the Gear button (112) or the Items button (240), in both of the row's layouts (albw/screen.cpp)
    return 1;
}
// MAPPAD: video.c gives the pad's buttons (map_pad.inc's bits), input.c takes the touch, video.c draws the pointer
extern "C" int albw_map_live(void) { return g_live ? 1 : 0; }
extern "C" void albw_menu_ask_switch(int gear) { if (g_page.load() == PageMap) g_want_switch = gear ? PageGear : PageItems; }
extern "C" int albw_menu_switching(void) { return g_switching.load() ? 1 : 0; }
// MAPPAD2: video.c asks (LT / RT on the game's page; B / Select / Start during a switch), input.c gives the game the B made here
extern "C" int albw_menu_switch_on(void) { return g_switch_menu ? 1 : 0; }
extern "C" void albw_menu_ask_leave(int left) { g_want_leave = left ? 2 : 1; }
extern "C" void albw_menu_give_up(void) { g_give_up = true; }
extern "C" int albw_menu_press_b(void) { return g_press_b.load() ? 1 : 0; }
extern "C" void albw_map_key(unsigned bit, int down) {
    if (down) { g_keys.fetch_or(bit); g_presses.fetch_or(bit); }
    else g_keys.fetch_and(~bit);
}
extern "C" int albw_map_touch(int* x, int* y) {
    const int t = g_touch.load();
    if (t < 0) return 0;
    *x = t & 0xFFFF; *y = t >> 16;
    return 1;
}
extern "C" int albw_map_pointer(float* x, float* y) {
    if (!g_live || g_page.load() != PageMap || g_switching) return 0;
    *x = g_px.load(); *y = g_py.load();
    return 1;
}
extern "C" void albw_menu_panel_shown(void) { g_shown.store(Now()); }
extern "C" int albw_menu_panel_broken(void) { return g_fail_at >= 0 && albw_test_clock(0) >= g_fail_at; }
// state.c, with every guest thread parked: the loaded game has its own freeze state; ours is forgotten and nothing is written to the game
extern "C" void albw_menu_state_loaded(void) {
    g_set_frozen.store(false);   // SETPAUSE: the same for the settings' freeze, and a quick save still waiting is dropped
    g_save.store(0);
    if (g_page.load() == PageMap) { g_closes.fetch_add(1); std::fprintf(stderr, "menu: map closed (a state was loaded): our freeze forgotten, nothing written to the game\n"); }
    g_frozen.store(false);
    g_switching = false;
    g_press_b = false;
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
// SETPAUSE: state.c (the quick save), the game's threads parked: 1 = our freeze is on, the save is made later (albw_settings_save_due)
extern "C" int albw_settings_save_wait(void) {
    if (!g_set_frozen.load()) return 0;
    g_save_at.store(Now());
    g_save.store(1);
    std::fprintf(stderr, "settings pause: a quick save waits for the game to run again\n");
    return 1;
}
// state.c, each of the main loop's frames: 1 make the save now (then albw_settings_save_done), -1 give it up, 0 nothing
extern "C" int albw_settings_save_due(void) {
    const int s = g_save.load();
    if (s == 2) return 1;
    if (s == 1 && Now() - g_save_at.load() > 3.0) { g_save.store(0); return -1; }
    return 0;
}
extern "C" void albw_settings_save_done(void) { g_save.store(0); }

namespace {
void SettingsFrame(CPU* c) {   // PWR_ALBW_VR_MENU=0: the settings' pause alone
    static unsigned loads_seen;
    if (const unsigned l = g_loaded.load(); l != loads_seen) { loads_seen = l; g_area = 0xFFFFFFFFu; g_area_running = false; }
    AreaWatch(Now());
    SettingsPause(c);
}
}  // namespace

extern "C" void albw_menu_install(void) {
    if (vr_xr_stage() < 2) return;
    { const char* e = std::getenv("PWR_ALBW_VR_SETTINGS_PAUSE"); g_set_pause = !(e && *e == '0'); }
    std::fprintf(stderr, g_set_pause ? "settings pause: on, the game stands still under the settings menu (PWR_ALBW_VR_SETTINGS_PAUSE=0: off)\n" : "settings pause: off (PWR_ALBW_VR_SETTINGS_PAUSE=0)\n");
    if (!albw_menu_on()) {
        std::fprintf(stderr, "menu: off (PWR_ALBW_VR_MENU=0)\n");
        if (g_set_pause && (rd32(kFreeze) != 0xE92D4070u || !rt_add_call_hook(kFrame, SettingsFrame))) { g_set_pause = false; std::fprintf(stderr, "settings pause: NOT available (not the code expected, or no hook left)\n"); }
        return;
    }
    { const char* e = std::getenv("PWR_ALBW_VR_MAP_LIVE"); g_live = !(e && *e == '0'); }
    std::fprintf(stderr, g_live ? "map live: on, the map by gamepad (PWR_ALBW_VR_MAP_LIVE=0: off)\n" : "map live: off (PWR_ALBW_VR_MAP_LIVE=0): the map is a paused picture\n");
    if (const char* e = std::getenv("PWR_ALBW_VR_MAP_LIVE_LOG"); e && *e == '1') g_live_log = true;
    { const char* e = std::getenv("PWR_ALBW_VR_MENU_SWITCH"); g_switch_menu = !(e && *e == '0'); }
    if (const char* e = std::getenv("PWR_ALBW_VR_MENU_TEST_FAIL"); e && *e) g_fail_at = std::atof(e);
    if (const char* e = std::getenv("PWR_ALBW_VR_MENU_TEST_STALL"); e && *e) g_stall_at = std::atof(e);
    if (rd32(kFreeze) != 0xE92D4070u || !rt_add_call_hook(kFrame, Frame)) {
        std::fprintf(stderr, "menu: the map is NOT available (not the code expected, or no hook left)\n");
        if (g_set_pause) std::fprintf(stderr, "settings pause: NOT available either\n");
        g_set_pause = false;
        g_live = false;
        g_switch_menu = false;
        return;
    }
    std::fprintf(stderr, g_switch_menu ? "menu: LT / RT in Items and Gear lead to the map and the other page (PWR_ALBW_VR_MENU_SWITCH=0: off)\n" : "menu: LT / RT in Items and Gear as before (PWR_ALBW_VR_MENU_SWITCH=0)\n");
    rt_add_call_hook(kAreaEnd, [](CPU*) { g_area_running = false; });
    std::fprintf(stderr, "menu: on (PWR_ALBW_VR_MENU=0: off): RT items, LT gear, Select tap the map\n");
}
