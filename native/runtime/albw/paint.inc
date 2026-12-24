// CASTLE3 (from PAINT1, research/evidence/PAINT1): painted figures follow the straightened walls. Part of neighbours.cpp (included after straighten_api.inc). No game
// data, no code from elsewhere; the facts about the wall strip (model +0x17C, two buffers, +0x1F0 its matrix) were read in lorule's native/PAINTING.md (MIT) and
// checked in the game's code.
//   PWR_ALBW_STRAIGHTEN_PAINT=1 or not set  soldiers (MojSoliderPaint 002C8348: its matrix, made anew every frame, sheared before 004CEAF0 takes it) and merged
//                                Link (his strip's points moved in the renderer's copy of them; the game's memory is not touched). Only on walls that are straight
//                                at that moment (PWR_ALBW_STRAIGHTEN's groups, and the live switch). 0: off.
//   PWR_ALBW_STRAIGHTEN_PAINT_LOG=1  what is moved
static bool PaintOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_STRAIGHTEN_PAINT"); const bool m = !(e && *e == '0') && StraightSwitchable();
    std::fprintf(stderr, "albw: paint: %s\n", m ? "painted figures follow the straightened walls (PWR_ALBW_STRAIGHTEN_PAINT=0 turns it off)" : "off"); return m; }(); return v; }
