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
//   PWR_ALBW_VR_TABLE=<height m below the head>,<distance m ahead>,<k game units per metre>   default 0.5,1.22,12 (Link 22 degrees below eye level; 0.5,0.9,12 and 0.5,0.6,12 = the earlier defaults)
// ZOOMLIVE: live zoom while playing (stage 3 only), k changed each P1 (PWR_ALBW_VR_ZOOM: default on; 0 = off, k stays VR_TABLE's and no input is taken).
//   PWR_ALBW_VR_ZOOM_CONTROL=dpad|stick   default dpad: D-pad right = closer, left = further out (in play; the D-pad's left/right then no longer walks Link). stick: the right stick
//                                    left/right (dead zone 25%, only when |x| > 2|y|); it takes the game's camera look-around to the sides away (the game gets that stick as its D-pad).
//   PWR_ALBW_VR_ZOOM_MAX=<k>         the far end (default 300); the near end is half the start value. 2 s at full deflection from the start k to the far end. R3 resets k and tilt.
//   PWR_ALBW_VR_ZOOM_TEST=<s>:<k>,...   (tests) k set to <k> at <s> seconds on the test clock (PWR_TEST_FROM_LOAD=1: from the quick load).
//   PWR_ALBW_VR_PIVOT=<game units>   the look point's distance from the game camera (the table's middle)   default 21.4
//   PWR_ALBW_VR_UP=<x>,<y>,<z>       the game world's up axis (default 0,1,0; the log says what the camera's own up row is)
//   PWR_ALBW_VR_CULL_MARGIN=<f>      the culling field is the rendered one times f (default 1.15)
//   PWR_ALBW_VR_ANCHOR=camera|target|link   (default camera = the base's way; link, target: H27, opt-in) what sets the table middle's HEIGHT (H27): camera = the game camera's eye + pivot x forward (the base's way);
//                                    target = the camera's look target (cam+0x44+12), link = Link's position (player +0x3D0); the horizontal still follows the camera
//   PWR_ALBW_VR_ANCHOR_SMOOTH=<s>    critically damped height change time (default 0.5; 0 = none); a 1 unit dead band; link: held while Link moves > 0.4 units/frame up or down
//   PWR_ALBW_VR_ANCHOR_OFFSET=<u>    added to the anchor's height (game units; default 5.0)
//   PWR_ALBW_VR_CULL_FIELD=headset|render   the culling's field: the headset's own (default, H38) or the rendered 5:3 one (the old way; the game's draws collapse with it at some head angles)
//   PWR_ALBW_CULL_TRACE=1            log each culling call for 120 frames after an area change (caller, r3's forward against P1's, the planes)
//   PWR_ALBW_VR_P1_TRACE=1           log each P1 for 600 frames after an area change (and any frame the camera eye moves > 0.5): eye, forward, middle, cam+0x44.. (9 floats), Link
// CUT1 (2026-12-22): PWR_ALBW_VR_CUTSCENE=off|table|camera (default off = the code below is as before, nothing here runs): for the game's scripted/low cameras
// (story scenes, event cameras) the fixed look-point distance (PWR_ALBW_VR_PIVOT, 21.4) puts the scene's subjects behind or above the head and the table's middle
// under the floor (research\evidence\CAMBACK1, CAMP1). Detection (CutsceneFrame): the camera's forward along the up axis > -0.90 or |target - eye| (cam+0x44 eye,
// +0x50 target) < 10; the normal room/overworld/dungeon cameras measure -0.97..-0.99 and 20.7-25 (CAMP1 a/c, run33d: all 85 non-scene P1 lines <= -0.97).
//   table:  the look point (the table's middle) is where the camera's forward line meets the floor, 8..21.4 game units from the camera; k, the head offset and the heading as before.
//   camera: the head is at the game camera's eye (d = h = 0 about it), life size at PWR_ALBW_VR_CUTSCENE_K game units per metre, the game's heading ahead; the camera's pitch is not applied.
// Both blend over ~0.5 s (30 P1) between the normal table and the scripted one; entering needs 5 frames in a row, leaving 15 frames of a normal camera.
//   PWR_ALBW_VR_CUTSCENE=off|table|camera   (default off)    PWR_ALBW_VR_CUTSCENE_K=<game units per metre, camera mode>  (default 1.0)
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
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

extern "C" int video_vr_lower(void);   // video.c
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
vr_fixed_t g_fx;                    // the fixed pose (copied once; constant afterwards, except centre_pos/centre_rot after a RECENTER1 re-centre)
std::mutex g_fx_mx;                 // RECENTER1: guards g_fx.centre_* against HudPlace (render thread) while Recentre (game thread) writes them, and g_panel
void Recentre();                    // RECENTER1, defined after HudPlace
struct { float h = 0.5f, d = 1.22f, k = 12.f, pivot = 21.4f, up[3] = {0.f, 1.f, 0.f}, cull = 1.15f; } g_t;
// ---- CUT1: scripted-camera handling (PWR_ALBW_VR_CUTSCENE) ----
enum { CsOff, CsTable, CsCamera };
struct {
    int mode = CsOff; double cam_k = 1.0;
    bool on; int enter_n, leave_n; double s;           // scripted camera now / frames in a row for / against; blend 0 (the normal table) .. 1 (the scripted one)
    double piv, d, h, k;                               // this frame's effective look-point distance, table offsets (metres) and game units per metre; Table() reads them while mode != off
    double dist_raw, floor_y, fwd_u, tgt_dist; const char* floor_src = "-"; bool have_tgt;   // for the trace
    bool have_floor_mem; double floor_mem; u32 area = 0xFFFFFFFFu;
} g_cs;
// ---- H59: the right stick tilts the view (PWR_ALBW_VR_STICK_TILT: default on in stage >= 2; 0 = off, nothing below runs and Table() is as before) ----
// E = the angle the reference head's line to the table's middle makes with the world's ground, i.e. how steeply you look onto the world: 90 = straight down (bird's eye), 0 = straight on
// (the ground edge-on, eye level). It starts at the table's own angle E0 = atan(h / d) (so nothing changes until the stick is used) and the stick moves it; the world is turned about
// the horizontal left-right axis through the table's middle by phi = E - E0 (positive = the world's up axis towards you), so the look point stays where it is.
// The game's camera matrix is written from this same Table(), so the game's culling (built about that matrix) sees the tilted view.
bool g_stick_tilt = true, g_stick_invert;
double g_view_e = -1.0, g_view_e0 = -1.0, g_tilt_phi = 0.0;   // degrees
std::atomic<int> g_tilt_reset{0};     // INPUT1: R3 (SDL thread) asks, StickTilt (game frame) resets E to E0
std::atomic<int> g_tilt_consume{0};   // 1: the right stick's up/down is the tilt's, input.c does not give it to the game
std::atomic<float> g_view_e_pub{-1.f}, g_view_e0_pub{-1.f};
// ---- ZOOMLIVE (PWR_ALBW_VR_ZOOM): g_t.k changed on the game thread; everything that uses k reads it there (Table, CutsceneFrame, SetSeparation) ----
bool g_zoom = true, g_zoom_stick;     // set up in albw_vrcam_frame (stage 3 only); g_zoom_stick: the right stick instead of the D-pad
double g_zoom_k0, g_zoom_min, g_zoom_max = 300.0;
std::atomic<int> g_zoom_take{0};      // input.c: 0 nothing, 1 the pad's D-pad left/right is the zoom's, 2 the right stick's left/right is
// ROOMWALL: where the middle of the eyes is in the world, for room_open.inc (N: the view written, a turn and a shift)
std::mutex g_room_mx; float g_room_eye[3]; bool g_room_table = false;
void RoomEyeKeep(const float N[12], bool table) {
    std::lock_guard<std::mutex> lk(g_room_mx);
    for (int c = 0; c < 3; c++) g_room_eye[c] = -(N[c] * N[3] + N[4 + c] * N[7] + N[8 + c] * N[11]);
    g_room_table = table;
}
std::mutex g_sky_mx;                  // the sky dome's map for pica.c: world' = off + s * world (s = 1, off = 0 at the start k: the draw is left alone)
float g_sky_s = 1.f, g_sky_off[3];
bool g_sky_fixed;                     // CAMERAS: the title: g_sky_off is the dome's place itself (the game moves the dome with its panning camera)
std::atomic<int> g_eye{-1}, g_layer{-1};   // the eye (0 left, 1 right, else -1; only for the world camera's layer 0) and the layer of the last 0x12FC20
std::atomic<float> g_world_cot{0.f};       // 2 near / (t - b) of the last frustum the game gave the world camera: tells its culling projections from the other cameras'
bool g_live;                        // stage 2b: a pose from the ring each P1
vr_pose_t g_pose;                   // the pose of the P1 in hand (game thread)
bool g_slider_owned;
float g_slider_used, g_slider_nat;  // the slider we wrote for the world camera, and the half separation per unit of slider the game gave last
unsigned g_wait_logged, g_split_ok, g_split_bad;
unsigned g_fr_n[2], g_fr_skip, g_cull_n, g_fr_layer[4];
std::atomic<int> g_cull_trace_left{0};   // PWR_ALBW_CULL_TRACE=1: culling calls still to be logged (240 after an area change)
bool g_cull_trace;
bool g_cull_field_headset = true;   // H38: the culling volume is the headset's field (PWR_ALBW_VR_CULL_FIELD=render: the rendered 5:3 field, as before)

// ---- H27: height anchor ----
enum { AnchorCamera, AnchorTarget, AnchorLink };
int g_anchor = AnchorCamera;   // owner's decision 2026-12-22: back to the base's way (H27's link anchor is opt-in: PWR_ALBW_VR_ANCHOR=link)
double g_anchor_smooth = 0.5, g_anchor_off = 5.0;   // 5.0: Link's y 3.0 vs the camera's look point 8.07 in the normal camera (H27 trace), so the usual height is as before
bool g_anchor_init, g_p1trace;
double g_anchor_in, g_anchor_cur, g_anchor_vel;   // dead-banded input, smoothed height, its speed (units/s)
bool g_anchor_on_now;                              // this frame's anchor height is valid
double g_anchor_h;                                 // the height to put the middle at this frame
float g_link_prev_y = NAN;
bool g_anchor_frozen;

bool Mapped(u32 a) { return a >= 0x00100000 && k_region_state(a) != 0; }
float F(u32 w) { float f; std::memcpy(&f, &w, 4); return f; }
u32 W(float f) { u32 w; std::memcpy(&w, &f, 4); return w; }
// the first 3 times, then once in 300
bool Say(unsigned n) { return n <= 3 || n % 300 == 0; }

void Skip(int why, u32 r0, u32 cam) {
    const unsigned n = ++g_skips[why];
    if (Say(n)) std::fprintf(stderr, "vrcam: skip #%u (%s) r0 %08x cam %08x\n", n, SkipName[why], r0, cam);
}

// ---- LIGHTTEST (pica_vk.c, mode B): the game's own camera's way back (row 2 of the view it made, before P1 overwrites it), turned into the view space of the frame's table view N.
// Kept per pose id: the renderer asks with the id its command list carries. ----
std::mutex g_lt_mx;
struct { u32 id; float d[3]; bool ok; } g_lt[64];
int g_lt_last = -1;
void LightDirKeep(u32 id, const float V[12], const float N[12]) {
    float d[3]; double l = 0;
    for (int i = 0; i < 3; i++) { d[i] = N[i * 4] * V[8] + N[i * 4 + 1] * V[9] + N[i * 4 + 2] * V[10]; l += static_cast<double>(d[i]) * d[i]; }
    if (!(l > 1e-9)) return;
    std::lock_guard<std::mutex> lk(g_lt_mx);
    g_lt_last = static_cast<int>(id & 63);
    g_lt[g_lt_last].id = id; g_lt[g_lt_last].ok = true;
    for (int i = 0; i < 3; i++) g_lt[g_lt_last].d[i] = static_cast<float>(d[i] / std::sqrt(l));
}

