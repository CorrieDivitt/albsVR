/* OpenXR host for A Link Between Screens, VR stages 0, 1, 2a and 2b (docs\F4-OPENXR-DESIGN.md): an OpenXR session beside the flat game; the
 * game's own two eye pictures (the top screen's left and right images, un-rotated by video.c's hi_screen) are copied into two
 * swapchains and shown on world-locked quad layers (stage 1) or, from stage 2a, on a projection layer with the headset's own two
 * views and fields of view, the head pose FIXED at the moment the session first has focus (the game is drawn for exactly those
 * poses and fields of view: albw/vr_camera.cpp, albw/screen.cpp; the "table" mode puts the game's world on a table in front of you).
 *
 * Ported from PilotwingsResortVR (F:\PilotwingsResort\PilotwingsResortVR, GPL-3.0), file recomp/runtime/vr_xr.c at commit
 * 07683f2a4cd443b47a79cc9eed28b72a856f7268. Same author as this fork. This file is GPL-3.0-or-later like the rest of the fork.
 * Changes from the source: switch PWR_ALBW_VR (stage number, 1 = quads); the session always uses its own VkQueue (queue index 1 of
 * the graphics family; the "shared queue" mode, the COLORTEST/SWAPFMT/lock-span diagnostics and the 400x240 constants are gone);
 * the quad's height comes from the eye image's own size; the XR-queue lock is video.c's video_xr_lock (the game's queue lock,
 * without its stage labels); statistics once every 300 XR frames. Stage 2a (new here): xrLocateViews once (the fixed head pose and
 * fields of view, vr_xr_fixed), the render-field maths (5:3 image, fills the headset vertically, overscan sideways), the projection
 * layer, and PWR_ALBW_VR_FAKEPOSE=1 (the same maths with a made-up head pose, no OpenXR at all).
 * The OpenXR headers are vendored in externals/openxr (Khronos, Apache-2.0 OR MIT).
 *
 * Stage 2b (PWR_ALBW_VR=3; method ported from KidIcarus UprisingRecompiledVR vr_input.rs / backend\xr.rs, MIT: a ring of the poses the game was drawn for,
 * each rendered picture labelled with the pose id it was drawn from, the layer submitted with the poses of its label, never the current one): the XR thread
 * locates the views each XR frame at a predicted time and publishes the newest; the game thread takes it at P1 into the ring (an id); the id is carried
 * with the game's GX commands to the display transfer that makes the picture (gsp.c, pica_vk.c); the presenter copies a pair into the swapchains only when
 * both eyes carry the same id, and the release records the id with the images.
 *
 * Switch: environment PWR_ALBW_VR=1 (quads), 2 (projection layer, fixed head pose, table mode) or 3 (the same with the live head pose). Unset or 0: nothing in this file runs
 * (no DLL load, no thread, no Vulkan extension, no log line). PWR_ALBW_VR_FAKEPOSE=1 alone: only vr_xr_fixed's made-up pose, no OpenXR.
 * Loader: no link dependency. If openxr_loader.dll sits beside the exe it is used; otherwise the active runtime is read from
 * HKLM\SOFTWARE\Khronos\OpenXR\1 (ActiveRuntime, or env XR_RUNTIME_JSON), its library_path is loaded and
 * xrNegotiateLoaderRuntimeInterface gives the getInstanceProcAddr.
 * Locks: xr_queue_lock (xq_mx) is held around every XR call that may use the runtime's queue: session begin/end, xrBeginFrame,
 * xrEndFrame, swapchain create/destroy/acquire/wait/release. When swapchains are made or destroyed the game's queue lock
 * (video_xr_lock) is taken first (order: video, then xr; never the reverse). The game's 60 Hz loop is never paced by the XR thread.
 * Log lines go to stderr (the session log), prefixed "vr:". */
#include "vr_xr.h"
#define XR_NO_PROTOTYPES
#define XR_USE_GRAPHICS_API_VULKAN
#include "openxr.h"
#include "openxr_platform.h"
#include "openxr_loader_negotiation.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern void video_xr_lock(void);     /* video.c: the game's queue lock, no stage labels */
extern void video_xr_unlock(void);
extern unsigned g_gsp_top_swaps, g_vid_presented;

#define PFN_LIST(X) \
    X(xrEnumerateInstanceExtensionProperties) X(xrCreateInstance) X(xrDestroyInstance) X(xrGetInstanceProperties) \
    X(xrResultToString) X(xrGetSystem) X(xrGetSystemProperties) X(xrEnumerateViewConfigurationViews) \
    X(xrEnumerateEnvironmentBlendModes) X(xrCreateSession) X(xrDestroySession) X(xrCreateReferenceSpace) X(xrDestroySpace) \
    X(xrPollEvent) X(xrBeginSession) X(xrEndSession) X(xrRequestExitSession) X(xrWaitFrame) X(xrBeginFrame) X(xrEndFrame) \
    X(xrLocateSpace) X(xrLocateViews) X(xrEnumerateSwapchainFormats) X(xrCreateSwapchain) X(xrDestroySwapchain) X(xrEnumerateSwapchainImages) \
    X(xrAcquireSwapchainImage) X(xrWaitSwapchainImage) X(xrReleaseSwapchainImage) \
    X(xrGetVulkanGraphicsRequirements2KHR) X(xrCreateVulkanInstanceKHR) X(xrGetVulkanGraphicsDevice2KHR) X(xrCreateVulkanDeviceKHR)
#define X(n) static PFN_##n n;
PFN_LIST(X)
#undef X
static PFN_xrGetInstanceProcAddr xr_gipa;

static XrInstance g_inst;
static XrSystemId g_sys;
static XrSession g_sess;
static XrReferenceSpaceType g_space_type = XR_REFERENCE_SPACE_TYPE_LOCAL;   /* of g_space (RECENTER1) */
static XrSpace g_space, g_head_space;   /* LOCAL (or STAGE) space; VIEW space for the initial head pose */
static XrEnvironmentBlendMode g_blend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
static XrGraphicsRequirementsVulkan2KHR g_req;
static int g_loaded, g_active;   /* g_active: set once init succeeded, cleared on abort */
static pthread_t g_thr;
static volatile int g_thr_started, g_stop, g_running;   /* g_running: xrBeginSession done, not yet stopping */
static int g_pace;   /* PWR_ALBW_VR_PACE_LOG=1: count how long each game picture stayed on the headset (pace_* below). Set once in vr_xr_init; 0 = none of it runs */

static int g_gv;    /* main thread only: it holds the game's queue lock (swapchains made or destroyed) */
static int g_xh;    /* main thread only: it holds xr_queue_lock */
static pthread_mutex_t xq_mx = PTHREAD_MUTEX_INITIALIZER;   /* xr_queue_lock */
static void xq_lock(void) { pthread_mutex_lock(&xq_mx); }
static void xq_unlock(void) { pthread_mutex_unlock(&xq_mx); }

