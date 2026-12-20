// A test switch (PWR_ALBW_VR_CAM): turns and shifts the game's world camera so both eyes, the culling and the other
// readers of the camera follow. Design: docs\RUN2.md and research\evidence\H2\camera.md (override point P1).
//   PWR_ALBW_VR_CAM=<yaw degrees>[,<sideways shift>[,<pivot distance>]]    unset: nothing is hooked.
// At the entry of the stereo camera's per-frame function (0x3880E8) the world camera's (layer 0) central view is replaced by
// a turned copy; the game's own view is put back at the thunk 0x1E30D0 that leads to its update (0x4EFB10 is reached only by a tail branch, so the
// dispatcher never sees it; override: PWR_ALBW_VR_CAM_RESTORE=<hex address>, e.g. 4ED740), so the game's logic and the
// next update see its own. Under the switch frame interpolation is forced off (frame_interp.c asks albw_vrcam_active) and
// the map-shown world/UI probe is off (pica_sw.c).
//
// Stage 2a of the OpenXR host (PWR_ALBW_VR=2, or PWR_ALBW_VR_FAKEPOSE=1 for a flat check without a headset; docs\F4-OPENXR-DESIGN.md, docs\RUN9.md):
// the same P1 write and restore, but the central view comes from a FIXED head pose (vr_xr.c, vr_xr_fixed) in "table" mode: the game's world is
// a model on a table in front of the head (look point at the table's middle, game up axis made vertical, game camera's heading = the head's),
// k game units to the metre. The game's own eye split is kept: its separation (the 3D slider word, 0x1FF81080, which only the stereo
// camera's split reads for the world) is set each frame so the eyes are the headset's IPD apart in game units (calibrated from the half
// separation the game itself reported the frame before: cam+0x7F4). Per eye the projection is the headset's field of view as rendered
// (5:3, fills it vertically, overscan sideways): screen.cpp writes it at 0x494EAC (frustum, gated by the eye of the last 0x12FC20) and
// at the culling 0x3FB1D0 (this file only supplies the numbers and the counters). Switch off: leave PWR_ALBW_VR below 2 and
// PWR_ALBW_VR_FAKEPOSE unset: nothing here is hooked.
//
// Stage 2b (PWR_ALBW_VR=3; with PWR_ALBW_VR_FAKEPOSE=1 a made-up head that turns, no OpenXR; docs\RUN11.md): the same, but the head pose is taken afresh at every P1
// (vr_xr_pose_take: the newest predicted pose, with an id in a ring) and the table view is built from it each game frame. The table stays where the REFERENCE
// pose (the fixed one of 2a, the first valid views) put it in the tracking space; only the head moves against it: view = k Rh^T (t0 + Q (g - g0) / k - ph).
// The eye separation, the per-eye field of view (the session's reference field, constant) and the culling (that field x the margin, about the eye views the
// game derives from this central view) are as in 2a. The id is what labels the picture (gsp.c, pica_vk.c, vr_xr.c).
//   PWR_ALBW_VR_TABLE=<height m below the head>,<distance m ahead>,<k game units per metre>   default 0.5,0.6,36
//   PWR_ALBW_VR_PIVOT=<game units>   the look point's distance from the game camera (the table's middle)   default 21.4
//   PWR_ALBW_VR_UP=<x>,<y>,<z>       the game world's up axis (default 0,1,0; the log says what the camera's own up row is)
//   PWR_ALBW_VR_CULL_MARGIN=<f>      the culling field is the rendered one times f (default 1.15)
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "albw.h"
#include "common/common_types.h"
#include "cpu.h"
#include "release.h"
extern "C" {
#include "kernel.h"
}
extern "C" {
#include "vr_xr.h"
}

