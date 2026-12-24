// STRAIGHT2 (2026-12-23): PWR_ALBW_STRAIGHTEN (default off; =1: on). Part of neighbours.cpp (included inside its namespace, after wall_end.inc).
// Some buildings have their slant in their vertices (research/evidence/STRAIGHT1): the sanctuary's front leans north by 29 degrees. The listed meshes are
// sheared upright, z += tan(angle) * (y - base), so the foot does not move; the normals are left as authored unless asked. The same is done to our next-door copy
// (as its bytes are read), to the next-door copy of an actor's model (the church door) and, for the game's own models, to their vertices in the game's memory,
// found by their bytes when the renderer draws them (straighten_api.inc), and put back the same way when switched off. Bytes that are already straight (a saved
// state) are recognised, so nothing is sheared twice. Only our own numbers are written here; no game data, no code from elsewhere.
//   PWR_ALBW_STRAIGHTEN=1           on; View + D-pad down / up then shows the original / the straightened shape while playing
//   PWR_ALBW_STRAIGHTEN_NORMALS=1   the normals follow the shear too (the front is then lit a shade greyer; default: the authored ones, lit as before)
enum : int { kStraightShear };   // (front-only, for wedges: STRAIGHT1 section 3, not built)
// archive: the area; actor: nullptr = the area's terrain model, else World/Actor/<actor>.bch in the area's archive; material: nullptr = every mesh; place: an
// actor's place (the terrain's is the area's middle); lo..hi: the world box the rule takes; base: the height that stays put. A point takes the first rule it is in.
struct StraightRule { const char* archive; const char* actor; const char* material; float place[3]; float lo[3], hi[3]; float base, degrees; int mode; };
constexpr StraightRule kStraightRules[] = {
    // the sanctuary. The back and sides of its doorway recess were authored at about 15 degrees, not 29: their own rule, or they would tip the other way
    {"FieldLight11", nullptr, "m_sp_church_parts", {0, 0, 0}, {-11.35f, -.1f, -62.f}, {-8.65f, 2.3f, -60.5f}, 0.f, 15.f, kStraightShear},
    {"FieldLight11", nullptr, "m_sp_church_parts", {0, 0, 0}, {-15.f, -.1f, -64.7f}, {-5.f, 4.5f, -57.4f}, 0.f, 29.f, kStraightShear},
    {"FieldLight11", nullptr, "m_sp_church_wall", {0, 0, 0}, {-15.f, -.1f, -64.7f}, {-5.f, 4.5f, -57.4f}, 0.f, 29.f, kStraightShear},
    // the grass fringe round its foot: left alone, the upright wall would stand in front of it and hide it
    {"FieldLight11", nullptr, "m_o_grassAalp", {0, 0, 0}, {-15.f, -.1f, -64.7f}, {-5.f, .35f, -57.4f}, 0.f, 29.f, kStraightShear},
    // the church door (an actor), authored to lie against the slanted front
    {"FieldLight11", "DoorChurch", nullptr, {-10.f, 0.f, -58.5f}, {-12.f, -1.f, -61.f}, {-8.f, 3.f, -57.f}, 0.f, 29.f, kStraightShear},
};
std::atomic<int> straight_want{-1};   // -1: not read yet
std::atomic<unsigned> straight_switches{0};
bool StraightSwitchable() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_STRAIGHTEN"); const bool on = e && *e == '1';
    std::fprintf(stderr, "albw: straighten: PWR_ALBW_STRAIGHTEN=%d (1: the sanctuary and its door stand upright; View + D-pad down = original, D-pad up = straightened)\n", on ? 1 : 0); return on; }(); return v; }