static void vlog(const char *fmt, ...) {
    char b[768]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    fprintf(stderr, "vr: %s\n", b);
}
static const char *rs(XrResult r) {
    static __thread char buf[XR_MAX_RESULT_STRING_SIZE + 16];
    char s[XR_MAX_RESULT_STRING_SIZE]; s[0] = 0;
    if (xrResultToString && g_inst && xrResultToString(g_inst, r, s) == XR_SUCCESS && s[0]) snprintf(buf, sizeof buf, "%s (%d)", s, (int)r);
    else snprintf(buf, sizeof buf, "XrResult %d", (int)r);
    return buf;
}
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* PWR_ALBW_VR: 0 or unset = off; 1 = stage 1 (quads); 2 = stage 2a (projection layer, fixed head pose, table mode); 3 or more = stage 2b (live head pose). */
int vr_xr_stage(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_VR"); int n = e ? atoi(e) : 0; v = n >= 3 ? 3 : n >= 2 ? 2 : n >= 1 ? 1 : 0; }
    return v;
}
int vr_xr_live(void) { return vr_xr_stage() >= 3; }
/* PWR_ALBW_VR_FAKEPOSE=1: stage 2a's maths with a made-up head pose and field of view, no OpenXR (the flat desktop check) */
int vr_xr_fake(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_VR_FAKEPOSE"); v = e && !strcmp(e, "1"); }
    return v;
}
/* PWR_ALBW_VR_FAKEPOSE=base: only the VR presentation (3DS view, the game's own stereo), none of stage 2's writes: the picture to compare stage 2 with */
static int fake_base(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_ALBW_VR_FAKEPOSE"); v = e && !strcmp(e, "base"); } return v; }
/* PWR_ALBW_VR_FAKEPOSE=1 never opens OpenXR (the flat check without a headset), whatever PWR_ALBW_VR says */
int vr_xr_enabled(void) { return vr_xr_stage() >= 1 && !vr_xr_fake(); }
static volatile int g_focus_state = -1;
int vr_xr_focus(void) { return g_focus_state; }
int vr_xr_world(void) { return vr_xr_stage() >= 1 || vr_xr_fake() || fake_base(); }   /* the VR presentation is forced (3DS view, the game's stereo on) */

/* ---------------- the fixed head pose and the fields of view the game is drawn for (stage 2a) ---------------- */
static vr_fixed_t g_fx;
static volatile int g_fx_ready;   /* published after g_fx is complete */
static double g_fx_t;             /* when it was published */
static int g_fx_failed;
static void quat_mat(const float q[4], double R[3][3]) {   /* x y z w -> rotation matrix (columns: right, up, back) */
    double x = q[0], y = q[1], z = q[2], w = q[3], n = sqrt(x * x + y * y + z * z + w * w);
    if (n < 1e-9) { x = y = z = 0; w = 1; n = 1; }
    x /= n; y /= n; z /= n; w /= n;
    R[0][0] = 1 - 2 * (y * y + z * z); R[0][1] = 2 * (x * y - z * w);     R[0][2] = 2 * (x * z + y * w);
    R[1][0] = 2 * (x * y + z * w);     R[1][1] = 1 - 2 * (x * x + z * z); R[1][2] = 2 * (y * z - x * w);
    R[2][0] = 2 * (x * z - y * w);     R[2][1] = 2 * (y * z + x * w);     R[2][2] = 1 - 2 * (x * x + y * y);
}
/* f has the eyes' poses and the headset's tangents; fills the rest, logs, publishes. The game's image is 5:3 (video.c hi_screen): the
   render field fills the headset vertically and overscans sideways (the larger of the headset's height and its width over 5:3), centred
   on the headset's own field's middle, pixels square in tangent space; the layer is submitted with exactly this field. */
static void pose_derive(vr_fixed_t *f, double *dot_out) {
    double qs[4], d = 0;
    for (int i = 0; i < 4; i++) d += (double)f->eye_q[0][i] * f->eye_q[1][i];
    for (int i = 0; i < 4; i++) qs[i] = f->eye_q[0][i] + (d < 0 ? -1.0 : 1.0) * f->eye_q[1][i];
    float qc[4]; for (int i = 0; i < 4; i++) qc[i] = (float)qs[i];
    double R[3][3]; quat_mat(qc, R);
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) f->centre_rot[i * 3 + j] = (float)R[i][j]; f->centre_pos[i] = 0.5f * (f->eye_pos[0][i] + f->eye_pos[1][i]); }
    double dx = f->eye_pos[0][0] - f->eye_pos[1][0], dy = f->eye_pos[0][1] - f->eye_pos[1][1], dz = f->eye_pos[0][2] - f->eye_pos[1][2];
    f->ipd = (float)sqrt(dx * dx + dy * dy + dz * dz);
    double ad = fabs(d) > 1.0 ? 1.0 : fabs(d); f->cant_deg = (float)(2.0 * acos(ad) * 57.29577951308232);
    for (int e = 0; e < 2; e++) {
        const float *t = f->tan_hmd[e];   /* left right up down */
        double hv = t[2] - t[3], hh = t[1] - t[0], H = hv > hh * 3.0 / 5.0 ? hv : hh * 3.0 / 5.0, W = H * 5.0 / 3.0;
        double cx = 0.5 * (t[0] + t[1]), cy = 0.5 * (t[2] + t[3]);
        f->tan_render[e][0] = (float)(cx - W / 2); f->tan_render[e][1] = (float)(cx + W / 2);
        f->tan_render[e][2] = (float)(cy + H / 2); f->tan_render[e][3] = (float)(cy - H / 2);
    }
    if (dot_out) *dot_out = d;
}
static void fixed_finish(vr_fixed_t *f) {
    pose_derive(f, NULL);
    vlog("fixed pose (%s): eyes L (%.4f, %.4f, %.4f) q (%.4f %.4f %.4f %.4f), R (%.4f, %.4f, %.4f) q (%.4f %.4f %.4f %.4f) in LOCAL space; IPD %.1f mm; "
         "displays' relative rotation %.2f deg%s", f->fake ? "FAKE, no headset" : "from xrLocateViews",
         f->eye_pos[0][0], f->eye_pos[0][1], f->eye_pos[0][2], f->eye_q[0][0], f->eye_q[0][1], f->eye_q[0][2], f->eye_q[0][3],
         f->eye_pos[1][0], f->eye_pos[1][1], f->eye_pos[1][2], f->eye_q[1][0], f->eye_q[1][1], f->eye_q[1][2], f->eye_q[1][3],
         f->ipd * 1000.0, f->cant_deg, f->cant_deg > 1.0 ? " (CANTED: the eye views use the middle orientation, a known approximation)" : "");
    for (int e = 0; e < 2; e++) {
        const float *t = f->tan_hmd[e], *r = f->tan_render[e];
        vlog("fixed fov eye %d: headset tangents l %.3f r %.3f u %.3f d %.3f (angles %.1f %.1f %.1f %.1f deg); rendered l %.3f r %.3f u %.3f d %.3f "
             "(%.1f x %.1f deg: fills the headset vertically, overscan sideways, 5:3)", e, t[0], t[1], t[2], t[3],
             atan(t[0]) * 57.29578, atan(t[1]) * 57.29578, atan(t[2]) * 57.29578, atan(t[3]) * 57.29578, r[0], r[1], r[2], r[3],
             (atan(r[1]) - atan(r[0])) * 57.29578, (atan(r[2]) - atan(r[3])) * 57.29578);
    }
    g_fx = *f; g_fx_t = now_s(); __sync_synchronize(); g_fx_ready = 1;
}
int vr_xr_fixed(vr_fixed_t *out) { if (!g_fx_ready) return 0; *out = g_fx; return 1; }
void vr_xr_fake_latch(void) {   /* the made-up head: at the origin, level, looking down -z; the eyes 64 mm apart, 50 degrees each way (2480 x 2480 per eye: the Steam Frame's recommended size) */
    if (g_fx_ready) return;
    vr_fixed_t f; memset(&f, 0, sizeof f); f.fake = 1;
    f.eye_pos[0][0] = -0.032f; f.eye_pos[1][0] = 0.032f; f.eye_q[0][3] = f.eye_q[1][3] = 1.f;
    const char *pe = getenv("PWR_ALBW_VR_FAKEPITCH");   /* degrees the made-up head looks down (default 0: level); the eyes' x axis does not move */
    if (pe && *pe) {
        const double a = atof(pe) * 3.14159265358979 / 180.0;
        for (int e = 0; e < 2; e++) { f.eye_q[e][0] = (float)sin(-a / 2); f.eye_q[e][3] = (float)cos(a / 2); }
    }
    const float tn = (float)tan(50.0 * 3.14159265358979 / 180.0);
    for (int e = 0; e < 2; e++) { f.tan_hmd[e][0] = -tn; f.tan_hmd[e][1] = tn; f.tan_hmd[e][2] = tn; f.tan_hmd[e][3] = -tn; }
    {   /* PWR_ALBW_VR_FAKEFOV=<l,r,u,d> tangents (l and d negative), both eyes; or eight numbers, left eye then right (the headset's, from a log's "fixed fov" lines): a flat check with the headset's field (diagnostic H22) */
        const char *fe = getenv("PWR_ALBW_VR_FAKEFOV"); double v[8];
        if (fe && *fe) {
            const int n = sscanf(fe, "%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7);
            if (n == 4 || n == 8) { for (int e = 0; e < 2; e++) for (int i = 0; i < 4; i++) f.tan_hmd[e][i] = (float)v[n == 8 ? e * 4 + i : i]; vlog("fake head: field of view from PWR_ALBW_VR_FAKEFOV (%d numbers)", n); }
            else vlog("fake head: PWR_ALBW_VR_FAKEFOV ignored (needs l,r,u,d or eight numbers)");
        }
    }
    fixed_finish(&f);
}

/* ---------------- stage 2b: the pose ring, the labels, the numbers ---------------- */
extern int albw_vr2_on(void);       /* albw/vr_camera.cpp: the VR camera is writing (the table view is live) */
extern int albw_vr3_window(void);   /* albw/vr_camera.cpp: P1 has written the view and the restore has not run yet */
extern uint32_t gsp_gx_tag(void);   /* gsp.c: the tag (pose id) of the GX command this thread is running */
#define RING_N 64
static pthread_mutex_t pose_mx = PTHREAD_MUTEX_INITIALIZER;   /* everything below */
static struct { int valid; unsigned seq; double wall; long long xr_time; vr_fixed_t p; } g_latest;   /* the XR thread's newest located views */
static vr_pose_t g_ring[RING_N];
static uint32_t g_ring_next = 1;
static unsigned g_p1_since;             /* P1s since the last top-screen display transfer was queued (a clean pair: 1 before its first transfer, none between its two) */
static volatile uint32_t g_cur_id;      /* the id of the last P1 */
static pthread_t g_p1_thread; static int g_p1_thread_set;
static double g_predict_ms = -1;        /* how far ahead of the XR frame's own display time the views are located */
static void predict_cfg(void) {
    if (g_predict_ms >= 0) return;
    /* Why 45 ms (measured in the FAKEPOSE run of 2026-12-20: a picture reaches the presenter 32 ms after the P1 that began it, the game being two frames ahead of what is shown).
       From P1 to the headset's display: 32 (to the presenter) + ~3 (copy, fence, release) + ~4 (until the next XR frame builds its layers) + ~16 (that XR frame's display time is about
       that far beyond its xrWaitFrame) = ~55 ms. The sample the game reads at P1 was located up to ~8 ms before (avg 4) and predicted for its XR frame's display time, itself ~16 ms
       beyond the locate, plus this H: 4 + 55 = 16 + H, so H = ~43, rounded to 45. The log's "display time of the layer minus the time its pose was predicted for" measures the real
       error: add its average to this value (PWR_ALBW_VR_PREDICT_MS). */
    const char *e = getenv("PWR_ALBW_VR_PREDICT_MS"); double v = e && *e ? atof(e) : 45.0;
    g_predict_ms = v >= 0 && v < 200 ? v : 45.0;
}
static struct {
    unsigned take, take_fixed, reuse; double age_sum, age_max;                  /* P1: poses taken; of them the reference pose (no live sample yet); the same sample again; its age (ms) */
    unsigned loc_ok, loc_bad, fov_dev;                                          /* XR thread: xrLocateViews good / not valid; a headset field of view that moved from the reference one */
    unsigned pair_ok, pair_lr, pair_none, pair_unposed, pair_unclean;                         /* presenter: both eyes the same id / different ids / unlabelled (skipped) / before the VR camera was live (copied unlabelled) */
    unsigned lay_n, lay_match, lay_miss, lay_fallback, lay_repeat, lay_gap;     /* layers submitted: label found in the ring / not / the last labelled views used instead / same id as the layer before / ids never shown */
    double age_loc_sum, age_loc_max, age_p1_sum, age_p1_max, perr_sum, perr_min, perr_max; unsigned perr_n;
    unsigned enq_list, enq_list_win, enq_list_other, enq_xfer, enq_xfer_win, enq_xfer_other, enq_xfer_tag0, xfer_noted;   /* the game's GX queueing, against P1's window and thread */
} LS = { .perr_min = 1e9, .perr_max = -1e9 };
static int g_trace; static unsigned g_trace_n, g_trace_skip;

static void trace_cfg(void) {   /* PWR_ALBW_VR_TRACE=<n>: the order of P1, the restore and the game's GX commands: 600 events after the first n (1 = from the start) */
    static int done; if (done) return; done = 1;
    const char *e = getenv("PWR_ALBW_VR_TRACE"); const int v = e ? atoi(e) : 0;
    g_trace = v > 0; g_trace_skip = v > 1 ? (unsigned)v : 0;
}
void vr_xr_trace(const char *what) {
    trace_cfg();
    if (!g_trace) return;
    if (g_trace_skip) { g_trace_skip--; return; }
    if (g_trace_n >= 600) return;
    g_trace_n++;
    fprintf(stderr, "vr: trace %u: %s (current id %u)\n", g_trace_n, what, g_cur_id);
}
uint32_t vr_label_current(void) { return g_cur_id; }

static int ring_get(uint32_t id, vr_pose_t *o) {   /* pose_mx held */
    if (!id || g_ring[id % RING_N].id != id) return 0;
    *o = g_ring[id % RING_N]; return 1;
}
/* H58 (the HUD's world panel, pica_vk.c): the pose of the GX command being run = the pose id it was tagged with at P1 = the one its world draws were made for. 1 and the pose; 0 = no id or already out of the ring */
int vr_xr_pose_of_cmd(vr_pose_t *out) {
    const uint32_t id = gsp_gx_tag() & 0xFFFFFFu; int ok;
    pthread_mutex_lock(&pose_mx); ok = ring_get(id, out); pthread_mutex_unlock(&pose_mx);
    return ok;
}
static void mat_quat(const double R[3][3], float q[4]) {
    double tr = R[0][0] + R[1][1] + R[2][2], x, y, z, w;
    if (tr > 0) { double s = sqrt(tr + 1.0) * 2; w = 0.25 * s; x = (R[2][1] - R[1][2]) / s; y = (R[0][2] - R[2][0]) / s; z = (R[1][0] - R[0][1]) / s; }
    else if (R[0][0] > R[1][1] && R[0][0] > R[2][2]) { double s = sqrt(1.0 + R[0][0] - R[1][1] - R[2][2]) * 2; w = (R[2][1] - R[1][2]) / s; x = 0.25 * s; y = (R[0][1] + R[1][0]) / s; z = (R[0][2] + R[2][0]) / s; }
    else if (R[1][1] > R[2][2]) { double s = sqrt(1.0 + R[1][1] - R[0][0] - R[2][2]) * 2; w = (R[0][2] - R[2][0]) / s; x = (R[0][1] + R[1][0]) / s; y = 0.25 * s; z = (R[1][2] + R[2][1]) / s; }
    else { double s = sqrt(1.0 + R[2][2] - R[0][0] - R[1][1]) * 2; w = (R[1][0] - R[0][1]) / s; x = (R[0][2] + R[2][0]) / s; y = (R[1][2] + R[2][1]) / s; z = 0.25 * s; }
    q[0] = (float)x; q[1] = (float)y; q[2] = (float)z; q[3] = (float)w;
}

/* PWR_ALBW_VR_FAKEPOSE=1 with PWR_ALBW_VR=3: a made-up head that turns about the reference head's middle. PWR_ALBW_VR_FAKESWEEP=<yaw amplitude deg>,<pitch min>,<pitch max>,<period s>
   (default 60,-50,0,10: yaw sin(2 pi t / T), pitch between min and max with period 1.37 T, so the two never repeat together; yaw + is left, pitch - is down);
   PWR_ALBW_VR_FAKEHOLD=<yaw>,<pitch>[,<roll deg>[,<x>,<y>,<z> metres, tracking space]] holds one head angle (screenshots); H52: the roll turns about the head's own view axis.
   PWR_ALBW_VR_FAKESWEEP's optional 5th number is a roll amplitude in degrees (roll sin(2 pi t / (T * 0.81)); default 0). */
static struct { int init, hold; double yaw_amp, pmin, pmax, period, hyaw, hpitch, hroll, hpos[3], roll_amp, t0; double last_yaw, last_pitch, last_roll; } FK;
static void fake_cfg(void) {
    if (FK.init) return; FK.init = 1;
    FK.yaw_amp = 60; FK.pmin = -50; FK.pmax = 0; FK.period = 10;
    const char *e = getenv("PWR_ALBW_VR_FAKESWEEP");
    if (e && *e) { double a, b, c, d, r = 0; if (sscanf(e, "%lf,%lf,%lf,%lf,%lf", &a, &b, &c, &d, &r) >= 4 && d > 0.5) { FK.yaw_amp = a; FK.pmin = b; FK.pmax = c; FK.period = d; FK.roll_amp = r; } }
    e = getenv("PWR_ALBW_VR_FAKEHOLD");
    if (e && *e) { double a, b, r = 0, x = 0, y = 0, z = 0; if (sscanf(e, "%lf,%lf,%lf,%lf,%lf,%lf", &a, &b, &r, &x, &y, &z) >= 2) { FK.hold = 1; FK.hyaw = a; FK.hpitch = b; FK.hroll = r; FK.hpos[0] = x; FK.hpos[1] = y; FK.hpos[2] = z; } }
    FK.t0 = now_s();
    if (FK.hold) vlog("fake head: held at yaw %.1f deg (+ left), pitch %.1f deg (- down), roll %.1f deg, shift %.2f %.2f %.2f m from the reference pose (PWR_ALBW_VR_FAKEHOLD)", FK.hyaw, FK.hpitch, FK.hroll, FK.hpos[0], FK.hpos[1], FK.hpos[2]);
    else vlog("fake head: sweeps yaw +-%.1f deg (period %.1f s), pitch %.1f .. %.1f deg (period %.1f s), roll +-%.1f deg (PWR_ALBW_VR_FAKESWEEP)", FK.yaw_amp, FK.period, FK.pmin, FK.pmax, FK.period * 1.37, FK.roll_amp);
}
static void fake_pose(double now, vr_fixed_t *p) {
    fake_cfg();
    const double D2R = 3.14159265358979 / 180.0, t = now - FK.t0;
    double yaw, pitch, roll = 0;
    {   /* (a test) PWR_ALBW_VR_FAKESCRIPT=<s>:<yaw>,<pitch>,<x m>;... : the held head moved at those times on the test clock (the screenshots') */
        extern double albw_test_clock(double t0);
        const char *q = getenv("PWR_ALBW_VR_FAKESCRIPT");
        if (FK.hold && q) {
            const double tt = albw_test_clock(FK.t0);
            /* (LEDGEFIX: ,<y m>,<z m>,<roll> may follow, so one run can take several views) */
            while (*q) { double at, a, b, x, y, z, r; const int k = sscanf(q, "%lf:%lf,%lf,%lf,%lf,%lf,%lf", &at, &a, &b, &x, &y, &z, &r); if (k < 4 || at > tt) break; FK.hyaw = a; FK.hpitch = b; FK.hpos[0] = x; if (k >= 6) { FK.hpos[1] = y; FK.hpos[2] = z; } if (k >= 7) FK.hroll = r; const char *n = strchr(q, ';'); if (!n) break; q = n + 1; }
        }
    }
    if (FK.hold) { yaw = FK.hyaw; pitch = FK.hpitch; roll = FK.hroll; }
    else { yaw = FK.yaw_amp * sin(2 * 3.14159265358979 * t / FK.period); pitch = 0.5 * (FK.pmin + FK.pmax) + 0.5 * (FK.pmax - FK.pmin) * sin(2 * 3.14159265358979 * t / (FK.period * 1.37)); }
    if (!FK.hold && FK.roll_amp != 0) roll = FK.roll_amp * sin(2 * 3.14159265358979 * t / (FK.period * 0.81));
    FK.last_yaw = yaw; FK.last_pitch = pitch; FK.last_roll = roll;
    const double cr = cos(roll * D2R), sr = sin(roll * D2R);
    const double Rz[3][3] = { { cr, -sr, 0 }, { sr, cr, 0 }, { 0, 0, 1 } };
    const double cy = cos(yaw * D2R), sy = sin(yaw * D2R), cp = cos(pitch * D2R), sp = sin(pitch * D2R);
    const double Ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } }, Rx[3][3] = { { 1, 0, 0 }, { 0, cp, -sp }, { 0, sp, cp } };
    double Rr[3][3], A[3][3], R[3][3];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) Rr[i][j] = g_fx.centre_rot[i * 3 + j];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) A[i][j] = Ry[i][0] * Rx[0][j] + Ry[i][1] * Rx[1][j] + Ry[i][2] * Rx[2][j];
    double B[3][3];   /* the reference head's own axes, rolled about its view axis (columns of Rr are right, up, back) */
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) B[i][j] = Rr[i][0] * Rz[0][j] + Rr[i][1] * Rz[1][j] + Rr[i][2] * Rz[2][j];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) R[i][j] = A[i][0] * B[0][j] + A[i][1] * B[1][j] + A[i][2] * B[2][j];
    *p = g_fx;
    float q[4]; mat_quat(R, q);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) p->centre_rot[i * 3 + j] = (float)R[i][j];
    for (int e = 0; e < 2; e++) {
        double loc[3];   /* the eye's place in the reference head's frame, turned with the head */
        for (int i = 0; i < 3; i++) loc[i] = Rr[0][i] * (g_fx.eye_pos[e][0] - g_fx.centre_pos[0]) + Rr[1][i] * (g_fx.eye_pos[e][1] - g_fx.centre_pos[1]) + Rr[2][i] * (g_fx.eye_pos[e][2] - g_fx.centre_pos[2]);
        for (int i = 0; i < 3; i++) p->eye_pos[e][i] = g_fx.centre_pos[i] + (float)(R[i][0] * loc[0] + R[i][1] * loc[1] + R[i][2] * loc[2]);
        for (int i = 0; i < 4; i++) p->eye_q[e][i] = q[i];
        if (FK.hold) for (int i = 0; i < 3; i++) p->eye_pos[e][i] += (float)FK.hpos[i];
    }
    if (FK.hold) for (int i = 0; i < 3; i++) p->centre_pos[i] += (float)FK.hpos[i];
    p->cant_deg = 0;
}