namespace {
constexpr GameAddr TaskRenderPtr{0x70B960};
constexpr GameAddr TurnFn{0x3880E8}, UpdateFn{0x1E30D0}, TargetFn{0x12FC20};
constexpr u32 CamSlot = 0x28D0, ViewA = 0x14, ViewB = 0x194, Flags = 0x2C8;
constexpr u32 SplitParams = 0x798, HalfSep = 0x5C;   // the stereo split's block in the camera (r0 of 0x3E27CC) and the half separation it stores in it
constexpr u32 kSlider = 0x1FF81080;                   // the 3D slider (a float) in the shared page; gsp.c's stereo_slider writes it unless we own it

bool g_on;
float g_yaw_deg, g_shift, g_pivot = 21.4f;

bool g_active;
u32 g_cam_at;
u32 g_base[12], g_written[12];
u32 g_restore_at = 0x1E30D0;
unsigned g_fired, g_restored, g_rewritten, g_skips[3], g_unaccum, g_frame, g_norestore;
const char* const SkipName[3] = {"no camera object", "other camera (layer 1 or 2)", "view not a plain 3x4 rotation"};

// ---- stage 2a state ----
bool g_mode2;                       // stage 2a requested (and not refused): P1 writes the table view from the fixed pose
std::atomic<bool> g_vr2_ready{false};   // the fixed pose is held and the hooks are installed: the writers (here, screen.cpp) are live
vr_fixed_t g_fx;                    // the fixed pose (copied once; constant afterwards)
struct { float h = 0.5f, d = 0.6f, k = 36.f, pivot = 21.4f, up[3] = {0.f, 1.f, 0.f}, cull = 1.15f; } g_t;
std::atomic<int> g_eye{-1}, g_layer{-1};   // the eye (0 left, 1 right, else -1; only for the world camera's layer 0) and the layer of the last 0x12FC20
std::atomic<float> g_world_cot{0.f};       // 2 near / (t - b) of the last frustum the game gave the world camera: tells its culling projections from the other cameras'
bool g_live;                        // stage 2b: a pose from the ring each P1
vr_pose_t g_pose;                   // the pose of the P1 in hand (game thread)
bool g_slider_owned;
float g_slider_used, g_slider_nat;  // the slider we wrote for the world camera, and the half separation per unit of slider the game gave last
unsigned g_wait_logged, g_split_ok, g_split_bad;
unsigned g_fr_n[2], g_fr_skip, g_cull_n, g_fr_layer[4];

bool Mapped(u32 a) { return a >= 0x00100000 && k_region_state(a) != 0; }
float F(u32 w) { float f; std::memcpy(&f, &w, 4); return f; }
u32 W(float f) { u32 w; std::memcpy(&w, &f, 4); return w; }
// the first 3 times, then once in 300
bool Say(unsigned n) { return n <= 3 || n % 300 == 0; }

void Skip(int why, u32 r0, u32 cam) {
    const unsigned n = ++g_skips[why];
    if (Say(n)) std::fprintf(stderr, "vrcam: skip #%u (%s) r0 %08x cam %08x\n", n, SkipName[why], r0, cam);
}

// ---- stage 2a: the table view ----
double Dot(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void Cross(const double* a, const double* b, double* o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
bool Norm(double* a) { const double l = std::sqrt(Dot(a, a)); if (!(l > 1e-9)) return false; a[0] /= l; a[1] /= l; a[2] /= l; return true; }

// The game's central view V (3x4: world to view, rows = the camera's axes in the world) -> N: the same world seen from the head pose with the
// world a table model. view(game units) = k * Rh^T (x - ph), x = t0 + Q (g - g0) / k, so N = [Rh^T Q | -M g0 + k Rh^T (t0 - ph)], t0 - pc = d * F - h * Up
// (pc, Rc: the reference head that placed the table; ph, Rh: the head now; stage 2a holds them equal).
// Q turns the game world to the tracking space: game up -> up, the game camera's heading (fh) -> the head's heading (F). All in doubles.
struct TableInfo { double eye[3], fwd[3], g0[3], up_row[3], fh[3], F[3]; };
bool Table(const float V[12], float N[12], TableInfo* inf, const float head_rot[9], const float head_pos[3]) {
    double Rb[3][3], tb[3], U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]};
    for (int r = 0; r < 3; r++) { for (int c = 0; c < 3; c++) Rb[r][c] = V[r * 4 + c]; tb[r] = V[r * 4 + 3]; }
    double eye[3], fwd[3], g0[3];
    for (int c = 0; c < 3; c++) { eye[c] = -(Rb[0][c] * tb[0] + Rb[1][c] * tb[1] + Rb[2][c] * tb[2]); fwd[c] = -Rb[2][c]; g0[c] = eye[c] + g_t.pivot * fwd[c]; }
    if (!Norm(U)) return false;
    double fh[3] = {fwd[0], fwd[1], fwd[2]}, dp = Dot(fh, U);
    for (int c = 0; c < 3; c++) fh[c] -= dp * U[c];
    if (!Norm(fh)) {   // looking straight along the up axis: the screen's up is the ground heading
        for (int c = 0; c < 3; c++) fh[c] = Rb[1][c];
        dp = Dot(fh, U); for (int c = 0; c < 3; c++) fh[c] -= dp * U[c];
        if (!Norm(fh)) return false;
    }
    double rr[3]; Cross(fh, U, rr);
    double Rc[3][3], Rh[3][3];   // Rc: the reference head (the table's place and heading); Rh: the head now
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { Rc[i][j] = g_fx.centre_rot[i * 3 + j]; Rh[i][j] = head_rot[i * 3 + j]; }
    const double Upt[3] = {0, 1, 0};
    double Fh[3] = {-Rc[0][2], 0.0, -Rc[2][2]};   // the reference head's heading: its forward (-back axis) on the ground
    if (!Norm(Fh)) { Fh[0] = Rc[0][1]; Fh[1] = 0.0; Fh[2] = Rc[2][1]; if (!Norm(Fh)) { Fh[0] = 0; Fh[1] = 0; Fh[2] = -1; } }
    double Rt[3]; Cross(Fh, Upt, Rt);
    double Q[3][3], M[3][3];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) Q[i][j] = Rt[i] * rr[j] + Upt[i] * U[j] + Fh[i] * fh[j];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) M[i][j] = Rh[0][i] * Q[0][j] + Rh[1][i] * Q[1][j] + Rh[2][i] * Q[2][j];
    // w: the table's middle seen from the head now = (d ahead, h below the REFERENCE head) minus how far the head has moved from there
    double w[3]; for (int i = 0; i < 3; i++) w[i] = g_t.d * Fh[i] - g_t.h * Upt[i] - (static_cast<double>(head_pos[i]) - g_fx.centre_pos[i]);
    for (int i = 0; i < 3; i++) {
        N[i * 4 + 0] = static_cast<float>(M[i][0]); N[i * 4 + 1] = static_cast<float>(M[i][1]); N[i * 4 + 2] = static_cast<float>(M[i][2]);
        N[i * 4 + 3] = static_cast<float>(-(M[i][0] * g0[0] + M[i][1] * g0[1] + M[i][2] * g0[2]) + g_t.k * (Rh[0][i] * w[0] + Rh[1][i] * w[1] + Rh[2][i] * w[2]));
    }
    if (inf) { for (int c = 0; c < 3; c++) { inf->eye[c] = eye[c]; inf->fwd[c] = fwd[c]; inf->g0[c] = g0[c]; inf->up_row[c] = Rb[1][c]; inf->fh[c] = fh[c]; inf->F[c] = Fh[c]; } }
    return true;
}

