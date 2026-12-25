// MAPPAD: the live map by gamepad (part of menu_panel.cpp, inside its namespace). Only with the map live (PWR_ALBW_VR_MAP_LIVE, default on).
// A small pointer on the panel; the game gets no button or stick while the map is up, only the touches made here.
//   left stick / D-pad: move the pointer (zoomed in, pushing against an edge scrolls)   X: zoom   Y: a pin at the pointer
//   LT / RT, or A on the Gear / Items tab under the map: our map closes and the game's page opens (menu_panel.cpp)
//   A: a touch at the pointer, held as long as A   pin menu: left / right choose, A picks, B closes it   B / Select / Start: close
// Game facts used (USA, code.bin; screen = lower-screen pixels, "centred" = the touch manager's own: x - 160, 120 - y):
//   map = *(lower screen + 0x154), table 0x6F1A4C. s8 +0x15C zoom (0 whole, 2 zoomed, 1 / 3 on the way), s8 +0x208 pins left.
//   scroll: floats +0x248 / +0x24C (now), +0x250 / +0x254 (target), limited to -164..164 by the game's drag (0x449B60), its glide (0x4484E0) and its centring (0x449C40).
//     A drag writes now = target; the same is written here. Zoomed in, a pin is on screen (centred) at its +0x90 / +0x94 plus the scroll.
//   the map's picture: centred x -97..67, y -71..98 (0x455CD0) = pixels x 63..227, y 22..191.
//   pin menu = scene +0xA0: u8 +0x0D / +0x0E 3 3 = open, 0 0 = closed; its four buttons are the widgets at +0xEC..+0xF8
//     (size +0x3C / +0x40, anchor u8 +0x47, 3x4 matrix +0x48: 0x4077E4, 0x568AA4).
constexpr uint32_t kMapTable = 0x006F1A4Cu;
enum { KeyA = 1, KeyB = 2, KeyX = 4, KeyY = 8, KeyLeft = 16, KeyRight = 32, KeyUp = 64, KeyDown = 128 };
std::atomic<unsigned> g_keys{0}, g_presses{0};   // held / newly pressed (video.c)
std::atomic<int> g_touch{-1};                    // the touch made here: y << 16 | x, -1: none
std::atomic<float> g_px{145.f}, g_py{106.f};     // the pointer (kept for the session; the middle of the map at first)

enum { ActNone, ActHold, ActTapZoom, ActTapChoice, ActTapDismiss, ActDrag, ActDragBack };
struct Pad {
    int act, frame, from_zoom, choice, menu_sel, stick_dir;
    float tx, ty, fx, fy, saved_x, saved_y, scroll_x, scroll_y;
    bool menu, waiting_pin, scrolling, plain;
    int zoom_tries;
    unsigned later;   // X or Y pressed while a touch was still running: done right after it (the last one counts)
    float pins[20][2];
    int pins_n, pin_wait, zoom_wait;
    double last, repeat, gap;
    const char* closing;
    int closing_frames;
} g_pad;

void Touch(float x, float y) {
    const int ix = static_cast<int>(std::lround(std::fmax(0.f, std::fmin(319.f, x))));
    const int iy = static_cast<int>(std::lround(std::fmax(0.f, std::fmin(205.f, y))));   // (never down to the Gear / Items tabs)
    g_touch.store(iy << 16 | ix);
}
void Lift() { g_touch.store(-1); }

