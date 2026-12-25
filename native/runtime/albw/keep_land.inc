// GEOMFIX (2026-12-23): PWR_ALBW_NEIGHBOUR_KEEP_LAND, PWR_ALBW_NEIGHBOUR_TWO_SIDED (both default on; =0: as before). Part of neighbours.cpp
// (included inside its namespace, before CutToSquare). The square cut takes away land no other area has; the places below are kept.
// Written down by hand from the game's own models (research/evidence/GEOMFIX/scripts: map.py, comp.py, own.py, sim.py, backs.py; GEOM1, HOLES1):
// only places and area numbers, no game data. No code taken from elsewhere. Hyrule only (course 0). In world units (the course's places).
struct KeepRect { int area; float x0, x1, z0, z1, y0, y1; };   // (area: FieldLight<area>; a triangle outside the square whose middle is in the box stays)
constexpr KeepRect kKeepLand[] = {
    // outside the map (|x| or |z| past 128): no other area has anything there; where two reach, one has it (north: 3 up to x 48, 4 up to 97)
    {1, -200, -128, -200, 200, -100, 100},
    {16, -200, -128, -200, 200, -100, 100},
    {23, -200, -128, -200, 200, -100, 100},
    {2, -200, 200, -200, -128, -100, 100},
    {3, -200, 48, -200, -128, -100, 100},          // the tower on Death Mountain
    {4, 48, 97, -200, -128, -100, 100},
    {5, 97, 200, -200, -128, -100, 100},
    {5, 128, 200, -200, -64, -100, 100},
    {7, 128, 200, -200, 200, -100, 100},
    {15, 128, 200, -200, 200, -100, 100},
    {20, 128, 200, -200, 200, -100, 100},
    {30, 128, 200, -200, 200, -100, 100},
    {40, 128, 200, -200, 200, -100, 100},
    {33, -200, 200, 128, 200, -100, 100},
    {35, -200, 200, 128, 200, -100, 100},
    {40, -200, 200, 128, 200, -100, 100},
    // inside the map, where the area whose square it is has nothing
    {11, -32, 0, -73, -64, -2, 10},                 // Death Mountain's south face
    {12, 0, 32, -73, -64, -2, 10},
    {13, 32, 64, -73, -64, -2, 10},
    {3, 32, 56, -130, -96, 4, 50},                  // its east slope
    {3, -43, -32, -96, -64, -2, 11},                // its west edge
    {4, 96, 112, -113, -101.5f, -13, 10},           // by the waterfall
    {4, 96, 109, -101.5f, -64, -25, 3},             // ... and the walls of the waterfall's slot below it (not the ledge at y 6: FieldLight7 has that)
    {7, 96, 128, -101.5f, -96, 5, 13},
    {15, 96, 128, -32, -24, 8, 10},
    // (not kept: the flat top of the Eastern Palace's north rim, FieldLight20 x 62..128 z -45..-34 y 19: FieldLight14 and 15 have their own lower land there, which it covered like a lid)
    {16, -66, -58, -32, 32, -13, -1},               // Kakariko's river
    {18, -36, -32, -32, 32, -6, -2},                // the castle's moat
    {18, 32, 36, -32, 32, -6, -2},
};
// SPOTFIX (2026-12-23): three places of run 47 (research/evidence/SPOTS47, SPOTFIX). Each has its own switch (default on; =0: as h83). Only which of the
// game's own pieces our copies show is changed; no geometry of our own. No code taken from elsewhere.
// PWR_ALBW_WEST_END: the west edge row above reaches z -64, and its south end kept a flat wall of FieldLight3 standing in FieldLight6's and 10's field: the row ends at z -68
constexpr KeepRect kWestEnd = {3, -43, -32, -96, -68, -2, 11};
// PWR_ALBW_MOAT_KEEP: the castle moat's north side. FieldLight11's and 12's water and bed reach 4 units past their squares, and FieldLight18 has none there.
// The water only as far as x +-22 (past that FieldLight18 has its own: it would be doubled); the bed (the low rows) further, under it, where it cannot be seen twice
constexpr KeepRect kMoatRows[] = {
    {11, -22, 0, -32, -28, -6, -2},
    {12, 0, 22, -32, -28, -6, -2},
    {11, -28, 0, -32, -28, -6, -4},
    {12, 0, 28, -32, -28, -6, -4},
};
// PWR_ALBW_CLOUD_STRIPS_OUT: meshes of painted cloud left out of our copies. The game shows them against its cloud room (m_sp_vr), which the square cut takes
// away: before the blue sky they are loose strips under the bridge on Death Mountain. The game's own model of Link's area is not touched
struct CloudOut { int area; int mesh; };
constexpr CloudOut kCloudOut[] = {{4, 23}, {4, 25}, {4, 26}};
// EDGES1 (2026-12-25), PWR_ALBW_EAST_SLOPE (default on; =0: as before): the "east slope" row of FieldLight3 above keeps a cliff block (x 32..39, z -120..-103, up to y 26)
// that stands on FieldLight4's own, lower land there (y 18..21). With Link in FieldLight4 the table view's head comes to stand right behind it and half the view is that
// cliff; the game itself does not draw it then. So while Link is in FieldLight4 only the low ledges north of it are kept; from anywhere else it is as it was
constexpr KeepRect kEastSlope4 = {3, 32, 56, -130, -121, 4, 50};
bool IsEastSlope(const KeepRect& r) { return r.area == 3 && r.x0 == 32 && r.x1 == 56; }
bool EastSlopeOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_EAST_SLOPE"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: east slope: PWR_ALBW_EAST_SLOPE=%d (1: with Link in FieldLight4 our copy of FieldLight3 leaves out its cliff that stands on FieldLight4's land)\n", on ? 1 : 0); return on; }();
    return v;
}
std::atomic<bool> link_in_4{false};   // (the frame hook sets it, the reading worker reads it)
bool WestEndOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_WEST_END"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: west end: PWR_ALBW_WEST_END=%d (1: the kept land at the mountain's west edge ends at z -68)\n", on ? 1 : 0); return on; }();
    return v;
}
bool MoatKeepOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_MOAT_KEEP"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: moat keep: PWR_ALBW_MOAT_KEEP=%d (1: the water and bed of FieldLight11 and 12 reach the castle)\n", on ? 1 : 0); return on; }();
    return v;
}
bool CloudStripsOutOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_CLOUD_STRIPS_OUT"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: cloud strips: PWR_ALBW_CLOUD_STRIPS_OUT=%d (1: the listed painted-cloud meshes are left out of our copies)\n", on ? 1 : 0); return on; }();
    return v;
}
// left out all the same: FieldLight5's loose rock discs far below the map's north-east corner (separate islands of skirt and floor, y -22..-7:
// they float in the sky)
constexpr KeepRect kLeaveOut[] = {
    {5, 112.5f, 116, -132, -128, -25, -6.5f},
    {5, 127.9f, 130.5f, -131, -127.9f, -25, -6.5f},
    {5, 116, 125.5f, -137, -128.3f, -25, -6.5f},
    {5, 126, 136, -102, -92.8f, -25, -6.5f},
    {5, 132.5f, 136, -107, -103, -25, -6.5f},
};
bool LeftOut(int area, float x, float y, float z) {
    for (const KeepRect& r : kLeaveOut)
        if (r.area == area && x >= r.x0 && x <= r.x1 && z >= r.z0 && z <= r.z1 && y >= r.y0 && y <= r.y1) return true;
    return false;
}
// cliffs that are seen from behind (nothing else there: see-through to the sky). Their material is drawn from both sides in our copies; the
// meshes named are all of the area's that use that material (model 0)
struct TwoSided { int area; int mesh; };
constexpr TwoSided kTwoSided[] = {
    {20, 7},                                        // west of the Eastern Palace
    // H79 (research/evidence/H79): no other. The backs of 3:{4,13,14}, 4:{3,12,13}, 6:{0}, 7:{1}, 29:{1,6,7}, 31:{6} and 35:{0,17,18} hide
    // land that the usual sides should see (6:0 was a tall sheet over the forest west of Death Mountain)
};
bool KeepLandOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_KEEP_LAND"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: keep land: PWR_ALBW_NEIGHBOUR_KEEP_LAND=%d (1: land no other area has is kept past an area's square)\n", on ? 1 : 0); return on; }();
    return v;
}
bool TwoSidedOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_TWO_SIDED"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: two sided: PWR_ALBW_NEIGHBOUR_TWO_SIDED=%d (1: the listed cliffs are drawn from behind too)\n", on ? 1 : 0); return on; }();
    return v;
}
int AreaNumber(const Area& a) { return a.course == 0 && a.wood < 0 && a.archive.rfind("FieldLight", 0) == 0 ? std::atoi(a.archive.c_str() + 10) : -1; }
bool InKeep(const std::vector<const KeepRect*>& rects, float x, float y, float z) {
    for (const KeepRect* r : rects)
        if (x >= r->x0 && x <= r->x1 && z >= r->z0 && z <= r->z1 && y >= r->y0 && y <= r->y1) return true;
    return false;
}
// the listed meshes' materials: PICA's cull register (0x040) in the material's command words set to "none", in the area's own bytes
void MakeTwoSided(std::vector<uint8_t>& raw, const Area& a) {
    const int area = AreaNumber(a);
    bool listed = false;
    for (const TwoSided& t : kTwoSided) listed |= t.area == area;
    if (!listed || !TwoSidedOn()) return;
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0 || bf.model_count < 1) { bch_free(&bf); return; }
    const BchModel* md = &bf.models[0];
    std::set<int> materials;
    for (const TwoSided& t : kTwoSided)
        if (t.area == area && t.mesh < md->mesh_count) materials.insert(md->meshes[t.mesh].material);
    // where the material's commands are (bch.c's own way there; bf.data is the file with its pointers made offsets)
    const auto word = [&](size_t o) { return o + 4 <= bf.size ? U32(bf.data + o) : 0u; };
    const size_t model = word(word(word(8)));
    const size_t table = word(model + 0x34), size = bf.version >= 0x21 ? 0x2C : 0x58;
    int done = 0;
    for (const int mi : materials) {
        if (mi >= md->material_count) continue;
        const size_t mat = table + static_cast<size_t>(mi) * size, params = word(mat);
        // (the material's two command blobs, as bch.c reads them: the texture one and the parameters' fragment one)
        const size_t blob[2][2] = {{word(mat + 0x10), word(mat + 0x14)}, {params ? word(params + 0xC8) : 0, params ? word(params + 0xCC) : 0}};
        for (const auto& bl : blob) {
            const size_t cmd = bl[0], words = bl[1];
            if (!cmd || cmd + 4 * words > raw.size()) continue;
            const auto patch = [&](size_t o) { raw[o] = static_cast<uint8_t>(raw[o] & ~3u); done++; };
            for (size_t i = 0; i + 1 < words;) {
                const uint32_t h = word(cmd + 4 * i + 4), reg = h & 0xFFFF, n = (h >> 20) & 0xFF, cons = h >> 31;
                if (i + 2 + n > words) break;
                if (reg == 0x040) patch(cmd + 4 * i);
                for (uint32_t k = 0; k < n; k++)
                    if ((cons ? reg + k + 1 : reg) == 0x040) patch(cmd + 4 * (i + 2 + k));
                i += 2 + n;
                if (i & 1) i++;
            }
        }
    }
    bch_free(&bf);
    std::fprintf(stderr, "albw: two sided: %s: %zu material(s), %d cull word(s) set to none\n", a.archive.c_str(), materials.size(), done);
}