// The separation: the game's split puts the eyes +-p[0x17] apart along the central view's right axis (cam+0x7F4 after the split), p[0x17] = slider * c,
// c from the camera's parameters. c is taken from the last frame's split (p[0x17] over the slider we had written), and the slider for this frame
// is the half IPD in game units over c.
void SetSeparation(u32 cam) {
    float half = Mapped(cam + SplitParams + HalfSep) ? F(rd32(cam + SplitParams + HalfSep)) : 0.f;
    if (g_slider_used > 0.f && half > 1e-6f && std::isfinite(half)) { g_slider_nat = half / g_slider_used; g_split_ok++; }
    else if (g_slider_used > 0.f) g_split_bad++;
    const float want = 0.5f * g_fx.ipd * g_t.k;   // game units from the middle to each eye
    float slider = g_slider_nat > 0.f ? want / g_slider_nat : 1.f;
    if (!std::isfinite(slider) || slider < 0.01f) slider = 0.01f;
    if (slider > 50.f) slider = 50.f;
    wr32(kSlider, W(slider));
    const unsigned n = g_fired;
    static bool told_bad;
    const bool first_bad = g_split_bad > 0 && !told_bad;
    if (first_bad) told_bad = true;
    if (Say(n) || first_bad)
        std::fprintf(stderr, "vr2: separation: the game's last half separation %.4f at slider %.3f (%.4f per slider unit; %u good, %u without a reading); wanted half %.4f (IPD %.1f mm x k %.1f), slider now %.3f\n",
                     half, g_slider_used, g_slider_nat, g_split_ok, g_split_bad, want, g_fx.ipd * 1000.f, g_t.k, slider);
    g_slider_used = slider; g_slider_owned = true;
}