// ---- stage 2a: the table view ----
double Dot(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void Cross(const double* a, const double* b, double* o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
bool Norm(double* a) { const double l = std::sqrt(Dot(a, a)); if (!(l > 1e-9)) return false; a[0] /= l; a[1] /= l; a[2] /= l; return true; }

// ---- the notice (STORYTILT, TABLEBACK): a number in both eyes for a moment, painted by pica.frag. a: the table's distance in tenths of a metre (0: none); b: degrees ----
std::atomic<int> g_note_a{0}, g_note_b{0};
std::atomic<long long> g_note_until{0};
long long NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void Notice(int a, int b) { g_note_a.store(a); g_note_b.store(b); g_note_until.store(NowMs() + 2000); }

#include "fpv.inc"   // FPV1: first person (PWR_ALBW_FPV)
#include "views.inc"   // CAMERAS: the view selector (title, opening, story scenes)

// The game's central view V (3x4: world to view, rows = the camera's axes in the world) -> N: the same world seen from the head pose with the
// world a table model. view(game units) = k * Rh^T (x - ph), x = t0 + Q (g - g0) / k, so N = [Rh^T Q | -M g0 + k Rh^T (t0 - ph)], t0 - pc = d * F - h * Up
// (pc, Rc: the reference head that placed the table; ph, Rh: the head now; stage 2a holds them equal).
// Q turns the game world to the tracking space: game up -> up, the game camera's heading (fh) -> the head's heading (F). All in doubles.
struct TableInfo { double eye[3], fwd[3], g0[3], up_row[3], fh[3], F[3]; };
bool Table(const float V[12], float N[12], TableInfo* inf, const float head_rot[9], const float head_pos[3]) {
    const bool tv = g_tv.on;     // CAMERAS: the title's fixed view (views.inc)
    const bool fp = g_fp.view && !tv;   // FPV1: from Link's eyes: its own eye point, heading, head anchor and scale; no table offsets, no tilt
    const bool cs = g_cs.mode != CsOff && !fp && !tv;   // CUT1: with the switch off every value below is the one it always was
    const double piv = cs ? g_cs.piv : static_cast<double>(g_t.pivot);
    double Rb[3][3], tb[3], U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]};
    for (int r = 0; r < 3; r++) { for (int c = 0; c < 3; c++) Rb[r][c] = V[r * 4 + c]; tb[r] = V[r * 4 + 3]; }
    double eye[3], fwd[3], g0[3];
    for (int c = 0; c < 3; c++) { eye[c] = -(Rb[0][c] * tb[0] + Rb[1][c] * tb[1] + Rb[2][c] * tb[2]); fwd[c] = -Rb[2][c]; g0[c] = eye[c] + piv * fwd[c]; }
    if (!Norm(U)) return false;
    if (g_anchor_on_now && !tv && !(cs && g_cs.s > 0.0)) { const double dh = g_anchor_h - Dot(g0, U); for (int c = 0; c < 3; c++) g0[c] += dh * U[c]; }
    if (fp) for (int c = 0; c < 3; c++) g0[c] = g_fp.eye[c];
    double fh[3] = {fwd[0], fwd[1], fwd[2]}, dp = Dot(fh, U);
    for (int c = 0; c < 3; c++) fh[c] -= dp * U[c];
    if (!Norm(fh)) {   // looking straight along the up axis: the screen's up is the ground heading
        for (int c = 0; c < 3; c++) fh[c] = Rb[1][c];
        dp = Dot(fh, U); for (int c = 0; c < 3; c++) fh[c] -= dp * U[c];
        if (!Norm(fh)) return false;
    }
    if (fp) for (int c = 0; c < 3; c++) fh[c] = g_fp.fh[c];
    if (tv) { fh[0] = 0; fh[1] = 0; fh[2] = -1; for (int c = 0; c < 3; c++) g0[c] = g_tv.g[c]; }   // north ahead, about the fixed look point
    double rr[3]; Cross(fh, U, rr);
    double Rc[3][3], Rh[3][3];   // Rc: the reference head (the table's place and heading); Rh: the head now
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { Rc[i][j] = g_fx.centre_rot[i * 3 + j]; Rh[i][j] = head_rot[i * 3 + j]; }
    const double Upt[3] = {0, 1, 0};
    double Fh[3] = {-Rc[0][2], 0.0, -Rc[2][2]};   // the reference head's heading: its forward (-back axis) on the ground
    if (!Norm(Fh)) { Fh[0] = Rc[0][1]; Fh[1] = 0.0; Fh[2] = Rc[2][1]; if (!Norm(Fh)) { Fh[0] = 0; Fh[1] = 0; Fh[2] = -1; } }
    if (fp) for (int c = 0; c < 3; c++) Fh[c] = g_fp.head[c];
    double Rt[3]; Cross(Fh, Upt, Rt);
    double Q[3][3], M[3][3];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) Q[i][j] = Rt[i] * rr[j] + Upt[i] * U[j] + Fh[i] * fh[j];
    double tilt_phi = g_tilt_phi;
    if (cs && g_cs.mode == CsCamera) tilt_phi *= 1.0 - g_cs.s;   // CUT1: no tilt about the eye in the camera's own view
    if (fp || tv) tilt_phi = 0.0;
    if (tilt_phi != 0.0) {   // H59: turn the world about Rt (the head's right, through the table's middle) by phi: up -> cos(phi) up - sin(phi) heading, i.e. towards the head
        const double a = tilt_phi * 0.017453292519943295, co = std::cos(a), si = std::sin(a);
        const double K[3][3] = {{0, -Rt[2], Rt[1]}, {Rt[2], 0, -Rt[0]}, {-Rt[1], Rt[0], 0}};
        double R[3][3], Q2[3][3];
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) R[i][j] = (i == j ? co : 0.0) + si * K[i][j] + (1.0 - co) * Rt[i] * Rt[j];
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) Q2[i][j] = R[i][0] * Q[0][j] + R[i][1] * Q[1][j] + R[i][2] * Q[2][j];
        std::memcpy(Q, Q2, sizeof Q);
    }
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) M[i][j] = Rh[0][i] * Q[0][j] + Rh[1][i] * Q[1][j] + Rh[2][i] * Q[2][j];
    // w: the table's middle seen from the head now = (d ahead, h below the REFERENCE head) minus how far the head has moved from there
    double w[3]; for (int i = 0; i < 3; i++) w[i] = (tv ? g_tv.d : cs ? g_cs.d : static_cast<double>(g_t.d)) * Fh[i] - (tv ? g_tv.h : cs ? g_cs.h : static_cast<double>(g_t.h)) * Upt[i] - (static_cast<double>(head_pos[i]) - g_fx.centre_pos[i]);
    if (fp) for (int i = 0; i < 3; i++) w[i] = g_fp.anchor[i] - static_cast<double>(head_pos[i]);
    const double k_now = tv ? g_tv.k : fp ? g_fp.k : cs ? g_cs.k : static_cast<double>(g_t.k);
    for (int i = 0; i < 3; i++) {
        N[i * 4 + 0] = static_cast<float>(M[i][0]); N[i * 4 + 1] = static_cast<float>(M[i][1]); N[i * 4 + 2] = static_cast<float>(M[i][2]);
        N[i * 4 + 3] = static_cast<float>(-(M[i][0] * g0[0] + M[i][1] * g0[1] + M[i][2] * g0[2]) + k_now * (Rh[0][i] * w[0] + Rh[1][i] * w[1] + Rh[2][i] * w[2]));
    }
    if (fp) {   // FPV1: the sky's dome is left as the game draws it
        std::lock_guard<std::mutex> lk(g_sky_mx);
        g_sky_s = 1.f; g_sky_fixed = false; for (int c = 0; c < 3; c++) g_sky_off[c] = 0.f;
    } else if (tv) {   // CAMERAS: a still sky about the look point, as large against the view as at the table's start
        const double k0 = g_zoom_k0 > 0.0 ? g_zoom_k0 : static_cast<double>(g_t.k);
        std::lock_guard<std::mutex> lk(g_sky_mx);
        g_sky_s = static_cast<float>(std::fmin(12.0, g_tv.k / k0)); g_sky_fixed = true;
        g_sky_off[0] = static_cast<float>(g0[0]); g_sky_off[1] = 0.f; g_sky_off[2] = static_cast<float>(g0[2]);
    } else if (g_zoom && g_zoom_k0 > 0.0) {
        // ZOOMLIVE: the game's sky is a dome (radius 185) standing in the world; zoomed out the head is outside it. It is scaled by s = k / k0 about the look point, which gives the eyes
        // the very directions they had at the start k. s is held at 12 so the dome stays inside the far plane (5000); the rest is made up by moving it with the head (Qw: world units per k).
        const double k = cs ? g_cs.k : static_cast<double>(g_t.k), s = std::fmin(12.0, k / g_zoom_k0);
        double e[3], qw[3];
        for (int i = 0; i < 3; i++) e[i] = Rh[0][i] * w[0] + Rh[1][i] * w[1] + Rh[2][i] * w[2];
        for (int c = 0; c < 3; c++) qw[c] = M[0][c] * e[0] + M[1][c] * e[1] + M[2][c] * e[2];
        std::lock_guard<std::mutex> lk(g_sky_mx);
        g_sky_fixed = false;
        g_sky_s = std::fabs(k / g_zoom_k0 - 1.0) < 1e-4 ? 1.f : static_cast<float>(s);
        for (int c = 0; c < 3; c++) g_sky_off[c] = g_sky_s == 1.f ? 0.f : static_cast<float>(g0[c] * (1.0 - s) - qw[c] * (k - s * g_zoom_k0));
    } else {   // (the zoom off: nothing of another view's sky stays)
        std::lock_guard<std::mutex> lk(g_sky_mx);
        g_sky_s = 1.f; g_sky_fixed = false; for (int c = 0; c < 3; c++) g_sky_off[c] = 0.f;
    }
    if (inf) { for (int c = 0; c < 3; c++) { inf->eye[c] = eye[c]; inf->fwd[c] = fwd[c]; inf->g0[c] = g0[c]; inf->up_row[c] = Rb[1][c]; inf->fh[c] = fh[c]; inf->F[c] = Fh[c]; } }
    return true;
}

// The separation: the game's split puts the eyes +-p[0x17] apart along the central view's right axis (cam+0x7F4 after the split), p[0x17] = slider * c,
// c from the camera's parameters. c is taken from the last frame's split (p[0x17] over the slider we had written), and the slider for this frame
// is the half IPD in game units over c.
void SetSeparation(u32 cam, float kk) {   // kk: the game units a metre of this frame's view
    float half = Mapped(cam + SplitParams + HalfSep) ? F(rd32(cam + SplitParams + HalfSep)) : 0.f;
    if (g_slider_used > 0.f && half > 1e-6f && std::isfinite(half)) { g_slider_nat = half / g_slider_used; g_split_ok++; }
    else if (g_slider_used > 0.f) g_split_bad++;
    const float want = 0.5f * g_fx.ipd * kk;   // game units from the middle to each eye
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
                     half, g_slider_used, g_slider_nat, g_split_ok, g_split_bad, want, g_fx.ipd * 1000.f, kk, slider);
    g_slider_used = slider; g_slider_owned = true;
}


// Link's place (player data +0x10 -> +0x3D0); false until the game has one
bool LinkPos(float p[3]) {
    if (!Mapped(0x70FB60)) return false;
    const u32 pd = rd32(0x70FB60);
    if (!Mapped(pd + 0x14)) return false;
    const u32 l = rd32(pd + 0x10);
    if (!l || !Mapped(l + 0x3D0) || !Mapped(l + 0x3D0 + 12)) return false;
    for (int i = 0; i < 3; i++) { p[i] = F(rd32(l + 0x3D0 + 4 * i)); if (!std::isfinite(p[i]) || std::fabs(p[i]) >= 999.f) return false; }   // 1000 x3 is the game's "not placed yet"
    
    return true;
}

