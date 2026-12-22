// H53: PWR_ALBW_CAPTURE=1 ("capture this frame", off unless set; with it off nothing here runs and the game is as the base).
// The owner presses a button while a hole is on the screen. The next 3 game frames (the frame hook's count F+1..F+3) are then written into
// <PWR_ALBW_CAPTURE_DIR, default "capture">\<n>\ (relative to the working folder):
//   - the log line "CAPTURE n frame F" for each (and "CAPTURE n: ..." for the trigger and each eye picture),
//   - frame_<F>.txt: the head pose (centre of the eyes, rotation, pitch/yaw/roll), the culling tangents, every culling call of the frame (tangents, the planes, Link's
//     place against them, the planes the game kept from its last call), the world camera, Link's place, the neighbour slots, the NB cache's state, and each list-drawn
//     model's visible-index ranges (W lines) and every other model the game drew (D lines: actors, bushes, floor tiles: a model with no line was culled or not made;
//     the game's visible-set pass itself is not hooked: its result is what is drawn), (the game's sub-mesh draw 0x170558, as PWR_ALBW_DRAWDUMP_WHO logs them: gx_trace.cpp WhoCall, H34),
//   - draws_<F>.txt, tables.txt, lists_<F>.txt: the draw dump of that frame (pica_sw.c pica_drawdump; lists: draws per place, the game's own area = VRAM, each slot),
//   - eye_<n>_<k>_L.png / _R.png: both eyes' pictures at the render size of the next 3 presents after the first captured game frame begins (video.c eye_shot_rec;
//     the present can be a frame behind the game: each picture's line says the game frame at that present).
// Triggers: the left stick's click, L3 (a pad; INPUT1: while PWR_ALBW_CAPTURE=1 it takes precedence over its ZR touch binding, the touch stays on the C key; R3 no longer captures) and F9 on the window (video.c); a test: PWR_ALBW_CAPTURE_AT=<frame>,<frame>,
// the frame hook's counts at which the "button" is pressed. A press during a capture is logged and ignored.
// Outside the 3 frames: one flag test per game frame and one per presented frame; the sub-mesh draw hook (a call hook) returns at its first test.
#include "albw.h"
#include "cpu.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

extern "C" {
uint32_t k_region_state(uint32_t addr);
unsigned albw_neighbour_frame(void);
void albw_draw_list_state(uint32_t* offered, uint32_t* cap, unsigned long long* drops);   /* neighbours.cpp (H56c) */
int albw_neighbour_slot_info(uint32_t va, char* name, size_t n);
int albw_neighbour_slot_text(int i, char* out, size_t n);
unsigned albw_neighbour_area_change_frame(void);
unsigned albw_world_camera(float out[6]);
void pica_drawdump_arm(unsigned lo, unsigned hi, const char* dir);
void pica_drawdump_end(void);
void pica_vk_nbc_state(unsigned* mode, unsigned* entries, double* mb, unsigned* chunks, unsigned* cap_chunks, unsigned long long* drops, unsigned long long* hits, unsigned long long* made);
int albw_vr2_head_pose(float pos[3], float rot[9], unsigned* id, float* ipd, float* cant_deg);
int albw_vr2_view_tilt(float* e, float* e0);
}