void TurnHook(CPU* c) {
    const u32 tr = Mapped(static_cast<u32>(TaskRenderPtr)) ? rd32(static_cast<u32>(TaskRenderPtr)) : 0;
    if (!Mapped(tr + CamSlot)) { Skip(0, c->r[0], 0); return; }
    const u32 cam = rd32(tr + CamSlot);
    if (!cam || c->r[0] != cam) { Skip(cam ? 1 : 0, c->r[0], cam); return; }
    if (g_mode2 && !g_vr2_ready.load(std::memory_order_acquire)) {   // stage 2a: until the fixed pose exists the game is as it is
        if (!vr_xr_fixed(&g_fx)) { if (++g_wait_logged == 1) std::fprintf(stderr, "vr2: waiting for the fixed head pose (the game draws as in stage 1 until it exists)\n"); return; }
        g_vr2_ready.store(true, std::memory_order_release);
        std::fprintf(stderr, "vr2: the fixed head pose is held (waited %u P1 calls): the table view, the headset's fields of view and the IPD separation are live\n", g_wait_logged);
    }
    if (g_live) {   // stage 2b: this frame's head pose (it gets an id: everything drawn after this P1 until the next carries it)
        if (!vr_xr_pose_take(&g_pose)) { Skip(0, c->r[0], cam); return; }
    } else { std::memset(&g_pose, 0, sizeof g_pose); g_pose.p = g_fx; }
    const int slot = (rd32(cam + Flags) & 1) ? 1 : 0;
    const u32 at = cam + (slot ? ViewB : ViewA);
    u32 cur[12];
    for (int i = 0; i < 12; i++) cur[i] = rd32(at + 4 * i);
    if (g_active) g_norestore++;   // the last turn was never put back (the restore did not run between two turns)
    bool same = g_active && at == g_cam_at && std::memcmp(cur, g_written, sizeof cur) == 0;
    if (same) { std::memcpy(cur, g_base, sizeof cur); g_unaccum++; }   // the game did not rewrite it: start from its own
    float V[12];
    for (int i = 0; i < 12; i++) V[i] = F(cur[i]);
    for (int i = 0; i < 12; i++) if (!std::isfinite(V[i])) { Skip(2, c->r[0], cam); return; }
    for (int r = 0; r < 3; r++) {
        const float l = V[r*4]*V[r*4] + V[r*4+1]*V[r*4+1] + V[r*4+2]*V[r*4+2];
        if (!(l > 0.9f && l < 1.1f)) { Skip(2, c->r[0], cam); return; }
    }
    float N[12];
    TableInfo ti{};
    if (g_mode2) {
        if (!Table(V, N, &ti, g_pose.p.centre_rot, g_pose.p.centre_pos)) { Skip(2, c->r[0], cam); return; }
    } else {
        const float cy = std::cos(g_yaw_deg * 3.14159265f / 180.f), sy = std::sin(g_yaw_deg * 3.14159265f / 180.f);
        for (int col = 0; col < 4; col++) {
            const float x = V[0*4+col], y = V[1*4+col], z = V[2*4+col] + (col == 3 ? g_pivot : 0.f);
            N[0*4+col] = cy * x + sy * z - (col == 3 ? g_shift : 0.f);
            N[1*4+col] = y;
            N[2*4+col] = -sy * x + cy * z - (col == 3 ? g_pivot : 0.f);
        }
    }
    std::memcpy(g_base, cur, sizeof g_base);
    for (int i = 0; i < 12; i++) { g_written[i] = W(N[i]); wr32(at + 4 * i, g_written[i]); }
    g_cam_at = at; g_active = true;
    const unsigned n = ++g_fired;
    if (g_mode2) {
        SetSeparation(cam);
        if (n == 1 && Mapped(cam + 0x800) && (rd32(cam + 0x800) & 0xFF))
            std::fprintf(stderr, "vr2: WARNING: byte cam+0x800 is not 0: the game splits with 0x3E2B04, whose separation this code has not checked\n");
        if (Say(n))
            std::fprintf(stderr, "vr2: P1 #%u pose id %u cam %08x slot %d: base eye (%.2f %.2f %.2f) fwd (%.3f %.3f %.3f) camera-up row in the world (%.3f %.3f %.3f: the game's up axis if one component is near 1) "
                                 "look point (%.2f %.2f %.2f) ground heading (%.3f %.3f %.3f); table k %.1f, %.2f m below the head, %.2f m ahead (head heading %.3f %.3f %.3f); N t %.3f %.3f %.3f\n",
                         n, g_pose.id, cam, slot, ti.eye[0], ti.eye[1], ti.eye[2], ti.fwd[0], ti.fwd[1], ti.fwd[2], ti.up_row[0], ti.up_row[1], ti.up_row[2], ti.g0[0], ti.g0[1], ti.g0[2],
                         ti.fh[0], ti.fh[1], ti.fh[2], g_t.k, g_t.h, g_t.d, ti.F[0], ti.F[1], ti.F[2], N[3], N[7], N[11]);
    } else if (Say(n))
        std::fprintf(stderr, "vrcam: P1 fired #%u cam %08x view slot %d (cam+0x%X) at %08x yaw %.1f d %.2f s %.2f base t %.3f %.3f %.3f -> %.3f %.3f %.3f\n",
                     n, cam, slot, slot ? ViewB : ViewA, at, g_yaw_deg, g_pivot, g_shift, V[3], V[7], V[11], N[3], N[7], N[11]);
    if (n == 600 && g_restored == 0)
        std::fprintf(stderr, "vrcam: WARNING: 600 turn calls and the restore at %08x has fired 0 times; the game's view is never put back\n", g_restore_at);
}