// CUT1: once per P1 (before AnchorFrame, only when PWR_ALBW_VR_CUTSCENE is table or camera): detect a scripted camera, set this frame's effective table values (g_cs)
void CutsceneFrame(u32 cam, const float V[12]) {
    double U[3] = {g_t.up[0], g_t.up[1], g_t.up[2]};
    Norm(U);
    double eye[3], fwd[3];
    for (int c = 0; c < 3; c++) { eye[c] = -(V[0*4+c] * V[3] + V[1*4+c] * V[7] + V[2*4+c] * V[11]); fwd[c] = -V[2*4+c]; }
    const double eyeU = Dot(eye, U), fwdU = Dot(fwd, U);
    float t[9] = {0}; const bool have_t = Mapped(cam + 0x44) && Mapped(cam + 0x44 + 36);
    if (have_t) for (int i = 0; i < 9; i++) t[i] = F(rd32(cam + 0x44 + 4 * i));
    double tgt[3] = {t[3], t[4], t[5]}, tdist = 0.0;
    bool tok = have_t;
    for (int i = 0; i < 3 && tok; i++) if (!std::isfinite(tgt[i])) tok = false;
    if (tok) tdist = std::sqrt((tgt[0]-eye[0])*(tgt[0]-eye[0]) + (tgt[1]-eye[1])*(tgt[1]-eye[1]) + (tgt[2]-eye[2])*(tgt[2]-eye[2]));
    u32 area = 0xFFFFFFFEu;
    if (Mapped(0x709DF8)) { const u32 sm = rd32(0x709DF8); if (Mapped(sm + 0x20)) area = (rd32(sm + 0x18) & 0xFF) << 24 | (rd32(sm + 0x1C) & 0xFFFFFF); }
    if (area != g_cs.area) { g_cs.area = area; g_cs.have_floor_mem = false; }   // the remembered floor belongs to the area it was seen in
    // the scripted/low camera: shallow forward, or a target that is only a direction point (2.00 along the look in Demo2)
    const bool raw = fwdU > -0.90 || (tok && tdist < 10.0);
    const bool normal = fwdU < -0.95 && (!tok || tdist > 15.0);   // hysteresis: leaving needs a clearly normal camera
    if (!g_cs.on) { g_cs.enter_n = raw ? g_cs.enter_n + 1 : 0; g_cs.leave_n = 0; }
    else { g_cs.leave_n = normal ? g_cs.leave_n + 1 : 0; g_cs.enter_n = 0; }
    if (!g_cs.on && g_cs.enter_n >= 5) {
        g_cs.on = true; g_cs.enter_n = 0;
        std::fprintf(stderr, "vr cutscene: %s on (camera forward y %.3f, |target-eye| %.2f)\n", g_cs.mode == CsTable ? "table" : "camera", fwdU, tok ? tdist : -1.0);
    } else if (g_cs.on && g_cs.leave_n >= 15) {
        g_cs.on = false; g_cs.leave_n = 0;
        std::fprintf(stderr, "vr cutscene: %s off (camera forward y %.3f, |target-eye| %.2f)\n", g_cs.mode == CsTable ? "table" : "camera", fwdU, tok ? tdist : -1.0);
    }
    // the floor: what the last normal camera of this area looked at (target y - 1.5: CAMP1), else Link's place if the game has put him near the camera, else 0
    if (!g_cs.on && g_cs.s <= 0.0 && tok && tdist > 15.0) { g_cs.floor_mem = Dot(tgt, U) - 1.5; g_cs.have_floor_mem = true; }
    double floor_y = 0.0; const char* src = "0";
    float lk[3];
    if (g_cs.have_floor_mem) { floor_y = g_cs.floor_mem; src = "last normal camera"; }
    else if (LinkPos(lk) && (lk[0] != 0.f || lk[1] != 0.f || lk[2] != 0.f)) {
        const double dx = lk[0]-eye[0], dy = lk[1]-eye[1], dz = lk[2]-eye[2];
        if (dx*dx + dy*dy + dz*dz < 60.0*60.0) { floor_y = lk[0]*U[0] + lk[1]*U[1] + lk[2]*U[2]; src = "Link"; }
    }
    // where the forward line meets the floor, 8..21.4 units from the camera (12 if it never does: level or rising camera, eye under the floor)
    double dist = 12.0;
    if (fwdU < -0.02 && eyeU > floor_y) dist = (eyeU - floor_y) / -fwdU;
    dist = std::fmax(8.0, std::fmin(21.4, dist));
    g_cs.dist_raw = dist; g_cs.floor_y = floor_y; g_cs.floor_src = src; g_cs.fwd_u = fwdU; g_cs.tgt_dist = tok ? tdist : -1.0; g_cs.have_tgt = tok;
    // blend 0 .. 1 over ~30 frames
    g_cs.s += g_cs.on ? 1.0 / 30.0 : -1.0 / 30.0;
    g_cs.s = std::fmax(0.0, std::fmin(1.0, g_cs.s));
    const double s = g_cs.s, kn = g_t.k;
    g_cs.d = g_t.d; g_cs.h = g_t.h; g_cs.k = kn; g_cs.piv = g_t.pivot;
    if (g_cs.mode == CsTable) {
        g_cs.piv = g_t.pivot * (1.0 - s) + dist * s;
    } else {   // camera: the look point slides to the eye, the table offsets go to 0, game units per metre go from the table's to life size
        g_cs.piv = g_t.pivot * (1.0 - s);
        g_cs.d = g_t.d * (1.0 - s); g_cs.h = g_t.h * (1.0 - s);
        g_cs.k = std::exp(std::log(kn) * (1.0 - s) + std::log(g_cs.cam_k) * s);
    }
    if (g_p1trace && (g_cs.on || s > 0.0)) {
        double fh[3] = {fwd[0], fwd[1], fwd[2]}; const double dp = Dot(fh, U); for (int c = 0; c < 3; c++) fh[c] -= dp * U[c];
        const bool fo = Norm(fh);
        double g0[3], head[3];
        for (int c = 0; c < 3; c++) { g0[c] = eye[c] + g_cs.piv * fwd[c]; head[c] = g0[c] - (fo ? g_cs.d * g_cs.k * fh[c] : 0.0) + g_cs.h * g_cs.k * U[c]; }   // the head's place in game units (reference head, no head motion)
        std::fprintf(stderr, "vr-cs: mode %s on %d s %.2f fwdY %.3f |t-e| %.2f floor %.2f (%s) dist %.2f -> middle %.3f %.3f %.3f head %.3f %.3f %.3f k %.3f eye %.3f %.3f %.3f\n",
                     g_cs.mode == CsTable ? "table" : "camera", g_cs.on ? 1 : 0, s, fwdU, tok ? tdist : -1.0, floor_y, src, dist, g0[0], g0[1], g0[2], head[0], head[1], head[2], g_cs.k, eye[0], eye[1], eye[2]);
    }
}

// once per P1: pick this frame's anchor height (g_anchor_on_now/g_anchor_h) and write the trace
void AnchorFrame(u32 cam, const float V[12]) {
    double up[3] = {g_t.up[0], g_t.up[1], g_t.up[2]};
    Norm(up);
    double eye[3], fwd[3];
    for (int c = 0; c < 3; c++) { eye[c] = -(V[0*4+c] * V[3] + V[1*4+c] * V[7] + V[2*4+c] * V[11]); fwd[c] = -V[2*4+c]; }
    double g0[3]; for (int c = 0; c < 3; c++) g0[c] = eye[c] + g_t.pivot * fwd[c];
    float tgt[9] = {0}; bool have_t = Mapped(cam + 0x44) && Mapped(cam + 0x44 + 36);
    if (have_t) for (int i = 0; i < 9; i++) tgt[i] = F(rd32(cam + 0x44 + 4 * i));
    float lk[3] = {0, 0, 0}; const bool have_l = LinkPos(lk);
    // area change and the trace
    static u32 last_area = 0xFFFFFFFFu; static int trace_left; static double last_eye[3]; static bool have_eye; static unsigned frame;
    frame++;
    u32 area = 0xFFFFFFFEu;
    if (Mapped(0x709DF8)) { const u32 sm = rd32(0x709DF8); if (Mapped(sm + 0x20)) area = (rd32(sm + 0x18) & 0xFF) << 24 | (rd32(sm + 0x1C) & 0xFFFFFF); }
    const bool changed = area != last_area && last_area != 0xFFFFFFFFu;
    last_area = area;
    if (changed && g_cull_trace) g_cull_trace_left.store(240, std::memory_order_relaxed);
    if (changed && g_p1trace) { trace_left = 600; std::fprintf(stderr, "vr-trace: area change at P1 frame %u: area word %08x\n", frame, area); }
    const double mv = have_eye ? std::sqrt((eye[0]-last_eye[0])*(eye[0]-last_eye[0]) + (eye[1]-last_eye[1])*(eye[1]-last_eye[1]) + (eye[2]-last_eye[2])*(eye[2]-last_eye[2])) : 0.0;
    // the anchor
    g_anchor_on_now = false;
    if (g_anchor != AnchorCamera) {
        bool ok = false; double in = 0;
        if (g_anchor == AnchorTarget && have_t && std::isfinite(tgt[0]) && std::isfinite(tgt[4])) {
            in = tgt[3]*up[0] + tgt[4]*up[1] + tgt[5]*up[2]; ok = true;   // cam+0x44+12: the look target
        } else if (g_anchor == AnchorLink && have_l) {
            in = lk[0]*up[0] + lk[1]*up[1] + lk[2]*up[2]; ok = true;
            const float y = lk[0]*(float)up[0] + lk[1]*(float)up[1] + lk[2]*(float)up[2];
            g_anchor_frozen = std::isfinite(g_link_prev_y) && std::fabs(y - g_link_prev_y) > 0.4f;
            g_link_prev_y = y;
        }
        if (ok) {
            in += g_anchor_off;
            if (!g_anchor_init) { g_anchor_in = g_anchor_cur = in; g_anchor_vel = 0; g_anchor_init = true; }
            else {
                if (!g_anchor_frozen && std::fabs(in - g_anchor_in) > 1.0) g_anchor_in = in;   // dead band
                const double dt = 1.0 / 60.0;
                if (g_anchor_smooth <= 1e-4) { g_anchor_cur = g_anchor_in; g_anchor_vel = 0; }
                else {   // critically damped spring (semi-implicit, w = 2/T)
                    const double w = 2.0 / g_anchor_smooth, x = g_anchor_cur - g_anchor_in;
                    g_anchor_vel += (-w * w * x - 2.0 * w * g_anchor_vel) * dt;
                    g_anchor_cur += g_anchor_vel * dt;
                }
            }
            g_anchor_h = g_anchor_cur; g_anchor_on_now = true;
        }
    }
    if (g_p1trace && (trace_left > 0 || mv > 0.5)) {
        if (trace_left > 0) trace_left--;
        const double gh = (g0[0]*up[0]+g0[1]*up[1]+g0[2]*up[2]);
        std::fprintf(stderr, "vr-trace: f %u eye %.3f %.3f %.3f fwd %.3f %.3f %.3f g0 %.3f %.3f %.3f (h %.3f) cam44 %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f link %s%.3f %.3f %.3f anchor %s h %.3f%s\n",
                     frame, eye[0], eye[1], eye[2], fwd[0], fwd[1], fwd[2], g0[0], g0[1], g0[2], gh, tgt[0], tgt[1], tgt[2], tgt[3], tgt[4], tgt[5], tgt[6], tgt[7], tgt[8],
                     have_l ? "" : "(none) ", lk[0], lk[1], lk[2], g_anchor == AnchorCamera ? "camera" : g_anchor == AnchorTarget ? "target" : "link",
                     g_anchor_on_now ? g_anchor_h : gh, g_anchor_frozen ? " frozen" : "");
    }
    last_eye[0] = eye[0]; last_eye[1] = eye[1]; last_eye[2] = eye[2]; have_eye = true;
}