static bool PaintLog() { static const bool v = std::getenv("PWR_ALBW_STRAIGHTEN_PAINT_LOG") != nullptr; return v; }
static int paint_area = -1;   // (the areas[] index of the game's own area, -1 none; game thread. g_game_area keeps the last one when the neighbours are off, as indoors)
// how far north-south the wall at a world point was moved; slope: the shear there (0: no wall that a rule moves). Walls only: ledges, floors, roofs and grass are left out
static float PaintShift(const char* archive, const float p[3], float* slope, const StraightRule** which = nullptr) {
    if (slope) *slope = 0.f;
    if (!StraightOn()) return 0.f;
    for (const StraightRule& r : kStraightRules) {
        if (r.actor || std::strcmp(r.archive, archive) || r.mode == kStraightFence || r.base < -50.f || !r.material || !(StraightGroups() >> r.group & 1)) continue;
        if (!std::strcmp(r.material, "m_o_grassAalp") || !std::strcmp(r.material, "m_sp_casroof")) continue;
        bool in = true;
        for (int c = 0; c < 3; c++) in = in && p[c] >= r.lo[c] - .05f && p[c] <= r.hi[c] + .05f;
        if (!in) continue;
        const float t = std::tan(r.degrees * 0.01745329252f), up = r.mode == kStraightFront ? std::max(p[1] - r.base, 0.f) : p[1] - r.base;
        const float s = r.mode == kStraightFront ? std::max(0.f, std::min(1.f, (p[2] - r.still) / std::max(r.full - t * up - r.still, .05f))) : 1.f;
        if (slope) *slope = t * s;
        if (which) *which = &r;
        return t * up * s;
    }
    return 0.f;
}
// ---- the soldiers ----
static thread_local uint32_t paint_model;
static void PaintSoldierHook(CPU* c) { paint_model = c->r[0] && k_region_state(c->r[0]) ? rd32(c->r[0] + 0x430) : 0; }
static void PaintMatrixHook(CPU* c) {   // (every model's: one compare)
    if (!paint_model || c->r[0] != paint_model) return;
    const uint32_t m = paint_model;
    paint_model = 0;
    const int area = paint_area;
    if (area < 0) return;
    float a[12];
    std::memcpy(a, g_mem + m + 0x80, 48);
    const float mid[3] = {a[3] + a[1], a[7] + a[5], a[11] + a[9]};   // (1 up his 2 x 2 square)
    float t = 0.f;
    const StraightRule* r = nullptr;
    // one facing east or west leans along x: his wall slides in its own plane, and he stays
    const bool south = a[10] > .5f;
    if (south) PaintShift(areas[area].archive.c_str(), mid, &t, &r);
    static unsigned told; static std::map<uint32_t, int> seen;
    const int state = r ? 1 : 0;   // (PaintShift gives no rule while the walls are as the game has them)
    if (PaintLog() && told < 200 && (!seen.count(m) || seen[m] != state)) { seen[m] = state; told++;
        std::fprintf(stderr, "albw: paint: soldier %08x at %.2f %.2f %.2f facing %.2f %.2f %.2f, shown %d: %s slope %.3f (frame %u)\n", m, a[3], a[7], a[11], a[2], a[6], a[10], g_mem[m + 0x30],
                     state ? "moved" : "stays", t, frame_no); }
    if (!state) return;
    for (int k = 0; k < 4; k++) a[8 + k] += t * a[4 + k];
    a[11] -= t * r->base;
    std::memcpy(g_mem + m + 0x80, a, 48);   // (made anew from his place and angle by his next update)
}
// ---- merged Link: the strip of up to 90 triangles his wall part's model draws, its points in the world ----
struct PaintStrip { uint32_t at[2] = {0, 0}; char archive[32] = ""; float m[12] = {}; uint32_t tris = 0; };
static std::mutex paint_lock;
static PaintStrip paint_strip;
static std::atomic<bool> paint_strip_live{false};
constexpr GameAddr kPaintPlayer{0x0070FB60u}, kPaintStripVt{0x006DBB00u};
static void PaintFrame() {
    if (!PaintOn()) return;
    paint_area = -1;
    const uint32_t sm = rd32(kSceneMgr);
    if (areas_state.load() == 2 && sm >= 0x00100000u && k_region_state(sm)) {
        const int course = static_cast<int8_t>(g_mem[sm + SmCourse]), scene = static_cast<int32_t>(rd32(sm + SmScene));
        for (int i = 0; i < static_cast<int>(areas.size()); i++) if (areas[i].course == course && areas[i].scene == scene && areas[i].wood < 0) paint_area = i;
    }
    PaintStrip s;
    const auto ok = [](uint32_t p) { return p >= 0x00100000u && !(p & 3) && k_region_state(p) != 0; };
    const uint32_t pd = rd32(kPaintPlayer), l = ok(pd) ? rd32(pd + 0x10) : 0, mg = ok(l) ? rd32(l + 0x604) : 0, wall = ok(mg) ? rd32(mg + 0x28) : 0, m = ok(wall) ? rd32(wall + 8) : 0;
    const bool is = ok(m) && rd32(m) == kPaintStripVt;
    static uint32_t last_m = ~0u;
    if (PaintLog() && m != last_m) { last_m = m; std::fprintf(stderr, "albw: paint: wall part %08x, its model %08x (table %08x)%s\n", wall, m, ok(m) ? rd32(m) : 0, is ? ": the strip" : ""); }
    const int area = paint_area;
    if (is && area >= 0) {
        for (int k = 0; k < 2; k++) s.at[k] = rd32(m + 0x17C + k * 0x28 + 4);
        std::memcpy(s.m, g_mem + m + 0x1F0, 48);
        std::snprintf(s.archive, sizeof s.archive, "%s", areas[area].archive.c_str());
        const uint32_t n = rd32(m + 0x178);
        s.tris = ok(n) ? rd32(n) : 0;
        static uint32_t last_n = 0; static int logs = 0;
        if (PaintLog() && s.tris && logs < 200 && (s.tris != last_n || frame_no % 120 == 0)) {
            logs++;
            const uint32_t cur = rd32(m + 0x1CC), at = s.at[cur < 2 ? cur : 0];
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (uint32_t i = 0; ok(at) && i < s.tris * 3 && i < 270; i++) for (int c = 0; c < 3; c++) { float f; std::memcpy(&f, g_mem + at + i * 12 + c * 4, 4); lo[c] = std::min(lo[c], f); hi[c] = std::max(hi[c], f); }
            std::fprintf(stderr, "albw: paint: strip %u triangles, points %.3f %.3f %.3f to %.3f %.3f %.3f; matrix %.2f %.2f %.2f %.2f / %.2f %.2f %.2f %.2f / %.2f %.2f %.2f %.2f; Link %.2f %.2f %.2f, +6BC %d, model shown %d (frame %u)\n", s.tris,
                         lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], s.m[0], s.m[1], s.m[2], s.m[3], s.m[4], s.m[5], s.m[6], s.m[7], s.m[8], s.m[9], s.m[10], s.m[11],
                         *reinterpret_cast<float*>(g_mem + l + 0x3D0), *reinterpret_cast<float*>(g_mem + l + 0x3D4), *reinterpret_cast<float*>(g_mem + l + 0x3D8), g_mem[l + 0x6BC], g_mem[m + 0x30], frame_no);
        }
        last_n = s.tris;
    }
    { std::lock_guard<std::mutex> g(paint_lock); paint_strip = s; }
    paint_strip_live.store(is && s.tris && StraightOn());
}
// pica_vk.c, the renderer's copy of a loader's bytes (GX thread): dst holds g_mem[src, src + len)
extern "C" void albw_paint_patch(uint8_t* dst, uint32_t src, uint32_t len) {
    if (!paint_strip_live.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> g(paint_lock);
    const PaintStrip& s = paint_strip;
    for (int k = 0; k < 2; k++) {
        const uint32_t lo = s.at[k];
        if (!lo || src < lo || src >= lo + 270 * 12 || (src - lo) % 12) continue;
        unsigned moved = 0, stood = 0; float most = 0.f;
        // (three points a triangle, none shared. A south-facing triangle that already stands is on a wall whose collision is upright, as the garden walls': it stays)
        for (uint32_t o = (36 - (src - lo) % 36) % 36; o + 36 <= len; o += 36) {
            float p[9], w[9];
            std::memcpy(p, dst + o, 36);
            for (int v = 0; v < 3; v++) for (int c = 0; c < 3; c++) w[3 * v + c] = s.m[4 * c] * p[3 * v] + s.m[4 * c + 1] * p[3 * v + 1] + s.m[4 * c + 2] * p[3 * v + 2] + s.m[4 * c + 3];
            const float a[3] = {w[3] - w[0], w[4] - w[1], w[5] - w[2]}, b[3] = {w[6] - w[0], w[7] - w[1], w[8] - w[2]};
            const float n[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}, l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (l > 1e-9f && std::fabs(n[2]) > .5f * l && std::fabs(n[1]) < .12f * l) { stood++; continue; }
            for (int v = 0; v < 3; v++) {
                const float dz = PaintShift(s.archive, w + 3 * v, nullptr);
                if (dz == 0.f) continue;
                for (int c = 0; c < 3; c++) p[3 * v + c] += s.m[8 + c] * dz;   // (the matrix is a turn: back through it)
                moved++; most = std::max(most, std::fabs(dz));
            }
            std::memcpy(dst + o, p, 36);
        }
        static int logs; static unsigned lm = ~0u, ls = ~0u;
        if (PaintLog() && logs < 120 && (moved != lm || stood != ls)) { logs++; lm = moved; ls = stood; std::fprintf(stderr, "albw: paint: Link's strip drawn: %u of %u points moved, up to %.3f, %u upright triangles left (frame %u)\n", moved, len / 12, most, stood, frame_no); }
        return;
    }
}
static void PaintInstall() {
    if (!PaintOn()) return;
    const uint32_t f = Rel(0x002C8348u), w = kWorldMatrix;
    if (rt_has_code(f) && rt_has_code(w) && rt_add_call_hook(f, PaintSoldierHook) && rt_add_call_hook(w, PaintMatrixHook)) std::fprintf(stderr, "albw: paint: the painted soldiers' update %06X and the model matrix %06X watched\n", f, w);
    else std::fprintf(stderr, "albw: paint: NOT installed for the soldiers\n");
}