void RestoreHook(CPU*) {
    if (g_live) vr_xr_trace("restore (the game's own view put back)");
    if (!g_active) return;
    bool same = true;
    for (int i = 0; i < 12; i++) if (rd32(g_cam_at + 4 * i) != g_written[i]) { same = false; break; }
    if (same) for (int i = 0; i < 12; i++) wr32(g_cam_at + 4 * i, g_base[i]);
    else g_rewritten++;
    g_active = false;
    const unsigned n = ++g_restored;
    if (Say(n)) std::fprintf(stderr, "vrcam: restore fired #%u at %08x (%s; %u P1 calls, %u rewritten by the game, %u without build-up, %u turns without a restore before them)\n",
                             n, g_cam_at, same ? "game's view put back" : "the game had rewritten it, left", g_fired, g_rewritten, g_unaccum, g_norestore);
}

// the eye of the draw that is about to set its frustum: 0x12FC20(TR, target, layer), target 0 the left eye's view, 1 the right's
// Only layer 0 (the world camera's, TR+0x28D0) gets the headset's field: layer 1 also draws with eye targets and a 5:3 frustum of its own (20 degrees, near 0.2; seen in
// the FAKEPOSE run of 2026-12-20), which stays as the game made it.
void TargetHook(CPU* c) {
    const int layer = static_cast<int>(c->r[2]);
    g_eye.store(c->r[1] < 2 && layer == 0 ? static_cast<int>(c->r[1]) : -1, std::memory_order_relaxed);
    g_layer.store(layer, std::memory_order_relaxed);
    if (c->r[1] < 2) g_fr_layer[layer >= 0 && layer < 3 ? layer : 3]++;
}
}