uint32_t Map() {
    const uint32_t ui = Ui(), m = Heap(ui) ? Ptr(ui + 0x154u) : 0;
    return Heap(m) && rd32(m) == kMapTable ? m : 0;
}
uint32_t PinMenu() { const uint32_t s = Ptr(kScene); return Heap(s) ? Ptr(s + 0xA0u) : 0; }
int MenuState(uint32_t menu) {   // 0 closed, 3 open, 1 on the way
    if (!Heap(menu)) return 0;
    const int a = rd8(menu + 0x0Du), b = rd8(menu + 0x0Eu);
    return a == 0 && b == 0 ? 0 : a == 3 && b == 3 ? 3 : 1;
}
// the four choices' middles on screen, left to right: remove, red, blue, yellow
bool Choices(uint32_t menu, float out[4][2]) {
    for (int i = 0; i < 4; i++) {
        const uint32_t o = Ptr(menu + 0xECu + 4 * i);
        if (!Heap(o)) return false;
        const int anchor = rd8(o + 0x47u), ax = anchor & 3, ay = anchor >> 2 & 3;
        const float w = F(o + 0x3Cu), h = F(o + 0x40u);
        const float cx = (ax == 0 ? -0.5f * w : ax == 2 ? -w : 0.f) + 0.5f * w;
        const float cy = (ay == 0 ? 0.5f * h : ay == 2 ? h : 0.f) - 0.5f * h;
        out[i][0] = 160.f + F(o + 0x48u) * cx + F(o + 0x4Cu) * cy + F(o + 0x54u);
        out[i][1] = 120.f - (F(o + 0x58u) * cx + F(o + 0x5Cu) * cy + F(o + 0x64u));
        if (!(out[i][0] >= 0.f && out[i][0] < 320.f && out[i][1] >= 0.f && out[i][1] < 206.f)) return false;
    }
    for (int i = 0; i < 4; i++)
        for (int j = i + 1; j < 4; j++)
            if (out[j][0] < out[i][0]) { std::swap(out[i][0], out[j][0]); std::swap(out[i][1], out[j][1]); }
    return true;
}
int PinsPlaced(uint32_t map, float out[20][2]) {
    const uint32_t count = rd32(map + 0x1ACu), list = Ptr(map + 0x1B4u);
    int n = 0;
    for (uint32_t i = 0; i < count && i < 20 && Heap(list); i++) {
        const uint32_t p = Ptr(list + 4 * i);
        if (Heap(p) && rd8(p + 0x6Cu)) { out[n][0] = F(p + 0x90u); out[n][1] = F(p + 0x94u); n++; }
    }
    return n;
}

void PadReset() {
    Lift();
    if (g_pad.menu) { g_px = g_pad.saved_x; g_py = g_pad.saved_y; }
    g_pad = Pad{};
    g_keys = 0; g_presses = 0;
}

void PadPinResult(uint32_t map) {
    float now[20][2];
    const int n = PinsPlaced(map, now), left = static_cast<int8_t>(rd8(map + 0x208u));
    int found = -1;
    for (int i = 0; i < n && found < 0; i++) {
        bool old = false;
        for (int j = 0; j < g_pad.pins_n && !old; j++) old = now[i][0] == g_pad.pins[j][0] && now[i][1] == g_pad.pins[j][1];
        if (!old) found = i;
    }
    if (n <= g_pad.pins_n || found < 0) {
        if (--g_pad.pin_wait <= 0) { g_pad.waiting_pin = false; std::fprintf(stderr, "map: pin refused: the game did not take it (pointer %.0f,%.0f)\n", g_pad.tx, g_pad.ty); }
        return;
    }
    g_pad.waiting_pin = false;
    const int zoom = static_cast<int8_t>(rd8(map + 0x15Cu));
    const float x = now[found][0], y = now[found][1];
    if (zoom == 2) {
        const float sx = 160.f + x + F(map + 0x248u), sy = 120.f - (y + F(map + 0x24Cu));
        std::fprintf(stderr, "map: pin placed (zoomed): the game has %.1f,%.1f; its point on screen %.1f,%.1f, pointer %.1f,%.1f (off by %.1f,%.1f); %d pins left\n",
                     x, y, sx, sy, g_pad.tx, g_pad.ty, sx - g_pad.tx, sy - g_pad.ty, left);
    } else {   // (the whole map's scale is measured, not read from the code: centred (-10, 10.25) + stored / 2.7875, from two pins of one run)
        const float sx = 150.f + x / 2.7875f, sy = 109.75f - y / 2.7875f;
        std::fprintf(stderr, "map: pin placed (whole map): the game has %.1f,%.1f; its point on screen about %.1f,%.1f, pointer %.1f,%.1f (off by %.1f,%.1f); %d pins left\n",
                     x, y, sx, sy, g_pad.tx, g_pad.ty, sx - g_pad.tx, sy - g_pad.ty, left);
    }
}

