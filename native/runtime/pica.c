/* PICA200 command-list processor.
 * A list is a sequence of {u32 param, u32 header} pairs. header: bits 0-15 register id, 16-19 byte-enable mask,
 * 20-27 number of extra params that follow, bit 31 = extra params go to consecutive registers (else same register).
 * The list is padded so every command starts 8-byte aligned. Draws are triggered by writes to 0x22E (DrawArrays)
 * and 0x22F (DrawElements). Upload ports and draws are handed to the software pipeline in pica_sw.c. */
#include "pica_int.h"
#include "frame_interp.h"
#include "state.h"
#include "albw/albw.h"
#include <math.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#define PICA_REG_COUNT 0x300
uint32_t pica_regs[PICA_REG_COUNT];

#define regs pica_regs
void pica_sw_write(uint32_t id, uint32_t v);
void pica_sw_draw(int indexed);
static void sky_dome_draw(int indexed);
static int sky_dome(void);
void pica_sw_imm_flush(void);
void pica_sw_uniforms(const void *words, uint32_t n);
static uint32_t n_lists, n_draws;
static pthread_mutex_t P = PTHREAD_MUTEX_INITIALIZER;

static FILE *dump_f; static long dump_list = -1;

/* PWR_ALBW_ORDER=<after s>[,<transfers>] (a test): from that run time on, the draws (runs of them by target and size) and
   the display transfers, for that many transfers (default 9) */
static int order_left = -2; static double order_at, order_t0;
static uint32_t order_fb, order_dims, order_run;
static int order_on(void) {
    if (order_left == -2) { const char *e = getenv("PWR_ALBW_ORDER"); order_left = -1;
        if (e) { order_at = atof(e); const char *c = strchr(e, ','); order_left = c ? atoi(c + 1) : 9; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); order_t0 = ts.tv_sec + ts.tv_nsec * 1e-9; } }
    if (order_left <= 0) return 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9 - order_t0 >= order_at;
}
static void order_flush(void) {
    if (order_run) fprintf(stderr, "order: %u draws into %08x %ux%u\n", order_run, order_fb, order_dims & 0x7ff, ((order_dims >> 12) & 0x3ff) + 1);
    order_run = 0;
}
/* Super Mario 3D Land draws both eyes of the top screen every frame, whatever the 3D slider says (its transfers: the
   left eye's, the right eye's, then the touch screen's): the right eye's draws are left out when no stereoscopic 3D is
   shown (video_stereo), about 40% of the GX thread's work a frame. From the first top transfer after the touch screen's
   to the next transfer, draws with the top screen's viewport (240 x 400) are left out; one with the touch screen's
   (240 x 320) ends it (a scene drawing one eye). The register writes go on as the game sends them. PWR_BOTH_EYES=1 draws
   both (A/B). */
static int right_eye_skip;
/* Which eye a picture of the top screen is, and where a frame ends. At 60 FPS each frame of A Link Between Worlds sends
   the left eye, the right eye and the touch screen. When it falls behind (a phone; here held to one processor thread) it
   leaves the touch screen out of every other frame: left, right, left, right, touch. The eyes were told by the touch
   screen alone (the first top picture after it the left one), so each frame without it had its left eye taken for a right
   one: the touch screen's menus, the title's prompt and the rupees were not drawn into it, and showed in every other
   picture only (issue #6, "menus flicker like crazy", 2026-12-12); its right eye was drawn though nothing shows it; and
   frame interpolation never had it. The eye is told by the framebuffer the picture goes to now (gsp.c gsp_eye_of; before
   the game has shown that one, by turns), and a frame also ends where the next one's draws begin right after the right
   eye (top_frame_begins). PWR_EYES_BY_TOUCH=1: as before (A/B). */
int g_pica_top_eye = -1;        /* the transfer being run: 0 the left eye's, 1 the right one's, -1 not the top screen's */
static int top_eye_last = 1;    /* the last top picture's eye (1 at the touch screen's: a left one comes next) */
static int one_eye;             /* the game draws only the left eye (a picture of it with no right one after it) */
static int after_right;         /* the right eye was sent out: the touch screen's draws come next, or a new frame's */
static int left_eye_next = 1;   /* the draws now are a left eye's */
unsigned g_frames_no_touch;     /* frames without the touch screen's (main.c: the log's) */
static int eyes_by_touch(void) { static int v = -1; if (v < 0) v = getenv("PWR_EYES_BY_TOUCH") != NULL; return v; }
void pica_top_eye(uint32_t out, uint32_t out_dim) {   /* gsp.c: before each display transfer the game sends */
    const uint32_t w = out_dim & 0xffff, h = out_dim >> 16;
    extern int gsp_eye_of(uint32_t addr);
    g_pica_top_eye = -1;
    if (w != 240) return;
    if (h == 320) { if (!top_eye_last) one_eye = 1; top_eye_last = 1; return; }
    if (h != 400) return;
    int eye = eyes_by_touch() ? !left_eye_next : gsp_eye_of(out);
    if (eye < 0) eye = left_eye_next ? 0 : !top_eye_last;
    if (eye) one_eye = 0; else if (!top_eye_last) one_eye = 1;
    top_eye_last = g_pica_top_eye = eye;
}
static int g_pica_eye_log;      /* PWR_EYE_LOG=1 (a test) */
static unsigned eye_count[2];   /* this frame's top-screen draws: drawn (the left eye), left out (the right eye's) */
unsigned long long g_right_eye_draws_skipped;
static int pica_right_eye_skip(void) {
    if (!right_eye_skip || g_fi_replaying || pica_overlay_replaying()) return 0;
    if (f24(regs[0x043]) != 200.f) { right_eye_skip = 0; return 0; }
    if (!g_right_eye_draws_skipped++) fprintf(stderr, "pica: the right eye's draws are left out (the game draws both eyes every frame; no stereoscopic 3D shown)\n");
    return 1;
}
/* gsp.c: at each display transfer the game sends (out: height << 16 | width) */
void pica_eye_transfer(uint32_t out_dim) {
    extern int video_stereo(void);
    static int both = -1; if (both < 0) both = getenv("PWR_BOTH_EYES") != NULL;
    const uint32_t h = out_dim >> 16;
    right_eye_skip = g_pica_top_eye == 0 && !one_eye && !both && !video_stereo();
    if (h == 320) { extern unsigned g_pica_ui_frame; g_pica_ui_frame++; }   /* a frame's end: its interface's groups (pica_sw.c) */
    if (h == 320) {   /* PWR_EYE_LOG=1 (a test): frames whose eyes' draw counts differ (a left eye's draw left out?) */
        static int el = -1, told; if (el < 0) g_pica_eye_log = el = getenv("PWR_EYE_LOG") != NULL;
        if (el && eye_count[1] && eye_count[0] != eye_count[1] && told++ < 200)
            fprintf(stderr, "eyes: frame with %u top draws drawn, %u left out as the right eye's\n", eye_count[0], eye_count[1]);
        eye_count[0] = eye_count[1] = 0;
    }
}
static void pica_order_draw(void);
static void pica_overlay_draw_note(int indexed);
static void pica_fade_note(int indexed);
/* the touch screen's menu being drawn again into the top screen (pica_sw.c: its draws are placed already) */
static int overlay_replaying;
int pica_overlay_replaying(void) { return overlay_replaying; }
/* The touch screen's menu drawn under the top screen's dim (2026-12-10, the user: paused over the Items or Gear screen,
   "only part of the screen dims. Like the Close button is not dimmed", "a smaller box within a box"). The game dims each
   screen with its own black quad: the top screen's over all of it, under the pause's window; the touch screen's over
   the touch screen, which the menu's replay placed where the touch screen sits (moved apart, the Items board at one
   side and the Close bar in the middle): the view darkened twice inside that box, the Close bar's part outside it not
   at all. So as the top screen comes to its dim (pica_sw.c pica_top_dim_draw), the menu is drawn there first, without
   the touch screen's own dim (ov_under), and the top screen's dim goes over the view and the menu alike, the pause's
   window over both; the replay after the frame (pica_overlay_transfer) is not made again (ov_under_done: the game's frame's
   [0], frame interpolation's picture's [1]; the pictures are made between the game's draws, and one flag for both had a
   picture's end take the game's frame's for its own: at 120 FPS the menu was gone from the pictures, and drawn after
   the game's frame, undimmed). */
static int ov_under, ov_under_done[2];
static void overlay_under_dim(int indexed);
uint32_t g_pica_list_va;   /* (a test, PWR_DRAWSTAT) the command buffer being read */
static struct { uint32_t va, dim, fmt, key; } tex_keys[64]; static int tex_keys_n;   /* tex_key: this list's */
static int jump_req = -1;   /* write_reg: the list jumps to command buffer 0 or 1 (0x23C, 0x23D) */
/* PWR_ALBW_SEQLOG=<s>: from that run time, the next 300 changes of color buffer (0x11D, its size 0x11E), each run of
   draws into one, and each DisplayTransfer (pica_overlay_transfer), in order: how the game lays out its frame (a test) */
static int seq_left = -1, seq_draws; static double seq_from, seq_t0;
static int seq_on(void) {
    if (seq_left < 0) { const char *e = getenv("PWR_ALBW_SEQLOG"); seq_left = e ? 300 : 0; seq_from = e ? atof(e) : 0;
                        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); seq_t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9; }
    if (!seq_left || overlay_replaying || g_fi_replaying) return 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9 - seq_t0 >= seq_from;
}
static void seq_flush(void) { if (seq_draws) { fprintf(stderr, "seq:   %d draws\n", seq_draws); seq_draws = 0; } }
void pica_seq_transfer(uint32_t in, uint32_t out, uint32_t in_dim, uint32_t out_dim) {
    if (!seq_on()) return;
    seq_flush(); seq_left--;
    fprintf(stderr, "seq: transfer %08x (%ux%u) -> %08x (%ux%u)\n", in, in_dim & 0xffff, in_dim >> 16, out, out_dim & 0xffff, out_dim >> 16);
}
static void top_frame_begins(void);
/* PWR_PICA_REGLOG=<hex reg>[,<hex reg>...]: log every write to those registers with the list number */
static long reglog[8]; static int reglog_n = -1;   /* -1: not looked yet */
static int rec_on;   /* (below) the touch screen's writes are being kept */
extern uint32_t pica_imm_n;   /* pica_sw.c: immediate-mode vertices waiting for their draw */
static void pica_overlay_rec(uint32_t id, uint32_t value, uint32_t mask);
static __attribute__((noinline)) void write_reg_tests(uint32_t id, uint32_t value, uint32_t mask) {
    if (reglog_n < 0) { const char *e = getenv("PWR_PICA_REGLOG"); reglog_n = 0; while (e && *e && reglog_n < 8) { char *x; reglog[reglog_n++] = strtol(e, &x, 16); e = *x ? x + 1 : x; } }
    if (dump_f) fprintf(dump_f, "%03x %08x %x\n", id, value, mask);
    for (int i = 0; i < reglog_n; i++)
        if (reglog[i] == (long)id) fprintf(stderr, "pica: list %u reg %03x = %08x mask %x (fb %08x)\n", n_lists, id, value, mask, regs[0x11D]);
}
#define RARE(x) __builtin_expect(!!(x), 0)
/* the color and depth buffers' registers and the draws: a test's log, and the top screen's frame beginning */
static __attribute__((noinline)) void write_reg_marks(uint32_t id, uint32_t value) {
    if ((id == 0x11D || id == 0x11C) && seq_on()) { seq_flush(); seq_left--; fprintf(stderr, "seq: %s = %08x (va %08x), 0x11E %08x\n", id == 0x11D ? "color" : "depth", value, pa_to_va((value & 0x0fffffffu) << 3), regs[0x11E]); }
    if ((id == 0x22E || id == 0x22F) && seq_on()) seq_draws++;
    if (after_right && (id == 0x22E || id == 0x22F) && !overlay_replaying && !g_fi_replaying) top_frame_begins();
}
static const uint32_t byte_mask[16] = {   /* a header's byte enables as bits */
    0x00000000, 0x000000ff, 0x0000ff00, 0x0000ffff, 0x00ff0000, 0x00ff00ff, 0x00ffff00, 0x00ffffff,
    0xff000000, 0xff0000ff, 0xff00ff00, 0xff00ffff, 0xffff0000, 0xffff00ff, 0xffffff00, 0xffffffff };
static __attribute__((noinline)) void write_reg_proctex(uint32_t id, uint32_t value) {
    static int seen; if (!seen) { seen = 1; fprintf(stderr, "pica: first procedural texture register write %03x = %08x, list %u\n", id, value, n_lists); }
}
static int nb_guard(void);
static int nb_lod(void);
static int vl_red, vl_on(void);   /* PWR_ALBW_NEIGHBOUR_VRAMLOG (H31): a draw to be shown red, whether it is on */
static void vl_draw(uint32_t id);
static int dd_on(void);   /* PWR_ALBW_DRAWDIAG (H32) */
void pica_drawdump(int indexed, int skipped, int top);   /* PWR_ALBW_DRAWDUMP (H33, pica_sw.c) */
extern volatile int g_dd_cap_active;   /* H53 PWR_ALBW_CAPTURE: the frames of a capture are being dumped (pica_sw.c) */
static int dump_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_ALBW_DRAWDUMP"); v = e && *e; } return v || g_dd_cap_active; }
/* PWR_ALBW_DRAWDUMP_WHO=1 (H34, with PWR_ALBW_DRAWDUMP; diagnostic, nothing here changes what is drawn): for each register the word address and command segment of the
   write that last set it, the list's start, the jump that led to the current segment and its size (pica_sw.c pica_drawdump prints them) */
uint32_t g_dd_wp[0x300], g_dd_ws[0x300], g_dd_p, g_dd_top, g_dd_jfrom, g_dd_pseg, g_dd_jidx, g_dd_segn, g_dd_listn, g_dd_pn, g_dd_topn;
static int who_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_ALBW_DRAWDUMP_WHO"); v = e && *e == '1' && dump_on(); } return v; }
static void dd_draw(int skipped);
static void dd_seg(uint32_t va, uint32_t n);
static void dd_list(void);
static uint32_t nb_find(void);
/* PWR_ALBW_SWAP_TEST (SK-NB, albw/neighbours.cpp): the game's light 0 direction (0x144/0x145) of each non-copy draw, by (index count, first texture), and its
   writing into the draws of our copy of the current area (PWR_ALBW_SWAP_LIGHT=1 / mode copylight). Written through write_reg, so PWR_PICA_DUMP_JUMP shows it. */
