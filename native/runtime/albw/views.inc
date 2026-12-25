// CAMERAS: one view selector with one owner per P1, in this order: title (a fixed view), Demo1 / Demo10 (the game's camera), story scene (the game's camera), first person, table.
// Scale, eye separation, sky, the HUD panel's place and the neighbour loading follow the same choice. Included by vr_camera.cpp, inside its namespace, after fpv.inc.
//   PWR_ALBW_VR_TITLE=map|castle|0     default map: the title scene seen from a fixed place high over the whole map (castle: a still front of the castle); 0: as before
//   PWR_ALBW_VR_OPENING=1|0            default 1: the opening's nightmare (Demo1) and paintings (Demo10) from the game's camera, pitch and roll too; text on the HUD panel
//   PWR_ALBW_VR_STORYCAM=1|0           default 1 (kStoryDefault): named story scenes from the game's camera, movements included; R3 = the table view until that scene ends
//   PWR_ALBW_VR_OPENING_SIZE=1..2.5    default 1.4: the paintings this much larger, the head that much nearer to them and the view tipped so they clear their text (1: as before)
//   PWR_ALBW_VR_LOWER=1|0|2            (video.c) the lower screen's panel; it hangs on the title state published here
//   PWR_ALBW_VR_STORY_SCENES=<name>:table|camera|level,...   per scene, by the name in the log: table = leave it; camera = follow it (also where the rule would not); level = follow it with a level horizon
// All three at 0: nothing here is hooked and every view is the one it always was. Game facts (research\evidence\TITLE1, OPENING1, STORYCAM1; USA addresses):
//   title / file select: TaskFileSelect's calc 0x29B698 (name: albw-native bb279d08), runs every frame; task+0xC0 state (0/1 the Triforce intro, 2 the card, 3/4 the file list), *(task+0xEC)+0x194: 1 for one frame at its cut.
//   *0x70B728+0x44 the event running; named script events have vtable 0x6EE3BC and their name at +0x144. *0x708998+0x18 the field camera, +0x1C8 its camera list, +0xE34 the active one
//   (vtable 0x6E3450 play's, 0x6DDE40 an event's). *0x709DF8+0x18 course, +0x1C stage.
constexpr bool kStoryDefault = true;   // H92: on by the owner's request, to be tuned per scene (PWR_ALBW_VR_STORYCAM=0 off)
enum View { ViewNone = -1, ViewTable, ViewTitle, ViewOpening, ViewStory, ViewFirst };
const char* const ViewName[] = {"table", "title", "opening", "story", "first person"};
enum SceneMode { SceneRule, SceneTable, SceneCamera, SceneLevel };
extern "C" unsigned albw_state_loads(void);
extern "C" float pica_fade(void);
extern "C" void pica_vk_vr_hud(float* d, float* w, float* dn);

struct { int title = 1; bool opening = true, story = kStoryDefault; double size = 1.4; } g_vs;   // the switches
bool g_in_want() { const char* e = std::getenv("PWR_ALBW_VR_INTRO"); return !(e && *e == '0'); }   // INTRO1
u32 Rd(u32 a) { return Mapped(a) && Mapped(a + 3) ? rd32(a) : 0; }

// ---- title ----
struct { double g[3], d, h, k; bool on; } g_tv;
struct { unsigned age = 1000; int state = -9; bool latched; const char* why = ""; unsigned calc; u32 obj; } g_tc;
std::atomic<int> g_title_map{0};     // neighbours.cpp: the title scene runs: load the whole map
std::atomic<int> g_title_card{0};    // pica_vk.c: the HUD panel is the title card's
std::atomic<int> g_title_state{-1};  // video.c's lower-screen panel: the title task's state once the fixed view (or the card) is up, -1 otherwise
std::atomic<int> g_title_live{0};    // pica_vk.c: the title task runs (the lower screen's copy is wanted)
void TitleCalcHook(CPU* c) {
    const u32 t = c->r[0];
    if (!Mapped(t) || !Mapped(t + 0x150)) return;
    const int st = static_cast<int8_t>(rd8(t + 0xC0));
    const u32 o = rd32(t + 0xEC);
    const bool cut = Mapped(o + 0x194) && rd8(o + 0x194) == 1;
    if (g_tc.age >= 4 || st == 0) g_tc.latched = false;   // a new title scene: its Triforce intro is left as the game's camera shows it
    g_tc.age = 0; g_tc.calc++; g_tc.obj = o;
    if (st != g_tc.state) std::fprintf(stderr, "vr view: title scene state %d (calc %u, fade %.2f)\n", st, g_tc.calc, pica_fade());
    g_tc.state = st;
    if (!g_tc.latched && (cut || st >= 2)) {   // the intro ends in a cut to the landscape: the fixed view starts there, not in the middle of the pan
        g_tc.latched = true; g_tc.why = cut ? "the title's cut to the landscape" : "the title card";
        std::fprintf(stderr, "vr view: title: %s at calc %u, fade %.2f\n", g_tc.why, g_tc.calc, pica_fade());
    }
}
// once per P1
bool TitleFrame() {
    if (g_tc.age < 1000) g_tc.age++;
    const bool runs = g_tc.age < 4;
    g_title_live.store(runs ? 1 : 0); g_title_state.store(runs && g_tc.latched ? g_tc.state : -1);
    if (!g_vs.title) return false;
    g_tv.on = runs && g_tc.latched;
    g_title_map.store(runs ? 1 : 0); g_title_card.store(g_tv.on ? 1 : 0);
    const bool map = g_vs.title == 1;
    g_tv.g[0] = 0; g_tv.g[1] = map ? 0 : 3; g_tv.g[2] = map ? 0 : -10;   // the look point (game units)
    g_tv.k = map ? 60 : 12; g_tv.h = (map ? 120 : 22) / g_tv.k; g_tv.d = (map ? 195 : 45) / g_tv.k;   // the head: so many units up and south of it
    return g_tv.on;
}

