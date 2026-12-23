// WALLEND (2026-12-23): the renderers' side of wall_end.inc. Part of neighbours.cpp, outside its namespace. Both are called on the GX thread. No code taken
// from elsewhere (the matching is albw_tree_skip's).
// LEDGEFIX: a vertex buffer may be in video memory (FieldLight23's is), which k_region_state does not cover (as coop.cpp's Readable)
static bool WallReadable(uint32_t p) { return (p >= 0x1F000000u && p < 0x1F600000u) || k_region_state(p) != 0; }
// pica_sw.c, an indexed triangle list of the game's own: is vb/stride one of the listed meshes (while a next-door copy is loaded)?
extern "C" void albw_wall_see(uint32_t vb, uint32_t stride) {
    if (!wall_ready.load() || !vb) return;
    for (WallMesh& s : wall_game) {
        if (s.stride != stride) continue;
        bool is = true;
        for (const WallPoint& p : s.pts) {
            const uint32_t at = vb + p.v * stride;
            if (!WallReadable(at) || !WallReadable(at + stride - 1) || std::memcmp(g_mem + at, p.was.data(), stride)) { is = false; break; }
        }
        if (!is) continue;
        bool land = false;
        for (int i = 0; i < kSlots && !land; i++) land = ReadSlot(i).area >= 0;
        s.vb = land ? vb : 0;
        if (land && !s.told) { s.told = true; std::fprintf(stderr, "albw: wall end: the game's own %s: %zu points moved as drawn (vertex buffer %08x, frame %u)\n", s.name.c_str(), s.pts.size(), vb, frame_no); }
    }
}
// pica_vk.c, after it copied the guest bytes src..src+len to dst: the listed points in that range written over in the copy
extern "C" void albw_wall_patch(uint8_t* dst, uint32_t src, uint32_t len) {
    if (!wall_ready.load()) return;
    for (const WallMesh& s : wall_game) {
        if (!s.vb) continue;
        for (const WallPoint& p : s.pts) {
            const uint32_t at = s.vb + p.v * s.stride;
            const uint32_t lo = std::max(at, src), hi = std::min(at + s.stride, src + len);
            if (lo >= hi || !WallReadable(at) || std::memcmp(g_mem + at, p.was.data(), s.stride)) continue;   // (the buffer holds something else now)
            std::memcpy(dst + (lo - src), p.now.data() + (lo - at), hi - lo);
        }
    }
}