extern "C" int albw_pointer_stick(void);
extern "C" int albw_menu_page(void);   // menu_panel.cpp
std::atomic<bool> g_scene_now{false};
extern "C" void input_sticks(int* lx, int* ly, int* rx, int* ry);
extern "C" int albw_overlay_visible(void);
extern "C" int input_pad_dpad_x(void);
extern "C" void input_pad_recount(void);
extern "C" int albw_play_sticks(void);
extern "C" double albw_test_clock(double t0);
// ZOOMLIVE: once per P1, before the table view is built. reset: R3 was pressed. Returns true while the right stick's sideways push is zooming (the tilt then stays)
bool ZoomFrame(bool reset) {
    static std::chrono::steady_clock::time_point last{}, last_log{}; static bool have; static double logged = -1.0;
    const auto now = std::chrono::steady_clock::now();
    double dt = have ? std::chrono::duration<double>(now - last).count() : 0.0; last = now; have = true;
    if (!(dt >= 0.0)) dt = 0.0; if (dt > 0.1) dt = 0.1;
    if (logged < 0.0) {
        g_zoom_k0 = g_t.k; g_zoom_min = 0.5 * g_zoom_k0;
        if (g_zoom_max < g_zoom_k0 * 2.0) g_zoom_max = g_zoom_k0 * 2.0;
        logged = g_zoom_k0;
        std::fprintf(stderr, "vr zoom: on (PWR_ALBW_VR_ZOOM=0: off): %s, k %.2f at start, %.2f (closest) .. %.1f (furthest) game units per metre, R3 = reset\n",
                     g_zoom_stick ? "the right stick left/right (right = closer)" : "D-pad left/right (right = closer)", g_zoom_k0, g_zoom_min, g_zoom_max);
    }
    if (reset) {
        g_t.k = static_cast<float>(g_zoom_k0); logged = g_zoom_k0;
        std::fprintf(stderr, "vr zoom: reset by R3 to k %.2f\n", g_zoom_k0);
    }
    // DPADMENU: in a menu of the game's the D-pad is the menu's, not the zoom's: the game is frozen (its Pause menu: the freeze's kind, as in menu_panel.cpp), or the
    // screen isn't play's (title, files, a dialog's dimmed lower screen). The story scenes keep the zoom unless frozen. PWR_ALBW_VR_ZOOM_MENUS=1: the zoom there too, as before
    static const bool in_menus = [] { const char* e = std::getenv("PWR_ALBW_VR_ZOOM_MENUS"); return e && e[0] == '1'; }();
    const char* menu = nullptr;
    if (!in_menus) {
        const uint32_t m = rd32(0x00712468u);
        const int kind = Mapped(m) ? static_cast<int>(static_cast<int8_t>(rd8(m + 0x22u))) : 0;
        menu = kind != 0 ? "the game is paused" : !albw_play_sticks() && !g_scene_now.load(std::memory_order_relaxed) ? "a menu or a dialog is up" : nullptr;
    }
    const bool in_play = albw_pointer_stick() == 0 && !albw_overlay_visible() && !menu;
    if (const int take = in_play ? (g_zoom_stick ? 2 : 1) : 0; g_zoom_take.exchange(take, std::memory_order_relaxed) != take) {
        input_pad_recount();   // (a held D-pad changes hands)
        std::fprintf(stderr, "vr zoom: D-pad left/right is %s%s%s\n", take ? "the zoom's" : "the game's: ", take ? "" : menu ? menu : "our own panel or settings are up", "");
    }
    double v = 0.0;   // +1 = closer
    bool sideways = false;
    if (g_zoom_stick) {
        int lx = 0, ly = 0, rx = 0, ry = 0; input_sticks(&lx, &ly, &rx, &ry);
        const double x = rx / 32768.0, y = ry / 32768.0, ax = std::fabs(x);
        sideways = ax > 0.25 && ax > 2.0 * std::fabs(y);
        if (sideways) v = (x < 0 ? -1.0 : 1.0) * std::fmin(1.0, (ax - 0.25) / 0.7);
    } else v = input_pad_dpad_x();
    if (!in_play) v = 0.0;
    if (v != 0.0) {
        const double rate = std::log(g_zoom_max / g_zoom_k0) / 2.0;   // the speed is in proportion to k: 2 s from the start value to the far end
        g_t.k = static_cast<float>(std::fmax(g_zoom_min, std::fmin(g_zoom_max, g_t.k * std::exp(-v * rate * dt))));
    }
    {   // PWR_ALBW_VR_ZOOM_TEST
        static const char* script = std::getenv("PWR_ALBW_VR_ZOOM_TEST");
        static double at = -1.0;
        if (script && *script) {
            const double t = albw_test_clock(0.0);
            char* end; const double when = std::strtod(script, &end);
            if (end == script || *end != ':') script = nullptr;
            else if (t >= 0.0 && t >= when && when > at) {
                const double k = std::strtod(end + 1, &end); at = when;
                if (k > 0.1) g_t.k = static_cast<float>(std::fmax(g_zoom_min, std::fmin(g_zoom_max, k)));
                script = *end == ',' ? end + 1 : nullptr;
            }
        }
    }
    // the end of a zoom: the control let go (and, at the most every 2 s, while it is still held)
    if (std::fabs(g_t.k - logged) > 0.005 && (v == 0.0 || std::chrono::duration<double>(now - last_log).count() > 2.0)) {
        std::fprintf(stderr, "vr zoom: k %.2f%s\n", g_t.k, v == 0.0 ? "" : " (still zooming)"); logged = g_t.k; last_log = now;
    }
    return sideways && in_play;
}

// ---- TABLEBACK: the table nearer / further while playing: View held + the right stick up / down (video.c hands the stick here, the game and the tilt do not get it) ----
//   PWR_ALBW_VR_TABLE_SLIDE=0   off (the distance stays PWR_ALBW_VR_TABLE's and View + stick is as before)
//   PWR_ALBW_VR_TABLE_TEST=<s>:<d>,...   a test: the distance set at those times
// 0.5 to 1.8 m, height unchanged; R3 = the start's distance. The stick tilt's own angle follows, the world itself does not turn.
bool g_table_slide = true;
std::atomic<int> g_table_take{0}, g_table_ry{0};
void TableSlideFrame(bool reset) {
    static std::chrono::steady_clock::time_point last{}; static bool have; static double d0 = -1.0, logged;
    const auto now = std::chrono::steady_clock::now();
    double dt = have ? std::chrono::duration<double>(now - last).count() : 0.0; last = now; have = true;
    if (!(dt >= 0.0)) dt = 0.0; if (dt > 0.1) dt = 0.1;
    if (d0 < 0.0) {
        d0 = logged = g_t.d;
        std::fprintf(stderr, "vr table: Select + right stick up / down slides the table further / nearer, %.2f to %.2f m (now %.2f m ahead, %.2f m below: %.1f deg below eye level); R3 = reset (PWR_ALBW_VR_TABLE_SLIDE=0: off)\n",
                     std::fmin(0.5, d0), std::fmax(1.8, d0), d0, g_t.h, std::atan2(static_cast<double>(g_t.h), d0) * 57.29577951308232);
    }
    const auto angle = [] { return std::atan2(static_cast<double>(g_t.h), static_cast<double>(g_t.d)) * 57.29577951308232; };
    const auto note = [&] { Notice(static_cast<int>(std::lround(g_t.d * 10.0)), static_cast<int>(std::lround(angle()))); };
    if (reset && std::fabs(g_t.d - d0) > 0.001) {
        g_t.d = static_cast<float>(d0); logged = d0; note();
        std::fprintf(stderr, "vr table: reset by R3 to %.2f m ahead, %.1f deg below eye level\n", g_t.d, angle());
    }
    double v = g_table_ry.load() / 32768.0; const double av = std::fabs(v);
    v = av < 0.2 ? 0.0 : (v < 0 ? -1.0 : 1.0) * (av - 0.2) / 0.8;
    if (v != 0.0) { g_t.d = static_cast<float>(std::fmax(std::fmin(0.5, d0), std::fmin(std::fmax(1.8, d0), g_t.d + v * 0.6 * dt))); note(); }
    {
        static const char* script = std::getenv("PWR_ALBW_VR_TABLE_TEST");
        static double at = -1.0;
        if (script && *script) {
            const double t = albw_test_clock(0.0);
            char* end; const double when = std::strtod(script, &end);
            if (end == script || *end != ':') script = nullptr;
            else if (t >= 0.0 && t >= when && when > at) {
                const double d = std::strtod(end + 1, &end); at = when;
                if (d > 0.1 && d < 10) { g_t.d = static_cast<float>(d); note(); }
                script = *end == ',' ? end + 1 : nullptr;
            }
        }
    }
    if (v == 0.0 && std::fabs(g_t.d - logged) > 0.005) {   // let go
        logged = g_t.d;
        std::fprintf(stderr, "vr table: %.2f m ahead, %.1f deg below eye level (to keep it: PWR_ALBW_VR_TABLE=%.2f,%.2f,%g)\n", g_t.d, angle(), g_t.h, g_t.d, g_zoom_k0 > 0.0 ? g_zoom_k0 : static_cast<double>(g_t.k));
    }
}

// H59: once per P1 (game frame): the right stick's up/down moves E (30 deg/s at full deflection past a 20% dead zone; up = towards straight on, PWR_ALBW_VR_STICK_TILT_INVERT=1: the other way)
void StickTilt(bool reset, bool zooming) {
    static std::chrono::steady_clock::time_point last{}, last_log{}; static bool have, pending; static double logged = -1.0;
    const auto now = std::chrono::steady_clock::now();
    double dt = have ? std::chrono::duration<double>(now - last).count() : 0.0; last = now; have = true;
    if (!(dt >= 0.0)) dt = 0.0; if (dt > 0.1) dt = 0.1;
    static bool init;
    if (init) {   // TABLEBACK: the table's own angle follows its distance; the world's tilt (phi) stays
        const double e0 = std::atan2(static_cast<double>(g_t.h), static_cast<double>(g_t.d)) * 57.29577951308232;
        if (std::fabs(e0 - g_view_e0) > 1e-6) { g_view_e0 = e0; g_view_e = e0 + g_tilt_phi; g_view_e_pub.store(static_cast<float>(g_view_e)); g_view_e0_pub.store(static_cast<float>(e0)); logged = g_view_e; }
    }
    if (!init) {
        init = true;
        g_view_e0 = g_view_e = std::atan2(static_cast<double>(g_t.h), static_cast<double>(g_t.d)) * 57.29577951308232;
        g_view_e_pub.store(static_cast<float>(g_view_e)); g_view_e0_pub.store(static_cast<float>(g_view_e0));
        std::fprintf(stderr, "vr view tilt: on (PWR_ALBW_VR_STICK_TILT=0: off): the right stick up/down tilts the view between 90 deg (straight down) and 0 deg (straight on), 30 deg/s, R3 = reset to the start; it starts at %.1f deg (the table's own); the stick's up/down is not given to the game while it is on (menus with the pointer excepted)\n", g_view_e0);
    }
    if (reset) {   // INPUT1: R3
        g_view_e = g_view_e0; g_tilt_phi = 0.0; g_view_e_pub.store(static_cast<float>(g_view_e)); pending = false; logged = g_view_e;
        std::fprintf(stderr, "vr view tilt: reset by R3 to %.1f deg\n", g_view_e0);
    }
    int lx = 0, ly = 0, rx = 0, ry = 0; input_sticks(&lx, &ly, &rx, &ry);
    const bool consume = albw_pointer_stick() == 0;
    g_tilt_consume.store(consume ? 1 : 0, std::memory_order_relaxed);
    double v = ry / 32768.0; const double av = std::fabs(v);
    v = av < 0.2 ? 0.0 : (v < 0 ? -1.0 : 1.0) * (av - 0.2) / 0.8;
    if (g_stick_invert) v = -v;
    if (zooming) v = 0.0;   // ZOOMLIVE: a clearly sideways push zooms and does not tilt
    if (consume && v != 0.0) {
        const double lo = std::fmin(0.0, g_view_e), hi = std::fmax(90.0, g_view_e);   // (a table slid after a full tilt may stand past an end: no jump)
        g_view_e = std::fmax(lo, std::fmin(hi, g_view_e - v * 30.0 * dt));
        g_tilt_phi = g_view_e - g_view_e0;
        g_view_e_pub.store(static_cast<float>(g_view_e));
        pending = true;
    }
    const double since = std::chrono::duration<double>(now - last_log).count();
    if (pending && std::fabs(g_view_e - logged) > 0.05 && (since > 0.5 || (v == 0.0 && since > 0.2))) {
        std::fprintf(stderr, "vr view tilt: %.1f deg (right stick)\n", g_view_e); logged = g_view_e; last_log = now; if (v == 0.0) pending = false;
    }
}

#include "intro.inc"   // INTRO1: the title's Triforce intro (PWR_ALBW_VR_INTRO)