// ---- the game's camera: a shot's place ----
// How far the shot's subject is (the game's convergence depth, set for each shot by its script, else 0.6 of the camera's target) and how much closer the head goes so that the
// game's field fills 45 degrees up and down (STORYCAM1's rule). Snaps at a cut, smooth otherwise.
struct Shot { double e[3], w[3], D = 5, m = 1; int settle; unsigned cuts; };
bool ShotFrame(Shot& s, u32 cam, u32 act, const float V[12], bool entering) {
    double e[3], w[3]; for (int c = 0; c < 3; c++) { e[c] = -(V[c] * V[3] + V[4+c] * V[7] + V[8+c] * V[11]); w[c] = -V[8+c]; }
    double mv = 0, dt = 0; for (int c = 0; c < 3; c++) { mv += (e[c] - s.e[c]) * (e[c] - s.e[c]); dt += w[c] * s.w[c]; }
    const bool cut = entering || std::sqrt(mv) > 1.0 || dt < 0.985;
    for (int c = 0; c < 3; c++) { s.e[c] = e[c]; s.w[c] = w[c]; }
    const double cv = F(Rd(cam + 0x7F8)), tp = F(Rd(cam + SplitParams + 8)), np = F(Rd(cam + SplitParams + 16)), tx = F(Rd(cam + 0x50)) - e[0], ty = F(Rd(cam + 0x54)) - e[1], tz = F(Rd(cam + 0x58)) - e[2];
    const double te = std::sqrt(tx * tx + ty * ty + tz * tz), fd = act ? F(Rd(act + 0x2C)) : 0.0;
    const double ga = fd > 2 && fd < 120 ? std::tan(fd * 0.5 * 0.017453292519943295) : std::fabs(tp) / (np > 0.01 ? np : 0.2);   // the game's half field (tangent)
    double D = std::fmax(std::isfinite(cv) ? cv : 0.0, 0.6 * (std::isfinite(te) ? te : 0.0)); D = std::fmax(0.8, std::fmin(30.0, D));
    const double m = std::fmax(1.0, std::tan(22.5 * 0.017453292519943295) / (ga > 0.02 && ga < 3 ? ga : 0.1763));
    if (cut) s.settle = 3;   // the split's numbers (field) are the last frame's: right only from the frame after a cut
    const bool snap = s.settle > 0; if (s.settle > 0) s.settle--;
    const double a = snap ? 1.0 : 1.0 / 30.0;
    s.D += (D - s.D) * a; s.m += (m - s.m) * a;
    if (snap && !s.settle) s.cuts++;
    return snap;
}
double ShotCloser(const Shot& s) { return s.D * (1.0 - 1.0 / s.m); }   // game units along the look

// The head at the game camera's eye, `closer` game units along its look and `fwd` metres along the reference head's heading, k units a metre; the middle of the game's picture straight
// ahead of the reference head. level: the horizon stays level (the camera's heading only); else the camera's own pitch and roll.
// raise (radians): the scene turned up about the reference head (a pure turn: what lines up from the head stays lined up). The matrix must stay a rotation and a shift: the game
// builds its eyes from its axes, so a scaled or sheared one is made square again and the eye put in the wrong place (H91: the paintings' layers came apart).
bool GameView(const float V[12], float N[12], bool level, double closer, double k, double fwd, const float head_rot[9], const float head_pos[3], double raise = 0.0, bool sky = true) {
    double e[3], w[3], U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]}; Norm(U);
    for (int c = 0; c < 3; c++) { e[c] = -(V[c] * V[3] + V[4+c] * V[7] + V[8+c] * V[11]); w[c] = -V[8+c]; }
    double rr[3], u2[3], f2[3], at[3];
    for (int c = 0; c < 3; c++) { rr[c] = V[c]; u2[c] = V[4+c]; f2[c] = w[c]; }
    if (level) {
        double fh[3]; const double s = Dot(w, U); for (int c = 0; c < 3; c++) fh[c] = w[c] - s * U[c];
        if (!Norm(fh)) { for (int c = 0; c < 3; c++) fh[c] = V[4+c]; const double q = Dot(fh, U); for (int c = 0; c < 3; c++) fh[c] -= q * U[c]; if (!Norm(fh)) return false; }
        Cross(fh, U, rr);
        for (int c = 0; c < 3; c++) { f2[c] = fh[c]; u2[c] = U[c]; }
    }
    for (int c = 0; c < 3; c++) at[c] = e[c] + closer * w[c];
    double Fh[3] = {-static_cast<double>(g_fx.centre_rot[2]), 0.0, -static_cast<double>(g_fx.centre_rot[8])}; if (!Norm(Fh)) { Fh[0] = 0; Fh[1] = 0; Fh[2] = -1; }
    const double Upt[3] = {0, 1, 0}; double Rt[3]; Cross(Fh, Upt, Rt);
    double Q[3][3], m[3]; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) Q[i][j] = Rt[i] * rr[j] + Upt[i] * u2[j] + Fh[i] * f2[j];
    for (int i = 0; i < 3; i++) m[i] = -k * fwd * Fh[i] - (Q[i][0] * at[0] + Q[i][1] * at[1] + Q[i][2] * at[2]);   // the scene seen from the reference head
    if (raise != 0.0) {
        const double co = std::cos(raise), si = std::sin(raise), K[3][3] = {{0, -Rt[2], Rt[1]}, {Rt[2], 0, -Rt[0]}, {-Rt[1], Rt[0], 0}};
        double S[3][3], A[3][3], b[3];
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) S[i][j] = co * (i == j) + si * K[i][j] + (1.0 - co) * Rt[i] * Rt[j];
        for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) A[i][j] = S[i][0] * Q[0][j] + S[i][1] * Q[1][j] + S[i][2] * Q[2][j]; b[i] = S[i][0] * m[0] + S[i][1] * m[1] + S[i][2] * m[2]; }
        std::memcpy(Q, A, sizeof Q); std::memcpy(m, b, sizeof m);
    }
    for (int i = 0; i < 3; i++) m[i] += k * (g_fx.centre_pos[i] - static_cast<double>(head_pos[i]));
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) N[i*4+j] = static_cast<float>(head_rot[i] * Q[0][j] + head_rot[3+i] * Q[1][j] + head_rot[6+i] * Q[2][j]);
        N[i*4+3] = static_cast<float>(head_rot[i] * m[0] + head_rot[3+i] * m[1] + head_rot[6+i] * m[2]);
    }
    if (!sky) return true;   // (INTRO1: a camera that draws no sky)
    std::lock_guard<std::mutex> lk(g_sky_mx);   // the sky's dome as the game draws it
    g_sky_s = 1.f; g_sky_fixed = false; for (int c = 0; c < 3; c++) g_sky_off[c] = 0.f;
    return true;
}

