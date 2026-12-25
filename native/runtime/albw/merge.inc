// MERGE2: the VR table while Link is merged into a wall. Included by vr_camera.cpp, inside its namespace (after fpv.inc and views.inc).
//   PWR_ALBW_VR_MERGE=turn|steady|0   default turn
//     0       nothing here does anything: the table follows the game's merge camera, as before
//     steady  while Link goes into a wall, is a painting or comes out, the table keeps the place and heading it had
//     turn    steady, and the table is CUT by quarter turns (about Link; in a room that holds the table still, about the table's middle) so that the wall he is in faces the viewer (the game reads only the stick's left / right against the wall), and cut back as he leaves it
//             Going in (or switching to turn while merged): at once, to a quarter turn that has the wall within 60 degrees. Sliding: a 45 degree piece changes nothing unless it faces away (more than 75 degrees).
//   View + D-pad left / right: steady / turn while playing (video.c; not with =0).
// Game facts (research\evidence\MERGE1, USA): action s16 at [[0x70FB60]+0x14]+0x42: 0x67 going in, 0x68 leaving, 0x69 out of energy, 0x6A thrown off (from albw-native, not seen here);
// the wall's direction: 3 floats at Link+0x5B4 (with the wall's lean), Link = [[0x70FB60]+0x10].
enum { MergeOff, MergeHold, MergeTurn };
std::atomic<int> g_merge_mode{-1};   // -1: not read yet
int MergeMode() {
    int m = g_merge_mode.load();
    if (m >= 0) return m;
    const char* e = std::getenv("PWR_ALBW_VR_MERGE");
    m = !e || !*e ? MergeTurn : !std::strcmp(e, "0") || !std::strcmp(e, "off") ? MergeOff : !std::strcmp(e, "steady") ? MergeHold : MergeTurn;
    if (e && *e && m == MergeTurn && std::strcmp(e, "turn")) std::fprintf(stderr, "vr merge: PWR_ALBW_VR_MERGE=%s not understood (0, steady or turn); turn\n", e);
    g_merge_mode.store(m);
    std::fprintf(stderr, "vr merge: %s (PWR_ALBW_VR_MERGE=0|steady|turn)%s\n", m == MergeOff ? "off: the table follows the game's merge camera" : m == MergeHold ? "steady: the table keeps its place while Link is in a wall" :
                 "turn: the table keeps its place and turns to the wall Link is in", m ? "; Select + D-pad left / right: steady / turn" : "");
    return m;
}

struct MergeState {
    bool have;                       // the view from before the merge is held
    float R[12];                     // its rotation
    double e0[3], L0[3];             // its eye and Link then
    bool follow_only;                // an area border was crossed while merged: the old area's limits are gone
    double lo[2] = {NAN, NAN}, hi[2] = {NAN, NAN};   // what this area's camera was seen to stop at (x, z); NAN: not seen
    bool was_in; double w;           // 1 while merged, then down to 0
    double h[3], step[3];            // the held eye last frame; what is left of a jump of it, being smoothed away
    bool painted; int bare;          // turn: the table is turned only while he is a painting
    int quad, pend; double pend_t, d[3];
    int mode_was; bool fresh;        // fresh: just gone in, or just switched to turn: the next wall direction is taken at once
    double L[3]; bool have_L; unsigned loads; u32 course, stage; int still;
} g_ms{};
float g_ms_last_R[12] = {1, 0, 0, 0,  0, 0.131f, -0.991f, 0,  0, 0.991f, 0.131f, 0};   // the last normal camera's rotation and height over Link (for a state loaded while merged)
double g_ms_last_up = 26.3;

