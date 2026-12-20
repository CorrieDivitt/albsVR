/* Frame interpolation: 60, 90, 120 and 144 FPS from Super Mario 3D Land's 30.
 *
 * The game advances by a fixed step a frame at 30 frames a second (two VBlanks a frame, in play and in its cutscenes),
 * so it keeps its own rate, and the pictures between are made here: each frame's GPU work for the top screen's left eye is kept
 * (its GX commands from the touch screen's transfer before it to the left eye's transfer, with each command list's bytes,
 * and the PICA state they started from), with the vertex shader's float uniforms at each of its draws. A picture at time t
 * between frame N-1 (t = 0) and frame N (t = 1) is frame N's work run again (gsp.c gsp_fi_replay) with each draw's
 * uniforms (the camera, each model's matrices, the skeletons' bones, the HUD's places) moved from N's toward those of
 * the same draw in N-1: draws are matched by their shader, vertex and index buffers, count, texture and target, in order,
 * and among those alike (two birds, two eyes) the one whose uniforms are nearest, each of N-1's taken once.
 * The run again draws into shadow copies of the game's render targets (VRAM addresses moved by FI_SHADOW past the 6 MB
 * the 3DS has), so the game's own targets and its next frame's work are left alone, and its left eye's transfer goes to a
 * picture of its own (FI_OUT_VA), which video.c shows in place of the game's framebuffer. The picture shown is one game
 * frame late (17 ms in play): N-1 to N while N+1 is under way. What the CPU moves itself (some particles) moves at the
 * game's rate.
 * A uniform that jumps (a camera cut, a teleport, a counter) is drawn as in N, and so are the uniforms changed next to it
 * (the rest of its matrix, its skeleton's other bones): a matrix half blended and half not twisted the title screen's
 * birds at 120 FPS (2026-12-05, the user: "at 120 fps the birds go CRAZY in the home screen"). */
#include "frame_interp.h"
#include "pica_int.h"
#include "gpu.h"
#include "state.h"
#include "cpu.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern V4 pica_vs_cf[96];

typedef struct {
    uint32_t key[6]; V4 cf[96];
    V4 dcf[96]; int has_d;       /* its uniforms' change from its match in the frame before (has_d: it had one) */
    uint32_t own[3];             /* the vectors set for it (the others as the draw before it left them) */
    int depth;                   /* drawn with a depth test: in the world (the camera's: match_frames) */
    uint32_t khash; int alike, nth, placed;   /* its key, hashed; the frame's draws alike, which of them it is; whether any of them sets a place (c25-c27) */
    int cam_row;                 /* its camera rows (c3-c5) changed as the camera moved: never a jump */
    int cam_here;                /* its c3-c5 are the camera's: drawn as in N, it still follows the camera (camera_only) */
    int cam_second;              /* so are its c90-c92 */
    uint32_t ibh, vbh;           /* (PWR_FI_VBCHECK: its buffers' hashes as recorded) */
    uint32_t vbase, voff[12], ioff;   /* its buffers' copy (vtx_copy; 0 none), the loaders' and indices' offsets from it */
} FiDraw;
typedef struct { uint32_t va, n, off; } FiJump;   /* a command buffer a list jumped to (0x23C/0x23D): its bytes in the arena */
typedef struct { double m[3][4]; } Aff;
typedef struct {
    Aff back; int back_ok;       /* the camera from this frame back to the one before (find_camera) */
    int votes, voters;           /* (PWR_FI_WHY: how many draws agreed on it, of how many) */
    FiCmd *cmds; int ncmd, capc;
    uint8_t *arena; size_t narena, capa;
    FiJump *jumps; int njump, capj;
    FiDraw *draws; int ndraw, capd;
    int *match; int capm;
    SBuf start;
    double done;
    double anchor;   /* its place on a steady timeline of the game's frames (fi_note_transfer): pictures' moments count from it */
    int ok;
    int menu;   /* the touch screen's menu was drawn into its left eye (pica.c): its pictures get it too */
    int hud;    /* the touch screen's course HUD was drawn into it (pica.c hud_replay): its pictures get it too */
    unsigned seq;   /* the game's frames shown when it was recorded (gsp.c g_gsp_top_frames) */
    uint32_t made[64][2]; int nmade;   /* VRAM the frame writes (its targets, its fills', copies' and transfers' outputs) */
    uint32_t vused;   /* its buffer copies' area (FI_VTX_PA): bytes taken */
} FiFrame;

static FiFrame frames[3];
static int rec_i = 0, cur_i = -1, prev_i = -1;   /* being recorded, the last whole (N), the one before (N-1) */
static int phase;                                /* 0 waiting for a frame's first command, 1 recording, 2 its right eye and touch screen */
static int after_right;                          /* recording since the right eye: the next frame, or the touch screen first (fi_note_transfer) */
static V4 last_rec[96]; static int last_rec_ok;  /* the frame before's last draw's uniforms (fi_draw_pre: the first draw's own) */
static int on;                                   /* interpolation wanted (fi_set_enabled) */
int g_fi_replaying;                              /* gsp.c is running frame N again */
static double fi_t;
static int replay_draw;                          /* the draw of the run again (index into N's) */
static V4 saved_cf[96]; static int overridden;
static unsigned st_shifted;   /* runs held as tables that moved along (fi_stats) */
static unsigned st_pictures, st_draws, st_blended, st_jumps, st_batches; static double st_ms, st_t, st_begin;   /* fi_stats */
static unsigned st_frames, st_repeats;   /* the game's frames, those that drew the one before again (fi_stats) */
static unsigned st_vcopy, st_vcopies, st_vfull;   /* bytes of buffers copied, draws, frames whose area filled (fi_stats) */
static int rp_draws, rp_blended, rp_jumped, rp_unmatched; static uint32_t rp_key[6];   /* this picture's (PWR_FI_TRACE) */
/* PWR_FI_TRACE=1: the first lines of each trace; =<s> above 1: every line from that run time (from the first ask) for 1.5 s */
static double now_s(void);
int fi_trace(int *count, int cap) {
    static double from = -2, t0;
    if (from == -2) { const char *e = getenv("PWR_FI_TRACE"); from = e ? atof(e) : -1; t0 = now_s(); }
    if (from < 0) return 0;
    if (from <= 1) return (*count)++ < cap;
    extern double albw_test_clock(double t0);   /* (PWR_TEST_FROM_LOAD=1: from the quick load) */
    const double t = getenv("PWR_TEST_FROM_LOAD") ? albw_test_clock(t0) : now_s() - t0;
    return t >= from && t < from + 1.5;
}
static pthread_mutex_t L = PTHREAD_MUTEX_INITIALIZER;
volatile unsigned g_fi_pictures;                 /* pictures made (video.c presents each) */
static double last_picture_t = -1;
static double period = 1.0 / 60;   /* the time between the game's frames (fi_note_transfer) */

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + t.tv_nsec * 1e-9; }

extern int albw_vrcam_active(void);   /* albw/vr_camera.cpp */
void fi_set_enabled(int enabled) {
    { extern int vr_xr_world(void); static int told; if (enabled && vr_xr_world()) { enabled = 0; if (!told++) fprintf(stderr, "vr: frame interpolation forced off (PWR_ALBW_VR or PWR_ALBW_VR_FAKEPOSE)\n"); } }
    if (enabled && albw_vrcam_active()) { enabled = 0; fprintf(stderr, "vrcam: frame interpolation forced off (PWR_ALBW_VR_CAM)\n"); }
    pthread_mutex_lock(&L);
    if (on != (enabled != 0)) { on = enabled != 0; phase = 0; cur_i = prev_i = -1; rec_i = 0; }
    pthread_mutex_unlock(&L);
    fprintf(stderr, "[settings] frame interpolation %s\n", enabled ? "on" : "off");
}
int fi_enabled(void) { return on; }

static void frame_reset(FiFrame *f) {
    f->ncmd = 0; f->narena = 0; f->ndraw = 0; f->start.n = 0; f->ok = 0; f->nmade = 0; f->vused = 0; f->njump = 0;
}
/* VRAM [lo, hi) written by the frame: run again, it goes to the shadow copy; what the frame does not write (the textures
   the game put in VRAM when the course loaded) is read where it is */
static void made_add(FiFrame *f, uint32_t lo, uint32_t hi) {
    if (hi > 0x1F600000u) hi = 0x1F600000u;
    if (lo < 0x1F000000u) lo = 0x1F000000u;
    if (lo >= hi) return;
    for (int i = 0; i < f->nmade; i++) if (f->made[i][0] <= lo && hi <= f->made[i][1]) return;
    if (f->nmade < 64) { f->made[f->nmade][0] = lo; f->made[f->nmade][1] = hi; f->nmade++; }
}
static int made_has(const FiFrame *f, uint32_t va) {
    for (int i = 0; i < f->nmade; i++) if (va >= f->made[i][0] && va < f->made[i][1]) return 1;
    return 0;
}

/* gsp.c, before each GX command the game sent runs (not the runs again): kept while a frame's left eye is recorded */
void fi_note_cmd(const uint32_t w[8], const uint8_t *list) {
    if (!on || g_fi_replaying) return;
    FiFrame *f = &frames[rec_i];
    if (phase == 0) {   /* the frame's first command: the PICA state it starts from */
        frame_reset(f);
        pica_state_save(&f->start);
        phase = 1;
    }
    if (phase != 1) return;
    if (f->ncmd == f->capc) {
        int cap = f->capc ? f->capc * 2 : 256;
        FiCmd *p = realloc(f->cmds, (size_t)cap * sizeof *p); if (!p) { phase = 2; return; }
        f->cmds = p; f->capc = cap;
    }
    FiCmd *c = &f->cmds[f->ncmd++];
    memcpy(c->w, w, sizeof c->w);
    switch (w[0] & 0xff) {   /* what it writes */
    case 0x00: made_add(f, w[2], w[2] + w[3]); break;   /* RequestDma */
    case 0x02: if (w[1]) made_add(f, w[1], w[3]); if (w[4]) made_add(f, w[4], w[6]); break;   /* MemoryFill */
    case 0x03: made_add(f, w[2], w[2] + (w[4] & 0xffff) * (w[4] >> 16) * 4); break;   /* DisplayTransfer */
    case 0x04: made_add(f, w[2], w[2] + w[3] * 2); break;   /* TextureCopy (its gaps: at most twice the bytes) */
    }
    c->off = c->size = 0;
    if ((w[0] & 0xff) == 0x01 && list && w[2] && w[2] <= (8u << 20)) {
        if (f->narena + w[2] > f->capa) {
            size_t cap = f->capa ? f->capa * 2 : (1u << 20);
            while (cap < f->narena + w[2]) cap *= 2;
            uint8_t *p = realloc(f->arena, cap); if (!p) { phase = 2; return; }
            f->arena = p; f->capa = cap;
        }
        memcpy(f->arena + f->narena, list, w[2]);
        c->off = (uint32_t)f->narena; c->size = w[2];
        f->narena += w[2];
    }
}

/* pica.c, a list of the frame jumping to another command buffer (0x23C/0x23D): its bytes kept too, and a run again
   jumps to the copy (fi_jump_bytes). Read where they were, the buffers the game's lists jump to held a later frame's
   commands by the time the frame was run again (A Link Between Worlds fills them again for the frame after): a picture
   between drew another frame's draws, from one of them on, with this frame's uniforms, triangles stretched from one
   object to another (thin lines across the view, as the camera zoomed on a weathervane at 144 FPS, 2026-12-08) */