extern "C" int albw_vrcam_active(void) {
    static int on = -1;
    if (on < 0) {
        const char* e = std::getenv("PWR_ALBW_VR_CAM");
        const bool cam = e && *e && std::strcmp(e, "0") != 0;
        const bool vr2 = vr_xr_stage() >= 2 || vr_xr_fake();
        if (cam && vr2) std::fprintf(stderr, "vr2: REFUSED: PWR_ALBW_VR_CAM is set and both write the camera at P1; stage 2a is off (PWR_ALBW_VR_CAM runs as before)\n");
        g_mode2 = vr2 && !cam;
        on = cam || g_mode2;
    }
    return on;
}

// ---- for screen.cpp (the projection writers) and gsp.c ----
extern "C" int albw_vr3_window(void) { return g_active ? 1 : 0; }   // vr_xr.c's order counters: P1 has written the view and the restore has not put it back (read from the game's threads, a racy flag)
extern "C" int albw_vr2_on(void) { return g_vr2_ready.load(std::memory_order_acquire) ? 1 : 0; }
extern "C" int albw_vr2_eye(void) { return g_eye.load(std::memory_order_relaxed); }
// the field to render for an eye: tangents left, right, up, down; culling = the same widened about its middle by PWR_ALBW_VR_CULL_MARGIN
extern "C" int albw_vr2_tangents(int eye, float t[4], int culling) {
    if (eye < 0 || eye > 1 || !g_vr2_ready.load(std::memory_order_acquire)) return 0;
    for (int i = 0; i < 4; i++) t[i] = g_fx.tan_render[eye][i];
    if (culling && g_t.cull > 1.f) {
        const float cx = 0.5f * (t[0] + t[1]), cy = 0.5f * (t[2] + t[3]), hw = 0.5f * (t[1] - t[0]) * g_t.cull, hh = 0.5f * (t[2] - t[3]) * g_t.cull;
        t[0] = cx - hw; t[1] = cx + hw; t[2] = cy + hh; t[3] = cy - hh;
    }
    return 1;
}
// the frustum the game gave an eye (t b l r at the near plane) and what was written; logs the first of each eye and one in 600
extern "C" void albw_vr2_note_frustum(int eye, const float game[4], const float wrote[4], float near_plane) {
    const unsigned n = ++g_fr_n[eye];
    const int layer = g_layer.load(std::memory_order_relaxed);
    if (near_plane > 0.f && game[0] - game[1] > 0.f) g_world_cot.store(2.f * near_plane / (game[0] - game[1]), std::memory_order_relaxed);
    if (n <= 3 || n % 600 == 0)
        std::fprintf(stderr, "vr2: frustum eye %d #%u (0x12FC20 layer %d) near %.4f: game t %.5f b %.5f l %.5f r %.5f -> written t %.5f b %.5f l %.5f r %.5f (calls: left %u right %u, skipped %u; eye draws by 12FC20 layer 0/1/2/other %u/%u/%u/%u)\n",
                     eye, n, layer, near_plane, game[0], game[1], game[2], game[3], wrote[0], wrote[1], wrote[2], wrote[3], g_fr_n[0], g_fr_n[1], g_fr_skip,
                     g_fr_layer[0], g_fr_layer[1], g_fr_layer[2], g_fr_layer[3]);
}
extern "C" void albw_vr2_note_frustum_skip(void) { g_fr_skip++; }
extern "C" float albw_vr2_world_cot(void) { return g_world_cot.load(std::memory_order_relaxed); }   // 0 until the first world frustum
extern "C" void albw_vr2_note_cull(const float left[4], const float right[4]) {
    const unsigned n = ++g_cull_n;
    if (n <= 3 || n % 600 == 0)
        std::fprintf(stderr, "vr2: culling #%u: left field l %.3f r %.3f u %.3f d %.3f, right field l %.3f r %.3f u %.3f d %.3f (margin %.2f)\n", n, left[0], left[1], left[2], left[3],
                     right[0], right[1], right[2], right[3], g_t.cull);
}
extern "C" int albw_vr2_slider_owned(void) { return g_slider_owned ? 1 : 0; }   // gsp.c: leave the 3D slider word alone