#include "merge.inc"   // MERGE2: the table while Link is in a wall (PWR_ALBW_VR_MERGE)
// MERGE1: PWR_ALBW_MERGE_LOG=1: Link's wall merging, its camera and the table made of it: each change of state, and four times a second; 2: every frame while he is
// a painting, goes in or comes out, and a second after
void MergeLog(u32 cam, const TableInfo& ti, const float N[12], View v) {
    static const int on = [] { const char* e = std::getenv("PWR_ALBW_MERGE_LOG"); return e ? std::atoi(e) : 0; }();
    if (!on) return;
    const u32 l = FpvLink(), pd = Rd(0x70FB60), wk = l ? Rd(l + 0x5F4) : 0, act = pd ? Rd(pd + 0x14) : 0, en = pd ? Rd(pd + 0x28) : 0;
    if (!l || !Mapped(wk) || !Mapped(wk + 0x3BB0) || !Mapped(act)) return;
    const int mode = rd8(wk + 0x3BAE), attr = static_cast<int>(rd32(wk + 0x3BAC) & 0xFFFF), id = static_cast<int16_t>(rd32(act + 0x40) >> 16);
    static int lm = -1, li = -99; static unsigned n; n++;
    static int after; if ((id >= 0x67 && id <= 0x6A) || FpvPainted(l) || mode) after = 60; else if (after) after--;
    if (mode == lm && id == li && n % 15 && !(on == 2 && after)) return;
    float p[3]; for (int i = 0; i < 3; i++) p[i] = F(rd32(l + 0x3D0 + 4 * i));
    const double tx = F(Rd(cam + 0x50)) - ti.eye[0], ty = F(Rd(cam + 0x54)) - ti.eye[1], tz = F(Rd(cam + 0x58)) - ti.eye[2], R = 57.29577951308232;
    double q[3]; for (int r = 0; r < 3; r++) q[r] = N[r*4] * p[0] + N[r*4+1] * (p[1] + 0.85) + N[r*4+2] * p[2] + N[r*4+3];   // Link's middle seen from the head
    const u32 cl = Rd(Rd(Rd(0x708998) + 0x18) + 0x1C8), ac = cl ? Rd(cl + 0xE34) : 0;
    std::fprintf(stderr, "merge: %.2f %s mode %d act %02x painted %d/%d attr %04x energy %.0f link %.2f %.2f %.2f n %.2f %.2f %.2f | cam eye %.2f %.2f %.2f pitch %.1f yaw %.1f |t-e| %.2f tan %.3f %.3f kind %06x +22a %d fov %.1f | mid %.2f %.2f %.2f | link in head x %.1f y %.1f deg, %.2f m (%.3f %.3f %.3f) | view %s steady %.2f turn %d\n",
                 albw_test_clock(0.0), mode != lm || id != li ? "*" : " ", mode, id & 0xFFFF, rd8(l + 0x6BC), FpvPainted(l) ? 1 : 0, attr, en && Mapped(en + 0x3F73) ? F(rd32(en + 0x3F70)) : -1.f, p[0], p[1], p[2],
                 F(Rd(l + 0x5B4)), F(Rd(l + 0x5B8)), F(Rd(l + 0x5BC)), ti.eye[0], ti.eye[1], ti.eye[2], std::asin(ti.fwd[1]) * R, std::atan2(ti.fh[0], -ti.fh[2]) * R, std::sqrt(tx * tx + ty * ty + tz * tz),
                 F(Rd(cam + SplitParams + 8)), F(Rd(cam + SplitParams + 12)), ac ? Rd(ac) : 0, ac ? rd8(ac + 0x22A) : 0, ac ? F(Rd(ac + 0x2C)) : 0.f, ti.g0[0], ti.g0[1], ti.g0[2],
                 std::atan2(q[0], -q[2]) * R, std::atan2(q[1], -q[2]) * R, std::sqrt(q[0]*q[0] + q[1]*q[1] + q[2]*q[2]) / g_t.k,
                 q[0] / g_t.k, q[1] / g_t.k, q[2] / g_t.k, ViewName[v], g_ms.w, g_ms.quad * 90);
    lm = mode; li = id;
}

void TurnHook(CPU* c) {
    const u32 tr = Mapped(static_cast<u32>(TaskRenderPtr)) ? rd32(static_cast<u32>(TaskRenderPtr)) : 0;
    if (!Mapped(tr + CamSlot)) { Skip(0, c->r[0], 0); return; }
    const u32 cam = rd32(tr + CamSlot);
    if (cam && c->r[0] != cam && IntroTurn(c->r[0], tr)) return;   // INTRO1: the title's Triforce has a camera of its own (layer 1)
    if (!cam || c->r[0] != cam) { Skip(cam ? 1 : 0, c->r[0], cam); return; }
    if (g_mode2 && !g_vr2_ready.load(std::memory_order_acquire)) {   // stage 2a: until the fixed pose exists the game is as it is
        if (!vr_xr_fixed(&g_fx)) { if (++g_wait_logged == 1) std::fprintf(stderr, "vr2: waiting for the fixed head pose (the game draws as in stage 1 until it exists)\n"); return; }
        g_vr2_ready.store(true, std::memory_order_release);
        std::fprintf(stderr, "vr2: the fixed head pose is held (waited %u P1 calls): the table view, the headset's fields of view and the IPD separation are live\n", g_wait_logged);
    }
    if (g_live) Recentre();   // RECENTER1: if the runtime re-centred the space, the table and the HUD are placed again (before this frame's pose is taken)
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
    bool reset = g_mode2 && g_tilt_reset.exchange(0) != 0;   // R3: tilt and zoom
    // CAMERAS: who owns this frame's view
    const bool title = g_mode2 && TitleFrame();
    const bool opening = g_mode2 && !title && OpeningFrame(cam, V);
    bool story = g_mode2 && !title && !opening && StoryFrame(cam, V);
    if (title || opening) { g_st.on = false; g_st.why = ""; g_story_on.store(false); }
    if (story && reset) { g_st.dismissed = true; g_st.on = story = reset = false; g_st.why = "R3"; g_story_on.store(false); }   // R3 in a scene: the table view till it ends (and nothing else: zoom and tilt stay)
    const bool scene = title || opening || story;
    g_scene_now.store(scene, std::memory_order_relaxed);
    if (scene) MergeReset();   // MERGE2: nothing is held across a story scene or the title
    if (scene) reset = false;   // the player's table (zoom, tilt) is not touched while another view has the frame
    g_fpv_susp.store(scene);
    if (g_mode2 && g_fp.mode) FpvFrame(V, g_pose.p.centre_rot, g_pose.p.centre_pos, reset);   // FPV1
    const bool fpv = g_fpv_on.load() && !scene;   // FPV1: while it is switched on R3 is its own and the zoom and tilt stand still
    if (fpv || scene) { g_zoom_take.store(0, std::memory_order_relaxed); g_tilt_consume.store(0, std::memory_order_relaxed); }
    const bool zooming = g_mode2 && g_zoom && !fpv && !scene && ZoomFrame(reset);
    g_ss.live.store(story && g_ss.enabled && g_st.mode != SceneLevel);   // STORYTILT: the D-pad's up / down is the limit's
    {   // TABLEBACK
        const bool table = g_mode2 && g_live && g_table_slide && !scene && !fpv && !g_fp.view && albw_pointer_stick() == 0 && !albw_overlay_visible();
        g_table_take.store(table ? 1 : 0, std::memory_order_relaxed);
        if (table) TableSlideFrame(reset);
    }
    if (g_mode2 && g_cs.mode != CsOff) CutsceneFrame(cam, V);
    if (g_mode2) AnchorFrame(cam, V);
    if (g_mode2 && g_stick_tilt && !fpv && !scene) StickTilt(reset, zooming);
    float view_k = 0.f;
    bool swung = false;   // STORYTILT: this story shot is shown flatter than the game has it
    if (g_mode2) {
        if (opening) {
            if (!GameView(V, N, false, g_op.closer, g_op.k, g_op.fwd, g_pose.p.centre_rot, g_pose.p.centre_pos, g_op.now == 1 ? (g_vs.size - 1.0) * 0.3 : 0.0)) { Skip(2, c->r[0], cam); return; }
            view_k = static_cast<float>(g_op.k);
        } else if (story) {
            float T[12];   // STORYTILT: the camera as shown
            if (g_st.mode != SceneLevel) swung = StorySteep(V, T, g_st.shot.D) > 0.5; else std::memcpy(T, V, sizeof T);
            if (!GameView(T, N, g_st.mode == SceneLevel, ShotCloser(g_st.shot), g_st.k, 0.0, g_pose.p.centre_rot, g_pose.p.centre_pos)) { Skip(2, c->r[0], cam); return; }
            view_k = static_cast<float>(g_st.k);
        } else {
            float held[12]; const bool ms = !title && MergeFrame(V, held) && !g_fp.view;   // MERGE2 (in first person it only watches)
            if (!Table(ms ? held : V, N, &ti, g_pose.p.centre_rot, g_pose.p.centre_pos)) { Skip(2, c->r[0], cam); return; }
            view_k = title ? static_cast<float>(g_tv.k) : g_fp.view ? static_cast<float>(g_fp.k) : g_cs.mode != CsOff ? static_cast<float>(g_cs.k) : g_t.k;   // CUT1; FPV1
        }
        const View v = title ? ViewTitle : opening ? ViewOpening : story ? ViewStory : g_fp.view ? ViewFirst : ViewTable;
        char where[64]; u32 course, stage; AreaNow(course, stage);
        if (title) std::snprintf(where, sizeof where, "title");
        else if (story) std::snprintf(where, sizeof where, "%s", g_st.name);
        else if (opening) std::snprintf(where, sizeof where, g_op.now ? "Demo10" : "Demo1");
        else std::snprintf(where, sizeof where, "area %u/%u", course, stage);
        ViewLog(v, where);
        if (v == ViewTable || v == ViewFirst) MergeLog(cam, ti, N, v);
        {
            double g0[3] = {ti.g0[0], ti.g0[1], ti.g0[2]};
            SlideFrame(v, N, view_k, g_pose.p.centre_rot, g_pose.p.centre_pos, g0, where);
            StoryTextFrame(story, N, view_k, g_pose.p.centre_rot, g_pose.p.centre_pos);   // CASES1
        }
    } else {
        const float cy = std::cos(g_yaw_deg * 3.14159265f / 180.f), sy = std::sin(g_yaw_deg * 3.14159265f / 180.f);
        for (int col = 0; col < 4; col++) {
            const float x = V[0*4+col], y = V[1*4+col], z = V[2*4+col] + (col == 3 ? g_pivot : 0.f);
            N[0*4+col] = cy * x + sy * z - (col == 3 ? g_shift : 0.f);
            N[1*4+col] = y;
            N[2*4+col] = -sy * x + cy * z - (col == 3 ? g_pivot : 0.f);
        }
    }
    RoomEyeKeep(N, g_mode2 && (!scene || (story && swung)) && !fpv && !g_fp.view);   // ROOMWALL (STORYTILT: a swung shot looks over the front wall)
    if (g_mode2) LightDirKeep(g_pose.id, V, N);
    std::memcpy(g_base, cur, sizeof g_base);
    for (int i = 0; i < 12; i++) { g_written[i] = W(N[i]); wr32(at + 4 * i, g_written[i]); }
    g_cam_at = at; g_active = true;
    const unsigned n = ++g_fired;
    if (g_mode2) {
        SetSeparation(cam, view_k);
        if (n == 1 && Mapped(cam + 0x800) && (rd32(cam + 0x800) & 0xFF))
            std::fprintf(stderr, "vr2: WARNING: byte cam+0x800 is not 0: the game splits with 0x3E2B04, whose separation this code has not checked\n");
        if (Say(n))
            std::fprintf(stderr, "vr2: P1 #%u pose id %u cam %08x slot %d: base eye (%.2f %.2f %.2f) fwd (%.3f %.3f %.3f) camera-up row in the world (%.3f %.3f %.3f: the game's up axis if one component is near 1) "
                                 "look point (%.2f %.2f %.2f) ground heading (%.3f %.3f %.3f); table k %.1f, %.2f m below the head, %.2f m ahead (head heading %.3f %.3f %.3f); N t %.3f %.3f %.3f; anchor %s, middle height %.3f (game camera's own %.3f)\n",
                         n, g_pose.id, cam, slot, ti.eye[0], ti.eye[1], ti.eye[2], ti.fwd[0], ti.fwd[1], ti.fwd[2], ti.up_row[0], ti.up_row[1], ti.up_row[2], ti.g0[0], ti.g0[1], ti.g0[2],
                         ti.fh[0], ti.fh[1], ti.fh[2], g_t.k, g_t.h, g_t.d, ti.F[0], ti.F[1], ti.F[2], N[3], N[7], N[11],
                         g_anchor == AnchorCamera ? "camera" : g_anchor == AnchorTarget ? "target" : "link", ti.g0[0]*g_t.up[0]+ti.g0[1]*g_t.up[1]+ti.g0[2]*g_t.up[2], ti.eye[0]*g_t.up[0]+ti.eye[1]*g_t.up[1]+ti.eye[2]*g_t.up[2]+g_t.pivot*(ti.fwd[0]*g_t.up[0]+ti.fwd[1]*g_t.up[1]+ti.fwd[2]*g_t.up[2]));
    } else if (Say(n))
        std::fprintf(stderr, "vrcam: P1 fired #%u cam %08x view slot %d (cam+0x%X) at %08x yaw %.1f d %.2f s %.2f base t %.3f %.3f %.3f -> %.3f %.3f %.3f\n",
                     n, cam, slot, slot ? ViewB : ViewA, at, g_yaw_deg, g_pivot, g_shift, V[3], V[7], V[11], N[3], N[7], N[11]);
    if (n == 600 && g_restored == 0)
        std::fprintf(stderr, "vrcam: WARNING: 600 turn calls and the restore at %08x has fired 0 times; the game's view is never put back\n", g_restore_at);
}