static const FiFrame *replay_f; static int replay_jump;   /* the frame being run again, its next jump (fi_replay_begin) */
static unsigned st_jruns, st_jdiff;   /* jumps run again from their copies; of them, those the game had changed by then (fi_stats) */
static const uint8_t *jump_copy(const FiFrame *f, int k) {
    const FiJump *j = &f->jumps[k];
    st_jruns++; st_jdiff += memcmp(f->arena + j->off, g_mem + j->va, j->n) != 0;
    return f->arena + j->off;
}
void fi_note_jump(uint32_t va, uint32_t n) {
    if (!on || g_fi_replaying || phase != 1 || !n || n > (8u << 20) || pica_overlay_replaying()) return;
    FiFrame *f = &frames[rec_i];
    if (f->njump == f->capj) {
        int cap = f->capj ? f->capj * 2 : 64;
        FiJump *p = realloc(f->jumps, (size_t)cap * sizeof *p); if (!p) { phase = 2; return; }
        f->jumps = p; f->capj = cap;
    }
    if (f->narena + n > f->capa) {
        size_t cap = f->capa ? f->capa * 2 : (1u << 20);
        while (cap < f->narena + n) cap *= 2;
        uint8_t *p = realloc(f->arena, cap); if (!p) { phase = 2; return; }
        f->arena = p; f->capa = cap;
    }
    memcpy(f->arena + f->narena, g_mem + va, n);
    f->jumps[f->njump++] = (FiJump){ va, n, (uint32_t)f->narena };
    f->narena += n;
}
const uint8_t *fi_jump_bytes(uint32_t va, uint32_t n) {
    const FiFrame *f = replay_f;
    if (!g_fi_replaying || !f) return NULL;
    if (replay_jump < f->njump && f->jumps[replay_jump].va == va && f->jumps[replay_jump].n == n) return jump_copy(f, replay_jump++);
    for (int k = 0; k < f->njump; k++)   /* (out of order: the first alike) */
        if (f->jumps[k].va == va && f->jumps[k].n == n) { replay_jump = k + 1; return jump_copy(f, k); }
    static int told; if (told++ < 5) fprintf(stderr, "fi: a run again jumps to a command buffer the frame did not (%08x, %u bytes): read where it is\n", va, n);
    return NULL;
}

/* how far apart two draws' uniforms are (the sum of their differences) */
static float cf_distance(const V4 *a, const V4 *b) {
    float s = 0.f;
    for (int r = 0; r < 96; r++) s += fabsf(a[r].x - b[r].x) + fabsf(a[r].y - b[r].y) + fabsf(a[r].z - b[r].z) + fabsf(a[r].w - b[r].w);
    return s;
}
/* how far apart two draws are by the vectors either sets for itself (FiDraw.own): the ones left by the draws before
   (a table of the sparkles' matrices, changing every frame) are the same for both and hid the ones that tell two alike
   apart, and A Link Between Worlds' hearts, one quad each with the same texture, were paired the wrong way round when
   N-1 had a draw more before them: each was drawn halfway to the other in the pictures between (2026-12-09). The whole
   when neither sets any. (PWR_FI_MATCH_ALL=1: the whole, as before) */
static float cf_distance_own(const FiDraw *a, const FiDraw *b) {
    static int all = -1; if (all < 0) all = getenv("PWR_FI_MATCH_ALL") != NULL;
    float s = 0.f; int any = 0;
    for (int r = 0; r < 96 && !all; r++) {
        if (!((a->own[r >> 5] | b->own[r >> 5]) >> (r & 31) & 1)) continue;
        any = 1;
        s += fabsf(a->cf[r].x - b->cf[r].x) + fabsf(a->cf[r].y - b->cf[r].y) + fabsf(a->cf[r].z - b->cf[r].z) + fabsf(a->cf[r].w - b->cf[r].w);
    }
    return any ? s : cf_distance(a->cf, b->cf);
}
/* the change over those vectors alone (mask: 96 bits), all four parts or their last alone (w: a transform row's move) */
static float cf_distance_mask(const FiDraw *a, const FiDraw *b, const uint32_t mask[3], int w_only) {
    float s = 0.f;
    for (int r = 0; r < 96; r++) {
        if (!(mask[r >> 5] >> (r & 31) & 1)) continue;
        s += fabsf(a->cf[r].w - b->cf[r].w);
        if (!w_only) s += fabsf(a->cf[r].x - b->cf[r].x) + fabsf(a->cf[r].y - b->cf[r].y) + fabsf(a->cf[r].z - b->cf[r].z);
    }
    return s;
}
/* the draws of frame N matched with those of N-1: the same key, near the same place in the order (32 back, 64 ahead),
   each of N-1's once; among several alike (two birds, two eyes), the nearest uniforms pair first, over the whole frame
   (the first ahead was taken before: alike draws in another order were blended into each other; then each draw in
   order took the nearest left: a bird the game drew again after skipping it (beside its 3DS view, the title's) took
   the other bird's place in N-1 when it came first, and was drawn between the two, 2026-12-05) */
typedef struct { int i, k; float d; } FiCand;
static unsigned g_fi_far_count;   /* draws paired far out of line, unpaired (the [perf] line) */
static unsigned g_fi_part_count;  /* draws matched with another part of their mesh (the [perf] line) */
static int cand_order(const void *x, const void *y) {
    const FiCand *a = x, *b = y;
    return a->d < b->d ? -1 : a->d > b->d ? 1 : a->i != b->i ? a->i - b->i : a->k - b->k;
}
/* ---- the camera between two frames ----
   A world draw carries the camera in c3-c5 (its rows, the mesh's scale and corner in them) or in c90-c92, and its place in
   the world in c25-c27. A draw with no pair in N-1 (new in the view), or held as in N (a batch of objects, an effect's
   quads), stood still on the screen in the pictures between while the world moved past. So the camera's change between the
   frames is found, from the draws that can only be each other (a key once in each frame), the change most of them agree
   on: such a draw follows it (camera_only), and it is taken out of the distances draws alike are paired by. From
   3DNewLand, where the shadows, flowers and coins flickered as its camera turned (its #9); here the places are mostly set
   apart from the camera, and few draws were off. (PWR_FI_NO_CAMERA=1: as before) */
#define WORLD .01f     /* this game's world is drawn a hundredth the size of Super Mario 3D Land's, which the distances here are for */
#define ROW_CAM 3
#define ROW_PLACE 25
#define ROW_SECOND 90   /* the camera again: the meshes with bones are drawn by this one */
static void aff_of(const V4 *c, Aff *a) { for (int r = 0; r < 3; r++) { a->m[r][0] = c[r].x; a->m[r][1] = c[r].y; a->m[r][2] = c[r].z; a->m[r][3] = c[r].w; } }
static int aff_change(const V4 *to, const V4 *from, Aff *d) {   /* d x from = to */
    Aff t, f; aff_of(to, &t); aff_of(from, &f);
    const double (*m)[4] = (const double (*)[4])f.m;
    const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2], c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    double size = 0; for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) size += fabs(m[r][c]);
    if (!isfinite(det) || !(fabs(det) > 1e-9 * size * size * size)) return 0;
    const double inv[3][3] = {
        { c00 / det, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det },
        { c01 / det, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det },
        { c02 / det, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det } };
    for (int r = 0; r < 3; r++) {
        double moved = t.m[r][3];
        for (int c = 0; c < 3; c++) {
            d->m[r][c] = t.m[r][0] * inv[0][c] + t.m[r][1] * inv[1][c] + t.m[r][2] * inv[2][c];
            moved -= d->m[r][c] * m[c][3];
        }
        d->m[r][3] = moved;
        for (int c = 0; c < 4; c++) if (!isfinite(d->m[r][c])) return 0;
    }
    return 1;
}
static int aff_same(const Aff *a, const Aff *b) {
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) if (fabs(a->m[r][c] - b->m[r][c]) > 2e-3) return 0;
        if (fabs(a->m[r][3] - b->m[r][3]) > 4.0 * WORLD) return 0;
    }
    return 1;
}
static Aff cam; static int cam_ok;   /* N-1's view into N's */
static int cam_smooth;               /* a camera that moves, not a cut */
static int no_camera(void) { static int no = -1; if (no < 0) no = getenv("PWR_FI_NO_CAMERA") != NULL; return no; }
static double cam_axes[3][3];       /* N's camera rows' columns, each of length 1 (the meshes' scales taken out) */
static unsigned st_cam, st_nocam;    /* frames with the camera's change found, without (fi_stats) */
static void draw_kinds(FiFrame *f) {   /* each draw's key hashed, how many alike, whether any alike sets a place */
    for (int i = 0; i < f->ndraw; i++) {
        uint32_t h = 2166136261u;
        for (int k = 0; k < 6; k++) h = (h ^ f->draws[i].key[k]) * 16777619u;
        f->draws[i].khash = h;
    }
    for (int i = 0; i < f->ndraw; i++) {
        FiDraw *d = &f->draws[i]; d->alike = d->nth = 0; d->placed = 0;
        for (int k = 0; k < f->ndraw; k++) if (f->draws[k].khash == d->khash) { d->alike++; d->nth += k < i; d->placed |= (f->draws[k].own[0] & (7u << ROW_PLACE)) != 0; }
    }
}
static int axes_of(const V4 *c, double ax[3][3]) {
    for (int k = 0; k < 3; k++) {
        double l = 0; for (int r = 0; r < 3; r++) { ax[r][k] = (&c[r].x)[k]; l += ax[r][k] * ax[r][k]; }
        l = sqrt(l); if (!(l > 1e-12) || !isfinite(l)) return 0;
        for (int r = 0; r < 3; r++) ax[r][k] /= l;
    }
    return 1;
}
static void find_camera(FiFrame *n, const FiFrame *p) {
    cam_ok = cam_smooth = 0; n->back_ok = 0;
    for (int i = 0; i < n->ndraw; i++) n->draws[i].cam_here = n->draws[i].cam_second = 0;
    Aff votes[48]; int who[48], nv = 0;
    for (int i = 0; i < n->ndraw && nv < 48; i++) {
        const FiDraw *d = &n->draws[i];
        if (d->alike != 1 || !d->depth) continue;
        for (int k = 0; k < p->ndraw; k++) {
            const FiDraw *e = &p->draws[k];
            if (e->khash != d->khash) continue;
            if (e->alike == 1 && e->depth && aff_change(&d->cf[ROW_CAM], &e->cf[ROW_CAM], &votes[nv])) who[nv++] = i;
            break;
        }
    }
    int best = -1, best_n = 0;
    for (int a = 0; a < nv; a++) { int c = 0; for (int b = 0; b < nv; b++) c += aff_same(&votes[a], &votes[b]); if (c > best_n) { best_n = c; best = a; } }
    n->votes = best_n; n->voters = nv;
    if (best < 0 || best_n < 4 || best_n * 3 < nv) { st_nocam++; return; }
    cam = votes[best]; cam_ok = 1; st_cam++;
    const double turn = (cam.m[0][0] + cam.m[1][1] + cam.m[2][2] - 1.0) * .5;   /* (the cosine of its turn) */
    cam_smooth = turn > .94 && fabs(cam.m[0][3]) + fabs(cam.m[1][3]) + fabs(cam.m[2][3]) < 600.0 * WORLD;   /* (under 20 degrees a frame) */
    if (!cam_smooth || !axes_of(&n->draws[who[best]].cf[ROW_CAM], cam_axes)) return;
    for (int r = 0; r < 3; r++) {   /* (a turn and a move: its inverse) */
        n->back.m[r][3] = 0;
        for (int c = 0; c < 3; c++) { n->back.m[r][c] = cam.m[c][r]; n->back.m[r][3] -= cam.m[c][r] * cam.m[c][3]; }
    }
    n->back_ok = 1;
    for (int i = 0; i < n->ndraw; i++) {   /* the draws with this camera in c3-c5 (each mesh's scale along its axes) */
        double ax[3][3], off = 0;
        n->draws[i].cam_second = 0;
        if (!n->draws[i].depth) continue;
        if (axes_of(&n->draws[i].cf[ROW_SECOND], ax)) {
            for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) off = fmax(off, fabs(ax[r][c] - cam_axes[r][c]));
            n->draws[i].cam_second = off < 2e-3;
        }
        if (!axes_of(&n->draws[i].cf[ROW_CAM], ax)) continue;
        off = 0;
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) off = fmax(off, fabs(ax[r][c] - cam_axes[r][c]));
        n->draws[i].cam_here = off < 2e-3;
    }
}
/* a draw of N's from one of N-1's in the world: the camera's rows as they would be with the camera moved, its place */
static void moved_row(const V4 *from, int r, double out[4]) {
    for (int c = 0; c < 4; c++) out[c] = cam.m[r][0] * (&from[0].x)[c] + cam.m[r][1] * (&from[1].x)[c] + cam.m[r][2] * (&from[2].x)[c];
    out[3] += cam.m[r][3];
}
static float world_distance(const FiDraw *a, const FiDraw *b) {
    double s = 0;
    for (int r = 0; r < 3; r++) { double q[4]; moved_row(&b->cf[ROW_CAM], r, q); s += fabs(a->cf[ROW_CAM + r].w - q[3]); }
    if (a->placed || b->placed) for (int r = ROW_PLACE; r < ROW_PLACE + 3; r++) s += fabsf(a->cf[r].w - b->cf[r].w);
    return isfinite(s) ? (float)s : 1e9f;
}
/* how far apart two draws alike are: in the world when both are in it and the camera's change is known (their other
   values told apart only where the places are the same), else over the vectors they set */