int vr_xr_fake_angles(double *yaw, double *pitch) { if (!vr_xr_fake()) return 0; *yaw = FK.last_yaw; *pitch = FK.last_pitch; return 1; }

/* P1 (the game thread): the newest sample into the ring. 0 = no reference pose yet. */
uint32_t vr_xr_pose_take(vr_pose_t *out) {
    static unsigned last_seq, fake_seq, n; static int told;
    trace_cfg(); predict_cfg();
    if (!g_fx_ready) return 0;
    const double now = now_s();
    vr_pose_t s; memset(&s, 0, sizeof s);
    unsigned seq = 0; int fixed = 0;
    if (vr_xr_fake()) { fake_pose(now, &s.p); s.wall_sample = now; seq = ++fake_seq; }
    else {
        pthread_mutex_lock(&pose_mx);
        if (g_latest.valid) { s.p = g_latest.p; s.wall_sample = g_latest.wall; s.xr_time = g_latest.xr_time; seq = g_latest.seq; }
        else { s.p = g_fx; s.wall_sample = g_fx_t; fixed = 1; }
        pthread_mutex_unlock(&pose_mx);
    }
    s.wall_p1 = now;
    pthread_mutex_lock(&pose_mx);
    s.id = g_ring_next++;
    g_ring[s.id % RING_N] = s;
    g_cur_id = s.id; g_p1_thread = pthread_self(); g_p1_thread_set = 1; g_p1_since++;
    LS.take++; if (fixed) LS.take_fixed++; else if (seq == last_seq) LS.reuse++;
    last_seq = seq;
    const double age = (now - s.wall_sample) * 1000.0; LS.age_sum += age; if (age > LS.age_max) LS.age_max = age;
    pthread_mutex_unlock(&pose_mx);
    n++;
    if (!told) { told = 1; vlog("pose ring: first pose id %u taken at P1 (%s; ring of %d; the views are located %.0f ms ahead of each XR frame's display time, PWR_ALBW_VR_PREDICT_MS)", s.id,
                                 vr_xr_fake() ? "FAKEPOSE: made-up head, no OpenXR" : fixed ? "the reference pose: no live sample yet" : "a live sample", RING_N, g_predict_ms); }
    if (vr_xr_fake() && (n <= 2 || n % 120 == 0)) vlog("fake head at id %u: yaw %.1f deg (+ left), pitch %.1f deg (- down), roll %.1f deg", s.id, FK.last_yaw, FK.last_pitch, FK.last_roll);
    if (g_trace) { char b[64]; snprintf(b, sizeof b, "P1 takes pose id %u", s.id); vr_xr_trace(b); }
    *out = s;
    return s.id;
}

/* ---- the labels of the top screen's framebuffers: address -> the id of the display transfer that last filled it ---- */
#define LBL_N 16
static struct { uint32_t addr, id, d; } g_lbl[LBL_N];   /* d: the P1s between this transfer's queueing and the one before it */
static pthread_mutex_t lbl_mx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_pair_id;   /* the id of the pair the presenter is copying now (the release records it) */
void vr_label_note_transfer(uint32_t out) {   /* the GX thread (or the game's own, inline) in pica_vk_display_transfer, scan lock held */
    if (!vr_xr_live()) return;
    const uint32_t tag = gsp_gx_tag() & 0xFFFFFFu, dd = gsp_gx_tag() >> 24;
    pthread_mutex_lock(&lbl_mx);
    int k = -1; static unsigned rr;
    for (int i = 0; i < LBL_N; i++) if (g_lbl[i].addr == out) { k = i; break; }
    if (k < 0) k = (int)(rr++ % LBL_N);
    g_lbl[k].addr = out; g_lbl[k].id = tag; g_lbl[k].d = dd;
    pthread_mutex_unlock(&lbl_mx);
    pthread_mutex_lock(&pose_mx); LS.xfer_noted++; pthread_mutex_unlock(&pose_mx);
    if (g_trace) { char b[96]; snprintf(b, sizeof b, "display transfer into %08x done: labelled with the tag %u", out, tag); vr_xr_trace(b); }
}
static uint32_t label_of(uint32_t addr, uint32_t *d) {
    uint32_t id = 0;
    pthread_mutex_lock(&lbl_mx);
    for (int i = 0; i < LBL_N; i++) if (g_lbl[i].addr == addr) { id = g_lbl[i].id; *d = g_lbl[i].d; break; }
    pthread_mutex_unlock(&lbl_mx);
    return id;
}
/* The game thread (or the interrupt thread) queues a GX command; cur = the pose id current when the hook was entered (before it waited for room in the queue). Returns the tag
   for the command's queue slot: the id, and for a top-screen display transfer also (high byte) how many P1s came since the previous such transfer. */
uint32_t vr_label_enqueue(uint32_t type, int top_transfer, uint32_t cur) {
    uint32_t tag = cur & 0xFFFFFFu;
    if (type != 1 && !top_transfer) return tag;
    pthread_mutex_lock(&pose_mx);
    const int win = albw_vr3_window(), other = g_p1_thread_set && !pthread_equal(g_p1_thread, pthread_self());
    if (type == 1) { LS.enq_list++; LS.enq_list_win += win; LS.enq_list_other += other; }
    else { LS.enq_xfer++; LS.enq_xfer_win += win; LS.enq_xfer_other += other; if (!cur) LS.enq_xfer_tag0++; tag |= (g_p1_since > 255 ? 255u : g_p1_since) << 24; g_p1_since = 0; }
    pthread_mutex_unlock(&pose_mx);
    if (g_trace) { char b[96]; snprintf(b, sizeof b, "GX %s queued (P1 window %s, %s thread, tag %u, P1s since the last transfer %u)", type == 1 ? "command list" : "top-screen display transfer", win ? "open" : "closed", other ? "another" : "P1's", tag & 0xFFFFFFu, tag >> 24); vr_xr_trace(b); }
    return tag;
}

/* a layer was (or, in FAKEPOSE, would have been) submitted with the label id: look it up in the ring and count. disp: the layer's XrTime (0 = FAKEPOSE) */
static int layer_account(uint32_t id, long long disp, vr_pose_t *e) {
    static uint32_t prev;
    const double now = now_s();
    pthread_mutex_lock(&pose_mx);
    LS.lay_n++;
    const int found = ring_get(id, e);
    if (found) {
        LS.lay_match++;
        const double a = (now - e->wall_sample) * 1000.0, b = (now - e->wall_p1) * 1000.0;
        LS.age_loc_sum += a; if (a > LS.age_loc_max) LS.age_loc_max = a;
        LS.age_p1_sum += b; if (b > LS.age_p1_max) LS.age_p1_max = b;
        if (disp && e->xr_time) { const double pe = (double)(disp - e->xr_time) / 1e6; LS.perr_sum += pe; LS.perr_n++; if (pe < LS.perr_min) LS.perr_min = pe; if (pe > LS.perr_max) LS.perr_max = pe; }
    } else LS.lay_miss++;
    if (id == prev) LS.lay_repeat++; else if (prev && id > prev + 1) LS.lay_gap += id - prev - 1;
    prev = id;
    pthread_mutex_unlock(&pose_mx);
    return found;
}
static void label_stats_print(const char *who, double secs) {
    pthread_mutex_lock(&pose_mx);
    const unsigned tk = LS.take;
    vlog("labels (%s, %.1f s): pairs seen by the presenter: clean (same id on both eyes, one P1 then the two transfers) %u, different ids %u (skipped), same id but a P1 missing or extra around the transfers %u (skipped), unlabelled while posed %u (skipped), before the VR camera was live %u (copied, no label)",
         who, secs, LS.pair_ok, LS.pair_lr, LS.pair_unclean, LS.pair_none, LS.pair_unposed);
    vlog("labels: layers %u: label found in the ring %u (%.1f%%), not found %u (used the last labelled views instead %u); repeated the layer before %u; ids never shown %u",
         LS.lay_n, LS.lay_match, LS.lay_n ? 100.0 * LS.lay_match / LS.lay_n : 0.0, LS.lay_miss, LS.lay_fallback, LS.lay_repeat, LS.lay_gap);
    vlog("pose age at submit (ms, avg/max): since located %.1f/%.1f, since P1 (the game began that frame) %.1f/%.1f; display time of the layer minus the time its pose was predicted for (ms, avg [min..max]): %.1f [%.1f..%.1f] (%u layers)",
         LS.lay_match ? LS.age_loc_sum / LS.lay_match : 0.0, LS.age_loc_max, LS.lay_match ? LS.age_p1_sum / LS.lay_match : 0.0, LS.age_p1_max,
         LS.perr_n ? LS.perr_sum / LS.perr_n : 0.0, LS.perr_n ? LS.perr_min : 0.0, LS.perr_n ? LS.perr_max : 0.0, LS.perr_n);
    vlog("poses: %u taken at P1 (%u the reference pose, no live sample yet; %u the same sample as the P1 before), sample age at P1 avg %.1f max %.1f ms; located %u ok, %u not valid, %u fields of view moved from the reference",
         tk, LS.take_fixed, LS.reuse, tk ? LS.age_sum / tk : 0.0, LS.age_max, LS.loc_ok, LS.loc_bad, LS.fov_dev);
    vlog("order: command lists queued %u (inside P1's window %u, on another thread %u), top-screen display transfers queued %u (inside the window %u, another thread %u, with no pose id yet %u), labelled by the GX side %u",
         LS.enq_list, LS.enq_list_win, LS.enq_list_other, LS.enq_xfer, LS.enq_xfer_win, LS.enq_xfer_other, LS.enq_xfer_tag0, LS.xfer_noted);
    memset(&LS, 0, sizeof LS); LS.perr_min = 1e9; LS.perr_max = -1e9;
    pthread_mutex_unlock(&pose_mx);
}

int vr_xr_label_pair(uint32_t aL, uint32_t aR) {
    static unsigned n; static double t_last;
    uint32_t dl = 0, dr = 0;
    const uint32_t l = label_of(aL, &dl), r = label_of(aR, &dr);
    const int posed = albw_vr2_on();
    int go = 1;
    pthread_mutex_lock(&pose_mx);
    if (!posed) { LS.pair_unposed++; g_pair_id = 0; }
    else if (!l || !r) { LS.pair_none++; go = 0; }
    else if (l != r) { LS.pair_lr++; go = 0; }
    else if (dl + dr != 1) { LS.pair_unclean++; go = 0; }   /* the same id, but not one P1 then both transfers: a P1 (another pose) came in between, or none, so the pictures may mix two poses */
    else { LS.pair_ok++; g_pair_id = l; }
    pthread_mutex_unlock(&pose_mx);
    if (!go) vr_xr_pic_skip(VR_SKIP_LABEL);
    if (g_trace) { char b[96]; snprintf(b, sizeof b, "presenter: eye framebuffers %08x/%08x carry ids %u/%u (P1s before the transfers %u/%u): %s", aL, aR, l, r, dl, dr, go ? "copied" : "skipped"); vr_xr_trace(b); }
    if (vr_xr_fake()) {   /* no OpenXR: the pair stands for the layer that would be submitted */
        vr_pose_t e;
        if (go && l) layer_account(l, 0, &e);
        if (++n % 300 == 0) { const double t = now_s(); label_stats_print("FAKEPOSE, per 300 presented frames", t_last ? t - t_last : 0.0); t_last = t; }
    }
    return go;
}

/* ---------------- loading the runtime ---------------- */
#ifdef _WIN32
typedef HMODULE lib_t;
static lib_t lib_open(const char *p) { return LoadLibraryExA(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH); }
static void *lib_sym(lib_t l, const char *n) { return (void *)GetProcAddress(l, n); }
#else
typedef void *lib_t;
static lib_t lib_open(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(lib_t l, const char *n) { return dlsym(l, n); }
#endif

/* "library_path" value of a runtime manifest (unescapes \\ \/ \"); returns 0 on success */
static int json_library_path(const char *json, char *out, size_t cap) {
    const char *p = strstr(json, "\"library_path\"");
    if (!p) return -1;
    p = strchr(p + 14, ':'); if (!p) return -1;
    p = strchr(p, '"'); if (!p) return -1;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
    return n ? 0 : -1;
}

static int load_runtime(void) {
    char dllpath[1024] = "", exedir[1024] = "";
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, exedir, sizeof exedir);
    if (n > 0 && n < sizeof exedir) { char *s = strrchr(exedir, '\\'); if (s) *s = 0; } else exedir[0] = 0;
    if (exedir[0]) {
        snprintf(dllpath, sizeof dllpath, "%s\\openxr_loader.dll", exedir);
        DWORD at = GetFileAttributesA(dllpath);
        if (at != INVALID_FILE_ATTRIBUTES) {
            lib_t l = lib_open(dllpath);
            xr_gipa = l ? (PFN_xrGetInstanceProcAddr)lib_sym(l, "xrGetInstanceProcAddr") : NULL;
            if (xr_gipa) { vlog("loader: using openxr_loader.dll beside the exe: %s", dllpath); return 0; }
            vlog("loader: %s exists but did not load or has no xrGetInstanceProcAddr (error %lu); trying the active runtime", dllpath, (unsigned long)GetLastError());
        }
    }
#endif
    char json[1024] = "";
    const char *env = getenv("XR_RUNTIME_JSON");
    if (env && *env) { snprintf(json, sizeof json, "%s", env); vlog("loader: runtime manifest from XR_RUNTIME_JSON: %s", json); }
#ifdef _WIN32
    else {
        HKEY k; DWORD sz = sizeof json - 1, type = 0;
        LONG e = RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1", 0, KEY_READ | KEY_WOW64_64KEY, &k);
        if (e == ERROR_SUCCESS) {
            e = RegQueryValueExA(k, "ActiveRuntime", NULL, &type, (BYTE *)json, &sz);
            RegCloseKey(k);
            if (e == ERROR_SUCCESS && type == REG_SZ) json[sz < sizeof json ? sz : sizeof json - 1] = 0; else json[0] = 0;
        }
        if (!json[0]) { vlog("loader: FAILED: no ActiveRuntime in HKLM\\SOFTWARE\\Khronos\\OpenXR\\1 (registry error %ld)", (long)e); return -1; }
        vlog("loader: ActiveRuntime manifest: %s", json);
    }
#else
    else { vlog("loader: FAILED: set XR_RUNTIME_JSON (no registry on this platform)"); return -1; }
#endif
    FILE *f = fopen(json, "rb");
    if (!f) { vlog("loader: FAILED: cannot open manifest %s", json); return -1; }
    char *buf = calloc(1, 65536); size_t rd = fread(buf, 1, 65535, f); fclose(f); (void)rd;
    char lp[1024];
    int pe = json_library_path(buf, lp, sizeof lp);
    free(buf);
    if (pe) { vlog("loader: FAILED: no runtime.library_path in %s", json); return -1; }
    int absolute = lp[0] == '/' || lp[0] == '\\' || (lp[0] && lp[1] == ':');
    if (absolute) snprintf(dllpath, sizeof dllpath, "%s", lp);
    else {
        char dir[1024]; snprintf(dir, sizeof dir, "%s", json);
        char *s = strrchr(dir, '\\'), *s2 = strrchr(dir, '/'); if (s2 > s) s = s2;
        if (s) *s = 0; else strcpy(dir, ".");
        snprintf(dllpath, sizeof dllpath, "%s\\%s", dir, lp);
    }
    lib_t l = lib_open(dllpath);
    if (!l) {
#ifdef _WIN32
        vlog("loader: FAILED: LoadLibrary(%s) error %lu", dllpath, (unsigned long)GetLastError());
#else
        vlog("loader: FAILED: dlopen(%s)", dllpath);
#endif
        return -1;
    }
    PFN_xrNegotiateLoaderRuntimeInterface neg = (PFN_xrNegotiateLoaderRuntimeInterface)lib_sym(l, "xrNegotiateLoaderRuntimeInterface");
    if (!neg) { vlog("loader: FAILED: %s has no xrNegotiateLoaderRuntimeInterface", dllpath); return -1; }
    XrNegotiateLoaderInfo li; memset(&li, 0, sizeof li);
    li.structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO; li.structVersion = XR_LOADER_INFO_STRUCT_VERSION; li.structSize = sizeof li;
    li.minInterfaceVersion = 1; li.maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    li.minApiVersion = XR_MAKE_VERSION(1, 0, 0); li.maxApiVersion = XR_MAKE_VERSION(1, 0x3ff, 0xfff);
    XrNegotiateRuntimeRequest rq; memset(&rq, 0, sizeof rq);
    rq.structType = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST; rq.structVersion = XR_RUNTIME_INFO_STRUCT_VERSION; rq.structSize = sizeof rq;
    XrResult r = neg(&li, &rq);
    if (r != XR_SUCCESS || !rq.getInstanceProcAddr) { vlog("loader: FAILED: xrNegotiateLoaderRuntimeInterface in %s returned %d", dllpath, (int)r); return -1; }
    xr_gipa = rq.getInstanceProcAddr;
    vlog("loader: negotiated with the runtime DLL %s (interface version %u, API %u.%u.%u)", dllpath, rq.runtimeInterfaceVersion,
         XR_VERSION_MAJOR(rq.runtimeApiVersion), XR_VERSION_MINOR(rq.runtimeApiVersion), XR_VERSION_PATCH(rq.runtimeApiVersion));
    return 0;
}