static void write_reg(uint32_t id, uint32_t value, uint32_t mask);
extern int albw_swap_on(void), albw_swap_light_on(void), albw_swap_hidden(void);
#define SW_N 1024
/* keyed by (index count, hash of the first 512 bytes of the index buffer): our copy's index data are the game's own mesh's, so the same mesh has the same key in both */
static struct { uint32_t n, ih, r144, r145, distinct; uint32_t l[7]; uint32_t th; uint32_t tv[0x50 + 0x18]; int set; } sw_tab[SW_N];   /* l[]: the light state 0x140-0x145, 0x1D0 */
static const uint16_t sw_lr[7] = { 0x140, 0x141, 0x142, 0x143, 0x144, 0x145, 0x1D0 };
static unsigned sw_cnt[8];   /* 6: the game's own draws of a mesh our copy also draws (should be 0 once the game's terrain is hidden) */   /* 0 game draws >= 3000 indices, 1 copy draws, 2 overridden, 3 copy draws without a captured light, 4 keys, 5 light changes of a held key */
static uint32_t sw_last[5], sw_old[7];
static struct { uint32_t n, ih; } sw_told[512]; static unsigned sw_ntold;
static void sw_stats(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); const double now = ts.tv_sec + ts.tv_nsec * 1e-9; static double last;
    if (now - last < 1.0) return;
    if (last > 0 && (sw_cnt[0] || sw_cnt[1]))
        fprintf(stderr, "swap: 1 s: the game's own draws of meshes the copy draws: skipped here %u, drawn %u, the game's draws with >= 3000 indices %u, copy draws %u, light overridden %u, copy draws without a captured light %u, keys held %u, light changes of a key %u; last override (%u indices) 0x144 %08x -> %08x, 0x145 %08x -> %08x (copy's own -> the game's)\n",
                sw_cnt[7], sw_cnt[6], sw_cnt[0], sw_cnt[1], sw_cnt[2], sw_cnt[3], sw_cnt[4], sw_cnt[5], sw_last[4], sw_last[0], sw_last[1], sw_last[2], sw_last[3]);
    last = now; sw_cnt[0] = sw_cnt[1] = sw_cnt[2] = sw_cnt[3] = sw_cnt[5] = sw_cnt[6] = sw_cnt[7] = 0;
}
/* (OBJ2) a hash of the TEV, blend and lighting registers (0x0C0-0x10F, 0x1C0-0x1D8 less the light 0 words compared on their own): the same mesh drawn by the game and by our copy should carry the same */
static uint32_t sw_thash(void) {
    uint32_t h = 2166136261u; unsigned r;
    for (r = 0x0C0; r < 0x110; r++) h = (h ^ regs[r]) * 16777619u;
    for (r = 0x1C0; r < 0x1D8; r++) if (r != 0x1D0) h = (h ^ regs[r]) * 16777619u;
    return h;
}
static void sw_tsave(uint32_t *d) { unsigned r, k = 0; for (r = 0x0C0; r < 0x110; r++) d[k++] = regs[r]; for (r = 0x1C0; r < 0x1D8; r++) d[k++] = regs[r]; }
static void sw_tdiff(const uint32_t *d) {   /* the registers (TEV, blend, lighting) that differ from a saved set, as text on stderr */
    unsigned r, k = 0; int n = 0;
    for (r = 0x0C0; r < 0x110; r++, k++) if (d[k] != regs[r] && n++ < 12) fprintf(stderr, " [%03x game %08x copy %08x]", r, d[k], regs[r]);
    for (r = 0x1C0; r < 0x1D8; r++, k++) if (r != 0x1D0 && d[k] != regs[r] && n++ < 12) fprintf(stderr, " [%03x game %08x copy %08x]", r, d[k], regs[r]);
}
static unsigned sw_cmp[4];   /* copy draws with a captured game draw of the same mesh: 0 compared, 1 light words (0x140-0x145, 0x1D0) equal, 2 TEV/blend hash equal, 3 both */
static uint32_t sw_ihash(uint32_t cnt) {
    const uint32_t b200 = (regs[0x200] & 0x1fffffffu) << 3, isz = regs[0x227] >> 31 ? 2 : 1, ia = pa_to_va(b200 + (regs[0x227] & 0x0fffffffu));
    uint32_t h = 2166136261u ^ cnt, n = cnt * isz; if (n > 512) n = 512;
    if (!ia || ia + n > 0x20000000u) return 0;
    for (uint32_t i = 0; i < n; i++) h = (h ^ g_mem[ia + i]) * 16777619u;
    return h | 1;
}
/* before a draw: 1 when the copy's light was replaced (the old values in o[4]) */
static int swap_pre(uint32_t o[4]) {
    static int on = -1, light; if (on < 0) { on = albw_swap_on(); light = on && albw_swap_light_on(); if (on) fprintf(stderr, "swap: pica.c watching draws (light override %s)\n", light ? "on" : "off"); }
    if (!on) return 0;
    sw_stats();
    const uint32_t cnt = regs[0x228], va = nb_find(), ih = sw_ihash(cnt);
    if (!ih) return 0;
    unsigned h = (cnt * 2654435761u ^ ih) >> 8 & (SW_N - 1), k, f = SW_N;
    for (k = 0; k < 8; k++) { const unsigned j = (h + k) & (SW_N - 1); if (sw_tab[j].set && sw_tab[j].n == cnt && sw_tab[j].ih == ih) { f = j; break; } if (!sw_tab[j].set && f == SW_N) f = j; }
    if (!va) {
        if (cnt >= 3000) sw_cnt[0]++;
        { unsigned i; for (i = 0; i < sw_ntold; i++) if (sw_told[i].n == cnt && sw_told[i].ih == ih) { if (albw_swap_hidden()) { sw_cnt[7]++; return -1; } sw_cnt[6]++; break; } }   /* (the game's own draw of a mesh the copy draws, once the swap is on: skipped here, the model flag alone did not stop them) */
        if (f < SW_N) {
            if (!sw_tab[f].set) { sw_tab[f].set = 1; sw_tab[f].n = cnt; sw_tab[f].ih = ih; sw_tab[f].distinct = 1; sw_tab[f].r144 = regs[0x144]; sw_tab[f].r145 = regs[0x145]; sw_tab[f].th = sw_thash(); sw_tsave(sw_tab[f].tv); for (int q = 0; q < 7; q++) sw_tab[f].l[q] = regs[sw_lr[q]]; sw_cnt[4]++; }
            else { int ch = 0; for (int q = 0; q < 7; q++) ch |= sw_tab[f].l[q] != regs[sw_lr[q]]; ch |= sw_tab[f].th != sw_thash(); if (ch) { sw_cnt[5]++; sw_tab[f].distinct++; sw_tab[f].r144 = regs[0x144]; sw_tab[f].r145 = regs[0x145]; sw_tab[f].th = sw_thash(); sw_tsave(sw_tab[f].tv); for (int q = 0; q < 7; q++) sw_tab[f].l[q] = regs[sw_lr[q]]; } }
        }
        return 0;
    }
    sw_cnt[1]++;
    const int have = f < SW_N && sw_tab[f].set && sw_tab[f].n == cnt && sw_tab[f].ih == ih;
    {   /* each mesh of the copy's draws told once: its own light and the game's */
        unsigned i; for (i = 0; i < sw_ntold; i++) if (sw_told[i].n == cnt && sw_told[i].ih == ih) break;
        if (i == sw_ntold && sw_ntold < 512) {
            sw_told[sw_ntold].n = cnt; sw_told[sw_ntold++].ih = ih;
            fprintf(stderr, "swap: copy mesh %u: %u indices (index hash %08x): copy's light 0x144 %08x 0x145 %08x; the game's draw of it: ", sw_ntold, cnt, ih, regs[0x144], regs[0x145]);
            if (have) { unsigned q, ne = 0; for (q = 0; q < 7; q++) ne += sw_tab[f].l[q] != regs[sw_lr[q]];
                fprintf(stderr, "0x144 %08x 0x145 %08x (%u changes of value seen); light words 0x140-0x145/0x1D0 differing from the copy's: %u; TEV/blend/lighting hash %s\n", sw_tab[f].r144, sw_tab[f].r145, sw_tab[f].distinct - 1, ne, sw_tab[f].th == sw_thash() ? "equal" : "DIFFERENT"); if (sw_tab[f].th != sw_thash()) { fprintf(stderr, "swap:   differing registers:"); sw_tdiff(sw_tab[f].tv); fprintf(stderr, "\n"); } }
            else fprintf(stderr, "none captured\n");
        }
    }
    if (have) { unsigned q, ne = 0; for (q = 0; q < 7; q++) ne += sw_tab[f].l[q] != regs[sw_lr[q]]; sw_cmp[0]++; sw_cmp[1] += ne == 0; sw_cmp[2] += sw_tab[f].th == sw_thash(); sw_cmp[3] += ne == 0 && sw_tab[f].th == sw_thash();
        static double lastc; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); const double now = ts.tv_sec + ts.tv_nsec * 1e-9;
        if (now - lastc >= 5.0) { lastc = now; fprintf(stderr, "swap: copy draws with a captured game draw of the same mesh (last 5 s): %u, light words equal %u, TEV/blend/lighting hash equal %u, both %u\n", sw_cmp[0], sw_cmp[1], sw_cmp[2], sw_cmp[3]); sw_cmp[0] = sw_cmp[1] = sw_cmp[2] = sw_cmp[3] = 0; } }
    if (!light || !have) { if (light) sw_cnt[3]++; return 0; }
    o[0] = regs[0x144]; o[1] = regs[0x145]; o[2] = sw_tab[f].r144; o[3] = sw_tab[f].r145;
    for (int q = 0; q < 7; q++) { sw_old[q] = regs[sw_lr[q]]; write_reg(sw_lr[q], sw_tab[f].l[q], 0xf); }
    sw_cnt[2]++; sw_last[0] = o[0]; sw_last[1] = o[2]; sw_last[2] = o[1]; sw_last[3] = o[3]; sw_last[4] = cnt;
    return 1;
}
static void swap_post(const uint32_t o[4]) { (void)o; for (int q = 0; q < 7; q++) write_reg(sw_lr[q], sw_old[q], 0xf); }
/* a draw (0x22E, 0x22F): out of line, so the writes around it save no registers for it */
extern uint64_t prof_ns(void);
unsigned long long g_prof_pre_ns, g_prof_sw_ns;   /* (H45) the hooks before a draw; the whole of pica_sw_draw (its renderer part is g_prof_draw_ns) */
static __attribute__((noinline)) void write_reg_draw(uint32_t id) {
    const uint64_t tpre0 = prof_ns();
    {   /* first real use of fog / gas / stencil (none seen in the title, menus, trial flight or the first mission): say where */
        static int seen[3]; int fm = regs[0x0E0] & 7, k = fm == 5 ? 0 : fm == 7 ? 1 : (regs[0x105] & 1) && (regs[0x116] & 3) == 3 ? 2 : -1;
        if (k >= 0 && !seen[k]) { seen[k] = 1; static const char *nm[3] = { "fog", "gas (not implemented)", "stencil" };
            fprintf(stderr, "pica: first draw with %s, list %u, color buffer %08x, 0x0E0=%08x 0x105=%08x 0x106=%08x\n", nm[k], n_lists, regs[0x11D] << 3, regs[0x0E0], regs[0x105], regs[0x106]); }
        static int seen_pt;   /* texture unit 3 = procedural texture (not implemented; the game never looks up its uniforms) */
        if ((regs[0x080] & 0x400) && !seen_pt) { seen_pt = 1;
            fprintf(stderr, "pica: first draw with a procedural texture (not implemented), list %u, color buffer %08x, 0x080=%08x 0x0A8=%08x\n", n_lists, regs[0x11D] << 3, regs[0x080], regs[0x0A8]); }
    }
    /* renderer checks without a scene that uses these: PWR_TEST_FOG=1 forces fog on 3D draws (red, full at the far plane), PWR_TEST_STENCIL=1
       lets only the first fragment drawn at each pixel through (stencil == 0, increment on pass) on D24S8 targets */
    static int tfog = -1, tst; if (tfog < 0) { tfog = getenv("PWR_TEST_FOG") != NULL; tst = getenv("PWR_TEST_STENCIL") != NULL;
        /* z-buffer depth sits at 0.99+ for most of a scene: no fog up to entry 127, which ramps to full fog over depth 0.992-1 */
        if (tfog) for (int i = 0; i < 128; i++) { extern uint32_t fog_lut[128]; fog_lut[i] = 2047u << 13 | (i == 127 ? (uint32_t)-2047 & 0x1fff : 0); } }
    uint32_t s0e0 = regs[0x0E0], s0e1 = regs[0x0E1], s105 = regs[0x105], s106 = regs[0x106];
    if (tfog && (regs[0x107] & 1)) { regs[0x0E0] = (regs[0x0E0] & ~7u) | 5; regs[0x0E1] = 0x0000ff; }   /* depth-tested (3D) draws only */
    if (tst) { regs[0x105] = 1 | 2 << 4 | 0xffu << 8 | 0u << 16 | 0xffu << 24; regs[0x106] = 3u << 8; }
    pica_order_draw();
    pica_overlay_draw_note(id == 0x22F);
    pica_fade_note(id == 0x22F);
    if (pica_right_eye_skip()) { eye_count[1]++; goto skipped; }   /* the right eye, which only stereoscopic 3D shows */
    if (f24(regs[0x043]) == 200.f && !g_fi_replaying && !pica_overlay_replaying()) eye_count[0]++;
    if (!overlay_replaying && !ov_under_done[g_fi_replaying ? 1 : 0]) overlay_under_dim(id == 0x22F);
    fi_draw_pre(id == 0x22F);   /* frame interpolation: the draw's uniforms kept, or moved toward the frame before's */
    if (id == 0x22F && !overlay_replaying && nb_guard()) { if (RARE(dd_on())) dd_draw(1); if (RARE(dump_on()) && !g_fi_replaying) pica_drawdump(1, 1, f24(regs[0x041]) == 120.f && f24(regs[0x043]) == 200.f); fi_draw_post(); goto skipped; }
    if (id == 0x22F && !overlay_replaying && !g_fi_replaying && nb_lod()) { fi_draw_post(); goto skipped; }   /* (PWR_ALBW_NEIGHBOUR_LOD) */
    uint32_t sw_o[4]; int sw_ovr = 0;
    if (id == 0x22F && !overlay_replaying && !g_fi_replaying) { sw_ovr = swap_pre(sw_o); if (sw_ovr < 0) { fi_draw_post(); goto skipped; } }   /* (PWR_ALBW_SWAP_TEST) */
    if (RARE(vl_on()) && !overlay_replaying && !g_fi_replaying) vl_draw(id);
    if (RARE(dd_on()) && !overlay_replaying && !g_fi_replaying) dd_draw(0);
    if (RARE(dump_on()) && !overlay_replaying && !g_fi_replaying) pica_drawdump(id == 0x22F, 0, f24(regs[0x041]) == 120.f && f24(regs[0x043]) == 200.f);
    n_draws++; { const uint64_t t1 = prof_ns(); g_prof_pre_ns += t1 - tpre0; sky_dome_draw(id == 0x22F); g_prof_sw_ns += prof_ns() - t1; }
    vl_red = 0;
    if (sw_ovr) swap_post(sw_o);
    fi_draw_post();
skipped:;
    if (tfog || tst) { regs[0x0E0] = s0e0; regs[0x0E1] = s0e1; regs[0x105] = s105; regs[0x106] = s106; }
}
/* Thousands of these run a frame (a third of the GX thread's time on a Cortex-A57), so what is seldom on costs one look */
static void write_reg(uint32_t id, uint32_t value, uint32_t mask) {
    if (RARE(g_fi_replaying)) value = fi_remap_reg(id, value);   /* frame interpolation: the shadow VRAM */
    if (RARE((id & ~1u) == 0x11C || (id & ~1u) == 0x22E)) write_reg_marks(id, value);
    if (rec_on && !overlay_replaying && !g_fi_replaying) pica_overlay_rec(id, value, mask);
    if (RARE(dump_f || reglog_n)) write_reg_tests(id, value, mask);
    if (RARE(who_on()) && id < 0x300) { g_dd_wp[id] = g_dd_p; g_dd_ws[id] = g_pica_list_va; }
    if (id >= PICA_REG_COUNT) return;
    if (RARE(id - 0x0A8u < 0x10 && value)) write_reg_proctex(id, value);   /* procedural texture registers: say so the first time */
    /* immediate-mode vertices are drawn with the state they were sent under */
    if (RARE(pica_imm_n) && (id < 0x232 || id > 0x235)) pica_sw_imm_flush();
    const uint32_t m = byte_mask[mask & 15];
    regs[id] = (regs[id] & ~m) | (value & m);
    if (id >= 0x232 || (id >= 0x1C5 && id <= 0x1CF) || id == 0x0E6 || (id >= 0x0E8 && id <= 0x0EF)) pica_sw_write(id, regs[id]);
    /* any write starts the draw, whatever its value (as on the PICA and in Azahar): the game's effect library writes 0, and
       its particles (the world map's sparkle and rings as Mario jumps into a course, 2026-12-05) were never drawn */
    if (id == 0x22E || id == 0x22F) { write_reg_draw(id); return; }
    if (id == 0x23C || id == 0x23D) jump_req = (int)(id - 0x23C);   /* a jump to command buffer 0 or 1 (pica_run_buf) */
}

/* The depth range of a draw (pica_vk.c, pica_gl.c: 0 to 1 unless changed here). A neighbouring area's terrain
   (albw/neighbours.cpp: its vertices in its block) goes behind whatever the game draws itself, its depth range drawn
   toward the far end by a small part (PWR_ALBW_NEIGHBOUR_PUSH; the far end as the game's depth test has it: 0 for "greater", 1 for "less"), so where
   both draw (the strips the game's own area reaches past its square, its low-detail copies of the areas around) the game's
   pixels stay. Such a draw is told by any of its vertex buffers or textures: a mesh can take some of its attributes from a
   buffer of the game's own. Frame interpolation's pictures draw from copies of the buffers: looked for where the game's
   list has them (fi_draw_buffers). A piece with the game's own textures was not known by its copies, and lay over the
   game's ground in every picture between, a pale square on the path by the weathervane below Link's house above 60 FPS;
   OpenGL had none of this, and the square always (2026-12-12). */
/* The draw's buffer in the block (a vertex buffer, else a texture), or 0 */
static uint32_t nb_find(void) {
    extern int albw_neighbour_draw(uint32_t va);
    extern const uint32_t *fi_draw_buffers(void);
    const uint32_t *const fb = fi_draw_buffers(), b200 = fb ? fb[0] : regs[0x200];
    uint32_t va = 0;
    for (int l = 0; l < 12 && !va; l++) {
        const uint32_t off = fb ? fb[2 + l] : regs[0x203 + 3 * l];
        if (!(regs[0x205 + 3 * l] >> 16 & 0xff) && !off) continue;   /* (a loader with nothing) */
        const uint32_t a = pa_to_va(((b200 & 0x1fffffffu) << 3) + off);
        if (a && albw_neighbour_draw(a)) va = a;
    }
    return va;
}

/* PWR_ALBW_NEIGHBOUR_GUARD=0 turns it off (H24). An indexed draw of a model in the neighbour block whose vertex or index buffer is not in the block (the index
   buffer of a copy made while the game still held its own copy of the area was in the game's VRAM, which the game then reused: garbage slabs): not drawn, and
   the slot is reported (albw_neighbour_bad: the frame hook frees it and retries later). Returns 1 when the draw is to be skipped. */
static int nb_guard(void) {
    extern int albw_neighbour_draw(uint32_t va);
    extern void albw_neighbour_bad(uint32_t va, const char *what, uint32_t addr);
    extern const uint32_t *fi_draw_buffers(void);
    static int on = -1; if (on < 0) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_GUARD"); on = !(e && *e == '0'); }
    if (!on || fi_draw_buffers()) return 0;   /* (frame interpolation's draws read copies of the buffers) */
    const uint32_t va = nb_find();
    if (!va) return 0;
    const uint32_t b200 = (regs[0x200] & 0x1fffffffu) << 3;
    for (int l = 0; l < 12; l++) {
        const uint32_t off = regs[0x203 + 3 * l];
        if (!(regs[0x205 + 3 * l] >> 16 & 0xff) && !off) continue;
        const uint32_t a = pa_to_va(b200 + off);
        if (a < 0x18800000u || a >= 0x1C000000u) { char w[24]; snprintf(w, sizeof w, "vertex buffer %d", l); albw_neighbour_bad(va, w, a); return 1; }
    }
    const uint32_t ia = pa_to_va(b200 + (regs[0x227] & 0x0fffffffu));
    if (ia < 0x18800000u || ia >= 0x1C000000u) { albw_neighbour_bad(va, "index buffer", ia); return 1; }
    return 0;
}

/* PWR_ALBW_NEIGHBOUR_LOD (H45, albw/neighbours.cpp): 1 when this neighbour draw is too small on the screen to be worth its indices: not drawn */
static int nb_lod(void) {
    extern int albw_neighbour_lod(uint32_t va, uint32_t ia, uint32_t n);
    const uint32_t va = nb_find();
    if (!va) return 0;
    const uint32_t ia = pa_to_va(((regs[0x200] & 0x1fffffffu) << 3) + (regs[0x227] & 0x0fffffffu));
    return albw_neighbour_lod(va, ia, regs[0x228]);
}

/* (H46, PWR_VK_NB_CACHE, pica_sw.c) the draw's buffer in the neighbour block, or 0 */
uint32_t pica_nb_va(void) { return nb_find(); }

/* PWR_ALBW_NEIGHBOUR_VRAMLOG=1 (diagnostic H31, off unless set; the game is drawn as without it, the tint aside). The game's VRAM (guest 0x1F000000-0x1F5FFFFF) holds the
   textures and buffers our copies' BCH set-up (0x0023387C) uploaded. Each draw attributed to a slot (loaded area) has its VRAM ranges (vertex loaders, index buffer,
   textures) recorded once (deduplicated) with a hash of their bytes; every 60 frames, and every frame for 120 frames after an area change, they are hashed again and a
   change is logged. Draws not attributed to a slot are checked once for each range they read: one that overlaps a range of a slot drawn lately, or lies at/above
   0x1F600000, is logged (rate-limited) and, with PWR_ALBW_NEIGHBOUR_TINT=1, drawn bright red. */