u32 ActiveCamera() {
    const u32 cm = Rd(0x708998), fc = cm ? Rd(cm + 0x18) : 0, list = fc ? Rd(fc + 0x1C8) : 0;
    return list ? Rd(list + 0xE34) : 0;
}
void AreaNow(u32& course, u32& stage) {
    const u32 sm = Rd(0x709DF8);
    course = sm ? Rd(sm + 0x18) & 0xFF : 255; stage = sm ? Rd(sm + 0x1C) & 0xFF : 255;
}

// ---- the opening (Demo1: the nightmare, stage 0; Demo10: the paintings, stage 9) ----
struct { int now = -1; Shot shot; double k, fwd, closer; } g_op;
std::atomic<bool> g_op_text{false};   // screen.cpp, pica.c, pica_vk.c: the paintings' text (the game draws it on the touch screen) on the HUD panel
bool OpeningFrame(u32 cam, const float V[12]) {
    int n = -1;
    if (g_vs.opening) {
        u32 course, stage; AreaNow(course, stage);
        n = course == 8 && stage == 0 ? 0 : course == 8 && stage == 9 ? 1 : -1;
    }
    if (n >= 0) {
        if (ShotFrame(g_op.shot, cam, ActiveCamera(), V, n != g_op.now) && !g_op.shot.settle)
            std::fprintf(stderr, "vr view: opening shot %u (%s), subject %.2f away\n", g_op.shot.cuts, n ? "Demo10" : "Demo1", g_op.shot.D);
        g_op.k = n == 0 ? 2.0 : 0.6; g_op.fwd = n == 0 ? 0.0 : (2.85 - 1.34 / g_vs.size) / 0.6;   // (the paintings stand about 2.85 units from the game camera, measured; size 1: 2.2 m, as before)
        g_op.closer = n == 0 ? ShotCloser(g_op.shot) : 0.0;   // the nightmare's figures a little closer to their 3DS size
    }
    g_op.now = n;
    g_op_text.store(n == 1, std::memory_order_relaxed);
    return n >= 0;
}

// ---- story scenes ----
// The view follows the game's camera while a scene has taken it: the active camera is the event kind and a named script event runs (or the course is Demo). A scene takes the view when
// one of its shots stands more than 6 units or 10 degrees from where play's camera last was, or pulls in: a sign or a villager's talk only zooms (3 units, 7 degrees).
struct {
    bool latch, on, dismissed, have;
    u32 area = 0xFFFFFFFFu; unsigned loads;
    double pe[3], pw[3], pd = 25;    // play's own camera, last seen
    double k = 12; int mode = SceneRule; Shot shot;
    char name[64] = "", running[64] = ""; const char* why = "";
} g_st;
std::atomic<bool> g_story_on{false};   // R3 (video.c) asks