static int load_global_procs(void) {   /* before the instance exists */
    if (xr_gipa(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction *)&xrEnumerateInstanceExtensionProperties) != XR_SUCCESS ||
        xr_gipa(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction *)&xrCreateInstance) != XR_SUCCESS) {
        vlog("init: FAILED: runtime has no xrCreateInstance / xrEnumerateInstanceExtensionProperties"); return -1;
    }
    return 0;
}
static int load_instance_procs(void) {
    int bad = 0;
#define X(n) if (strcmp(#n, "xrEnumerateInstanceExtensionProperties") && strcmp(#n, "xrCreateInstance") && \
                 xr_gipa(g_inst, #n, (PFN_xrVoidFunction *)&n) != XR_SUCCESS) { vlog("init: FAILED: runtime has no %s", #n); bad = 1; }
    PFN_LIST(X)
#undef X
    return bad ? -1 : 0;
}

/* ---------------- the instance ---------------- */
void vr_xr_abort(void) {
    if (g_inst && xrDestroyInstance) xrDestroyInstance(g_inst);
    g_inst = XR_NULL_HANDLE; g_active = 0;
    vlog("abort: OpenXR host given up, the game continues flat");
}

static void list_switches(void) {   /* F0 lesson 10: stale switches confounded runs */
    char b[1024]; size_t o = 0; b[0] = 0;
    for (char **e = environ; e && *e; e++)
        if (!strncmp(*e, "PWR_ALBW_VR", 11) && o < sizeof b - 160) o += (size_t)snprintf(b + o, sizeof b - o, "%s%s", o ? " " : "", *e);
    vlog("switches: %s", o ? b : "(none)");
}

int vr_xr_init(void) {
    { const char *e = getenv("PWR_ALBW_VR_PACE_LOG"); g_pace = e && !strcmp(e, "1"); }
    if (g_pace) fprintf(stderr, "vr pace: log on (PWR_ALBW_VR_PACE_LOG=1)\n");
    if (!vr_xr_enabled()) return -1;
    if (g_active) return 0;
    list_switches();
    vlog("PWR_ALBW_VR=%d: starting the OpenXR host (%s); PWR_ALBW_VR_IGNORE_VKMAX=%s", vr_xr_stage(),
         vr_xr_stage() >= 3 ? "stage 2b: session, the game drawn for the live head pose (a pose ring, every picture labelled with the pose it was drawn for), projection layer submitted with the labelled poses"
                            : vr_xr_stage() >= 2 ? "stage 2a: session, the game drawn for the headset's own views and fields of view, head pose fixed at first focus, projection layer"
                            : "stage 1: session, the game's eye images on quad layers",
         getenv("PWR_ALBW_VR_IGNORE_VKMAX") && !strcmp(getenv("PWR_ALBW_VR_IGNORE_VKMAX"), "1") ? "1 (on)" : "off");
    if (!g_loaded) { if (load_runtime() || load_global_procs()) { vlog("init: FAILED: no OpenXR runtime; the game continues flat"); return -1; } g_loaded = 1; }
    uint32_t ne = 0; int have = 0;
    XrResult r = xrEnumerateInstanceExtensionProperties(NULL, 0, &ne, NULL);
    if (r == XR_SUCCESS && ne) {
        XrExtensionProperties *ep = calloc(ne, sizeof *ep);
        for (uint32_t i = 0; i < ne; i++) ep[i].type = XR_TYPE_EXTENSION_PROPERTIES;
        if (xrEnumerateInstanceExtensionProperties(NULL, ne, &ne, ep) == XR_SUCCESS)
            for (uint32_t i = 0; i < ne; i++) if (!strcmp(ep[i].extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME)) have = 1;
        free(ep);
    }
    vlog("init: runtime lists %u instance extensions; %s %s", ne, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, have ? "present" : "MISSING");
    if (!have) { vlog("init: FAILED (XrResult of the extension list: %s); the game continues flat", rs(r)); return -1; }
    const char *exts[] = { XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME };
    XrInstanceCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.type = XR_TYPE_INSTANCE_CREATE_INFO;
    snprintf(ci.applicationInfo.applicationName, sizeof ci.applicationInfo.applicationName, "albsVR");
    ci.applicationInfo.applicationVersion = 1;
    snprintf(ci.applicationInfo.engineName, sizeof ci.applicationInfo.engineName, "albs-vr");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = 1; ci.enabledExtensionNames = exts;
    r = xrCreateInstance(&ci, &g_inst);
    if (r != XR_SUCCESS) { vlog("init: FAILED xrCreateInstance: %s; the game continues flat", rs(r)); g_inst = XR_NULL_HANDLE; return -1; }
    if (load_instance_procs()) { vr_xr_abort(); return -1; }
    XrInstanceProperties ip = { XR_TYPE_INSTANCE_PROPERTIES };
    r = xrGetInstanceProperties(g_inst, &ip);
    vlog("init: xrCreateInstance OK; runtime \"%s\" %u.%u.%u (xrGetInstanceProperties: %s)", ip.runtimeName,
         XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion), rs(r));
    XrSystemGetInfo si = { XR_TYPE_SYSTEM_GET_INFO }; si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    r = xrGetSystem(g_inst, &si, &g_sys);
    if (r != XR_SUCCESS) { vlog("init: FAILED xrGetSystem (HMD): %s; the game continues flat", rs(r)); vr_xr_abort(); return -1; }
    XrSystemProperties sp = { XR_TYPE_SYSTEM_PROPERTIES };
    r = xrGetSystemProperties(g_inst, g_sys, &sp);
    vlog("init: xrGetSystem OK; system \"%s\" (xrGetSystemProperties: %s)", r == XR_SUCCESS ? sp.systemName : "?", rs(r));
    g_req.type = XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR;
    r = xrGetVulkanGraphicsRequirements2KHR(g_inst, g_sys, &g_req);
    if (r != XR_SUCCESS) { vlog("init: FAILED xrGetVulkanGraphicsRequirements2KHR: %s; the game continues flat", rs(r)); vr_xr_abort(); return -1; }
    vlog("init: runtime accepts Vulkan %u.%u.%u to %u.%u.%u", XR_VERSION_MAJOR(g_req.minApiVersionSupported), XR_VERSION_MINOR(g_req.minApiVersionSupported),
         XR_VERSION_PATCH(g_req.minApiVersionSupported), XR_VERSION_MAJOR(g_req.maxApiVersionSupported), XR_VERSION_MINOR(g_req.maxApiVersionSupported),
         XR_VERSION_PATCH(g_req.maxApiVersionSupported));
    uint32_t nv = 0;
    r = xrEnumerateViewConfigurationViews(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &nv, NULL);
    if (r == XR_SUCCESS && nv) {
        XrViewConfigurationView *v = calloc(nv, sizeof *v);
        for (uint32_t i = 0; i < nv; i++) v[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
        r = xrEnumerateViewConfigurationViews(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, nv, &nv, v);
        if (r == XR_SUCCESS)
            for (uint32_t i = 0; i < nv; i++)
                vlog("init: stereo view %u: recommended %ux%u, max %ux%u, recommended samples %u, max swapchain samples %u", i, v[i].recommendedImageRectWidth,
                     v[i].recommendedImageRectHeight, v[i].maxImageRectWidth, v[i].maxImageRectHeight, v[i].recommendedSwapchainSampleCount, v[i].maxSwapchainSampleCount);
        free(v);
    }
    if (r != XR_SUCCESS || !nv) vlog("init: xrEnumerateViewConfigurationViews(stereo): %s, %u views", rs(r), nv);
    uint32_t nb = 0; XrEnvironmentBlendMode bm[8];
    r = xrEnumerateEnvironmentBlendModes(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &nb, bm);
    if (r == XR_SUCCESS && nb) {
        int op = 0; char s[128] = ""; size_t o = 0;
        for (uint32_t i = 0; i < nb && o < 100; i++) { o += (size_t)snprintf(s + o, sizeof s - o, "%s%d", i ? "," : "", (int)bm[i]); if (bm[i] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE) op = 1; }
        g_blend = op ? XR_ENVIRONMENT_BLEND_MODE_OPAQUE : bm[0];
        vlog("init: blend modes [%s] (1=opaque 2=additive 3=alpha); using %d", s, (int)g_blend);
    } else vlog("init: xrEnumerateEnvironmentBlendModes: %s (%u modes); using opaque", rs(r), nb);
    g_active = 1;
    vlog("init: done");
    return 0;
}

/* ---------------- Vulkan through the runtime ---------------- */
VkResult vr_xr_create_vk_instance(const VkInstanceCreateInfo *ci, VkInstance *out) {
    if (!g_active) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t ours = ci->pApplicationInfo ? ci->pApplicationInfo->apiVersion : VK_API_VERSION_1_0;
    uint64_t o = VK_VERSION_MAJOR(ours) * 1000000ull + VK_VERSION_MINOR(ours) * 1000ull;   /* a Vulkan version: VK_ macros, not XR_ (bit layouts differ) */
    uint64_t mn = XR_VERSION_MAJOR(g_req.minApiVersionSupported) * 1000000ull + XR_VERSION_MINOR(g_req.minApiVersionSupported) * 1000ull;
    uint64_t mx = XR_VERSION_MAJOR(g_req.maxApiVersionSupported) * 1000000ull + XR_VERSION_MINOR(g_req.maxApiVersionSupported) * 1000ull;
    int ok = o >= mn && o <= mx;
    vlog("vulkan: our apiVersion %u.%u.%u vs runtime range %u.%u to %u.%u: %s", VK_VERSION_MAJOR(ours), VK_VERSION_MINOR(ours), VK_VERSION_PATCH(ours),
         XR_VERSION_MAJOR(g_req.minApiVersionSupported), XR_VERSION_MINOR(g_req.minApiVersionSupported), XR_VERSION_MAJOR(g_req.maxApiVersionSupported),
         XR_VERSION_MINOR(g_req.maxApiVersionSupported), ok ? "inside" : "OUTSIDE (falling back to flat)");
    if (!ok) {
        const char *e = getenv("PWR_ALBW_VR_IGNORE_VKMAX");
        if (e && !strcmp(e, "1") && o > mx) vlog("vulkan: above the runtime's max; PWR_ALBW_VR_IGNORE_VKMAX=1: trying anyway");   /* only the upper bound is waived */
        else return VK_ERROR_INCOMPATIBLE_DRIVER;
    }
    XrVulkanInstanceCreateInfoKHR xi; memset(&xi, 0, sizeof xi);
    xi.type = XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR; xi.systemId = g_sys; xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr; xi.vulkanCreateInfo = ci;
    VkResult vr = VK_SUCCESS;
    XrResult r = xrCreateVulkanInstanceKHR(g_inst, &xi, out, &vr);
    vlog("vulkan: xrCreateVulkanInstanceKHR: %s, VkResult %d", rs(r), (int)vr);
    if (r != XR_SUCCESS) return vr != VK_SUCCESS ? vr : VK_ERROR_INITIALIZATION_FAILED;
    return vr;
}

VkPhysicalDevice vr_xr_graphics_device(VkInstance inst) {
    if (!g_active) return NULL;
    XrVulkanGraphicsDeviceGetInfoKHR gi; memset(&gi, 0, sizeof gi);
    gi.type = XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR; gi.systemId = g_sys; gi.vulkanInstance = inst;
    VkPhysicalDevice pd = NULL;
    XrResult r = xrGetVulkanGraphicsDevice2KHR(g_inst, &gi, &pd);
    if (r != XR_SUCCESS || !pd) { vlog("vulkan: FAILED xrGetVulkanGraphicsDevice2KHR: %s (device %p)", rs(r), (void *)pd); return NULL; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    vlog("vulkan: xrGetVulkanGraphicsDevice2KHR: %s, physical device \"%s\" (Vulkan %u.%u.%u)", rs(r), pp.deviceName,
         VK_VERSION_MAJOR(pp.apiVersion), VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion));
    return pd;
}

VkResult vr_xr_create_vk_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *out) {
    if (!g_active) return VK_ERROR_INITIALIZATION_FAILED;
    XrVulkanDeviceCreateInfoKHR di; memset(&di, 0, sizeof di);
    di.type = XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR; di.systemId = g_sys; di.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    di.vulkanPhysicalDevice = phys; di.vulkanCreateInfo = ci;
    VkResult vr = VK_SUCCESS;
    XrResult r = xrCreateVulkanDeviceKHR(g_inst, &di, out, &vr);
    vlog("vulkan: xrCreateVulkanDeviceKHR: %s, VkResult %d", rs(r), (int)vr);
    if (r != XR_SUCCESS) return vr != VK_SUCCESS ? vr : VK_ERROR_INITIALIZATION_FAILED;
    return vr;
}