extern unsigned albw_neighbour_area_change_frame(void);
extern unsigned albw_neighbour_frame(void);
extern int albw_neighbour_draw(uint32_t va);
extern int albw_neighbour_slot_info(uint32_t va, char *name, size_t n);
#define VL_N 32768
struct vl_ent { uint32_t a, n, hash, first, last, maxidx, gen, va; int slot; uint8_t kind, game, used, hit; char area[36]; };
static struct vl_ent vl_tab[VL_N]; static unsigned vl_cnt, vl_logs; static uint32_t vl_gen = 1;
static int vl_ours[8192]; static unsigned vl_nours;   /* the table's entries for slots */
static int vl_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_VRAMLOG"); v = e && *e == '1'; } return v; }
static uint32_t vl_hash(uint32_t a, uint32_t n) {
    if (n > 0x40000u) n = 0x40000u;
    if (a + n > 0x1F600000u) n = a < 0x1F600000u ? 0x1F600000u - a : 0;
    uint32_t h = 2166136261u ^ n; const uint8_t *p = g_mem + a;
    for (uint32_t i = 0; i + 4 <= n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); h = (h ^ v) * 16777619u; }
    return h;
}
static struct vl_ent *vl_get(uint32_t a, uint32_t n, uint8_t kind, uint8_t game, int *isnew) {
    uint32_t k = (a * 2654435761u) ^ (n * 40503u) ^ (uint32_t)kind << 7 ^ game << 13;
    for (uint32_t i = 0; i < VL_N; i++) {
        struct vl_ent *e = &vl_tab[(k + i) % VL_N];
        if (!e->used) { if (vl_cnt > VL_N / 8 * 7) return NULL; e->used = 1; e->a = a; e->n = n; e->kind = kind; e->game = game; vl_cnt++; *isnew = 1; return e; }
        if (e->a == a && e->n == n && e->kind == kind && e->game == game) { *isnew = 0; return e; }
    }
    return NULL;
}
#define VL_LOG(...) do { if (vl_logs < 3000) { vl_logs++; fprintf(stderr, __VA_ARGS__); if (vl_logs == 3000) fprintf(stderr, "albw: neighbours: VRAMLOG: 3000 lines, no more\n"); } } while (0)
static void vl_tick(void) {
    static unsigned last = ~0u; const unsigned f = albw_neighbour_frame();
    if (f == last) return;
    last = f;
    const unsigned acf = albw_neighbour_area_change_frame();
    const int after = acf != ~0u && f >= acf && f - acf <= 120;
    if (!(f % 60 == 0 || after)) return;
    unsigned changed = 0, dead = 0;
    for (unsigned i = 0; i < vl_nours; i++) {
        struct vl_ent *e = &vl_tab[vl_ours[i]];
        if (e->used != 1) continue;
        char nm[40]; const int s = albw_neighbour_slot_info(e->va, nm, sizeof nm);
        if (s != e->slot || strcmp(nm, e->area)) { e->used = 2; dead++; VL_LOG("albw: neighbours: VRAMLOG frame %u: slot %d %s no longer holds it (now slot %d %s): record %08x..%08x dropped\n", f, e->slot, e->area, s, nm, e->a, e->a + e->n); continue; }
        const uint32_t h = vl_hash(e->a, e->n);
        if (h != e->hash) {
            changed++;
            VL_LOG("albw: neighbours: VRAMLOG VRAM of slot %d %s changed at frame %u, range %08x..%08x (%c, hash %08x -> %08x, first seen frame %u, last drawn frame %u%s)\n",
                   e->slot, e->area, f, e->a, e->a + e->n, e->kind, e->hash, h, e->first, e->last, acf != ~0u ? "" : "");
            e->hash = h;
        }
    }
    if (f % 60 == 0) VL_LOG("albw: neighbours: VRAMLOG frame %u: %u slot ranges watched, %u changed this check, %u dropped, %u table entries (last area change frame %d)\n", f, vl_nours, changed, dead, vl_cnt, acf == ~0u ? -1 : (int)acf);
}
static void vl_draw(uint32_t id) {
    extern const uint32_t *fi_draw_buffers(void);
    vl_red = 0;
    if (fi_draw_buffers()) return;
    vl_tick();
    static const uint16_t treg[3] = { 0x085, 0x095, 0x09D }, dreg[3] = { 0x082, 0x092, 0x09A }, freg[3] = { 0x08E, 0x096, 0x09E }, lreg[3] = { 0x083, 0x093, 0x09B };
    static const uint8_t bits[16] = { 32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0 };
    const unsigned f = albw_neighbour_frame();
    uint32_t va = nb_find();
    for (int u = 0; u < 3 && !va; u++) if (regs[0x080] >> u & 1) { const uint32_t a = pa_to_va((regs[treg[u]] & 0x0fffffffu) << 3); if (a && albw_neighbour_draw(a)) va = a; }
    char name[40] = ""; int slot = -1;
    if (va) { slot = albw_neighbour_slot_info(va, name, sizeof name); if (slot < 0) return; }   /* (a freed slot's: not ours to judge) */
    const uint8_t game = slot < 0;
    struct { uint32_t a, n; uint8_t kind; } r[16]; int nr = 0;
    const uint32_t b200 = (regs[0x200] & 0x1fffffffu) << 3, count = regs[0x228];
    uint32_t maxidx = 0;
    if (id == 0x22F) {
        const uint32_t isz = regs[0x227] >> 31 ? 2 : 1, ia = pa_to_va(b200 + (regs[0x227] & 0x0fffffffu));
        if (!ia) return;
        int isnew; struct vl_ent *e = vl_get(ia, count * isz, 'I', game, &isnew);
        if (e && isnew) {
            uint32_t m = 0, n = count < 0x40000u ? count : 0x40000u;
            for (uint32_t i = 0; i < n; i++) { uint32_t v = isz == 2 ? (uint32_t)(g_mem[ia + 2 * i] | g_mem[ia + 2 * i + 1] << 8) : g_mem[ia + i]; if (v > m) m = v; }
            e->maxidx = m;
        }
        maxidx = e ? e->maxidx : 0;
        r[nr].a = ia; r[nr].n = count * isz; r[nr++].kind = 'I';
    }
    for (int l = 0; l < 12; l++) {
        const uint32_t off = regs[0x203 + 3 * l], stride = regs[0x205 + 3 * l] >> 16 & 0xff;
        if (!stride && !off) continue;
        const uint32_t a = pa_to_va(b200 + off); if (!a) continue;
        const uint32_t nv = id == 0x22F ? maxidx + 1 : regs[0x229] + count;
        r[nr].a = a; r[nr].n = (stride ? stride : 4) * nv; r[nr++].kind = 'V';
    }
    for (int u = 0; u < 3; u++) if (regs[0x080] >> u & 1) {
        const uint32_t a = pa_to_va((regs[treg[u]] & 0x0fffffffu) << 3); if (!a) continue;
        uint32_t n = (regs[dreg[u]] >> 16 & 0x7ff) * (regs[dreg[u]] & 0x7ff) * bits[regs[freg[u]] & 15] / 8;
        if (regs[lreg[u]] >> 16 & 15) n = n / 3 * 4;
        r[nr].a = a; r[nr].n = n ? n : 4; r[nr++].kind = 'T';
    }
    for (int i = 0; i < nr; i++) {
        const uint32_t a = r[i].a, n = r[i].n;
        if (a < 0x1F000000u || a >= 0x20000000u) continue;   /* (only VRAM and what lies above it) */
        int isnew; struct vl_ent *e = vl_get(a, n, r[i].kind, game, &isnew);
        if (!e) continue;
        if (!game) {
            e->last = f;
            if (isnew && a < 0x1F600000u && vl_nours < sizeof vl_ours / sizeof *vl_ours) {
                e->slot = slot; e->va = va; e->first = f; e->hash = vl_hash(a, n); snprintf(e->area, sizeof e->area, "%s", name);
                vl_ours[vl_nours++] = (int)(e - vl_tab); vl_gen++;
                VL_LOG("albw: neighbours: VRAMLOG frame %u: slot %d %s uses VRAM %08x..%08x (%c, hash %08x)\n", f, slot, name, a, a + n, r[i].kind, e->hash);
            }
            continue;
        }
        if (e->gen != vl_gen) {
            e->gen = vl_gen; e->hit = 0;
            if (a >= 0x1F600000u) { e->hit = 1; VL_LOG("albw: neighbours: VRAMLOG frame %u: untinted game draw reads %c at %08x+%x, at/above the VRAM end 0x1F600000\n", f, r[i].kind, a, n); }
            else for (unsigned j = 0; j < vl_nours; j++) {
                const struct vl_ent *o = &vl_tab[vl_ours[j]];
                if (o->used != 1 || f - o->last > 900u || a >= o->a + o->n || o->a >= a + n) continue;
                e->hit = 1;
                VL_LOG("albw: neighbours: VRAMLOG frame %u: game draw reads %c at %08x..%08x, overlapping slot %d %s's %c range %08x..%08x (first seen frame %u, last drawn frame %u)\n",
                       f, r[i].kind, a, a + n, o->slot, o->area, o->kind, o->a, o->a + o->n, o->first, o->last);
                break;
            }
        }
        if (e->hit) vl_red = 1;
    }
}

/* H39-2, PWR_ALBW_VR_SKY_FAR (default on in VR, =0 off): the game's cloud sky (a dome of 33 vertices and a quad, both drawn with one vertex shader: its program hash was
   read from the draw dump of Hyrule Field, 2026-12-21, research\evidence\H39b\dump) is drawn at the far end of the depth range, so terrain in front of it (the neighbour
   terrain, pushed back by PWR_ALBW_NEIGHBOUR_PUSH, too) is never covered by it. The hash is the draw dump's (FNV-1a over the program words, the swizzles and the entry). */
extern int vr_xr_stage(void);
static int sky_far_on(void);
static uint64_t sky_hash;   /* (the whole program memory's, as last computed: for the log) */
static int sky_vs(void) {
    static unsigned ver = ~0u, ent = ~0u; static int sky;
    const unsigned e = regs[0x2BA] & 0xffff;
    if (ver != pica_vs_version || ent != e) {
        ver = pica_vs_version; ent = e;
        uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)pica_vs_prog;
        for (size_t i = 0; i < sizeof(uint32_t) * (4096 + 128); i++) h = (h ^ b[i]) * 1099511628211ull;
        const uint32_t e32 = e; b = (const uint8_t *)&e32; for (int i = 0; i < 4; i++) h = (h ^ b[i]) * 1099511628211ull;
        sky = h == 0xd95be009d680718aull;
        sky_hash = h;
    }
    return sky;
}
/* SKYFIX (2026-12-23, research\evidence\GEOM1 section 1): the hash above covers ALL the program memory, so what other programs left there changes it, and in play the dome was not
   recognised: it covered the land beyond its radius. The dome is now recognised by its own draw: vertex entry 0x107 (shared with shadow volumes and small quads, so not enough by
   itself), 168 indices over 33 vertices, whose positions span x and z +-184.776 and y -112..96. */
static int sky_dome(void) {
    if ((regs[0x2BA] & 0xffff) != 0x107 || regs[0x228] != 168) return 0;
    const uint32_t ia = pa_to_va(((regs[0x200] & 0x1fffffffu) << 3) + (regs[0x227] & 0x0fffffffu));
    if (!ia) return 0;
    const int idx16 = (int)(regs[0x227] >> 31);
    uint32_t hi = 0;
    for (uint32_t i = 0; i < 168; i++) { const uint32_t v = idx16 ? rd16(ia + 2 * i) : rd8(ia + i); if (v > hi) hi = v; }
    if (hi != 32) return 0;
    float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    for (uint32_t i = 0; i <= hi; i++) {
        V4 a[16]; pica_fetch_attrs(i, a);
        const float p[3] = { a[0].x, a[0].y, a[0].z };
        for (int k = 0; k < 3; k++) { if (p[k] < mn[k]) mn[k] = p[k]; if (p[k] > mx[k]) mx[k] = p[k]; }
    }
    static const float lo[3] = { -184.776f, -112.f, -184.776f }, up[3] = { 184.776f, 96.f, 184.776f };
    for (int k = 0; k < 3; k++) if (!(fabsf(mn[k] - lo[k]) < 0.5f && fabsf(mx[k] - up[k]) < 0.5f)) return 0;
    return 1;
}
/* one line per area with the dome in it; dome-sized draws of that entry that are not the dome are counted */
static void sky_note(int dome) {
    extern unsigned albw_vr_area_word(void);
    static unsigned other, last = 0xffffffffu, lines;
    if (!dome) { if (!other++) fprintf(stderr, "albw: VR sky far: a 168-index draw of the sky's vertex entry that is NOT the dome: left as it is (counted)\n"); return; }
    const unsigned area = albw_vr_area_word();
    if (area == last || lines >= 200) return;
    last = area; lines++;
    (void)sky_vs();   /* (for the hash) */
    fprintf(stderr, "albw: VR sky far: area %08x: the sky dome recognised by its draw (33 vertices, radius 184.8), %s; the old whole-program hash %016llx %s; 168-index draws of that entry not matched so far: %u\n",
            area, sky_far_on() ? "drawn at the far end of the depth range" : "left where it is (PWR_ALBW_VR_SKY_FAR=0)", (unsigned long long)sky_hash,
            sky_hash == 0xd95be009d680718aull ? "matches" : "does NOT match", other);
}

/* H57 (PWR_ALBW_VR_HUD, pica_vk.c): the eye the draws now are for (0 left, 1 right), and whether the vertex shader in hand is the game's sky */
int pica_vr_draw_eye(void) { return left_eye_next ? 0 : 1; }
int pica_vr_sky_vs(void) { return (sky_far_on() && sky_dome()) || sky_vs(); }   /* (the old test kept for the 2D layer: what it left alone before is still left alone) */
static int sky_far_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_VR_SKY_FAR"); v = vr_xr_stage() >= 2 && !(e && *e == '0'); if (v) fprintf(stderr, "albw: VR sky far: the game's sky is drawn at the far end of the depth range (PWR_ALBW_VR_SKY_FAR=0 off)\n"); }
    return v;
}

/* ZOOMLIVE (albw/vr_camera.cpp): while the live zoom is away from its start value, the sky dome's one draw (168 indices, world matrix in c25-c27, no rotation) has that matrix
   scaled and moved, so the sky looks from the head as it did at the start value. The game's registers are put back after the draw. */
static void sky_dome_draw(int indexed) {
    extern int albw_vr_zoom_sky(float *s, float off[3]);
    float s, off[3]; int how;
    if (!indexed || regs[0x228] != 168 || !(how = albw_vr_zoom_sky(&s, off)) || !sky_dome()) { pica_sw_draw(indexed); return; }
    V4 *m = &pica_vs_cf[25];
    if (m[0].x != 1.f || m[1].y != 1.f || m[2].z != 1.f || m[0].y != 0.f || m[0].z != 0.f || m[1].x != 0.f || m[1].z != 0.f || m[2].x != 0.f || m[2].y != 0.f) {
        static int told; if (!told++) fprintf(stderr, "vr zoom: the sky dome's matrix is not a plain translation: left as it is\n");
        pica_sw_draw(indexed); return;
    }
    V4 keep[3]; memcpy(keep, m, sizeof keep);
    m[0].x = s; m[1].y = s; m[2].z = s;
    for (int i = 0; i < 3; i++) m[i].w = how == 2 ? off[i] : off[i] + s * keep[i].w;   /* (2: the title's still sky) */
    { static int told; if (!told++) fprintf(stderr, "vr zoom: sky dome mapped (scale %.2f, was at %.2f %.2f %.2f)\n", s, keep[0].w, keep[1].w, keep[2].w); }
    pica_sw_draw(indexed);
    memcpy(m, keep, sizeof keep);
}

unsigned pica_sky_dome_swap = 0x80000000u;   /* the picture the sky dome was last drawn in (albw/room_open.inc) */
void pica_neighbour_depth(float range[2]) {
    int dome = 0;
    if (vr_xr_stage() >= 2 && (regs[0x2BA] & 0xffff) == 0x107 && regs[0x228] == 168) { dome = sky_dome(); sky_note(dome); }
    if (dome) { extern unsigned g_gsp_top_swaps; pica_sky_dome_swap = g_gsp_top_swaps; }
    if (dome && sky_far_on()) {
        static unsigned n; static const float eps = 2e-6f;
        const uint32_t fn = regs[0x107] >> 4 & 7, test = regs[0x107] & 1;
        const float far_ = (fn == 6 || fn == 7) ? eps : 1.f - eps;
        if (n++ < 6) fprintf(stderr, "albw: VR sky far: sky draw %u: 0x107=%08x depth map 04d=%08x 04e=%08x 06d=%08x: range %g\n", n, regs[0x107], regs[0x04D], regs[0x04E], regs[0x06D], far_);
        if (test) { range[0] = range[1] = far_; return; }
    }
    extern int albw_neighbour_draw(uint32_t va);
    uint32_t va = nb_find();
    const int trees = va && albw_neighbour_draw(va) == 2;   /* (a tree by the border leans over it) */
    static const uint16_t treg[3] = { 0x085, 0x095, 0x09D };
    for (int u = 0; u < 3 && !va; u++) if (regs[0x080] >> u & 1) { const uint32_t a = pa_to_va(regs[treg[u]] << 3); if (a && albw_neighbour_draw(a)) va = a; }
    {   /* PWR_ALBW_NEIGHBOUR_DRAWLOG=1: each second, the draws from the block by their depth test (a test) */
        static int dl = -1; static unsigned nb[9], other; static double last;
        if (dl < 0) dl = getenv("PWR_ALBW_NEIGHBOUR_DRAWLOG") != NULL;
        if (dl) {
            if (va) nb[(regs[0x107] & 1) ? (regs[0x107] >> 4 & 7) : 8]++; else other++;
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); const double now = ts.tv_sec + ts.tv_nsec * 1e-9;
            if (now - last > 1.) { last = now; fprintf(stderr, "nbdraw: block draws by depth func: never %u always %u eq %u ne %u lt %u le %u gt %u ge %u, no test %u; others %u\n",
                                                       nb[0], nb[1], nb[2], nb[3], nb[4], nb[5], nb[6], nb[7], nb[8], other); memset(nb, 0, sizeof nb); other = 0; }
        }
    }
    { extern void albw_neighbour_count(uint32_t va); albw_neighbour_count(va); }   /* (PWR_ALBW_NEIGHBOUR_LOG's draw counts) */
    if (!va || !(regs[0x107] & 1)) return;
    static float push = -1.f; if (push < 0.f) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_PUSH"); push = e ? (float)atof(e) : .004f; fprintf(stderr, "albw: neighbours: depth push %g (PWR_ALBW_NEIGHBOUR_PUSH; 0.25 was the earlier default)\n", push); }
    const float by = trees ? .004f : push;   /* trees: where they stand, but for a hair (the game's own tree may stand at the very same place: the two showed in stripes) */
    const uint32_t fn = regs[0x107] >> 4 & 7;
    if (fn == 6 || fn == 7) range[1] = 1.f - by;   /* greater: the far end is 0 */
    else if (fn == 4 || fn == 5) range[0] = by;    /* less: the far end is 1 */
}

/* (instrumentation) lists cut by the 4096-jump cap */
extern unsigned albw_neighbour_frame(void);   /* albw/neighbours.cpp: the frames its hook has seen */
struct cap_rec { uint32_t list, to, n, left, frame; };
/* PWR_PICA_JUMP_CAP=<n> (default 4096): the jump cap's limit. PWR_PICA_JUMP_LOG=1 (a test): every cut, one line (frame, list, jump count, the list's first jump,
   the last 8 jumps taken and the cut one: address, size, where; for the neighbour block the area and slot range), at most 20 a frame and 2000 in all */
extern int albw_neighbour_lookup(uint32_t va, char *out, size_t n);   /* albw/neighbours.cpp */
static uint32_t jump_cap(void) { static long v = -1; if (v < 0) { const char *e = getenv("PWR_PICA_JUMP_CAP"); v = e && atol(e) > 0 ? atol(e) : 4096; if (e) fprintf(stderr, "pica: PWR_PICA_JUMP_CAP=%ld\n", v); } return (uint32_t)v; }
static int jump_log_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_PICA_JUMP_LOG"); v = e && *e == '1'; if (v) fprintf(stderr, "pica: PWR_PICA_JUMP_LOG=1: every jump-cap cut is logged\n"); } return v; }
struct jump_t { uint32_t to, n; };
static int jump_fmt(char *b, size_t room, const struct jump_t *t) {
    char nb[160] = ""; const int in_nb = t->to >= 0x18800000u && t->to < 0x1C000000u && albw_neighbour_lookup(t->to, nb, sizeof nb);
    return snprintf(b, room, " [%08x+%x %s%s]", t->to, t->n, in_nb ? "neighbour block: " : t->to >= 0x1F000000u && t->to < 0x1F600000u ? "VRAM" : "other", in_nb ? nb : "");
}
/* taken: the jumps the list took before the cut one; ring[(k-1)&7] is the k-th of them */
static void jump_log_cut(uint32_t list, uint32_t taken, const struct jump_t *first, const struct jump_t *ring, const struct jump_t *cut) {
    static unsigned frame = ~0u, in_frame, total, done;
    const unsigned fr = albw_neighbour_frame();
    if (fr != frame) { if (in_frame > 20) fprintf(stderr, "pica: jump log: %u more cuts in frame %u not logged (20 a frame)\n", in_frame - 20, frame); frame = fr; in_frame = 0; }
    in_frame++;
    if (in_frame > 20 || total >= 2000) { if (total >= 2000 && !done++) fprintf(stderr, "pica: jump log: 2000 cuts logged, no more\n"); return; }
    total++;
    char b[4096]; int o = snprintf(b, sizeof b, "pica: jump cut: frame %u list %u after %u jumps taken; first jump", fr, list, taken);
    o += jump_fmt(b + o, sizeof b - (size_t)o, first);
    const uint32_t cnt = taken < 8 ? taken : 8;
    o += snprintf(b + o, sizeof b - (size_t)o, "; last %u taken, oldest first:", cnt);
    for (uint32_t k = 0; k < cnt && o < (int)sizeof b - 400; k++) o += jump_fmt(b + o, sizeof b - (size_t)o, &ring[(taken - cnt + k) & 7]);
    o += snprintf(b + o, sizeof b - (size_t)o, "; CUT jump:");
    jump_fmt(b + o, sizeof b - (size_t)o, cut);
    fprintf(stderr, "%s\n", b);
}
static struct cap_rec cap_ring[4]; static uint32_t cap_list[8], cap_n, cap_told, cap_bytes, cap_told_frame;

/* PWR_ALBW_DRAWDIAG=1 (diagnostic H32, off unless set; nothing here changes what is drawn). Per frame (frames as the neighbour hook counts them): command lists and jump
   segments run, their words, the address span they lie in, draws (the game's, those attributed to a slot of the block, those the guard skipped), jump-cap cuts. Per slot:
   the vertex shader's float uniforms c0..c23 as of the slot's first draw of each frame, hashed, logged every 60 frames and every frame for 60 after an area change;
   a difference from the slot's previous frame's is logged as "UNIFORMS CHANGED slot N <area>" with the registers (before -> after). */
