// WALLEND (2026-12-23): PWR_ALBW_WALL_END (default on; =0: as before). Part of neighbours.cpp (included inside its namespace, after tree_fill_nb.inc).
// Where the west cliff meets the village, FieldLight16's model carries its raised block 6 units past the square, over FieldLight23's lower ledge: a piece of
// cliff standing in front of the neighbour's (research/evidence/H80). The block is made to end at the square: its overhang's points are moved onto the edge,
// and the two far points of its side face are turned west to close the end as a wall. The same edit goes into our copy of FieldLight16 (before the square
// cut) and, for the game's own model, into the renderer's copy of the vertices as they are drawn: found by their bytes, as albw_tree_skip does. The game's
// memory is only read. Only places (measured from the game's models at run time against these numbers) are written here; no game data, no code from elsewhere.
bool WallEndOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_WALL_END"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: wall end: PWR_ALBW_WALL_END=%d (1: the raised block of FieldLight16 ends at its square, closed by a wall)\n", on ? 1 : 0); return on; }();
    return v;
}
// LEDGEFIX (2026-12-23): PWR_ALBW_NEIGHBOUR_OWN_ROWS (default on; =0: as before). Past the map's west or east edge an area keeps only its own rows where the
// next area along the edge has the land: a point left unmoved there by keep_land (x) is still moved onto its row (z). Without this the big ground triangle of
// FieldLight23 that reaches past the west edge stayed at z 21 and lay over Kakariko as a bare strip (research/evidence/LEDGEFIX). The same for the game's own
// model of FieldLight23 (Link standing there), by the point moves below.
bool OwnRowsOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_OWN_ROWS"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: own rows: PWR_ALBW_NEIGHBOUR_OWN_ROWS=%d (1: land past the map's side edges stays in its area's own rows)\n", on ? 1 : 0); return on; }();
    return v;
}
struct OwnRow { int area; float z0, z1; };   // (world places)
constexpr OwnRow kOwnRows[] = {{16, -32.f, 1e9f}, {20, -32.f, 32.f}, {23, 32.f, 1e9f}};
struct WallMove { const char* material; float from[3], to[3]; bool turn; float du = 0.f, dv = 0.f; };   // (world places; turn: the normal from facing east to facing south; du, dv: added to the point's picture place)
constexpr const char* kWallArea = "FieldLight16";
constexpr const char* kRowArea = "FieldLight23";
// LEDGEFIX: the game's own FieldLight23 ends at its north edge, z 32 (every point of its land past it, all at z 21)
constexpr WallMove kRowMoves[] = {
    {"m_o_groundA", {-137.f, 3.f, 21.f}, {-137.f, 3.f, 32.f}, false},
    {"m_o_groundA", {-100.75f, 3.f, 21.f}, {-100.75f, 3.f, 32.f}, false},
    {"m_o_cliffAalp", {-101.5f, 3.f, 21.f}, {-101.5f, 3.f, 32.f}, false},
    {"m_o_cliffAalp", {-100.75f, 3.f, 21.f}, {-100.75f, 3.f, 32.f}, false},
    {"m_o_cliffA", {-100.75f, 3.f, 21.f}, {-100.75f, 3.f, 32.f}, false},
    {"m_o_cliffA", {-99.75f, 0.f, 21.f}, {-99.75f, 0.f, 32.f}, false},
    {"m_o_grassAalp", {-99.85f, .3f, 21.f}, {-99.85f, .3f, 32.f}, false},
    {"m_o_grassAalp", {-99.75f, 0.f, 21.f}, {-99.75f, 0.f, 32.f}, false},
    {"m_o_grassA", {-99.75f, 0.f, 21.f}, {-99.75f, 0.f, 32.f}, false},
    {"m_o_grassA", {-98.5f, 0.f, 21.f}, {-98.5f, 0.f, 32.f}, false},
    {"m_o_grassA", {-96.f, 0.f, 21.f}, {-96.f, 0.f, 32.f}, false},
};
constexpr WallMove kWallMoves[] = {
    {"m_o_cliffA", {-122.f, 6.f, 38.f}, {-131.f, 6.f, 32.f}, true},     // the side face's far points: now the end wall's west end
    {"m_o_cliffA", {-120.f, 0.f, 38.f}, {-131.f, 0.f, 32.f}, true},
    {"m_o_groundA", {-122.f, 6.f, 38.f}, {-122.f, 6.f, 32.f}, false},   // the top, its edge and the grass fringe at the foot: onto the edge
    {"m_o_groundA", {-131.f, 6.f, 38.f}, {-131.f, 6.f, 32.f}, false},
    {"m_o_cliffAalp", {-122.5f, 6.f, 38.f}, {-122.5f, 6.f, 32.f}, false},
    {"m_o_cliffAalp", {-122.f, 6.f, 38.f}, {-122.f, 6.f, 32.f}, false},
    {"m_o_grassAalp", {-120.1f, .3f, 38.f}, {-120.1f, .3f, 32.f}, false},
    {"m_o_grassAalp", {-120.f, 0.f, 38.f}, {-120.f, 0.f, 32.f}, false},
};
// H82 (2026-12-23): PWR_ALBW_WALL_BLOCK (default on; =0: as h81; nothing with PWR_ALBW_WALL_END=0). With its overhang gone, FieldLight16's raised block stood as a
// loose box (y 6) on a ledge that is at y 3 both north and south of it: its top is lowered to 3, so it reads as a corner of the cliff. Each top point goes half way
// to the face's foot (the face keeps its slope: the lower half of it, the height of the cliffs beside it; its picture one repeat, v - 1, as theirs); the faces
// towards the ledge and the grass along them collapse. And the two west points of the top go out to x -137, FieldLight23's edge, which closes the notch of sky
// h81 left where the outline stepped from -137 to -131. The same edit as WALL_END (our copy and the game's model as drawn); only places measured from the game's
// models against these numbers are here (du = dx / 2, dv = -dz / 2 on the ground, as its picture is laid).
bool WallBlockOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_WALL_BLOCK"); const bool on = !(e && *e == '0') && WallEndOn();
        std::fprintf(stderr, "albw: wall block: PWR_ALBW_WALL_BLOCK=%d (1: FieldLight16's raised block lowered to the ledge, the notch of sky beside it closed)\n", on ? 1 : 0); return on; }();
    return v;
}
constexpr WallMove kBlockMoves[] = {
    {"m_o_groundA", {-122.f, 6.f, 29.15f}, {-121.f, 3.f, 29.15f}, false, .5f, 0.f},          // the top
    {"m_o_groundA", {-131.f, 6.f, 32.f}, {-137.f, 3.f, 32.f}, false, -3.f, 0.f},
    {"m_o_groundA", {-122.f, 6.f, 32.f}, {-121.f, 3.f, 32.f}, false, .5f, 0.f},
    {"m_o_groundA", {-123.89f, 6.f, 27.11f}, {-123.39f, 3.f, 26.61f}, false, .25f, .25f},
    {"m_o_groundA", {-122.11f, 6.f, 28.89f}, {-121.11f, 3.f, 28.89f}, false, .5f, 0.f},
    {"m_o_groundA", {-124.15f, 6.f, 27.f}, {-123.65f, 3.f, 26.5f}, false, .25f, .25f},
    {"m_o_groundA", {-131.f, 6.f, 27.f}, {-131.f, 3.f, 26.5f}, false, 0.f, .25f},
    {"m_o_groundA", {-122.f, 6.f, 38.f}, {-121.f, 3.f, 32.f}, false, .5f, 3.f},              // (WALL_END's two overhang points of the top)
    {"m_o_groundA", {-131.f, 6.f, 38.f}, {-137.f, 3.f, 32.f}, false, -3.f, 3.f},
    {"m_o_cliffA", {-131.f, 6.f, 27.f}, {-131.f, 3.f, 26.5f}, false, 0.f, -1.f},             // the faces' top edge
    {"m_o_cliffA", {-124.15f, 6.f, 27.f}, {-123.65f, 3.f, 26.5f}, false, -.05f, -1.f},
    {"m_o_cliffA", {-123.89f, 6.f, 27.11f}, {-123.39f, 3.f, 26.61f}, false, -.05f, -1.f},
    {"m_o_cliffA", {-122.11f, 6.f, 28.89f}, {-121.11f, 3.f, 28.89f}, false, -.15f, -1.f},
    {"m_o_cliffA", {-122.f, 6.f, 29.15f}, {-121.f, 3.f, 29.15f}, false, -.15f, -1.f},
    {"m_o_cliffA", {-122.f, 6.f, 32.f}, {-121.f, 3.f, 32.f}, false, 0.f, -1.f},
    {"m_o_cliffA", {-122.f, 6.f, 38.f}, {-131.f, 3.f, 32.f}, true, 0.f, -1.f},               // (WALL_END's end wall, as high as the top)
    {"m_o_cliffAalp", {-131.f, 6.f, 27.f}, {-131.f, 3.f, 26.5f}, false},                     // the grass along the edge
    {"m_o_cliffAalp", {-131.f, 6.f, 27.5f}, {-131.f, 3.f, 26.5f}, false},
    {"m_o_cliffAalp", {-124.15f, 6.f, 27.f}, {-123.65f, 3.f, 26.5f}, false},
    {"m_o_cliffAalp", {-124.f, 6.f, 27.5f}, {-123.65f, 3.f, 26.5f}, false},
    {"m_o_cliffAalp", {-122.11f, 6.f, 28.89f}, {-121.11f, 3.f, 28.89f}, false},
    {"m_o_cliffAalp", {-123.89f, 6.f, 27.11f}, {-123.39f, 3.f, 26.61f}, false},
    {"m_o_cliffAalp", {-122.5f, 6.f, 29.f}, {-121.5f, 3.f, 29.f}, false},
    {"m_o_cliffAalp", {-122.f, 6.f, 29.15f}, {-121.f, 3.f, 29.15f}, false},
    {"m_o_cliffAalp", {-122.f, 6.f, 32.f}, {-121.f, 3.f, 32.f}, false},
    {"m_o_cliffAalp", {-122.5f, 6.f, 32.f}, {-121.5f, 3.f, 32.f}, false},
    {"m_o_cliffAalp", {-122.f, 6.f, 38.f}, {-121.f, 3.f, 32.f}, false},
    {"m_o_cliffAalp", {-122.5f, 6.f, 38.f}, {-121.5f, 3.f, 32.f}, false},
    {"m_o_grassAalp", {-131.f, 3.3f, 26.55f}, {-131.f, 3.f, 26.5f}, false},                  // the tufts at the foot of the face that is gone
    {"m_o_grassAalp", {-125.25f, 3.3f, 26.55f}, {-125.f, 3.f, 26.5f}, false},
};
// FieldLight16's edit: WALL_END's points, those WALL_BLOCK names taken from its list instead
std::vector<WallMove> Wall16() {
    std::vector<WallMove> m;
    if (WallBlockOn()) m.assign(std::begin(kBlockMoves), std::end(kBlockMoves));
    const size_t block = m.size();
    for (const WallMove& w : kWallMoves) {
        bool named = false;
        for (size_t i = 0; i < block && !named; i++) named = !std::strcmp(m[i].material, w.material) && !std::memcmp(m[i].from, w.from, sizeof w.from);
        if (!named) m.push_back(w);
    }
    return m;
}
void WallPut(uint8_t* q, int type, int c, float raw) {
    switch (type) {
    case BCH_TYPE_S8: reinterpret_cast<int8_t*>(q)[c] = static_cast<int8_t>(std::lround(std::max(-128.f, std::min(127.f, raw)))); break;
    case BCH_TYPE_U8: q[c] = static_cast<uint8_t>(std::lround(std::max(0.f, std::min(255.f, raw)))); break;
    case BCH_TYPE_S16: { const int16_t v = static_cast<int16_t>(std::lround(raw)); std::memcpy(q + 2 * c, &v, 2); break; }
    default: std::memcpy(q + 4 * c, &raw, 4); break;
    }
}
// every listed point of the area's model: f(material, mesh, vertex number, its new bytes)
template <class M, class F> int WallScan(const BchFile& bf, const Area& a, const M& moves, F f) {
    int found = 0;
    for (int mi = 0; mi < bf.model_count; mi++) {
        const BchModel* md = &bf.models[mi];
        for (int k = 0; k < md->mesh_count; k++) {
            const BchMesh* m = &md->meshes[k];
            const char* name = m->material < md->material_count ? md->materials[m->material].name : nullptr;
            const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            const BchAttrib* na = bch_mesh_attr(m, BCH_ATTR_NORMAL);
            if (!name || !pa || pa->fixed || pa->components < 3 || pa->scale == 0 || !m->vertices) continue;
            bool skinned = false;
            for (int si = 0; si < m->submesh_count; si++) skinned |= m->submeshes[si].skinning != 0;
            for (const WallMove& w : moves) {
                if (std::strcmp(name, w.material)) continue;
                for (uint32_t i = 0; i < m->vertex_count; i++) {
                    float p[4];
                    bch_vertex_attr(m, pa, i, p);
                    const float wp[3] = {p[0] + m->position_offset[0] + a.x, p[1] + m->position_offset[1], p[2] + m->position_offset[2] + a.z};
                    if (std::fabs(wp[0] - w.from[0]) > .15f || std::fabs(wp[1] - w.from[1]) > .15f || std::fabs(wp[2] - w.from[2]) > .15f) continue;
                    if (skinned) { static bool told; if (!told) { told = true; std::fprintf(stderr, "albw: wall end: %s is a skinned mesh: left as it is\n", name); } continue; }
                    std::vector<uint8_t> nb(m->vertices + static_cast<size_t>(i) * m->stride, m->vertices + static_cast<size_t>(i + 1) * m->stride);
                    for (int c = 0; c < 3; c++) WallPut(nb.data() + pa->offset, pa->type, c, (p[c] + w.to[c] - w.from[c]) / pa->scale);
                    if (w.turn && na && !na->fixed && na->components >= 3 && na->scale != 0) {
                        float n[4];
                        bch_vertex_attr(m, na, i, n);
                        const float t[3] = {-n[2], n[1], n[0]};
                        for (int c = 0; c < 3; c++) WallPut(nb.data() + na->offset, na->type, c, t[c] / na->scale);
                    }
                    if (w.du != 0.f || w.dv != 0.f) {
                        const BchAttrib* ua = bch_mesh_attr(m, BCH_ATTR_TEXCOORD0);
                        if (ua && !ua->fixed && ua->components >= 2 && ua->scale != 0) {
                            float t[4];
                            bch_vertex_attr(m, ua, i, t);
                            WallPut(nb.data() + ua->offset, ua->type, 0, (t[0] + w.du) / ua->scale);
                            WallPut(nb.data() + ua->offset, ua->type, 1, (t[1] + w.dv) / ua->scale);
                        }
                    }
                    f(name, m, i, nb);
                    found++;
                }
            }
        }
    }
    return found;
}
// CutToSquare, before anything is read: our copy's points moved in its file's bytes. With WALL_BLOCK the new bytes are given back and written once more after the
// cut (WallEndAgain), which else would pull the two points at x -137 back to the square
using WallBytes = std::vector<std::pair<size_t, std::vector<uint8_t>>>;
void WallEndAgain(std::vector<uint8_t>& raw, const WallBytes& edits) {
    for (const auto& e : edits) std::memcpy(raw.data() + e.first, e.second.data(), e.second.size());
}
WallBytes WallEndCopy(std::vector<uint8_t>& raw, const BchFile& bf, const Area& a) {
    WallBytes edits;
    if (!WallEndOn() || a.archive != kWallArea) return edits;
    const int n = WallScan(bf, a, Wall16(), [&](const char*, const BchMesh* m, uint32_t i, const std::vector<uint8_t>& nb) {
        edits.push_back({static_cast<size_t>(m->vertices - bf.data) + static_cast<size_t>(i) * m->stride, nb});
    });
    WallEndAgain(raw, edits);
    static bool told;
    if (!told) { told = true; std::fprintf(stderr, "albw: wall end: our copy of %s: %d points moved\n", a.archive.c_str(), n); }
    if (!WallBlockOn()) edits.clear();
    return edits;
}
// the game's own model: what a draw's vertex buffer is known by, and the new bytes (made once, by the worker that reads the areas)
struct WallPoint { uint32_t v; std::vector<uint8_t> was, now; };
struct WallMesh { std::string name; uint32_t stride = 0; std::vector<WallPoint> pts; uint32_t vb = 0; bool told = false; };
std::vector<WallMesh> wall_game;
std::atomic<bool> wall_ready{false};
template <class M> void WallGame(const Area& a, const M& moves) {
    const std::vector<uint8_t> szs = RomFile("Archive/" + a.archive + ".szs");
    const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
    uint32_t key = 0;
    if (!Sarc(arc, files, key)) return;
    const auto it = files.find(SarcHash("World/MapActor/" + a.model + ".bch", key));
    if (it == files.end()) return;
    std::vector<uint8_t> raw(arc.begin() + it->second.first, arc.begin() + it->second.second);
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    int n = 0;
    const size_t before = wall_game.size();
    if (bch_load(&bf, raw.data(), raw.size()) == 0)
        n = WallScan(bf, a, moves, [&](const char* name, const BchMesh* m, uint32_t i, const std::vector<uint8_t>& nb) {
            const std::string what = a.archive + " " + name;   // (one mesh of each of these materials in these models)
            auto w = std::find_if(wall_game.begin(), wall_game.end(), [&](const WallMesh& x) { return x.name == what; });
            if (w == wall_game.end()) { wall_game.push_back({what, m->stride, {}, 0, false}); w = wall_game.end() - 1; }
            w->pts.push_back({i, {m->vertices + static_cast<size_t>(i) * m->stride, m->vertices + static_cast<size_t>(i + 1) * m->stride}, nb});
        });
    bch_free(&bf);
    std::fprintf(stderr, "albw: wall end: %s: %d of %zu points found in %zu meshes\n", a.archive.c_str(), n, std::size(moves), wall_game.size() - before);
}
void WallEndBuild(const std::vector<Area>& list) {
    const bool wall = WallEndOn(), rows = OwnRowsOn();
    if ((!wall && !rows) || wall_ready.load()) return;
    for (const Area& a : list) {
        if (a.course != 0 || a.wood >= 0) continue;
        if (wall && a.archive == kWallArea) WallGame(a, Wall16());
        if (rows && a.archive == kRowArea) WallGame(a, kRowMoves);
    }
    wall_ready = !wall_game.empty();
}