/* ---------------- the eye images on quad layers ---------------- */
#define FMT_SRGB 43    /* VK_FORMAT_R8G8B8A8_SRGB: the source is R8G8B8A8_UNORM, copied raw (F0 lesson 9: sRGB with a raw copy is right) */
static struct {
    int cfg_done, swapeyes; float quad_w, quad_dist;
    XrSwapchain sc[2]; XrSwapchainImageVulkan2KHR *imgs[2]; uint32_t nimg[2]; int64_t fmt; uint32_t w, h;
    int st[2]; uint32_t idx[2];   /* main thread: 0 not acquired, 1 acquired (wait pending), 2 acquired and waited for */
    int made, dead, released_once[2]; double made_t;   /* under xr_queue_lock */
    int pose_ok, pose_fallback; XrPosef pose; double pose_t0;   /* XR thread */
    int offered_logged, first_layers_logged;
    uint32_t label_id;   /* under xr_queue_lock: the pose id of the pair released last (0: unlabelled) */
    unsigned pace_serial;   /* under xr_queue_lock: pairs released so far (PWR_ALBW_VR_PACE_LOG only) */
    pthread_mutex_t mx;   /* the counters below */
    unsigned copies[2], skips[VR_SKIP_N], layer_frames, releases_total, layer_total, proj_frames, proj_total;
    double iw_sum, iw_max; unsigned iw_n;
    double xw_sum, xw_max, fw_sum, fw_max; unsigned xw_n, fw_n, fw_to;   /* main thread: xr_queue_lock wait; release fence wait */
    double tm[3][3];   /* XR thread: sum, max, count of xrWaitFrame, xrBeginFrame, xrEndFrame (the call itself, ms) */
} P = { .mx = PTHREAD_MUTEX_INITIALIZER };

/* PWR_ALBW_VR_CAPTURE=<s>[,<s>...] + PWR_ALBW_VR_CAPTURE_DIR=<folder> [+ PWR_ALBW_VR_CAPTURE_COUNT=<n>, default 8] (2026-12-20, a test; unset = off, nothing runs):
   at each time (seconds after the first projection layer) the next COUNT copied eye pairs are read back from the swapchain images as the game's submit
   left them (video.c xr_pic_frame / xr_cap_write) and written as PNGs; the XR thread logs one line per projection layer submitted meanwhile. */
static struct {
    int on, cfg; double t[16]; int nt, next; unsigned count, left, idx, serial, layer_log; char dir[1024];
    double t0;   /* the first projection layer's time (under P.mx) */
    uint32_t lay_id; double lay_age; int lay_rep, lay_found;   /* XR thread: the layer last built (label id, age of its pose sample, same id as the layer before, found in the ring) */
} CAP;
static void cap_cfg(void) {
    CAP.cfg = 1;
    const char *e = getenv("PWR_ALBW_VR_CAPTURE"); if (!e || !*e) return;
    const char *d = getenv("PWR_ALBW_VR_CAPTURE_DIR");
    if (!d || !*d) { vlog("capture: PWR_ALBW_VR_CAPTURE needs PWR_ALBW_VR_CAPTURE_DIR; capture off"); return; }
    {   /* game images: never inside the repository (F:\ZeldaALBW\albsVR, or the folder above the working folder) */
        char a[1024], b[1024]; a[0] = b[0] = 0;
#ifdef _WIN32
        if (!_fullpath(a, d, sizeof a)) a[0] = 0;
        _fullpath(b, "..", sizeof b);
#else
        if (!realpath(d, a)) snprintf(a, sizeof a, "%s", d);
        if (!realpath("..", b)) b[0] = 0;
#endif
        for (char *c = a; *c; c++) { if (*c == '\\') *c = '/'; if (*c >= 'A' && *c <= 'Z') *c += 32; }
        for (char *c = b; *c; c++) { if (*c == '\\') *c = '/'; if (*c >= 'A' && *c <= 'Z') *c += 32; }
        const char *roots[2] = { "f:/zeldaalbw/albsvr", b };
        for (int i = 0; i < 2; i++) {
            const size_t n = strlen(roots[i]);
            if (n > 3 && !strncmp(a, roots[i], n) && (a[n] == 0 || a[n] == '/')) { vlog("capture: REFUSED: %s is inside %s (game images are never kept in the repository); capture off", d, roots[i]); return; }
        }
    }
    for (const char *p = e; *p && CAP.nt < 16; ) { char *end; double t = strtod(p, &end); if (end == p) break; CAP.t[CAP.nt++] = t; p = *end == ',' ? end + 1 : end; }
    const char *c = getenv("PWR_ALBW_VR_CAPTURE_COUNT"); CAP.count = c && atoi(c) > 0 ? (unsigned)atoi(c) : 8;
    snprintf(CAP.dir, sizeof CAP.dir, "%s", d);
    CAP.on = CAP.nt > 0;
    if (CAP.on) vlog("capture on: %d time(s) after the first projection layer, %u eye pairs each, PNGs and one log line per layer, into %s", CAP.nt, CAP.count, CAP.dir);
}

static void pic_cfg(void) {
    if (P.cfg_done) return;
    P.cfg_done = 1;
    if (!CAP.cfg) cap_cfg();
    const char *e = getenv("PWR_ALBW_VR_SWAPEYES"); P.swapeyes = e && !strcmp(e, "1");
    P.quad_dist = 2.0f; P.quad_w = 1.4f;
    e = getenv("PWR_ALBW_VR_QUAD");   /* <distance m>,<width m> */
    if (e && *e) {
        char *end; double d = strtod(e, &end);
        if (d > 0.2 && d < 50) P.quad_dist = (float)d;
        if (*end == ',') { double w = strtod(end + 1, NULL); if (w > 0.05 && w < 50) P.quad_w = (float)w; }
    }
}
int vr_xr_pic_enabled(void) { return g_active && g_running && !P.dead; }

static void tm_add(int k, double v) { double *t = P.tm[k]; t[0] += v; if (v > t[1]) t[1] = v; t[2] += 1.0; }   /* XR thread only */
static void stat_add_d(double *sum, double *mx, unsigned *n, double v) {
    pthread_mutex_lock(&P.mx); *sum += v; if (v > *mx) *mx = v; (*n)++; pthread_mutex_unlock(&P.mx);
}
void vr_xr_pic_skip(int reason) {
    if (reason < 0 || reason >= VR_SKIP_N) return;
    pthread_mutex_lock(&P.mx); P.skips[reason]++; pthread_mutex_unlock(&P.mx);
}
void vr_xr_pic_note_source(int eye, uint32_t addr, uint32_t w, uint32_t h) {   /* main thread */
    static struct { int init; uint32_t addr, w, h; } last[2]; static int n;
    if (eye < 0 || eye > 1) return;
    if (last[eye].init && last[eye].addr == addr && last[eye].w == w && last[eye].h == h) return;
    last[eye].init = 1; last[eye].addr = addr; last[eye].w = w; last[eye].h = h;
    if (n++ >= 24) return;
    char hi[64]; if (w) snprintf(hi, sizeof hi, "image %ux%u", w, h); else snprintf(hi, sizeof hi, "no per-eye image");
    vlog("eye source: %s eye framebuffer 0x%08x, %s (aspect %.3f)%s", eye ? "right" : "left", addr, hi, h ? (double)w / (double)h : 0.0,
         eye && last[0].init && addr == last[0].addr ? " (same address as the left eye)" : "");
}

/* LOWER1 (PWR_ALBW_VR_LOWER): the lower screen's panel: one swapchain, one quad layer for both eyes over the projection layer. State under xr_queue_lock.
   Anything that fails sets dead: the layer is left out from then on; the swapchain goes with the eye swapchains. npose..: what the image being copied wants, taken
   over at its release, so a layer never pairs a new shape with the picture before it. */
static struct { XrSwapchain sc; XrSwapchainImageVulkan2KHR *imgs; uint32_t n, idx, w, h; int st, dead, released, on, slow; double made_t;
    XrPosef pose, npose; XrExtent2Df size, nsize; uint32_t uh, nuh; } LW;