void RestoreHook(CPU*) {
    IntroRestore();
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
    g_intro_eye.store(c->r[1] < 2 && layer == 1 && g_in.on ? static_cast<int>(c->r[1]) : -1, std::memory_order_relaxed);
    if (c->r[1] < 2) g_fr_layer[layer >= 0 && layer < 3 ? layer : 3]++;
}
}

// STORYTILT (video.c, SDL thread): D-pad up / down in a story scene; 1 = taken
extern "C" int albw_vr_story_steep_step(int dir) {
    if (!g_ss.live.load()) return 0;
    const int v = std::max(30, std::min(90, g_ss.want.load() + 5 * dir));
    g_ss.want.store(v); Notice(0, v);
    std::fprintf(stderr, "vr story steep: limit %d deg (D-pad; for the rest of the session; PWR_ALBW_VR_STORY_STEEP=%d to start with it)\n", v, v);
    return 1;
}
// TABLEBACK (video.c, SDL thread, every frame): View held and the right stick's up / down (+ = up). 1 = the stick's up / down is the table's: nothing else gets it
extern "C" int albw_vr_table_stick(int view, int ry) {
    static bool held;
    const bool pushed = std::abs(ry) > 6553;
    if (!g_table_take.load() || albw_menu_page()) held = false;
    else if (view && pushed) held = true;
    if (!pushed) held = false;
    g_table_ry.store(held && view ? ry : 0);
    return held ? 1 : 0;
}
// pica_vk.c: the notice's numbers while it shows
extern "C" int albw_vr_notice(int* a, int* b) { if (NowMs() >= g_note_until.load()) return 0; *a = g_note_a.load(); *b = g_note_b.load(); return 1; }