// the touch in progress, one game frame further
void PadAct(unsigned keys) {
    const int f = ++g_pad.frame;
    switch (g_pad.act) {
    case ActHold:
        if ((keys & KeyA) || f < 5) Touch(g_px, g_py);
        else { Lift(); g_pad.act = ActNone; }
        break;
    case ActTapZoom: case ActTapChoice: case ActTapDismiss:
        if (f < 6) break;
        Lift();
        if (f >= 12) g_pad.act = ActNone;   // (a few frames up before the next touch)
        break;
    case ActDrag:   // from the pin button (22,137); the pin's point lands 12 px above the finger
        if (f <= 5) Touch(22.f, 137.f);
        else if (f <= 15) Touch(22.f + (g_pad.tx - 22.f) * (f - 5) / 10.f, 137.f + (g_pad.ty + 12.f - 137.f) * (f - 5) / 10.f);
        else if (f <= 22) Touch(g_pad.tx, g_pad.ty + 12.f);
        else { Lift(); g_pad.act = ActNone; g_pad.waiting_pin = true; g_pad.pin_wait = 60; }
        break;
    case ActDragBack:   // cancelled: back onto the pin button, outside the map, and let go there
        if (f <= 6) Touch(g_pad.fx + (22.f - g_pad.fx) * f / 6.f, g_pad.fy + (137.f - g_pad.fy) * f / 6.f);
        else if (f <= 10) Touch(22.f, 137.f);
        else { Lift(); if (f >= 16) g_pad.act = ActNone; }
        break;
    }
}
void PadStart(int act) { g_pad.act = act; g_pad.frame = 0; }
void PadTap(int act, float x, float y) { PadStart(act); Touch(x, y); }

// zoomed in and pushed past an edge: the scroll moves instead, to the game's limit. Returns how much of the push was used
bool Scroll(uint32_t map, int axis, float by) {
    const uint32_t now = map + (axis ? 0x24Cu : 0x248u);
    float& acc = axis ? g_pad.scroll_y : g_pad.scroll_x;
    const float have = F(now);
    if (!(std::fabs(acc - have) <= 1.f)) acc = have;
    if ((by > 0 && have >= 163.5f) || (by < 0 && have <= -163.5f)) return false;
    acc = std::fmax(-164.f, std::fmin(164.f, acc + by));
    const float v = std::round(acc);
    uint32_t w; std::memcpy(&w, &v, 4);
    wr32(now, w);
    wr32(map + (axis ? 0x254u : 0x250u), w);
    wr32(map + (axis ? 0x25Cu : 0x258u), w);
    wr32(map + 0x260u, 0);   // (no glide of the game's from here)
    wr32(map + 0x264u, 0);
    wr32(map + 0x268u, 0);
    return true;
}

