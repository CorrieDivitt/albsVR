// ROOMWALL (2026-12-24): small rooms open towards the viewer. Part of neighbours.cpp, outside its namespace (after straighten_api.inc). No code taken from elsewhere.
//   PWR_ALBW_ROOM_OPEN=1|0   default 1: indoors and in small caves (one model, at most 36 units wide), table view only; 0: nothing is read and nothing left out
//   PWR_ALBW_ROOM_OPEN_TEST=<s>:<0|1>,...   a test: off and on at those seconds of this thread's clock
//   PWR_ALBW_ROOM_BLACK=1|0   default 1 (H94): in a room this covers, what nothing is drawn over is cleared black, not the VR sky's blue (pica_vk.c)
//   PWR_ALBW_CAVE_BLACK=1|0   default 1 (ROOMS2): the same black in houses and caves that hold no small room (big caves, caves of several rooms); 0: the blue strip above them
//   PWR_ALBW_ROOM_NICHE=1|0   default 1 (ROOMS2): the bright niche behind a window or door is left out while it is seen round its wall's end or over its top; 0: it floats there
//   PWR_ALBW_ROOM_RIM=1|0   default 1 (FAULTS4): a piece of the wall's decorated top that hangs over no floor goes with the side it lies on; 0: with any side (holes at the blacksmith's)
//   PWR_ALBW_ROOMS2_TEST=<s>:<0|1>,...   a test: both ROOMS2 switches off and on at those seconds
// The game draws a wall's inner face from one side only, so the wall nearest the viewer is already open. What stands in the way is the room model's wall TOP (a flat ring
// around the room), its corner posts, and the door's and windows' niches with their glow. All of it belongs to a side of the room:
//   side = the plane of tall upright faces with at least 90 % (a slanting one 98.5 %) of the floor on its inner side (the largest one per direction, 15-degree steps)
//   while the eye is behind a side: every triangle behind that plane but the floor's, and the trim that hangs on it (kRoomTrim), is left out of the draw;
//   a wall top inside every side yet over no floor (a corner between two rooms) is left out while any side is.
// One answer per game picture (both eyes): from the middle of the eyes (vr_camera.cpp), latched at the top screen's swap. Only the list of triangles handed to the renderer
// changes: the game's memory, its collision, people and things are untouched.
extern "C" int albw_vr_room_eye(float e[3]);   // vr_camera.cpp: 1 in the table view
extern "C" unsigned g_gsp_top_swaps;
extern "C" double albw_test_clock(double t0);
extern "C" unsigned pica_sky_dome_swap;   // pica.c: the picture the sky dome was last drawn in
namespace {
struct RoomSide { float dx, dz, off, area; int deg; float s0, s1, top; };   // (s0..s1: how far it runs along itself; top: how high)
struct RoomNiche { size_t side; bool floor; std::vector<std::array<float, 3>> at; };   // ROOMS2: what lies behind a window or door, outside its side
struct RoomMesh { uint32_t stride = 0; std::vector<uint8_t> verts; std::map<std::array<uint32_t, 3>, uint64_t> tri;   /* bits 0-31 the sides, 32-63 the niches */ std::string name; std::vector<uint32_t> at; bool told = false; };
struct Room { std::vector<RoomSide> sides; std::vector<RoomNiche> niches; std::vector<RoomMesh> meshes; int model = 0; };
struct RoomSet { std::string area; std::vector<Room> rooms; };
std::atomic<RoomSet*> room_set{nullptr};
std::atomic<uint32_t> room_want{0xFFFFFFFFu};   // the area in hand
bool RoomOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_ROOM_OPEN"); const bool m = !(e && *e == '0');
                    std::fprintf(stderr, "albw: room open: %s (PWR_ALBW_ROOM_OPEN=1|0: the side of a small room nearest the viewer is left out)\n", m ? "on" : "off"); return m; }(); return v; }