namespace fs = std::filesystem;
namespace {
bool g_on;
std::atomic<bool> g_pending{false};
unsigned g_count, g_at[64], g_nat;
// the capture in progress (game thread)
int g_left;              // game frames still to write
unsigned g_n, g_k, g_lo, g_hi, g_end;
std::string g_dir;
std::FILE* g_file;       // the current frame's file
unsigned g_who_calls, g_who_listed, g_who_fell;
// the eye pictures (presenter thread)
std::atomic<int> g_eye_left{0};
std::atomic<unsigned> g_eye_from{0}, g_eye_n{0};
char g_eye_dir[1024];

float Fl(uint32_t w) { float f; std::memcpy(&f, &w, 4); return f; }

void CloseFile() {
    if (!g_file) return;
    std::fprintf(g_file, "who-total: %u sub-mesh draws, %u list-drawn, %u fell back to table entry 0\n", g_who_calls, g_who_listed, g_who_fell);
    { uint32_t off = 0, cap = 0; unsigned long long dr = 0; albw_draw_list_state(&off, &cap, &dr); std::fprintf(g_file, "draw-list: items offered %u (capacity %u), drops so far %llu\n", off, cap, dr); }
    std::fclose(g_file); g_file = nullptr;
}

bool LinkPlace(float lk[3]) {
    if (!k_region_state(0x70FB60)) return false;
    const uint32_t pd = rd32(0x70FB60);
    if (pd < 0x00100000u || !k_region_state(pd + 0x14)) return false;
    const uint32_t l = rd32(pd + 0x10);
    if (l < 0x00100000u || !k_region_state(l + 0x3D0 + 12)) return false;
    for (int i = 0; i < 3; i++) lk[i] = Fl(rd32(l + 0x3D0 + 4 * i));
    return true;
}

void WriteHeader(std::FILE* f, unsigned frame) {
    std::fprintf(f, "CAPTURE %u frame %u (capture frame %u of 3; triggered at frame %u; area change frame %d)\n", g_n, frame, g_k, g_lo - 1, albw_neighbour_area_change_frame() == ~0u ? -1 : static_cast<int>(albw_neighbour_area_change_frame()));
    {   // the head pose of the P1 in hand: the middle of the eyes in tracking space (metres), rotation (rows; columns right up back), angles from it
        float pos[3] = {0, 0, 0}, rot[9] = {0}; unsigned id = 0; float ipd = 0, cant = 0;
        if (albw_vr2_head_pose(pos, rot, &id, &ipd, &cant)) {
            // forward = -(back column) = -(rot[2], rot[5], rot[8]); up = (rot[1], rot[4], rot[7]); right = (rot[0], rot[3], rot[6])
            const double fx = -rot[2], fy = -rot[5], fz = -rot[8];
            const double yaw = std::atan2(-fx, -fz) * 57.29578, pitch = std::asin(fy < -1 ? -1 : fy > 1 ? 1 : fy) * 57.29578;
            const double roll = std::atan2(static_cast<double>(rot[3]), static_cast<double>(rot[4])) * 57.29578;   // right.y over up.y: 0 = level
            std::fprintf(f, "head: pose id %u pos %.3f %.3f %.3f yaw %.1f pitch %.1f roll %.1f deg, ipd %.4f cant %.2f deg; rot %.4f %.4f %.4f / %.4f %.4f %.4f / %.4f %.4f %.4f\n", id, pos[0], pos[1], pos[2], yaw, pitch, roll, ipd, cant,
                         rot[0], rot[1], rot[2], rot[3], rot[4], rot[5], rot[6], rot[7], rot[8]);
        } else std::fprintf(f, "head: no pose yet\n");
        { float te = 0, te0 = 0; if (albw_vr2_view_tilt(&te, &te0)) std::fprintf(f, "vr view tilt: %.1f deg (right stick; the table's own %.1f deg; 90 = straight down, 0 = straight on)\n", te, te0); else std::fprintf(f, "vr view tilt: off\n"); }
        float fwd[3], yw = 0, pt = 0; int act = 0; unsigned pid = 0;
        const int fk = albw_vr2_cull_pose(fwd, &yw, &pt, &act, &pid);
        std::fprintf(f, "head: view forward written into the game camera %.3f %.3f %.3f (pose id %u, turn in place %d); fake head angles %s %.1f %.1f\n", fwd[0], fwd[1], fwd[2], pid, act, fk ? "yes" : "no (the real headset)", yw, pt);
        for (int e = 0; e < 2; e++) {
            float t[4] = {0}, tc[4] = {0};
            const int a = albw_vr2_tangents(e, t, 0), b = albw_vr2_tangents(e, tc, 1);
            if (a && b) std::fprintf(f, "tangents eye %d: rendered l %.3f r %.3f u %.3f d %.3f; culling l %.3f r %.3f u %.3f d %.3f\n", e, t[0], t[1], t[2], t[3], tc[0], tc[1], tc[2], tc[3]);
        }
    }
    float cam[6] = {0};
    const unsigned seen = albw_world_camera(cam);
    float lk[3] = {0, 0, 0};
    const bool have = LinkPlace(lk);
    std::fprintf(f, "world camera (seen %u times): place %.2f %.2f %.2f, way back %.3f %.3f %.3f\n", seen, cam[0], cam[1], cam[2], cam[3], cam[4], cam[5]);
    std::fprintf(f, "link: %s place %.2f %.2f %.2f\n", have ? "ok" : "unknown", lk[0], lk[1], lk[2]);
    for (int i = 0; i < 64; i++) { char t[160]; if (albw_neighbour_slot_text(i, t, sizeof t) && std::strncmp(t, "empty", 5)) std::fprintf(f, "SLOT %d %s\n", i, t); }
    {
        unsigned mode = 0, entries = 0, chunks = 0, cap = 0; double mb = 0; unsigned long long drops = 0, hits = 0, made = 0;
        pica_vk_nbc_state(&mode, &entries, &mb, &chunks, &cap, &drops, &hits, &made);
        std::fprintf(f, "NB cache: mode %u, %u entries, %.1f MB in %u of at most %u chunks (32 MB each), %llu drops (dropped (full)) since the start, %llu hits, %llu made%s\n", mode, entries, mb, chunks, cap, drops, hits, made,
                     mode ? "" : " (cache off or not started)");
    }
    std::fflush(f);
}

// the game's sub-mesh draw (0x170558: gx_trace.cpp WhoCall, H34): each list-drawn model's visible-index ranges, only while a capture frame is open
void WhoCall(CPU* c) {
    if (!g_file) return;
    g_who_calls++;
    const uint32_t item = c->r[0], model = rd32(item + 0x8c);
    if (!(rd32(model + 0x164) & 0x2000000)) {   // not list-drawn (actors, bushes, floor tiles...): which models the game drew at all, and from where; absent = culled by the visible set
        char nm0[48] = ""; const int sl0 = albw_neighbour_slot_info(model, nm0, sizeof nm0);
        std::fprintf(g_file, "D model=%08x %s%s item=%08x shape=%08x fl=%08x lr=%08x\n", model, sl0 >= 0 ? "ours:" : "game", sl0 >= 0 ? nm0 : "", item, rd32(item + 0x90), rd32(model + 0x164), c->r[14]);
        return;
    }
    const uint32_t G = rd32(rd32(Rel(0x170890))), stride = static_cast<uint32_t>(static_cast<int>(static_cast<int16_t>(rd32(Rel(0x170894)))));
    const uint32_t sel = rd8(rd32(Rel(0x170898)) + G);
    uint32_t t = G + static_cast<uint32_t>(static_cast<int>(static_cast<int16_t>(sel))) * stride * 4;
    if (rd8(t + 0x8c) == 0) t = G + (1 - sel) * stride * 4;
    const uint32_t id = rd32(model + 0x13c), cap = rd32(t + 0x90), base = rd32(t + 0x98);
    g_who_listed++;
    const bool fell = !(id < cap);
    if (fell) g_who_fell++;
    const uint32_t shape = rd32(item + 0x90), idx = rd32(item + 0xa0);
    const uint32_t ent = id < cap ? base + id * 0x70 : base;
    const uint32_t rec = rd32(ent) + idx * 0xc, nr = rd8(rec + 8);
    char nm[48] = ""; const int sl = albw_neighbour_slot_info(model, nm, sizeof nm);
    std::fprintf(g_file, "W model=%08x id=%u/%u%s %s%s item=%08x shape=%08x idx=%u valid=%u nr=%u ranges(first/count):", model, id, cap, fell ? "(FALLBACK)" : "", sl >= 0 ? "ours:" : "game", sl >= 0 ? nm : "", item, shape, idx, rd8(ent + 0x6c), nr);
    for (uint32_t k = 0; k < nr && k < 16; k++) std::fprintf(g_file, " %u/%u", rd32(rd32(rec) + k * 8), rd32(rd32(rec) + k * 8 + 4));
    std::fprintf(g_file, " fl=%08x lr=%08x\n", rd32(model + 0x164), c->r[14]);
}
}  // namespace