static float pair_distance(const FiDraw *a, const FiDraw *b) {
    const float own = cf_distance_own(a, b);
    if (!cam_ok || !a->cam_here || !b->cam_here) return own;   /* (the effects keep their places elsewhere) */
    return world_distance(a, b) + fminf(own, 4000.f * WORLD) * 1e-3f;
}
static void match_frames(FiFrame *n, const FiFrame *p) {
    if (n->capm < n->ndraw) { int *m = realloc(n->match, (size_t)n->ndraw * sizeof *m); if (!m) { n->ndraw = 0; return; } n->match = m; n->capm = n->ndraw; }
    static unsigned char *used; static int capu;
    static FiCand *cand; static size_t capc;
    for (int i = 0; i < n->ndraw; i++) n->match[i] = -1;
    draw_kinds(n); cam_ok = 0;
    if (!p) return;
    find_camera(n, p);
    if (no_camera()) cam_ok = cam_smooth = 0;   /* (found for PWR_FI_AWAY alone) */
    if (capu < p->ndraw) {
        unsigned char *u = realloc(used, (size_t)p->ndraw);
        if (!u) return;
        used = u; capu = p->ndraw;
    }
    memset(used, 0, (size_t)p->ndraw);
    size_t nc = 0;
    int j = 0;
    for (int i = 0; i < n->ndraw; i++) {   /* each draw's candidates (the window follows the nearest's place) */
        int best = -1; float best_d = 0.f;
        for (int k = j > 32 ? j - 32 : 0; k < p->ndraw && k < j + 64; k++) {
            if (memcmp(n->draws[i].key, p->draws[k].key, sizeof n->draws[i].key)) continue;
            /* the interface's draws alike (no depth test), as many as in N-1: each with the one at its place among them. By
               their values the timer's last digit, going from 389 to 388, was nearer the middle 8 than the 9 in its own
               place, and the pictures between drew it on its way from there (2026-12-13). (PWR_FI_2D_NEAREST=1: as before) */
            static int near2d = -1; if (near2d < 0) near2d = getenv("PWR_FI_2D_NEAREST") != NULL;
            if (!near2d && !n->draws[i].depth && n->draws[i].alike == p->draws[k].alike && n->draws[i].nth != p->draws[k].nth) continue;
            const float d = pair_distance(&n->draws[i], &p->draws[k]);
            if (nc == capc) {
                size_t cap = capc ? capc * 2 : 4096;
                FiCand *c = realloc(cand, cap * sizeof *c); if (!c) return;
                cand = c; capc = cap;
            }
            cand[nc++] = (FiCand){ i, k, d };
            if (best < 0 || d < best_d) { best = k; best_d = d; if (d == 0.f) break; }
        }
        if (best >= j) j = best + 1;
    }
    qsort(cand, nc, sizeof *cand, cand_order);
    for (size_t c = 0; c < nc; c++)
        if (n->match[cand[c].i] < 0 && !used[cand[c].k]) { n->match[cand[c].i] = cand[c].k; used[cand[c].k] = 1; }
    /* A draw left without a match: one of N-1's of the same mesh (shader, vertices, texture, target) whatever its indices'
       part. The ground is drawn by pieces of a mesh, a part of its indices each, and the part changes as the camera moves
       (a piece from 8050c6e0, 66 indices in one frame, 279 in another): unmatched, it was drawn as in N while the ground
       beside it was drawn between, and as the camera turned the sea showed through the cracks along the cliffs and
       across the grass (2026-12-09, the user's clip at 2:08 and 2:25 outside Link's house; ~6 such pieces a frame).
       Nearest first, as above. (PWR_FI_MATCH_PART=0: not, as before) */
    {
        static int part = -1; if (part < 0) { const char *e = getenv("PWR_FI_MATCH_PART"); part = !(e && *e == '0'); }
        nc = 0;
        for (int i = 0; i < n->ndraw && part; i++) {
            if (n->match[i] >= 0) continue;
            const uint32_t *ki = n->draws[i].key;
            for (int k = 0; k < p->ndraw; k++) {
                const uint32_t *kk = p->draws[k].key;
                if (used[k] || ki[0] != kk[0] || ki[1] != kk[1] || ki[4] != kk[4] || ki[5] != kk[5]) continue;
                if (nc == capc) {
                    size_t cap = capc ? capc * 2 : 4096;
                    FiCand *c = realloc(cand, cap * sizeof *c); if (!c) { nc = 0; break; }
                    cand = c; capc = cap;
                }
                cand[nc++] = (FiCand){ i, k, pair_distance(&n->draws[i], &p->draws[k]) };
            }
        }
        if (nc) {
            qsort(cand, nc, sizeof *cand, cand_order);
            for (size_t c = 0; c < nc; c++)
                if (n->match[cand[c].i] < 0 && !used[cand[c].k]) { n->match[cand[c].i] = cand[c].k; used[cand[c].k] = 1; g_fi_part_count++; }
        }
    }
    /* A pair far out of line with the other pairs of its kind is none: A Link Between Worlds' castle braziers throw up
       flakes of fire, each its own draw alike to the rest, and one new at one brazier was paired with one gone at the
       other, the last left: drawn halfway between the two in the pictures between, a flame flitting across the wall
       between them (2026-12-09, the user's clip at 1:18). Its distance more than 4 times the median of the others
       alike (and over 1): drawn as in N. (PWR_FI_MATCH_FAR=1: kept, as before)
       Measured over the vectors every one of them and their matches set (their own transforms), never over what one of
       them sets alone: the first of a run of alike draws sets the camera's and the lights' vectors too, the rest only
       their own, so as the camera panned the first changed far more than the rest, was drawn as in N while the ground
       beside it was drawn between, and the sea showed through the cracks between them (2026-12-09, the user's clip at
       2:08, outside Link's house). And by their moves alone (the rows' last parts), not their turns: Link's parts alike
       (one mesh, two places) turn apart as he swings the sword, one fast, and it was drawn as in N, out of step with
       the rest of him. (PWR_FI_FAR_MODE=old: as 0.1.0i, each pair over what it set; =full: all four parts; tests) */
    {
        static int keep_far = -1, far_mode = 0;
        if (keep_far < 0) { keep_far = getenv("PWR_FI_MATCH_FAR") != NULL; const char *e = getenv("PWR_FI_FAR_MODE"); far_mode = !e ? 0 : !strcmp(e, "old") ? 2 : !strcmp(e, "full") ? 1 : 0; }
        static float *dist; static int capd2;
        if (!keep_far && n->ndraw > 1) {
            if (capd2 < n->ndraw) { float *d2 = realloc(dist, (size_t)n->ndraw * sizeof *d2); if (d2) { dist = d2; capd2 = n->ndraw; } }
            if (capd2 >= n->ndraw) {
                for (int i = 0; i < n->ndraw; i++) dist[i] = n->match[i] >= 0 ? cf_distance_own(&n->draws[i], &p->draws[n->match[i]]) : -1.f;
                float others[64]; int ko[64];
                for (int i = 0; i < n->ndraw; i++) {
                    if (n->match[i] < 0 || !(dist[i] > 1.f)) continue;
                    if (cam_ok && n->draws[i].cam_here && p->draws[n->match[i]].cam_here) {   /* in the world: told by how far it went itself */
                        const FiDraw *m = &p->draws[n->match[i]];
                        if (n->draws[i].alike > 1 && world_distance(&n->draws[i], m) > 250.f * WORLD) { g_fi_far_count++; used[n->match[i]] = 0; n->match[i] = -1; dist[i] = -1.f; }
                        continue;
                    }
                    int no = 0;
                    for (int k = 0; k < n->ndraw && no < 64; k++)
                        if (k != i && n->match[k] >= 0 && !memcmp(n->draws[i].key, n->draws[k].key, sizeof n->draws[i].key)) ko[no++] = k;
                    if (!no) continue;
                    uint32_t mask[3];
                    for (int w = 0; w < 3; w++) {
                        mask[w] = n->draws[i].own[w] & p->draws[n->match[i]].own[w];
                        for (int a = 0; a < no; a++) mask[w] &= n->draws[ko[a]].own[w] & p->draws[n->match[ko[a]]].own[w];
                    }
                    if (far_mode == 2) mask[0] = mask[1] = mask[2] = ~0u;
                    if (!(mask[0] | mask[1] | mask[2])) continue;   /* (nothing all of them set: not to be told) */
                    const float di = far_mode == 2 ? dist[i] : cf_distance_mask(&n->draws[i], &p->draws[n->match[i]], mask, far_mode == 0);
                    if (!(di > 1.f)) continue;
                    for (int a = 0; a < no; a++) others[a] = far_mode == 2 ? dist[ko[a]] : cf_distance_mask(&n->draws[ko[a]], &p->draws[n->match[ko[a]]], mask, far_mode == 0);
                    for (int a = 1; a < no; a++) { const float v = others[a]; int b = a - 1; while (b >= 0 && others[b] > v) { others[b + 1] = others[b]; b--; } others[b + 1] = v; }
                    const float median = others[(no - 1) / 2];
                    if (di > 4.f * median) {
                        static int told;
                        g_fi_far_count++;
                        if (told < 3) { told++; fprintf(stderr, "fi: a draw paired far out of line with %d alike (%.3g against %.3g over %d vectors all set): drawn as in N\n", no, di, median,
                                                        __builtin_popcount(mask[0]) + __builtin_popcount(mask[1]) + __builtin_popcount(mask[2])); }
                        used[n->match[i]] = 0; n->match[i] = -1; dist[i] = -1.f;   /* (no longer one of the pairs) */
                    }
                }
            }
        }
    }
    for (int i = 0; i < n->ndraw; i++) {   /* each draw's change since its match (the next frame's jumps are judged by it) */
        FiDraw *d = &n->draws[i];
        d->has_d = n->match[i] >= 0; d->cam_row = 0;
        if (d->has_d) {
            const V4 *a = p->draws[n->match[i]].cf;
            for (int r = 0; r < 96; r++) {
                d->dcf[r].x = d->cf[r].x - a[r].x; d->dcf[r].y = d->cf[r].y - a[r].y;
                d->dcf[r].z = d->cf[r].z - a[r].z; d->dcf[r].w = d->cf[r].w - a[r].w;
            }
            if (cam_smooth && d->cam_here) {   /* the camera's rows as it moved: within 2% of their size, and 100 of its move */
                int as = 1;
                for (int r = 0; r < 3 && as; r++) {
                    double q[4], off = 0, size = 0; moved_row(&a[ROW_CAM], r, q);
                    for (int c = 0; c < 3; c++) { off += fabs((&d->cf[ROW_CAM + r].x)[c] - q[c]); size += fabs(q[c]); }
                    as = off <= .02 * size + 1e-9 && fabs(d->cf[ROW_CAM + r].w - q[3]) < 100.0 * WORLD;
                }
                d->cam_row = as;
            }
        }
    }
    {   /* PWR_FI_DRAWLOG=<first>-<last> (with PWR_FI_TRACE=<s>): those draws' matches in N-1, the others alike there and
           their distances, and the uniforms that changed (a test) */
        static int lo = -2, hi, cnt;
        if (lo == -2) { const char *e = getenv("PWR_FI_DRAWLOG"); lo = -1; if (e) { lo = atoi(e); const char *d = strchr(e, '-'); hi = d ? atoi(d + 1) : lo; } }
        if (lo >= 0 && fi_trace(&cnt, 400)) for (int i = lo; i <= hi && i < n->ndraw; i++) {
            const FiDraw *d = &n->draws[i];
            fprintf(stderr, "fi draw %d of %d, key %x %x %x %x %x %x: ", i, n->ndraw, d->key[0], d->key[1], d->key[2], d->key[3], d->key[4], d->key[5]);
            if (n->match[i] < 0) fprintf(stderr, "unmatched");
            else fprintf(stderr, "<- %d (distance %g)", n->match[i], cf_distance(d->cf, p->draws[n->match[i]].cf));
            fprintf(stderr, "; own rows");
            for (int r = 0; r < 96;) {
                if (!(d->own[r >> 5] >> (r & 31) & 1)) { r++; continue; }
                int e = r; while (e + 1 < 96 && (d->own[(e + 1) >> 5] >> ((e + 1) & 31) & 1)) e++;
                fprintf(stderr, " c%d-%d", r, e); r = e + 1;
            }
            if (n->match[i] >= 0) {
                const FiDraw *m = &p->draws[n->match[i]];
                fprintf(stderr, "; its match's own rows");
                for (int r = 0; r < 96;) {
                    if (!(m->own[r >> 5] >> (r & 31) & 1)) { r++; continue; }
                    int e = r; while (e + 1 < 96 && (m->own[(e + 1) >> 5] >> ((e + 1) & 31) & 1)) e++;
                    fprintf(stderr, " c%d-%d", r, e); r = e + 1;
                }
            }
            fprintf(stderr, "; places:");
            for (int r = 35; r < 96; r += 9) fprintf(stderr, " c%d (%g %g %g)", r, d->cf[r].x, d->cf[r].y, d->cf[r].z);
            fprintf(stderr, "; alike in N-1:");
            for (int k = 0; k < p->ndraw; k++) if (!memcmp(d->key, p->draws[k].key, sizeof d->key)) fprintf(stderr, " %d (%g)", k, cf_distance(d->cf, p->draws[k].cf));
            if (n->match[i] >= 0) {
                const V4 *a = p->draws[n->match[i]].cf;
                for (int r = 0; r < 96; r++)
                    if (memcmp(&a[r], &d->cf[r], sizeof a[r])) fprintf(stderr, " c%d (%g %g %g %g)->(%g %g %g %g)", r, a[r].x, a[r].y, a[r].z, a[r].w, d->cf[r].x, d->cf[r].y, d->cf[r].z, d->cf[r].w);
            }
            fputc('\n', stderr);
        }
    }
    if (p) {   /* the same draws with the same uniforms: the frame before drawn again (fi_stats) */
        int same = n->ndraw == p->ndraw && n->ndraw > 0;
        for (int i = 0; same && i < n->ndraw; i++)
            same = n->match[i] >= 0 && !memcmp(n->draws[i].cf, p->draws[n->match[i]].cf, sizeof n->draws[i].cf);
        st_frames++; st_repeats += (unsigned)same;
    }
}