bool SwitchOn(const char* name, const char* what) { const char* e = std::getenv(name); const bool m = !(e && *e == '0'); std::fprintf(stderr, "albw: %s: %s\n", what, m ? "on" : "off"); return m; }
bool CaveBlackOn() { static const bool v = SwitchOn("PWR_ALBW_CAVE_BLACK", "cave black (PWR_ALBW_CAVE_BLACK=1|0: black, not the VR sky's colour, in houses and caves without a small room)"); return v; }
bool NicheOn() { static const bool v = SwitchOn("PWR_ALBW_ROOM_NICHE", "room niches (PWR_ALBW_ROOM_NICHE=1|0: a window's or door's bright niche seen round its wall's end is left out)"); return v; }
bool RimOn() { static const bool v = SwitchOn("PWR_ALBW_ROOM_RIM", "room rim (PWR_ALBW_ROOM_RIM=1|0: a wall top over no floor goes with the side it lies on, not with any side)"); return v; }
bool RoomTestOn(const char* list) {   // "<s>:<0|1>,...": the last one reached; 1 before the first
    if (!list) return true;
    const double t = albw_test_clock(0); int want = 1;
    for (const char* p = list; p && *p;) { char* q; const double at = std::strtod(p, &q); if (*q != ':') break; if (t >= at) want = std::atoi(q + 1); p = std::strchr(q, ','); if (p) p++; }
    return want != 0;
}
bool RoomTrim(const char* m) { for (const char* w : {"deco", "arch", "window", "rock", "noise", "cover", "photo", "Pole", "scoop"}) if (std::strstr(m, w)) return true; return false; }
using RoomTri = std::array<std::array<float, 3>, 3>;
void RoomNormal(const RoomTri& t, float n[3], float& area) {
    float a[3], b[3]; for (int c = 0; c < 3; c++) { a[c] = t[1][c] - t[0][c]; b[c] = t[2][c] - t[0][c]; }
    n[0] = a[1] * b[2] - a[2] * b[1]; n[1] = a[2] * b[0] - a[0] * b[2]; n[2] = a[0] * b[1] - a[1] * b[0];
    const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]); area = l / 2.f;
    for (int c = 0; c < 3; c++) n[c] /= std::max(l, 1e-9f);
}
void RoomBuild(std::vector<uint8_t> raw, RoomSet& set) {
    BchFile bf; std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0) { bch_free(&bf); return; }
    for (int mi = 0; mi < bf.model_count; mi++) {
        const BchModel* md = &bf.models[mi];
        std::vector<float> bones(static_cast<size_t>(md->bone_count + 1) * 12);
        bch_bone_world(md, reinterpret_cast<float(*)[12]>(bones.data()));
        struct One { const char* mat; const BchMesh* m; std::vector<std::array<uint32_t, 3>> ix; std::vector<RoomTri> t; };
        std::vector<One> all;
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (int k = 0; k < md->mesh_count; k++) {
            const BchMesh* m = &md->meshes[k];
            const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            if (!pa || pa->fixed || !m->vertices || !m->vertex_count) continue;
            One o; o.m = m; o.mat = m->material < md->material_count && md->materials[m->material].name ? md->materials[m->material].name : "?";
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                const float* w = sm->skinning == 2 && sm->bone_count && sm->bones[0] < md->bone_count ? &bones[static_cast<size_t>(sm->bones[0]) * 12] : nullptr;
                for (uint32_t e = 0; e + 2 < sm->index_count; e += 3) {
                    std::array<uint32_t, 3> v; RoomTri t; bool ok = true;
                    for (uint32_t c = 0; c < 3; c++) {
                        v[c] = sm->index_16bit ? static_cast<uint32_t>(ix[2 * (e + c)] | ix[2 * (e + c) + 1] << 8) : ix[e + c];
                        if (v[c] >= m->vertex_count) { ok = false; break; }
                        float p[4] = {0, 0, 0, 0}; bch_vertex_attr(m, pa, v[c], p);
                        for (int q = 0; q < 3; q++) p[q] += m->position_offset[q];
                        for (int q = 0; q < 3; q++) t[c][q] = w ? w[4 * q] * p[0] + w[4 * q + 1] * p[1] + w[4 * q + 2] * p[2] + w[4 * q + 3] : p[q];
                    }
                    if (!ok) continue;
                    for (const auto& p : t) for (int q = 0; q < 3; q++) { lo[q] = std::min(lo[q], p[q]); hi[q] = std::max(hi[q], p[q]); }
                    o.ix.push_back(v); o.t.push_back(t);
                }
            }
            if (!o.t.empty()) all.push_back(std::move(o));
        }
        const float wide = std::max(hi[0] - lo[0], hi[2] - lo[2]);
        if (all.empty() || wide < 9.f || wide > 36.f) continue;
        // the floor, and how high the upright faces reach
        std::vector<RoomTri> floor; std::vector<float> fa; float fsum = 0;
        std::vector<float> tops_y;
        for (const One& o : all) {
            if (std::strstr(o.mat, "shadow")) continue;
            for (const RoomTri& t : o.t) {
                float n[3], a; RoomNormal(t, n, a);
                const float y0 = std::min({t[0][1], t[1][1], t[2][1]}), y1 = std::max({t[0][1], t[1][1], t[2][1]});
                if (n[1] > .7f && y1 < .7f && y0 > -.3f) { floor.push_back(t); fa.push_back(a); fsum += a; }
                if (std::fabs(n[1]) < .3f && a > 1e-4f) tops_y.push_back(y1);
            }
        }
        if (fsum < 10.f || tops_y.empty()) continue;
        std::sort(tops_y.begin(), tops_y.end());
        const float top = tops_y[std::min(tops_y.size() - 1, static_cast<size_t>(static_cast<double>(tops_y.size()) * .98))];
        struct Cand { float a = 0, o = 0, s0 = 1e9f, s1 = -1e9f, y = -1e9f; };
        std::map<std::pair<int, long>, Cand> cand;
        for (const One& o : all) {
            if (std::strstr(o.mat, "shadow")) continue;
            for (const RoomTri& t : o.t) {
                float n[3], a; RoomNormal(t, n, a);
                if (std::fabs(n[1]) >= .3f || a <= 1e-4f || std::max({t[0][1], t[1][1], t[2][1]}) <= .5f * top) continue;
                const int k = (static_cast<int>(std::lround(std::atan2(n[2], n[0]) * 57.29577951f / 15.f)) + 24) % 24;
                const float dx = std::cos(static_cast<float>(k) * 15.f * 0.01745329252f), dz = std::sin(static_cast<float>(k) * 15.f * 0.01745329252f);
                const float off = ((t[0][0] + t[1][0] + t[2][0]) * dx + (t[0][2] + t[1][2] + t[2][2]) * dz) / 3.f;
                Cand& c = cand[{k, std::lround(off * 4.f)}]; c.a += a; c.o += a * off;
                for (const auto& p : t) { const float q = p[2] * dx - p[0] * dz; c.s0 = std::min(c.s0, q); c.s1 = std::max(c.s1, q); c.y = std::max(c.y, p[1]); }
            }
        }
        std::map<int, RoomSide> best;
        for (const auto& [key, c] : cand) {
            if (c.a < top) continue;
            RoomSide s; s.deg = key.first * 15; s.dx = std::cos(static_cast<float>(s.deg) * 0.01745329252f); s.dz = std::sin(static_cast<float>(s.deg) * 0.01745329252f); s.off = c.o / c.a; s.area = c.a; s.s0 = c.s0; s.s1 = c.s1; s.top = c.y;
            float in = 0;
            for (size_t i = 0; i < floor.size(); i++) { const RoomTri& t = floor[i]; if (((t[0][0] + t[1][0] + t[2][0]) * s.dx + (t[0][2] + t[1][2] + t[2][2]) * s.dz) / 3.f > s.off - .05f) in += fa[i]; }
            if (in < (key.first % 6 ? .985f : .9f) * fsum) continue;   // (a slanting one: all but all of it; the blacksmith's forge has a slanting step that is no side)
            const auto it = best.find(key.first);
            if (it == best.end() || it->second.area < s.area) best[key.first] = s;
        }
        if (best.size() < 3) continue;   // not a room
        Room room; room.model = mi;
        for (const auto& [k, s] : best) room.sides.push_back(s);
        size_t out = 0, seen = 0;
        for (const One& o : all) {
            RoomMesh rm; rm.stride = o.m->stride; rm.name = o.mat;
            const size_t nt = o.t.size(); seen += nt;
            // the pieces of the trim: triangles joined by a point (1/64 unit)
            std::vector<uint32_t> par(nt); for (uint32_t i = 0; i < nt; i++) par[i] = i;
            const bool trim = RoomTrim(o.mat);
            if (trim) {
                std::map<std::array<long, 3>, uint32_t> at;
                for (uint32_t i = 0; i < nt; i++) for (const auto& p : o.t[i]) {
                    const auto [it, first] = at.try_emplace({std::lround(p[0] * 64.f), std::lround(p[1] * 64.f), std::lround(p[2] * 64.f)}, i);
                    if (!first) { const uint32_t r = UfFind(par, it->second); par[UfFind(par, i)] = r; }
                }
            }
            std::vector<uint32_t> mask(nt, 0);
            std::vector<uint64_t> niche(nt, 0);
            const bool glow = std::strstr(o.mat, "ight") != nullptr;   // beams of light reach far out of a room: they stay
            for (size_t j = 0; !glow && j < room.sides.size() && j < 32; j++) {
                const RoomSide& s = room.sides[j];
                std::map<uint32_t, std::pair<float, float>> piece;   // how far in it reaches, how high
                for (uint32_t i = 0; i < nt; i++) {
                    const RoomTri& t = o.t[i]; float c = 0, in = -1e9f, y = -1e9f, back = 1e9f;
                    for (const auto& p : t) { const float d = p[0] * s.dx + p[2] * s.dz - s.off; c += d / 3.f; in = std::max(in, d); back = std::min(back, d); y = std::max(y, p[1]); }
                    if ((c < -.05f || (back < -.05f && in < .35f)) && y >= .55f) mask[i] |= 1u << j;
                    if (trim) { const auto [it, first] = piece.try_emplace(UfFind(par, i), in, y); if (!first) { it->second.first = std::max(it->second.first, in); it->second.second = std::max(it->second.second, y); } }
                }
                if (trim) {   // ROOMS2: a piece of the trim that reaches .7 and more behind this side and hangs on it: what of it lies behind is a niche
                    std::map<uint32_t, float> deep; std::map<uint32_t, size_t> made;   // (deep: how far behind; a corner post, past the side's end, is marked 1e9: no niche)
                    for (uint32_t i = 0; i < nt; i++) for (const auto& p : o.t[i]) { const float q = p[2] * s.dx - p[0] * s.dz; if (q < s.s0 || q > s.s1) deep[UfFind(par, i)] = 1e9f; }
                    for (uint32_t i = 0; i < nt; i++) for (const auto& p : o.t[i]) if (const auto end = deep.find(UfFind(par, i)); end == deep.end() || end->second < 1e8f) { const auto [it, first] = deep.try_emplace(UfFind(par, i), 0.f); it->second = std::min(it->second, p[0] * s.dx + p[2] * s.dz - s.off); }
                    for (uint32_t i = 0; i < nt; i++) {
                        const uint32_t root = UfFind(par, i); const float dp = deep[root]; const auto& pc = piece[root];
                        if (dp > -.7f || dp < -2.f || pc.first > .8f || pc.second <= .55f || pc.second > s.top) continue;
                        float c = 0, q = 0; for (const auto& p : o.t[i]) { c += (p[0] * s.dx + p[2] * s.dz - s.off) / 3.f; q += (p[2] * s.dx - p[0] * s.dz) / 3.f; }
                        if (c > -.05f || q < s.s0 || q > s.s1) continue;
                        auto it = made.find(root);
                        if (it == made.end()) { if (room.niches.size() >= 32) continue; it = made.emplace(root, room.niches.size()).first; room.niches.push_back({j, false, {}}); }
                        niche[i] |= 1ull << (32 + it->second);
                        for (const auto& p : o.t[i]) room.niches[it->second].at.push_back(p);
                    }
                }
                if (trim) for (uint32_t i = 0; i < nt; i++) { const auto& p = piece[UfFind(par, i)]; if (p.first < .8f && p.second > .55f) mask[i] |= 1u << j; }
            }
            if (std::strstr(o.mat, "FloorEntrance"))   // ROOMS2: the lit floor in a doorway, outside its side: out like a niche, but kept once the side itself is out (it marks the door, as before)
                for (size_t j = 0; j < room.sides.size() && room.niches.size() < 32; j++) {
                    const RoomSide& s = room.sides[j]; RoomNiche nc{j, true, {}}; const uint64_t bit = 1ull << (32 + room.niches.size());
                    for (uint32_t i = 0; i < nt; i++) {
                        float c = 0, q = 0; for (const auto& p : o.t[i]) { c += (p[0] * s.dx + p[2] * s.dz - s.off) / 3.f; q += (p[2] * s.dx - p[0] * s.dz) / 3.f; }
                        if (c > -.05f || q < s.s0 || q > s.s1) continue;
                        niche[i] |= bit; for (const auto& p : o.t[i]) nc.at.push_back(p);
                    }
                    if (!nc.at.empty()) room.niches.push_back(std::move(nc));
                }
            for (size_t i = 0; i < nt; i++) {   // behind two sides but beside only one (a door's niche between slanting sides): that one's
                if (!mask[i]) continue;
                const RoomTri& t = o.t[i]; const float x = (t[0][0] + t[1][0] + t[2][0]) / 3.f, z = (t[0][2] + t[1][2] + t[2][2]) / 3.f;
                uint32_t beside = 0;
                for (size_t j = 0; j < room.sides.size() && j < 32; j++) { const RoomSide& s = room.sides[j]; const float q = z * s.dx - x * s.dz; if ((mask[i] >> j & 1) && q > s.s0 - .3f && q < s.s1 + .3f) beside |= 1u << j; }
                if (beside) mask[i] = beside;
            }
            for (size_t i = 0; i < nt; i++) {
                if (mask[i]) continue;
                const RoomTri& t = o.t[i]; float n[3], a; RoomNormal(t, n, a);
                if (n[1] <= .7f || (t[0][1] + t[1][1] + t[2][1]) / 3.f <= .75f * top) continue;
                const float x = (t[0][0] + t[1][0] + t[2][0]) / 3.f, z = (t[0][2] + t[1][2] + t[2][2]) / 3.f;
                bool over = false;
                for (const RoomTri& f : floor) {
                    const float ux = f[1][0] - f[0][0], uz = f[1][2] - f[0][2], vx = f[2][0] - f[0][0], vz = f[2][2] - f[0][2], d = ux * vz - vx * uz;
                    if (std::fabs(d) < 1e-6f) continue;
                    const float u = ((x - f[0][0]) * vz - vx * (z - f[0][2])) / d, v = (ux * (z - f[0][2]) - (x - f[0][0]) * uz) / d;
                    if (u >= -.001f && v >= -.001f && u + v <= 1.001f) { over = true; break; }
                }
                if (!over) mask[i] = 0xFFFFFFFFu;
                if (!over && std::strstr(o.mat, "deco") && RimOn()) {   // FAULTS4: where a wall stands further in for a stretch (the blacksmith's left wall), its top is that side's, not every side's
                    size_t jn = 0; float dn = 1e9f;
                    for (size_t j = 0; j < room.sides.size() && j < 32; j++) { const RoomSide& s = room.sides[j]; const float d = std::fabs(x * s.dx + z * s.dz - s.off); if (d < dn) { dn = d; jn = j; } }
                    if (dn < .5f) mask[i] = 1u << jn;
                }
            }
            for (size_t i = 0; i < nt; i++) if (mask[i] || niche[i]) { rm.tri[o.ix[i]] |= mask[i] | niche[i]; out++; }
            if (rm.tri.empty()) continue;
            const uint8_t* vb = raw.data() + (o.m->vertices - bf.data);
            rm.verts.assign(vb, vb + static_cast<size_t>(o.m->vertex_count) * o.m->stride);
            room.meshes.push_back(std::move(rm));
        }
        std::string text; char b[64];
        for (const RoomSide& s : room.sides) { std::snprintf(b, sizeof b, " %d:%.2f", s.deg, s.off); text += b; }
        std::fprintf(stderr, "albw: room open: %s: a room %.1f x %.1f, %zu sides (inward degrees:place)%s; %zu of %zu triangles belong to a side, in %zu meshes; %zu niches\n",
                     set.area.c_str(), hi[0] - lo[0], hi[2] - lo[2], room.sides.size(), text.c_str(), out, seen, room.meshes.size(), room.niches.size());
        set.rooms.push_back(std::move(room));
    }
    bch_free(&bf);
}
void RoomArea(uint32_t word) {   // a thread of its own: about 0.1 s an area
    static const char* const course[] = {nullptr, nullptr, "IndoorLight", "IndoorDark", "CaveLight", "CaveDark"};
    const uint32_t c = word >> 24, a = (word & 0xFFFFFF) + 1;
    auto* set = new RoomSet;   // (kept: a draw may still be reading the last one; a few hundred KB an area visited)
    if (c < 6 && course[c] && a < 100) {
        set->area = course[c] + std::to_string(a);
        const std::vector<uint8_t> szs = RomFile("Archive/" + set->area + ".szs"), arc = Yaz0(szs.data(), szs.size());
        std::map<uint32_t, std::pair<uint32_t, uint32_t>> files; uint32_t key = 0;
        if (Sarc(arc, files, key))
            for (const auto& [h, f] : files)
                if (f.second - f.first > 20000 && !std::memcmp(arc.data() + f.first, "BCH", 4)) RoomBuild(std::vector<uint8_t>(arc.begin() + f.first, arc.begin() + f.second), *set);
        if (set->rooms.size() > 1 && c >= 4) {   // caves of several rooms: where each model stands in the world has not been read
            std::fprintf(stderr, "albw: room open: %s: %zu rooms, left as it is\n", set->area.c_str(), set->rooms.size()); set->rooms.clear();
        } else
        if (set->rooms.empty()) std::fprintf(stderr, "albw: room open: %s: no small room in it, left as it is\n", set->area.c_str());
    }
    if (room_want.load() == word) room_set.store(set, std::memory_order_release);
}
std::atomic<int> room_black{0};   // the picture in hand is of a small room, with no sky dome in it
}  // namespace
// pica_vk.c, the VR sky clear: 1 = black instead of the sky's colour
extern "C" int albw_room_black(void) {
    static const bool on = [] { const char* e = std::getenv("PWR_ALBW_ROOM_BLACK"); const bool m = !(e && *e == '0');
                                std::fprintf(stderr, "albw: room black: %s (PWR_ALBW_ROOM_BLACK=1|0: black, not the VR sky's colour, round a small room)\n", m ? "on" : "off"); return m; }();
    return on && room_black.load() != 0;
}
// pica_sw.c, an indexed triangle list of the game's own, idx its vertex numbers (GX thread): the triangles of the sides the viewer is behind taken out; the new count
extern "C" uint32_t albw_room_open(uint32_t* idx, uint32_t n, uint32_t vb, uint32_t stride) {
    if (!RoomOn() || !vb) return n;
    if (const int st = areas_state.load(); st != 2) {
        // H94: the areas are first asked for outdoors (FrameHook). A quick state loaded in a house in a new process never got there, and no room opened: ask indoors too
        const uint32_t m = st == 0 && k_region_state(0x709DF8) ? rd32(0x709DF8) : 0;
        const uint32_t course = m && k_region_state(m) && k_region_state(m + 0x1F) ? rd32(m + 0x18) & 0xFF : 0;
        if (course >= 2 && course <= 5 && !areas_state.exchange(1)) { std::fprintf(stderr, "albw: room open: indoors before the areas were read: reading them now\n"); std::thread(ReadAreas).detach(); }
        return n;
    }
    static unsigned swap = 0xFFFFFFFFu; static uint32_t area = 0xFFFFFFFFu, hidden[8] = {0}, nout[8] = {0}; static bool live = false;
    if (swap != g_gsp_top_swaps) {   // once a picture
        swap = g_gsp_top_swaps;
        const uint32_t sm = k_region_state(0x709DF8) ? rd32(0x709DF8) : 0;
        const uint32_t word = sm && k_region_state(sm) && k_region_state(sm + 0x1F) ? (rd32(sm + 0x18) & 0xFF) << 24 | (rd32(sm + 0x1C) & 0xFFFFFF) : 0xFFFFFFFEu;
        if (word != area) { area = word; room_want.store(word); room_set.store(nullptr); for (uint32_t& h : hidden) h = 0; for (uint32_t& h : nout) h = 0; if ((word >> 24) >= 2 && (word >> 24) <= 5) std::thread(RoomArea, word).detach(); }
        const RoomSet* s = room_set.load(std::memory_order_acquire);
        float e[3]; const bool eye = s && !s->rooms.empty() && albw_vr_room_eye(e) != 0;
        live = eye;
        static const char* test2 = std::getenv("PWR_ALBW_ROOMS2_TEST");
        const bool fix2 = RoomTestOn(test2);
        {   // ROOMS2: nothing the game draws covers what lies above a big cave: its own camera never looks there
            const bool cave = s && s->rooms.empty() && CaveBlackOn() && fix2;
            static const RoomSet* told = nullptr; if (cave && told != s) { told = s; std::fprintf(stderr, "albw: cave black: %s: no small room, cleared black (unless it draws the sky dome)\n", s->area.c_str()); }
            const bool unread = !s && (word >> 24) >= 2 && (word >> 24) <= 5 && CaveBlackOn() && fix2;   // indoors, the area's data not read yet: black too, not a moment of blue
            room_black.store((cave || unread) && swap - pica_sky_dome_swap > 3u ? 1 : 0);
        }
        if (s && !s->rooms.empty()) room_black.store(swap - pica_sky_dome_swap > 3u ? 1 : 0);   // (a room that draws the sky dome keeps the blue)
        static const char* test = std::getenv("PWR_ALBW_ROOM_OPEN_TEST");
        if (live && test) live = RoomTestOn(test);
        if (live)
            for (size_t r = 0; r < s->rooms.size() && r < 8; r++) {
                uint32_t h = 0;
                for (size_t j = 0; j < s->rooms[r].sides.size() && j < 32; j++) {
                    const RoomSide& w = s->rooms[r].sides[j]; const float d = e[0] * w.dx + e[2] * w.dz - w.off;   // out once behind it, back once 0.3 inside
                    if (d < 0.f || (d < .3f && (hidden[r] >> j & 1))) h |= 1u << j;
                }
                if (h != hidden[r]) { static int told = 0; if (told++ < 60) std::fprintf(stderr, "albw: room open: %s room %zu: sides out %x -> %x, eye %.2f %.2f %.2f (picture %u)\n", s->area.c_str(), r, hidden[r], h, e[0], e[1], e[2], swap); hidden[r] = h; }
                uint32_t nh = 0;   // ROOMS2: a niche is out while the line from the eye to any point of it crosses its side past the wall's end or over its top (.35 early for the two eyes, back .35 later)
                for (size_t j = 0; j < s->rooms[r].niches.size() && NicheOn() && fix2; j++) {
                    const RoomNiche& nc = s->rooms[r].niches[j]; const RoomSide& w = s->rooms[r].sides[nc.side]; const float de = e[0] * w.dx + e[2] * w.dz - w.off, m = nout[r] >> j & 1 ? .7f : .35f;
                    bool gone = de <= 0.f && !nc.floor;
                    if (nc.floor && (hidden[r] >> nc.side & 1)) continue;
                    for (const auto& p : nc.at) {
                        if (gone) break;
                        const float dp = std::min(p[0] * w.dx + p[2] * w.dz - w.off, 0.f), f = de / (de - dp), qe = e[2] * w.dx - e[0] * w.dz, qp = p[2] * w.dx - p[0] * w.dz, q = qe + f * (qp - qe), y = e[1] + f * (p[1] - e[1]);
                        gone = q < w.s0 + m || q > w.s1 - m || y > w.top - m;
                    }
                    if (gone) nh |= 1u << j;
                }
                if (nh != nout[r]) { static int told = 0; if (told++ < 60) std::fprintf(stderr, "albw: room niches: %s room %zu: out %x -> %x, eye %.2f %.2f %.2f (picture %u)\n", s->area.c_str(), r, nout[r], nh, e[0], e[1], e[2], swap); nout[r] = nh; }
            }
    }
    if (!live) return n;
    RoomSet* s = room_set.load(std::memory_order_acquire);
    if (!s) return n;
    for (size_t r = 0; r < s->rooms.size() && r < 8; r++) {
        const uint64_t h = hidden[r] | static_cast<uint64_t>(nout[r]) << 32;
        if (!h) continue;
        for (RoomMesh& m : s->rooms[r].meshes) {
            const uint32_t len = static_cast<uint32_t>(m.verts.size());
            if (m.stride != stride || !WallReadable(vb) || !WallReadable(vb + len - 1)) continue;
            const bool known = std::find(m.at.begin(), m.at.end(), vb) != m.at.end();
            const uint32_t part = std::min(len, 96u);
            if (std::memcmp(g_mem + vb, m.verts.data(), part) || std::memcmp(g_mem + vb + len - part, m.verts.data() + len - part, part)) continue;
            if (!known) { if (std::memcmp(g_mem + vb, m.verts.data(), len)) continue; if (m.at.size() < 16) m.at.push_back(vb); }
            uint32_t out = 0;
            for (uint32_t t = 0; t + 2 < n; t += 3) {
                const std::array<uint32_t, 3> v = {idx[t], idx[t + 1], idx[t + 2]};
                const auto it = m.tri.find(v);
                if (it != m.tri.end() && (it->second & h)) continue;
                idx[out] = v[0]; idx[out + 1] = v[1]; idx[out + 2] = v[2]; out += 3;
            }
            if (out < n - n % 3 && !m.told) { m.told = true; std::fprintf(stderr, "albw: room open: %s %s: %u of %u triangles left out (vertex buffer %08x)\n", s->area.c_str(), m.name.c_str(), (n - out) / 3, n / 3, vb); }
            n = out;
            if (!n) return 0;
        }
    }
    return n;
}