extern "C" int albw_capture_enabled(void) { return g_on ? 1 : 0; }
extern "C" void albw_capture_request(void) { if (g_on) g_pending.store(true); }
extern "C" std::FILE* albw_capture_file(void) { return g_file; }
// video.c, once per presented frame: 1 while eye pictures are still to be taken
extern "C" int albw_capture_pending(void) { return g_on && g_eye_left.load(std::memory_order_acquire) > 0 && albw_neighbour_frame() >= g_eye_from.load(std::memory_order_relaxed); }
// video.c: the next eye picture's capture number, its number (1..3) and folder; 0 if none is due
extern "C" int albw_capture_eye_take(unsigned* n, unsigned* k, char* dir, size_t dn) {
    if (!albw_capture_pending()) return 0;
    g_eye_from.fetch_add(1);   // (the next picture waits for the next game frame: the three pictures are of the three captured frames, +-1)
    const int left = g_eye_left.fetch_sub(1);
    if (left <= 0) { g_eye_left.store(0); return 0; }
    *n = g_eye_n.load(); *k = static_cast<unsigned>(4 - left);
    std::snprintf(dir, dn, "%s", g_eye_dir);
    std::fprintf(stderr, "CAPTURE %u eye pictures %u of 3 taken at game frame %u (into %s)\n", *n, *k, albw_neighbour_frame(), dir);
    return 1;
}