/* gsp.c, after a display transfer the game sent ran: the top screen's left eye (eye 0: pica.c pica_top_eye), the end of
   the frame's recording; its right eye (1), or the touch screen (out_dim's height 320): the frame's end. Behind, the game
   leaves the touch screen out of every other frame, and such a frame was never recorded: its picture was missing from the
   pictures between, the motion stopped and jumped (#6, 2026-12-12). So the recording begins after the right eye already;
   the touch screen's first draw, when it comes first, stops it (fi_draw_pre) until its picture is sent out. */
void fi_note_transfer(uint32_t out_dim, int eye) {
    if (!on || g_fi_replaying) return;
    static int old = -1; if (old < 0) old = getenv("PWR_EYES_BY_TOUCH") != NULL;   /* (A/B: pica.c) */
    const uint32_t h = out_dim >> 16;
    if (h == 400 && eye == 0 && phase == 1) {
        pthread_mutex_lock(&L);
        FiFrame *f = &frames[rec_i];
        f->ok = f->ncmd > 0;
        after_right = 0;
        if (f->ndraw) { memcpy(last_rec, f->draws[f->ndraw - 1].cf, sizeof last_rec); last_rec_ok = 1; }
        { extern int albw_overlay_menu_shown(void); f->menu = albw_overlay_menu_shown(); }
        { extern int pica_overlay_hud_shown(void); f->hud = pica_overlay_hud_shown(); }
        { extern unsigned g_gsp_top_frames; f->seq = g_gsp_top_frames; }
        f->done = now_s();
        f->anchor = f->done;
        if (cur_i >= 0 && frames[cur_i].ok) {   /* the time between the game's frames, smoothed (1/60 s in play) */
            const double gap = f->done - frames[cur_i].done;
            if (gap > 1.0 / 400 && gap < 0.1) period = period * 0.9 + gap * 0.1;
            /* A frame is done when the GPU has drawn it, a millisecond or two later or sooner with its work: the moments
               counted from that moved each frame, the pictures' steps uneven (a pan's 10.3 px came as 9.9 to 11.1 in a
               rhythm, 2026-12-06, the user's clip). They count from a steady timeline instead: one period after the frame
               before's place, drawn a tenth of the way toward the frame's own time, half the way when the frame came
               late (else the pictures reached its end before the next and repeated it); a frame a half period off
               starts the timeline again (a pause, a load) */
            const double pred = frames[cur_i].anchor + period, err = f->done - pred;
            f->anchor = fabs(err) < period * 0.5 ? pred + err * (err > period * 0.1 ? 0.5 : 0.1) : f->done;
        }
        match_frames(f, cur_i >= 0 && frames[cur_i].ok ? &frames[cur_i] : NULL);
        const int old_prev = prev_i;
        prev_i = cur_i; cur_i = rec_i;
        rec_i = old_prev >= 0 ? old_prev : (cur_i + 1) % 3;
        if (rec_i == cur_i || rec_i == prev_i) for (int k = 0; k < 3; k++) if (k != cur_i && k != prev_i) { rec_i = k; break; }
        pthread_mutex_unlock(&L);
        phase = 2;
    } else if (h == 320) {
        phase = 0; after_right = 0;
    } else if (h == 400 && eye == 1 && !old) {
        phase = 0; after_right = 1;
    }
}

/* pica.c, before each draw: kept while recording; while running N again, its uniforms moved toward N-1's */
static int draw_key(uint32_t key[6]) {
    extern uint32_t pica_regs[];
    key[0] = pica_regs[0x2BA] & 0xffff; key[1] = pica_regs[0x203]; key[2] = pica_regs[0x227];
    /* (its texture only where one is on: a shadow's volume has none, and the one left from the draw before it, which is
       another as things come into the view, kept it from its own in the frame before) */
    key[3] = pica_regs[0x228]; key[4] = (pica_regs[0x080] & 7) ? pica_regs[0x085] : 0; key[5] = pica_regs[0x11D];
    return 1;
}
/* PWR_FI_VBCHECK=<first>-<last>: those draws' index and vertex buffers hashed as recorded and again as run again, a
   difference logged (the game writing its next frame's there meanwhile; a test) */
static int vb_lo = -2, vb_hi;
static uint32_t vb_hash(uint32_t *ibh) {
    extern uint32_t pica_regs[];
    const uint32_t base = (pica_regs[0x200] & 0x1fffffffu) << 3, ib = pica_regs[0x227], cnt = pica_regs[0x228];
    const uint32_t iva = pa_to_va(base + (ib & 0x0fffffffu));
    uint32_t h = 2166136261u, top = 0;
    *ibh = 0;
    if (!iva || cnt > 65536) return 0;
    for (uint32_t k = 0; k < cnt; k++) { const uint32_t v = (ib >> 31) ? rd16(iva + 2 * k) : rd8(iva + k); if (v > top) top = v; h = (h ^ v) * 16777619u; }
    *ibh = h;
    const uint32_t vva = pa_to_va(base + (pica_regs[0x203] & 0x0fffffffu)), stride = (pica_regs[0x205] >> 16) & 0xff;
    uint32_t hv = 2166136261u;
    if (vva && stride) for (uint32_t k = 0; k < (top + 1) * stride && k < 0x40000; k++) hv = (hv ^ rd8(vva + k)) * 16777619u;
    return hv;
}
/* A draw's vertex and index buffers in the linear heap (what the CPU writes) copied to at_pa (room bytes there): its
   loaders' and indices' offsets from at_pa in loff[] and *ioff (loaders it does not use keep theirs). The bytes taken in
   *used; 0 when there is nothing to copy, a buffer is elsewhere (VRAM), or it does not fit (over 256 KB: the course's own
   meshes, which do not change). frame_interp.c's runs again and pica.c's touch screen replays draw from such copies. */