void MergeForgetLimits() { for (int a = 0; a < 2; a++) g_ms.lo[a] = g_ms.hi[a] = NAN; g_ms.still = 0; }
void MergeReset() {
    if (g_ms.have && g_ms.w > 0) std::fprintf(stderr, "vr merge: the held table is dropped\n");
    g_ms.have = false; g_ms.w = 0; g_ms.was_in = false; g_ms.painted = false; g_ms.quad = 0; g_ms.pend = -1; g_ms.follow_only = false; g_ms.have_L = false; g_ms.fresh = false;
}
// the camera's horizontal offset from Link when nothing holds it back: behind him by its height x the pitch's cotangent (measured: + 0.25)
void MergeStd(const float R[12], double up, double out[2]) {
    double fx = -R[8], fz = -R[10]; const double fy = -R[9], h = std::sqrt(fx * fx + fz * fz);
    if (h > 1e-6) { fx /= h; fz /= h; } else { fx = 0; fz = -1; }
    const double back = fy < -0.3 ? up * h / -fy + 0.25 : 3.7;
    out[0] = -fx * back; out[1] = -fz * back;
}
// the held eye for Link at L: it follows him as the area's own camera would. An axis the camera was not following him on (a room, an edge) stays; with the other limit not seen yet, it moves only once
// Link is 4 units further than where the camera would follow.
void MergeHeld(const double L[3], double out[3]) {
    double st[2]; MergeStd(g_ms.R, g_ms.e0[1] - g_ms.L0[1], st);
    for (int i = 0; i < 2; i++) {
        const int a = i * 2;
        const double e0 = g_ms.e0[a], off = e0 - g_ms.L0[a], lo = g_ms.lo[i], hi = g_ms.hi[i];
        double v;
        if (g_ms.follow_only || std::fabs(off - st[i]) <= 0.8) {
            v = L[a] + off;
            if (!g_ms.follow_only) { if (std::isfinite(lo)) v = std::fmax(v, std::fmin(lo, e0)); if (std::isfinite(hi)) v = std::fmin(v, std::fmax(hi, e0)); }
        } else if (off > st[i]) v = std::isfinite(hi) ? std::fmin(std::fmax(L[a] + st[i], e0), std::fmax(hi, e0)) : std::fmax(e0, L[a] + st[i] - 4.0);
        else                    v = std::isfinite(lo) ? std::fmax(std::fmin(L[a] + st[i], e0), std::fmin(lo, e0)) : std::fmin(e0, L[a] + st[i] + 4.0);
        out[a] = v;
    }
    out[1] = g_ms.e0[1] + (L[1] - g_ms.L0[1]);
}
// a quarter turn about the up axis, q times: (0,0,1) goes to (1,0,0) for q = 1
void MergeQuarter(int q, double v[3]) {
    for (int i = 0; i < (q & 3); i++) { const double x = v[0]; v[0] = v[2]; v[2] = -x; }
}
// turn: which quarter turn the table has, from the wall's direction. Sets g_ms.quad and, at a cut, g_ms.d
void MergeWall(u32 l, int mode, bool entered, const double q[3], const double L[3], double dt) {
    double n[3]; for (int c = 0; c < 3; c++) n[c] = F(rd32(l + 0x5B4 + 4 * c));
    int want = g_ms.quad;
    double wall = 0, err = 0; bool away = false;
    if (entered || (mode == MergeTurn && g_ms.mode_was != MergeTurn)) g_ms.fresh = true;
    const bool switched = !entered && g_ms.fresh;
    g_ms.mode_was = mode;
    if (mode != MergeTurn || !g_ms.painted) { want = 0; g_ms.pend = -1; g_ms.fresh = false; }
    else if (std::sqrt(n[0] * n[0] + n[2] * n[2]) > 0.3) {
        // how far the table's heading (the view from before) has to turn to look straight into the wall
        wall = (std::atan2(-n[0], -n[2]) - std::atan2(static_cast<double>(-g_ms.R[8]), static_cast<double>(-g_ms.R[10]))) * 57.29577951308232;
        const int near = static_cast<int>(std::lround(wall / 90.0));
        err = wall - near * 90.0;
        const int k = near & 3;
        const double off = std::fabs(std::remainder(wall - g_ms.quad * 90.0, 360.0));   // how far from straight ahead at the held turn
        away = std::fabs(err) > 30.0 && off > 75.0;
        if (g_ms.fresh) { if (off > 60.0) want = k; g_ms.fresh = false; g_ms.pend = -1; }
        else if (k == g_ms.quad || (std::fabs(err) > 30.0 && !away)) g_ms.pend = -1;   // (a 45 degree piece changes nothing while he can be seen)
        else if (g_ms.pend != k) { g_ms.pend = k; g_ms.pend_t = 0; }
        else if ((g_ms.pend_t += dt) >= 0.4) want = k;
    } else g_ms.pend = -1;
    if (want != g_ms.quad) {
        // what the turn goes about, each axis: Link; in a room or cave (course 2 and up), an axis the table is not following him on: the table's middle, so the room stays where it is
        double p[3] = {L[0], L[1], L[2]}, st[2]; bool mid[2] = {false, false};
        MergeStd(g_ms.R, g_ms.e0[1] - g_ms.L0[1], st);
        for (int i = 0; i < 2; i++) {
            const int a = i * 2;
            mid[i] = g_ms.course >= 2 && !g_ms.follow_only && std::fabs(g_ms.h[a] - L[a] - st[i]) > 0.8;
            if (mid[i]) p[a] = q[a] - g_t.pivot * g_ms.R[8 + a];   // the table's middle: the view's look point
        }
        std::fprintf(stderr, "vr merge: cut at %.2f s: the table turns from %d to %d deg (%s; wall %.2f %.2f %.2f; Link %.2f %.2f %.2f; about x: %s, z: %s)\n", albw_test_clock(0.0), g_ms.quad * 90, want * 90,
                     !g_ms.painted ? "Link is out of the wall" : mode != MergeTurn ? "switched to steady" : entered ? "into the wall" : switched ? "switched to turn" : away ? "the wall faced away" : "the wall's direction changed", n[0], n[1], n[2], L[0], L[1], L[2],
                     mid[0] ? "table's middle" : "Link", mid[1] ? "table's middle" : "Link");
        g_ms.quad = want; g_ms.pend = -1;
        // the view is turned about that point: from here on its eye is the held one plus this
        double r[3] = {q[0] - p[0], 0, q[2] - p[2]}, o[3] = {r[0], 0, r[2]};
        MergeQuarter(want, r);
        for (int c = 0; c < 3; c++) g_ms.d[c] = r[c] - o[c];
    }
}
// once per P1. V: the game's camera. O: the camera the table is made from instead; false: use V
bool MergeFrame(const float V[12], float O[12]) {
    static std::chrono::steady_clock::time_point last{}; static bool timed;
    const auto now = std::chrono::steady_clock::now();
    double dt = timed ? std::chrono::duration<double>(now - last).count() : 0.0; last = now; timed = true;
    if (!(dt >= 0.0)) dt = 0.0; if (dt > 0.1) dt = 0.1;
    const int mode = MergeMode();
    if (mode == MergeOff) return false;
    const unsigned loads = albw_state_loads();
    if (loads != g_ms.loads) { g_ms.loads = loads; MergeReset(); MergeForgetLimits(); }
    const u32 l = FpvLink(), pd = Rd(0x70FB60), act = pd ? Rd(pd + 0x14) : 0;
    if (!l || !Mapped(act)) { MergeReset(); return false; }
    double L[3], e[3];
    for (int c = 0; c < 3; c++) { L[c] = F(rd32(l + 0x3D0 + 4 * c)); if (!std::isfinite(L[c]) || std::fabs(L[c]) >= 999.0) { MergeReset(); return false; } }
    for (int c = 0; c < 3; c++) e[c] = -(V[c] * V[3] + V[4+c] * V[7] + V[8+c] * V[11]);
    if (L[0] == 0.0 && L[1] == 0.0 && L[2] == 0.0) { MergeReset(); return false; }
    u32 course, stage; AreaNow(course, stage);
    if (course != g_ms.course) { MergeReset(); MergeForgetLimits(); g_ms.course = course; g_ms.stage = stage; }
    if (stage != g_ms.stage) {   // an area border: the same camera and coordinates go on
        g_ms.stage = stage; MergeForgetLimits();
        if (g_ms.have && g_ms.w > 0) { for (int c = 0; c < 3; c++) { g_ms.e0[c] = g_ms.h[c]; g_ms.L0[c] = g_ms.have_L ? g_ms.L[c] : L[c]; } g_ms.follow_only = true; }
    }
    if (g_ms.have_L && (std::fabs(L[0] - g_ms.L[0]) > 3.0 || std::fabs(L[1] - g_ms.L[1]) > 3.0 || std::fabs(L[2] - g_ms.L[2]) > 3.0)) { MergeReset(); MergeForgetLimits(); }   // a warp
    const bool link_still = g_ms.have_L && std::fabs(L[0] - g_ms.L[0]) < 0.001 && std::fabs(L[2] - g_ms.L[2]) < 0.001;
    for (int c = 0; c < 3; c++) g_ms.L[c] = L[c]; g_ms.have_L = true;

    const int id = static_cast<int16_t>(rd32(act + 0x40) >> 16);
    const bool painted = FpvPainted(l), in = (id >= 0x67 && id <= 0x6A) || painted;
    if (!in && g_ms.w <= 0) {   // normal play: keep the view, and note where this area's camera stops
        const bool eye_still = g_ms.have && std::fabs(e[0] - g_ms.e0[0]) < 0.001 && std::fabs(e[2] - g_ms.e0[2]) < 0.001;
        g_ms.still = link_still && eye_still ? g_ms.still + 1 : 0;
        for (int c = 0; c < 3; c++) { g_ms.e0[c] = e[c]; g_ms.L0[c] = L[c]; g_ms.h[c] = e[c]; g_ms.step[c] = 0; }
        std::memcpy(g_ms.R, V, sizeof g_ms.R); g_ms.have = true; g_ms.was_in = false; g_ms.painted = false; g_ms.quad = 0; g_ms.pend = -1; g_ms.follow_only = false;
        if (-V[9] < -0.97f) {
            std::memcpy(g_ms_last_R, V, sizeof g_ms_last_R); g_ms_last_up = e[1] - L[1];
            if (g_ms.still >= 20) {
                double st[2]; MergeStd(V, e[1] - L[1], st);
                for (int i = 0; i < 2; i++) {
                    const double off = e[i*2] - L[i*2] - st[i];
                    if (off > 0.8) g_ms.lo[i] = e[i*2]; else if (off < -0.8) g_ms.hi[i] = e[i*2];
                    else { if (std::isfinite(g_ms.lo[i]) && e[i*2] < g_ms.lo[i] - 0.8) g_ms.lo[i] = NAN; if (std::isfinite(g_ms.hi[i]) && e[i*2] > g_ms.hi[i] + 0.8) g_ms.hi[i] = NAN; }
                }
            }
        }
        return false;
    }
    if (!g_ms.have) {   // merged with nothing from before (a state saved in a wall, a warp): the usual table over him
        if (!in) return false;
        std::memcpy(g_ms.R, g_ms_last_R, sizeof g_ms.R);
        double st[2]; MergeStd(g_ms.R, g_ms_last_up, st);
        g_ms.e0[0] = L[0] + st[0]; g_ms.e0[1] = L[1] + g_ms_last_up; g_ms.e0[2] = L[2] + st[1];
        for (int c = 0; c < 3; c++) { g_ms.L0[c] = L[c]; g_ms.h[c] = g_ms.e0[c]; g_ms.step[c] = 0; }
        g_ms.have = true;
        std::fprintf(stderr, "vr merge: no view from before he went in (a state loaded in a wall): the usual table over him\n");
    }
    if (in && !g_ms.was_in) {
        double st[2]; MergeStd(g_ms.R, g_ms.e0[1] - g_ms.L0[1], st);
        std::fprintf(stderr, "vr merge: the table is held at %.2f s (camera from Link %.2f %.2f, a free one %.2f %.2f: x %s, z %s)\n", albw_test_clock(0.0), g_ms.e0[0] - g_ms.L0[0], g_ms.e0[2] - g_ms.L0[2], st[0], st[1],
                     std::fabs(g_ms.e0[0] - g_ms.L0[0] - st[0]) <= 0.8 ? "follows Link" : "stays", std::fabs(g_ms.e0[2] - g_ms.L0[2] - st[1]) <= 0.8 ? "follows Link" : "stays");
    }
    g_ms.was_in = in;
    g_ms.w = in ? 1.0 : g_ms.w - 1.0 / 30.0;
    if (g_ms.w <= 0) { g_ms.w = 0; g_ms.quad = 0; std::fprintf(stderr, "vr merge: the table is let go at %.2f s\n", albw_test_clock(0.0)); return false; }

    double h[3]; MergeHeld(L, h);
    double q[3];
    const double a = g_ms.w * g_ms.w * (3 - 2 * g_ms.w);
    for (int c = 0; c < 3; c++) {   // a jump of Link's (going in: 0.39 units in one frame) is spread over some frames
        const double delta = h[c] - g_ms.h[c];
        if (std::fabs(delta) > 0.12) g_ms.step[c] -= delta - (delta > 0 ? 0.12 : -0.12);
        g_ms.h[c] = h[c];
        q[c] = e[c] * (1 - a) + (h[c] + g_ms.step[c]) * a;
        g_ms.step[c] *= 0.875;
    }
    bool entered = false;
    if (painted) { entered = !g_ms.painted; g_ms.painted = true; g_ms.bare = 0; }
    else if (g_ms.painted && ++g_ms.bare >= 3) g_ms.painted = false;
    MergeWall(l, mode, entered, q, L, dt);
    if (g_ms.quad) for (int c = 0; c < 3; c++) q[c] += g_ms.d[c];
    std::memcpy(O, g_ms.R, sizeof g_ms.R);
    for (int r = 0; r < 3; r++) {
        double ax[3] = {O[r*4], O[r*4+1], O[r*4+2]};
        MergeQuarter(g_ms.quad, ax);
        for (int c = 0; c < 3; c++) O[r*4+c] = static_cast<float>(ax[c]);
        O[r*4+3] = static_cast<float>(-(ax[0] * q[0] + ax[1] * q[1] + ax[2] * q[2]));
    }
    return true;
}