static void lower_destroy_locked(void) {
    if (!LW.sc) return;
    if (LW.st == 1) { XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = 100000000; if (xrWaitSwapchainImage(LW.sc, &wi) == XR_SUCCESS) LW.st = 2; }
    if (LW.st == 2) { XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO }; xrReleaseSwapchainImage(LW.sc, &ri); }
    vlog("lower: xrDestroySwapchain: %s", rs(xrDestroySwapchain(LW.sc)));
    free(LW.imgs); LW.imgs = NULL; LW.sc = XR_NULL_HANDLE; LW.st = LW.released = LW.on = 0;
}
/* xr_queue_lock held (and the game's queue lock when called from the main thread outside the dance's reach) */
static void pic_destroy_locked(void) {
    int dance = !g_gv, had = g_xh;   /* no game queue lock yet: take it first (lock order video, xr); xr_queue_lock may or may not be held */
    if (dance) { if (had) xq_unlock(); video_xr_lock(); xq_lock(); }
    for (int e = 0; e < 2; e++) {
        if (!P.sc[e]) continue;
        if (P.st[e] == 1) { XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = 100000000; XrResult r = xrWaitSwapchainImage(P.sc[e], &wi); if (r != XR_SUCCESS) vlog("teardown: xrWaitSwapchainImage(%d): %s", e, rs(r)); else P.st[e] = 2; }
        if (P.st[e] >= 1) { XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO }; XrResult r = xrReleaseSwapchainImage(P.sc[e], &ri); if (r != XR_SUCCESS) vlog("teardown: xrReleaseSwapchainImage(%d): %s", e, rs(r)); }
        P.st[e] = 0;
        XrResult r = xrDestroySwapchain(P.sc[e]); vlog("swapchain: xrDestroySwapchain(%d): %s", e, rs(r));
        P.sc[e] = XR_NULL_HANDLE; free(P.imgs[e]); P.imgs[e] = NULL; P.nimg[e] = 0;
    }
    lower_destroy_locked();
    P.made = 0; P.released_once[0] = P.released_once[1] = 0; P.pose_ok = 0;
    if (dance) { if (!had) xq_unlock(); video_xr_unlock(); }
}
static void pic_kill_locked(const char *call, XrResult r) {
    vlog("FAILED %s: %s; the headset picture path is disabled, empty frames only, the flat game continues", call, rs(r));
    P.dead = 1; pic_destroy_locked();
}
static const char *fmt_name(int64_t f) {
    switch (f) { case 37: return "R8G8B8A8_UNORM"; case 43: return "R8G8B8A8_SRGB"; case 44: return "B8G8R8A8_UNORM"; case 50: return "B8G8R8A8_SRGB";
                 case 64: return "A2B10G10R10_UNORM"; case 91: return "R16G16B16A16_UNORM"; case 97: return "R16G16B16A16_SFLOAT"; case 124: return "D16_UNORM";
                 case 126: return "D32_SFLOAT"; case 129: return "D24_UNORM_S8_UINT"; case 130: return "D32_SFLOAT_S8_UINT"; default: return "?"; }
}
/* the game's queue lock and xr_queue_lock held (or the dance of pic_destroy_locked); 0 = ok */
static int pic_create_locked(uint32_t w, uint32_t h) {
    uint32_t nf = 0; XrResult r = xrEnumerateSwapchainFormats(g_sess, 0, &nf, NULL);
    if (r != XR_SUCCESS || !nf) { pic_kill_locked("xrEnumerateSwapchainFormats", r); return -1; }
    int64_t *fm = calloc(nf, sizeof *fm);
    r = xrEnumerateSwapchainFormats(g_sess, nf, &nf, fm);
    if (r != XR_SUCCESS) { free(fm); pic_kill_locked("xrEnumerateSwapchainFormats(2)", r); return -1; }
    int have_srgb = 0;
    if (!P.offered_logged) {
        P.offered_logged = 1; char b[700]; size_t o = 0; b[0] = 0;
        for (uint32_t i = 0; i < nf && o < sizeof b - 48; i++) o += (size_t)snprintf(b + o, sizeof b - o, "%s%lld(%s)", i ? ", " : "", (long long)fm[i], fmt_name(fm[i]));
        vlog("swapchain: runtime offers %u formats: %s", nf, b);
    }
    for (uint32_t i = 0; i < nf; i++) if (fm[i] == FMT_SRGB) have_srgb = 1;
    free(fm);
    if (!have_srgb) {
        vlog("swapchain: FAILED: the runtime offers no R8G8B8A8_SRGB (43) format (a raw copy into BGRA would swap channels); the headset picture path is disabled");
        P.dead = 1; return -1;
    }
    P.fmt = FMT_SRGB;
    for (int e = 0; e < 2; e++) {
        XrSwapchainCreateInfo ci = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | (CAP.on ? XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT : 0); ci.format = P.fmt; ci.sampleCount = 1;
        ci.width = w; ci.height = h; ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
        r = xrCreateSwapchain(g_sess, &ci, &P.sc[e]);
        if (r != XR_SUCCESS) { P.sc[e] = XR_NULL_HANDLE; pic_kill_locked(e ? "xrCreateSwapchain(1)" : "xrCreateSwapchain(0)", r); return -1; }
        uint32_t n = 0; r = xrEnumerateSwapchainImages(P.sc[e], 0, &n, NULL);
        if (r != XR_SUCCESS || !n) { pic_kill_locked("xrEnumerateSwapchainImages", r); return -1; }
        P.imgs[e] = calloc(n, sizeof *P.imgs[e]);
        for (uint32_t i = 0; i < n; i++) P.imgs[e][i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        r = xrEnumerateSwapchainImages(P.sc[e], n, &n, (XrSwapchainImageBaseHeader *)P.imgs[e]);
        if (r != XR_SUCCESS) { pic_kill_locked("xrEnumerateSwapchainImages(2)", r); return -1; }
        P.nimg[e] = n;
        vlog("swapchain %d: %ux%u (the eye image's own size), format %lld (%s), %u images", e, w, h, (long long)P.fmt, fmt_name(P.fmt), n);
    }
    P.w = w; P.h = h; P.made = 1; P.made_t = now_s(); P.st[0] = P.st[1] = 0;
    return 0;
}

static void xq_lock_timed(void) {   /* main thread */
    double t = now_s(); xq_lock(); g_xh = 1; stat_add_d(&P.xw_sum, &P.xw_max, &P.xw_n, (now_s() - t) * 1000.0);
}
static void xqh_unlock(void) { g_xh = 0; xq_unlock(); }
void vr_xr_note_fence_wait(double ms, int timed_out) {
    static int logged;
    pthread_mutex_lock(&P.mx); P.fw_sum += ms; if (ms > P.fw_max) P.fw_max = ms; P.fw_n++; if (timed_out) P.fw_to++; pthread_mutex_unlock(&P.mx);
    if (timed_out && logged++ < 10) vlog("release fence wait timed out (%.1f ms); releasing the swapchain images anyway", ms);
}

/* the game's queue lock (only when swapchains are made or destroyed) and xr_queue_lock held by the caller */
static int pic_acquire_body(uint32_t w, uint32_t h, VkImage out[2]) {
    if (P.dead || !g_sess) return -1;
    if (P.made && (P.w != w || P.h != h)) { vlog("eye image size changed %ux%u -> %ux%u: new swapchains", P.w, P.h, w, h); pic_destroy_locked(); }
    if (!P.made && pic_create_locked(w, h)) return -1;
    for (int e = 0; e < 2; e++) {
        if (P.st[e] == 0) {
            XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            XrResult r = xrAcquireSwapchainImage(P.sc[e], &ai, &P.idx[e]);
            if (r != XR_SUCCESS) { vr_xr_pic_skip(VR_SKIP_ACQUIRE_FAIL); pic_kill_locked(e ? "xrAcquireSwapchainImage(1)" : "xrAcquireSwapchainImage(0)", r); return -1; }
            P.st[e] = 1;
        }
        if (P.st[e] == 1) {
            XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = 100000000;
            double t2 = now_s(); XrResult r = xrWaitSwapchainImage(P.sc[e], &wi);
            stat_add_d(&P.iw_sum, &P.iw_max, &P.iw_n, (now_s() - t2) * 1000.0);
            if (r == XR_TIMEOUT_EXPIRED) { vr_xr_pic_skip(VR_SKIP_WAIT_TIMEOUT); return -1; }   /* stays acquired, waited for again next frame */
            if (r != XR_SUCCESS) { pic_kill_locked(e ? "xrWaitSwapchainImage(1)" : "xrWaitSwapchainImage(0)", r); return -1; }
            P.st[e] = 2;
        }
    }
    for (int e = 0; e < 2; e++) out[e] = P.imgs[e][P.idx[e]].image;
    return 0;
}

int vr_xr_pic_acquire(uint32_t w, uint32_t h, VkImage out[2]) {   /* main thread, scan lock held */
    pic_cfg();
    int big = !P.made || P.w != w || P.h != h;   /* swapchains will be (re)made: the game's queue lock too, taken first */
    if (big) { video_xr_lock(); g_gv = 1; }
    xq_lock_timed();
    int rc = pic_acquire_body(w, h, out);
    xqh_unlock();
    if (g_gv) { g_gv = 0; video_xr_unlock(); }
    return rc;
}

void vr_xr_pic_release(void) {   /* main thread, after the submit and the fence wait */
    xq_lock_timed();
    int nrel = 0;
    for (int e = 0; e < 2 && P.made; e++) {
        if (P.st[e] != 2) continue;
        XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        XrResult r = xrReleaseSwapchainImage(P.sc[e], &ri);
        if (r != XR_SUCCESS) { pic_kill_locked(e ? "xrReleaseSwapchainImage(1)" : "xrReleaseSwapchainImage(0)", r); break; }
        P.st[e] = 0; P.released_once[e] = 1; nrel++;
        pthread_mutex_lock(&P.mx); P.copies[e]++; P.releases_total++; pthread_mutex_unlock(&P.mx);
    }
    if (nrel == 2) P.label_id = g_pair_id;   /* the label travels with the images: the XR thread builds its layer under this same lock, from the last pair released */
    if (g_pace && nrel == 2) P.pace_serial++;
    xqh_unlock();
}

static void lower_fail(const char *call, XrResult r) { vlog("lower: FAILED %s: %s; no panel from here on, the eye pictures go on", call, rs(r)); LW.dead = 1; LW.on = 0; }
int vr_xr_lower_acquire(uint32_t w, uint32_t h, VkImage *out) {   /* main thread, after vr_xr_pic_acquire succeeded this frame; 0 = an image to copy into */
    if (LW.dead) return -1;
    const int make = !LW.sc; int ok = 0;
    if (make) { video_xr_lock(); g_gv = 1; }   /* (lock order: video, then xr) */
    xq_lock_timed();
    XrResult r = XR_SUCCESS;
    if (make && g_sess && P.made) {
        XrSwapchainCreateInfo ci = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT; ci.format = P.fmt; ci.sampleCount = 1; ci.width = w; ci.height = h; ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
        r = xrCreateSwapchain(g_sess, &ci, &LW.sc);
        if (r != XR_SUCCESS) { LW.sc = XR_NULL_HANDLE; lower_fail("xrCreateSwapchain", r); }
        else {
            uint32_t n = 0; r = xrEnumerateSwapchainImages(LW.sc, 0, &n, NULL);
            LW.imgs = r == XR_SUCCESS && n ? calloc(n, sizeof *LW.imgs) : NULL;
            if (LW.imgs) { for (uint32_t i = 0; i < n; i++) LW.imgs[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR; r = xrEnumerateSwapchainImages(LW.sc, n, &n, (XrSwapchainImageBaseHeader *)LW.imgs); }
            if (r != XR_SUCCESS || !LW.imgs) lower_fail("xrEnumerateSwapchainImages", r);
            LW.n = n; LW.w = w; LW.h = h; LW.made_t = now_s(); LW.st = LW.released = 0;
            vlog("lower: swapchain %ux%u: %s, %u images", w, h, rs(r), n);
        }
    }
    if (!LW.dead && LW.sc && LW.st == 0) { XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO }; r = xrAcquireSwapchainImage(LW.sc, &ai, &LW.idx); if (r == XR_SUCCESS) LW.st = 1; else lower_fail("xrAcquireSwapchainImage", r); }
    if (!LW.dead && LW.st == 1) {
        XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = 5000000;   /* 5 ms: the game's frame is not held for the panel */
        r = xrWaitSwapchainImage(LW.sc, &wi);
        if (r == XR_SUCCESS) { LW.st = 2; LW.slow = 0; }
        else if (r != XR_TIMEOUT_EXPIRED || ++LW.slow >= 60) lower_fail("xrWaitSwapchainImage", r);
    }
    if (!LW.dead && LW.st == 2 && LW.idx < LW.n) { *out = LW.imgs[LW.idx].image; ok = 1; }
    xqh_unlock();
    if (make) { g_gv = 0; video_xr_unlock(); }
    return ok ? 0 : -1;
}
/* MENUPANEL1: the swapchain made ahead of the first opening (the layer waits 1 s after it is made); the image taken stays for the first copy */
void vr_xr_lower_prepare(uint32_t w, uint32_t h) { VkImage o; if (!LW.sc && !LW.dead) (void)vr_xr_lower_acquire(w, h, &o); }
void vr_xr_lower_release(void) {   /* main thread, after the submit and the fence wait */
    xq_lock_timed();
    if (LW.st == 2) {
        XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO }; XrResult r = xrReleaseSwapchainImage(LW.sc, &ri); LW.st = 0;
        if (r == XR_SUCCESS) { LW.pose = LW.npose; LW.size = LW.nsize; LW.uh = LW.nuh; LW.released = LW.on = 1; } else lower_fail("xrReleaseSwapchainImage", r);
    }
    xqh_unlock();
}
void vr_xr_lower_show(int on, uint32_t uh, const float size[2], const float pos[3], const float q[4]) {   /* on: what the image acquired now is to look like; off: at once */
    if (!LW.sc) return;
    xq_lock_timed();
    if (!on) LW.on = 0;
    else { LW.nuh = uh; LW.nsize.width = size[0]; LW.nsize.height = size[1]; LW.npose.position.x = pos[0]; LW.npose.position.y = pos[1]; LW.npose.position.z = pos[2];
           LW.npose.orientation.x = q[0]; LW.npose.orientation.y = q[1]; LW.npose.orientation.z = q[2]; LW.npose.orientation.w = q[3]; }
    xqh_unlock();
}
static int lower_layer(XrCompositionLayerQuad *l) {   /* XR thread, xr_queue_lock held */
    if (LW.dead || !LW.sc || !LW.on || !LW.released || now_s() - LW.made_t < 1.0) return 0;
    memset(l, 0, sizeof *l);   /* (layerFlags 0: opaque, the picture's alpha is not used) */
    l->type = XR_TYPE_COMPOSITION_LAYER_QUAD; l->space = g_space; l->pose = LW.pose; l->size = LW.size; l->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    l->subImage.swapchain = LW.sc; l->subImage.imageRect.extent.width = (int32_t)LW.w; l->subImage.imageRect.extent.height = (int32_t)LW.uh;
    { extern void albw_menu_panel_shown(void); albw_menu_panel_shown(); }   /* MENUPANEL1: the panel is in this frame */
    static int told; if (!told++) vlog("lower: first quad layer: %.2f x %.2f m at (%.2f, %.2f, %.2f)", l->size.width, l->size.height, l->pose.position.x, l->pose.position.y, l->pose.position.z);
    return 1;
}

/* main thread, in xr_pic_frame after the two copies were recorded: 1 when this pair is to be read back too (PWR_ALBW_VR_CAPTURE); *idx the capture's number,
   *serial the pair's number in it, *label the pose id it carries, *dir the folder, *fmt the swapchain's Vulkan format (R8G8B8A8_SRGB: the bytes are what the layer shows) */
int vr_xr_capture_begin(uint32_t *idx, uint32_t *serial, uint32_t *label, const char **dir, uint32_t *count) {
    if (!CAP.cfg) cap_cfg();
    if (!CAP.on) return 0;
    int r = 0;
    pthread_mutex_lock(&P.mx);
    if (!CAP.left && CAP.t0 > 0 && CAP.next < CAP.nt && now_s() - CAP.t0 >= CAP.t[CAP.next]) {
        CAP.left = CAP.count; CAP.idx = (unsigned)++CAP.next; CAP.serial = 0; CAP.layer_log = CAP.count + 6;
        vlog("capture %u: starts (%.1f s after the first projection layer): the next %u eye pairs", CAP.idx, now_s() - CAP.t0, CAP.count);
    }
    if (CAP.left) {
        CAP.left--; *idx = CAP.idx; *serial = CAP.serial++; *label = g_pair_id; *dir = CAP.dir; r = 1;
        if (count) *count = CAP.count > 16 ? 16 : CAP.count;
        if (!CAP.left) {   /* one capture never leads straight into the next: times that passed meanwhile are dropped */
            while (CAP.next < CAP.nt && now_s() - CAP.t0 >= CAP.t[CAP.next]) { vlog("capture time %.1f s skipped: it passed while capture %u was running", CAP.t[CAP.next], CAP.idx); CAP.next++; }
        }
    }
    pthread_mutex_unlock(&P.mx);
    return r;
}

/* XR thread: the quad pose, once, ahead of the initial head position (yaw only, level) */
static void pic_latch_pose(XrTime t) {
    if (P.pose_ok) return;
    XrPosef pz; memset(&pz, 0, sizeof pz); pz.orientation.w = 1.0f;
    double hx = 0, hy = 0, hz = 0, th = 0; int got = 0;
    if (g_head_space) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrResult r = xrLocateSpace(g_head_space, g_space, t, &loc);
        if (XR_SUCCEEDED(r) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
            double x = loc.pose.orientation.x, y = loc.pose.orientation.y, z = loc.pose.orientation.z, w = loc.pose.orientation.w;
            double fx = -2 * (x * z + w * y), fz = -(1 - 2 * (x * x + y * y)), n = sqrt(fx * fx + fz * fz);
            if (n < 1e-4) { fx = 0; fz = -1; } else { fx /= n; fz /= n; }
            th = atan2(-fx, -fz); hx = loc.pose.position.x + P.quad_dist * fx; hy = loc.pose.position.y; hz = loc.pose.position.z + P.quad_dist * fz; got = 1;
        }
    }
    if (!got) {
        if (P.pose_t0 == 0) P.pose_t0 = now_s();
        if (now_s() - P.pose_t0 < 3.0) return;   /* keep trying for 3 s */
        hz = -P.quad_dist; P.pose_fallback = 1;
    }
    pz.position.x = (float)hx; pz.position.y = (float)hy; pz.position.z = (float)hz;
    pz.orientation.x = 0; pz.orientation.y = (float)sin(th / 2); pz.orientation.z = 0; pz.orientation.w = (float)cos(th / 2);
    P.pose = pz; P.pose_ok = 1;
    vlog("quad pose %s: position (%.2f, %.2f, %.2f) in LOCAL space, yaw %.1f deg, width %.2f m, height %.2f m (from the eye image %ux%u), distance %.2f m",
         got ? "latched ahead of the initial head position" : "FALLBACK (head pose not available)", hx, hy, hz, th * 57.29578, P.quad_w,
         P.w ? P.quad_w * (float)P.h / (float)P.w : 0.f, P.w, P.h, P.quad_dist);
}
/* xr_queue_lock held; fills quads/lp, returns the layer count (0: nothing to show yet) */
static int pic_build_layers(XrCompositionLayerQuad quads[2], const XrCompositionLayerBaseHeader *lp[2]) {
    if (P.dead || !P.made || !P.released_once[0] || !P.released_once[1] || !P.pose_ok) return 0;
    if (now_s() - P.made_t < 1.0) return 0;   /* SteamVR first-layer delay (TTT: 1000 ms after the swapchains were made) */
    float hgt = P.quad_w * (float)P.h / (float)P.w;   /* the eye image's own shape, not a constant */
    for (int i = 0; i < 2; i++) {
        XrCompositionLayerQuad *q = &quads[i]; memset(q, 0, sizeof *q);
        q->type = XR_TYPE_COMPOSITION_LAYER_QUAD; q->space = g_space; q->pose = P.pose;
        q->size.width = P.quad_w; q->size.height = hgt;
        q->subImage.imageRect.offset.x = 0; q->subImage.imageRect.offset.y = 0;
        q->subImage.imageRect.extent.width = (int32_t)P.w; q->subImage.imageRect.extent.height = (int32_t)P.h; q->subImage.imageArrayIndex = 0;
        q->eyeVisibility = i ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT; q->subImage.swapchain = P.sc[P.swapeyes ? 1 - i : i];
        lp[i] = (const XrCompositionLayerBaseHeader *)q;
    }
    return 2;
}

/* xr_queue_lock held. Stage 2a: one projection layer, the two eye images with the fixed poses and the fields of view the game was drawn
   for (vr_xr_fixed: the same numbers the hooks use, constant since they were published). 1 = built; 0 = not yet (quads instead). */
