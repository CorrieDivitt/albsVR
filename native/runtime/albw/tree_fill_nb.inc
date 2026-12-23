// TREEFILL (2026-12-22): PWR_ALBW_TREE_FILL=1 (default off): the half trees on Hyrule's area borders made whole. PWR_ALBW_TREE_SKIP=1 (default off):
// the one tree of the game's own FieldLight16 that stands in a neighbour's cliff is not drawn. Part of neighbours.cpp (included inside its namespace,
// before CutToSquare). The exported side is tree_fill_api.inc; the renderers' sides are ../pica_vk_native_fill.inc and pica_sw.c. No code taken from
// elsewhere (CutToSquare's and MakeWood's own reading of a mesh, again). Positions are numbers measured in research/evidence/TREELIST/trees.csv and
// TREE2; every triangle and vertex is read from the game's files at run time (all of Hyrule's trees are one model, moved: the gate tree of
// FieldLight16 is the one looked for). Nothing of it is stored here.
//   - trees our own cut slices: their triangles are spared in the copy of the area that has them whole (TreeFillSpared, from CutToSquare);
//   - trees no model has whole: the triangles no FieldLight model has at that place, as one mesh in world places (TreeFillBuild), drawn by our
//     own renderer (PWR_ALBW_NATIVE_NB=1 only).
// Left out on purpose (TREE2): (-116.96, 34.45) and (-74.46, 64.45), which stand inside a neighbour's higher cliff.
bool TreeFillOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_TREE_FILL"); const bool on = e && *e == '1';
        if (on) std::fprintf(stderr, "albw: tree fill: PWR_ALBW_TREE_FILL=1: the half trees on the area borders are made whole\n"); return on; }();
    return v;
}
bool TreeSkipOn() {
    static const bool v = [] { const char* e = std::getenv("PWR_ALBW_TREE_SKIP"); const bool on = e && *e == '1';
        if (on) std::fprintf(stderr, "albw: tree skip: PWR_ALBW_TREE_SKIP=1: trees of the game's own models that stand in next-door cliffs are not drawn\n"); return on; }();
    return v;
}
struct TfPlace { float x, y, z; };
struct TfSpare { float x, y, z; const char* area; };
constexpr TfPlace kTfBuild[] = {
    {-62.96f, 6.00f, -115.10f},
    {-62.96f, 6.00f, -109.05f},
    {-62.96f, 6.00f, -103.05f},
    {-32.46f, 0.00f, 37.45f},
    {-32.46f, 0.00f, 43.45f},
    {-32.46f, 0.00f, 49.45f},
    {-32.46f, 0.00f, 55.45f},
    {-32.46f, 0.00f, 61.45f},
    {-62.46f, 0.00f, 64.45f},
    {-30.96f, 0.00f, 34.45f},
    {-30.96f, 0.00f, 40.45f},
    {-30.96f, 0.00f, 46.45f},
    {-30.96f, 0.00f, 52.45f},
    {-30.96f, 0.00f, 58.45f},
    {-63.46f, 3.00f, -75.55f},
    {-63.46f, 3.00f, -69.55f},
    {-96.46f, 3.00f, -57.55f},
    {-96.46f, 3.00f, -51.55f},
    {-96.46f, 3.00f, -39.55f},
    {-96.46f, 3.00f, -33.55f},
    {-94.96f, 3.00f, -48.55f},
    {-94.96f, 3.00f, -42.55f},
    {-94.96f, 3.00f, -36.55f}};
constexpr TfSpare kTfSpare[] = {
    {-63.96f, 0.00f, -31.55f, "FieldLight16"},
    {-16.96f, 0.00f, -64.55f, "FieldLight11"},
    {6.04f, 0.00f, -64.55f, "FieldLight12"},
    {26.04f, 0.00f, -64.55f, "FieldLight12"},
    {30.54f, 0.00f, -64.55f, "FieldLight13"},
    {33.54f, 0.00f, -64.55f, "FieldLight13"},
    {36.54f, 0.00f, -64.55f, "FieldLight13"},
    {-63.96f, 0.00f, 28.45f, "FieldLight16"},
    {-0.96f, 0.00f, 32.45f, "FieldLight27"},
    {-95.96f, 0.00f, 34.45f, "FieldLight23"},
    {-95.96f, 0.00f, 40.45f, "FieldLight23"},
    {-95.96f, 0.00f, 46.45f, "FieldLight23"},
    {-95.96f, 0.00f, 52.45f, "FieldLight23"},
    {-0.96f, 0.00f, 38.45f, "FieldLight27"},
    {-32.46f, 0.00f, 67.45f, "FieldLight33"},
    {-59.96f, 6.00f, -97.05f, "FieldLight6"},
    {-57.46f, 3.00f, -63.55f, "FieldLight6"},
    {-63.96f, 0.00f, -49.55f, "FieldLight9"},
    {-63.96f, 0.00f, -43.55f, "FieldLight9"}};