void PadMove(uint32_t map, unsigned keys, float dt) {
    int lx, ly, rx, ry; input_sticks(&lx, &ly, &rx, &ry);
    float x = lx / 32767.f, y = ly / 32767.f, len = std::sqrt(x * x + y * y);
    const float dead = 0.2f;
    float vx = 0.f, vy = 0.f;   // px a second, y up
    if (len > dead) {
        const float t = std::fmin(1.f, (len - dead) / (1.f - dead)), speed = 130.f * t * (0.35f + 0.65f * t);
        vx = x / len * speed; vy = y / len * speed;
    }
    const int dx = ((keys & KeyRight) != 0) - ((keys & KeyLeft) != 0), dy = ((keys & KeyUp) != 0) - ((keys & KeyDown) != 0);
    if (dx) vx = dx * 70.f;
    if (dy) vy = dy * 70.f;
    if (vx == 0.f && vy == 0.f) return;
    float px = g_px, py = g_py;
    float nx = px + vx * dt, ny = py - vy * dt;
    // (no scrolling while A holds: that touch drags, and the game has its own say then)
    const bool zoomed = map && static_cast<int8_t>(rd8(map + 0x15Cu)) == 2 && g_pad.act == ActNone;
    bool scrolled = false;
    if (zoomed && vx < 0 && py <= 191.f && px >= 63.f && nx < 63.f && Scroll(map, 0, -vx * 1.6f * dt)) { nx = 63.f; scrolled = true; }
    if (zoomed && vx > 0 && py <= 191.f && nx > 227.f && Scroll(map, 0, -vx * 1.6f * dt)) { nx = 227.f; scrolled = true; }
    if (zoomed && vy > 0 && nx >= 63.f && ny < 22.f && Scroll(map, 1, -vy * 1.6f * dt)) { ny = 22.f; scrolled = true; }
    if (zoomed && vy < 0 && nx >= 63.f && py <= 191.f && ny > 191.f && Scroll(map, 1, -vy * 1.6f * dt)) { ny = 191.f; scrolled = true; }
    // the map, the column left of it (zoom button, pins; it reaches higher) and the Gear / Items tabs below both
    nx = std::fmax(10.f, std::fmin(227.f, nx));
    ny = std::fmax(nx < 63.f ? 10.f : 22.f, std::fmin(228.f, ny));
    g_px = nx; g_py = ny;
    if (scrolled != g_pad.scrolling) {
        g_pad.scrolling = scrolled;
        if (g_live_log) std::fprintf(stderr, "map: edge scroll %s at %.0f %.0f (pointer %.0f,%.0f)\n", scrolled ? "starts" : "stops", F(map + 0x248u), F(map + 0x24Cu), nx, ny);
    }
}

// A pressed with the pointer on the row under the map. With the bell (bit 0 of u8 lower screen +0x176: 13 in play, 12 without) the row has the bell first, and Gear begins at about x 57 and
// ends at about 188 (read off the panel's picture); without it Gear is the left half. The bell's own page (the flights) isn't opened from here: its touch would hand the pad to a page we don't work
void PadTab() {
    const uint32_t ui = Ui();
    const bool bell = Heap(ui) && (rd8(ui + 0x176u) & 1u) != 0;
    if (bell && g_px < 57.f) { std::fprintf(stderr, "map: the bell is not rung from the panel (A on its tab does nothing)\n"); return; }
    g_want_switch = g_px < (bell ? 188.f : 160.f) ? PageGear : PageItems;
}

// MAPPAD2: another map than the field's (a dungeon's floors: another class at lower screen +0x154): the pointer, A and the close buttons only; no zoom, pins or scroll
void PadPlain(CPU* c, unsigned press, unsigned keys, float dt) {
    if (!g_pad.plain) { g_pad.plain = true; std::fprintf(stderr, "map: not the field's map (a dungeon's): pointer, A and B only\n"); }
    PadAct(g_pad.closing ? 0u : keys);
    if (press & KeyB) { NoPage("B"); if (!g_pad.closing) g_pad.closing = "B"; }
    if (g_pad.closing) {   // (the touch is let go first)
        if (g_pad.act == ActNone) CloseMap(c, g_pad.closing);
        else { Lift(); g_pad.act = ActNone; }
        return;
    }
    PadMove(0, keys, dt);
    if (press & (KeyX | KeyY)) std::fprintf(stderr, "map: %s: not on this map\n", press & KeyX ? "zoom" : "pin");
    if (g_pad.act != ActNone || !(press & KeyA)) return;
    if (g_py >= 213.f) PadTab();
    else { PadStart(ActHold); Touch(g_px, g_py); }
}