static int pic_build_proj(XrCompositionLayerProjection *pl, XrCompositionLayerProjectionView pv[2], const XrCompositionLayerBaseHeader *lp[1], XrTime disp) {
    if (vr_xr_stage() < 2 || !g_fx_ready || P.dead || !P.made || !P.released_once[0] || !P.released_once[1]) return 0;
    if (now_s() - g_fx_t < 1.0) return 0;                 /* the game has been drawing with the fixed values for 1 s: no image from before is left */
    if (now_s() - P.made_t < 1.0) return 0;               /* SteamVR first-layer delay */
    const vr_fixed_t *src = &g_fx;
    static vr_pose_t lab, last_lab; static int have_last;   /* XR thread only */
    if (vr_xr_live()) {   /* stage 2b: the poses and fields of view of the label of the pair released last, never the current pose */
        const uint32_t id = P.label_id;
        if (!id) return 0;   /* nothing labelled has been released yet (the VR camera was not live): the quads */
        static uint32_t prev_id;
        CAP.lay_id = id; CAP.lay_rep = id == prev_id; prev_id = id; CAP.lay_found = 0; CAP.lay_age = 0;
        if (layer_account(id, (long long)disp, &lab)) { last_lab = lab; have_last = 1; src = &lab.p; CAP.lay_found = 1; CAP.lay_age = (now_s() - lab.wall_sample) * 1000.0; }
        else if (have_last) { pthread_mutex_lock(&pose_mx); LS.lay_fallback++; pthread_mutex_unlock(&pose_mx); src = &last_lab.p; }   /* the ring has moved on: repeat the last labelled views, counted */
        else return 0;
    }
    memset(pl, 0, sizeof *pl);
    pl->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION; pl->space = g_space; pl->viewCount = 2; pl->views = pv;
    for (int e = 0; e < 2; e++) {
        XrCompositionLayerProjectionView *v = &pv[e]; memset(v, 0, sizeof *v);
        v->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        v->pose.position.x = src->eye_pos[e][0]; v->pose.position.y = src->eye_pos[e][1]; v->pose.position.z = src->eye_pos[e][2];
        v->pose.orientation.x = src->eye_q[e][0]; v->pose.orientation.y = src->eye_q[e][1]; v->pose.orientation.z = src->eye_q[e][2]; v->pose.orientation.w = src->eye_q[e][3];
        v->fov.angleLeft = (float)atan(src->tan_render[e][0]); v->fov.angleRight = (float)atan(src->tan_render[e][1]);
        v->fov.angleUp = (float)atan(src->tan_render[e][2]); v->fov.angleDown = (float)atan(src->tan_render[e][3]);
        v->subImage.swapchain = P.sc[P.swapeyes ? 1 - e : e];
        v->subImage.imageRect.offset.x = 0; v->subImage.imageRect.offset.y = 0;
        v->subImage.imageRect.extent.width = (int32_t)P.w; v->subImage.imageRect.extent.height = (int32_t)P.h; v->subImage.imageArrayIndex = 0;
    }
    lp[0] = (const XrCompositionLayerBaseHeader *)pl;
    return 1;
}

/* ---------------- PWR_ALBW_VR_PACE_LOG=1: how evenly the pictures reach the headset (measurement only; XR thread only) ----------------
   A picture = one released eye pair (P.pace_serial). Its hold = from the display time of the first XR frame whose layer showed it to that of the first
   frame showing a newer one, in headset refreshes (predictedDisplayPeriod), so a refresh we sent no frame for counts too. */
typedef struct { unsigned held[4], never, longw, even; double wmax; } pace_t;   /* held: 1, 2, 3, 4 or more refreshes */
static struct { pace_t win, tot; unsigned serial, run_win, run_tot; XrTime first; } PC;   /* serial: the picture on the headset now (0: none) */
static void pace_wait(double ms) {
    pace_t *a[2] = { &PC.win, &PC.tot };
    for (int i = 0; i < 2; i++) { if (ms > 12.0) a[i]->longw++; if (ms > a[i]->wmax) a[i]->wmax = ms; }
}
static void pace_break(void) { PC.serial = 0; PC.run_win = PC.run_tot = 0; }   /* a frame without a picture, or the session stopped: the hold in progress is not counted */
static void pace_shown(unsigned serial, XrTime disp, XrDuration period) {   /* a layer with this picture was accepted by xrEndFrame for this display time */
    if (serial == PC.serial) return;
    if (PC.serial && period > 0) {
        long long n = ((long long)(disp - PC.first) + (long long)period / 2) / (long long)period;
        const int k = n <= 1 ? 0 : n >= 4 ? 3 : (int)n - 1;
        const unsigned skipped = serial - PC.serial - 1;   /* released, then replaced before any XR frame took them */
        PC.win.held[k]++; PC.tot.held[k]++;
        if (k == 1) {
            if (++PC.run_win > PC.win.even) PC.win.even = PC.run_win;
            if (++PC.run_tot > PC.tot.even) PC.tot.even = PC.run_tot;
        } else PC.run_win = PC.run_tot = 0;
        if (skipped) { PC.win.never += skipped; PC.tot.never += skipped; PC.run_win = PC.run_tot = 0; }
    }
    PC.serial = serial; PC.first = disp;
}
static void pace_print(const char *what, const pace_t *c) {
    fprintf(stderr, "vr pace: %sheld 1:%u 2:%u 3:%u 4+:%u, never shown %u, long waits %u (max %.1f ms), longest even run %u\n",
            what, c->held[0], c->held[1], c->held[2], c->held[3], c->never, c->longw, c->wmax, c->even);
}

/* ---------------- the XR thread ---------------- */
static const char *state_name(int s) {
    static const char *n[] = { "UNKNOWN", "IDLE", "READY", "SYNCHRONIZED", "VISIBLE", "FOCUSED", "STOPPING", "LOSS_PENDING", "EXITING" };
    return s >= 0 && s <= 8 ? n[s] : "?";
}

/* XR thread, stage 2b: the views for a time a little beyond this XR frame's display time (predict_cfg: why), published as the newest sample the game's P1 may take */
static void publish_views(XrTime disp) {
    static unsigned seq; static int told_bad;
    predict_cfg();
    XrViewLocateInfo vli = { XR_TYPE_VIEW_LOCATE_INFO }; vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = disp + (XrTime)(g_predict_ms * 1e6); vli.space = g_space;
    XrViewState vs = { XR_TYPE_VIEW_STATE }; XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } }; uint32_t nv = 0;
    const double t_loc = now_s();
    XrResult lr = xrLocateViews(g_sess, &vli, &vs, 2, &nv, views);
    const XrViewStateFlags need = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    if (!XR_SUCCEEDED(lr) || nv != 2 || (vs.viewStateFlags & need) != need) {
        pthread_mutex_lock(&pose_mx); LS.loc_bad++; pthread_mutex_unlock(&pose_mx);
        if (!told_bad++) vlog("stage 2b: xrLocateViews not valid (%s, %u views, flags 0x%x); the game keeps the last sample", rs(lr), nv, (unsigned)vs.viewStateFlags);
        return;
    }
    vr_fixed_t f; memset(&f, 0, sizeof f);
    for (int e = 0; e < 2; e++) {
        f.eye_pos[e][0] = views[e].pose.position.x; f.eye_pos[e][1] = views[e].pose.position.y; f.eye_pos[e][2] = views[e].pose.position.z;
        f.eye_q[e][0] = views[e].pose.orientation.x; f.eye_q[e][1] = views[e].pose.orientation.y; f.eye_q[e][2] = views[e].pose.orientation.z; f.eye_q[e][3] = views[e].pose.orientation.w;
        f.tan_hmd[e][0] = tanf(views[e].fov.angleLeft); f.tan_hmd[e][1] = tanf(views[e].fov.angleRight);
        f.tan_hmd[e][2] = tanf(views[e].fov.angleUp); f.tan_hmd[e][3] = tanf(views[e].fov.angleDown);
    }
    pose_derive(&f, NULL);
    int dev = 0;
    for (int e = 0; e < 2; e++) for (int i = 0; i < 4; i++) { if (fabsf(f.tan_hmd[e][i] - g_fx.tan_hmd[e][i]) > 2e-3f) dev = 1; f.tan_render[e][i] = g_fx.tan_render[e][i]; }   /* the game was told the reference field: that is what the layer says */
    pthread_mutex_lock(&pose_mx);
    g_latest.valid = 1; g_latest.seq = ++seq; g_latest.wall = t_loc; g_latest.xr_time = (long long)vli.displayTime; g_latest.p = f;
    LS.loc_ok++; LS.fov_dev += dev;
    pthread_mutex_unlock(&pose_mx);
}

/* RECENTER1 (PWR_ALBW_VR_FOLLOW_RECENTER, default on in stage 3; =0: only the log line): the runtime moved the origin of our reference space (SteamVR re-centre).
   The XR thread keeps the event's changeTime; at the first XR frame at or after it, the head is located in the new space exactly as the start-up latch does (xrLocateViews at
   the frame's predicted display time, pose_derive) and published here for the game thread (vr_camera.cpp, TurnHook), which places the table and the HUD again. */
static int g_rc_on = -1;
static int recentre_follow(void) {
    if (g_rc_on < 0) { const char *e = getenv("PWR_ALBW_VR_FOLLOW_RECENTER"); g_rc_on = !(e && *e == '0'); }
    return g_rc_on && vr_xr_live();
}
static struct { unsigned gen; vr_fixed_t p; } g_rc;   /* pose_mx */
int vr_xr_recentre_poll(unsigned *seen, vr_fixed_t *out) {
    int r = 0;
    pthread_mutex_lock(&pose_mx);
    if (g_rc.gen != *seen) { *out = g_rc.p; *seen = g_rc.gen; r = 1; }
    pthread_mutex_unlock(&pose_mx);
    return r;
}
/* XR thread: the pending re-centre's head pose; 1 = done (published), 0 = no valid views yet (try again next frame) */
static int recentre_locate(XrTime disp) {
    XrViewLocateInfo vli = { XR_TYPE_VIEW_LOCATE_INFO }; vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = disp; vli.space = g_space;
    XrViewState vs = { XR_TYPE_VIEW_STATE }; XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } }; uint32_t nv = 0;
    XrResult lr = xrLocateViews(g_sess, &vli, &vs, 2, &nv, views);
    const XrViewStateFlags need = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    if (!XR_SUCCEEDED(lr) || nv != 2 || (vs.viewStateFlags & need) != need) return 0;
    vr_fixed_t f; memset(&f, 0, sizeof f);
    for (int e = 0; e < 2; e++) {
        f.eye_pos[e][0] = views[e].pose.position.x; f.eye_pos[e][1] = views[e].pose.position.y; f.eye_pos[e][2] = views[e].pose.position.z;
        f.eye_q[e][0] = views[e].pose.orientation.x; f.eye_q[e][1] = views[e].pose.orientation.y; f.eye_q[e][2] = views[e].pose.orientation.z; f.eye_q[e][3] = views[e].pose.orientation.w;
        f.tan_hmd[e][0] = tanf(views[e].fov.angleLeft); f.tan_hmd[e][1] = tanf(views[e].fov.angleRight);
        f.tan_hmd[e][2] = tanf(views[e].fov.angleUp); f.tan_hmd[e][3] = tanf(views[e].fov.angleDown);
    }
    pose_derive(&f, NULL);
    for (int e = 0; e < 2; e++) for (int i = 0; i < 4; i++) f.tan_render[e][i] = g_fx.tan_render[e][i];
    pthread_mutex_lock(&pose_mx);
    g_rc.p = f; g_rc.gen++;
    pthread_mutex_unlock(&pose_mx);
    return 1;
}