extern int albw_neighbour_slot_info(uint32_t va, char *name, size_t n);
extern unsigned albw_neighbour_area_change_frame(void);
#define DD_SLOTS 64
#define DD_REGS 24
static struct { unsigned frame, lists, segs, draws, nbdraws, skipped, maxseg, cuts0; uint64_t words; uint32_t lo, hi, maxseg_va; int init; } dd;
static struct { unsigned frame, draws, pdraws; int has; V4 prev[DD_REGS]; uint32_t hash; char area[40]; } dd_sl[DD_SLOTS];
static unsigned dd_logs, dd_changes;
static int dd_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_ALBW_DRAWDIAG"); v = e && *e == '1'; if (v) fprintf(stderr, "albw: DRAWDIAG=1: per-frame command list / draw counts and per-slot uniform hashes\n"); } return v; }
static int dd_window(unsigned f) { const unsigned acf = albw_neighbour_area_change_frame(); return f % 60 == 0 || (acf != ~0u && f >= acf && f - acf <= 60); }
static void dd_tick(void) {
    const unsigned f = albw_neighbour_frame();
    if (dd.init && f == dd.frame) return;
    if (dd.init && dd_window(dd.frame) && dd_logs < 6000) {
        dd_logs++;
        fprintf(stderr, "albw: DRAWDIAG frame %u: %u lists, %u segments, %llu words (%llu bytes), longest segment %u bytes at %08x, span %08x..%08x; draws %u (slot draws %u, guard-skipped %u); jump-cap cuts %u (total %u); last area change frame %d\n",
                dd.frame, dd.lists, dd.segs, (unsigned long long)dd.words, (unsigned long long)dd.words * 4, dd.maxseg, dd.maxseg_va, dd.lo, dd.hi, dd.draws, dd.nbdraws, dd.skipped, cap_n - dd.cuts0, cap_n,
                albw_neighbour_area_change_frame() == ~0u ? -1 : (int)albw_neighbour_area_change_frame());
        for (int i = 0; i < DD_SLOTS; i++) if (dd_sl[i].frame == dd.frame + 1 && dd_sl[i].draws)
            fprintf(stderr, "albw: DRAWDIAG frame %u: slot %d %s: %u draws, uniform hash %08x\n", dd.frame, i, dd_sl[i].area, dd_sl[i].draws, dd_sl[i].hash);
    }
    dd.init = 1; dd.frame = f; dd.lists = dd.segs = dd.draws = dd.nbdraws = dd.skipped = dd.maxseg = 0; dd.words = 0; dd.lo = ~0u; dd.hi = 0; dd.maxseg_va = 0; dd.cuts0 = cap_n;
}
static void dd_seg(uint32_t va, uint32_t n) {
    if (!dd_on()) return;
    dd_tick();
    dd.segs++; dd.words += n / 4;
    if (n > dd.maxseg) { dd.maxseg = n; dd.maxseg_va = va; }
    if (va < dd.lo) dd.lo = va;
    if (va + n > dd.hi) dd.hi = va + n;
}
static void dd_list(void) { if (dd_on()) { dd_tick(); dd.lists++; } }
static void dd_draw(int skipped) {
    dd_tick();
    if (skipped) dd.skipped++; else dd.draws++;
    const uint32_t va = nb_find();
    if (!va) return;
    char nm[40]; const int s = albw_neighbour_slot_info(va, nm, sizeof nm);
    if (s < 0 || s >= DD_SLOTS) return;
    dd.nbdraws++;
    const unsigned f = dd.frame;
    if (dd_sl[s].frame == f + 1) { dd_sl[s].draws++; return; }   /* (frame + 1: 0 = never) */
    dd_sl[s].pdraws = dd_sl[s].draws; dd_sl[s].draws = 1; dd_sl[s].frame = f + 1;
    uint32_t h = 2166136261u; V4 cur[DD_REGS];
    memcpy(cur, pica_vs_cf, sizeof cur);
    for (int i = 0; i < DD_REGS; i++) { uint32_t w[4]; memcpy(w, &cur[i], 16); for (int k = 0; k < 4; k++) h = (h ^ w[k]) * 16777619u; }
    if (!dd_sl[s].has) {
        fprintf(stderr, "albw: DRAWDIAG slot %d %s first seen at frame %u; first draw's c0..c%d:\n", s, nm, f, DD_REGS - 1);
        for (int i = 0; i < DD_REGS; i++) fprintf(stderr, "albw: DRAWDIAG   c%-2d %12.5g %12.5g %12.5g %12.5g\n", i, cur[i].x, cur[i].y, cur[i].z, cur[i].w);
    } else if (strcmp(dd_sl[s].area, nm)) {
        fprintf(stderr, "albw: DRAWDIAG slot %d now holds %s (was %s) at frame %u\n", s, nm, dd_sl[s].area, f);
        dd_sl[s].has = 0;
    } else if (h != dd_sl[s].hash && dd_changes < 1500) {
        dd_changes++;
        const unsigned acf = albw_neighbour_area_change_frame();
        fprintf(stderr, "albw: DRAWDIAG UNIFORMS CHANGED slot %d %s at frame %u (area change frame %d, %d frames after), registers (before -> after):", s, nm, f, acf == ~0u ? -1 : (int)acf, acf == ~0u ? -1 : (int)f - (int)acf);
        int shown = 0;
        for (int i = 0; i < DD_REGS && shown < 6; i++) if (memcmp(&cur[i], &dd_sl[s].prev[i], 16)) {
            shown++;
            fprintf(stderr, " c%d (%g %g %g %g) -> (%g %g %g %g);", i, dd_sl[s].prev[i].x, dd_sl[s].prev[i].y, dd_sl[s].prev[i].z, dd_sl[s].prev[i].w, cur[i].x, cur[i].y, cur[i].z, cur[i].w);
        }
        fprintf(stderr, "\n");
    }
    memcpy(dd_sl[s].prev, cur, sizeof cur); dd_sl[s].hash = h; dd_sl[s].has = 1; snprintf(dd_sl[s].area, sizeof dd_sl[s].area, "%s", nm);
}

/* buf holds the list's bytes: guest memory, or the copy gsp.c took when the game queued the list */
void pica_run_buf(const uint8_t *buf, uint32_t va, uint32_t size) {
    #define LW(a) ({ uint32_t w_; memcpy(&w_, buf + ((a) - va), 4); w_; })
    pthread_mutex_lock(&P);
    n_lists++; tex_keys_n = 0;
    dd_list(); dd_seg(va, size);
    if (cap_n > cap_told) {   /* the cap's summary: every 300 frames while cuts happen (frames as the neighbour hook counts them) */
        const unsigned fr = albw_neighbour_frame();
        if (fr - cap_told_frame >= 300 || fr < cap_told_frame) {
            fprintf(stderr, "pica: jump cap summary (frame %u): %u lists cut by the 4096-jump cap in all (%u new), %u bytes of them left unprocessed; first lists:", fr, cap_n, cap_n - cap_told, cap_bytes);
            for (unsigned i = 0; i < cap_n && i < 8; i++) fprintf(stderr, " %u", cap_list[i]);
            fprintf(stderr, "\n");
            for (unsigned k = cap_n > 4 ? cap_n - 4 : 0; k < cap_n; k++) {
                const struct cap_rec *r = &cap_ring[k % 4];
                fprintf(stderr, "pica:   cut %u: list %u frame %u: jump to %08x (%u bytes) in %s, %u bytes of the list left\n", k + 1, r->list, r->frame, r->to, r->n,
                        r->to >= 0x18800000u && r->to < 0x1C000000u ? "the neighbour block" : r->to >= 0x1F000000u && r->to < 0x1F600000u ? "VRAM" : "other memory", r->left);
            }
            cap_told = cap_n; cap_told_frame = fr;
        }
    }
    { static int ll = -1; if (ll < 0) ll = getenv("PWR_PICA_LISTLOG") != NULL;   /* PWR_PICA_LISTLOG=1: address/size of every list */
      if (ll) fprintf(stderr, "pica: run list %u va %08x size %x\n", n_lists, va, size); }
    if (dump_list < 0) { const char *e = getenv("PWR_PICA_DUMP"); dump_list = e ? atol(e) : 0; }   /* dump list #N's writes */
    if (dump_list > 0 && (long)n_lists == dump_list) dump_f = fopen("pica_dump.txt", "w");
    {   /* PWR_PICA_DUMP_AT=<seconds>: dump the first list after that much run time */
        static double at = -1, t0; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = ts.tv_sec + ts.tv_nsec * 1e-9;
        if (at < 0) { const char *e = getenv("PWR_PICA_DUMP_AT"); at = e ? atof(e) : 0; t0 = now; }
        if (at > 0 && now - t0 >= at) { at = 0; dump_f = fopen("pica_dump.txt", "w"); fprintf(stderr, "pica: dumping list %u\n", n_lists); }
    }
    {   /* PWR_PICA_DUMP_FB=<lo va>-<hi va>: dump every list that sets a color buffer in that range (at most 16) */
        static long lo = -2, hi; static int nd;
        if (lo == -2) { const char *e = getenv("PWR_PICA_DUMP_FB"); lo = -1; if (e) { lo = strtol(e, NULL, 16); const char *d = strchr(e, '-'); hi = d ? strtol(d + 1, NULL, 16) : lo + 1; } }
        for (uint32_t q = va; lo >= 0 && !dump_f && nd < 16 && q + 8 <= va + size; ) {
            uint32_t h = LW(q + 4), x = (h >> 20) & 0xff, cs = h >> 31, id = h & 0xffff;
            for (uint32_t i = 0; i <= x; i++) {
                uint32_t r = cs ? id + i : id, v = i ? LW(q + 4 + 4 * i) : LW(q);
                long cb = r == 0x11D ? (long)pa_to_va((v & 0x0fffffff) << 3) : -1;
                if (cb >= lo && cb < hi) { char fn[64]; snprintf(fn, sizeof fn, "pica_dump_fb_%u.txt", n_lists); dump_f = fopen(fn, "w"); nd++;
                    fprintf(dump_f, "# at start: 2ba %08x 11e %08x 11d %08x 1c5..: lists before %u\n", regs[0x2BA], regs[0x11E], regs[0x11D], n_lists);
                    fprintf(stderr, "pica: dumping list %u (color buffer %08lx)\n", n_lists, (unsigned long)cb); break; }
            }
            q += 8 + 4 * x + ((x & 1) ? 4 : 0);
        }
    }
    uint32_t p = va, end = va + size, jumps = 0; g_pica_list_va = va;
    g_dd_top = va; g_dd_jfrom = 0; g_dd_pseg = 0; g_dd_jidx = 0; g_dd_segn = size; g_dd_listn = n_lists; g_dd_pn = 0; g_dd_topn = size;
    struct jump_t jring[8], jfirst = { 0, 0 };   /* (the list's jumps taken: the first, and the last 8) */
    const uint32_t jcap = jump_cap(); const int jlog = jump_log_on();
    jump_req = -1;
    static int hp_on = -1; if (hp_on < 0) { extern int albw_hud_panes_on(void); hp_on = albw_hud_panes_on(); }
    if (hp_on) { extern void albw_hud_pane_reset(void); albw_hud_pane_reset(); }   /* (PWR_ALBW_VR_HUD_PANES: a list starts) */
    while (p + 8 <= end) {
        if (RARE(hp_on)) { extern void albw_hud_pane_check(uint32_t va); albw_hud_pane_check(p); }   /* (the command at p may start a recorded pane) */
        uint32_t param = LW(p), hdr = LW(p + 4);
        uint32_t id = hdr & 0xffff, mask = (hdr >> 16) & 15, extra = (hdr >> 20) & 0xff, consec = hdr >> 31;
        if (extra && !consec && id - 0x2C1u < 8 && mask == 15 && !g_fi_replaying && !dump_f && !reglog_n && !pica_imm_n) {
            /* a run of float uniform words to one port: what write_reg does with each, without asking again every time */
            const uint8_t *more = buf + (p + 8 - va);
            if (rec_on && !overlay_replaying) { pica_overlay_rec(id, param, mask); for (uint32_t i = 0; i < extra; i++) { uint32_t w; memcpy(&w, more + 4 * i, 4); pica_overlay_rec(id, w, mask); } }
            pica_sw_uniforms(&param, 1); pica_sw_uniforms(more, extra);
            memcpy(&regs[id], more + 4 * (extra - 1), 4);
            p += 8 + 4 * extra + (extra & 1 ? 4 : 0);
            continue;
        }
        g_dd_p = p;
        write_reg(id, param, mask);
        p += 8;
        for (uint32_t i = 0; i < extra && jump_req < 0; i++, p += 4) { g_dd_p = p; write_reg(consec ? id + 1 + i : id, LW(p), mask); }
        if (extra & 1) p += 4;   /* keep 8-byte alignment */
        if (jump_req >= 0) {   /* the list goes on in command buffer 0 or 1 (its address and size in 8-byte units: 0x23A/0x23B,
                                  0x238/0x239); the rest of this one is left, as on the PICA. Read from guest memory as it is now
                                  (from recomp-force: Federation Force chains its lists so, and Super Mario 3D Land its 3D scenes). */
            const int b = jump_req; jump_req = -1;
            const uint32_t to = pa_to_va((regs[0x23A + b] & 0x1fffffffu) << 3), n = (regs[0x238 + b] & 0x1fffffu) << 3;
            if (!to || !n || ++jumps > jcap) {
                static int told; if (told++ < 5) fprintf(stderr, "pica: list %u: a jump to %08x (%u bytes) not taken\n", n_lists, to, n);
                if (jumps > jcap) {   /* (instrumentation, 2026-12-20: the 4096-jump cap's cuts, summed up every 300 frames at the top) */
                    const uint32_t left = end > p ? end - p : 0;
                    if (cap_n < 8) cap_list[cap_n] = n_lists;
                    cap_ring[cap_n % 4] = (struct cap_rec){ n_lists, to, n, left, albw_neighbour_frame() };
                    cap_n++; cap_bytes += left;
                    if (jlog) { const struct jump_t cj = { to, n }; jump_log_cut(n_lists, jumps - 1, &jfirst, jring, &cj); }
                }
                break;
            }
            if (jumps == 1) jfirst = (struct jump_t){ to, n };
            jring[(jumps - 1) & 7] = (struct jump_t){ to, n };
            { static int jl = -1; if (jl < 0) jl = getenv("PWR_PICA_LISTLOG") != NULL; if (jl) fprintf(stderr, "pica: list %u jumps to %08x size %x\n", n_lists, to, n); }   /* (a test) */
            {   /* (a test) PWR_PICA_DUMP_JUMP=<hex lo>-<hex hi>,<seconds>[,<lists>]: from then on, each jump into that range
                   and the rest of its list written to pica_dump_jump_<list>.txt (default 4 lists) */
                static long jlo = -2, jhi; static double jat, jt0; static int jleft = 4;
                if (jlo == -2) { const char *e = getenv("PWR_PICA_DUMP_JUMP"); jlo = -1;
                    if (e) { char *x; jlo = strtol(e, &x, 16); jhi = *x == '-' ? strtol(x + 1, &x, 16) : jlo + 1; if (*x == ',') jat = strtod(x + 1, &x); if (*x == ',') jleft = atoi(x + 1);
                             struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); jt0 = ts.tv_sec + ts.tv_nsec * 1e-9; } }
                if (jlo >= 0 && jleft > 0 && (long)to >= jlo && (long)to < jhi) {
                    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
                    if (ts.tv_sec + ts.tv_nsec * 1e-9 - jt0 >= jat) {
                        if (!dump_f) { char fn[64]; snprintf(fn, sizeof fn, "pica_dump_jump_%u.txt", n_lists); dump_f = fopen(fn, "w"); jleft--; }
                    }
                }
                if (dump_f) fprintf(dump_f, "# jump to %08x size %x\n", to, n);
            }
            {   /* (frame interpolation: a frame's jumps kept as it is recorded, its runs again jump to those copies) */
                extern const uint8_t *fi_jump_bytes(uint32_t va, uint32_t n); extern void fi_note_jump(uint32_t va, uint32_t n);
                const uint8_t *kept = g_fi_replaying ? fi_jump_bytes(to, n) : NULL;
                if (!g_fi_replaying) fi_note_jump(to, n);
                buf = kept ? kept : g_mem + to;
            }
            g_dd_jfrom = g_dd_p; g_dd_pseg = g_pica_list_va; g_dd_jidx = jumps; g_dd_pn = g_dd_segn; g_dd_segn = n;
            dd_seg(to, n);
            va = to; p = to; end = to + n; g_pica_list_va = to;
        }
    }
    pica_sw_imm_flush();
    if (pica_vk_enabled()) { extern void pica_vk_nn_list_end(void); pica_vk_nn_list_end(); }   /* NATIVE2: what our land has not yet drawn in this list */
    if (pica_vk_enabled()) pica_vk_flush();
    if (dump_f) { fclose(dump_f); dump_f = NULL; }
    pthread_mutex_unlock(&P);
    #undef LW
}

void pica_run(uint32_t va, uint32_t size) { pica_run_buf(g_mem + va, va, size); }
void pica_run_buf_timed(const uint8_t *buf, uint32_t va, uint32_t size) {
    extern unsigned long long g_prof_list_ns; extern uint64_t prof_ns(void);
    uint64_t t0 = prof_ns(); pica_run_buf(buf, va, size); g_prof_list_ns += prof_ns() - t0;
}

void pica_stats(uint32_t *lists, uint32_t *draws) { *lists = n_lists; *draws = n_draws; }

/* pica_int.h pica_logic_cmask: a logic op the renderers draw as Copy (once each) */
void pica_logic_op_unsupported(uint32_t op) {
    static uint32_t told;
    if (op < 16 && !(told >> op & 1)) { told |= 1u << op; fprintf(stderr, "pica: logic op %u drawn as Copy\n", op); }
}

static void pica_order_draw(void) {
    if (!order_on()) return;
    const uint32_t fb = pa_to_va((regs[0x11D] & 0x0fffffffu) << 3), dims = regs[0x11E];
    if (fb != order_fb || dims != order_dims) { order_flush(); order_fb = fb; order_dims = dims; }
    order_run++;
}
/* gsp.c: each display transfer, before it runs */
void pica_order_transfer(uint32_t in, uint32_t out, uint32_t in_dim, uint32_t out_dim) {
    pthread_mutex_lock(&P);
    if (order_on()) {
        order_flush();
        fprintf(stderr, "order: transfer %08x %ux%u -> %08x %ux%u\n", in, in_dim & 0xffff, in_dim >> 16, out, out_dim & 0xffff, out_dim >> 16);
        order_left--;
    }
    pthread_mutex_unlock(&P);
}

/* float -> float24 (1.7.16, as f24 reads it) */
static uint32_t to_f24(float f) {
    uint32_t b; memcpy(&b, &f, 4);
    uint32_t sign = b >> 31, e = (b >> 23) & 0xff, m = (b >> 7) & 0xffff;
    if (e == 0 || (int)e - 64 <= 0) return sign << 23;
    if ((int)e - 64 >= 0x7f) return sign << 23 | 0x7fu << 16;
    return sign << 23 | (e - 64) << 16 | m;
}

/* ---- the touch screen's menus on the top screen, by the game's own draws ----
   Super Mario 3D Land draws each frame's two eyes of the top screen into one color buffer (240 x 400, VRAM), each sent to
   its framebuffer by a DisplayTransfer, then the touch screen into the last 320 lines of the same buffer, sent out by a
   transfer of 240 x 320 (its input 80 lines in). Its menus there (the first start's notices, the title's prompt, the
   file select, dialogs) exist only there, and the touch screen is never shown: the register writes of its draws (from the
   last top-screen transfer to its own) are kept, and while screen.cpp wants a menu (albw_overlay_wanted), drawn again by the
   same draws, with the game's textures and text at the renderer's resolution, into the top screen's buffer just before
   its next (left eye's) transfer: each placed by its viewport and scissor (scaled about the screen's middle, at its own
   shape in the view's aspect), over a dimmed picture of the game. A draw across the whole touch screen (its backdrop) is
   left out (pica_overlay_skip). The PICA state is put back afterwards (pica_state_save / pica_state_load), so the game's
   next lists find it as they left it. One frame late: the touch screen is drawn after the top screen. Nothing of the touch
   screen's picture (its pixels or its framebuffer) is ever shown. */
typedef struct { uint16_t id; uint8_t mask; uint32_t value; } RecWrite;
static RecWrite *rec_cur, *rec_ready;
static size_t rec_n, rec_cap, rec_ready_n, rec_ready_cap;
static unsigned rec_ready_gen;   /* the touch screen's frames kept so far (hud_replay looks at each once) */
static int rec_on, rec_draws, rec_ready_draws;
static int touch_area; static uint32_t touch_used;   /* the touch screen's buffer copies (rec_draw): the area the frame being
                                                       recorded copies into, bytes taken */
static uint32_t rec_base_rows, rec_ready_base_rows;   /* the touch screen's first line in the buffer (80) */
static uint32_t top_fb[5], top_fb_ok;                  /* the top screen's 0x116, 0x117, 0x11C, 0x11D, 0x11E at its last draw */
/* Stereoscopic 3D (#4; 3DNewLand #8): the right eye's 0x116... as top_fb, from its draws (those between the left eye's
   transfer and its own). What is drawn into the left eye from the touch screen (the menus, the map, the rupees) is drawn
   into the right one too, or it showed in one eye only. */