int pica_buffers_copy(int indexed, uint32_t at_pa, uint32_t room, uint32_t *used, uint32_t loff[12], uint32_t *ioff) {
    extern uint32_t pica_regs[];
    *used = 0;
    const uint32_t base = (pica_regs[0x200] & 0x1fffffffu) << 3, cnt = pica_regs[0x228], ib = pica_regs[0x227];
    if (!cnt || cnt > 65536) return 0;
    uint32_t top = 0, ilen = 0;
    if (indexed) {
        const uint32_t ipa = base + (ib & 0x0fffffffu), iva = pa_to_va(ipa);
        ilen = cnt << (ib >> 31);
        if (!iva || ipa < 0x20000000u || ipa + ilen > 0x28000000u) return 0;
        for (uint32_t k = 0; k < cnt; k++) { const uint32_t v = (ib >> 31) ? rd16(iva + 2 * k) : rd8(iva + k); if (v > top) top = v; }
    } else top = pica_regs[0x22A] + cnt - 1;
    uint32_t lpa[12], llen[12], total = (ilen + 15) & ~15u;
    for (int l = 0; l < 12; l++) {
        const uint32_t ch = pica_regs[0x205 + 3 * l], stride = (ch >> 16) & 0xff;
        lpa[l] = llen[l] = 0;
        if (!(ch >> 28) || !stride) continue;
        lpa[l] = base + (pica_regs[0x203 + 3 * l] & 0x0fffffffu); llen[l] = (top + 1) * stride;
        if (lpa[l] < 0x20000000u || lpa[l] + llen[l] > 0x28000000u) return 0;
        total += (llen[l] + 15) & ~15u;
    }
    if (total > 0x40000u || total > room) return 0;
    const uint32_t at_va = pa_to_va(at_pa);
    if (!at_va) return 0;
    uint32_t pos = 0;
    *ioff = 0;
    if (indexed) { memcpy(g_mem + at_va, g_mem + pa_to_va(base + (ib & 0x0fffffffu)), ilen); pos = (ilen + 15) & ~15u; }
    for (int l = 0; l < 12; l++) {
        loff[l] = pica_regs[0x203 + 3 * l] & 0x0fffffffu;
        if (!llen[l]) continue;
        memcpy(g_mem + at_va + pos, g_mem + pa_to_va(lpa[l]), llen[l]);
        loff[l] = pos; pos += (llen[l] + 15) & ~15u;
    }
    *used = total;
    return 1;
}
/* A draw's vertex and index buffers in the linear heap, copied into the frame's area (FI_VTX_PA): a run again draws from
   the copy. The game builds its next frame's effects in the same buffers while a frame is run again (13,476 of 30,500
   such draws of 1-1's effects found theirs changed, 2026-12-06), so the pictures between drew the effects from the next
   frame's vertices, part written, with this frame's uniforms. Buffers in VRAM, and draws over 256 KB (the course's own
   meshes, which do not change), are read where they are. */
static int vtx_copy(FiFrame *f, int slot, FiDraw *d, int indexed) {
    d->vbase = 0;
    static int off_ = -1; if (off_ < 0) off_ = getenv("PWR_FI_NO_VCOPY") != NULL;
    if (off_) return 0;
    const uint32_t at = FI_VTX_PA + (uint32_t)slot * FI_VTX_AREA + f->vused;
    uint32_t used;
    if (!pica_buffers_copy(indexed, at, FI_VTX_AREA - f->vused, &used, d->voff, &d->ioff)) {
        if (used == 0 && f->vused > FI_VTX_AREA - 0x1000u) st_vfull++;
        return 0;
    }
    f->vused += used;
    d->vbase = at;
    st_vcopy += used; st_vcopies++;
    return 1;
}
static uint32_t vsaved[14]; static int vredirected;   /* a run again's draw: its buffer registers as the list set them */
const uint32_t *fi_draw_buffers(void) { return vredirected ? vsaved : NULL; }   /* (0x200, 0x227, 0x203 + 3 l; NULL: the draw's own registers hold them) */
/* PWR_FI_WHY=<s>[,<pictures>] (a test): from that time on the test clock, every draw of that many pictures (2) with its
   key, its depth, stencil and write bits, its match and what was done with it */
static void fi_why(const FiFrame *n, const FiFrame *p, int i, const char *what) {
    static double from = -2, t0; static int left = 2; static unsigned pic, shown;
    if (from == -2) { const char *e = getenv("PWR_FI_WHY"), *c = e ? strchr(e, ',') : NULL; from = e ? atof(e) : -1; if (c) left = atoi(c + 1); t0 = now_s(); }
    if (from < 0 || left <= 0) return;
    extern double albw_test_clock(double t0); extern uint32_t pica_regs[];
    if (albw_test_clock(t0) < from) return;
    if (pic != g_fi_pictures) { if (shown) left--; if (left <= 0) return; pic = g_fi_pictures; shown = 1; fprintf(stderr, "fi why: picture %u at %.3f, %d draws (the frame before %d); the camera %s, %d of %d agree, back by %.1f %.1f %.1f\n", pic, fi_t, n->ndraw, p->ndraw, n->back_ok ? "known" : "not known", n->votes, n->voters, n->back.m[0][3], n->back.m[1][3], n->back.m[2][3]); }
    const FiDraw *d = &n->draws[i]; const int m = n->match[i];
    fprintf(stderr, "fi why %d: key %x %x %x %x %x, 107 %04x 105 %08x, match %d (%.4g): %s\n", i, d->key[0], d->key[1], d->key[2], d->key[3], d->key[4], pica_regs[0x107] & 0xffff, pica_regs[0x105],
            m, m >= 0 && m < p->ndraw ? cf_distance_own(d, &p->draws[m]) : -1.f, what);
}
/* A draw of the world drawn as in N (new in the view, a batch of objects, a place it was put in at once): everything of it
   but the camera. As in N with the camera too, it stood still on the screen while the world moved past, and jumped when
   the next frame came: the flowers coming into the view as the camera turns, 75 pixels of 1280 at 120 FPS (3DNewLand #9). As if it
   had stood there in the frame before: its camera rows from there to N's. */
/* where draw i of a world that stands still is in this picture: its camera rows from a frame back to N's */
static void camera_rows(const FiFrame *n, const V4 now[3], V4 out[3]) {
    const double k = 1.0 - fi_t;
    for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) {
        double q = n->back.m[r][0] * (&now[0].x)[c] + n->back.m[r][1] * (&now[1].x)[c] + n->back.m[r][2] * (&now[2].x)[c];
        if (c == 3) q += n->back.m[r][3];
        (&out[r].x)[c] = (float)((&now[r].x)[c] + (q - (&now[r].x)[c]) * k);
    }
}
/* PWR_FI_AWAY=1 (a test): the world's draws of the pictures between that are more than 25, 100 and 400 from where they
   would be standing still, the camera moving as it does (their own motion a frame is under 25, most of them) */