static void *xr_thread(void *arg) {
    (void)arg;
    int rc_pending = 0; XrTime rc_time = 0;
    int running = 0, done = 0, exit_asked = 0, fails = 0, first_end = 0, focused = 0, latch_tries = 0, proj_logged = 0; double focus_t = 0;
    unsigned xr_frames = 0, xr_total = 0; double period_hz = 0, last_log = now_s(), stop_t = 0;
    unsigned last_game = g_gsp_top_swaps, last_pres = g_vid_presented;
    pic_cfg();
    while (!done) {
        if (g_stop && !exit_asked) {
            exit_asked = 1; stop_t = now_s();
            if (running) { XrResult r = xrRequestExitSession(g_sess); vlog("thread: xrRequestExitSession: %s", rs(r)); }
            else done = 1;
        }
        if (exit_asked && now_s() - stop_t > 2.0) { vlog("thread: session did not stop within 2 s, leaving"); break; }
        XrEventDataBuffer ev;
        for (;;) {
            memset(&ev, 0, sizeof ev); ev.type = XR_TYPE_EVENT_DATA_BUFFER;
            if (xrPollEvent(g_inst, &ev) != XR_SUCCESS) break;
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const XrEventDataSessionStateChanged *c = (const XrEventDataSessionStateChanged *)&ev;
                vlog("session state -> %s (%d)", state_name((int)c->state), (int)c->state);
                if (c->state == XR_SESSION_STATE_FOCUSED && !focused) { focused = 1; focus_t = now_s(); }
                g_focus_state = c->state == XR_SESSION_STATE_EXITING || c->state == XR_SESSION_STATE_LOSS_PENDING ? -1 : c->state == XR_SESSION_STATE_FOCUSED;
                if (c->state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo bi = { XR_TYPE_SESSION_BEGIN_INFO }; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    xq_lock(); XrResult r = xrBeginSession(g_sess, &bi); xq_unlock();
                    vlog("xrBeginSession: %s", rs(r));
                    if (r == XR_SUCCESS) { running = 1; g_running = 1; }
                } else if (c->state == XR_SESSION_STATE_STOPPING) {
                    running = 0; g_running = 0;
                    xq_lock(); XrResult r = xrEndSession(g_sess); xq_unlock();
                    if (g_pace) pace_break();
                    vlog("xrEndSession: %s", rs(r));
                    if (exit_asked) done = 1;
                } else if (c->state == XR_SESSION_STATE_EXITING || c->state == XR_SESSION_STATE_LOSS_PENDING) {
                    vlog("the runtime closed the session; the game continues flat");
                    running = 0; g_running = 0; done = 1;
                }
            } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                const XrEventDataReferenceSpaceChangePending *c = (const XrEventDataReferenceSpaceChangePending *)&ev;
                const int ours = c->referenceSpaceType == g_space_type;
                vlog("vr: re-centre event: reference space type %d (%s), changeTime %lld, poseValid %d, pose in the previous space: position (%.3f %.3f %.3f) yaw %.1f deg%s",
                     (int)c->referenceSpaceType, ours ? "the one we use" : "not ours", (long long)c->changeTime, (int)c->poseValid,
                     c->poseInPreviousSpace.position.x, c->poseInPreviousSpace.position.y, c->poseInPreviousSpace.position.z,
                     57.29577951308232 * 2.0 * atan2((double)c->poseInPreviousSpace.orientation.y * (c->poseInPreviousSpace.orientation.w < 0 ? -1.0 : 1.0), fabs((double)c->poseInPreviousSpace.orientation.w)),
                     recentre_follow() ? (ours ? "; table and HUD will be placed again" : "") : " (PWR_ALBW_VR_FOLLOW_RECENTER=0 or not stage 3: nothing is moved)");
                if (ours && recentre_follow() && g_fx_ready) { rc_pending = 1; rc_time = c->changeTime; }
            } else vlog("event type %d", (int)ev.type);
        }
        if (done) break;
        if (!running) { struct timespec ts = { 0, 5 * 1000000L }; nanosleep(&ts, NULL); continue; }
        XrFrameWaitInfo wi = { XR_TYPE_FRAME_WAIT_INFO }; XrFrameState fs = { XR_TYPE_FRAME_STATE };
        double tw0 = now_s(); XrResult r = xrWaitFrame(g_sess, &wi, &fs); const double tw_ms = (now_s() - tw0) * 1000.0; tm_add(0, tw_ms);
        if (g_pace && r == XR_SUCCESS) pace_wait(tw_ms);
        if (r == XR_SUCCESS) {
            XrFrameBeginInfo bi = { XR_TYPE_FRAME_BEGIN_INFO };
            xq_lock(); double tb1 = now_s(); r = xrBeginFrame(g_sess, &bi); double tb2 = now_s(); xq_unlock();
            tm_add(1, (tb2 - tb1) * 1000.0);
            if (XR_SUCCEEDED(r)) {
                XrFrameEndInfo ei = { XR_TYPE_FRAME_END_INFO }; ei.displayTime = fs.predictedDisplayTime; ei.environmentBlendMode = g_blend; ei.layerCount = 0; ei.layers = NULL;
                XrCompositionLayerQuad quads[2], lowq; const XrCompositionLayerBaseHeader *lp[3];
                XrCompositionLayerProjection proj; XrCompositionLayerProjectionView pv[2];
                int nl = 0, is_proj = 0, has_low = 0;
                if (vr_xr_stage() >= 2 && focused && !g_fx_ready && !g_fx_failed) {   /* the fixed head pose: once, the first valid views after FOCUSED */
                    XrViewLocateInfo vli = { XR_TYPE_VIEW_LOCATE_INFO }; vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    vli.displayTime = fs.predictedDisplayTime; vli.space = g_space;
                    XrViewState vs = { XR_TYPE_VIEW_STATE }; XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } }; uint32_t nv = 0;
                    XrResult lr = xrLocateViews(g_sess, &vli, &vs, 2, &nv, views);
                    const XrViewStateFlags need = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
                    if (XR_SUCCEEDED(lr) && nv == 2 && (vs.viewStateFlags & need) == need) {
                        vr_fixed_t f; memset(&f, 0, sizeof f);
                        for (int e = 0; e < 2; e++) {
                            f.eye_pos[e][0] = views[e].pose.position.x; f.eye_pos[e][1] = views[e].pose.position.y; f.eye_pos[e][2] = views[e].pose.position.z;
                            f.eye_q[e][0] = views[e].pose.orientation.x; f.eye_q[e][1] = views[e].pose.orientation.y; f.eye_q[e][2] = views[e].pose.orientation.z; f.eye_q[e][3] = views[e].pose.orientation.w;
                            f.tan_hmd[e][0] = tanf(views[e].fov.angleLeft); f.tan_hmd[e][1] = tanf(views[e].fov.angleRight);
                            f.tan_hmd[e][2] = tanf(views[e].fov.angleUp); f.tan_hmd[e][3] = tanf(views[e].fov.angleDown);
                        }
                        if (f.tan_hmd[0][1] - f.tan_hmd[0][0] > 0.1f && f.tan_hmd[0][2] - f.tan_hmd[0][3] > 0.1f && f.tan_hmd[1][1] - f.tan_hmd[1][0] > 0.1f && f.tan_hmd[1][2] - f.tan_hmd[1][3] > 0.1f)
                            fixed_finish(&f);
                        else { g_fx_failed = 1; vlog("stage 2: FAILED: the views' fields of view are empty or inverted (%.3f %.3f %.3f %.3f); stage 1 only", f.tan_hmd[0][0], f.tan_hmd[0][1], f.tan_hmd[0][2], f.tan_hmd[0][3]); }
                    } else if (++latch_tries == 1 || latch_tries % 120 == 0)
                        vlog("stage 2: waiting for valid views after FOCUSED: xrLocateViews %s, %u views, flags 0x%x (try %d)", rs(lr), nv, (unsigned)vs.viewStateFlags, latch_tries);
                    if (!g_fx_ready && !g_fx_failed && now_s() - focus_t > 10.0) { g_fx_failed = 1; vlog("stage 2: FAILED: no valid views within 10 s of FOCUSED; the game stays as in stage 1 (quads)"); }
                }
                if (rc_pending && fs.predictedDisplayTime >= rc_time && recentre_locate(fs.predictedDisplayTime)) rc_pending = 0;
                if (vr_xr_live() && g_fx_ready) publish_views(fs.predictedDisplayTime);   /* stage 2b: the newest views for the game's next P1 */
                xq_lock();   /* the swapchains change only under this lock */
                if (P.made && !P.dead && P.released_once[0] && P.released_once[1]) pic_latch_pose(fs.predictedDisplayTime);
                if (pic_build_proj(&proj, pv, lp, fs.predictedDisplayTime)) { nl = 1; is_proj = 1; } else nl = pic_build_layers(quads, lp);
                if (is_proj && lower_layer(&lowq)) { lp[nl++] = (const XrCompositionLayerBaseHeader *)&lowq; has_low = 1; }
                if (nl) { ei.layerCount = (uint32_t)nl; ei.layers = lp; }
                double te1 = now_s(); r = xrEndFrame(g_sess, &ei); double te2 = now_s();
                if (has_low && !XR_SUCCEEDED(r)) lower_fail("xrEndFrame with the panel's layer", r);
                if (g_pace) {   /* still under xr_queue_lock: pace_serial is the pair this layer shows */
                    if (!nl) pace_break();
                    else if (XR_SUCCEEDED(r)) pace_shown(P.pace_serial, fs.predictedDisplayTime, fs.predictedDisplayPeriod);
                }
                if (nl && XR_SUCCEEDED(r)) {
                    pthread_mutex_lock(&P.mx); P.layer_frames++; P.layer_total++; if (is_proj) { P.proj_frames++; P.proj_total++; } pthread_mutex_unlock(&P.mx);
                    if (is_proj && CAP.on) {
                        int logit = 0;
                        pthread_mutex_lock(&P.mx);
                        if (CAP.t0 == 0) CAP.t0 = now_s();
                        if (CAP.layer_log) { CAP.layer_log--; logit = 1; }
                        pthread_mutex_unlock(&P.mx);
                        if (logit) vlog("capture layer: XR frame %u, pose label %u (%s), pose sample age %.1f ms, display time %lld, %s", xr_total + 1, CAP.lay_id,
                                        CAP.lay_found ? "in the ring" : "not in the ring: last labelled views", CAP.lay_age, (long long)fs.predictedDisplayTime, CAP.lay_rep ? "a repeated layer (same label as the one before)" : "a new label");
                    }
                    if (is_proj && !proj_logged) { proj_logged = 1; vlog("first frame with a PROJECTION layer submitted (2 views, %ux%u each, the fixed poses and fields of view above)", P.w, P.h); }
                    if (!P.first_layers_logged) { P.first_layers_logged = 1; vlog("first frame with %d quad layer(s) submitted (%s)", nl, P.swapeyes ? "eyes swapped" : "normal"); }
                }
                xq_unlock();
                tm_add(2, (te2 - te1) * 1000.0);
                if (XR_SUCCEEDED(r)) {
                    xr_frames++; xr_total++; fails = 0;
                    if (!first_end) { first_end = 1; vlog("first frame submitted (xrEndFrame OK, %d layers; the quads follow once the game's eye images have been copied)", nl); }
                } else vlog("FAILED xrEndFrame: %s", rs(r));
            } else vlog("FAILED xrBeginFrame: %s", rs(r));
            if (fs.predictedDisplayPeriod > 0) period_hz = 1e9 / (double)fs.predictedDisplayPeriod;
        } else vlog("FAILED xrWaitFrame: %s", rs(r));
        if (!XR_SUCCEEDED(r)) {
            if (++fails > 20) { vlog("20 XR failures in a row (last: %s): giving up on the headset, the game continues flat", rs(r)); break; }
            struct timespec ts = { 0, 10 * 1000000L }; nanosleep(&ts, NULL);
        }
        if (xr_frames >= 300) {   /* once every 300 XR frames */
            double t = now_s();
            unsigned g = g_gsp_top_swaps, p = g_vid_presented;
            unsigned cp[2], sk[VR_SKIP_N], lf, pf, iwn, xwn, fwn, fwt; double iws, iwm, xws, xwm, fws, fwm;
            pthread_mutex_lock(&P.mx);
            cp[0] = P.copies[0]; cp[1] = P.copies[1]; memcpy(sk, P.skips, sizeof sk); lf = P.layer_frames; pf = P.proj_frames; iwn = P.iw_n; iws = P.iw_sum; iwm = P.iw_max;
            xws = P.xw_sum; xwm = P.xw_max; xwn = P.xw_n; fws = P.fw_sum; fwm = P.fw_max; fwn = P.fw_n; fwt = P.fw_to;
            P.xw_sum = P.xw_max = P.fw_sum = P.fw_max = 0; P.xw_n = P.fw_n = P.fw_to = 0; P.iw_n = 0; P.iw_sum = P.iw_max = 0;
            memset(P.copies, 0, sizeof P.copies); memset(P.skips, 0, sizeof P.skips); P.layer_frames = 0; P.proj_frames = 0;
            pthread_mutex_unlock(&P.mx);
            vlog("stats: %u XR frames in %.2f s (%.1f/s, headset %.1f Hz, %u with layers, %u of them projection layers); game: %u frames presented by the window, %u top-screen swaps; "
                 "eye pairs copied to XR %u/%u (released), skipped: no-left %u no-right %u wait-timeout %u acquire-fail %u size %u label %u%s",
                 xr_frames, t - last_log, (t - last_log) > 0 ? xr_frames / (t - last_log) : 0.0, period_hz, lf, pf, p - last_pres, g - last_game, cp[0], cp[1],
                 sk[VR_SKIP_NO_HIRES_L], sk[VR_SKIP_NO_HIRES_R], sk[VR_SKIP_WAIT_TIMEOUT], sk[VR_SKIP_ACQUIRE_FAIL], sk[VR_SKIP_SIZE], sk[VR_SKIP_LABEL], P.dead ? " [picture path DISABLED]" : "");
            vlog("waits (ms, avg/max): xrWaitFrame %.3f/%.3f, xrBeginFrame %.3f/%.3f, xrEndFrame %.3f/%.3f | main thread: xr_queue_lock %.3f/%.3f (%u), "
                 "swapchain image wait %.3f/%.3f (%u), release fence wait %.3f/%.3f (%u, %u timeouts)",
                 P.tm[0][2] ? P.tm[0][0] / P.tm[0][2] : 0.0, P.tm[0][1], P.tm[1][2] ? P.tm[1][0] / P.tm[1][2] : 0.0, P.tm[1][1],
                 P.tm[2][2] ? P.tm[2][0] / P.tm[2][2] : 0.0, P.tm[2][1], xwn ? xws / xwn : 0.0, xwm, xwn, iwn ? iws / iwn : 0.0, iwm, iwn,
                 fwn ? fws / fwn : 0.0, fwm, fwn, fwt);
            memset(P.tm, 0, sizeof P.tm);
            if (vr_xr_live()) label_stats_print("OpenXR, per 300 XR frames", t - last_log);
            if (g_pace) { pace_print("", &PC.win); memset(&PC.win, 0, sizeof PC.win); PC.run_win = 0; }
            xr_frames = 0; last_game = g; last_pres = p; last_log = t;
        }
    }
    g_running = 0;   /* the main thread stops using the swapchains */
    g_focus_state = -1;   /* the session is over, given up or closed: vibration goes by the window's focus again */
    if (g_pace) pace_print("total: ", &PC.tot);
    vlog("thread: exiting");
    return NULL;
}

void vr_xr_start(VkInstance inst, VkPhysicalDevice phys, VkDevice dev, uint32_t qfam, uint32_t family_queues) {
    if (!g_active) return;
    XrGraphicsBindingVulkan2KHR gb; memset(&gb, 0, sizeof gb);
    gb.type = XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR; gb.instance = inst; gb.physicalDevice = phys; gb.device = dev; gb.queueFamilyIndex = qfam; gb.queueIndex = 1;
    XrSessionCreateInfo sci = { XR_TYPE_SESSION_CREATE_INFO }; sci.next = &gb; sci.systemId = g_sys;
    pic_cfg();
    video_xr_lock(); xq_lock(); XrResult r = xrCreateSession(g_inst, &sci, &g_sess); xq_unlock(); video_xr_unlock();
    if (r != XR_SUCCESS) { vlog("FAILED xrCreateSession: %s", rs(r)); g_sess = XR_NULL_HANDLE; vr_xr_abort(); return; }
    vlog("xrCreateSession OK; XR queue: family %u, index 1 (the game uses index 0; the family has %u queues); own lock xr_queue_lock", qfam, family_queues);
    XrReferenceSpaceCreateInfo rc = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; rc.poseInReferenceSpace.orientation.w = 1.0f;
    rc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    r = xrCreateReferenceSpace(g_sess, &rc, &g_space);
    if (r != XR_SUCCESS) {
        vlog("LOCAL reference space failed: %s; trying STAGE", rs(r));
        rc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE; r = xrCreateReferenceSpace(g_sess, &rc, &g_space);
        if (r != XR_SUCCESS) { vlog("FAILED STAGE reference space: %s", rs(r)); g_space = XR_NULL_HANDLE; xrDestroySession(g_sess); g_sess = XR_NULL_HANDLE; vr_xr_abort(); return; }
        vlog("reference space STAGE OK");
    } else vlog("reference space LOCAL OK");
    g_space_type = rc.referenceSpaceType;
    {   /* VIEW space for the initial head pose; a failure only means the fallback quad pose */
        XrReferenceSpaceCreateInfo hc = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; hc.poseInReferenceSpace.orientation.w = 1.0f; hc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        XrResult hr = xrCreateReferenceSpace(g_sess, &hc, &g_head_space);
        if (hr != XR_SUCCESS) { g_head_space = XR_NULL_HANDLE; vlog("VIEW reference space failed: %s (the quad gets a fixed pose)", rs(hr)); }
        vlog("quad: width %.2f m, distance %.2f m, height from the eye image's own shape (PWR_ALBW_VR_QUAD=<distance>,<width>); swapeyes %d",
             P.quad_w, P.quad_dist, P.swapeyes);   /* the real swapchain formats and sizes are logged when they are made */
    }
    g_stop = 0;
    if (pthread_create(&g_thr, NULL, xr_thread, NULL)) {
        vlog("FAILED to start the XR thread");
        xrDestroySpace(g_space); g_space = XR_NULL_HANDLE; xrDestroySession(g_sess); g_sess = XR_NULL_HANDLE; vr_xr_abort(); return;
    }
    g_thr_started = 1;
    vlog("XR thread started (the game loop is not paced by it)");
}

void vr_xr_shutdown(void) {
    if (!g_inst) return;
    if (g_thr_started) { g_stop = 1; pthread_join(g_thr, NULL); g_thr_started = 0; vlog("shutdown: XR thread joined"); }
    g_running = 0;
    if (g_sess) { video_xr_lock(); g_gv = 1; xq_lock(); P.dead = 1; pic_destroy_locked(); xq_unlock(); g_gv = 0; video_xr_unlock(); }   /* swapchains before the session; nothing stays acquired */
    if (g_head_space) { XrResult r = xrDestroySpace(g_head_space); g_head_space = XR_NULL_HANDLE; vlog("shutdown: xrDestroySpace(view): %s", rs(r)); }
    if (g_space) { XrResult r = xrDestroySpace(g_space); g_space = XR_NULL_HANDLE; vlog("shutdown: xrDestroySpace: %s", rs(r)); }
    if (g_sess) { xq_lock(); XrResult r = xrDestroySession(g_sess); xq_unlock(); g_sess = XR_NULL_HANDLE; vlog("shutdown: xrDestroySession: %s", rs(r)); }
    XrResult r = xrDestroyInstance(g_inst); g_inst = XR_NULL_HANDLE; g_active = 0;
    vlog("shutdown: xrDestroyInstance: %s", rs(r));
}
