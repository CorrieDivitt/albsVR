// FPV1: a basic first-person view from Link's eyes (design: research\evidence\FPV). Included by vr_camera.cpp, inside its namespace.
//   View + Y switches it on and off while playing (video.c); neither button reaches the game. R3 lines the view up again.
//   PWR_ALBW_FPV=0: none of it (no hooks, no log, View + Y as before); unset or 1: the button works, the view starts off; 2: starts in first person (tests).
//   PWR_ALBW_FPV_EYE=<game units over Link's feet>   default 1.15
//   PWR_ALBW_FPV_SCALE=<game units per metre>        default 1.0 (the eye separation too)
//   PWR_ALBW_FPV_SNAP=<degrees>                      unset or 0: the right stick turns smoothly, 90 deg/s; else in steps of that many degrees
// The view falls back to the table by itself while Link's place is not valid or he is painted on a wall. The table's own values (k, tilt, offsets) are
// never written here, so leaving restores it. Game facts: Link [0x70FB60]+0x10: place +0x3D0, heading +0x3E8 (full circle 2^32, 0 = +z, 90 deg = +x),
// painted +0x6BC and its flat models (+0x604 -> +0x28), body +0x600 (root model +0x10: matrix +0x80, listed +0x30), sword and shield holders +0x630 (+4: the model). His update 0x1DC9C8;
// the body's show 0x28C02C; a model's list 0x4CF478 (research\evidence\FPV\README.md; albw-decomp-ai c84a86aa, MIT; the same facts as coop.cpp).
struct {
    int mode = 0;                       // PWR_ALBW_FPV: 0 none, 1 the button, 2 on at the start
    double eye_h = 1.15, k = 1.0, snap = 0.0;
    // game thread
    bool view;                          // this frame is drawn from Link's eyes
    bool latched;                       // the line-up below holds
    double anchor[3], head[3];          // tracking space: where the player's head was (it sits at Link's eyes), and its ground heading then
    double base, turn;                  // the view's heading in the game world at the line-up, and the right stick's turn since (radians, + = left)
    double eye[3], fh[3];               // this frame: the eye and the view's heading in the game world
    bool snap_armed = true;
    unsigned loads;
    // Link's update
    u32 body, hand[2];                  // what we hid
    int body_wants = 1, hand_wants[2] = {1, 1};   // what the game last asked while we held them hidden
    bool ours;                          // our own call is in the show hook
    unsigned reshown;
} g_fp;
std::atomic<bool> g_fpv_on{false};      // switched on (video.c's thread flips it)
std::atomic<bool> g_fpv_susp{false};    // CAMERAS: a title or scene view has the frame: as if off (Link shown, sticks the game's), on again after
std::atomic<bool> g_fpv_live{false};    // the hooks are in: the button, R3 and input.c listen
std::atomic<float> g_fpv_stick{0.f};    // input.c: turn the left stick by this (radians, + = left)
std::atomic<bool> g_fpv_rstick{false};  // input.c: the right stick is not the game's
constexpr GameAddr FpvLinkUpdate{0x001DC9C8u}, FpvBodyShow{0x0028C02Cu}, FpvModelList{0x004CF478u}, FpvPlayerData{0x0070FB60u};
constexpr u32 FpvBodyVt = 0x006DA424u, FpvModelVt = 0x006EBEF0u;

extern "C" int albw_play_sticks(void);   // screen.cpp: in play, no menu, dialog or settings over it
extern "C" unsigned albw_state_loads(void);
extern "C" void input_sticks(int* lx, int* ly, int* rx, int* ry);