// ROOMWALL (room_open.inc): the middle of the eyes in the world
extern "C" int albw_vr_room_eye(float e[3]) { std::lock_guard<std::mutex> lk(g_room_mx); for (int c = 0; c < 3; c++) e[c] = g_room_eye[c]; return g_room_table ? 1 : 0; }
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
extern "C" int albw_vr_title_map(float p[3]) { if (!g_title_map.load()) return 0; p[0] = p[1] = p[2] = 0.f; return 1; }   // neighbours.cpp: the whole map round the castle (Link has no place at the title)
extern "C" int albw_vr_title_card(float* dist, float* width, float* down) { if (!g_title_card.load()) return 0; *dist = 3.f; *width = 3.2f; *down = g_vs.title == 2 ? -13.f : -5.f; return 1; }   // pica_vk.c: the world HUD panel at the title (castle: clear of the castle)
extern "C" float albw_vr_story_text_down(float down) { return std::fmin(down, g_text_down.load()); }   // pica_vk.c: CASES1
extern "C" int albw_vr_title_state(void) { return g_title_state.load(); }   // video.c: the lower-screen panel
extern "C" int albw_vr_title_live(void) { return g_title_live.load(); }     // pica_vk.c
// video.c: a level panel fixed in the play space: its middle and turn, and where it falls in each eye for a level head at the reference place (rect: x, y, w, h, 0 to 1)
extern "C" int albw_vr2_lower_place(float dist, float width, float height, float down_deg, float rect[2][4], float pos[3], float q[4]) {
    if (!g_vr2_ready.load(std::memory_order_acquire)) return 0;
    std::lock_guard<std::mutex> lk(g_fx_mx);
    double f[3] = {-static_cast<double>(g_fx.centre_rot[2]), 0.0, -static_cast<double>(g_fx.centre_rot[8])};
    if (!Norm(f)) return 0;
    const double y = -std::tan(down_deg * 0.017453292519943295) * dist, th = std::atan2(-f[0], -f[2]);
    pos[0] = static_cast<float>(g_fx.centre_pos[0] + dist * f[0]); pos[1] = static_cast<float>(g_fx.centre_pos[1] + y); pos[2] = static_cast<float>(g_fx.centre_pos[2] + dist * f[2]);
    q[0] = 0; q[1] = static_cast<float>(std::sin(th / 2)); q[2] = 0; q[3] = static_cast<float>(std::cos(th / 2));
    for (int e = 0; e < 2; e++) {
        const float* t = g_fx.tan_render[e]; const double ex = (e ? .5 : -.5) * g_fx.ipd;
        const double l = (-.5 * width - ex) / dist, r = (.5 * width - ex) / dist, u = (y + .5 * height) / dist, d = (y - .5 * height) / dist;
        rect[e][0] = static_cast<float>((l - t[0]) / (t[1] - t[0])); rect[e][1] = static_cast<float>((t[2] - u) / (t[2] - t[3]));
        rect[e][2] = static_cast<float>((r - l) / (t[1] - t[0])); rect[e][3] = static_cast<float>((u - d) / (t[2] - t[3]));
    }
    return 1;
}
extern "C" int albw_vr_story(void) { return g_op_text.load(std::memory_order_relaxed) ? 1 : 0; }   // screen.cpp, pica.c, pica_vk.c: the paintings' text goes on the HUD panel
extern "C" int albw_vr3_window(void) { return g_active ? 1 : 0; }   // vr_xr.c's order counters: P1 has written the view and the restore has not put it back (read from the game's threads, a racy flag)
extern "C" int albw_vr2_on(void) { return g_vr2_ready.load(std::memory_order_acquire) ? 1 : 0; }
extern "C" int albw_vr2_eye(void) { return g_eye.load(std::memory_order_relaxed); }
extern "C" int albw_vr2_intro_eye(void) { return g_intro_eye.load(std::memory_order_relaxed); }   // screen.cpp (INTRO1): the eye of a draw by the Triforce's camera, else -1
// LIGHTTEST: the fixed view direction of the pose the list in hand was made for (else the newest), and the IPD; 0 = no table view yet
extern "C" int albw_vr2_light_dir(float d[3], float* ipd) {
    if (!g_vr2_ready.load(std::memory_order_acquire)) return 0;
    vr_pose_t pp;
    const bool have = g_live && vr_xr_pose_of_cmd(&pp);
    std::lock_guard<std::mutex> lk(g_lt_mx);
    int k = have ? static_cast<int>(pp.id & 63) : g_lt_last;
    if (k < 0 || !g_lt[k].ok || (have && g_lt[k].id != pp.id)) k = g_lt_last;
    if (k < 0) return 0;
    for (int i = 0; i < 3; i++) d[i] = g_lt[k].d[i];
    *ipd = g_fx.ipd;
    return 1;
}
// the field to render for an eye: tangents left, right, up, down; culling = the same widened about its middle by PWR_ALBW_VR_CULL_MARGIN
extern "C" int albw_vr2_tangents(int eye, float t[4], int culling) {
    if (eye < 0 || eye > 1 || !g_vr2_ready.load(std::memory_order_acquire)) return 0;
    for (int i = 0; i < 4; i++) t[i] = g_fx.tan_render[eye][i];
    if (culling && g_cull_field_headset) {
        // H38: the volume the game culls for is the headset's own field, both eyes' joined (what can be seen), not the rendered 5:3 one, whose
        // overscan sideways reaches ~140 degrees across. The game's culling collapses when its volume is wide in both directions at once (its
        // visible draws fell to 20/69 with the rendered field, 1.0 on both axes; sizes up to ~0.7 of it hold: research\evidence\H38).
        t[0] = std::fmin(g_fx.tan_hmd[0][0], g_fx.tan_hmd[1][0]); t[1] = std::fmax(g_fx.tan_hmd[0][1], g_fx.tan_hmd[1][1]);
        t[2] = std::fmax(g_fx.tan_hmd[0][2], g_fx.tan_hmd[1][2]); t[3] = std::fmin(g_fx.tan_hmd[0][3], g_fx.tan_hmd[1][3]);
    }
    if (culling && g_t.cull > 1.f) {
        const float cx = 0.5f * (t[0] + t[1]), cy = 0.5f * (t[2] + t[3]), hw = 0.5f * (t[1] - t[0]) * g_t.cull, hh = 0.5f * (t[2] - t[3]) * g_t.cull;
        t[0] = cx - hw; t[1] = cx + hw; t[2] = cy + hh; t[3] = cy - hh;
    }
    return 1;
}
// H57 (PWR_ALBW_VR_HUD, pica_vk.c): the 2D (HUD, dialogue, menus) is drawn to the same pixels in both eyes, whose fields are asymmetric, so its rays diverge. This is the clip-space
// scale and the offsets (image right and up positive, in the eye's render field) that put the whole 3DS screen on a head-locked panel `dist` m away, `width` m wide, its middle
// `down_deg` below the head's forward and on the middle between the eyes: from the left eye that middle lies +ipd/(2 dist) to the right in tangent.
extern "C" int albw_vr2_hud_map(int eye, float dist, float width, float down_deg, float* scale, float* across, float* down, float* ipd) {
    if (eye < 0 || eye > 1 || !g_vr2_ready.load(std::memory_order_acquire) || !(dist > 0.f) || !(width > 0.f)) return 0;
    const float* t = g_fx.tan_render[eye];
    const float hw = 0.5f * (t[1] - t[0]), cx = 0.5f * (t[0] + t[1]), hh = 0.5f * (t[2] - t[3]), cy = 0.5f * (t[2] + t[3]);
    if (!(hw > 0.f) || !(hh > 0.f)) return 0;
    const float a = 0.5f * width / dist;   // half the panel in tangent (the panel keeps the 3DS's 5:3, the render field is 5:3 too)
    *scale = a / hw;
    *across = ((eye == 0 ? 1.f : -1.f) * 0.5f * g_fx.ipd / dist - cx) / hw;
    *down = (std::tan(-down_deg * 0.017453292519943295f) - cy) / hh;
    *ipd = g_fx.ipd;
    return 1;
}
// H58 (PWR_ALBW_VR_HUD=world,<distance m>,<width m>,<down deg>, pica_vk.c): the 2D layer as a flat panel FIXED in the tracking (play) space, the same space the table lives in. It is
// placed once from the reference head pose (g_fx, the one that placed the table; there is no recentre event in this code: g_fx is taken once and never changes, so a recentre would
// be the place to call HudPlace again), `dist` m away straight ahead along the reference head's ground heading, its middle `down_deg` below the reference eye height, tilted to face
// that eye, `width` m wide and 0.6 x that high (the 3DS's 400x240). The panel's pose is this one struct. PER-ELEMENT PLACEMENT would hook in here: g_panel becomes an array
// (one pose per HUD item: hearts, items, minimap, dialogue ...) and pica_vk.c's classifier (vrh_decide: it knows each draw's box and shader/texture) passes the element's index in.
// Not built: one panel for the whole 2D layer.
namespace {
struct HudPanel {
    bool ok; float dist, width, height, down_deg;
    double c[3], right[3], up[3], normal[3];   // the middle, the panel's right and up axes, the normal (towards the eye): tracking space, metres
    double ref_pos[3], heading[3];            // the reference head's middle and its ground heading
};
HudPanel g_panel;
void HudPlace(float dist, float width, float down_deg) {
    double Fh[3] = {-static_cast<double>(g_fx.centre_rot[2]), 0.0, -static_cast<double>(g_fx.centre_rot[8])};   // the same heading Table() uses
    if (!Norm(Fh)) { Fh[0] = g_fx.centre_rot[1]; Fh[1] = 0.0; Fh[2] = g_fx.centre_rot[7]; if (!Norm(Fh)) { Fh[0] = 0; Fh[1] = 0; Fh[2] = -1; } }
    const double Up[3] = {0, 1, 0}, d = down_deg * 0.017453292519943295, co = std::cos(d), si = std::sin(d);
    HudPanel& p = g_panel;
    p.dist = dist; p.width = width; p.height = width * 0.6f; p.down_deg = down_deg;
    for (int i = 0; i < 3; i++) {
        p.ref_pos[i] = g_fx.centre_pos[i]; p.heading[i] = Fh[i];
        p.c[i] = g_fx.centre_pos[i] + dist * (co * Fh[i] - si * Up[i]);
        p.normal[i] = -co * Fh[i] + si * Up[i];
    }
    Cross(Fh, Up, p.right); Norm(p.right);
    Cross(p.normal, p.right, p.up); Norm(p.up);
    p.ok = true;
    std::fprintf(stderr, "vr hud: world panel placed in the play space (tracking space, metres): middle (%.3f %.3f %.3f), right (%.3f %.3f %.3f), up (%.3f %.3f %.3f), normal to the eye (%.3f %.3f %.3f); "
                         "%.2f m from the reference head at (%.3f %.3f %.3f) heading (%.3f %.3f %.3f), %.2f m wide x %.2f m high, middle %.1f deg below that eye, tilted to face it; fixed in the play space (placed again on a re-centre: PWR_ALBW_VR_FOLLOW_RECENTER)\n",
                 p.c[0], p.c[1], p.c[2], p.right[0], p.right[1], p.right[2], p.up[0], p.up[1], p.up[2], p.normal[0], p.normal[1], p.normal[2], dist,
                 p.ref_pos[0], p.ref_pos[1], p.ref_pos[2], Fh[0], Fh[1], Fh[2], p.width, p.height, down_deg);
}
}
// RECENTER1 (PWR_ALBW_VR_FOLLOW_RECENTER, default on in stage 3; =0: vr_xr_recentre_poll never fires): the runtime moved the origin of our reference space. The new reference head (located by
// the XR thread at the first frame at or after the event's changeTime, the way the start-up latch does) replaces the heading and position the table (Table(): Fh, centre_pos) and the HUD panel
// (HudPlace) were placed from. Game thread, from TurnHook, before the pose of this P1 is taken.
namespace {
void Recentre() {
    static unsigned seen;
    vr_fixed_t n;
    if (!vr_xr_recentre_poll(&seen, &n)) return;
    double Fh[3];
    {
        std::lock_guard<std::mutex> lk(g_fx_mx);
        for (int i = 0; i < 3; i++) g_fx.centre_pos[i] = n.centre_pos[i];
        for (int i = 0; i < 9; i++) g_fx.centre_rot[i] = n.centre_rot[i];
        g_fp.latched = false;   // FPV1: lined up again in the new space
        Fh[0] = -static_cast<double>(g_fx.centre_rot[2]); Fh[1] = 0.0; Fh[2] = -static_cast<double>(g_fx.centre_rot[8]);   // the heading as Table() and HudPlace take it
        if (!Norm(Fh)) { Fh[0] = g_fx.centre_rot[1]; Fh[1] = 0.0; Fh[2] = g_fx.centre_rot[7]; if (!Norm(Fh)) { Fh[0] = 0; Fh[1] = 0; Fh[2] = -1; } }
        if (g_panel.ok) HudPlace(g_panel.dist, g_panel.width, g_panel.down_deg);
    }
    std::fprintf(stderr, "vr: re-centre: table and HUD placed again for the head at (%.3f %.3f %.3f) heading (%.3f %.3f %.3f)%s (re-centre #%u; PWR_ALBW_VR_FOLLOW_RECENTER=0 turns this off)\n",
                 n.centre_pos[0], n.centre_pos[1], n.centre_pos[2], Fh[0], Fh[1], Fh[2], g_panel.ok ? "" : " (the HUD is not a world panel: only the table)", seen);
}
}
// The map of the game's 2D (clip x, y, w of a draw's vertices as the game's shader made them; w about 1460, one w across the draw) to the clip x', y', w' of the eye image, as a
// 3x3 row-major M: (x', y', w') = M (x, y, w). The game's NDC X = x/w runs along the 3DS framebuffer's 240 (image up with sign sx), Y along its 400 (image right with sign sy) (the
// measured clip signs of the classifier); a panel point is middle + (sy Y W/2) right + (sx X H/2) up; seen from THIS eye of THE pose the draw's command list was tagged with (the one its
// world draws were made for: eye = middle of the eyes +- ipd/2 along the head's right axis, the head's orientation, the render field: as the table view and the separation make the world),
// x'/w', y'/w' are the image's NDC. All linear in (x, y, w), so a plane is exact (and w' varies when the head turns: the texture is interpolated perspective-correctly).
// Returns 1 = ok; *from_ring: 1 the tagged pose was used (or stage 2a's fixed one), 0 it was gone from the ring and the newest P1's was used.
extern "C" int albw_vr2_hud_world(int eye, float dist, float width, float down_deg, float sx, float sy, float M[9], int* from_ring) {
    if (eye < 0 || eye > 1 || !g_vr2_ready.load(std::memory_order_acquire) || !(dist > 0.f) || !(width > 0.f)) return 0;
    HudPanel p;
    { std::lock_guard<std::mutex> lk(g_fx_mx);   // RECENTER1: HudPlace reads g_fx.centre_*, which Recentre rewrites
      if (!g_panel.ok || g_panel.dist != dist || g_panel.width != width || g_panel.down_deg != down_deg) HudPlace(dist, width, down_deg);
      p = g_panel; }
    const float* t = g_fx.tan_render[eye];
    const double hw = 0.5 * (t[1] - t[0]), cx = 0.5 * (t[0] + t[1]), hh = 0.5 * (t[2] - t[3]), cy = 0.5 * (t[2] + t[3]);
    if (!(hw > 0.0) || !(hh > 0.0)) return 0;
    vr_pose_t pp; int ring = 1;
    if (g_live) { ring = vr_xr_pose_of_cmd(&pp); if (!ring) pp.p = g_pose.p; } else pp.p = g_fx;
    *from_ring = ring;
    const float* R = pp.p.centre_rot;
    const double rx[3] = {R[0], R[3], R[6]}, ry[3] = {R[1], R[4], R[7]}, rb[3] = {R[2], R[5], R[8]};   // the head's right, up, back
    double E[3]; for (int i = 0; i < 3; i++) E[i] = pp.p.centre_pos[i] + (eye ? 0.5 : -0.5) * g_fx.ipd * rx[i];
    double v[3][3];   // the three input columns x, y, w as vectors in the tracking space
    for (int i = 0; i < 3; i++) {
        v[0][i] = p.up[i] * (sx * 0.5 * p.height);
        v[1][i] = p.right[i] * (sy * 0.5 * p.width);
        v[2][i] = p.c[i] - E[i];
    }
    for (int j = 0; j < 3; j++) {
        const double xe = Dot(rx, v[j]), ye = Dot(ry, v[j]), ze = Dot(rb, v[j]);   // eye space: x right, y up, z back (the point is at -z)
        M[0 * 3 + j] = static_cast<float>(sx * (ye + cy * ze) / hh);
        M[1 * 3 + j] = static_cast<float>(sy * (xe + cx * ze) / hw);
        M[2 * 3 + j] = static_cast<float>(-ze);
    }
    return 1;
}
// the frustum the game gave an eye (t b l r at the near plane) and what was written; logs the first of each eye and one in 600
extern "C" void albw_vr2_note_frustum(int eye, const float game[4], const float wrote[4], float near_plane) {
    const unsigned n = ++g_fr_n[eye];
    const int layer = g_layer.load(std::memory_order_relaxed);
    if (layer == 0 && near_plane > 0.f && game[0] - game[1] > 0.f) g_world_cot.store(2.f * near_plane / (game[0] - game[1]), std::memory_order_relaxed);
    if (layer == 1 && near_plane > 0.f && game[3] > game[2]) g_intro_half.store(0.5f * (game[3] - game[2]) / near_plane, std::memory_order_relaxed);   // INTRO1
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
// PWR_ALBW_CULL_TRACE=1: true while culling calls are to be logged; the view P1 wrote (turned), the game's own, and whether the turn is in place now
extern "C" int albw_vr2_cull_trace(float written[12], float base[12], int* active) {
    if (!g_cull_trace || g_cull_trace_left.load(std::memory_order_relaxed) <= 0) return 0;
    g_cull_trace_left.fetch_sub(1, std::memory_order_relaxed);
    for (int i = 0; i < 12; i++) { written[i] = F(g_written[i]); base[i] = F(g_base[i]); }
    *active = g_active ? 1 : 0;
    return 1;
}
// H47 (PWR_ALBW_CULL_DIAG): what P1 rendered the view with, for the culling's log line. fwd: the turned view's forward (-row 2); 1 if the fake head's angles are known
extern "C" int albw_vr2_cull_pose(float fwd[3], float* yaw, float* pitch, int* active, unsigned* id) {
    for (int i = 0; i < 3; i++) fwd[i] = -F(g_written[2 * 4 + i]);
    double y = 0, p = 0; const int fk = vr_xr_fake_angles(&y, &p);
    *yaw = (float)y; *pitch = (float)p; *active = g_active ? 1 : 0; *id = g_pose.id;
    return fk;
}
// H53 (PWR_ALBW_CAPTURE): the head pose of the P1 in hand (the middle of the eyes, in tracking space, metres; rot row-major, columns right, up, back), its id, eye distance and cant
extern "C" int albw_vr2_head_pose(float pos[3], float rot[9], unsigned* id, float* ipd, float* cant_deg) {
    if (!g_pose.id && !g_fx.fake) return 0;
    for (int i = 0; i < 3; i++) pos[i] = g_pose.p.centre_pos[i];
    for (int i = 0; i < 9; i++) rot[i] = g_pose.p.centre_rot[i];
    *id = g_pose.id; *ipd = g_pose.p.ipd; *cant_deg = g_pose.p.cant_deg;
    return 1;
}
// H59: the view's steepness for the capture's files and input.c: 1 if the stick tilt is on (e = angle now, e0 = the table's own, degrees)
extern "C" int albw_vr2_view_tilt(float* e, float* e0) {
    if (!g_mode2 || !g_stick_tilt) return 0;
    *e = g_view_e_pub.load(); *e0 = g_view_e0_pub.load();
    return 1;
}
// INPUT1: video.c, R3 pressed: 1 = the stick tilt is on and the reset is asked for (taken on the next game frame), 0 = off (R3 stays what it was)
extern "C" int albw_vr2_tilt_reset_request(int down) {   // asked at the press and at the release: the reset is the press's alone (a release after R3 had left a scene reset the zoom and tilt)
    if (!g_mode2 || !(g_zoom || (g_stick_tilt && g_view_e0 >= 0.0) || g_fpv_on.load() || g_story_on.load())) return 0;
    if (albw_menu_page()) return 1;   // MENUPANEL1: R3 does nothing while a page is open
    if (down) g_tilt_reset.store(1);
    return 1;
}
extern "C" unsigned albw_vr_area_word(void) {   // pica.c (SKYFIX): the area in hand, for its log
    if (!Mapped(0x709DF8)) return 0;
    const u32 sm = rd32(0x709DF8);
    return Mapped(sm + 0x20) ? (rd32(sm + 0x18) & 0xFF) << 24 | (rd32(sm + 0x1C) & 0xFFFFFF) : 0;
}
extern "C" int albw_vr_zoom_sky(float* s, float off[3]) {   // pica.c (ZOOMLIVE): 1 while the sky dome is to be mapped
    std::lock_guard<std::mutex> lk(g_sky_mx);
    *s = g_sky_s; for (int c = 0; c < 3; c++) off[c] = g_sky_off[c];
    return g_sky_fixed ? 2 : g_sky_s != 1.f;   // 2: off is the dome's place itself
}
// FPV1. video.c, View + Y: 1 = taken (first person is switched); 0 = there is no first person, the buttons go on as before
extern "C" int albw_vr_fpv_toggle(void) {
    if (!g_fpv_live.load() || !g_vr2_ready.load(std::memory_order_acquire)) return 0;
    const bool on = !g_fpv_on.load();
    g_fpv_on.store(on);
    std::fprintf(stderr, "vr fpv: first person %s (Select + Y)\n", on ? "ON" : "OFF");
    return 1;
}
extern "C" int albw_vr_fpv_rstick(void) { return g_fpv_rstick.load() && g_fpv_on.load() && !g_fpv_susp.load() && albw_play_sticks(); }   // input.c: 1 = the right stick is not the game's
extern "C" float albw_vr_fpv_stick(void) { return g_fpv_on.load() && !g_fpv_susp.load() && albw_play_sticks() ? g_fpv_stick.load() : 0.f; }   // input.c: turn the left stick by this
extern "C" int albw_vr_zoom_take(void) { return albw_menu_page() ? 0 : g_zoom_take.load(std::memory_order_relaxed); }   // input.c (ZOOMLIVE)
extern "C" int albw_vr_link_painted(void) { const u32 l = FpvLink(); return l && FpvPainted(l) ? 1 : 0; }   // MERGEFX: rumble_glue.cpp
extern "C" int albw_vr_scene_view(void) { return g_scene_now.load(std::memory_order_relaxed) ? 1 : 0; }   // menu_panel.cpp
extern "C" int albw_vr_stick_tilt_consume(void) { return g_tilt_consume.load(std::memory_order_relaxed); }   // input.c: 1 = the right stick's up/down is not the game's
extern "C" int albw_vr2_slider_owned(void) { return g_slider_owned ? 1 : 0; }   // gsp.c: leave the 3D slider word alone

// PWR_ALBW_LINK_MTX_TRACE=1: Link's model matrices and how far their up axis leans from the world's Y (H40): each frame for 120 frames after an
// area change or a quick load, otherwise every 60 frames. Works with the VR off (the flat game's own lean is the reference).
extern "C" unsigned albw_state_loads(void);
namespace {
void LinkMtxTrace() {
    static int on = -1; static unsigned frame, last_loads; static u32 last_area = 0xFFFFFFFFu; static int left;
    if (on < 0) { const char* e = std::getenv("PWR_ALBW_LINK_MTX_TRACE"); on = e && *e && std::strcmp(e, "0") != 0; }
    if (!on) return;
    frame++;
    u32 area = 0xFFFFFFFEu;
    if (Mapped(0x709DF8)) { const u32 sm = rd32(0x709DF8); if (Mapped(sm + 0x20)) area = (rd32(sm + 0x18) & 0xFF) << 24 | (rd32(sm + 0x1C) & 0xFFFFFF); }
    const unsigned loads = albw_state_loads();
    if (loads != last_loads) { last_loads = loads; left = 120; std::fprintf(stderr, "link-mtx: quick load #%u at frame %u\n", loads, frame); }
    if (area != last_area) { if (last_area != 0xFFFFFFFFu) { left = 120; std::fprintf(stderr, "link-mtx: area change at frame %u: %08x\n", frame, area); } last_area = area; }
    if (left <= 0 && frame % 60) return;
    if (left > 0) left--;
    if (!Mapped(0x70FB60)) return;
    const u32 pd = rd32(0x70FB60);
    if (!Mapped(pd + 0x14)) return;
    const u32 l = rd32(pd + 0x10);
    if (!l || !Mapped(l + 0x640)) { std::fprintf(stderr, "link-mtx: f %u no Link yet\n", frame); return; }
    char buf[900]; size_t o = 0;
    o += std::snprintf(buf + o, sizeof buf - o, "link-mtx: f %u L %08x", frame, l);
    const u32 slots[1] = {0x600};   // Link's model (+0x600): its root model at +0x10 holds his world matrix at +0x80 (a 3x4, rows x y z t; checked in the dumps)
    for (int k = 0; k < 1; k++) {
        const u32 top = rd32(l + slots[k]);
        const u32 m = top && Mapped(top + 0x14) ? rd32(top + 0x10) : 0;
        if (!m || !Mapped(m + 0x80 + 48)) { o += std::snprintf(buf + o, sizeof buf - o, " | +%X none", slots[k]); continue; }
        float a[12]; for (int i = 0; i < 12; i++) a[i] = F(rd32(m + 0x80 + 4 * i));
        // the 3x4 as rows (x y z t each): the up axis is either column 1 or row 1; report both's angle from Y
        const double cl = std::sqrt((double)a[1]*a[1] + (double)a[5]*a[5] + (double)a[9]*a[9]);
        const double rl = std::sqrt((double)a[4]*a[4] + (double)a[5]*a[5] + (double)a[6]*a[6]);
        const double ac = cl > 1e-6 ? std::acos(std::fmax(-1.0, std::fmin(1.0, a[5] / cl))) * 57.29578 : -1;
        const double ar = rl > 1e-6 ? std::acos(std::fmax(-1.0, std::fmin(1.0, a[5] / rl))) * 57.29578 : -1;
        o += std::snprintf(buf + o, sizeof buf - o, " | +%X m %08x [%.3f %.3f %.3f %.3f / %.3f %.3f %.3f %.3f / %.3f %.3f %.3f %.3f] tiltcol %.2f tiltrow %.2f",
                           slots[k], m, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], ac, ar);
    }
    const u32 q = rd32(l + 0x510);
    if (q && Mapped(q + 0x68))
        o += std::snprintf(buf + o, sizeof buf - o, " | q %08x +54 %d +58 %.3f %.3f %.3f +64 %u", q, (int)rd32(q + 0x54), F(rd32(q + 0x58)), F(rd32(q + 0x5C)), F(rd32(q + 0x60)), rd8(q + 0x64));
    else o += std::snprintf(buf + o, sizeof buf - o, " | q none(%08x)", q);
    o += std::snprintf(buf + o, sizeof buf - o, " | +278 %.4f +27C %.4f flags59C %08x heading3E8 %08x", F(rd32(l + 0x278)), F(rd32(l + 0x27C)), rd32(l + 0x59C), rd32(l + 0x3E8));
    std::fprintf(stderr, "%s\n", buf);
}
}