// ---- STORYTILT: a story shot steeper than a limit is shown at the limit ----
//   PWR_ALBW_VR_STORY_STEEP=<degrees down, 30..90>   default 30; 90 = as the game has it; off (or 0) = none of this, and the D-pad stays the game's
// In a story scene D-pad up / down changes the limit 5 degrees at a time (30..90), kept for the rest of the session. The eye moves on the arc about the shot's subject
// (the shot's convergence depth): same distance, same side, so the subject stays in the middle and the same size. No roll is added. Level-listed scenes are left alone.
struct {
    bool enabled = true; std::atomic<int> want{30}; std::atomic<bool> live{false};   // live: a story view has the frame (the D-pad is ours)
    double now = 30.0;   // the limit in use: eased towards `want`
} g_ss;
// how steeply a shot of steepness s is shown under limit L: s up to L - 5, L from L + 5, a smooth bend between (no kink when a camera move passes it)
double SteepShown(double s, double L) {
    if (L >= 90.0 || s <= L - 5.0) return s;
    return s >= L + 5.0 ? L : s - (s - L + 5.0) * (s - L + 5.0) / 20.0;
}
double SteepOf(const float V[12]) {   // degrees the camera looks down
    double U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]}; if (!Norm(U)) return 0.0;
    const double s = V[8] * U[0] + V[9] * U[1] + V[10] * U[2];   // (row 2 is the camera's back: its rise is the look's fall)
    return std::asin(std::fmax(-1.0, std::fmin(1.0, s))) * 57.29577951308232;
}
// V -> T: the camera swung about the point D game units along its look, until it looks down no more steeply than the limit allows. Returns the degrees swung (0: T = V)
double StorySteep(const float V[12], float T[12], double D) {
    std::memcpy(T, V, 12 * sizeof(float));
    if (!g_ss.enabled) return 0.0;
    const double s = SteepOf(V), turn = s - SteepShown(s, g_ss.now);
    if (turn < 0.01) return 0.0;
    double U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]}; Norm(U);
    double w[3] = {-V[8], -V[9], -V[10]}, a[3];
    Cross(w, U, a);   // the camera's level right-hand axis
    if (std::sqrt(Dot(a, a)) < 0.02) { const double q = V[0] * U[0] + V[1] * U[1] + V[2] * U[2]; for (int c = 0; c < 3; c++) a[c] = V[c] - q * U[c]; }   // straight down: the camera's own right
    if (!Norm(a)) return 0.0;
    const double r = turn * 0.017453292519943295, co = std::cos(r), si = std::sin(r);
    double row[3][3], eye[3], P[3];
    for (int i = 0; i < 3; i++) {
        double v[3] = {V[i*4], V[i*4+1], V[i*4+2]}, x[3]; Cross(a, v, x); const double av = Dot(a, v);
        for (int c = 0; c < 3; c++) row[i][c] = v[c] * co + x[c] * si + a[c] * av * (1.0 - co);
    }
    for (int c = 0; c < 3; c++) { eye[c] = -(V[c] * V[3] + V[4+c] * V[7] + V[8+c] * V[11]); P[c] = eye[c] + D * w[c]; }
    for (int c = 0; c < 3; c++) eye[c] = P[c] + D * row[2][c];   // back from the subject along the new back axis
    for (int i = 0; i < 3; i++) {
        for (int c = 0; c < 3; c++) T[i*4+c] = static_cast<float>(row[i][c]);
        T[i*4+3] = static_cast<float>(-Dot(row[i], eye));
    }
    return turn;
}
struct SceneRuleEntry { char name[64]; int mode; };
SceneRuleEntry g_scene_list[64]; int g_scene_n;
void StoryList(const char* e) {
    while (e && *e && g_scene_n < 64) {
        const char* end = std::strchr(e, ','); const size_t len = end ? static_cast<size_t>(end - e) : std::strlen(e);
        char item[96] = ""; if (len < sizeof item) std::memcpy(item, e, len);
        char* colon = std::strrchr(item, ':'); int mode = -1;
        if (colon) { *colon = 0; const char* v = colon + 1; mode = !std::strcmp(v, "table") ? SceneTable : !std::strcmp(v, "camera") ? SceneCamera : !std::strcmp(v, "level") ? SceneLevel : -1; }
        if (mode >= 0 && item[0] && std::strlen(item) < 64) { std::memcpy(g_scene_list[g_scene_n].name, item, std::strlen(item) + 1); g_scene_list[g_scene_n++].mode = mode; }
        else std::fprintf(stderr, "vr view: PWR_ALBW_VR_STORY_SCENES: '%.*s' not understood (<name>:table|camera|level)\n", static_cast<int>(len), e);
        e = end ? end + 1 : nullptr;
    }
}
bool ScText(u32 a, char* out, int n) {
    int i = 0; if (a < 0x00100000 || !Mapped(a) || !Mapped(a + n)) return false;
    for (; i < n - 1; i++) { const u8 c = rd8(a + i); if (!c) break; if (c < 32 || c > 126) return false; out[i] = static_cast<char>(c); }
    out[i] = 0; return i >= 4;
}
bool StoryFrame(u32 cam, const float V[12]) {
    if (!g_vs.story) return false;
    u32 course, stage; AreaNow(course, stage);
    const u32 area = course << 8 | stage, mgr = Rd(0x70B728), ev = mgr ? Rd(mgr + 0x44) : 0, act = ActiveCamera();
    const unsigned loads = albw_state_loads();
    const char* why = "";
    if (area != g_st.area) { g_st.area = area; g_st.have = g_st.latch = g_st.dismissed = false; why = "area change"; }
    if (loads != g_st.loads) { g_st.loads = loads; g_st.have = g_st.latch = g_st.dismissed = false; why = "state loaded"; }
    char nm[64];
    bool named = ev && Rd(ev) == 0x6EE3BC && ScText(ev + 0x144, nm, 64);
    if (course == 8) std::snprintf(nm, sizeof nm, "Demo%u", stage + 1);
    else if (!named) std::snprintf(nm, sizeof nm, ev ? "event %06x" : "none", ev ? Rd(ev) : 0);
    int mode = SceneRule;
    for (int i = 0; i < g_scene_n; i++) if (!std::strcmp(g_scene_list[i].name, nm)) mode = g_scene_list[i].mode;
    // R3 holds until the scene ends: a Demo scene (course 8, many events in a row) ends with its area; a field's scene when no event runs or another named one does
    if (course != 8 && g_st.dismissed && (!ev || (named && std::strcmp(nm, g_st.name)))) { g_st.dismissed = false; std::fprintf(stderr, "vr view: the scene \"%s\" that R3 left has ended\n", g_st.name); }
    const bool opening = course == 8 && (stage == 0 || stage == 9);   // the opening's own two
    double e[3], w[3]; for (int c = 0; c < 3; c++) { e[c] = -(V[c] * V[3] + V[4+c] * V[7] + V[8+c] * V[11]); w[c] = -V[8+c]; }
    const u32 kind = act ? Rd(act) : 0;
    if (kind == 0x6E3450 && !g_st.latch) {
        for (int c = 0; c < 3; c++) { g_st.pe[c] = e[c]; g_st.pw[c] = w[c]; }
        g_st.have = true;
        double q = 0; for (int c = 0; c < 3; c++) { const double z = F(Rd(cam + 0x50 + 4 * c)) - e[c]; q += z * z; } if (q > 1) g_st.pd = std::sqrt(q);
    }
    const bool evcam = !opening && kind == 0x6DDE40 && (course == 8 || named || mode >= SceneCamera);
    if (!evcam) {
        if (g_st.latch) why = !act ? "the camera is gone" : !ev && course != 8 ? "the scene ended" : "the game's camera went back";
        g_st.latch = false;
    } else if (!g_st.latch) {
        double q = 0, z = 0; for (int c = 0; c < 3; c++) { q += (e[c] - g_st.pe[c]) * (e[c] - g_st.pe[c]); z += w[c] * g_st.pw[c]; }
        const double de = F(Rd(act + 0x38));
        g_st.latch = mode >= SceneCamera || course == 8 || !g_st.have || (de > 0.5 && de < 0.85 * g_st.pd) || std::sqrt(q) > 6.0 || z < 0.985;
    }
    if (ev && std::strcmp(nm, g_st.running)) std::fprintf(stderr, "vr view: scene \"%s\" runs in area %u/%u%s\n", nm, course, stage,
                                                          mode == SceneTable ? " (listed: table)" : mode == SceneCamera ? " (listed: camera)" : mode == SceneLevel ? " (listed: level)" : "");
    std::snprintf(g_st.running, sizeof g_st.running, "%s", ev ? nm : "");
    const bool on = evcam && g_st.latch && !g_st.dismissed && mode != SceneTable;
    if (on) {
        const bool entering = !g_st.on;
        const bool snap = ShotFrame(g_st.shot, cam, act, V, entering);
        const double k = std::fmax(1.5, std::fmin(12.0, g_st.shot.D / g_st.shot.m / 1.0));   // the subject a metre away
        const double a = snap || entering ? 1.0 : 1.0 / 30.0;
        g_st.k = std::exp(std::log(g_st.k) * (1 - a) + std::log(k) * a);
        g_st.mode = mode;
        std::snprintf(g_st.name, sizeof g_st.name, "%s", nm);
        if (snap && !g_st.shot.settle) std::fprintf(stderr, "vr view: story shot %u of \"%s\": eye %.2f %.2f %.2f pitch %.1f, subject %.2f away, closer %.2f units, %.2f units a metre\n", g_st.shot.cuts, nm, e[0], e[1], e[2],
                                                    std::asin(std::fmax(-1.0, std::fmin(1.0, w[1]))) * 57.2958, g_st.shot.D, ShotCloser(g_st.shot), g_st.k);
        if (snap && !g_st.shot.settle && g_ss.enabled && mode != SceneLevel)
            std::fprintf(stderr, "vr story steep: shot %u looks down %.1f deg, shown at %.1f (limit %d)\n", g_st.shot.cuts, SteepOf(V), SteepShown(SteepOf(V), g_ss.now), g_ss.want.load());
    }
    {   // STORYTILT: the limit in use follows the asked one, smoothly in a scene, at once outside
        const double want = g_ss.want.load();
        g_ss.now = on && std::fabs(want - g_ss.now) > 0.05 ? g_ss.now + (want - g_ss.now) * 0.12 : want;
    }
    g_st.why = why;
    g_st.on = on;
    g_story_on.store(on);
    return on;
}

