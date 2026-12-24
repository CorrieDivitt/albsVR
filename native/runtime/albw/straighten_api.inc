// STRAIGHT2 (2026-12-23): the renderer's and the pad's side of straighten.inc. Part of neighbours.cpp, outside its namespace (after wall_end_api.inc, whose
// WallReadable it uses). No code taken from elsewhere.
// pica_sw.c, an indexed triangle list, before its vertices are read: is vb/stride one of the listed meshes, as authored or straight? Then it is made what the switch says
extern "C" void albw_straight_see(uint32_t vb, uint32_t stride) {
    if (!vb || !straight_ready.load()) return;
    for (StraightMesh& s : straight_game) {
        const size_t n = s.was.size();
        if (s.stride != stride || !WallReadable(vb) || !WallReadable(vb + static_cast<uint32_t>(n) - 1)) continue;
        const bool on = StraightOn() && (StraightGroups() >> s.group & 1);
        const std::vector<uint8_t>& want = on ? s.now : s.was;
        uint8_t* at = g_mem + vb;
        // the game's cull boxes of this mesh, where the file has them from its vertices: each is rewritten only when it holds the other of its two values
        const auto boxes = [&] {
            int have = 0;
            for (const StraightBox& b : s.boxes) {
                const uint32_t a = vb + static_cast<uint32_t>(b.off);
                if (!WallReadable(a) || !WallReadable(a + 23)) continue;
                const std::array<float, 6>& to = on ? b.now : b.was;
                if (!std::memcmp(g_mem + a, (on ? b.was : b.now).data(), 24)) std::memcpy(g_mem + a, to.data(), 24);
                have += !std::memcmp(g_mem + a, to.data(), 24);
            }
            return have;
        };
        if (!std::memcmp(at, want.data(), n)) {
            const int have = boxes();
            if (on && !s.told) { s.told = true; std::fprintf(stderr, "albw: straighten: %s drawn straight (vertex buffer %08x, %d of %zu cull boxes, frame %u)\n", s.name.c_str(), vb, have, s.boxes.size(), frame_no); }
            continue;
        }
        const bool authored = !std::memcmp(at, s.was.data(), n);
        if (!authored && std::memcmp(at, s.now.data(), n) && (s.other.size() != n || std::memcmp(at, s.other.data(), n))) continue;
        std::memcpy(at, want.data(), n);
        s.told = on;
        const int have = boxes();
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