extern "C" void albw_vrcam_frame(void) {
    LinkMtxTrace();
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
        if (const char* e = std::getenv("PWR_ALBW_VR_STICK_TILT")) g_stick_tilt = !(*e == '0');
        if (const char* e = std::getenv("PWR_ALBW_VR_STICK_TILT_INVERT")) g_stick_invert = *e && *e != '0';
        if (!g_stick_tilt) std::fprintf(stderr, "vr view tilt: off (PWR_ALBW_VR_STICK_TILT=0)\n");
        if (const char* e = std::getenv("PWR_ALBW_VR_ZOOM")) g_zoom = !(*e == '0');
        if (const char* e = std::getenv("PWR_ALBW_VR_ZOOM_CONTROL")) g_zoom_stick = !std::strcmp(e, "stick");
        if (const char* e = std::getenv("PWR_ALBW_VR_ZOOM_MAX")) { const double v = std::atof(e); if (v > 1.0 && v <= 600.0) g_zoom_max = v; }
        if (!g_live) g_zoom = false;   // stage 3 only
        if (const char* e = std::getenv("PWR_ALBW_VR_TABLE_SLIDE")) g_table_slide = !(*e == '0');
        if (!g_table_slide) std::fprintf(stderr, "vr table: Select + stick slide off (PWR_ALBW_VR_TABLE_SLIDE=0)\n");
        if (!g_zoom) std::fprintf(stderr, "vr zoom: off%s\n", g_live ? " (PWR_ALBW_VR_ZOOM=0)" : " (not stage 3)");
        FpvInstall();   // FPV1
        ViewsInstall();   // CAMERAS
        IntroInstall();   // INTRO1
        if (const char* e = std::getenv("PWR_ALBW_VR_PIVOT")) { const float v = std::strtof(e, nullptr); if (v > 0.1f) g_t.pivot = v; }
        if (const char* e = std::getenv("PWR_ALBW_VR_UP")) {
            float u[3]; char* p = const_cast<char*>(e); bool ok = true;
            for (int i = 0; i < 3 && ok; i++) { char* q; u[i] = std::strtof(p, &q); if (q == p) ok = false; p = q; if (*p == ',') p++; }
            if (ok && (u[0] != 0.f || u[1] != 0.f || u[2] != 0.f)) { g_t.up[0] = u[0]; g_t.up[1] = u[1]; g_t.up[2] = u[2]; }
        }
        if (const char* e = std::getenv("PWR_ALBW_VR_ANCHOR")) {
            if (!std::strcmp(e, "target")) g_anchor = AnchorTarget; else if (!std::strcmp(e, "link")) g_anchor = AnchorLink; else if (!std::strcmp(e, "camera")) g_anchor = AnchorCamera;
            else std::fprintf(stderr, "vr2: PWR_ALBW_VR_ANCHOR=%s not understood (camera, target or link); using camera\n", e);
        }
        if (const char* e = std::getenv("PWR_ALBW_VR_ANCHOR_SMOOTH")) { const double v = std::atof(e); if (v >= 0.0 && v < 30.0) g_anchor_smooth = v; }
        if (const char* e = std::getenv("PWR_ALBW_VR_ANCHOR_OFFSET")) g_anchor_off = std::atof(e);
        if (const char* e = std::getenv("PWR_ALBW_VR_CULL_FIELD")) g_cull_field_headset = std::strcmp(e, "render") != 0;
        if (const char* e = std::getenv("PWR_ALBW_CULL_TRACE")) g_cull_trace = *e && std::strcmp(e, "0") != 0;
        if (const char* e = std::getenv("PWR_ALBW_VR_CUTSCENE")) {
            if (!std::strcmp(e, "table")) g_cs.mode = CsTable; else if (!std::strcmp(e, "camera")) g_cs.mode = CsCamera;
            else if (*e && std::strcmp(e, "off") && std::strcmp(e, "0")) std::fprintf(stderr, "vr cutscene: PWR_ALBW_VR_CUTSCENE=%s not understood (off, table or camera); off\n", e);
        }
        if (const char* e = std::getenv("PWR_ALBW_VR_CUTSCENE_K")) { const double v = std::atof(e); if (v > 0.05 && v < 1000.0) g_cs.cam_k = v; }
        std::fprintf(stderr, "vr cutscene: %s (PWR_ALBW_VR_CUTSCENE=off|table|camera), camera mode life size %.3f game units per metre (PWR_ALBW_VR_CUTSCENE_K)\n",
                     g_cs.mode == CsTable ? "table mode" : g_cs.mode == CsCamera ? "camera mode" : "off", g_cs.cam_k);
        if (const char* e = std::getenv("PWR_ALBW_VR_P1_TRACE")) g_p1trace = *e && std::strcmp(e, "0") != 0;
        std::fprintf(stderr, "vr2: height anchor: %s (PWR_ALBW_VR_ANCHOR), smoothing %.2f s, offset %.2f, trace %s\n", g_anchor == AnchorCamera ? "camera (the base's way)" : g_anchor == AnchorTarget ? "target (cam+0x50)" : "link (player +0x3D0)", g_anchor_smooth, g_anchor_off, g_p1trace ? "on" : "off");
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
// MERGE2: video.c's View + D-pad left / right. 1: taken (the switch is on)
extern "C" int albw_vr_merge_switch(int turn) {
    const int m = g_merge_mode.load();
    if (m <= MergeOff) return 0;
    g_merge_mode.store(turn ? MergeTurn : MergeHold);
    std::fprintf(stderr, "vr merge: switched to %s (Select + D-pad left / right)\n", turn ? "turn" : "steady");
    return 1;
}