// each game frame while the map is up
void PadFrame(CPU* c) {
    const double now = Now();
    const float dt = g_pad.last > 0 ? static_cast<float>(std::fmin(now - g_pad.last, 0.05)) : 0.f;
    if (g_pad.last > 0) g_pad.gap = std::fmax(g_pad.gap, now - g_pad.last);
    g_pad.last = now;
    unsigned press = g_presses.exchange(0);
    const unsigned keys = g_keys.load();
    const uint32_t map = Map(), menu = PinMenu();
    if (!map) { PadPlain(c, press, keys, dt); return; }
    static const char* const kChoice[4] = {"remove", "red", "blue", "yellow"};
    const int ms = MenuState(menu), zoom = static_cast<int8_t>(rd8(map + 0x15Cu));

    PadAct(g_pad.closing ? 0u : keys);
    if (g_pad.waiting_pin) PadPinResult(map);
    if (g_pad.zoom_wait > 0) {
        if (zoom != g_pad.from_zoom) { g_pad.zoom_wait = 0; std::fprintf(stderr, "map: zoom %s\n", g_pad.from_zoom == 0 ? "in" : "out"); }
        else if (--g_pad.zoom_wait == 0) {   // (the game's button can be off, as while a pin drops: touched again, up to six times in all)
            if (!g_pad.closing && ms == 0 && g_pad.act == ActNone && ++g_pad.zoom_tries < 6) { g_pad.zoom_wait = 25; PadTap(ActTapZoom, 25.f, 18.f); }
            else std::fprintf(stderr, "map: zoom refused: the game did not take it\n");
        }
    }
    // the pin menu came or went
    float ch[4][2];
    if (ms == 3 && !g_pad.menu && Choices(menu, ch)) {
        g_pad.menu = true;
        g_pad.later = 0;
        g_pad.saved_x = g_px; g_pad.saved_y = g_py;
        g_pad.menu_sel = 1;
        for (int i = 2; i < 4; i++) if (std::fabs(ch[i][0] - g_pad.saved_x) < std::fabs(ch[g_pad.menu_sel][0] - g_pad.saved_x)) g_pad.menu_sel = i;   // (never "remove" at first)
        g_pad.stick_dir = 2;   // (the stick has to come back to the middle first)
        std::fprintf(stderr, "map: pin menu opened (choices at x %.0f %.0f %.0f %.0f, y %.0f)\n", ch[0][0], ch[1][0], ch[2][0], ch[3][0], ch[0][1]);
    } else if (ms == 0 && g_pad.menu) {
        g_pad.menu = false;
        g_px = g_pad.saved_x; g_py = g_pad.saved_y;
        std::fprintf(stderr, "map: pin menu closed\n");
    }

    if (g_pad.closing) {   // Select, Start, B or the panel gone: end what runs, then release the freeze
        if (press & KeyB) NoPage("B");
        if (g_pad.act == ActDrag) { const int t = g_touch.load(); g_pad.fx = t < 0 ? 22.f : static_cast<float>(t & 0xFFFF); g_pad.fy = t < 0 ? 137.f : static_cast<float>(t >> 16); PadStart(ActDragBack); std::fprintf(stderr, "map: pin cancelled (the map is closing)\n"); }
        const bool busy = g_pad.act != ActNone || g_pad.waiting_pin || g_pad.zoom_wait > 0 || zoom == 1 || zoom == 3 || ms == 1;
        if (!busy && ms == 3) PadTap(ActTapDismiss, 295.f, 60.f);
        else if (!busy) { CloseMap(c, g_pad.closing); return; }
        if (++g_pad.closing_frames > 180) { std::fprintf(stderr, "map: closing without waiting any longer (action %d, zoom %d, pin menu %d)\n", g_pad.act, zoom, ms); CloseMap(c, g_pad.closing); }
        return;
    }

    if (g_pad.menu) {
        int lx, ly, rx, ry; input_sticks(&lx, &ly, &rx, &ry);
        const int dir = lx > 19000 ? 1 : lx < -19000 ? -1 : 0;
        int step = ((press & KeyRight) != 0) - ((press & KeyLeft) != 0);
        if (g_pad.stick_dir == 2) { if (!dir) g_pad.stick_dir = 0; }
        else {
            if (dir && dir != g_pad.stick_dir) { step = dir; g_pad.repeat = now + 0.4; }
            else if (dir && now >= g_pad.repeat) { step = dir; g_pad.repeat = now + 0.25; }
            g_pad.stick_dir = dir;
        }
        if (ms != 3 || g_pad.act != ActNone || !Choices(menu, ch)) return;
        g_pad.menu_sel = std::max(0, std::min(3, g_pad.menu_sel + step));
        g_px = ch[g_pad.menu_sel][0]; g_py = ch[g_pad.menu_sel][1];
        if (press & KeyB) { PadTap(ActTapDismiss, 295.f, 60.f); std::fprintf(stderr, "map: pin menu closed by B\n"); }   // (a touch on the bare wood, right of the map)
        else if (press & KeyA) { PadTap(ActTapChoice, ch[g_pad.menu_sel][0], ch[g_pad.menu_sel][1]); std::fprintf(stderr, "map: pin menu choice: %s\n", kChoice[g_pad.menu_sel]); }
        return;
    }
    if (ms != 0) {
        if (ms == 3 && (press & KeyB)) { std::fprintf(stderr, "map: the pin menu's choices could not be read: B closes the map\n"); g_pad.closing = "B"; }
        return;
    }

    if (press & KeyB) {
        g_pad.closing = "B";
        return;
    }
    if (g_pad.act == ActNone || g_pad.act == ActHold) PadMove(map, keys, dt);
    if (g_pad.act != ActNone || g_pad.waiting_pin || g_pad.zoom_wait > 0) {
        if (const unsigned k = press & (KeyX | KeyY)) g_pad.later = k & KeyX ? KeyX : KeyY;
        return;
    }
    if (g_pad.later && (zoom == 0 || zoom == 2)) {   // (not while the map is still zooming)
        if (!(press & (KeyX | KeyY | KeyA))) press |= g_pad.later;
        g_pad.later = 0;
    }
    if (press & KeyX) {
        if (zoom != 0 && zoom != 2) std::fprintf(stderr, "map: zoom refused: the map is still zooming\n");
        else { g_pad.from_zoom = zoom; g_pad.zoom_wait = 25; g_pad.zoom_tries = 0; PadTap(ActTapZoom, 25.f, 18.f); }
    } else if (press & KeyY) {
        const float px = g_px, py = g_py;
        const int left = static_cast<int8_t>(rd8(map + 0x208u));
        if (zoom != 0 && zoom != 2) std::fprintf(stderr, "map: pin refused: the map is still zooming\n");
        else if (left <= 0) std::fprintf(stderr, "map: pin refused: no pins left\n");
        else if (px < 63.f || px > 227.f || py < 22.f || py > 191.f) std::fprintf(stderr, "map: pin refused: the pointer (%.0f,%.0f) is not on the map\n", px, py);
        else {
            g_pad.tx = px; g_pad.ty = py;
            g_pad.pins_n = PinsPlaced(map, g_pad.pins);
            PadStart(ActDrag);
            Touch(22.f, 137.f);
        }
    } else if ((press & KeyA) && g_py >= 213.f) {   // on a tab (no touch of ours there: the same way as LT / RT)
        PadTab();
    } else if (press & KeyA) {
        PadStart(ActHold);
        Touch(g_px, g_py);
    }
}