// ---- SLIDE: from a story scene's last view to the table's, instead of a cut ----
//   PWR_ALBW_VR_SLIDE=<seconds>   default 1.2 (long ways up to 5/3 of it); 0: a cut, as before. Needs the story camera. Entering a scene stays the game's cut.
//   PWR_ALBW_VR_SLIDE_TRACE=1     (tests) a line a frame in a scene, in a slide and just after one
// Only the base view moves: each frame the slide is made again from the live table view and applied under this frame's head pose, which is neither lagged nor smoothed.
// A view is a map of the game world into the tracking space, T(x) = Q x / k + t metres. In between: the subject (Link) goes from where the scene showed him to where the table
// shows him (about the reference head: direction turned, distance and k in the logarithm), and the world is turned about him as yaw, pitch and roll apart, so a level horizon stays level.
struct Pose { double Q[3][3], k, t[3]; };
struct {
    double sec = 1.2; bool trace;
    bool on, have, link; Pose from; char name[64]; u32 area; unsigned loads; float ref[12];   // have: `from` is the last frame's story view
    double u, dur, dyaw, droll, P[3]; int after;
} g_sl;
Pose PoseOf(const float N[12], double k, const float Rh[9], const float ph[3]) {
    Pose p; p.k = k;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) p.Q[i][j] = Rh[i*3] * static_cast<double>(N[j]) + Rh[i*3+1] * static_cast<double>(N[4+j]) + Rh[i*3+2] * static_cast<double>(N[8+j]);
        p.t[i] = ph[i] + (Rh[i*3] * static_cast<double>(N[3]) + Rh[i*3+1] * static_cast<double>(N[7]) + Rh[i*3+2] * static_cast<double>(N[11])) / k;
    }
    return p;
}
// B: the room's right, up, forward (about the reference head's heading); E: the same three in the game world. Both left-handed, so W = B Q E^T is a turn.
struct Frames { double B[3][3], E[3][3], c[3]; };
Frames SlideFrames() {
    Frames f{};
    double Fh[3] = {-static_cast<double>(g_fx.centre_rot[2]), 0.0, -static_cast<double>(g_fx.centre_rot[8])}; if (!Norm(Fh)) { Fh[0] = 0; Fh[1] = 0; Fh[2] = -1; }
    const double Up[3] = {0, 1, 0};
    Cross(Fh, Up, f.B[0]); for (int i = 0; i < 3; i++) { f.B[1][i] = Up[i]; f.B[2][i] = Fh[i]; f.E[1][i] = g_t.up[i]; f.c[i] = g_fx.centre_pos[i]; }
    Norm(f.E[1]);
    double a[3] = {1, 0, 0}; if (std::fabs(f.E[1][0]) > 0.9) { a[0] = 0; a[2] = 1; }
    const double d = Dot(a, f.E[1]); for (int i = 0; i < 3; i++) f.E[0][i] = a[i] - d * f.E[1][i];
    Norm(f.E[0]); Cross(f.E[1], f.E[0], f.E[2]);
    return f;
}
void Mul(const double a[3][3], const double b[3][3], double o[3][3]) { for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j]; }
// Q = roll (about the room's forward) x pitch (about its right) x yaw (about the up axis)
void Angles(const Frames& f, const double Q[3][3], double& yaw, double& pitch, double& roll) {
    double W[3][3];
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) { W[a][b] = 0; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) W[a][b] += f.B[a][i] * Q[i][j] * f.E[b][j]; }
    pitch = std::asin(std::fmax(-1.0, std::fmin(1.0, W[2][1])));
    roll = W[0][1] * W[0][1] + W[1][1] * W[1][1] > 1e-8 ? std::atan2(W[0][1], W[1][1]) : 0.0;
    const double cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll), sr = std::sin(roll);
    const double PtRt[3][3] = {{cr, -sr, 0}, {cp * sr, cp * cr, sp}, {-sp * sr, -sp * cr, cp}};   // (roll x pitch), transposed
    double Y[3][3]; Mul(PtRt, W, Y);
    yaw = std::atan2(Y[0][0], Y[2][0]);
}
void Compose(const Frames& f, double yaw, double pitch, double roll, double Q[3][3]) {
    const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll), sr = std::sin(roll);
    const double R[3][3] = {{cr, sr, 0}, {-sr, cr, 0}, {0, 0, 1}}, P[3][3] = {{1, 0, 0}, {0, cp, -sp}, {0, sp, cp}}, Y[3][3] = {{sy, 0, -cy}, {0, 1, 0}, {cy, 0, sy}};
    double A[3][3], W[3][3]; Mul(R, P, A); Mul(A, Y, W);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { Q[i][j] = 0; for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) Q[i][j] += f.B[a][i] * W[a][b] * f.E[b][j]; }
}
// where the subject stands about the reference head: d (metres), its length, and how steeply the head looks down on it (radians, against the world's ground)
double Seen(const Frames& f, const Pose& p, const double P[3], double d[3], double& r) {
    for (int i = 0; i < 3; i++) d[i] = (p.Q[i][0] * P[0] + p.Q[i][1] * P[1] + p.Q[i][2] * P[2]) / p.k + p.t[i] - f.c[i];
    r = std::sqrt(Dot(d, d));
    double up = 0; for (int i = 0; i < 3; i++) up += d[i] * (p.Q[i][0] * f.E[1][0] + p.Q[i][1] * f.E[1][1] + p.Q[i][2] * f.E[1][2]);
    return r > 1e-9 ? std::asin(std::fmax(-1.0, std::fmin(1.0, -up / r))) : 0.0;
}
void SlideTrace(const char* what, const Pose& p, double u) {
    const Frames f = SlideFrames();
    double y, pt, rl, d[3], r; Angles(f, p.Q, y, pt, rl);
    const double el = Seen(f, p, g_sl.P, d, r);
    double h[3]; for (int j = 0; j < 3; j++) h[j] = -(p.Q[0][j] * d[0] + p.Q[1][j] * d[1] + p.Q[2][j] * d[2]) * p.k;   // the reference head from the subject, game units
    std::fprintf(stderr, "vr-slide: %s u %.4f yaw %.2f pitch %.2f roll %.2f k %.4f subject %.4f %.4f %.4f head %.3f %.3f %.3f elevation %.2f\n", what, u, y * 57.29578, pt * 57.29578, rl * 57.29578, p.k,
                 Dot(f.B[0], d), Dot(f.B[1], d), Dot(f.B[2], d), h[0], h[1], h[2], el * 57.29578);
}
void SlideEnd(const char* why) {
    std::fprintf(stderr, "vr slide: ended: %s (%.0f%% of %.2f s)\n", why, 100.0 * g_sl.u, g_sl.dur);
    g_sl.on = false; g_sl.after = 30;
}
// once per P1, after the view is made: N and k are this frame's; a slide replaces them. g0: the table's look point
void SlideFrame(int v, float N[12], float& view_k, const float Rh[9], const float ph[3], const double g0[3], const char* scene) {
    if (!(g_sl.sec > 0.0)) return;
    u32 course, stage; AreaNow(course, stage);
    const u32 area = course << 8 | stage;
    const unsigned loads = albw_state_loads();
    const float fade = pica_fade();
    float ref[12]; std::memcpy(ref, g_fx.centre_rot, sizeof g_fx.centre_rot); std::memcpy(ref + 9, g_fx.centre_pos, sizeof g_fx.centre_pos);
    double feet[3]; const bool have_link = FpvPlace(feet) == nullptr;
    if (v == ViewStory) {
        if (g_sl.on) SlideEnd("a new scene");
        g_sl.from = PoseOf(N, view_k, Rh, ph); g_sl.have = true; g_sl.area = area; g_sl.loads = loads; std::memcpy(g_sl.ref, ref, sizeof ref);
        std::snprintf(g_sl.name, sizeof g_sl.name, "%s", scene);
        if (g_sl.trace) { if (have_link) for (int i = 0; i < 3; i++) g_sl.P[i] = feet[i] + (i == 1); SlideTrace("story", g_sl.from, 0.0); }
        return;
    }
    const bool moved = std::memcmp(g_sl.ref, ref, sizeof ref) != 0;
    bool first = false;
    if (g_sl.have) {
        g_sl.have = false;
        const char* no = v == ViewFirst ? "first person" : v != ViewTable ? "another view takes over" : area != g_sl.area ? "area changed" : loads != g_sl.loads ? "state loaded"
                       : moved ? "re-centred" : fade >= 0.5f ? "the screen is black" : !ActiveCamera() ? "no game camera" : nullptr;
        if (no) std::fprintf(stderr, "vr slide: none after \"%s\": %s (a cut)\n", g_sl.name, no);
        else first = g_sl.on = true;
    }
    if (g_sl.on && !first) {
        const char* why = v == ViewFirst ? "first person" : v == ViewTitle ? "the title" : v != ViewTable ? "another view takes over" : area != g_sl.area ? "area changed (a cut)"
                        : loads != g_sl.loads ? "state loaded (a cut)" : moved ? "re-centred (a cut)" : fade >= 0.95f ? "the screen went black (a cut)" : nullptr;
        if (why) SlideEnd(why);
    }
    if (!g_sl.on) {
        if (g_sl.trace && g_sl.after > 0 && v == ViewTable) { g_sl.after--; SlideTrace("table", PoseOf(N, view_k, Rh, ph), 1.0); }
        return;
    }
    const Pose to = PoseOf(N, view_k, Rh, ph);
    const Pose& s = g_sl.from;
    const Frames f = SlideFrames();
    // the subject: Link, about his middle, while he is near the table's look point; else the look point. A jump of his place is not followed
    if (first) {
        double q = 0; if (have_link) for (int i = 0; i < 3; i++) q += (feet[i] - g0[i]) * (feet[i] - g0[i]);
        g_sl.link = have_link && q < 40.0 * 40.0;
        for (int i = 0; i < 3; i++) g_sl.P[i] = g_sl.link ? feet[i] + (i == 1) : g0[i];
    } else if (!g_sl.link) for (int i = 0; i < 3; i++) g_sl.P[i] = g0[i];
    else if (have_link) {
        double q = 0; for (int i = 0; i < 3; i++) { const double z = feet[i] + (i == 1) - g_sl.P[i]; q += z * z; }
        if (q < 5.0 * 5.0) for (int i = 0; i < 3; i++) g_sl.P[i] = feet[i] + (i == 1);
    }
    double y0, p0, r0, y1, p1, r1; Angles(f, s.Q, y0, p0, r0); Angles(f, to.Q, y1, p1, r1);
    double dy = std::remainder(y1 - y0, 6.283185307179586), dr = std::remainder(r1 - r0, 6.283185307179586);
    if (!first) { dy += 6.283185307179586 * std::round((g_sl.dyaw - dy) / 6.283185307179586); dr += 6.283185307179586 * std::round((g_sl.droll - dr) / 6.283185307179586); }   // the same way round all the way
    g_sl.dyaw = dy; g_sl.droll = dr;
    double ds[3], dt[3], rs, rt; const double els = Seen(f, s, g_sl.P, ds, rs), elt = Seen(f, to, g_sl.P, dt, rt);
    if (first) {
        double tr = 0; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) tr += to.Q[i][j] * s.Q[i][j];
        const double turn = std::acos(std::fmax(-1.0, std::fmin(1.0, 0.5 * (tr - 1.0)))) * 57.29577951308232;
        const double way = turn / 90.0 + std::fabs(std::log(to.k / s.k)) / std::log(8.0);
        g_sl.dur = g_sl.sec * std::fmax(1.0, std::fmin(5.0 / 3.0, way));
        g_sl.u = 0.0;
        std::fprintf(stderr, "vr slide: from story \"%s\" (k %.2f, pitch %.1f, %s %.2f m away) to the table (k %.2f, pitch %.1f, %.2f m), turning %.1f deg, %.2f s (PWR_ALBW_VR_SLIDE=0: a cut)\n", g_sl.name, s.k, p0 * 57.29578,
                     g_sl.link ? "Link" : "the look point", rs, to.k, p1 * 57.29578, rt, turn, g_sl.dur);
    } else g_sl.u = std::fmin(1.0, g_sl.u + 1.0 / (60.0 * g_sl.dur));   // a step a game frame (60 a second): a stalled frame does not jump the view
    const double u = g_sl.u, e = u * u * (3.0 - 2.0 * u);
    const double ea = elt > els + 0.05 ? e * (2.0 - e) : e;   // a climb (the scene looks flatter than the table) is led, to get over walls
    Pose m;
    m.k = std::exp(std::log(s.k) * (1.0 - e) + std::log(to.k) * e);
    Compose(f, y0 + dy * e, p0 + (p1 - p0) * ea, r0 + dr * e, m.Q);
    const double r = rs > 0.05 && rt > 0.05 ? std::exp(std::log(rs) * (1.0 - e) + std::log(rt) * e) : rs + (rt - rs) * e;
    double a[3], b[3], d[3];
    for (int i = 0; i < 3; i++) { a[i] = rs > 1e-9 ? ds[i] / rs : f.B[2][i]; b[i] = rt > 1e-9 ? dt[i] / rt : f.B[2][i]; }
    const double co = std::fmax(-1.0, std::fmin(1.0, Dot(a, b))), th = std::acos(co);
    double side[3]; for (int i = 0; i < 3; i++) side[i] = b[i] - co * a[i];
    if (!Norm(side)) { Cross(a, f.B[1], side); if (!Norm(side)) for (int i = 0; i < 3; i++) side[i] = f.B[0][i]; }
    for (int i = 0; i < 3; i++) d[i] = r * (std::cos(th * ea) * a[i] + std::sin(th * ea) * side[i]);
    for (int i = 0; i < 3; i++) m.t[i] = f.c[i] + d[i] - (m.Q[i][0] * g_sl.P[0] + m.Q[i][1] * g_sl.P[1] + m.Q[i][2] * g_sl.P[2]) / m.k;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) N[i*4+j] = static_cast<float>(Rh[i] * m.Q[0][j] + Rh[3+i] * m.Q[1][j] + Rh[6+i] * m.Q[2][j]);
        N[i*4+3] = static_cast<float>(m.k * (Rh[i] * (m.t[0] - ph[0]) + Rh[3+i] * (m.t[1] - ph[1]) + Rh[6+i] * (m.t[2] - ph[2])));
    }
    view_k = static_cast<float>(m.k);
    {   // the sky's dome: from as the game draws it (the scene) to the table's map of it
        std::lock_guard<std::mutex> lk(g_sky_mx);
        g_sky_s = static_cast<float>(1.0 + (g_sky_s - 1.0) * e); for (int c = 0; c < 3; c++) g_sky_off[c] = static_cast<float>(g_sky_off[c] * e);
    }
    if (g_sl.trace) SlideTrace("slide", m, u);
    if (u >= 1.0) SlideEnd("arrived");
}