// the frame hook (neighbours.cpp FrameHook, game thread, after the frame count was raised)
extern "C" void albw_capture_frame(unsigned f) {
    if (!g_on) return;
    CloseFile();
    bool trig = g_pending.exchange(false);
    for (unsigned i = 0; i < g_nat; i++) if (g_at[i] == f) trig = true;
    if (g_left == 0 && g_end && f >= g_end) { pica_drawdump_end(); g_end = 0; }   // (2 frames after the last: the GX thread is done with it)
    if (trig) {
        if (g_left > 0) std::fprintf(stderr, "CAPTURE %u: another press at frame %u ignored (the capture of frames %u-%u is running)\n", g_n, f, g_lo, g_hi);
        else {
            std::error_code ec;
            const char* root = std::getenv("PWR_ALBW_CAPTURE_DIR");
            fs::path base = fs::path(root && *root ? root : "capture");
            do { g_count++; } while (fs::exists(base / std::to_string(g_count), ec));
            g_n = g_count; g_dir = (base / std::to_string(g_n)).string();
            fs::create_directories(base / std::to_string(g_n), ec);
            if (ec) std::fprintf(stderr, "CAPTURE %u: cannot make %s: %s (no capture)\n", g_n, g_dir.c_str(), ec.message().c_str());
            else {
                g_lo = f + 1; g_hi = f + 3; g_left = 3; g_k = 0; g_end = f + 5;
                std::snprintf(g_eye_dir, sizeof g_eye_dir, "%s", g_dir.c_str());
                g_eye_n.store(g_n); g_eye_from.store(g_lo); g_eye_left.store(3, std::memory_order_release);
                pica_drawdump_arm(g_lo, g_hi, g_dir.c_str());
                std::fprintf(stderr, "CAPTURE %u: pressed at frame %u: frames %u-%u and 3 eye pictures go to %s (the eye pictures take ~2 s each to write)\n", g_n, f, g_lo, g_hi, fs::absolute(g_dir, ec).string().c_str());
            }
        }
    }
    if (g_left > 0 && f >= g_lo) {
        g_k++; g_left--;
        std::fprintf(stderr, "CAPTURE %u frame %u\n", g_n, f);
        char p[1200]; std::snprintf(p, sizeof p, "%s/frame_%u.txt", g_dir.c_str(), f);
        g_file = std::fopen(p, "w"); g_who_calls = g_who_listed = g_who_fell = 0;
        if (g_file) WriteHeader(g_file, f); else std::fprintf(stderr, "CAPTURE %u: cannot write %s\n", g_n, p);
    }
}

extern "C" void albw_capture_install(void) {
    const char* e = std::getenv("PWR_ALBW_CAPTURE");
    if (!e || !*e || *e == '0') return;
    g_on = true;
    if ((e = std::getenv("PWR_ALBW_CAPTURE_AT")) != nullptr)
        for (const char* p = e; *p && g_nat < 64;) { char* q; const unsigned a = static_cast<unsigned>(std::strtoul(p, &q, 10)); if (q == p) break; g_at[g_nat++] = a; p = q; if (*p == ',') p++; }
    rt_add_call_hook(Rel(0x170558), WhoCall);
    std::fprintf(stderr, "albw: CAPTURE: on (PWR_ALBW_CAPTURE=1): press L3, the left stick's click (pad; its ZR touch is off meanwhile, the touch stays on the C key), or F9 (window) to capture the next 3 frames into %s\\<n>\\ (%u test trigger(s) from PWR_ALBW_CAPTURE_AT)\n",
                 std::getenv("PWR_ALBW_CAPTURE_DIR") && *std::getenv("PWR_ALBW_CAPTURE_DIR") ? std::getenv("PWR_ALBW_CAPTURE_DIR") : "capture", g_nat);
}