bool StraightOn() { const int w = straight_want.load(); return w < 0 ? StraightSwitchable() : w != 0; }
bool StraightNormals() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_STRAIGHTEN_NORMALS"); return e && *e == '1'; }(); return v; }
bool StraightArea(const std::string& archive) {
    for (const StraightRule& r : kStraightRules) if (archive == r.archive) return true;
    return false;
}
struct StraightMesh { std::string name; uint32_t stride = 0; std::vector<uint8_t> was, now, other; bool told = false; };   // (other: straight with the other choice of normals)
std::vector<StraightMesh> straight_game;    // built once by ReadAreas, then read on the GX thread
std::atomic<bool> straight_ready{false};
// The listed meshes of a model's file bytes sheared in place. actor: nullptr for the terrain of the area `archive` whose middle is at ox, oz. Returns points moved
int StraightBytes(std::vector<uint8_t>& raw, const char* archive, const char* actor, float ox, float oz, bool normals, std::vector<StraightMesh>* out) {
    std::vector<const StraightRule*> mine;
    for (const StraightRule& r : kStraightRules)
        if ((actor ? r.actor && !std::strcmp(r.actor, actor) : !r.actor) && (!archive || !std::strcmp(r.archive, archive))) mine.push_back(&r);
    if (mine.empty()) return 0;
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0) { std::fprintf(stderr, "albw: straighten: %s: %s\n", actor ? actor : archive, bf.error); bch_free(&bf); return 0; }
    int total = 0;
    for (int mi = 0; mi < bf.model_count; mi++) {
        const BchModel* md = &bf.models[mi];
        std::vector<float> bones(static_cast<size_t>(md->bone_count + 1) * 12);
        bch_bone_world(md, reinterpret_cast<float(*)[12]>(bones.data()));
        for (int k = 0; k < md->mesh_count; k++) {
            const BchMesh* m = &md->meshes[k];
            const char* material = m->material < md->material_count ? md->materials[m->material].name : nullptr;
            std::vector<const StraightRule*> rules;
            for (const StraightRule* r : mine) if (!r->material || (material && !std::strcmp(material, r->material))) rules.push_back(r);
            const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            const BchAttrib* na = bch_mesh_attr(m, BCH_ATTR_NORMAL);
            if (rules.empty() || !pa || !m->vertices || !m->vertex_count) continue;
            if (pa->fixed || pa->type != BCH_TYPE_F32) { std::fprintf(stderr, "albw: straighten: %s mesh %d: its positions are not floats: left as it is\n", actor ? actor : archive, k); continue; }
            const uint32_t nv = m->vertex_count;
            std::vector<int> bone(nv, -1);   // (rigid sub-meshes: their points are in their bone's space)
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->skinning != 2 || !sm->bone_count || sm->bones[0] >= md->bone_count) continue;
                const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                for (uint32_t e = 0; e < sm->index_count; e++) {
                    const uint32_t v = sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                    if (v < nv) bone[v] = sm->bones[0];
                }
            }
            uint8_t* vb = raw.data() + (m->vertices - bf.data);
            const size_t bytes = static_cast<size_t>(nv) * m->stride;
            std::vector<uint8_t> was(vb, vb + bytes);
            int moved = 0;
            for (uint32_t i = 0; i < nv; i++) {
                float p[4], n[4] = {0, 0, 0, 0};
                bch_vertex_attr(m, pa, i, p);
                for (int c = 0; c < 3; c++) p[c] += m->position_offset[c];
                const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
                const float* w = bone[i] >= 0 ? &bones[static_cast<size_t>(bone[i]) * 12] : identity;
                const float* place = rules[0]->place;
                float at[3];
                for (int c = 0; c < 3; c++) at[c] = w[4 * c] * p[0] + w[4 * c + 1] * p[1] + w[4 * c + 2] * p[2] + w[4 * c + 3] + (actor ? place[c] : c == 0 ? ox : c == 2 ? oz : 0.f);
                const StraightRule* rule = nullptr;
                for (const StraightRule* r : rules)
                    if (at[0] >= r->lo[0] && at[0] <= r->hi[0] && at[1] >= r->lo[1] && at[1] <= r->hi[1] && at[2] >= r->lo[2] && at[2] <= r->hi[2]) { rule = r; break; }
                if (!rule) continue;
                const float t = std::tan(rule->degrees * 0.01745329252f), dz = t * (at[1] - rule->base);
                // the inverse of the bone's 3x3 (a turn about x in the door's)
                const float a = w[0], b = w[1], c = w[2], d = w[4], e = w[5], f = w[6], g = w[8], h = w[9], q = w[10];
                const float det = a * (e * q - f * h) - b * (d * q - f * g) + c * (d * h - e * g);
                if (std::fabs(det) < 1e-6f) continue;
                const float inv[9] = {(e * q - f * h) / det, (c * h - b * q) / det, (b * f - c * e) / det, (f * g - d * q) / det, (a * q - c * g) / det, (c * d - a * f) / det,
                                      (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det};
                uint8_t* v = vb + static_cast<size_t>(i) * m->stride;
                if (pa->components >= 3 && dz != 0.f) {
                    for (int cc = 0; cc < 3; cc++) {
                        const float moved_to = (p[cc] + inv[3 * cc + 2] * dz - m->position_offset[cc]) / pa->scale;
                        std::memcpy(v + pa->offset + 4 * cc, &moved_to, 4);
                    }
                    moved++;
                }
                if (normals && na && !na->fixed && na->type == BCH_TYPE_S8 && na->components >= 3 && na->scale != 0.f) {
                    bch_vertex_attr(m, na, i, n);
                    float nw[3];
                    for (int cc = 0; cc < 3; cc++) nw[cc] = w[4 * cc] * n[0] + w[4 * cc + 1] * n[1] + w[4 * cc + 2] * n[2];
                    nw[1] -= t * nw[2];
                    const float len = std::sqrt(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]), old = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    if (len < 1e-6f) continue;
                    for (int cc = 0; cc < 3; cc++) {
                        const float l = (inv[3 * cc] * nw[0] + inv[3 * cc + 1] * nw[1] + inv[3 * cc + 2] * nw[2]) * old / len;
                        const long s = std::lround(l / na->scale);
                        v[na->offset + cc] = static_cast<uint8_t>(static_cast<int8_t>(std::max(-127l, std::min(127l, s))));
                    }
                }
            }
            total += moved;
            if (out && std::memcmp(was.data(), vb, bytes)) {
                StraightMesh s;
                s.name = std::string(actor ? actor : archive) + " " + (material ? material : "?");
                s.stride = m->stride;
                s.was = std::move(was);
                s.now.assign(vb, vb + bytes);
                out->push_back(std::move(s));
            }
        }
    }
    bch_free(&bf);
    return total;
}
// ReadAreas: what the game's own models' vertices are, as authored and straight (built with the option off too: a saved state may hold straight ones)
void StraightBuild(const std::vector<Area>& list) {
    if (straight_ready.load()) return;
    StraightSwitchable();
    for (const Area& a : list) {
        if (a.course != 0 || a.wood >= 0 || !StraightArea(a.archive)) continue;
        const std::vector<uint8_t> szs = RomFile("Archive/" + a.archive + ".szs");
        const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
        std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
        uint32_t key = 0;
        if (!Sarc(arc, files, key)) continue;
        std::set<std::string> done;
        for (const StraightRule& r : kStraightRules) {
            if (a.archive != r.archive || !done.insert(r.actor ? r.actor : "").second) continue;
            const auto f = files.find(SarcHash(r.actor ? std::string("World/Actor/") + r.actor + ".bch" : "World/MapActor/" + a.model + ".bch", key));
            if (f == files.end()) { std::fprintf(stderr, "albw: straighten: %s: no model %s in its archive\n", a.archive.c_str(), r.actor ? r.actor : a.model.c_str()); continue; }
            std::vector<uint8_t> one(arc.begin() + f->second.first, arc.begin() + f->second.second), two = one;
            std::vector<StraightMesh> got, alt;
            const int moved = StraightBytes(one, r.archive, r.actor, a.x, a.z, StraightNormals(), &got);
            StraightBytes(two, r.archive, r.actor, a.x, a.z, !StraightNormals(), &alt);
            std::fprintf(stderr, "albw: straighten: %s %s: %d points to move in %zu meshes (normals %s)\n", a.archive.c_str(), r.actor ? r.actor : "terrain", moved, got.size(), StraightNormals() ? "sheared" : "as authored");
            for (size_t k = 0; k < got.size(); k++) {
                if (k < alt.size()) got[k].other = std::move(alt[k].now);
                straight_game.push_back(std::move(got[k]));
            }
        }
    }
    straight_ready = !straight_game.empty();
}