// ---- CASES1: a story scene's text box clear of Link ----
//   PWR_ALBW_VR_STORY_TEXT=1|0   default 1: where the game's text box, on the HUD panel, would lie over Link in a story scene (in bed at the start), the panel hangs just high enough to clear him, till the scene and its event are over
// Measured flat on the panel of 1.2 m at 1.5 m: the box with its name tag lies 5 to 10 degrees below the panel's middle, about 13 degrees to each side.
std::atomic<float> g_text_down{1000.f};   // pica_vk.c: the panel's angle below eye level at the most (1000: as it is)
void StoryTextFrame(bool story, bool title, const float N[12], double k, const float Rh[9], const float ph[3]) {
    static const bool want = [] { const char* e = std::getenv("PWR_ALBW_VR_STORY_TEXT"); return !(e && *e == '0'); }();
    float dist, width, down; pica_vk_vr_hud(&dist, &width, &down);
    if (!want) return;
    // the game's camera can go back before the text box does: the panel stays up while the same event runs (not after R3, an area change, a quick load or at the title)
    static u32 ev_was = 0, area_was = 0; static unsigned loads_was = 0; static bool kept = false;
    const u32 mgr = Rd(0x70B728), ev = mgr ? Rd(mgr + 0x44) : 0; u32 course, stage; AreaNow(course, stage);
    const u32 area = course << 8 | stage; const unsigned loads = albw_state_loads();
    if (!story) {
        if (g_text_down.load() > 999.f) return;
        if (ev && ev == ev_was && area == area_was && loads == loads_was && !g_st.dismissed && !title) {
            if (!kept) std::fprintf(stderr, "vr story text: the scene's view has ended, its event goes on: the panel stays\n");
            kept = true; return;
        }
        g_text_down.store(1000.f); kept = false; std::fprintf(stderr, "vr story text: the panel is back in its place\n"); return;
    }
    ev_was = ev; area_was = area; loads_was = loads; kept = false;
    double feet[3]; if (FpvPlace(feet) != nullptr) return;
    feet[1] += 0.8;
    const Frames f = SlideFrames(); double d[3], r; Seen(f, PoseOf(N, k, Rh, ph), feet, d, r);
    const double ahead = Dot(f.B[2], d); if (ahead < 0.1) return;
    const double deg = 57.29577951308232, half = std::atan2(1.1 / k, r) * deg;   // Link, lying or standing: 1.1 units about his middle
    const double below = -std::atan2(Dot(f.B[1], d), ahead) * deg, side = std::fabs(std::atan2(Dot(f.B[0], d), ahead)) * deg;
    const double now = std::fmin(down, g_text_down.load());
    if (side > 13.0 + half || now + 5.0 > below + half || now + 11.5 < below - half) return;   // clear of him
    if (below - half - 12.0 < down - 16.0) return;   // (he is too high up for that: left as it is)
    const double to = std::fmax(std::floor(below - half - 19.0), down - 16.0);   // 7 degrees to spare: one move a scene, not a creep as he or the camera moves
    g_text_down.store(static_cast<float>(to));
    std::fprintf(stderr, "vr story text: Link %.1f to %.1f deg below eye level: the panel's middle goes from %.1f to %.1f (PWR_ALBW_VR_STORY_TEXT=0: stays)\n", below - half, below + half, now, to);
}