static uint32_t top_fb_r[5]; static int top_fb_r_ok, right_eye_next;
static int overlay_shown_left;   /* this frame's left eye got the touch screen's menu */
static int ov_right_eye;         /* overlay_replay into the right eye: reported for the left one already */
static float ov_sx = 1.f, ov_sy = 1.f, ov_x0, ov_y0;   /* the placement in use while replaying */
static __attribute__((noinline)) int rec_grow(void);
static inline void rec_push(uint32_t id, uint32_t value, uint32_t mask) {
    if (RARE(rec_n == rec_cap) && !rec_grow()) return;
    rec_cur[rec_n++] = (RecWrite){ (uint16_t)id, (uint8_t)mask, value };
}
static int rec_grow(void) {
    {
        size_t cap = rec_cap ? rec_cap * 2 : 16384;
        if (cap > (1u << 22)) { rec_on = 0; return 0; }   /* far more than a menu draws */
        RecWrite *p = realloc(rec_cur, cap * sizeof *p); if (!p) { rec_on = 0; return 0; }
        rec_cur = p; rec_cap = cap;
    }
    return 1;
}
/* The touch screen's frame told by its textures: each draw's texture 0 (its first level's bytes, size and format) as a
   key (FNV-1a), the frame's keys kept (at most 64); screen.cpp decides from them which screen it is (albw_overlay_frame).
   Content, not addresses: the same for every player and session. PWR_ALBW_OVSIG=1 logs a frame's keys when they change. */
static uint32_t sig_cur[64], sig_ready[64]; static int sig_cur_n, sig_ready_n;
static int sig_covered;   /* the touch screen's last draw is a solid black over all of it: nothing drawn there shows */
static uint32_t tex_key(void) {
    if (!(regs[0x080] & 1)) return 0;
    static const uint8_t bits[16] = { 32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0 };
    const uint32_t dim = regs[0x082], w = dim >> 16 & 0x7ff, h = dim & 0x7ff, fmt = regs[0x08E] & 15;
    uint32_t size = w * h * bits[fmt] / 8;
    if (!size) return 0;
    if (size > 0x10000u) size = 0x10000u;
    const uint32_t va = pa_to_va((regs[0x085] & 0x0fffffffu) << 3);
    if (!va || va < 0x00100000u) return 0;
    /* (once for each texture in a command list, not for each draw with it: the GPU reads it during the list, so the game
       leaves it alone; pica_run_buf and pica_overlay_transfer forget them) */
    for (int i = 0; i < tex_keys_n; i++) if (tex_keys[i].va == va && tex_keys[i].dim == dim && tex_keys[i].fmt == fmt) return tex_keys[i].key;
    uint32_t hsh = 2166136261u ^ (w << 20 | h << 8 | fmt);
    const uint8_t *p = g_mem + va;
    for (uint32_t i = 0; i < size; i += 4) { uint32_t v; memcpy(&v, p + i, 4); hsh = (hsh ^ v) * 16777619u; }
    if (!hsh) hsh = 1;
    if (tex_keys_n < (int)(sizeof tex_keys / sizeof *tex_keys)) { tex_keys[tex_keys_n].va = va; tex_keys[tex_keys_n].dim = dim; tex_keys[tex_keys_n].fmt = fmt; tex_keys[tex_keys_n++].key = hsh; }
    return hsh;
}
uint32_t pica_tex_key(void) { return tex_key(); }   /* (pica_sw.c: the top screen's draws left out by their texture) */
/* How far the game has faded the top screen out: the plain black sheet it lays over both screens as it leaves an area (a draw
   without a texture over all of the screen, its vertices' alpha the fade), 0 without one. The last whole picture's
   (pica_fade: albw/neighbours.cpp, the land round the area stays until the fade hides it). */
static volatile float fade_shown; static float fade_now;
static void pica_fade_note(int indexed) {
    extern float pica_fade_draw(int indexed);
    if (overlay_replaying || g_fi_replaying || (regs[0x080] & 7) || regs[0x228] != 6 || f24(regs[0x043]) != 200.f) return;
    const float a = pica_fade_draw(indexed);
    if (a > fade_now) fade_now = a;
}
float pica_fade(void) { return fade_shown; }
static void pica_overlay_draw_note(int indexed) {
    if (overlay_replaying || g_fi_replaying) return;
    if (rec_on) {
        const uint32_t k = tex_key();
        extern int pica_touch_cover_draw(int indexed);
        if (k == 0xdc38d7a7u) { if (pica_touch_cover_draw(indexed)) sig_covered = 1; }   /* (a dim after it changes nothing) */
        else if (k) sig_covered = 0;   /* (nor a draw without a texture: the plain black sheet the game fades both screens with) */
        int seen = 0;
        for (int i = 0; i < sig_cur_n; i++) seen |= sig_cur[i] == k;
        if (k && !seen && sig_cur_n < 64) sig_cur[sig_cur_n++] = k;
    }
    const uint32_t fh = ((regs[0x11E] >> 12) & 0x3ff) + 1, fw = regs[0x11E] & 0x7ff;
    if (fw == 240 && fh == 400 && !rec_on) { top_fb[0] = regs[0x116]; top_fb[1] = regs[0x117]; top_fb[2] = regs[0x11C]; top_fb[3] = regs[0x11D]; top_fb[4] = regs[0x11E]; top_fb_ok = 1; }
    if (fw == 240 && fh == 400 && rec_on && right_eye_next) { top_fb_r[0] = regs[0x116]; top_fb_r[1] = regs[0x117]; top_fb_r[2] = regs[0x11C]; top_fb_r[3] = regs[0x11D]; top_fb_r[4] = regs[0x11E]; top_fb_r_ok = 1; }
    if (rec_on) rec_draws++;
}
/* the touch screen's viewport and scissor registers placed in the top screen: scaled by ov_sx across the 240 and ov_sy
   along the 400 and offset by (ov_x0, ov_y0). (Its viewport starts at 0: the PICA's buffers run bottom-up, so its 320
   lines are the buffer's last, where the transfer reads them.) */
static uint32_t overlay_reg(uint32_t id, uint32_t v) {
    switch (id) {
    case 0x041: return to_f24(f24(v) * ov_sx);
    case 0x043: return to_f24(f24(v) * ov_sy);
    case 0x068: case 0x066: case 0x067: {
        int x = (int)(v & 0x3ff), y = (int)(v >> 16 & 0x3ff);
        if (id == 0x068) { if (x & 0x200) x -= 0x400; if (y & 0x200) y -= 0x400; }
        x = (int)lroundf(ov_x0 + (float)x * ov_sx); y = (int)lroundf(ov_y0 + (float)y * ov_sy);
        if (id != 0x068) { if (x < 0) x = 0; if (y < 0) y = 0; if (x > 0x3ff) x = 0x3ff; if (y > 0x3ff) y = 0x3ff; }
        return (v & ~0x03ff03ffu) | ((uint32_t)y & 0x3ff) << 16 | ((uint32_t)x & 0x3ff);
    }
    default: return v;
    }
}
/* four f24 components in the attribute port's three words (as pica_sw.c's unpack_f24x4 reads them) */
static void put_f24x4(float x, float y, float z, float w) {
    const uint32_t X = to_f24(x), Y = to_f24(y), Z = to_f24(z), W = to_f24(w);
    write_reg(0x233, W << 8 | Z >> 16, 0xf);
    write_reg(0x234, (Z & 0xffff) << 16 | Y >> 8, 0xf);
    write_reg(0x235, (Y & 0xff) << 24 | X, 0xf);
}
/* A rectangle of one color blended over the top screen (r: x0, y0, x1, y1 in its color buffer, 240 x 400): a shader of two
   moves at the end of the program memory, immediate-mode vertices, the primary color through the combiner, alpha
   blending, no textures, depth or culling (recomp-force's overlay card) */
static void overlay_tris(const float *xy, int n, const float c[4]);
static void overlay_tris_rgba(const float *xy, int n, const float *c, int per_vertex);
static void overlay_card(const float r[4], const float c[4]) {
    if (!(c[3] > 0.f) || r[2] <= r[0] || r[3] <= r[1]) return;
    const float x0 = r[0] / 120.f - 1.f, y0 = r[1] / 200.f - 1.f, x1 = r[2] / 120.f - 1.f, y1 = r[3] / 200.f - 1.f;
    const float xy[12] = { x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1 };
    overlay_tris(xy, 6, c);
}
/* triangles (n vertices, a list; xy: clip x across the 240, y along the 400) of one color, as overlay_card's */
static void overlay_tris(const float *xy, int n, const float c[4]) { overlay_tris_rgba(xy, n, c, 0); }
/* ...or each vertex its own color (c: four a vertex, blended between them) */
static void overlay_tris_rgba(const float *xy, int n, const float *c, int per_vertex) {
    if ((!per_vertex && !(c[3] > 0.f)) || n < 3) return;
    static const uint32_t prog[3] = { 0x4C00007Fu,    /* mov o0, v0 */
                                      0x4C20107Fu,    /* mov o1, v1 */
                                      0x88000000u };  /* end */
    write_reg(0x2CB, 4090, 0xf); for (int i = 0; i < 3; i++) write_reg(0x2CC, prog[i], 0xf);
    write_reg(0x2D5, 127, 0xf); write_reg(0x2D6, 0x0006C36Fu, 0xf);
    write_reg(0x2BA, 0x7FFF0000u | 4090, 0xf);
    write_reg(0x2B9, 0xA0000001u, 0xf); write_reg(0x2BB, 0x76543210u, 0xf); write_reg(0x2BC, 0xFEDCBA98u, 0xf);
    write_reg(0x242, 1, 0xf); write_reg(0x201, 0xFFu, 0xf); write_reg(0x202, 0x10000000u, 0xf);
    write_reg(0x04F, 2, 0xf); write_reg(0x050, 0x03020100u, 0xf); write_reg(0x051, 0x0B0A0908u, 0xf);
    for (uint32_t i = 0x052; i <= 0x056; i++) write_reg(i, 0x1F1F1F1Fu, 0xf);
    write_reg(0x2BD, 3, 0xf); write_reg(0x229, 0, 0xf);
    write_reg(0x041, to_f24(120.f), 0xf); write_reg(0x043, to_f24(200.f), 0xf); write_reg(0x068, 0, 0xf); write_reg(0x065, 0, 0xf);
    write_reg(0x04D, to_f24(-1.f), 0xf); write_reg(0x04E, 0, 0xf);
    write_reg(0x040, 0, 0xf); write_reg(0x080, 0, 0xf); write_reg(0x08F, 0, 0xf); write_reg(0x0E0, 0, 0xf);
    static const uint16_t tev[6] = { 0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8 };
    for (int t = 0; t < 6; t++) {   /* stage 0: the primary color; the others pass it on */
        write_reg(tev[t], t ? 0x000F000Fu : 0, 0xf); write_reg(tev[t] + 1, 0, 0xf); write_reg(tev[t] + 2, 0, 0xf);
        write_reg(tev[t] + 3, 0, 0xf); write_reg(tev[t] + 4, 0, 0xf);
    }
    write_reg(0x100, 0x00E40100u, 0xf); write_reg(0x101, 0x01760000u, 0xf);   /* src alpha, 1 - src alpha */
    write_reg(0x104, 0, 0xf); write_reg(0x105, 0, 0xf); write_reg(0x107, 0x00000F00u, 0xf);
    write_reg(0x112, 0xF, 0xf); write_reg(0x113, 0xF, 0xf); write_reg(0x114, 0, 0xf); write_reg(0x115, 0, 0xf);
    write_reg(0x25E, regs[0x25E] & ~0x300u, 0xf);   /* a triangle list */
    write_reg(0x232, 0xF, 0xf);
    for (int i = 0; i < n; i++) {
        const float *v = per_vertex ? c + 4 * i : c;
        put_f24x4(xy[2 * i], xy[2 * i + 1], 0.f, 1.f); put_f24x4(v[0], v[1], v[2], v[3]);
    }
    write_reg(0x245, 1, 0xf);   /* back to configuration: the vertices are drawn */
    write_reg(0x245, 0, 0xf);
}
/* The top screen's depth buffer cleared before the course's HUD from the touch screen is drawn into it (just before the
   left eye's transfer, the course finished): a quad over the whole screen with the depth test always passing, depth
   written (0.999 with the game's mapping, scale -1 and offset 0: just inside its clear of 1.0) and no color (overlay_card's
   shader). The HUD's draws then test depth as their lists set them, as on the touch screen, whose own buffer the game
   cleared: the stocked item is a model (a fire flower's head, petals, face and leaves), drawn without the test its head's
   back showed over its face (2026-12-06, the user's clip at 6:59), and against the course it could sink behind it. */
static void hud_depth_reset(void) {
    static const uint32_t prog[3] = { 0x4C00007Fu, 0x4C20107Fu, 0x88000000u };   /* (overlay_card's: mov o0, v0; mov o1, v1) */
    write_reg(0x2CB, 4090, 0xf); for (int i = 0; i < 3; i++) write_reg(0x2CC, prog[i], 0xf);
    write_reg(0x2D5, 127, 0xf); write_reg(0x2D6, 0x0006C36Fu, 0xf);
    write_reg(0x2BA, 0x7FFF0000u | 4090, 0xf);
    write_reg(0x2B9, 0xA0000001u, 0xf); write_reg(0x2BB, 0x76543210u, 0xf); write_reg(0x2BC, 0xFEDCBA98u, 0xf);
    write_reg(0x242, 1, 0xf); write_reg(0x201, 0xFFu, 0xf); write_reg(0x202, 0x10000000u, 0xf);
    write_reg(0x04F, 2, 0xf); write_reg(0x050, 0x03020100u, 0xf); write_reg(0x051, 0x0B0A0908u, 0xf);
    for (uint32_t i = 0x052; i <= 0x056; i++) write_reg(i, 0x1F1F1F1Fu, 0xf);
    write_reg(0x2BD, 3, 0xf); write_reg(0x229, 0, 0xf);
    write_reg(0x041, to_f24(120.f), 0xf); write_reg(0x043, to_f24(200.f), 0xf); write_reg(0x068, 0, 0xf); write_reg(0x065, 0, 0xf);
    write_reg(0x04D, to_f24(-1.f), 0xf); write_reg(0x04E, 0, 0xf); write_reg(0x06D, regs[0x06D] | 1u, 0xf);
    write_reg(0x040, 0, 0xf); write_reg(0x080, 0, 0xf); write_reg(0x08F, 0, 0xf); write_reg(0x0E0, 0, 0xf);
    write_reg(0x100, 0x00E40000u, 0xf); write_reg(0x104, 0, 0xf); write_reg(0x105, 0, 0xf);
    write_reg(0x107, 0x00001011u, 0xf);   /* depth test on, always passing, depth written, no color */
    write_reg(0x112, 0, 0xf); write_reg(0x113, 0, 0xf); write_reg(0x114, 3, 0xf); write_reg(0x115, 3, 0xf);
    write_reg(0x25E, regs[0x25E] & ~0x300u, 0xf);
    static const float vx[6] = { -1.f, 1.f, 1.f, -1.f, 1.f, -1.f }, vy[6] = { -1.f, -1.f, 1.f, -1.f, 1.f, 1.f };
    write_reg(0x232, 0xF, 0xf);
    for (int i = 0; i < 6; i++) { put_f24x4(vx[i], vy[i], -.999f, 1.f); put_f24x4(0.f, 0.f, 0.f, 0.f); }
    write_reg(0x245, 1, 0xf);
    write_reg(0x245, 0, 0xf);
}
/* pica_vk.c / pica_gl.c / pica_sw.c (while replaying): a draw across the whole touch screen is its backdrop, left out. The
   box is the draw's, in its own clip space (before the viewport places it). */
static int overlay_card_drawing;   /* the cards are the port's own, never left out */
/* The course's HUD from the touch screen on the top screen (hud_replay): its draws looked at first (hud_classify: each
   one's box, nothing drawn), then drawn by group, each group placed on its own. */
enum { HUD_NONE = -1, HUD_RING, HUD_NAME, HUD_MEDALS, HUD_LIVES, HUD_GROUPS };
#define HUD_MAX_DRAWS 256
static int hud_classify, hud_placing, hud_draw;   /* the passes; the draw being replayed (its index) */
/* pica_sw.c: the placing pass's draws (each in a group, every vertex in front: hud_classify's boxes) need no shading on
   the CPU */
int pica_hud_placing(void) { return hud_placing && !overlay_card_drawing; }
static float hud_box[HUD_MAX_DRAWS][4]; static signed char hud_group[HUD_MAX_DRAWS]; static int hud_boxed[HUD_MAX_DRAWS];
static uint32_t hud_key[HUD_MAX_DRAWS];   /* each draw's texture key (tex_key: screen.cpp's groups go by it) */
static uint32_t hud_tex[HUD_MAX_DRAWS], hud_cb[HUD_MAX_DRAWS], hud_dim[HUD_MAX_DRAWS], hud_fmt[HUD_MAX_DRAWS];   /* (PWR_ALBW_HUDLOG=2: each draw's texture, 0x085, and color buffer as
                                                                    its lists set it, 0x11D) */
static float hud_place[HUD_GROUPS][4];   /* each group's scale (across, along) and offset (x0, y0), as ov_sx, ov_sy, ov_x0, ov_y0 */
static int hud_shown;   /* the game's last frame had it (frame interpolation's pictures do as it did: pica_overlay_hud_shown) */
int pica_overlay_hud_shown(void) { return hud_shown; }
static int ov_menu_seen;   /* overlay_replay: a draw of the menu's own (screen.cpp albw_overlay_menu_texture) has come */
static float ov_vp[4];     /* overlay_replay: the draw's own viewport as its lists set it (half across, half along, offset x, y) */
static int ov_report;      /* overlay_replay of the game's frame (not the pictures between): its draws reported (albw_overlay_draw_seen) */
/* A bar the touch screen's bottom edge cuts (the Items and Gear screens' Close: screen.cpp albw_overlay_mirror_bottom) is
   drawn whole and rounded: as the game draws it down to its middle, then again mirrored about that line below it (its
   rounded top made its bottom too; 2026-12-09, the user: "round the bottom of the Close thing. you can mirror the top
   part"). pica_vk.c / pica_gl.c draw with the clip space's x turned (g_overlay_mirror) and moved (g_overlay_mirror_mox). */
static int ov_mirror_pending, ov_in_mirror; static float ov_mirror_axis, ov_mirror_top;   /* (touch-screen lines) */
int g_overlay_mirror; float g_overlay_mirror_mox;
/* A draw of the touch screen's moved along the 400 on its own (screen.cpp albw_overlay_draw_shift: the Items and Gear
   screens' Close bar in the view's middle while the menu is at a side): its viewport and scissor moved (from the viewport
   as placed, ov_068: a bar's mirrored half is drawn again after it, the registers as the first half left them). Moved in
   clip space instead, it went past its viewport and was clipped there: only the part over the menu's place showed. */
