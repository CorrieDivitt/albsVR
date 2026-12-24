// STRAIGHT2 (2026-12-23): the renderer's and the pad's side of straighten.inc. Part of neighbours.cpp, outside its namespace (after wall_end_api.inc, whose
// WallReadable it uses). No code taken from elsewhere.
// DOOR2 (2026-12-24): a door's leaves turn on hinges that lean as its wall did. Points sheared in the leaf's own space are right only while it is closed: turned, the
// leaves tip sideways (research/evidence/CASTLE4). So the game's own doors keep their authored points, and what their bones make of them is sheared: the bones'
// matrices (three registers each from c25) in the renderer's copy of the registers. Our next-door copies stand closed and keep the sheared points.
extern "C" float pica_vs_cf[96][4];
struct StraightTurned { int n = 0; float was[12][4], now[12][4]; };
static StraightTurned straight_turned;   // (GX thread: the draw in hand)
static void StraightTurn(const StraightMesh& s) {
    const int n = static_cast<int>(s.rest.size());
    float m[12][4], up = 0.f;
    std::memcpy(m, pica_vs_cf[25], sizeof(float) * 12 * n);
    for (int k = 0; k < 3 * n; k++) {
        const float l = m[k][0] * m[k][0] + m[k][1] * m[k][1] + m[k][2] * m[k][2];
        if (!(l > .9f && l < 1.1f)) return;   // (not a turn: other registers)
        if (k % 3 == 1) up += (m[k][3] - s.rest[k / 3]) / n;
    }
    const float base = std::round(up * 2.f) / 2.f + s.base;   // (where the door stands: on whole or half heights; its bones' heights change a little as they turn)
    std::memcpy(straight_turned.was, m, sizeof m);
    for (int b = 0; b < n; b++) {
        for (int k = 0; k < 4; k++) m[3 * b + 2][k] += s.slope * m[3 * b + 1][k];
        m[3 * b + 2][3] -= s.slope * base;
    }
    std::memcpy(straight_turned.now, m, sizeof m);
    straight_turned.n = n;
    static std::set<std::pair<std::string, int>> told;
    if (told.insert({s.name, static_cast<int>(std::lround(base * 2.f))}).second)
        std::fprintf(stderr, "albw: straighten: %s: its %d bones are drawn upright from height %.1f (frame %u)\n", s.name.c_str(), n, base, frame_no);
}
// pica_vk.c, the renderer's copy of the registers: a straightened door's
extern "C" void albw_straight_turned(uint8_t* vsu) {
    StraightTurned& t = straight_turned;
    if (!t.n) return;
    const size_t bytes = sizeof(float) * 12 * t.n;
    if (!std::memcmp(vsu + 25 * 16, t.was, bytes)) std::memcpy(vsu + 25 * 16, t.now, bytes);
    t.n = 0;
}
// pica_sw.c, an indexed triangle list, before its vertices are read: is vb/stride one of the listed meshes, as authored or straight? Then it is made what the switch says
extern "C" void albw_straight_see(uint32_t vb, uint32_t stride) {
    if (!vb || !straight_ready.load()) return;
    for (StraightMesh& s : straight_game) {
        const size_t n = s.was.size();
        if (s.stride != stride || !WallReadable(vb) || !WallReadable(vb + static_cast<uint32_t>(n) - 1)) continue;
        const bool on = StraightOn() && (StraightGroups() & s.groups);
        const bool turns = !s.rest.empty() && (vb < kNobjBase || vb >= kNobjBase + kNobjSize);   // DOOR2: the game's own, not our template
        const std::vector<uint8_t>& want = on && !turns ? s.now : s.was;
        uint8_t* at = g_mem + vb;
        // the game's cull boxes of this mesh, where the file has them from its vertices: each is rewritten only when it holds another of its values
        const auto boxes = [&] {
            int have = 0;
            for (const StraightBox& b : s.boxes) {
                const uint32_t a = vb + static_cast<uint32_t>(b.off);
                if (!WallReadable(a) || !WallReadable(a + 23)) continue;
                const std::array<float, 6>& to = on ? b.now : b.was;
                bool other = !std::memcmp(g_mem + a, (on ? b.was : b.now).data(), 24);
                for (const std::array<float, 6>& k : b.known) other = other || !std::memcmp(g_mem + a, k.data(), 24);
                if (other) std::memcpy(g_mem + a, to.data(), 24);
                have += !std::memcmp(g_mem + a, to.data(), 24);
            }
            return have;
        };
        if (!std::memcmp(at, want.data(), n)) {
            const int have = boxes();
            if (on && turns) StraightTurn(s);
            if (on && !s.told) { s.told = true; std::fprintf(stderr, "albw: straighten: %s drawn straight (vertex buffer %08x, %d of %zu cull boxes, frame %u)\n", s.name.c_str(), vb, have, s.boxes.size(), frame_no); }
            continue;
        }
        const bool authored = !std::memcmp(at, s.was.data(), n);
        if (!authored && std::memcmp(at, s.now.data(), n) && std::none_of(s.known.begin(), s.known.end(), [&](const std::vector<uint8_t>& k) { return !std::memcmp(at, k.data(), n); })) continue;
        std::memcpy(at, want.data(), n);
        s.told = on;
        const int have = boxes();
        if (on && turns) StraightTurn(s);
        std::fprintf(stderr, "albw: straighten: %s %s (vertex buffer %08x, %d of %zu cull boxes, frame %u)\n", s.name.c_str(), on ? "straightened" : "put back as authored", vb, have, s.boxes.size(), frame_no);
    }
}
// video.c: View + D-pad up / down (not with PWR_ALBW_STRAIGHTEN=0)
extern "C" int albw_straight_switchable(void) { return StraightSwitchable() ? 1 : 0; }
extern "C" void albw_straight_switch(int on) {
    if (StraightOn() == (on != 0)) return;
    straight_want.store(on ? 1 : 0);
    straight_switches.fetch_add(1);
    std::fprintf(stderr, "albw: straighten: switched to %s (frame %u)\n", on ? "STRAIGHTENED" : "ORIGINAL", frame_no);
}