// ---- the selector's log ----
void ViewLog(View now, const char* scene) {
    static View last = ViewNone; static char last_scene[64] = "";
    if (now == last && !std::strcmp(scene, last_scene)) return;
    const bool held = now == ViewTitle || now == ViewOpening || now == ViewStory;
    if (last != ViewNone) {
        const char* why = last == now ? "the next area or scene" : last == ViewTitle ? "the title scene ended" : last == ViewOpening ? "left the opening's area"
                        : last == ViewStory ? (g_st.why[0] && now != ViewStory ? g_st.why : "another view took over")
                        : last == ViewFirst ? (!g_fpv_on.load() ? "Select + Y" : held ? "suspended for this view" : "Link's place not valid") : held ? "this view takes over" : "Select + Y";
        std::fprintf(stderr, "vr view: exit %s \"%s\" (%s)\n", ViewName[last], last_scene, why);
    }
    const char* why = now == ViewTitle ? g_tc.why : now == ViewOpening ? "the opening's area" : now == ViewStory ? "a scene has the game's camera" : now == ViewFirst ? "Select + Y" : "no scene, not in first person";
    std::fprintf(stderr, "vr view: enter %s \"%s\" (%s)\n", ViewName[now], scene, why);
    last = now; std::snprintf(last_scene, sizeof last_scene, "%s", scene);
}