static uint32_t ov_068;
int pica_overlay_skip(const Vtx *shaded, const uint32_t *slots, uint32_t count) {
    if (!overlay_replaying || overlay_card_drawing || !shaded) return 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (uint32_t i = 0; i < count; i++) {
        const Vtx *v = &shaded[slots[i]];
        if (v->pos.w <= 1e-6f) return hud_classify || hud_placing;
        const float x = v->pos.x / v->pos.w, y = v->pos.y / v->pos.w;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
    }
    if (hud_classify) {   /* (its box kept; nothing drawn) */
        if (count && hud_draw >= 0 && hud_draw < HUD_MAX_DRAWS) {
            hud_box[hud_draw][0] = x0; hud_box[hud_draw][1] = x1; hud_box[hud_draw][2] = y0; hud_box[hud_draw][3] = y1; hud_boxed[hud_draw] = 1;
        }
        return 1;
    }
    if (hud_placing) return hud_draw < 0 || hud_draw >= HUD_MAX_DRAWS || hud_group[hud_draw] == HUD_NONE;
    if (count && x0 <= -.97f && x1 >= .97f && y0 <= -.97f && y1 >= .97f) {
        static int dbgw = -1, toldw; if (dbgw < 0) dbgw = getenv("PWR_ALBW_OVKEYS") != NULL;
        if (dbgw && toldw < 40) { toldw++; fprintf(stderr, "ovkeys: whole %08x box x %.2f..%.2f y %.2f..%.2f (%u vertices) tex %08x %ux%u fmt %u scissor %08x %08x %08x\n", tex_key(), x0, x1, y0, y1, count,
                                                    (regs[0x085] & 0x0fffffffu) << 3, regs[0x082] >> 16 & 0x7ff, regs[0x082] & 0x7ff, regs[0x08E] & 15, regs[0x065], regs[0x066], regs[0x067]); }
        /* a scissor that clips it to part of the screen: not the backdrop (A Link Between Worlds' map window, filled by two
           such quads under the map) */
        if (ov_under && tex_key() == 0xdc38d7a7u) return 1;   /* (its dim: the top screen's covers it, ov_under) */
        const uint32_t sm = regs[0x065] & 3, s0 = regs[0x066], s1 = regs[0x067];
        const int clipped = sm == 3 && ((s1 & 0x3ff) - (s0 & 0x3ff) < 228 || (s1 >> 16 & 0x3ff) - (s0 >> 16 & 0x3ff) < 304);
        extern int albw_overlay_whole_kept(uint32_t key);
        if (!clipped && !albw_overlay_whole_kept(tex_key())) return 1;
    }
    /* the course's HUD under a menu (screen.cpp albw_overlay_hidden_texture: the item ring, the camera arrows): left out */
    const uint32_t key = tex_key();
    static int dbg = -1, told; static double dbg_from, dbg_t0;   /* PWR_ALBW_OVKEYS=<s>: from that long after the first */
    if (dbg < 0) { const char *e = getenv("PWR_ALBW_OVKEYS"); dbg = e != NULL; dbg_from = e ? atof(e) : 0;
                   struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); dbg_t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9; }
    int dbg_now = dbg;
    if (dbg && dbg_from > 1) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); dbg_now = (double)ts.tv_sec + ts.tv_nsec * 1e-9 - dbg_t0 >= dbg_from; }
    /* its box in touch-screen pixels (x across, y down), by its own viewport */
    const float X0 = (x0 + 1.f) * ov_vp[0] + ov_vp[2], X1 = (x1 + 1.f) * ov_vp[0] + ov_vp[2];
    const float Y0 = (y0 + 1.f) * ov_vp[1] + ov_vp[3], Y1 = (y1 + 1.f) * ov_vp[1] + ov_vp[3];
    const float tx0 = 320.f - Y1, tx1 = 320.f - Y0, ty0 = 240.f - X1, ty1 = 240.f - X0;
    {   /* PWR_ALBW_OVAT=<x>,<y>: the draws over that touch-screen pixel, each new one (a test) */
        static int at = -1, told; static float ax, ay; static uint32_t seen[64]; static int nseen;
        if (at < 0) { const char *e = getenv("PWR_ALBW_OVAT"); at = e && sscanf(e, "%f,%f", &ax, &ay) == 2; }
        static long long ok_key = -2;   /* PWR_ALBW_OVKEY=<hex key>: the draws with that texture key instead, wherever they are */
        if (ok_key == -2) { const char *e = getenv("PWR_ALBW_OVKEY"); ok_key = !e ? -1 : !strcmp(e, "all") ? 0x100000000LL : (long long)strtoul(e, NULL, 16); }
        if (ok_key >= 0) { at = 1; ax = tx0; ay = ty0; if (ok_key != 0x100000000LL && (uint32_t)ok_key != key) ax = -1e9f; }   /* ("all": every draw) */
        if (at && count && ax >= tx0 && ax <= tx1 && ay >= ty0 && ay <= ty1 && told < 60) {
            const uint32_t sig = key ^ (uint32_t)(tx0 * 7 + ty0 * 131 + tx1 * 1009);
            int dup = 0; for (int i = 0; i < nseen; i++) dup |= seen[i] == sig;
            if (!dup && nseen < 64) { seen[nseen++] = sig; told++;
                extern uint64_t albw_texture_new_hash(const uint8_t *level0, uint32_t w, uint32_t h, int fmt);
                extern uint32_t pa_to_va(uint32_t pa);
                const uint32_t ta = pa_to_va((regs[0x085] & 0x0fffffffu) << 3), tw = regs[0x082] >> 16 & 0x7ff, th = regs[0x082] & 0x7ff;
                fprintf(stderr, "ovat: %08x touch x %.1f..%.1f y %.1f..%.1f (%u vertices) tex %08x %ux%u fmt %u (hash %016llX), units %x, tev0 %08x %08x\n", key, tx0, tx1, ty0, ty1, count,
                        (regs[0x085] & 0x0fffffffu) << 3, tw, th, regs[0x08E] & 15,
                        ta ? (unsigned long long)albw_texture_new_hash(g_mem + ta, tw, th, (int)(regs[0x08E] & 15)) : 0ull, regs[0x080] & 7, regs[0x0C0], regs[0x0C1]); }
        }
    }
    if (dbg_now && told < 400) { told++; fprintf(stderr, "ovkeys: %08x box x %.2f..%.2f y %.2f..%.2f, touch x %.0f..%.0f y %.0f..%.0f (%u vertices) tex %08x %ux%u fmt %u units %x stencil %08x\n", key, x0, x1, y0, y1,
                                                 tx0, tx1, ty0, ty1, count, (regs[0x085] & 0x0fffffffu) << 3, regs[0x082] >> 16 & 0x7ff, regs[0x082] & 0x7ff, regs[0x08E] & 15, regs[0x080] & 7, regs[0x105]); }
    extern int albw_overlay_menu_texture(uint32_t key);
    extern int albw_overlay_hidden_texture(uint32_t key, float x0, float x1, float y0, float y1, int after_menu);
    if (key && albw_overlay_menu_texture(key)) ov_menu_seen = 1;   /* (the menu's first draw: what came before is under it) */
    if (ov_report && count) {   /* (screen.cpp: the file select's touch-only buttons) */
        extern void albw_overlay_draw_seen(uint32_t key, float x0, float x1, float y0, float y1);
        albw_overlay_draw_seen(key, tx0, tx1, ty0, ty1);
        extern void albw_overlay_draw_alpha(uint32_t key, float alpha);
        albw_overlay_draw_alpha(key, (float)(regs[0x0DB] >> 24) / 255.f);   /* (a text's color and opacity: the fourth combiner's constant) */
    }
    if (!ov_in_mirror && count) {   /* a bar the bottom edge cuts: this draw down to its middle (above), the rest mirrored after */
        extern int albw_overlay_mirror_bottom(uint32_t key, float x0, float x1, float y0, float y1, float *axis);
        float axis;
        if (albw_overlay_mirror_bottom(key, tx0, tx1, ty0, ty1, &axis)) {
            ov_mirror_pending = 1; ov_mirror_axis = axis; ov_mirror_top = ty0;
            { static int told; if (!told) { told = 1; fprintf(stderr, "pica: a bar the touch screen's bottom cuts (%08x, lines %.0f to %.0f): mirrored below line %.0f\n", key, ty0, ty1, axis); } }
            const int px0 = (int)floorf(ov_x0 + (240.f - axis) * ov_sx);   /* (the buffer's x: up the touch screen) */
            if (!(regs[0x065] & 3)) { write_reg(0x065, 3, 0xf); write_reg(0x066, 0, 0xf); write_reg(0x067, 0x3ff03ffu, 0xf); }
            if ((int)(regs[0x066] & 0x3ff) < px0) write_reg(0x066, (regs[0x066] & ~0x3ffu) | ((uint32_t)px0 & 0x3ff), 0xf);
        }
    }
    if (count) {   /* a draw moved on its own (above), its viewport and scissor */
        extern float albw_overlay_draw_shift(uint32_t key, float x0, float x1, float y0, float y1, float *dx);
        float dxf = 0.f;
        const float dy = albw_overlay_draw_shift(key, tx0, tx1, ty0, ty1, &dxf);
        if (dy != 0.f || dxf != 0.f) {
            const int d = (int)lroundf(dy), e = (int)lroundf(dxf);
            int vx = (int)(ov_068 & 0x3ff), vy = (int)(ov_068 >> 16 & 0x3ff);
            if (vx & 0x200) vx -= 0x400; if (vy & 0x200) vy -= 0x400;
            write_reg(0x068, (ov_068 & ~0x03ff03ffu) | ((uint32_t)(vy + d) & 0x3ff) << 16 | ((uint32_t)(vx + e) & 0x3ff), 0xf);
            if ((regs[0x065] & 3) && !ov_in_mirror) {   /* (a bar's mirrored half: its scissor is the upper half's, moved already) */
                int a = (int)(regs[0x066] >> 16 & 0x3ff) + d, b = (int)(regs[0x067] >> 16 & 0x3ff) + d;
                int c = (int)(regs[0x066] & 0x3ff) + e, f = (int)(regs[0x067] & 0x3ff) + e;
                if (a < 0) a = 0; if (a > 0x3ff) a = 0x3ff; if (b < 0) b = 0; if (b > 0x3ff) b = 0x3ff;
                if (c < 0) c = 0; if (c > 0x3ff) c = 0x3ff; if (f < 0) f = 0; if (f > 0x3ff) f = 0x3ff;
                write_reg(0x066, (uint32_t)a << 16 | (uint32_t)c, 0xf);
                write_reg(0x067, (uint32_t)b << 16 | (uint32_t)f, 0xf);
            }
        }
    }
    return albw_overlay_hidden_texture(key, tx0, tx1, ty0, ty1, ov_menu_seen);
}
/* the replays leave out the touch screen's writes to its color and depth buffers' places, sizes and formats and their
   flushes (0x110, 0x111, 0x116 to 0x11F): the top screen's stay. Its depth and stencil access (0x112 to 0x115) are
   its own: left out, a draw kept the top screen's last one, and around a coin taken, the sparkle's turned the stocked
   item's depth test on against the course: the ring empty for half a second (2026-12-06, the user's clip at 9 s). */
/* The selection's corner marks round a box of the touch screen (touch-screen pixels: x0, x1 across, y0, y1 down), in the
   colors of the game's own (dark red, an orange rim), breathing as they do: the file select's touch-only buttons chosen
   on the controller (screen.cpp albw_overlay_focus_box). Placed as the touch screen's draws are (ov_x0, ov_sx...). */
static void overlay_focus_marks(const float b[4]) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    const float t = (float)((double)ts.tv_sec + ts.tv_nsec * 1e-9), pulse = 1.5f + 1.5f * sinf(t * 6.2832f * .9f);
    const float m = 3.f + pulse, L = 8.f, T = 2.6f, R = 1.f;   /* margin, arm length, thickness, rim (pixels) */
    const float x0 = b[0] - m, x1 = b[1] + m, y0 = b[2] - m, y1 = b[3] + m;
    for (int pass = 0; pass < 2; pass++) {   /* the rim (orange, a pixel wider), then the marks (dark red) */
        const float g = pass ? 0.f : R;
        const float c[4] = { pass ? .40f : .70f, pass ? .02f : .32f, 0.f, 1.f };
        const float arms[8][4] = {   /* each corner's two arms (x0, x1, y0, y1) */
            { x0 - g, x0 + L + g, y0 - g, y0 + T + g }, { x0 - g, x0 + T + g, y0 - g, y0 + L + g },
            { x1 - L - g, x1 + g, y0 - g, y0 + T + g }, { x1 - T - g, x1 + g, y0 - g, y0 + L + g },
            { x0 - g, x0 + L + g, y1 - T - g, y1 + g }, { x0 - g, x0 + T + g, y1 - L - g, y1 + g },
            { x1 - L - g, x1 + g, y1 - T - g, y1 + g }, { x1 - T - g, x1 + g, y1 - L - g, y1 + g } };
        for (int k = 0; k < 8; k++) {   /* touch pixels -> the touch screen's buffer (240 across = 240 - y, 320 along = 320 - x) -> placed */
            const float *a = arms[k];
            const float r[4] = { ov_x0 + (240.f - a[3]) * ov_sx, ov_y0 + (320.f - a[1]) * ov_sy,
                                 ov_x0 + (240.f - a[2]) * ov_sx, ov_y0 + (320.f - a[0]) * ov_sy };
            overlay_card(r, c);
        }
    }
}
/* The world map's course ring (screen.cpp albw_overlay_focus_ring: touch-screen pixels, its middle and radius): a ring in
   the colors of the game's selection marks (dark red, an orange rim), breathing, about the track's circle chosen on
   the controller. The touch screen's pixels placed as its draws are (ov_x0, ov_sx...), so it stays round. */
/* A ring a piece of the touch screen sits in where it was moved to (screen.cpp albw_overlay_slot_ring: the map's bell beside
   the touch screen): dark wood inside a gold ring with a dark edge, as the item slots' (touch-screen pixels: its middle and
   radius; place: the touch screen's in the buffer, as overlay_replay's) */
static void overlay_slot_ring(const float ring[3], const float place[4]) {
    enum { SEG = 48 };
    static float xy[SEG * 12];
    const float r[4] = { 0.f, ring[2] - 4.5f, ring[2], ring[2] + 1.5f };
    static const float col[3][4] = { { .27f, .15f, .06f, 1.f }, { .80f, .58f, .17f, 1.f }, { .40f, .24f, .07f, 1.f } };
    for (int l = 0; l < 3; l++) {
        int k = 0;
        for (int i = 0; i < SEG; i++) {
            const float a0 = 6.2831853f * (float)i / SEG, a1 = 6.2831853f * (float)(i + 1) / SEG;
            const float p[4][2] = { { ring[0] + r[l] * cosf(a0), ring[1] + r[l] * sinf(a0) }, { ring[0] + r[l + 1] * cosf(a0), ring[1] + r[l + 1] * sinf(a0) },
                                    { ring[0] + r[l + 1] * cosf(a1), ring[1] + r[l + 1] * sinf(a1) }, { ring[0] + r[l] * cosf(a1), ring[1] + r[l] * sinf(a1) } };
            static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
            for (int v = 0; v < 6; v++) {
                const float bx = place[0] + (240.f - p[tri[v]][1]) * place[2], by = place[1] + (320.f - p[tri[v]][0]) * place[3];
                xy[k++] = bx / 120.f - 1.f; xy[k++] = by / 200.f - 1.f;
            }
        }
        overlay_tris(xy, SEG * 6, col[l]);
    }
}
/* A card under a piece of the touch screen (screen.cpp albw_overlay_card: the title's prompt), its corners rounded and its
   edge soft (b: touch-screen pixels, x0, x1 across, y0, y1 down; place: the touch screen's in the buffer, as
   overlay_replay's, so it keeps its shape in the view): a fan from its middle to its rounded outline, then a band 3 pixels
   out from that, fading to nothing */
static void overlay_round_card(const float b[4], const float c[4], const float place[4]) {
    enum { ARC = 6, N = 4 * (ARC + 1) };
    static float px[2][N], py[2][N], xy[N * 12], col[N * 24];
    const float soft = 3.f;
    float rad = 6.f;
    if (rad > (b[1] - b[0]) * .5f) rad = (b[1] - b[0]) * .5f;
    if (rad > (b[3] - b[2]) * .5f) rad = (b[3] - b[2]) * .5f;
    if (!(rad > 0.f) || !(c[3] > 0.f)) return;
    const float cx[4] = { b[0] + rad, b[1] - rad, b[1] - rad, b[0] + rad }, cy[4] = { b[2] + rad, b[2] + rad, b[3] - rad, b[3] - rad };
    for (int k = 0; k < 4; k++)   /* the corners from the upper left round (y down: from the left, up, right, down) */
        for (int i = 0; i <= ARC; i++) {
            const float a = 3.1415927f * (1.f + .5f * (float)k + .5f * (float)i / ARC);
            for (int e = 0; e < 2; e++) {
                const float r = rad + (e ? soft : 0.f);
                px[e][k * (ARC + 1) + i] = cx[k] + r * cosf(a);
                py[e][k * (ARC + 1) + i] = cy[k] + r * sinf(a);
            }
        }
    /* touch pixels -> the touch screen's buffer (240 across = 240 - y, 320 along = 320 - x) -> placed -> clip */
#define CARD_XY(k, X, Y) (xy[2 * (k)] = (place[0] + (240.f - (Y)) * place[2]) / 120.f - 1.f, xy[2 * (k) + 1] = (place[1] + (320.f - (X)) * place[3]) / 200.f - 1.f)
    const float mx = (b[0] + b[1]) * .5f, my = (b[2] + b[3]) * .5f;
    int k = 0;
    for (int i = 0; i < N; i++) {
        const int j = (i + 1) % N;
        CARD_XY(k, mx, my); k++; CARD_XY(k, px[0][i], py[0][i]); k++; CARD_XY(k, px[0][j], py[0][j]); k++;
    }
    overlay_tris(xy, k, c);
    k = 0;
    for (int i = 0; i < N; i++) {
        const int j = (i + 1) % N;
        const int e[6] = { 0, 1, 1, 0, 1, 0 }, at[6] = { i, i, j, i, j, j };
        for (int v = 0; v < 6; v++) {
            CARD_XY(k, px[e[v]][at[v]], py[e[v]][at[v]]);
            col[4 * k] = c[0]; col[4 * k + 1] = c[1]; col[4 * k + 2] = c[2]; col[4 * k + 3] = e[v] ? 0.f : c[3];
            k++;
        }
    }
#undef CARD_XY
    overlay_tris_rgba(xy, k, col, 1);
}
static void overlay_focus_ring(const float ring[3]) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    const float t = (float)((double)ts.tv_sec + ts.tv_nsec * 1e-9), pulse = 1.2f + 1.2f * sinf(t * 6.2832f * .9f);
    enum { SEG = 40 };
    static float xy[SEG * 12];
    extern float albw_overlay_draw_shift(uint32_t key, float x0, float x1, float y0, float y1, float *dx);
    float ring_dx = 0.f;
    const float ring_dy = albw_overlay_draw_shift(0, ring[0], ring[0], ring[1], ring[1], &ring_dx);   /* (over the Close bar, moved) */
    for (int pass = 0; pass < 2; pass++) {   /* the rim (orange, a pixel wider each side), then the ring (dark red) */
        const float g = pass ? 0.f : 1.f, r0 = ring[2] + pulse - g, r1 = ring[2] + pulse + 3.f + g;
        const float c[4] = { pass ? .40f : .70f, pass ? .02f : .32f, 0.f, 1.f };
        int k = 0;
        for (int i = 0; i < SEG; i++) {
            const float a0 = 6.2831853f * (float)i / SEG, a1 = 6.2831853f * (float)(i + 1) / SEG;
            const float p[4][2] = { { ring[0] + r0 * cosf(a0), ring[1] + r0 * sinf(a0) }, { ring[0] + r1 * cosf(a0), ring[1] + r1 * sinf(a0) },
                                    { ring[0] + r1 * cosf(a1), ring[1] + r1 * sinf(a1) }, { ring[0] + r0 * cosf(a1), ring[1] + r0 * sinf(a1) } };
            static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
            for (int v = 0; v < 6; v++) {   /* touch pixels -> the touch screen's buffer -> placed -> clip */
                const float bx = ov_x0 + (240.f - p[tri[v]][1]) * ov_sx + ring_dx, by = ov_y0 + (320.f - p[tri[v]][0]) * ov_sy + ring_dy;
                xy[k++] = bx / 120.f - 1.f; xy[k++] = by / 200.f - 1.f;
            }
        }
        overlay_tris(xy, SEG * 6, c);
    }
}
static int target_reg(uint32_t id) { return id >= 0x110 && id <= 0x11F && (id < 0x112 || id > 0x115); }
/* A replayed draw's scissor: the game's (its lists' 0x065-0x067), within the touch screen's own 240 x 320 (and a few lines
   more below it where `below` says), placed as its draws are. The 3DS's touch screen ends at its edges: what the game
   draws beyond them never shows there. Replayed onto the top screen without that edge, it did: the Items screen's
   "Equip your items" strip below the touch screen's bottom, the wood frame's pieces left and right of it (2026-12-09,
   the user: "remove the background popups ... the down-arrow equip your something down-arrow"). */