static unsigned aw_draws, aw_n[3], aw_pics, aw_pic_seen = ~0u, aw_bad, aw_bad_seen = ~0u;
static void fi_away(int i) {
    static int want = -1; if (want < 0) want = getenv("PWR_FI_AWAY") != NULL;
    if (!want || cur_i < 0) return;
    const FiFrame *n = &frames[cur_i];
    if (i >= n->ndraw || !n->back_ok || !(n->draws[i].cam_here | n->draws[i].cam_second)) return;
    V4 stand[3]; double off = 0;
    if (n->draws[i].cam_second) { camera_rows(n, &n->draws[i].cf[ROW_SECOND], stand); for (int r = 0; r < 3; r++) off += fabs(stand[r].w - pica_vs_cf[ROW_SECOND + r].w); }
    if (n->draws[i].cam_here) {
        double o = 0;
        camera_rows(n, &n->draws[i].cf[ROW_CAM], stand); for (int r = 0; r < 3; r++) o += fabs(stand[r].w - pica_vs_cf[ROW_CAM + r].w);
        off = fmax(off, o);
    }
    if (n->draws[i].cam_here && n->draws[i].placed) for (int r = ROW_PLACE; r < ROW_PLACE + 3; r++) off += fabs(n->draws[i].cf[r].w - pica_vs_cf[r].w);
    if (aw_pic_seen != g_fi_pictures) { aw_pic_seen = g_fi_pictures; aw_pics++; }
    off /= WORLD;   /* (as Super Mario 3D Land's units) */
    aw_draws++; aw_n[0] += off > 25; aw_n[1] += off > 100; aw_n[2] += off > 400;
    if (off > 25 && aw_bad_seen != g_fi_pictures) { aw_bad_seen = g_fi_pictures; aw_bad++; }
    static int lg = -1, told; if (lg < 0) { const char *e = getenv("PWR_FI_AWAY"); lg = e ? atoi(e) : 0; }
    if (lg > 1 && off > 25 && told++ < lg) fprintf(stderr, "fi away: picture %u at %.2f draw %d, key %x %x %x %x %x, %.0f (match %d)\n", g_fi_pictures, fi_t, i, n->draws[i].key[0], n->draws[i].key[1],
                                                   n->draws[i].key[2], n->draws[i].key[3], n->draws[i].key[4], off, n->match[i]);
    if (lg > 1 && off > 25 && told < lg) for (int r = 0; r < 3; r++) fprintf(stderr, "fi away:   row %d N %.6g %.6g %.6g %.2f, N-1 (its match) %.2f, stands %.2f, drawn %.2f; place N %.1f drawn %.1f\n", r, n->draws[i].cf[3 + r].x, n->draws[i].cf[3 + r].y, n->draws[i].cf[3 + r].z, n->draws[i].cf[3 + r].w, prev_i >= 0 && n->match[i] >= 0 ? frames[prev_i].draws[n->match[i]].cf[3 + r].w : 0.f, stand[r].w, pica_vs_cf[3 + r].w, n->draws[i].cf[25 + r].w, pica_vs_cf[25 + r].w);
}
static void camera_only(const FiFrame *n, int i) {
    if (!n->back_ok || !(n->draws[i].cam_here | n->draws[i].cam_second) || no_camera()) return;
    if (!overridden) { memcpy(saved_cf, pica_vs_cf, sizeof saved_cf); overridden = 1; }
    V4 now[3];
    if (n->draws[i].cam_here) { memcpy(now, &saved_cf[ROW_CAM], sizeof now); camera_rows(n, now, &pica_vs_cf[ROW_CAM]); }
    if (n->draws[i].cam_second) { memcpy(now, &saved_cf[ROW_SECOND], sizeof now); camera_rows(n, now, &pica_vs_cf[ROW_SECOND]); }
}
void fi_draw_pre(int indexed) {
    overridden = 0;
    if (vb_lo == -2) { const char *e = getenv("PWR_FI_VBCHECK"); vb_lo = -1; if (e) { vb_lo = atoi(e); const char *d = strchr(e, '-'); vb_hi = d ? atoi(d + 1) : vb_lo; } }
    if (!on) return;
    /* The touch screen's draws drawn again into the top screen (pica.c: its menus, a world map's touch screen, the
       course's HUD) are a frame of the game's already: never recorded, counted or blended. Matched by their place in the
       frame, the pictures between blended them with the frame before's: the world map's little Mario, whose pose is its
       texture's offset, came out in pieces of two poses at 120 FPS (2026-12-06, the user's clip: "he is going CRAZY"). */
    if (pica_overlay_replaying()) return;
    if (!g_fi_replaying) {
        if (phase != 1) return;
        if (after_right) {   /* the touch screen's first draw (its viewport, 240 x 320): it is not the next frame yet */
            extern int pica_touch_viewport(void);
            if (pica_touch_viewport()) { phase = 2; return; }
        }
        FiFrame *f = &frames[rec_i];
        if (f->ndraw == f->capd) {
            int cap = f->capd ? f->capd * 2 : 512;
            FiDraw *p = realloc(f->draws, (size_t)cap * sizeof *p); if (!p) return;
            f->draws = p; f->capd = cap;
        }
        FiDraw *d = &f->draws[f->ndraw++];
        draw_key(d->key);
        {   /* its color and depth buffers */
            extern uint32_t pica_regs[];
            const uint32_t dims = pica_regs[0x11E], w = dims & 0x7ff, h = ((dims >> 12) & 0x3ff) + 1;
            const uint32_t cb = pa_to_va((pica_regs[0x11D] & 0x0fffffffu) << 3), db = pa_to_va((pica_regs[0x11C] & 0x0fffffffu) << 3);
            if (cb) made_add(f, cb, cb + w * h * 4);
            if (db) made_add(f, db, db + w * h * 4);
        }
        memcpy(d->cf, pica_vs_cf, sizeof d->cf);
        { extern uint32_t pica_regs[]; d->depth = (int)(pica_regs[0x107] & 1); }
        d->has_d = d->cam_row = 0;
        d->own[0] = d->own[1] = d->own[2] = ~0u;
        d->ibh = d->vbh = 0;
        vtx_copy(f, rec_i, d, indexed);
        if (vb_lo >= 0 && f->ndraw - 1 >= vb_lo && f->ndraw - 1 <= vb_hi) d->vbh = vb_hash(&d->ibh);
        {   /* (the frame's first draw: against the last one recorded before it, the frame before's; what the effects of
               that frame left in its table counted as the first draw's own, and a mesh was taken for a batch) */
            const V4 *q = f->ndraw >= 2 ? f->draws[f->ndraw - 2].cf : last_rec_ok ? last_rec : NULL;
            if (q) for (int r = 0; r < 96; r++) if (!memcmp(&q[r], &d->cf[r], sizeof q[r])) d->own[r >> 5] &= ~(1u << (r & 31));
        }
        return;
    }
    const int i = replay_draw++;
    if (cur_i < 0 || prev_i < 0) return;
    const FiFrame *n = &frames[cur_i], *p = &frames[prev_i];
    {   /* PWR_FI_ALIGNLOG=1 (a test): a run again's draw that is not the one recorded at its place (the first a picture) */
        static int al = -1; if (al < 0) al = getenv("PWR_FI_ALIGNLOG") != NULL;
        static unsigned told, pic_seen = ~0u; extern volatile unsigned g_fi_pictures;
        static int more;   /* (the next draws after one logged) */
        uint32_t k[6]; draw_key(k);
        if (al && more > 0) {
            more--;
            fprintf(stderr, "fi align:   then draw %d run again is %x %x %x %x %x; recorded there %x %x %x %x %x%s\n", i, k[0], k[1], k[2], k[3], k[4],
                    i < n->ndraw ? n->draws[i].key[0] : 0, i < n->ndraw ? n->draws[i].key[1] : 0, i < n->ndraw ? n->draws[i].key[2] : 0,
                    i < n->ndraw ? n->draws[i].key[3] : 0, i < n->ndraw ? n->draws[i].key[4] : 0, pica_overlay_replaying() ? " (overlay)" : "");
        }
        if (al && i < n->ndraw && memcmp(k, n->draws[i].key, 4 * sizeof k[0]) && pic_seen != g_fi_pictures && told < 60) {
            pic_seen = g_fi_pictures; told++;
            fprintf(stderr, "fi align: picture %u draw %d of %d run again is %x %x %x %x %x %x; recorded there %x %x %x %x %x %x",
                    g_fi_pictures, i, n->ndraw, k[0], k[1], k[2], k[3], k[4], k[5], n->draws[i].key[0], n->draws[i].key[1], n->draws[i].key[2],
                    n->draws[i].key[3], n->draws[i].key[4], n->draws[i].key[5]);
            for (int d = -2; d <= 2; d++) if (d && i + d >= 0 && i + d < n->ndraw && !memcmp(k, n->draws[i + d].key, 4 * sizeof k[0])) fprintf(stderr, " (= recorded %+d)", d);
            fputc('\n', stderr);
            more = 6;
        }
    }
    if (i < n->ndraw && n->draws[i].vbase) {   /* its buffers from the copy (vtx_copy) */
        extern uint32_t pica_regs[];
        const FiDraw *d = &n->draws[i];
        vsaved[0] = pica_regs[0x200]; vsaved[1] = pica_regs[0x227];
        for (int l = 0; l < 12; l++) vsaved[2 + l] = pica_regs[0x203 + 3 * l];
        pica_regs[0x200] = (vsaved[0] & ~0x1fffffffu) | (d->vbase >> 3);
        if (indexed) pica_regs[0x227] = (vsaved[1] & 0xf0000000u) | d->ioff;
        for (int l = 0; l < 12; l++) pica_regs[0x203 + 3 * l] = (vsaved[2 + l] & 0xf0000000u) | d->voff[l];
        vredirected = 1;
    }
    if (vb_lo >= 0 && i >= vb_lo && i <= vb_hi && i < n->ndraw) {
        uint32_t ibh, vbh = vb_hash(&ibh);
        static int cnt;
        if ((ibh != n->draws[i].ibh || vbh != n->draws[i].vbh) && fi_trace(&cnt, 400)) {
            extern uint32_t pica_regs[];
            const uint32_t base = (vsaved[0] & 0x1fffffffu) << 3;   /* (as the list set them: before the copy's) */
            fprintf(stderr, "fi buffers: draw %d (key %x %x %x %x) run again with %s%s changed since its frame was recorded (vertices at %08x, indices at %08x, %s)\n",
                    i, n->draws[i].key[0], n->draws[i].key[1], n->draws[i].key[2], n->draws[i].key[3], ibh != n->draws[i].ibh ? "its indices" : "",
                    vbh != n->draws[i].vbh ? (ibh != n->draws[i].ibh ? " and vertices" : "its vertices") : "",
                    vredirected ? base + (vsaved[2] & 0x0fffffffu) : ((pica_regs[0x200] & 0x1fffffffu) << 3) + (pica_regs[0x203] & 0x0fffffffu),
                    vredirected ? base + (vsaved[1] & 0x0fffffffu) : ((pica_regs[0x200] & 0x1fffffffu) << 3) + (pica_regs[0x227] & 0x0fffffffu),
                    n->draws[i].vbase ? "copied" : "not copied");
        }
        static unsigned same, diff; if (ibh != n->draws[i].ibh || vbh != n->draws[i].vbh) diff++; else same++;
        if ((same + diff) % 500 == 0) fprintf(stderr, "fi buffers: %u draws run again with their buffers as recorded, %u changed\n", same, diff);
    }
    {   /* PWR_FI_HOLD=<first>-<last>, PWR_FI_HOLD_TEX=<hex>,...: those draws (by place, by texture) as in N in the runs
           again (a test: which draw's blending makes an artifact) */
        static int hlo = -2, hhi;
        if (hlo == -2) { const char *e = getenv("PWR_FI_HOLD"); hlo = -1; if (e) { hlo = atoi(e); const char *d = strchr(e, '-'); hhi = d ? atoi(d + 1) : hlo; } }
        if (hlo >= 0 && i >= hlo && i <= hhi) return;
        static int hk = -1; static uint32_t hkeys[8]; static int nhk;
        if (hk < 0) { hk = 0; const char *e = getenv("PWR_FI_HOLD_TEX"); while (e && *e && nhk < 8) { hkeys[nhk++] = (uint32_t)strtoul(e, (char **)&e, 16); if (*e == ',') e++; else break; } hk = nhk > 0; }
        if (hk && i < n->ndraw) for (int k = 0; k < nhk; k++) if (n->draws[i].key[4] == hkeys[k]) return;
        static int hs = -1; static uint32_t hsh[8]; static int nhs;   /* PWR_FI_HOLD_SHADER=<hex>,...: by shader (a test) */
        if (hs < 0) { hs = 0; const char *e = getenv("PWR_FI_HOLD_SHADER"); while (e && *e && nhs < 8) { hsh[nhs++] = (uint32_t)strtoul(e, (char **)&e, 16); if (*e == ',') e++; else break; } hs = nhs > 0; }
        if (hs && i < n->ndraw) for (int k = 0; k < nhs; k++) if (n->draws[i].key[0] == hsh[k]) return;
    }
    if (i >= n->ndraw || n->match[i] < 0 || n->match[i] >= p->ndraw) {
        if (i < n->ndraw && !rp_unmatched++) memcpy(rp_key, n->draws[i].key, sizeof rp_key);   /* (PWR_FI_TRACE) */
        if (i < n->ndraw) { fi_why(n, p, i, n->back_ok && (n->draws[i].cam_here | n->draws[i].cam_second) ? "no match, the camera alone" : "no match"); camera_only(n, i); }
        return;
    }
    /* A batch of objects drawn as in N: its own table of them (a place each, x, y and z beyond 1 with w 0, then their
       size and matrix), sorted again every frame as they come and go. 1-1's butterflies are such batches, by kind (the
       texture): a slot blended with the one of N-1 held another butterfly, and the pictures between drew a butterfly
       twice, a butterfly apart in two poses (2026-12-06, the user's clip: "they are impossible to see"). Most frames one
       vector of the table jumped and held the batch already; it keeps the game's 30 a second, as on the 3DS.
       (PWR_FI_BATCHES=1: blended as other draws) */
    {
        static int batches = -1; if (batches < 0) batches = getenv("PWR_FI_BATCHES") == NULL;
        const uint32_t *own = n->draws[i].own;
        int places = 0;
        for (int r = 0; r < 96 && batches; r++) {
            if (!(own[r >> 5] >> (r & 31) & 1)) continue;
            const V4 *v = &pica_vs_cf[r];
            places += v->w == 0.f && fabsf(v->x) > 10.f && fabsf(v->y) > 10.f && fabsf(v->z) > 10.f;
        }
        /* (a batch: two triangles an object, about as many objects as places; a mesh with one place among its vectors and
           hundreds of triangles, and small constant vectors such as (3, 4, 5), are not) */
        const uint32_t objects = n->draws[i].key[3] % 6 == 0 ? n->draws[i].key[3] / 6 : 0;
        if (places >= 1 && objects >= 1 && (uint32_t)places * 2 >= objects) {
            static int bl = -1, cnt; if (bl < 0) bl = getenv("PWR_FI_BATCHLOG") != NULL;   /* (PWR_FI_BATCHLOG=1 with PWR_FI_TRACE: which) */
            if (bl && fi_trace(&cnt, 3000)) {
                fprintf(stderr, "fi batch: draw %d (%d places), key %x %x %x %x %x %x:", i, places, n->draws[i].key[0],
                        n->draws[i].key[1], n->draws[i].key[2], n->draws[i].key[3], n->draws[i].key[4], n->draws[i].key[5]);
                for (int r = 0; r < 96; r++) {
                    const V4 *v = &pica_vs_cf[r];
                    if ((own[r >> 5] >> (r & 31) & 1) && v->w == 0.f && fabsf(v->x) > 10.f && fabsf(v->y) > 10.f && fabsf(v->z) > 10.f)
                        fprintf(stderr, " c%d (%g %g %g)", r, v->x, v->y, v->z);
                }
                fputc('\n', stderr);
            }
            st_draws++; st_jumps++; st_batches++; rp_draws++; rp_jumped++;
            fi_why(n, p, i, n->back_ok && (n->draws[i].cam_here | n->draws[i].cam_second) ? "a batch, the camera alone" : "a batch, as in N"); camera_only(n, i);
            return;
        }
    }
    {   /* Effects drawn as quads, two or more in one draw, without depth writes, with many vectors changed since N-1 (a
           matrix a quad): A Link Between Worlds' sparkles, whose table of matrices moves along as they come and go and
           whose sheet frames step. Blended, the pictures between drew sparkles where neither frame had one, a picture each
           (the flicker over Lorule Castle's crystals at 120 FPS, 2026-12-09). As in N: the game's 60 a second, as on the
           3DS. Characters write depth and are blended as before. (PWR_FI_BLEND_EFFECTS=1: blended) */
        static int eff_blend = -1; if (eff_blend < 0) eff_blend = getenv("PWR_FI_BLEND_EFFECTS") != NULL;
        extern uint32_t pica_regs[];
        const uint32_t cnt = n->draws[i].key[3], quads = cnt % 6 == 0 ? cnt / 6 : 0;
        if (!eff_blend && quads >= 2 && quads <= 64 && !(pica_regs[0x107] & (1u << 12)) && !(pica_regs[0x105] & 1)) {   /* (not with a stencil) */
            const V4 *a0 = p->draws[n->match[i]].cf;
            uint32_t changed = 0;
            for (int r = 0; r < 96; r++) changed += memcmp(&a0[r], &pica_vs_cf[r], sizeof a0[r]) != 0;
            if (changed >= 3 * quads + 8) {   /* (a table of them: a surface of a few quads, water, its camera and scroll changed, is blended) */
                static int bl = -1, cnt_l; if (bl < 0) bl = getenv("PWR_FI_BATCHLOG") != NULL;
                if (bl && fi_trace(&cnt_l, 3000)) fprintf(stderr, "fi effect: draw %d (%u quads, %u vectors changed), key %x %x %x %x %x\n", i, quads, changed,
                                                          n->draws[i].key[0], n->draws[i].key[1], n->draws[i].key[2], n->draws[i].key[3], n->draws[i].key[4]);
                st_draws++; st_jumps++; st_batches++; rp_draws++; rp_jumped++;
                fi_why(n, p, i, n->back_ok && (n->draws[i].cam_here | n->draws[i].cam_second) ? "effect quads, the camera alone" : "effect quads, as in N"); camera_only(n, i);
                return;
            }
        }
    }
    {   /* The interface (no depth test: the HUD, the dialogs, the menus, full-view passes) as in N, the game's 60 a
           second as on the 3DS, the world and its camera blended: blended, A Link Between Worlds' interface drew a piece
           as in neither frame now and then (its energy gauge as a bare bar without its frame, a heart off its place,
           about one picture a second at 120 FPS at Lorule Castle, 2026-12-09; held, none in its pictures).
           (PWR_FI_BLEND_2D=1: blended, as before) */
        static int b2d = -1; if (b2d < 0) b2d = getenv("PWR_FI_BLEND_2D") != NULL;
        extern uint32_t pica_regs[];
        static int l2d = -1, n2d; if (l2d < 0) l2d = getenv("PWR_FI_LOG_2D") != NULL;   /* (a test: 2D draws blended, what changes) */
        if (l2d && !(pica_regs[0x107] & 1) && fi_trace(&n2d, 3000)) {
            const V4 *a0 = p->draws[n->match[i]].cf; int any = 0;
            for (int r = 0; r < 96; r++) if (memcmp(&a0[r], &pica_vs_cf[r], sizeof a0[r])) {
                if (!any++) fprintf(stderr, "fi 2d: picture %u draw %d <- %d key %x %x %x %x %x t %.2f:", g_fi_pictures, i, n->match[i], n->draws[i].key[0], n->draws[i].key[1],
                                    n->draws[i].key[2], n->draws[i].key[3], n->draws[i].key[4], fi_t);
                fprintf(stderr, " c%d (%g %g %g %g)->(%g %g %g %g)", r, a0[r].x, a0[r].y, a0[r].z, a0[r].w, pica_vs_cf[r].x, pica_vs_cf[r].y, pica_vs_cf[r].z, pica_vs_cf[r].w);
            }
            if (any) fputc('\n', stderr);
        }
        if (!b2d && !(pica_regs[0x107] & 1)) { fi_why(n, p, i, "no depth test, as in N"); st_draws++; st_jumps++; rp_draws++; rp_jumped++; return; }
    }
    {   /* The circle closing on Mario as he loses a life and the black round it (pica_sw.c pica_iris_draw): as in N, both.
           Blended, the circle and the black's square hole about it parted in the pictures between, a rounded square of
           the course left lit as they closed (2026-12-07, 120 FPS); the game's 30 a second, as on the 3DS. */
        extern int pica_iris_draw(void);
        if (pica_iris_draw()) { st_draws++; st_jumps++; rp_draws++; rp_jumped++; return; }
    }
    const V4 *a = p->draws[n->match[i]].cf, *b = pica_vs_cf;   /* (b: N's own, as the run again set them) */
    const V4 *dp = p->draws[n->match[i]].has_d ? p->draws[n->match[i]].dcf : NULL;   /* N-1's change from N-2 */
    /* each vector of four blended, unless it jumps (a camera cut, a teleport, a texture's scroll wrapping, a counter): a
       change of more than 40% of its size (plus 1) between the two frames keeps N's, unless it changed about as much
       the frame before (by no more than that 40% apart): steady motion, as a camera following Mario sideways moves its
       place by 14 a frame, which beside 0 (1-1 past its first bridge: 30 to 16) was a jump, so the camera was held and
       the whole picture moved at 30 Hz, the blocks' shadows and the crate seeming to jitter (2026-12-06, the user's
       clip). A jump keeps N's for the whole run of changed vectors around it too: a matrix's rows (and a skeleton's
       bones, side by side) are never part blended, part not; a vector changed alone (a counter) is a run of its own */
    const float k = (float)(1.0 - fi_t);
    int blended = 0, jumped = 0;
    memcpy(saved_cf, pica_vs_cf, sizeof saved_cf);
    for (int r0 = 0; r0 < 96;) {
        float d0 = 0.f;
        for (int c = 0; c < 4; c++) d0 = fmaxf(d0, fabsf((&a[r0].x)[c] - (&b[r0].x)[c]));
        if (d0 == 0.f) { r0++; continue; }
        int r1 = r0, jumps = 0, broken = 0;   /* the run [r0, r1): changed vectors side by side */
        for (; r1 < 96; r1++) {
            const float *x = &a[r1].x, *y = &b[r1].x;
            float d = 0.f, m = 0.f, e = 0.f, pd = 0.f;   /* e: how far its change is from the change the frame before (pd) */
            for (int c = 0; c < 4; c++) { d = fmaxf(d, fabsf(x[c] - y[c])); m = fmaxf(m, fmaxf(fabsf(x[c]), fabsf(y[c]))); }
            if (d == 0.f) break;
            if (!isfinite(d)) broken = 1;
            if (dp) for (int c = 0; c < 4; c++) { e = fmaxf(e, fabsf((y[c] - x[c]) - (&dp[r1].x)[c])); pd = fmaxf(pd, fabsf((&dp[r1].x)[c])); }
            /* (steady: within 40% of its size of the change before, or within half the larger change: a frame the game took
               longer over moves the camera further, 14 then 28) */
            const int steady = dp && (e <= 0.4f * (m + 1.f) || e <= 0.5f * fmaxf(d, pd));
            const int camera = (n->draws[i].cam_row && r1 >= ROW_CAM && r1 < ROW_CAM + 3) || (n->back_ok && n->draws[i].cam_second && r1 >= ROW_SECOND && r1 < ROW_SECOND + 3);
            if (!isfinite(d) || (d > 0.4f * (m + 1.f) && !steady && !camera)) {
                jumps++;
                static int hist = -1; static unsigned counts[96], seen; if (hist < 0) hist = getenv("PWR_FI_JUMPS") != NULL;
                if (hist) { counts[r1]++; if (++seen % 2000 == 0) { fprintf(stderr, "fi jumps by register:"); for (int q = 0; q < 96; q++) if (counts[q]) fprintf(stderr, " c%d=%u", q, counts[q]); fprintf(stderr, "\n"); } }
            }
        }
        /* a jump keeps the run as in N. In the world (depth-tested draws) when most of its changed vectors jump (a camera
           cut, a teleport: everything; a counter alone: its run of one); a few among many (one row of each of a
           skeleton's bones as it walks, at the game's 30 frames a second) are blended with the rest: kept, they held
           Mario's whole skeleton at 30 Hz while the camera following him moved at 120, and he jittered back and forth on
           the world map (2026-12-05). In 2D (no depth test) any jump: the interface's text is glyphs placed by vectors
           that change whole with a character (the world map's star medal slots: a ring to a medal, blended, was an
           empty slot for three pictures) */
        extern uint32_t pica_regs[];
        int jump = broken || ((pica_regs[0x107] & 1) ? jumps * 2 > r1 - r0 : jumps > 0);
        /* A table that moved along (a run of six or more changed vectors that matches N-1 far better a few vectors over):
           A Link Between Worlds' sparkles keep a matrix per sparkle, three vectors each, and as one goes the others move
           up; blended in place, each was drawn halfway to its neighbor, a sparkle where there is none for a picture (the
           flicker at Lorule Castle's crystals, 2026-12-09). Kept as in N, as a batch. (PWR_FI_BLEND_SHIFTED=1: blended) */
        if (!jump && r1 - r0 >= 6) {
            static int sh_blend = -1; if (sh_blend < 0) sh_blend = getenv("PWR_FI_BLEND_SHIFTED") != NULL;
            float din = 0.f; for (int r = r0; r < r1; r++) for (int c = 0; c < 4; c++) din += fabsf((&a[r].x)[c] - (&b[r].x)[c]);
            for (int sft = -12; sft <= 12 && !sh_blend && !jump; sft++) {
                if (!sft || r0 + sft < 0 || r1 + sft > 96) continue;
                float dd = 0.f;
                for (int r = r0; r < r1 && dd < din * 0.25f; r++) for (int c = 0; c < 4; c++) dd += fabsf((&a[r + sft].x)[c] - (&b[r].x)[c]);
                if (dd < din * 0.25f) { jump = 1; st_shifted++; }
            }
        }
        {   static int rl = -1, n; if (rl < 0) rl = getenv("PWR_FI_RUNLOG") != NULL;   /* PWR_FI_RUNLOG=1 (with PWR_FI_TRACE): the runs with a jump */
            if (rl && jumps && fi_trace(&n, 3000)) {
                fprintf(stderr, "fi run: picture %u t %.2f draw %d c%d-%d: %d changed, %d jump, depth %d, kept %d:", g_fi_pictures, fi_t, i, r0, r1 - 1, r1 - r0, jumps, (int)(pica_regs[0x107] & 1), jump);
                for (int r = r0; r < r1; r++) fprintf(stderr, " c%d (%g %g %g %g)->(%g %g %g %g)", r, a[r].x, a[r].y, a[r].z, a[r].w, b[r].x, b[r].y, b[r].z, b[r].w);
                {   /* (the same run elsewhere in N-1: the nearest at another offset) */
                    int bs = 0; float bd = 1e30f;
                    for (int s = -r0; r1 + s <= 96; s++) {
                        if (!s) continue;
                        float dd = 0.f;
                        for (int r = r0; r < r1; r++) for (int c = 0; c < 4; c++) dd += fabsf((&a[r + s].x)[c] - (&b[r].x)[c]);
                        if (dd < bd) { bd = dd; bs = s; }
                    }
                    float d0 = 0.f; for (int r = r0; r < r1; r++) for (int c = 0; c < 4; c++) d0 += fabsf((&a[r].x)[c] - (&b[r].x)[c]);
                    fprintf(stderr, " | in place %g, best elsewhere %+d: %g", d0, bs, bd);
                }
                fputc('\n', stderr);
            } }
        if (jump) { jumped += r1 - r0; if ((r0 <= ROW_CAM && r1 > ROW_CAM + 2) || (r0 <= ROW_SECOND && r1 > ROW_SECOND + 2)) camera_only(n, i); }
        else for (int r = r0; r < r1; r++) {
            const float *x = &a[r].x, *y = &b[r].x; float *o = &pica_vs_cf[r].x;
            /* A vector of steps (each value an exact 64th, under 16, in both frames: a sprite sheet's frame offset, an
               index) is never blended: A Link Between Worlds' sparkles step through their sheet by quarters (c3 0.25 ->
               0.5), and blended, the picture between drew 0.375, half of one frame and half of the next, a sparkle that is
               in neither: one picture each, a flicker over the scene at 120 FPS (2026-12-09, Lorule Castle's crystals).
               Motion and colors almost never land on such values in two frames running. (PWR_FI_BLEND_STEPS=1: blended) */
            static int steps_blend = -1; if (steps_blend < 0) steps_blend = getenv("PWR_FI_BLEND_STEPS") != NULL;
            int steps = !steps_blend;
            for (int c = 0; c < 4 && steps; c++) {
                const float p = x[c] * 64.f, q = y[c] * 64.f;
                steps = fabsf(x[c]) < 16.f && fabsf(y[c]) < 16.f && p == rintf(p) && q == rintf(q);
            }
            /* A texture's place moved at once (a row of its matrix, 1 or 0 and an offset, the offset alone changed): not
               blended unless it moved as much the frame before, a scroll. The timer's and the counters' digits are one
               sheet, a tenth of it each: going from 390 to 389, the pictures between drew the last digit rolling from the
               0 to the 9 through the edges of both (2026-12-13). (PWR_FI_BLEND_STEPS=1: blended) */
            if (!steps && !steps_blend && x[0] == y[0] && x[1] == y[1] && x[2] == y[2] && (x[0] == 1.f || x[1] == 1.f || x[2] == 1.f) && x[0] + x[1] + x[2] == 1.f) {
                const float moved = y[3] - x[3], before = dp ? dp[r].w : 0.f;
                steps = fabsf(y[3]) < 16.f && fabsf(moved) > .03f && fabsf(moved - before) > .01f;
            }
            /* the interface's: a piece's part of its picture (two corners, exact 256ths): the digits, one sheet */
            if (!steps && !steps_blend && !n->draws[i].depth) {
                int part = 1;
                for (int c = 0; c < 4 && part; c++) { const float p = x[c] * 256.f, q = y[c] * 256.f; part = fabsf(x[c]) <= 2.f && fabsf(y[c]) <= 2.f && p == rintf(p) && q == rintf(q); }
                steps = part;
            }
            if (steps) { jumped++; continue; }
            for (int c = 0; c < 4; c++) o[c] = y[c] + (x[c] - y[c]) * k;
            blended++;
        }
        r0 = r1;
    }
    st_draws++;
    if (jumped) st_jumps++;
    if (blended) st_blended++;
    rp_draws++; rp_blended += blended != 0; rp_jumped += jumped != 0;
    fi_why(n, p, i, blended && jumped ? "part blended, part as in N" : jumped ? "a jump, as in N" : blended ? "blended" : "the same");
    overridden = 1;
}
void fi_draw_post(void) {
    if (g_fi_replaying && replay_draw) fi_away(replay_draw - 1);
    if (overridden) { memcpy(pica_vs_cf, saved_cf, sizeof saved_cf); overridden = 0; }
    if (vredirected) {
        extern uint32_t pica_regs[];
        pica_regs[0x200] = vsaved[0]; pica_regs[0x227] = vsaved[1];
        for (int l = 0; l < 12; l++) pica_regs[0x203 + 3 * l] = vsaved[2 + l];
        vredirected = 0;
    }
}