u32 FpvLink() {
    const u32 g = static_cast<u32>(FpvPlayerData);
    if (!Mapped(g)) return 0;
    const u32 pd = rd32(g);
    if (!Mapped(pd + 0x14)) return 0;
    const u32 l = rd32(pd + 0x10);
    return l && Mapped(l) && Mapped(l + 0x6C0) ? l : 0;
}
// his painting on a wall: the wall part (+0x604, its +0x28) shows one of its two flat models (as coop.cpp's TakePainting; the byte +0x6BC
// alone was seen at 1 with Link standing in the field, so it is not enough)
bool FpvPainted(u32 l) {
    if (rd8(l + 0x6BC) != 1) return false;
    const u32 mg = rd32(l + 0x604), wall = mg && Mapped(mg + 0x2C) ? rd32(mg + 0x28) : 0;
    if (!wall || !Mapped(wall + 0x80)) return false;
    for (u32 v = 0; v < 2; v++) {
        const u32 m = rd32(wall + 0x28 + v * 0x28);
        if (m && Mapped(m + 0x134) && rd32(m) == FpvModelVt && rd8(m + 0x30) == 1) return true;
    }
    return false;
}
// nullptr: the eyes can be at Link; else why not. p: his feet (his root model's place, jumps and falls in it, else his own)
const char* FpvPlace(double p[3]) {
    const u32 l = FpvLink();
    if (!l) return "no Link";
    float lk[3];
    for (int i = 0; i < 3; i++) { lk[i] = F(rd32(l + 0x3D0 + 4 * i)); if (!std::isfinite(lk[i]) || std::fabs(lk[i]) >= 999.f) return "Link not placed yet"; }
    if (lk[0] == 0.f && lk[1] == 0.f && lk[2] == 0.f) return "Link at 0,0,0";
    if (FpvPainted(l)) return "Link painted on a wall";
    for (int i = 0; i < 3; i++) p[i] = lk[i];
    const u32 body = rd32(l + 0x600), root = body && Mapped(body + 0x14) ? rd32(body + 0x10) : 0;
    if (root && Mapped(root + 0x80 + 48)) {
        double m[3], d = 0.0;
        for (int i = 0; i < 3; i++) { m[i] = F(rd32(root + 0x80 + 16 * i + 12)); d += std::fabs(m[i] - lk[i]); }
        if (std::isfinite(d) && d < 30.0) for (int i = 0; i < 3; i++) p[i] = m[i];
    }
    return nullptr;
}

// once per P1, before the table view is built. reset: R3. head_rot/head_pos: this frame's head
void FpvFrame(const float V[12], const float head_rot[9], const float head_pos[3], bool reset) {
    static std::chrono::steady_clock::time_point last{}, last_log{}; static bool have; static const char* said = "";
    const auto now = std::chrono::steady_clock::now();
    double dt = have ? std::chrono::duration<double>(now - last).count() : 0.0; last = now; have = true;
    if (!(dt >= 0.0)) dt = 0.0; if (dt > 0.1) dt = 0.1;
    const bool on = g_fpv_on.load() && !g_fpv_susp.load();
    const bool play = albw_play_sticks() != 0;
    const unsigned loads = albw_state_loads();
    if (loads != g_fp.loads) { g_fp.loads = loads; g_fp.latched = false; }   // a loaded state: Link is somewhere else
    if (!on || reset) g_fp.latched = false;
    double p[3] = {0, 0, 0};
    const char* why = on ? FpvPlace(p) : g_fpv_on.load() ? "suspended for a scene" : "switched off";
    const bool was = g_fp.view;
    g_fp.view = why == nullptr;
    g_fpv_rstick.store(on && play);
    if (g_fp.view != was || (on && why && std::strcmp(why, said))) {
        if (g_fp.view) std::fprintf(stderr, "vr fpv: view from Link's eyes\n");
        else std::fprintf(stderr, "vr fpv: table view (%s)\n", why);
    }
    said = why ? why : "";
    if (!g_fp.view) { g_fpv_stick.store(0.f); return; }
    // the player's ground heading: up x the head's right axis (stays good when looking far down)
    double hr[3] = {head_rot[0], 0.0, head_rot[6]};
    if (!Norm(hr)) { hr[0] = 1; hr[1] = 0; hr[2] = 0; }
    const double H[3] = {hr[2], 0.0, -hr[0]};
    if (!g_fp.latched) {
        const u32 l = FpvLink();
        const double face = static_cast<double>(rd32(l + 0x3E8)) * (6.283185307179586 / 4294967296.0);
        for (int i = 0; i < 3; i++) { g_fp.anchor[i] = head_pos[i]; g_fp.head[i] = H[i]; }
        g_fp.base = face; g_fp.turn = 0.0; g_fp.latched = true;
        std::fprintf(stderr, "vr fpv: lined up: Link at %.2f %.2f %.2f facing %.1f deg (0 = south, 90 = east), head at %.2f %.2f %.2f\n",
                     p[0], p[1], p[2], face * 57.29577951308232, head_pos[0], head_pos[1], head_pos[2]);
    }
    int lx = 0, ly = 0, rx = 0, ry = 0; input_sticks(&lx, &ly, &rx, &ry);
    const double x = rx / 32768.0, ax = std::fabs(x);
    if (g_fp.snap > 0.0) {
        if (ax < 0.3) g_fp.snap_armed = true;
        else if (ax > 0.6 && g_fp.snap_armed && play) { g_fp.snap_armed = false; g_fp.turn -= (x > 0 ? 1.0 : -1.0) * g_fp.snap * 0.017453292519943295; }
    } else if (play && ax > 0.25) g_fp.turn -= (x > 0 ? 1.0 : -1.0) * std::fmin(1.0, (ax - 0.25) / 0.7) * 90.0 * dt * 0.017453292519943295;
    const double a = g_fp.base + g_fp.turn;
    double U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]};
    Norm(U);
    double fh[3] = {std::sin(a), 0.0, std::cos(a)}, d = Dot(fh, U);
    for (int c = 0; c < 3; c++) fh[c] -= d * U[c];
    if (!Norm(fh)) { fh[0] = 0; fh[1] = 0; fh[2] = 1; }
    for (int c = 0; c < 3; c++) { g_fp.fh[c] = fh[c]; g_fp.eye[c] = p[c] + g_fp.eye_h * U[c]; }
    // the left stick: from the game camera's heading to where the player looks
    double gh[3] = {-V[8], -V[9], -V[10]}; d = Dot(gh, U);
    for (int c = 0; c < 3; c++) gh[c] -= d * U[c];
    if (!Norm(gh)) { for (int c = 0; c < 3; c++) gh[c] = V[4 + c]; d = Dot(gh, U); for (int c = 0; c < 3; c++) gh[c] -= d * U[c]; Norm(gh); }
    double grr[3], vrr[3], look[3];
    Cross(gh, U, grr); Cross(fh, U, vrr);
    const double Up[3] = {0, 1, 0};
    double Rt[3]; Cross(g_fp.head, Up, Rt);
    const double along = Dot(H, g_fp.head), side = Dot(H, Rt);
    for (int c = 0; c < 3; c++) look[c] = along * fh[c] + side * vrr[c];
    const double t = std::atan2(-Dot(look, grr), Dot(look, gh));
    g_fpv_stick.store(static_cast<float>(t));
    if (g_p1trace && std::chrono::duration<double>(now - last_log).count() >= 1.0) {
        last_log = now;
        std::fprintf(stderr, "vr-fpv: eye %.3f %.3f %.3f view heading %.1f deg, stick turned by %.1f deg (game camera heading %.3f %.3f %.3f), play %d\n",
                     g_fp.eye[0], g_fp.eye[1], g_fp.eye[2], a * 57.29577951308232, t * 57.29577951308232, gh[0], gh[1], gh[2], play);
    }
}