static void overlay_scissor(uint32_t L065, uint32_t L066, uint32_t L067, int below) {
    int ax = 0, ay = 0, bx = 239, by = 319;
    const uint32_t mode = L065 & 3;
    if (mode == 1) {   /* (outside the rectangle: as the game set it, placed) */
        write_reg(0x065, L065, 0xf); write_reg(0x066, overlay_reg(0x066, L066), 0xf); write_reg(0x067, overlay_reg(0x067, L067), 0xf);
        return;
    }
    if (mode) {
        const int gx0 = (int)(L066 & 0x3ff), gy0 = (int)(L066 >> 16 & 0x3ff), gx1 = (int)(L067 & 0x3ff), gy1 = (int)(L067 >> 16 & 0x3ff);
        if (gx0 > ax) ax = gx0; if (gy0 > ay) ay = gy0; if (gx1 < bx) bx = gx1; if (gy1 < by) by = gy1;
    }
    ax -= below;   /* (the buffer's x runs up the touch screen: lines below its bottom are x below 0) */
    int px0 = (int)floorf(ov_x0 + (float)ax * ov_sx), py0 = (int)floorf(ov_y0 + (float)ay * ov_sy);
    int px1 = (int)ceilf(ov_x0 + (float)(bx + 1) * ov_sx) - 1, py1 = (int)ceilf(ov_y0 + (float)(by + 1) * ov_sy) - 1;
    if (px0 < 0) px0 = 0; if (py0 < 0) py0 = 0; if (px1 > 0x3ff) px1 = 0x3ff; if (py1 > 0x3ff) py1 = 0x3ff;
    if (px1 < px0) px1 = px0 - 1;
    write_reg(0x065, 3, 0xf);
    write_reg(0x066, (uint32_t)py0 << 16 | (uint32_t)(px0 & 0x3ff), 0xf);
    write_reg(0x067, (uint32_t)(py1 < 0 ? 0 : py1) << 16 | (uint32_t)(px1 < 0 ? 0 : px1 & 0x3ff), 0xf);
}
static void overlay_replay(void) {
    float place[4], dim, sx, sy;   /* where the touch screen goes in the top screen's buffer (x0, y0 across, along), scale */
    if (!albw_overlay_place(place, &dim)) return;
    SBuf saved = { 0 };
    pica_state_save(&saved);
    overlay_replaying = 1;
    ov_menu_seen = 0;
    extern void albw_overlay_frame_begin(void); extern void albw_overlay_frame_end(void);
    ov_report = !g_fi_replaying && !ov_right_eye;
    if (ov_report) albw_overlay_frame_begin();
    static const uint16_t fbr[5] = { 0x116, 0x117, 0x11C, 0x11D, 0x11E };
    for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
    extern int albw_vr_story(void);
    const int vr_story = albw_vr_story();   /* CAMERAS: the paintings' text alone, on the HUD panel (pica_vk.c): full viewport, its place in the draw's map */
    if (!vr_story) {   /* the game behind dimmed */
        const float all[4] = { 0.f, 0.f, 240.f, 400.f }, c[4] = { 0.f, 0.f, 0.f, dim };
        overlay_card_drawing = 1;
        overlay_card(all, c);
        extern int albw_overlay_slot_ring(float ring[3]);
        float ring[3];
        if (albw_overlay_slot_ring(ring)) overlay_slot_ring(ring, place);
        extern int albw_overlay_card(float box[4], float color[4]);
        float card[4], card_c[4];
        if (albw_overlay_card(card, card_c)) overlay_round_card(card, card_c, place);
        overlay_card_drawing = 0;
    }
    {   /* the card's shader and settings undone: the touch screen's lists set only what they change */
        SRd r = { saved.p, saved.n, 0, 0 };
        pica_state_load(&r);
        for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
    }
    sx = place[2]; sy = place[3];
    ov_sx = sx; ov_sy = sy; ov_x0 = place[0]; ov_y0 = place[1];
    /* its viewport and scissor as its lists set them; written, placed, at each draw */
    uint32_t L041 = 0x45e000, L043 = 0x464000, L068 = 0, L065 = regs[0x065], L066 = regs[0x066], L067 = regs[0x067];
    for (size_t i = 0; i < rec_ready_n; i++) {
        const RecWrite *w = &rec_ready[i];
        const uint32_t id = w->id, m = w->mask;
        if (target_reg(id)) continue;   /* the top screen's color and depth buffers stay (and no flushes) */
        const uint32_t M = (m & 1 ? 0xffu : 0) | (m & 2 ? 0xff00u : 0) | (m & 4 ? 0xff0000u : 0) | (m & 8 ? 0xff000000u : 0);
        if (id == 0x041) { L041 = (L041 & ~M) | (w->value & M); continue; }
        if (id == 0x043) { L043 = (L043 & ~M) | (w->value & M); continue; }
        if (id == 0x068) { L068 = (L068 & ~M) | (w->value & M); continue; }
        if (id == 0x065) { L065 = (L065 & ~M) | (w->value & M); continue; }
        if (id == 0x066) { L066 = (L066 & ~M) | (w->value & M); continue; }
        if (id == 0x067) { L067 = (L067 & ~M) | (w->value & M); continue; }
        if (id == 0x22E || id == 0x22F) {   /* (any write draws: write_reg) */
            static int tr = -1, told; if (tr < 0) tr = getenv("PWR_ALBW_OVTRACE") != NULL;
            if (tr && told < 12) { told++; fprintf(stderr, "ovtrace: draw vp %.1f x %.1f off %08x scissor %08x %08x %08x -> vp %.1f x %.1f off %08x (base %u, place %.1f %.1f %.3f %.3f)\n",
                                                f24(L041), f24(L043), L068, L065, L066, L067, f24(overlay_reg(0x041, L041)), f24(overlay_reg(0x043, L043)), overlay_reg(0x068, L068),
                                                rec_ready_base_rows, ov_x0, ov_y0, ov_sx, ov_sy); }
            write_reg(0x041, overlay_reg(0x041, L041), 0xf);
            write_reg(0x043, overlay_reg(0x043, L043), 0xf);
            write_reg(0x068, ov_068 = overlay_reg(0x068, L068), 0xf);
            overlay_scissor(L065, L066, L067, 0);
            if (vr_story) {
                extern float g_vr_ov_base[4];
                const float w2 = f24(regs[0x041]), h2 = f24(regs[0x043]); int x = (int)(regs[0x068] & 0x3ff), y = (int)(regs[0x068] >> 16 & 0x3ff);
                if (x & 0x200) x -= 0x400; if (y & 0x200) y -= 0x400;
                g_vr_ov_base[0] = w2 / 120.f; g_vr_ov_base[1] = h2 / 200.f; g_vr_ov_base[2] = ((float)x + w2) / 120.f - 1.f; g_vr_ov_base[3] = ((float)y + h2) / 200.f - 1.f;
                write_reg(0x041, 0x45e000, 0xf); write_reg(0x043, 0x469000, 0xf); write_reg(0x068, ov_068 = 0, 0xf); write_reg(0x065, 0, 0xf);
            }
            {   int ox = (int)(L068 & 0x3ff), oy = (int)(L068 >> 16 & 0x3ff);
                if (ox & 0x200) ox -= 0x400; if (oy & 0x200) oy -= 0x400;
                ov_vp[0] = f24(L041); ov_vp[1] = f24(L043); ov_vp[2] = (float)ox; ov_vp[3] = (float)oy; }
        }
        write_reg(id, w->value, m);
        if (ov_mirror_pending && (id == 0x22E || id == 0x22F)) {   /* the bar's lower half: its upper half mirrored */
            ov_mirror_pending = 0;
            const uint32_t s040 = regs[0x040], s065 = regs[0x065], s066 = regs[0x066], s067 = regs[0x067];
            const float vw = f24(regs[0x041]);
            int vx = (int)(regs[0x068] & 0x3ff); if (vx & 0x200) vx -= 0x400;
            const float xm = ov_x0 + (240.f - ov_mirror_axis) * ov_sx;   /* the mirror line in the buffer */
            if (vw > 0.f) {
                g_overlay_mirror = 1; g_overlay_mirror_mox = 2.f * (xm - (float)vx - vw) / vw;
                const float below = 2.f * ov_mirror_axis - ov_mirror_top;   /* (the bar's bottom, mirrored from its top) */
                int px0 = (int)floorf(ov_x0 + (240.f - below) * ov_sx), px1 = (int)ceilf(xm) - 1;
                if (px0 < 0) px0 = 0;
                /* (along the 400: as the upper half was cut, the game's scissor within the touch screen, moved with it:
                   cut at the touch screen's own edges instead, the lower half came out a pixel or two wider each side, a
                   second bar behind the first, 2026-12-10, the user's zelda4.png) */
                const int py0 = (int)(s066 >> 16 & 0x3ff), py1 = (int)(s067 >> 16 & 0x3ff);
                write_reg(0x040, s040 & ~3u, 0xf);   /* (no culling: the turn reverses the triangles' winding) */
                write_reg(0x065, 3, 0xf);
                write_reg(0x066, (uint32_t)py0 << 16 | ((uint32_t)px0 & 0x3ff), 0xf);
                write_reg(0x067, (uint32_t)py1 << 16 | ((uint32_t)(px1 < 0 ? 0 : px1) & 0x3ff), 0xf);
                ov_in_mirror = 1;
                write_reg(id, w->value, m);
                ov_in_mirror = 0; g_overlay_mirror = 0;
                write_reg(0x040, s040, 0xf); write_reg(0x065, s065, 0xf); write_reg(0x066, s066, 0xf); write_reg(0x067, s067, 0xf);
            }
        }
    }
    pica_sw_imm_flush();
    if (ov_report) albw_overlay_frame_end();
    ov_report = 0;
    {   float box[4], ring[3]; extern int albw_overlay_focus_box(float box[4]); extern int albw_overlay_focus_ring(float ring[3]);
        if (albw_overlay_focus_box(box)) { overlay_card_drawing = 1; overlay_focus_marks(box); overlay_card_drawing = 0; pica_sw_imm_flush(); }
        if (albw_overlay_focus_ring(ring)) { overlay_card_drawing = 1; overlay_focus_ring(ring); overlay_card_drawing = 0; pica_sw_imm_flush(); }
    }
    overlay_replaying = 0;
    SRd r = { saved.p, saved.n, 0, 0 };
    pica_state_load(&r);
    free(saved.p);
}
/* The course's HUD of the touch screen on the top screen (2026-12-06, the user: the item ring "re-drawn from the code" at the
   top's middle, the course's number at the bottom left, the medals at the bottom's middle, the lives at the bottom right,
   each as tall as the timer). The touch screen's own draws (its last frame's lists, as the menus' are run) go into the top
   screen, each group placed on its own: its viewport moved and scaled so the group's box lands where it goes, at its own
   shape in the view (the 2D's squeeze, albw_ui_scale). The groups, by each draw's box on the touch screen (clip units: x up,
   y from the right): its top bar (x above 0.6) the course's name (left), the medals (middle) and the lives (right), its
   backdrop across it left out; the stocked item's ring and what is in it (the middle, within x -0.8..0.6, y -0.5..0.5);
   the rest (the camera's arrows, the corner panel, the backdrop) left out. Placed by the timer (pica_top_hud_timer): as
   tall as it; the ring's top at its top, in the middle; the bottom row as far from the bottom as the timer is from the
   top, the name and the lives as far in from the sides as the timer. */
static void hud_run(int classify) {
    static const uint16_t fbr[5] = { 0x116, 0x117, 0x11C, 0x11D, 0x11E };
    uint32_t L11D = regs[0x11D];   /* (its lists' color buffer, for PWR_ALBW_HUDLOG=2) */
    for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
    uint32_t L041 = 0x45e000, L043 = 0x464000, L068 = 0, L065 = regs[0x065], L066 = regs[0x066], L067 = regs[0x067];
    hud_draw = -1;
    for (size_t i = 0; i < rec_ready_n; i++) {
        const RecWrite *w = &rec_ready[i];
        const uint32_t id = w->id, m = w->mask;
        if (id >= 0x230) { write_reg(id, w->value, m); continue; }   /* (no target, viewport, scissor or draw up there) */
        if (id == 0x11D) L11D = w->value;
        if (target_reg(id)) continue;
        const uint32_t M = (m & 1 ? 0xffu : 0) | (m & 2 ? 0xff00u : 0) | (m & 4 ? 0xff0000u : 0) | (m & 8 ? 0xff000000u : 0);
        if (id == 0x041) { L041 = (L041 & ~M) | (w->value & M); continue; }
        if (id == 0x043) { L043 = (L043 & ~M) | (w->value & M); continue; }
        if (id == 0x068) { L068 = (L068 & ~M) | (w->value & M); continue; }
        if (id == 0x065) { L065 = (L065 & ~M) | (w->value & M); continue; }
        if (id == 0x066) { L066 = (L066 & ~M) | (w->value & M); continue; }
        if (id == 0x067) { L067 = (L067 & ~M) | (w->value & M); continue; }
        if (id == 0x22E || id == 0x22F) {
            hud_draw++;
            if (classify && hud_draw < HUD_MAX_DRAWS) { hud_tex[hud_draw] = regs[0x085]; hud_cb[hud_draw] = L11D; hud_dim[hud_draw] = regs[0x082]; hud_fmt[hud_draw] = regs[0x08E] & 15; hud_key[hud_draw] = tex_key(); }
            /* (a draw in no group is not started: nothing of it shaded) */
            if (!classify && (hud_draw >= HUD_MAX_DRAWS || hud_group[hud_draw] == HUD_NONE)) continue;
            if (!classify) {   /* its group's place */
                const float *t = hud_place[(int)hud_group[hud_draw]];
                ov_sx = t[0]; ov_sy = t[1]; ov_x0 = t[2]; ov_y0 = t[3];
            }
            write_reg(0x041, overlay_reg(0x041, L041), 0xf);
            write_reg(0x043, overlay_reg(0x043, L043), 0xf);
            write_reg(0x068, overlay_reg(0x068, L068), 0xf);
            write_reg(0x065, L065, 0xf);
            write_reg(0x066, overlay_reg(0x066, L066), 0xf);
            write_reg(0x067, overlay_reg(0x067, L067), 0xf);
            /* (its depth test and writes as its lists set them, against a depth buffer cleared first: hud_depth_reset) */
            static int no_depth = -1; if (no_depth < 0) no_depth = getenv("PWR_ALBW_HUD_NO_DEPTH") != NULL;   /* (=1: off, the old way; a test) */
            if (!classify && no_depth) write_reg(0x107, regs[0x107] & ~0x1001u, 0xf);
        }
        write_reg(id, w->value, m);
    }
    pica_sw_imm_flush();
}
static int hud_replay(void) {
    extern int albw_hud_reference(float box[4]);
    extern void albw_ui_scale(float *sx, float *sy);
    float tb[4];
    static float saved_tb[4]; static int saved_ok;   /* (frame interpolation's pictures: the game's frame's timer) */
    if (g_fi_replaying) { if (!saved_ok) return 0; memcpy(tb, saved_tb, sizeof tb); }
    else if (!albw_hud_reference(tb)) { saved_ok = 0; return 0; }   /* (Super Mario 3D Land's: its timer, pica_top_hud_timer) */
    else { memcpy(saved_tb, tb, sizeof tb); saved_ok = 1; }
    SBuf saved = { 0 };
    pica_state_save(&saved);
    overlay_replaying = 1;
    ov_sx = ov_sy = 1.f; ov_x0 = ov_y0 = 0.f;
    /* the looking pass once for each of the touch screen's frames (not again for frame interpolation's pictures of it:
       twice for each of those it took 0.4-0.7 ms of the GX thread's time a picture, and some came late) */
    static unsigned looked_gen = ~0u; static int looked_n;
    const int look = looked_gen != rec_ready_gen;
    if (look) {
        memset(hud_boxed, 0, sizeof hud_boxed);
        hud_classify = 1; hud_run(1); hud_classify = 0;
        looked_n = hud_draw + 1 < HUD_MAX_DRAWS ? hud_draw + 1 : HUD_MAX_DRAWS;
        looked_gen = rec_ready_gen;
    }
    const int n = looked_n;
    float gb[HUD_GROUPS][4];
    for (int g = 0; g < HUD_GROUPS; g++) { gb[g][0] = gb[g][2] = 1e9f; gb[g][1] = gb[g][3] = -1e9f; }
    for (int i = 0; i < n; i++) {
        const float *b = hud_box[i];
        int g = HUD_NONE;
        if (hud_boxed[i]) {   /* (the game's groups: screen.cpp) */
            extern int albw_hud_group(uint32_t key, const float box[4]);
            const int whole = b[0] <= -.97f && b[1] >= .97f && b[2] <= -.97f && b[3] >= .97f;
            g = whole ? HUD_NONE : albw_hud_group(hud_key[i], b);
            if (g < 0 || g >= HUD_GROUPS) g = HUD_NONE;
        }
        hud_group[i] = (signed char)g;
        if (g != HUD_NONE) {
            if (b[0] < gb[g][0]) gb[g][0] = b[0]; if (b[1] > gb[g][1]) gb[g][1] = b[1];
            if (b[2] < gb[g][2]) gb[g][2] = b[2]; if (b[3] > gb[g][3]) gb[g][3] = b[3];
        }
    }
    for (int i = n; i < HUD_MAX_DRAWS; i++) hud_group[i] = HUD_NONE;
    {   /* PWR_ALBW_HUDLOG=2: each touch-screen frame whose ring group differs from the one before, with every draw's box,
           texture and color buffer; =3: the draws with a VRAM texture every frame (tests) */
        static int hl = -1; if (hl < 0) { const char *e = getenv("PWR_ALBW_HUDLOG"); hl = e && atoi(e) == 2; }
        static char last[HUD_MAX_DRAWS + 1]; static int nlogs;
        static int hl3 = -1; if (hl3 < 0) { const char *e = getenv("PWR_ALBW_HUDLOG"); hl3 = e && atoi(e) == 3; }
        if (hl3 && look) {   /* PWR_ALBW_HUDLOG=3: the draws with a VRAM texture (the stocked item's quad), every touch frame */
            for (int i = 0; i < n; i++) if ((hud_tex[i] << 3) >= 0x18000000u && (hud_tex[i] << 3) < 0x18600000u)
                fprintf(stderr, "hud item: touch frame %u draw %d %s x %.3f..%.3f y %.3f..%.3f tex %08x dim %08x fmt %u\n", rec_ready_gen, i, hud_boxed[i] ? "box" : "no box",
                        hud_box[i][0], hud_box[i][1], hud_box[i][2], hud_box[i][3], hud_tex[i] << 3, hud_dim[i], hud_fmt[i]);
        }
        if (hl && look && nlogs < 200) {
            char cur[HUD_MAX_DRAWS + 1]; int k = 0;
            for (int i = 0; i < n; i++) cur[k++] = hud_group[i] == HUD_RING ? 'R' : hud_boxed[i] ? '.' : 'u';
            cur[k] = 0;
            if (strcmp(cur, last)) {
                nlogs++;
                fprintf(stderr, "hud frame %u: %s\n", rec_ready_gen, cur);
                for (int i = 0; i < n; i++) {
                    const float *b = hud_box[i];
                    if (!hud_boxed[i]) { fprintf(stderr, "  draw %d: no box (a vertex at w <= 0, or none), tex %08x cb %08x\n", i, hud_tex[i] << 3, hud_cb[i] << 3); continue; }
                    fprintf(stderr, "  draw %d: x %.3f..%.3f y %.3f..%.3f tex %08x cb %08x -> %s\n", i, b[0], b[1], b[2], b[3], hud_tex[i] << 3, hud_cb[i] << 3, hud_group[i] == HUD_RING ? "ring" : hud_group[i] == HUD_NONE ? "none" : "other");
                }
                strcpy(last, cur);
            }
        }
    }
    {   /* each group's place: its scale (across the 240, along the 400) and offset (top-screen buffer pixels) */
        float ux = 1.f, uy = 1.f; albw_ui_scale(&ux, &uy);
        const float h = tb[1] - tb[0];
        for (int g = 0; g < HUD_GROUPS; g++) {
            hud_place[g][0] = 0.f;
            const float *s = gb[g];
            if (!(s[1] > s[0]) || !(s[3] > s[2]) || !(h > 0.f)) continue;
            float sx = h / (s[1] - s[0]);
            { extern float albw_hud_group_scale(int group); const float fs = albw_hud_group_scale(g); if (fs > 0.f) sx = fs; }   /* (a scale of its own) */
            const float sy = sx * uy / ux, hg = (s[1] - s[0]) * sx;
            const float wy = (s[3] - s[2]) * 160.f * sy / 200.f;   /* its width in the top screen's clip units */
            float dx0 = -tb[1], dy0 = -wy * .5f;   /* its bottom edge (clip x) and its right edge (clip y: from the right) */
            { extern void albw_hud_anchor(int group, const float ref[4], float h, float wy, float *dx0, float *dy0);
              albw_hud_anchor(g, tb, hg, wy, &dx0, &dy0); }
            hud_place[g][0] = sx; hud_place[g][1] = sy;
            hud_place[g][2] = (dx0 + 1.f) * 120.f - (s[0] + 1.f) * 120.f * sx;
            hud_place[g][3] = (dy0 + 1.f) * 200.f - (s[2] + 1.f) * 160.f * sy;
        }
        for (int i = 0; i < n; i++) if (hud_group[i] != HUD_NONE && !(hud_place[(int)hud_group[i]][0] > 0.f)) hud_group[i] = HUD_NONE;
        static int told = -1; if (told < 0) told = getenv("PWR_ALBW_HUDLOG") != NULL ? 0 : 99;   /* PWR_ALBW_HUDLOG=1 (a test) */
        static int every = -1; if (every < 0) { const char *e = getenv("PWR_ALBW_HUDLOG"); every = e && atoi(e) == 4; }   /* =4: each touch frame */
        if (told < 8 || (every && look)) {
            told++;
            fprintf(stderr, "hud: timer x %.3f..%.3f y %.3f..%.3f; %d draws;", tb[0], tb[1], tb[2], tb[3], n);
            static const char *const name[HUD_GROUPS] = { "ring", "name", "medals", "lives" };
            for (int g = 0; g < HUD_GROUPS; g++) fprintf(stderr, " %s x %.2f..%.2f y %.2f..%.2f scale %.3f %.3f at %.1f %.1f;", name[g], gb[g][0], gb[g][1], gb[g][2], gb[g][3],
                                                       hud_place[g][0], hud_place[g][1], hud_place[g][2], hud_place[g][3]);
            fputc('\n', stderr);
        }
    }
    if (look) {   /* the state the looking pass left undone, then the groups drawn */
        SRd r = { saved.p, saved.n, 0, 0 };
        pica_state_load(&r);
    }
    {   /* the depth cleared under them first (hud_depth_reset), then the state as the game left it */
        static int no_depth = -1; if (no_depth < 0) no_depth = getenv("PWR_ALBW_HUD_NO_DEPTH") != NULL;
        if (!no_depth) {
            static const uint16_t fbr[5] = { 0x116, 0x117, 0x11C, 0x11D, 0x11E };
            for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
            overlay_card_drawing = 1; hud_depth_reset(); overlay_card_drawing = 0;
            pica_sw_imm_flush();
            SRd r = { saved.p, saved.n, 0, 0 };
            pica_state_load(&r);
        }
    }
    hud_placing = 1; hud_run(0); hud_placing = 0;
    overlay_replaying = 0;
    SRd r = { saved.p, saved.n, 0, 0 };
    pica_state_load(&r);
    free(saved.p);
    return 1;
}
/* stereoscopic 3D: the next thing drawn from the touch screen goes into the right eye's buffers, or the left one's again */
static void overlay_eye_right(int on) {
    static uint32_t keep[5];
    if (on) { memcpy(keep, top_fb, sizeof keep); memcpy(top_fb, top_fb_r, sizeof keep); } else memcpy(top_fb, keep, sizeof keep);
    ov_right_eye = on;
}
/* the draws now are the right eye's, shown, and the left one had the touch screen's menu or HUD this frame */
static int right_eye_wants(int shown) {
    extern int video_stereo(void);
    return !left_eye_next && right_eye_next && top_fb_r_ok && shown && video_stereo();
}
static void overlay_under_dim(int indexed) {
    static int off = -1; if (off < 0) off = getenv("PWR_ALBW_NO_UNDER_DIM") != NULL;   /* (=1: the menu after the frame, as before; a test) */
    static int lg = -1; if (lg < 0) lg = getenv("PWR_ALBW_UNDERLOG") != NULL;   /* (=1: each time it is asked, a test) */
    if (off || !top_fb_ok || !rec_ready_n || !rec_ready_draws) return;
    extern int pica_top_dim_draw(int indexed);
    const int dim = pica_top_dim_draw(indexed);
    if (lg && dim) { static unsigned n; if (n++ < 5000) fprintf(stderr, "under: dim, fi %d, left eye's %d, menu %d/%d\n", g_fi_replaying, left_eye_next, fi_frame_menu(), albw_overlay_wanted()); }
    /* (the game's frame: its left eye's, as after it, pica_overlay_transfer; a picture between: as the game's frame had it) */
    extern int albw_touch_dimmed(void);   /* (the game dims its touch screen too: else the menu stays bright, after the frame) */
    const int right = !g_fi_replaying && right_eye_wants(overlay_shown_left);
    if (!dim || !(g_fi_replaying ? fi_frame_menu() : right || (left_eye_next && albw_overlay_wanted())) || !albw_touch_dimmed()) return;
    static int told; if (!told) { told = 1; fprintf(stderr, "pica: the touch screen's menu drawn under the top screen's dim\n"); }
    ov_under = 1; ov_under_done[g_fi_replaying ? 1 : 0] = 1;
    if (right) overlay_eye_right(1);
    overlay_replay();   /* (the state saved and put back: this draw goes on as it was) */
    if (right) overlay_eye_right(0);
    ov_under = 0;
}
/* gsp.c: a DisplayTransfer from the color buffer at in (in_dim, out_dim: height << 16 | width), before it runs: a top
   screen's (240 x 400 out) or the touch screen's (240 x 320 out, its input the buffer's last 320 lines) */