/* pica.c, while running N again: a buffer address register (color, depth, a texture's) moved into the shadow VRAM */
uint32_t fi_remap_reg(uint32_t id, uint32_t value) {
    if (!g_fi_replaying) return value;
    switch (id) {
    case 0x11C: case 0x11D: case 0x085: case 0x086: case 0x087: case 0x088: case 0x089: case 0x08A: case 0x095: case 0x09D: {
        const uint32_t pa = (value & 0x0fffffffu) << 3;
        if (pa < 0x18000000u || pa >= 0x18600000u) return value;
        if (id != 0x11C && id != 0x11D && (cur_i < 0 || !made_has(&frames[cur_i], pa - 0x18000000u + 0x1F000000u))) return value;   /* a texture the frame did not make */
        return (value & 0xf0000000u) | (((pa + FI_SHADOW) >> 3) & 0x0fffffffu);
    }
    default: return value;
    }
}
uint32_t fi_remap_va(uint32_t va) {   /* an output of a GX command */
    return g_fi_replaying && va >= 0x1F000000u && va < 0x1F600000u ? va + FI_SHADOW : va;
}
uint32_t fi_remap_src(uint32_t va) {   /* an input: moved only when the frame makes it */
    return g_fi_replaying && va >= 0x1F000000u && va < 0x1F600000u && cur_i >= 0 && made_has(&frames[cur_i], va) ? va + FI_SHADOW : va;
}