constexpr TfSpare kTfSkip[] = {   // not drawn: the place, and the area whose own model has the tree there
    {-116.96f, 0.00f, 34.45f, "FieldLight16"}};
constexpr TfPlace kTfGate = {-72.96f, 0.f, 19.45f};   // the tree copied: whole, by the Kakariko gate, in FieldLight16's model
constexpr const char* kTfGateArea = "FieldLight16";

// the triangle middles in a hash of cells, for "is there one at this place"
struct TfPoints {
    std::map<std::array<int, 3>, std::vector<std::array<float, 3>>> cells;
    static std::array<int, 3> Cell(const std::array<float, 3>& p) { return {static_cast<int>(std::floor(p[0] * 2)), static_cast<int>(std::floor(p[1] * 2)), static_cast<int>(std::floor(p[2] * 2))}; }
    void Add(const std::array<float, 3>& p) { cells[Cell(p)].push_back(p); }
    bool Has(const std::array<float, 3>& p) const {
        const auto c = Cell(p);
        for (int i = -1; i <= 1; i++) for (int j = -1; j <= 1; j++) for (int k = -1; k <= 1; k++) {
            const auto it = cells.find({c[0] + i, c[1] + j, c[2] + k});
            if (it == cells.end()) continue;
            for (const auto& q : it->second) if (std::fabs(q[0] - p[0]) < .06f && std::fabs(q[1] - p[1]) < .06f && std::fabs(q[2] - p[2]) < .06f) return true;
        }
        return false;
    }
};
// one mesh of an area's model by its material's name: its points in world places, their bytes, its triangles and its vertex format
struct TfMesh { uint32_t stride = 0, pos = 0, sig = 0, indices = 0; std::vector<std::array<float, 3>> p; std::vector<uint8_t> bytes; std::vector<uint32_t> tri; bool plain = false; };
bool TfRead(const Area& a, const char* material, TfMesh& out) {
    const std::vector<uint8_t> szs = RomFile("Archive/" + a.archive + ".szs");
    const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
    uint32_t key = 0;
    if (!Sarc(arc, files, key)) return false;
    const auto f = files.find(SarcHash("World/MapActor/" + a.model + ".bch", key));
    if (f == files.end()) return false;
    std::vector<uint8_t> raw(arc.begin() + f->second.first, arc.begin() + f->second.second);
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    bool got = false;
    if (bch_load(&bf, raw.data(), raw.size()) == 0 && bf.model_count > 0) {
        const BchModel* md = &bf.models[0];
        std::vector<float> bones(static_cast<size_t>(md->bone_count + 1) * 12);
        bch_bone_world(md, reinterpret_cast<float(*)[12]>(bones.data()));
        for (int k = 0; k < md->mesh_count && !got; k++) {
            const BchMesh* m = &md->meshes[k];
            const char* name = m->material < md->material_count ? md->materials[m->material].name : nullptr;
            const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            if (!name || std::strcmp(name, material) || !pa || !m->vertices || !m->vertex_count) continue;
            const uint32_t nv = m->vertex_count;
            out.stride = m->stride; out.pos = pa->offset;
            out.plain = !pa->fixed && pa->type == BCH_TYPE_F32 && pa->components == 3 && pa->scale == 1.f;
            uint32_t h = 2166136261u;   // (the vertex format: what the shader's uniforms are made from)
            const auto mix = [&](const void* d, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(d)[i]) * 16777619u; };
            mix(&m->stride, 4); mix(m->position_offset, 12);
            for (int i = 0; i < m->attr_count; i++) {
                const BchAttrib& t = m->attrs[i];
                mix(&t.semantic, 1); mix(&t.type, 1); mix(&t.components, 1); mix(&t.fixed, 1); mix(&t.offset, 2); mix(&t.scale, 4);
                if (t.fixed) mix(t.fixed_value, 16);
            }
            out.sig = h;
            out.bytes.assign(m->vertices, m->vertices + static_cast<size_t>(nv) * m->stride);
            out.p.resize(nv);
            std::vector<std::array<float, 3>> local(nv);
            for (uint32_t i = 0; i < nv; i++) {
                float p[4];
                bch_vertex_attr(m, pa, i, p);
                local[i] = {p[0] + m->position_offset[0], p[1] + m->position_offset[1], p[2] + m->position_offset[2]};
                out.p[i] = {local[i][0] + a.x, local[i][1], local[i][2] + a.z};
            }
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                const auto index = [&](uint32_t e) { const uint32_t v = sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e]; return v < nv ? v : 0u; };
                if (sm->skinning) out.plain = false;   // (no tree mesh of Hyrule's is: a bone would need the normals turned too)
                if (sm->skinning == 2 && sm->bone_count && sm->bones[0] < md->bone_count) {
                    const float* w = &bones[static_cast<size_t>(sm->bones[0]) * 12];
                    for (uint32_t e = 0; e < sm->index_count; e++) {
                        const uint32_t v = index(e);
                        const auto& l = local[v];
                        out.p[v] = {w[0] * l[0] + w[1] * l[1] + w[2] * l[2] + w[3] + a.x, w[4] * l[0] + w[5] * l[1] + w[6] * l[2] + w[7], w[8] * l[0] + w[9] * l[1] + w[10] * l[2] + w[11] + a.z};
                    }
                }
                out.indices += sm->index_count;
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    const uint32_t v[3] = {index(t), index(t + 1), index(t + 2)};
                    if (v[0] != v[1] && v[1] != v[2] && v[0] != v[2]) out.tri.insert(out.tri.end(), v, v + 3);
                }
            }
            got = true;
        }
    }
    bch_free(&bf);
    return got;
}
std::array<float, 3> TfMiddle(const std::array<float, 3>& a, const std::array<float, 3>& b, const std::array<float, 3>& c) {
    return {(a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3};
}
// a mesh of the game's own to leave triangles out of: the vertices of those triangles, their bytes (what a draw's vertex buffer is known by)
struct TsMesh { std::string what; uint32_t stride = 0, indices = 0, last = 0, triangles = 0; std::vector<uint32_t> verts; std::vector<uint8_t> bytes, drop; bool told = false; };
// what TreeFillBuild makes, once (the worker that reads the areas; read only after areas_state is 2)
struct TfMade { std::vector<uint8_t> verts; std::vector<uint32_t> idx; uint32_t stride = 0, sig = 0; std::vector<uint8_t> area_ok;   // (area_ok: its tree mesh has the copied tree's format)
                std::map<std::string, TfPoints> spare; std::vector<TsMesh> skip; bool ready = false, skip_ready = false; };
TfMade tf;

void TfSkipAdd(const TfMesh& m, const std::string& what, const std::vector<uint32_t>& tris) {
    TsMesh s;
    s.what = what; s.stride = m.stride; s.indices = m.indices; s.triangles = static_cast<uint32_t>(tris.size() / 3);
    s.drop.assign(m.p.size(), 0);
    for (uint32_t v : tris) s.drop[v] = 1;
    for (uint32_t v = 0; v < m.p.size(); v++)
        if (s.drop[v]) { s.verts.push_back(v); s.last = v; s.bytes.insert(s.bytes.end(), m.bytes.begin() + static_cast<std::ptrdiff_t>(v) * m.stride, m.bytes.begin() + static_cast<std::ptrdiff_t>(v + 1) * m.stride); }
    if (s.triangles) tf.skip.push_back(std::move(s));
    std::fprintf(stderr, "albw: tree skip: %s: %zu triangles of its %u indices\n", what.c_str(), tris.size() / 3, m.indices);
}
void TreeFillBuild(const std::vector<Area>& list) {
    const bool fill = TreeFillOn(), skip = TreeSkipOn();
    if ((!fill && !skip) || tf.ready || tf.skip_ready) return;
    std::vector<TfMesh> mesh(list.size());
    int gate = -1;
    for (size_t i = 0; i < list.size(); i++) {
        if (list[i].course != 0 || list[i].wood >= 0) continue;
        if (!TfRead(list[i], "m_o_TreeLight", mesh[i])) continue;
        if (list[i].archive == kTfGateArea) gate = static_cast<int>(i);
    }
    if (gate < 0 || !mesh[gate].plain) { std::fprintf(stderr, "albw: tree fill: the tree to copy was not found in %s: nothing made\n", kTfGateArea); return; }
    const TfMesh& g = mesh[gate];
    // the gate tree: the pieces (triangles with corners at the same places) about its middle
    const uint32_t nv = static_cast<uint32_t>(g.p.size());
    std::vector<uint32_t> par(nv);
    std::map<std::array<int32_t, 3>, uint32_t> at;
    for (uint32_t i = 0; i < nv; i++)
        par[i] = at.try_emplace({static_cast<int32_t>(std::lround(g.p[i][0] * 64.f)), static_cast<int32_t>(std::lround(g.p[i][1] * 64.f)), static_cast<int32_t>(std::lround(g.p[i][2] * 64.f))}, i).first->second;
    for (size_t t = 0; t < g.tri.size(); t += 3) {
        const uint32_t r0 = UfFind(par, g.tri[t]);
        par[UfFind(par, g.tri[t + 1])] = r0;
        par[UfFind(par, g.tri[t + 2])] = r0;
    }
    std::vector<std::array<float, 4>> box(nv, {1e30f, -1e30f, 1e30f, -1e30f});
    for (uint32_t i = 0; i < nv; i++) {
        auto& b = box[UfFind(par, i)];
        b = {std::min(b[0], g.p[i][0]), std::max(b[1], g.p[i][0]), std::min(b[2], g.p[i][2]), std::max(b[3], g.p[i][2])};
    }
    std::vector<uint32_t> tree;
    for (size_t t = 0; t < g.tri.size(); t += 3) {
        const auto& b = box[UfFind(par, g.tri[t])];
        if (std::fabs((b[0] + b[1]) / 2 - kTfGate.x) < 2.6f && std::fabs((b[2] + b[3]) / 2 - kTfGate.z) < 2.6f)   // (the gate tree stands alone: nothing of another is within this)
            tree.insert(tree.end(), {g.tri[t], g.tri[t + 1], g.tri[t + 2]});
    }
    if (tree.size() / 3 < 500 || tree.size() / 3 > 600) { std::fprintf(stderr, "albw: tree fill: the gate tree is not where it was (%zu triangles): nothing made\n", tree.size() / 3); return; }
    const auto moved = [&](uint32_t v, float x, float y, float z) { return std::array<float, 3>{g.p[v][0] + x - kTfGate.x, g.p[v][1] + y - kTfGate.y, g.p[v][2] + z - kTfGate.z}; };
    const auto tree_at = [&](float x, float y, float z) {
        TfPoints r;
        for (size_t t = 0; t < tree.size(); t += 3) r.Add(TfMiddle(moved(tree[t], x, y, z), moved(tree[t + 1], x, y, z), moved(tree[t + 2], x, y, z)));
        return r;
    };
    if (skip) {
        for (const TfSpare& s : kTfSkip)
            for (size_t i = 0; i < list.size(); i++) {
                if (list[i].course != 0 || list[i].wood >= 0 || list[i].archive != s.area || mesh[i].p.empty()) continue;
                const TfPoints want = tree_at(s.x, s.y, s.z);
                std::vector<uint32_t> tris;
                const TfMesh& m = mesh[i];
                for (size_t t = 0; t < m.tri.size(); t += 3)
                    if (want.Has(TfMiddle(m.p[m.tri[t]], m.p[m.tri[t + 1]], m.p[m.tri[t + 2]]))) tris.insert(tris.end(), {m.tri[t], m.tri[t + 1], m.tri[t + 2]});
                char what[96];
                std::snprintf(what, sizeof what, "%s tree at %.2f %.2f", s.area, s.x, s.z);
                TfSkipAdd(m, what, tris);
                TfMesh sh;   // its shadow: the 4x4 patch of the model's shadow mesh about it (half a unit south)
                if (!TfRead(list[i], "m_shadow", sh)) continue;
                tris.clear();
                for (size_t t = 0; t < sh.tri.size(); t += 3) {
                    bool in = true;
                    for (int c = 0; c < 3; c++) in = in && std::fabs(sh.p[sh.tri[t + c]][0] - s.x) < 2.2f && std::fabs(sh.p[sh.tri[t + c]][2] - (s.z + .55f)) < 2.2f;
                    if (in) tris.insert(tris.end(), {sh.tri[t], sh.tri[t + 1], sh.tri[t + 2]});
                }
                std::snprintf(what, sizeof what, "%s shadow at %.2f %.2f", s.area, s.x, s.z);
                TfSkipAdd(sh, what, tris);
            }
        tf.skip_ready = !tf.skip.empty();
    }
    if (!fill) return;
    tf.stride = g.stride; tf.sig = g.sig;
    tf.area_ok.assign(list.size(), 0);
    int ok_areas = 0;
    for (size_t i = 0; i < list.size(); i++) { tf.area_ok[i] = !mesh[i].p.empty() && mesh[i].plain && mesh[i].sig == g.sig; ok_areas += tf.area_ok[i]; }
    for (const TfSpare& s : kTfSpare) {
        TfPoints& into = tf.spare[s.area];
        for (size_t t = 0; t < tree.size(); t += 3) into.Add(TfMiddle(moved(tree[t], s.x, s.y, s.z), moved(tree[t + 1], s.x, s.y, s.z), moved(tree[t + 2], s.x, s.y, s.z)));
    }
    // what the models already have near the places to build
    TfPoints have;
    for (const TfMesh& m : mesh)
        for (size_t t = 0; t < m.tri.size(); t += 3) {
            const auto c = TfMiddle(m.p[m.tri[t]], m.p[m.tri[t + 1]], m.p[m.tri[t + 2]]);
            for (const TfPlace& s : kTfBuild)
                if (std::fabs(c[0] - s.x) < 3.5f && std::fabs(c[2] - s.z) < 3.5f) { have.Add(c); break; }
        }
    for (const TfPlace& s : kTfBuild) {
        std::map<uint32_t, uint32_t> mine;
        uint32_t added = 0;
        for (size_t t = 0; t < tree.size(); t += 3) {
            if (have.Has(TfMiddle(moved(tree[t], s.x, s.y, s.z), moved(tree[t + 1], s.x, s.y, s.z), moved(tree[t + 2], s.x, s.y, s.z)))) continue;
            for (int c = 0; c < 3; c++) {
                const uint32_t v = tree[t + c];
                const auto [it, first] = mine.try_emplace(v, static_cast<uint32_t>(tf.verts.size() / tf.stride));
                if (first) {
                    const size_t o = tf.verts.size();
                    tf.verts.insert(tf.verts.end(), g.bytes.begin() + static_cast<std::ptrdiff_t>(v) * g.stride, g.bytes.begin() + static_cast<std::ptrdiff_t>(v + 1) * g.stride);
                    const auto p = moved(v, s.x, s.y, s.z);
                    std::memcpy(&tf.verts[o + g.pos], p.data(), 12);
                }
                tf.idx.push_back(it->second);
            }
            added++;
        }
        std::fprintf(stderr, "albw: tree fill: build at %.2f %.0f %.2f: %u of %zu triangles added\n", s.x, s.y, s.z, added, tree.size() / 3);
    }
    tf.ready = !tf.idx.empty();
    std::fprintf(stderr, "albw: tree fill: tree of %zu triangles from %s; %zu trees to build: %zu triangles, %zu points; %zu to spare from the cut; tree format as the copied one in %d areas\n",
                 tree.size() / 3, kTfGateArea, std::size(kTfBuild), tf.idx.size() / 3, tf.verts.size() / tf.stride, std::size(kTfSpare), ok_areas);
}
// CutToSquare: a triangle of a tree that this area's model has whole and another area's lacks (by its place)
bool TreeFillSpared(const Area& a, const std::vector<float>& x, const std::vector<float>& y, const std::vector<float>& z, const uint32_t* v) {
    if (!TreeFillOn()) return false;
    const auto it = tf.spare.find(a.archive);
    if (it == tf.spare.end()) return false;
    return it->second.Has({a.x + (x[v[0]] + x[v[1]] + x[v[2]]) / 3, (y[v[0]] + y[v[1]] + y[v[2]]) / 3, a.z + (z[v[0]] + z[v[1]] + z[v[2]]) / 3});
}