extern "C" void albw_vrcam_frame(void) {
    static bool done;
    if (!albw_vrcam_active()) return;
    if (done) {   // stage 2a: tell once if the fixed pose has not come within ~10 s (the session never got focus, no valid views, or OpenXR failed)
        static unsigned n; static bool told;
        if (g_mode2 && !told && !g_vr2_ready.load(std::memory_order_acquire) && ++n == 600) {
            told = true; std::fprintf(stderr, "vr2: no fixed head pose after about 10 s (no session focus, no valid views, or OpenXR failed): the game stays flat / as stage 1\n");
        }
        return;
    }
    g_live = g_mode2 && vr_xr_live();
    if (g_mode2 && vr_xr_fake()) vr_xr_fake_latch();
    if (const char* r = std::getenv("PWR_ALBW_VR_CAM_RESTORE")) if (*r) g_restore_at = static_cast<u32>(std::strtoul(r, nullptr, 16));
    if (!Mapped(static_cast<u32>(TurnFn)) || !Mapped(g_restore_at)) return;   // the game's code is not in memory yet: next frame
    done = true;
    if (g_mode2) {
        if (const char* e = std::getenv("PWR_ALBW_VR_TABLE")) {   // <height below the head>,<distance ahead>,<k>
            char* p; const float h = std::strtof(e, &p);
            if (p != e) { g_t.h = h; if (*p == ',') { const float d = std::strtof(p + 1, &p); g_t.d = d; if (*p == ',') { const float k = std::strtof(p + 1, &p); if (k > 0.1f) g_t.k = k; } } }
        }
        if (const char* e = std::getenv("PWR_ALBW_VR_PIVOT")) { const float v = std::strtof(e, nullptr); if (v > 0.1f) g_t.pivot = v; }
        if (const char* e = std::getenv("PWR_ALBW_VR_UP")) {
            float u[3]; char* p = const_cast<char*>(e); bool ok = true;
            for (int i = 0; i < 3 && ok; i++) { char* q; u[i] = std::strtof(p, &q); if (q == p) ok = false; p = q; if (*p == ',') p++; }
            if (ok && (u[0] != 0.f || u[1] != 0.f || u[2] != 0.f)) { g_t.up[0] = u[0]; g_t.up[1] = u[1]; g_t.up[2] = u[2]; }
        }
        if (const char* e = std::getenv("PWR_ALBW_VR_CULL_MARGIN")) { const float v = std::strtof(e, nullptr); if (v >= 1.f && v < 4.f) g_t.cull = v; }
        std::fprintf(stderr, "vr2: stage %s table mode: k %.2f game units per metre, table %.2f m below the head and %.2f m ahead, look point %.2f game units from the game camera, game up (%.2f %.2f %.2f), "
                             "culling margin %.2f; source: %s (PWR_ALBW_VR_TABLE, _PIVOT, _UP, _CULL_MARGIN)\n",
                     g_live ? "2b (live head pose each P1)" : "2a", g_t.k, g_t.h, g_t.d, g_t.pivot, g_t.up[0], g_t.up[1], g_t.up[2], g_t.cull, vr_xr_fake() ? "FAKEPOSE (made-up head, no OpenXR)" : "the headset (OpenXR)");
        { char b[1024]; size_t o = 0; b[0] = 0; extern char** environ;
          for (char** e = environ; e && *e; e++) if (!std::strncmp(*e, "PWR_ALBW_VR", 11) && o < sizeof b - 160) o += std::snprintf(b + o, sizeof b - o, "%s%s", o ? " " : "", *e);
          std::fprintf(stderr, "vr2: switches: %s\n", o ? b : "(none)"); }
    }
    const char* e = std::getenv("PWR_ALBW_VR_CAM");
    if (!g_mode2) { char* p; g_yaw_deg = std::strtof(e, &p); if (*p == ',') { g_shift = std::strtof(p + 1, &p); if (*p == ',') g_pivot = std::strtof(p + 1, &p); } }
    // the stereo camera's per-frame function: push {r4-r8, lr}; mov r4, r0
    if (rd32(static_cast<u32>(TurnFn)) != 0xE92D41F0u || rd32(static_cast<u32>(TurnFn) + 4) != 0xE1A04000u) {
        std::fprintf(stderr, "vrcam: NOT installed: the code at %08x is not the camera's per-frame function (%08x %08x)\n",
                     static_cast<u32>(TurnFn), rd32(static_cast<u32>(TurnFn)), rd32(static_cast<u32>(TurnFn) + 4));
        g_mode2 = false; return;
    }
    // the thunk: ldr r0, [pc, #4]; ldr r0, [r0] (only checked for the default address)
    if (g_restore_at == static_cast<u32>(UpdateFn) && (rd32(g_restore_at) != 0xE59F0004u || rd32(g_restore_at + 4) != 0xE5900000u)) {
        std::fprintf(stderr, "vrcam: NOT installed: the code at %08x is not the expected thunk (%08x %08x)\n",
                     g_restore_at, rd32(g_restore_at), rd32(g_restore_at + 4));
        g_mode2 = false; return;
    }
    int a = rt_add_call_hook(static_cast<u32>(TurnFn), TurnHook), b = rt_add_call_hook(g_restore_at, RestoreHook), t = 1;
    if (g_mode2) {
        // the draw's target: push {r4-r8, sb, sl, lr}; mov r4, r0
        if (rd32(static_cast<u32>(TargetFn)) != 0xE92D47F0u || rd32(static_cast<u32>(TargetFn) + 4) != 0xE1A04000u) {
            std::fprintf(stderr, "vr2: NOT installed: the code at %08x is not the draw's target function (%08x %08x): no eye, no stage 2a\n",
                         static_cast<u32>(TargetFn), rd32(static_cast<u32>(TargetFn)), rd32(static_cast<u32>(TargetFn) + 4));
            g_mode2 = false; return;
        }
        t = rt_add_call_hook(static_cast<u32>(TargetFn), TargetHook);
    }
    g_on = a && b && t;
    std::fprintf(stderr, "vrcam: %s: hooks at %08x (turn) and %08x (restore)%s; %s; frame interpolation forced off\n",
                 g_on ? "installed" : "NOT installed (hook table full)", static_cast<u32>(TurnFn), g_restore_at,
                 g_mode2 ? " and 12FC20 (eye): 3 new hook slots of 64; the frustum (494EAC) and the culling (3FB1D0) are written by screen.cpp's existing hooks" : "",
                 g_live ? "stage 2b (live head pose)" : g_mode2 ? "stage 2a" : "PWR_ALBW_VR_CAM test");
    if (!g_on) g_mode2 = false;
}