/* gsp.c gsp_fi_replay asks for the frame to run again and its moment */
int fi_replay_begin(double t, const uint8_t **arena, const FiCmd **cmds, int *ncmd, const SBuf **start) {
    pthread_mutex_lock(&L);
    if (!on || cur_i < 0 || !frames[cur_i].ok) { pthread_mutex_unlock(&L); return 0; }
    const FiFrame *n = &frames[cur_i];
    *arena = n->arena; *cmds = n->cmds; *ncmd = n->ncmd; *start = &n->start;
    replay_f = n; replay_jump = 0;
    fi_t = t < 0 ? 0 : t > 1 ? 1 : t;
    if (prev_i < 0) fi_t = 1;
    replay_draw = 0;
    g_fi_replaying = 1;
    st_begin = now_s(); st_t += fi_t;
    return 1;   /* (L held until fi_replay_end: the frames stay put) */
}
void fi_replay_end(void) {
    {   /* PWR_FI_TRACE=1: each picture's moment, its draws blended and those with a jump (the first 400) */
        static int n;
        if (fi_trace(&n, 400)) {
            fprintf(stderr, "fi: picture %u at %.3f: %d of %d draws run again, %d blended, %d with a jump", g_fi_pictures, fi_t, rp_draws, replay_draw, rp_blended, rp_jumped);
            if (rp_unmatched) fprintf(stderr, "; %d unmatched, the first: shader %x, vertices %08x, indices %08x, count %u, texture %08x, target %08x",
                                      rp_unmatched, rp_key[0], rp_key[1], rp_key[2], rp_key[3], rp_key[4], rp_key[5]);
            fputc('\n', stderr);
        }
        rp_draws = rp_blended = rp_jumped = rp_unmatched = 0;
    }
    st_ms += (now_s() - st_begin) * 1e3; st_pictures++;
    g_fi_replaying = 0;
    g_fi_pictures++;
    last_picture_t = now_s();
    pthread_mutex_unlock(&L);
}

/* main.c, at each tick: where the picture is between N-1 and N now (by the time between the game's frames, from the
   frame's place on the steady timeline; its own time when that is still ahead): 0..1, -1 none.
   PWR_FI_RAW_TIMES=1: from the frame's own time (as before, a test) */
static int behind(void);
double fi_moment(void) {
    static int raw = -1; if (raw < 0) raw = getenv("PWR_FI_RAW_TIMES") != NULL;
    pthread_mutex_lock(&L);
    const int ok = cur_i >= 0 && frames[cur_i].ok;
    const double own = ok ? frames[cur_i].done : -1, anchor = ok ? frames[cur_i].anchor : -1;
    const unsigned seq = ok ? frames[cur_i].seq : 0;
    pthread_mutex_unlock(&L);
    if (own < 0) return -1;
    const double at = now_s();
    const double done = raw || anchor > at ? own : anchor;
    const double t = (at - done) / period;
    {   /* PWR_FI_TRACE=1: each moment asked, the frame's age and the period (the first 400) */
        static int n;
        if (fi_trace(&n, 400)) { fprintf(stderr, "fi: moment %.3f (frame %.1f ms old, period %.1f ms, frame %u, at %.4f)\n", t, (at - done) * 1e3, period * 1e3, seq, at); }
    }
    if (behind()) return -1;   /* (none: the game's own frame) */
    return t < 0 ? 0 : t > 1 ? 1 : t;
}
/* pica.c, while running frame N again: whether the game's own frame N had the touch screen's menu drawn into it (a fade
   after the file select has none: the menu put into its pictures anyway blinked over it, 2026-12-05) */
int fi_frame_menu(void) { return cur_i >= 0 && frames[cur_i].menu; }
int fi_frame_hud(void) { return cur_i >= 0 && frames[cur_i].hud; }
/* the last frame recorded is behind the game's: it showed frames this did not record (a fade after the file select draws
   no touch screen, whose transfer starts a recording), and pictures from that frame went over them (the file select
   again, blinking through the fade; 2026-12-05). Its own frames are shown then. Recorded, a frame is the one shown or the
   next (shown at its swap). */
static int behind(void) {
    extern unsigned g_gsp_top_frames;
    return cur_i < 0 || g_gsp_top_frames - frames[cur_i].seq > 1;
}
int fi_has_picture(void) { return on && g_fi_pictures > 0 && last_picture_t > 0 && now_s() - last_picture_t < 0.25 && !behind(); }

/* main.c's stats: the pictures made since the last call, their draws blended, their time on the GX worker */
void fi_stats(unsigned requests, unsigned missed, unsigned missed_begun, unsigned missed_behind) {
    if (!on) return;
    pthread_mutex_lock(&L);
    if (st_pictures)
        fprintf(stderr, "[perf] frame interpolation: %u pictures (%u asked, %u not in time: %u begun by half the tick, %u behind the picture before), %.1f%% of their matched draws blended (%u jumps, %u batches of objects as in N, %u tables moved along), "
                        "%.2f ms each on the GX thread, moments %.2f on average; %u of the game's %u frames drew the one before again\n", st_pictures, requests, missed, missed_begun, missed_behind,
                st_draws ? 100.0 * st_blended / st_draws : 0.0, st_jumps, st_batches, st_shifted, st_ms / st_pictures, st_t / st_pictures, st_repeats, st_frames);
    else fprintf(stderr, "[perf] frame interpolation: no pictures (%u asked)\n", requests);
    if (st_vcopies) fprintf(stderr, "[perf] frame interpolation: %u draws' buffers copied for the runs again, %.0f KB a frame%s\n", st_vcopies,
                            st_frames ? st_vcopy / 1024.0 / st_frames : 0.0, st_vfull ? " (the area filled in some)" : "");
    if (st_jruns) fprintf(stderr, "[perf] frame interpolation: %u jumps to other command buffers run again from their copies, %u of them changed by the game by then\n",
                          st_jruns, st_jdiff);
    if (aw_pics) {
        fprintf(stderr, "[perf] frame interpolation: %u pictures, %u with a draw away from its place; of %u draws of the world %u over 25, %u over 100, %u over 400\n", aw_pics, aw_bad, aw_draws, aw_n[0], aw_n[1], aw_n[2]);
        aw_pics = aw_bad = aw_draws = aw_n[0] = aw_n[1] = aw_n[2] = 0;
    }
    if (st_cam + st_nocam) { fprintf(stderr, "[perf] frame interpolation: the camera's move found in %u of %u frames\n", st_cam, st_cam + st_nocam); st_cam = st_nocam = 0; }
    if (g_fi_far_count) { fprintf(stderr, "[perf] frame interpolation: %u draws paired far out of line with their alike, drawn as in N\n", g_fi_far_count); g_fi_far_count = 0; }
    if (g_fi_part_count) { fprintf(stderr, "[perf] frame interpolation: %u draws matched with another part of their mesh in the frame before\n", g_fi_part_count); g_fi_part_count = 0; }
    st_jruns = st_jdiff = 0;
    st_pictures = st_draws = st_blended = st_jumps = st_batches = st_frames = st_repeats = st_shifted = 0; st_vcopy = st_vcopies = st_vfull = 0; st_ms = st_t = 0;
    pthread_mutex_unlock(&L);
}