// albw_vrcam_frame (stage 2 and up): the settings and the title's hook
void ViewsInstall() {
    if (const char* e = std::getenv("PWR_ALBW_VR_TITLE")) if (*e) {
        if (!std::strcmp(e, "castle")) g_vs.title = 2; else if (!std::strcmp(e, "0")) g_vs.title = 0; else if (!std::strcmp(e, "map")) g_vs.title = 1;
        else std::fprintf(stderr, "vr view: PWR_ALBW_VR_TITLE=%s not understood (map, castle or 0); map\n", e);
    }
    if (const char* e = std::getenv("PWR_ALBW_VR_OPENING")) if (*e) g_vs.opening = *e != '0';
    if (const char* e = std::getenv("PWR_ALBW_VR_STORYCAM")) if (*e) g_vs.story = *e != '0';
    if (const char* e = std::getenv("PWR_ALBW_VR_OPENING_SIZE")) if (*e) { const double v = std::atof(e); if (v >= 1.0 && v <= 2.5) g_vs.size = v; }
    StoryList(std::getenv("PWR_ALBW_VR_STORY_SCENES"));
    if (const char* e = std::getenv("PWR_ALBW_VR_STORY_STEEP")) if (*e) {
        char* p; const double v = std::strtod(e, &p);
        if (!std::strcmp(e, "off") || (p != e && v == 0.0)) g_ss.enabled = false;
        else if (p != e && v >= 30.0 && v <= 90.0) { g_ss.want.store(static_cast<int>(std::lround(v))); g_ss.now = g_ss.want.load(); }
        else std::fprintf(stderr, "vr story steep: PWR_ALBW_VR_STORY_STEEP=%s not understood (30 to 90 degrees, or off); %d\n", e, g_ss.want.load());
    }
    if (!g_vs.story) g_ss.enabled = false;
    if (g_ss.enabled) std::fprintf(stderr, "vr story steep: story shots look down %d deg at the most (PWR_ALBW_VR_STORY_STEEP=<30..90>, 90 = as the game, off); in a scene D-pad up / down changes it 5 deg\n", g_ss.want.load());
    else std::fprintf(stderr, "vr story steep: off\n");
    if (const char* e = std::getenv("PWR_ALBW_VR_SLIDE")) if (*e) { char* p; const double v = std::strtod(e, &p); if (p != e && v >= 0.0 && v <= 10.0) g_sl.sec = v; else std::fprintf(stderr, "vr slide: PWR_ALBW_VR_SLIDE=%s not understood (seconds, 0 to 10); %.1f\n", e, g_sl.sec); }
    if (const char* e = std::getenv("PWR_ALBW_VR_SLIDE_TRACE")) g_sl.trace = *e && *e != '0';
    if (!g_vs.story) g_sl.sec = 0.0;
    if (g_sl.sec > 0.0) std::fprintf(stderr, "vr slide: on, %.2f s from a story scene's view back to the table (PWR_ALBW_VR_SLIDE=<seconds>, 0 = a cut)\n", g_sl.sec);
    else std::fprintf(stderr, "vr slide: off\n");
    if (g_vs.title || video_vr_lower() || g_in_want()) {   // the calc: push {r4-r7, lr}
        if (rd32(0x29B698u) != 0xE92D40F0u || !rt_add_call_hook(0x29B698u, TitleCalcHook)) { std::fprintf(stderr, "vr view: title: NOT installed (the game's code is not where expected, or no hook left)\n"); g_vs.title = 0; }
    }
    std::fprintf(stderr, "vr view: paintings %.2f times the size (PWR_ALBW_VR_OPENING_SIZE=1..2.5)\n", g_vs.size);
    std::fprintf(stderr, "vr view: title %s (PWR_ALBW_VR_TITLE=map|castle|0), opening %s (PWR_ALBW_VR_OPENING=1|0), story scenes %s (PWR_ALBW_VR_STORYCAM=1|0; %d scenes listed in PWR_ALBW_VR_STORY_SCENES)\n",
                 g_vs.title == 1 ? "map" : g_vs.title == 2 ? "castle" : "as before", g_vs.opening ? "from the game's camera" : "as before", g_vs.story ? "from the game's camera" : "as before", g_scene_n);
}