void pica_overlay_transfer(uint32_t in, uint32_t in_dim, uint32_t out_dim) {
    const uint32_t w = out_dim & 0xffff, h = out_dim >> 16;
    if ((in_dim & 0xffff) != 240 || w != 240 || (h != 400 && h != 320)) return;
    pthread_mutex_lock(&P);
    tex_keys_n = 0;
    { static int lg = -1; if (lg < 0) lg = getenv("PWR_ALBW_UNDERLOG") != NULL; static unsigned n;   /* (PWR_ALBW_UNDERLOG=1, a test) */
      if (lg && h == 400 && n++ < 5000) fprintf(stderr, "under: transfer, picture between %d, drawn under %d, menu %d\n", g_fi_replaying, ov_under_done[g_fi_replaying ? 1 : 0],
                                               g_fi_replaying ? fi_frame_menu() : albw_overlay_wanted()); }
    if (g_fi_replaying) {   /* frame interpolation's picture: the menu drawn into it too, nothing else changed */
        const uint32_t cb = fi_remap_va(pa_to_va((top_fb[3] & 0x0fffffffu) << 3));
        if (h == 400 && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && fi_frame_menu()) {   /* (as the game's frame had it) */
            if (!ov_under_done[1]) overlay_replay();   /* (drawn already, under the top screen's dim) */
            if (pica_vk_enabled()) pica_vk_flush();
        } else if (h == 400 && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && fi_frame_hud()) {   /* the course's HUD too */
            if (hud_replay() && pica_vk_enabled()) pica_vk_flush();
        }
        if (h == 400) { extern void pica_top_dim_reset(int picture); ov_under_done[1] = 0; pica_top_dim_reset(1); }
        pthread_mutex_unlock(&P);
        return;
    }
    if (h == 400) {   /* a top screen (an eye): the touch screen's last frame drawn into the left eye's, then its next kept */
        const uint32_t cb = pa_to_va((top_fb[3] & 0x0fffffffu) << 3);
        const int left_eye = g_pica_top_eye == 0;
        int shown = 0;
        int hud = 0;
        if (left_eye && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && albw_overlay_wanted()) {
            if (!ov_under_done[0]) overlay_replay();   /* (drawn already, under the top screen's dim) */
            if (pica_vk_enabled()) pica_vk_flush();
            shown = 1;
        } else if (left_eye && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && albw_course_hud_on_top()) {
            hud = hud_replay();   /* (the course's HUD from the touch screen: only with the top's own HUD shown) */
            if (hud && pica_vk_enabled()) pica_vk_flush();
        }
        if (left_eye) { albw_overlay_menu_set(shown); hud_shown = hud; }
        if (!left_eye && right_eye_wants(overlay_shown_left || hud_shown) && in == pa_to_va((top_fb_r[3] & 0x0fffffffu) << 3) && rec_ready_n && rec_ready_draws) {
            /* stereoscopic 3D: the right eye gets what the left one got this frame, into its own buffers */
            overlay_eye_right(1);
            if (!overlay_shown_left) hud_replay();
            else if (!ov_under_done[0]) overlay_replay();   /* (drawn already, under the top screen's dim) */
            overlay_eye_right(0);
            if (pica_vk_enabled()) pica_vk_flush();
            static int told; if (!told++) fprintf(stderr, "pica: stereoscopic 3D: the touch screen's menus and HUD drawn into the right eye too\n");
        }
        if (left_eye) overlay_shown_left = shown;
        right_eye_next = left_eye; if (left_eye) top_fb_r_ok = 0;   /* (the right eye's draws come next, if any) */
        ov_under_done[0] = 0;
        fade_shown = fade_now; fade_now = 0.f;
        { extern void pica_top_dim_reset(int picture); pica_top_dim_reset(0); }
        left_eye_next = 0; after_right = !left_eye && !eyes_by_touch();
        rec_on = 1; rec_n = 0; rec_draws = 0;   /* the touch screen's writes come next (after the right eye's, if any) */
        touch_used = 0;
        sig_cur_n = sig_covered = 0;
    } else {   /* the touch screen: its writes since the last top transfer are its frame */
        if (rec_on && rec_draws) {
            RecWrite *t = rec_ready; size_t tc = rec_ready_cap;
            rec_ready = rec_cur; rec_ready_cap = rec_cap; rec_ready_n = rec_n; rec_ready_draws = rec_draws; rec_ready_gen++;
            touch_area ^= 1; touch_used = 0;   /* (its copies stay with it: the next frame copies into the other area) */
            rec_cur = t; rec_cap = tc;
            rec_ready_base_rows = top_fb_ok ? (in - pa_to_va((top_fb[3] & 0x0fffffffu) << 3)) / (240u * 4u) : 80u;
            if (rec_ready_base_rows > 400) rec_ready_base_rows = 80;
            /* its textures' keys: logged when they change (PWR_ALBW_OVSIG), handed to screen.cpp */
            static int log = -1; if (log < 0) log = getenv("PWR_ALBW_OVSIG") != NULL;
            int same = sig_cur_n == sig_ready_n;
            for (int i = 0; same && i < sig_cur_n; i++) { int f = 0; for (int j = 0; j < sig_ready_n; j++) f |= sig_cur[i] == sig_ready[j]; same = f; }
            if (log && !same) {
                fprintf(stderr, "ovsig: %d draws, %d textures:", rec_draws, sig_cur_n);
                for (int i = 0; i < sig_cur_n; i++) fprintf(stderr, " %08x", sig_cur[i]);
                fprintf(stderr, "\n");
                /* (the color buffers its writes set, and the one it is sent out from) */
                uint32_t cbs[8]; int ncb = 0;
                for (size_t i = 0; i < rec_ready_n; i++) if (rec_ready[i].id == 0x11D) {
                    int f = 0; for (int j = 0; j < ncb; j++) f |= cbs[j] == rec_ready[i].value;
                    if (!f && ncb < 8) cbs[ncb++] = rec_ready[i].value;
                }
                fprintf(stderr, "ovsig: sent from %08x (pa %08x), top %08x; its color buffers:", in, 0, top_fb[3]);
                for (int j = 0; j < ncb; j++) fprintf(stderr, " %08x", cbs[j]);
                fprintf(stderr, "\n");
            }
            memcpy(sig_ready, sig_cur, sizeof sig_cur); sig_ready_n = sig_cur_n;
            albw_overlay_textures(sig_ready, sig_ready_n, sig_covered);
        }
        sig_cur_n = sig_covered = 0;
        rec_on = 0; rec_n = 0; rec_draws = 0;
        if (g_pica_eye_log && !after_right && left_eye_next) fprintf(stderr, "eyes: the touch screen's picture after a draw taken for a new frame's\n");
        left_eye_next = 1; after_right = 0;
    }
    pthread_mutex_unlock(&P);
}
int pica_touch_viewport(void) { return f24(regs[0x041]) == 120.f && f24(regs[0x043]) == 160.f; }   /* (frame_interp.c) */
/* a draw right after the right eye was sent out: one into the whole top screen begins a new frame, without the touch
   screen's (the game behind). What was kept since is no touch screen's, and the HUD's frame (pica_sw.c) ends here. */
static void top_frame_begins(void) {
    if (f24(regs[0x041]) != 120.f || f24(regs[0x043]) != 200.f || (regs[0x11E] & 0x7ff) != 240 || ((regs[0x11E] >> 12) & 0x3ff) + 1 != 400) return;
    after_right = 0; left_eye_next = 1;
    rec_on = 0; rec_n = 0; rec_draws = 0; sig_cur_n = sig_covered = 0;
    { extern unsigned g_pica_ui_frame; g_pica_ui_frame++; }
    if (!g_frames_no_touch++) fprintf(stderr, "pica: the game leaves its touch screen out of a frame when it falls behind (its menus stay from the frame before)\n");
}

/* The touch screen's draws replayed a frame later (overlay_replay, hud_replay) read their vertices from copies taken as
   its lists were recorded: the game writes its next frame's into the same buffers meanwhile (the stocked item's quad,
   which bounces after a coin is taken, came out collapsed to a sliver in some frames, 2026-12-06). Each draw's recorded
   writes point the buffer registers at the copy around it and put them back after. Two areas after frame
   interpolation's copies (FI_VTX_PA): the frame being recorded and the one kept (rec_ready). */
#define TOUCH_VTX_PA   (FI_VTX_PA + 3u * FI_VTX_AREA)
#define TOUCH_VTX_AREA 0x20000u
static void rec_draw(uint32_t id, uint32_t value, uint32_t mask) {
    extern int pica_buffers_copy(int indexed, uint32_t at_pa, uint32_t room, uint32_t *used, uint32_t loff[12], uint32_t *ioff);
    uint32_t loff[12], ioff, used;
    const uint32_t at = TOUCH_VTX_PA + (uint32_t)touch_area * TOUCH_VTX_AREA + touch_used;
    static int off_ = -1; if (off_ < 0) off_ = getenv("PWR_ALBW_NO_TOUCH_COPY") != NULL;
    if (off_ || touch_used >= TOUCH_VTX_AREA || !pica_buffers_copy(id == 0x22F, at, TOUCH_VTX_AREA - touch_used, &used, loff, &ioff)) {
        rec_push(id, value, mask);
        return;
    }
    touch_used += used;
    const uint32_t b200 = regs[0x200], b227 = regs[0x227];
    rec_push(0x200, (b200 & ~0x1fffffffu) | (at >> 3), 0xf);
    if (id == 0x22F) rec_push(0x227, (b227 & 0xf0000000u) | ioff, 0xf);
    for (int l = 0; l < 12; l++) if (loff[l] != (regs[0x203 + 3 * l] & 0x0fffffffu)) rec_push(0x203 + 3 * l, (regs[0x203 + 3 * l] & 0xf0000000u) | loff[l], 0xf);
    rec_push(id, value, mask);
    rec_push(0x200, b200, 0xf);
    if (id == 0x22F) rec_push(0x227, b227, 0xf);
    for (int l = 0; l < 12; l++) rec_push(0x203 + 3 * l, regs[0x203 + 3 * l], 0xf);
}
static void pica_overlay_rec(uint32_t id, uint32_t value, uint32_t mask) {
    /* (write_reg and pica_run_buf ask first: rec_on, and neither replay) */
    if (RARE(id == 0x22E || id == 0x22F)) { rec_draw(id, value, mask); return; }
    if (id < 0x238 || id > 0x23D) rec_push(id, value, mask);   /* (jumps are followed: their targets' writes come in order) */
}


/* PWR_ALBW_NEIGHBOUR_TINT=1 (diagnostic H22): the colour the draw's area is tinted, rgb and w = 1, or w = 0 for no tint (called before the draw's uniforms are made) */
void pica_neighbour_tint(float t[4]) {
    extern int albw_neighbour_tint(uint32_t va, float out[4]);
    static int on = -1; t[0] = t[1] = t[2] = t[3] = 0.f;
    if (on < 0) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_TINT"); on = e && *e == '1'; }
    if (!on) return;
    if (vl_red) { t[0] = 1.f; t[1] = t[2] = 0.f; t[3] = 1.f; return; }   /* (VRAMLOG: a game draw reading a slot's VRAM) */
    uint32_t va = nb_find();
    static const uint16_t treg[3] = { 0x085, 0x095, 0x09D };
    for (int u = 0; u < 3 && !va; u++) if (regs[0x080] >> u & 1) { extern int albw_neighbour_draw(uint32_t); const uint32_t a = pa_to_va(regs[treg[u]] << 3); if (a && albw_neighbour_draw(a)) va = a; }
    if (va) albw_neighbour_tint(va, t);
}

/* PWR_ALBW_NEIGHBOUR_CHECK=1 (diagnostic H22): a draw of the block, sampled (albw/neighbours.cpp decides which): the vertices through the game's vertex shader
   (clip x y z w; the viewport's NDC x/w y/w) and attribute 0 as fetched (object space, before the shader's scale), the sources of its buffers. */
extern int pica_check_shade(const uint32_t *index, uint32_t count, float ndc[6], float obj[6], uint32_t *bad_w, uint32_t *far_ndc);   /* pica_sw.c */
static const char *nb_src(uint32_t a) {
    return !a ? "none" : a >= 0x18800000u && a < 0x1C000000u ? "block" : a >= 0x1F000000u && a < 0x1F600000u ? "VRAM" : a >= 0x14000000u && a < 0x18000000u ? "game linear heap" : "other";
}
void pica_neighbour_check(const uint32_t *index, uint32_t count) {
    extern int albw_neighbour_check_due(uint32_t va);
    extern void albw_neighbour_check_report(uint32_t va, uint32_t count, const float ndc[6], const float obj[6], uint32_t bad_w, uint32_t far_ndc, const char *srcs);
    static int on = -1; if (on < 0) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_CHECK"); on = e && *e == '1'; }
    if (!on || !count) return;
    const uint32_t va = nb_find();
    if (!va) return;
    char srcs[200]; size_t k = 0; srcs[0] = 0;
    for (int l = 0; l < 12 && k + 40 < sizeof srcs; l++) {
        const uint32_t off = regs[0x203 + 3 * l];
        if (!(regs[0x205 + 3 * l] >> 16 & 0xff) && !off) continue;
        const uint32_t a = pa_to_va(((regs[0x200] & 0x1fffffffu) << 3) + off);
        k += (size_t)snprintf(srcs + k, sizeof srcs - k, "%sv%d:%s", k ? " " : "", l, nb_src(a));
    }
    const uint32_t ia = pa_to_va(((regs[0x200] & 0x1fffffffu) << 3) + (regs[0x227] & 0x0fffffffu));
    if (k + 40 < sizeof srcs) k += (size_t)snprintf(srcs + k, sizeof srcs - k, " idx:%s", nb_src(ia));
    if (k + 60 < sizeof srcs) k += (size_t)snprintf(srcs + k, sizeof srcs - k, "[%08x base %08x off %08x]", ia, (regs[0x200] & 0x1fffffffu) << 3, regs[0x227]);
    static const uint16_t treg[3] = { 0x085, 0x095, 0x09D };
    for (int u = 0; u < 3 && k + 40 < sizeof srcs; u++) if (regs[0x080] >> u & 1) k += (size_t)snprintf(srcs + k, sizeof srcs - k, " tex%d:%s", u, nb_src(pa_to_va(regs[treg[u]] << 3)));
    if (!albw_neighbour_check_due(va)) return;
    float ndc[6], obj[6]; uint32_t bad_w = 0, far_ndc = 0;
    if (!pica_check_shade(index, count, ndc, obj, &bad_w, &far_ndc)) return;
    albw_neighbour_check_report(va, count, ndc, obj, bad_w, far_ndc, srcs);
}