// Link's body and what he holds: a call of the game's own routine, on this thread, below its stack
void FpvCall(const CPU* c, u32 pc, u32 a0, u32 a1) {
    CPU k = *c;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = 0; k.r[3] = 0;
    k.r[13] = (c->r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc & ~1u;
    k.thumb = pc & 1;
    g_fp.ours = true;
    rt_run(&k);
    g_fp.ours = false;
}
// (PWR_ALBW_VR_P1_TRACE, a look) what his hands' holders have listed to be drawn
void FpvHandsLook(u32 l) {
    static unsigned n;
    if (!g_p1trace || n++ % 240) return;
    for (int i = 0; i < 25; i++) {
        const u32 holder = rd32(l + 0x630 + 4 * i), m = holder && Mapped(holder + 0x30) ? rd32(holder + 4) : 0;
        if (!m || !Mapped(m + 0x134) || rd8(m + 0x30) != 1) continue;
        const u32 res = rd32(m + 0x50), raw = res && Mapped(res + 8) ? rd32(res + 8) : 0, name = raw && Mapped(raw + 0x84) ? rd32(raw + 0x84) : 0;
        char text[32] = "";
        if (name && Mapped(name) && Mapped(name + 31)) for (int k = 0; k < 31; k++) { const u32 ch = rd8(name + k); text[k] = ch >= 32 && ch < 127 ? static_cast<char>(ch) : 0; text[k + 1] = 0; if (!ch) break; }
        std::fprintf(stderr, "vr-fpv: in his hands: holder %d model %08x vt %08x %s\n", i, m, rd32(m), text);
    }
}
// at Link's update: hide him while the view is at his eyes, give back what we hid as soon as it is not
void FpvLinkHook(CPU* c) {
    static unsigned loads, told;
    const unsigned now_loads = albw_state_loads();
    if (now_loads != loads) { loads = now_loads; g_fp.body = g_fp.hand[0] = g_fp.hand[1] = 0; }
    const u32 l = FpvLink();
    if (!l || c->r[0] != l) return;
    FpvHandsLook(l);
    double p[3];
    const bool want = g_fpv_on.load() && !g_fpv_susp.load() && FpvPlace(p) == nullptr;
    if (!want && !g_fp.body && !g_fp.hand[0] && !g_fp.hand[1]) return;
    const u32 body = rd32(l + 0x600);
    if (!body || !Mapped(body + 0x144) || rd32(body) != FpvBodyVt) return;
    const u32 root = rd32(body + 0x10);
    if (!root || !Mapped(root + 0x134)) return;
    if (g_fp.body && g_fp.body != body) g_fp.body = 0;   // a new Link: nothing of ours on him
    if (want) {
        if (rd8(root + 0x30) == 1) {
            if (!g_fp.body) { g_fp.body_wants = 1; if (told++ < 20) std::fprintf(stderr, "vr fpv: Link hidden\n"); }
            g_fp.body = body;
            FpvCall(c, static_cast<u32>(FpvBodyShow), body, 0);
        }
    } else if (g_fp.body) {
        g_fp.body = 0;
        if (g_fp.body_wants) FpvCall(c, static_cast<u32>(FpvBodyShow), body, 1);
        if (told++ < 20) std::fprintf(stderr, "vr fpv: Link %s (the game had asked to show him %u times meanwhile)\n", g_fp.body_wants ? "shown again" : "left hidden, as the game wants him", g_fp.reshown);
    }
    for (int k = 0; k < 2; k++) {   // the sword and the shield in his hands: models of their own
        const u32 holder = rd32(l + 0x630 + 4 * (k ? 10 : 0)), m = holder && Mapped(holder + 0x30) ? rd32(holder + 4) : 0;
        if (!m || !Mapped(m + 0x134) || rd32(m) != FpvModelVt) continue;
        if (want) {
            if (rd8(m + 0x30) == 1) {
                if (g_fp.hand[k] != m) g_fp.hand_wants[k] = 1;
                g_fp.hand[k] = m;
                FpvCall(c, static_cast<u32>(FpvModelList), m, 0);
            }
        } else {
            if (g_fp.hand[k] == m && g_fp.hand_wants[k] && rd8(m + 0x30) != 1) FpvCall(c, static_cast<u32>(FpvModelList), m, 1);
            g_fp.hand[k] = 0;
        }
    }
}
// the game's own show of the body while we hold it hidden: kept hidden, what it wanted remembered
void FpvShowHook(CPU* c) {
    if (g_fp.ours || !g_fp.body || c->r[0] != g_fp.body || !g_fpv_on.load() || g_fpv_susp.load()) return;
    double p[3];
    if (FpvPlace(p) != nullptr) return;
    g_fp.body_wants = c->r[1] != 0;
    g_fp.reshown++;
    c->r[1] = 0;
}

// the game's own listing of the sword or shield while we hold it off the list (every model's listing comes here: two compares)
void FpvListHook(CPU* c) {
    if (g_fp.ours) return;
    for (int k = 0; k < 2; k++) if (g_fp.hand[k] && c->r[0] == g_fp.hand[k] && g_fpv_on.load() && g_fp.view) {
        g_fp.hand_wants[k] = c->r[1] != 0;
        c->r[1] = 0;
    }
}

// albw_vrcam_frame (stage 2 and up): the settings and the hooks
void FpvInstall() {
    const char* e = std::getenv("PWR_ALBW_FPV");
    g_fp.mode = !e || !*e ? 1 : std::atoi(e);
    if (g_fp.mode != 1 && g_fp.mode != 2) { g_fp.mode = 0; return; }
    if (const char* v = std::getenv("PWR_ALBW_FPV_EYE")) { const double x = std::atof(v); if (x > 0.0 && x < 20.0) g_fp.eye_h = x; }
    if (const char* v = std::getenv("PWR_ALBW_FPV_SCALE")) { const double x = std::atof(v); if (x >= 0.05 && x < 100.0) g_fp.k = x; }
    if (const char* v = std::getenv("PWR_ALBW_FPV_SNAP")) { const double x = std::atof(v); if (x > 0.0 && x <= 180.0) g_fp.snap = x; }
    const u32 update = static_cast<u32>(FpvLinkUpdate), show = static_cast<u32>(FpvBodyShow);
    if (!rt_has_code(update) || !rt_has_code(show) || !rt_has_code(static_cast<u32>(FpvModelList)) || !rt_add_call_hook(update, FpvLinkHook) || !rt_add_call_hook(show, FpvShowHook) || !rt_add_call_hook(static_cast<u32>(FpvModelList), FpvListHook)) {
        std::fprintf(stderr, "vr fpv: NOT installed (the game's code is not where expected, or no hook left)\n"); g_fp.mode = 0; return;
    }
    g_fpv_on.store(g_fp.mode == 2);
    g_fpv_live.store(true);
    char turn[48];
    if (g_fp.snap > 0.0) std::snprintf(turn, sizeof turn, "in steps of %.0f deg", g_fp.snap); else std::snprintf(turn, sizeof turn, "smoothly, 90 deg/s");
    std::fprintf(stderr, "vr fpv: Select + Y switches first person (PWR_ALBW_FPV=0: none of this), %s: eye %.2f over Link's feet (PWR_ALBW_FPV_EYE), %.2f game units per metre (PWR_ALBW_FPV_SCALE), "
                         "the right stick turns %s (PWR_ALBW_FPV_SNAP), R3 lines up again\n", g_fp.mode == 2 ? "on at the start" : "off at the start", g_fp.eye_h, g_fp.k, turn);
}
