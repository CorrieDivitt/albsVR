// LIGHT3 (2026-12-24): every next-door area in its own light. Part of neighbours.cpp (included inside its namespace, after objects_nb.inc). Evidence: research/evidence/LIGHT3.
// No code taken from elsewhere; game facts read off the game's own code and files (USA addresses).
//
// The game lights a scene from World/Byaml/SceneEnv.byaml: "Common", under the course's entry ("FieldLight"), under the area's ("FieldLight3"); a switched
// entry ("<course>_SW", "<area>_SW") whose event flag stands as asked takes the place of the course's or the area's own; e.g. FieldLight_SW: the morning light while event 110 is not set. Each gives the colour around (amb) and light
// files bg0..bg2; a scene's lights take places of a table of 51 light sets, a terrain's materials the sets base+0..2.
// The land we draw from a record keeps the colours of the moment it was recorded, so binding another set later (LIGHTSET1) did not show.
// PWR_ALBW_AREA_LIGHT=1 (default; 0 = off; needs PWR_ALBW_NEIGHBOUR_LIGHTSET=1): a copy's sets are worked out from that file for ITS area and the story's flags, written to free
//   places of the table, and the copy bound to them; when they change (a flag), the record's colours are taken again from the game's own draw of the copy. The still objects' records
//   are made again when the lights they were made with change.
// PWR_ALBW_LIGHT_LOG=1: the table's sets and the scene's, a line at each change.
constexpr uint32_t kAlBase = kBlock + 0x1400u, kAlSize = 0xC8u;   // (behind the scratch strings; 15 of them end at +0x1FB8, the object table begins at +0x2000)
constexpr int kAlGroups = 5, kAlFirst = 30, kAlSets = 51;
static_assert(kAlBase + kAlGroups * 3 * kAlSize <= kBlock + 0x2000u, "the light sets end where the object table begins");

bool AreaLightOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_AREA_LIGHT"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: area light: PWR_ALBW_AREA_LIGHT=%d (1: every next-door area in its own light)\n", on ? 1 : 0); return on; }(); return v && LightSetOn(); }
bool LightLog() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_LIGHT_LOG"); return e && *e == '1'; }(); return v; }

struct AlEntry { std::string bg[3]; float amb[3]; bool has_amb = false; int scope = 0, flag = 0; bool want = false; };
struct AlDef { std::string bg[3]; float amb[3] = {0, 0, 0};
    bool operator==(const AlDef& o) const { return bg[0] == o.bg[0] && bg[1] == o.bg[1] && bg[2] == o.bg[2] && !std::memcmp(amb, o.amb, sizeof amb); } };
struct AlLight { uint32_t col[4] = {0, 0, 0, 0}; float dir[3] = {0, -1, 0}; bool ok = false; };
std::map<std::string, std::vector<AlEntry>> al_file;
std::map<std::string, AlLight> al_light;
struct AlGroup { AlDef def; bool used = false, bad = false; unsigned last = 0; } al_group[kAlGroups];
struct AlSlot { uint32_t stamp = 0; int group = -1; unsigned bound = 0; bool fresh = false; bool good = false; AlDef def; } al_slot[64];   // (CROSSCOST: good: the record holds def's colours)
// CROSSCOST (2026-12-24): at every crossing the game sets the base of all models to 0, so each copy is bound again; that alone took the colours of ~40 records again although the light
//   was the same, and the objects' records were made again for a difference in words nobody lights with. PWR_ALBW_LIGHT_KEEP=1 (default; 0: as LIGHT3): a record is taken again only when
//   the light's values are others than those it was made with, and the copies are asked for two a frame, nearest first.
bool AlKeep() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_LIGHT_KEEP"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: area light: PWR_ALBW_LIGHT_KEEP=%d (1: a record's colours are taken again only when the light's values changed)\n", on ? 1 : 0); return on; }(); return v; }
std::vector<std::pair<float, int>> al_queue;   // (the farthest first)
std::atomic<int> al_left[64];                  // the renderer's last round: draws whose colours it could not take
std::atomic<uint32_t> al_ask[64];   // the renderer is to take the slot's colours again: the stamp (0: no)

uint32_t AlManager() {   // the light manager (the global 001D74E8 and 0016B8DC read): +0x10 the sets' registers, +0x284 the 51 places
    const uint32_t G = rd32(Rel(0x0070BB18u));
    return G >= 0x00100000u && k_region_state(G) && k_region_state(G + 0xFA8) ? G : 0;
}
void AlRead() {
    static bool done = false; if (done) return; done = true;
    const std::vector<uint8_t> raw = RomFile("World/Byaml/SceneEnv.byaml");
    if (raw.empty()) { std::fprintf(stderr, "albw: area light: no SceneEnv.byaml: off\n"); return; }
    const Byaml b(raw);
    std::vector<std::string> names = {"Common"};
    for (const char* c : {"FieldLight", "FieldDark"}) for (int n = 0; n <= 45; n++) { const std::string s = std::string(c) + (n ? std::to_string(n) : ""); names.push_back(s); names.push_back(s + "_SW"); }
    for (const std::string& nm : names) {
        int t; uint32_t v;
        if (!b.Get(b.Root(), nm.c_str(), t, v)) continue;
        for (const auto& [it, iv] : b.Items(v)) {
            AlEntry e; int kt; uint32_t kv;
            const char* keys[3] = {"bg0", "bg1", "bg2"};
            for (int j = 0; j < 3; j++) if (b.Get(iv, keys[j], kt, kv)) e.bg[j] = b.Str(kt, kv);
            if (b.Get(iv, "amb", kt, kv)) { const auto a = b.Items(kv); if (a.size() == 3) { e.has_amb = true; for (int j = 0; j < 3; j++) e.amb[j] = Byaml::Num(a[j].first, a[j].second); } }
            if (b.Get(iv, "sw", kt, kv)) { const auto a = b.Items(kv); if (a.size() == 4) { e.scope = static_cast<int>(a[0].second); e.flag = static_cast<int>(a[1].second); e.want = a[3].second != 0; } }
            al_file[nm].push_back(e);
        }
    }
    std::fprintf(stderr, "albw: area light: SceneEnv: %zu entries of the overworld's read\n", al_file.size());
}
const AlLight& AlLightOf(const std::string& f) {
    const auto it = al_light.find(f);
    if (it != al_light.end()) return it->second;
    AlLight l; const std::vector<uint8_t> d = RomFile("World/Environment/LightSet/" + f);
    auto u = [&](size_t o) { return o + 4 <= d.size() ? U32(&d[o]) : 0u; };
    if (d.size() > 0x44 && !std::memcmp(d.data(), "BCH", 4)) {
        const uint32_t mo = u(8), L = mo + u(mo + u(mo + 60));
        if (L + 0x74 <= d.size() && d[L + 0x28] == 9 && d[L + 0x29]) { std::memcpy(l.col, &d[L + 0x30], 16); std::memcpy(l.dir, &d[L + 0x40], 12); l.ok = true; }
    }
    if (!l.ok) std::fprintf(stderr, "albw: area light: %s is not a directional light we can take: areas with it keep the scene's light\n", f.c_str());
    return al_light[f] = l;
}
bool AlDefOf(const CPU& at, const std::string& area, AlDef& d) {
    AlRead();
    if (al_file.empty()) return false;
    const std::string course = area.substr(0, area.find_first_of("0123456789"));
    auto over = [&](const AlEntry& e) { for (int j = 0; j < 3; j++) if (!e.bg[j].empty()) d.bg[j] = e.bg[j]; if (e.has_amb) std::memcpy(d.amb, e.amb, sizeof d.amb); };
    auto entry = [&](const std::string& n) -> const AlEntry* { const auto it = al_file.find(n); return it != al_file.end() && !it->second.empty() ? &it->second[0] : nullptr; };
    const AlEntry* level[3] = {entry("Common"), entry(course), entry(area)};
    int at_level = 0; const AlEntry* sw = nullptr;   // (the game keeps those that hold on a stack, the last one counts: 00273210)
    for (int l = 1; l <= 2; l++) { const auto it = al_file.find((l == 1 ? course : area) + "_SW"); if (it != al_file.end()) for (const AlEntry& e : it->second) if (e.flag && e.scope == 4 && NFlag(at, e.scope, e.flag) == e.want) { sw = &e; at_level = l; } }
    if (sw) level[at_level] = sw;   // (it stands in for the entry of its own level: 0027355C, 00272C20; seen: FieldLight3 keeps its own light in the morning)
    for (const AlEntry* e : level) if (e) over(*e);
    for (int j = 0; j < 3; j++) if (!AlLightOf(d.bg[j]).ok) return false;
    return true;
}
// the lights of a base's three sets as they are now, in one number (0: none)
uint32_t AlHash(int32_t base) {
    const uint32_t G = AlManager(); if (!G || base < 0 || base + 3 > kAlSets) return 0;
    uint32_t h = 2166136261u; auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    for (int j = 0; j < 3; j++) {
        const uint32_t e = G + 0x284 + static_cast<uint32_t>(base + j) * 0x38, L = rd32(e);
        if (L < 0x00100000u || !k_region_state(L + 0x50) || !rd32(L)) { mix(0); continue; }
        const uint32_t arr = rd32(L + 8), l = arr >= 0x00100000u && k_region_state(arr) ? rd32(arr) : 0;
        if (l < 0x00100000u || !k_region_state(l + 0x4C)) { mix(1); continue; }
        for (uint32_t o = 0x30; o < 0x4C; o += 4) mix(rd32(l + o));
        for (uint32_t o = 0x18; o < 0x24; o += 4) mix(rd32(e + o));
    }
    return h ? h : 1;
}
// the same three sets' values (CROSSCOST)
AlVals AlValsOf(int32_t base) {
    AlVals v; const uint32_t G = AlManager(); if (!G || base < 0 || base + 3 > kAlSets) return v;
    v.ok = true;
    for (int j = 0; j < 3; j++) {
        const uint32_t e = G + 0x284 + static_cast<uint32_t>(base + j) * 0x38, L = rd32(e);
        if (L < 0x00100000u || !k_region_state(L + 0x50) || !rd32(L)) continue;
        const uint32_t arr = rd32(L + 8), l = arr >= 0x00100000u && k_region_state(arr) ? rd32(arr) : 0;
        if (l < 0x00100000u || !k_region_state(l + 0x4C)) continue;
        v.set[j] = 1; std::memcpy(v.col[j], g_mem + l + 0x30, 16); std::memcpy(v.dir[j], g_mem + l + 0x40, 12); std::memcpy(v.amb[j], g_mem + e + 0x18, 12);
    }
    return v;
}
bool AlSame(const AlVals& a, const AlVals& b) {   // (within one step of a colour, and of the light directions' 11 bits)
    if (a.ok != b.ok) return false;
    for (int j = 0; j < 3; j++) {
        if (a.set[j] != b.set[j]) return false;
        for (int i = 0; i < 16; i++) if (std::abs(static_cast<int>(a.col[j][i]) - static_cast<int>(b.col[j][i])) > 1) return false;
        for (int i = 0; i < 3; i++) if (!(std::fabs(a.dir[j][i] - b.dir[j][i]) < .001f) || !(std::fabs(a.amb[j][i] - b.amb[j][i]) < .004f)) return false;
    }
    return true;
}
void AlValsLog(const char* what, const AlVals& a) {
    std::string s; char b[200];
    for (int j = 0; j < 3; j++) {
        std::snprintf(b, sizeof b, " [%d", a.set[j]); s += b; for (int i = 0; i < 16; i++) { std::snprintf(b, sizeof b, "%s%02x", i % 4 ? "" : " ", a.col[j][i]); s += b; }
        std::snprintf(b, sizeof b, " dir %.6f %.6f %.6f around %.6f %.6f %.6f]", a.dir[j][0], a.dir[j][1], a.dir[j][2], a.amb[j][0], a.amb[j][1], a.amb[j][2]); s += b; }
    std::fprintf(stderr, "albw: light log: %s:%s\n", what, s.c_str());
}
// a group's three sets in the table's places (written once, and again when the game has emptied them)
bool AlWrite(int g) {
    const uint32_t G = AlManager(); if (!G) return false;
    AlGroup& gr = al_group[g];
    for (int j = 0; j < 3; j++) {
        const uint32_t L = kAlBase + static_cast<uint32_t>(g * 3 + j) * kAlSize, l = L + 0x54, e = G + 0x284 + static_cast<uint32_t>(kAlFirst + g * 3 + j) * 0x38;
        const uint32_t was = rd32(e);
        if (was && was != L) { if (!gr.bad) std::fprintf(stderr, "albw: area light: place %d of the light table is taken by the game (%08x): group %d not used\n", kAlFirst + g * 3 + j, was, g); gr.bad = true; return false; }
        const AlLight& a = AlLightOf(gr.def.bg[j]);
        if (was == L && rd32(l + 0x34) == a.col[1] && !std::memcmp(g_mem + l + 0x40, a.dir, 12) && !std::memcmp(g_mem + e + 0x18, gr.def.amb, 12)) { g_mem[e + 0x15] = 1; continue; }
        std::memset(g_mem + L, 0, kAlSize);
        wr32(L, 1); wr32(L + 4, 1); wr32(L + 8, L + 0xC); wr32(L + 0xC, l); g_mem[L + 0x50] = 3;
        g_mem[l + 0x28] = 9; g_mem[l + 0x29] = 1;
        std::memcpy(g_mem + l + 0x30, a.col, 16); std::memcpy(g_mem + l + 0x40, a.dir, 12);
        std::memset(g_mem + e, 0, 0x38);
        const float one = 1.f;
        for (uint32_t o : {0x18u, 0x28u}) { std::memcpy(g_mem + e + o, gr.def.amb, 12); std::memcpy(g_mem + e + o + 12, &one, 4); }
        g_mem[e + 0x14] = g_mem[e + 0x15] = g_mem[e + 0x16] = 1;
        wr32(e, L);
    }
    return true;
}
int AlGroupOf(const AlDef& d) {
    for (int g = 0; g < kAlGroups; g++) if (al_group[g].used && !al_group[g].bad && al_group[g].def == d) { al_group[g].last = frame_no; return g; }
    for (int g = 0; g < kAlGroups; g++) {
        if (al_group[g].bad || (al_group[g].used && frame_no - al_group[g].last < 120)) continue;
        al_group[g].def = d; al_group[g].used = true; al_group[g].last = frame_no;
        if (!AlWrite(g)) continue;
        std::fprintf(stderr, "albw: area light: sets %d..%d: %s %s %s, around %.3f %.3f %.3f (frame %u)\n", kAlFirst + g * 3, kAlFirst + g * 3 + 2, d.bg[0].c_str(), d.bg[1].c_str(), d.bg[2].c_str(), d.amb[0], d.amb[1], d.amb[2], frame_no);
        return g;
    }
    return -1;
}
// the base for a copy of this area (-1: the game's own terrain's, as before)
int32_t AreaLightBase(const CPU& at, const Area& a) {
    if (!AreaLightOn() || !AlManager()) return -1;
    float title_at[3]; if (albw_vr_title_map(title_at)) return -1;   // (H93: the title scene lights the whole map with the common light: the copies keep the game's own)
    AlDef d;
    if (!AlDefOf(at, a.archive, d)) return -1;
    const int g = AlGroupOf(d);
    return g < 0 ? -1 : kAlFirst + g * 3;
}
void AlLogFrame(const CPU& at) {
    static std::string was; static int area_was = -2;
    const uint32_t G = AlManager(); if (!G) return;
    std::string s; char b[400];
    const uint32_t f74 = rd32(G + 0xF74), n = rd32(G + 0x90), arr = rd32(G + 0x98);
    for (uint32_t i = 0; i < n && i < 16; i++) {
        const uint32_t v = rd32(arr + i * 4); if (v < 0x00100000u || !k_region_state(v + 0x38)) continue;
        std::snprintf(b, sizeof b, " env%u%s id %d%s:", i, v == f74 ? "*" : "", static_cast<int16_t>(g_mem[v + 6] | g_mem[v + 7] << 8), g_mem[v + 0x34] ? " FADING" : ""); s += b;
        for (uint32_t j = 0; j < 6; j++) { const uint32_t e = rd32(v + 8 + j * 4); std::snprintf(b, sizeof b, " %d", e >= G + 0x284 ? static_cast<int>((e - G - 0x284) / 0x38) : -1); s += b; }
    }
    for (int k = 0; k < kAlSets; k++) {
        const uint32_t e = G + 0x284 + static_cast<uint32_t>(k) * 0x38, L = rd32(e);
        if (L < 0x00100000u || !k_region_state(L + 0x50) || !rd32(L)) continue;
        const uint32_t ar = rd32(L + 8), l = ar >= 0x00100000u && k_region_state(ar) ? rd32(ar) : 0;
        if (l < 0x00100000u || !k_region_state(l + 0x4C)) continue;
        float am[3], d[3]; std::memcpy(am, g_mem + e + 0x18, 12); std::memcpy(d, g_mem + l + 0x40, 12);
        std::snprintf(b, sizeof b, "\n   set %d: around %.3f %.3f %.3f light %02x%02x%02x dir %.2f %.2f %.2f", k, am[0], am[1], am[2], g_mem[l + 0x34], g_mem[l + 0x35], g_mem[l + 0x36], d[0], d[1], d[2]); s += b;
    }
    if (s == was && g_game_area == area_was) return;
    was = s; area_was = g_game_area;
    int32_t gb = -1; uint32_t gm = 0; const bool in = g_game_area >= 0 && g_game_area < static_cast<int>(areas.size());
    if (in) GameTerrainBase(&gb, &gm, areas[g_game_area].x, areas[g_game_area].z);
    AlDef d; const bool ok = in && AlDefOf(at, areas[g_game_area].archive, d);
    std::fprintf(stderr, "albw: light log: frame %u in %s: events 110=%d 250=%d 390=%d 410=%d 964=%d; the game's terrain base %d words%s; ours would be %s %s %s %.3f %.3f %.3f;%s\n", frame_no, in ? areas[g_game_area].archive.c_str() : "-",
                 NFlag(at, 4, 110), NFlag(at, 4, 250), NFlag(at, 4, 390), NFlag(at, 4, 410), NFlag(at, 4, 964), gb, gm ? LsWords(gm).c_str() : "", ok ? d.bg[0].c_str() : "-", ok ? d.bg[1].c_str() : "-", ok ? d.bg[2].c_str() : "-", d.amb[0], d.amb[1], d.amb[2], s.c_str());
}
void AlCheckGame(const CPU& at) {   // our reading of the file against what the game made of it for Link's area, once an area and flag state
    static std::map<std::string, std::string> told;
    if (g_game_area < 0 || g_game_area >= static_cast<int>(areas.size())) return;
    const Area& a = areas[g_game_area]; int32_t gb = -1; uint32_t gm = 0; AlDef d;
    if (!GameTerrainBase(&gb, &gm, a.x, a.z) || !AlDefOf(at, a.archive, d)) return;
    const uint32_t e = AlManager() + 0x284 + static_cast<uint32_t>(gb) * 0x38, L = rd32(e); if (L < 0x00100000u || !k_region_state(L + 0x50)) return;
    const uint32_t ar = rd32(L + 8), l = ar >= 0x00100000u && k_region_state(ar) ? rd32(ar) : 0; if (l < 0x00100000u || !k_region_state(l + 0x4C)) return;
    float am[3]; std::memcpy(am, g_mem + e + 0x18, 12);
    const bool same = std::fabs(am[0] - d.amb[0]) < .004f && std::fabs(am[1] - d.amb[1]) < .004f && std::fabs(am[2] - d.amb[2]) < .004f && rd32(l + 0x34) == AlLightOf(d.bg[0]).col[1];
    const std::string k = d.bg[0] + (same ? " same" : " NOT THE SAME");
    std::string& t = told[a.archive]; if (t == k) return; t = k;
    std::fprintf(stderr, "albw: area light: %s: worked out %s %.3f %.3f %.3f; the game's own (base %d) %.3f %.3f %.3f: %s (frame %u)\n", a.archive.c_str(), d.bg[0].c_str(), d.amb[0], d.amb[1], d.amb[2], gb, am[0], am[1], am[2], same ? "the same" : "NOT THE SAME", frame_no);
}
void AreaLightFrame(const CPU& at) {
    if (areas_state.load() != 2) return;
    if (LightLog()) AlLogFrame(at);
    if (!AreaLightOn() || !AlManager()) return;
    for (int g = 0; g < kAlGroups; g++) if (al_group[g].used && !al_group[g].bad) AlWrite(g);
    if (frame_no % 10 == 5 && HoAreaNow() < 0) AlCheckGame(at);
    for (int n = 0; n < 2 && !al_queue.empty(); ) {   // CROSSCOST: two copies a frame, nearest first
        const int i = al_queue.back().second; al_queue.pop_back();
        const SlotRec s = ReadSlot(i); AlSlot& v = al_slot[i]; const uint32_t st = slot_stamp[i].load();
        if (s.area < 0 || s.area >= static_cast<int>(areas.size()) || v.stamp != st || v.fresh || s.area == g_game_area || s.area == HoAreaNow() || nn_slot[i].ours.load() != st) continue;
        v.fresh = true; al_left[i].store(-1); al_ask[i].store(st); n++;
        std::fprintf(stderr, "albw: area light: %s slot %d: sets %d.. (%s), its record's colours taken again (frame %u)\n", areas[s.area].archive.c_str(), i, kAlFirst + v.group * 3, v.def.bg[0].c_str(), frame_no);
    }
    if (frame_no % 10 != 0) return;
    al_queue.clear();
    for (int i = 0; i < kSlots && i < 64; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || !s.model || s.area >= static_cast<int>(areas.size()) || !k_region_state(s.model + 0x160)) continue;
        const int32_t b = AreaLightBase(at, areas[s.area]); if (b < 0) continue;
        const uint32_t st = slot_stamp[i].load(); AlSlot& v = al_slot[i];
        const bool other = static_cast<int32_t>(rd32(s.model + 0x15c)) != b;
        if (other) LightSetBind(at, s.model, b);
        if (AlKeep()) {
            const AlDef& d = al_group[(b - kAlFirst) / 3].def;
            const bool changed = v.stamp != st || !(v.def == d);
            v.group = (b - kAlFirst) / 3;
            if (changed) { v.stamp = st; v.def = d; v.good = false; }
            // (bound right at the last look and at this one, and the round is over: its colours are def's. Else, bound again: from the start)
            else if (!other && !v.good && v.fresh && al_ask[i].load() != st && al_left[i].load() == 0) v.good = true;
            if (changed || (other && !v.good)) { v.bound = frame_no; v.fresh = false; }
            else if (!v.good && !v.fresh && frame_no - v.bound >= 10 && s.area != g_game_area && s.area != HoAreaNow() && nn_slot[i].ours.load() == st)
                al_queue.push_back({(areas[s.area].x - lod_head[0]) * (areas[s.area].x - lod_head[0]) + (areas[s.area].z - lod_head[2]) * (areas[s.area].z - lod_head[2]), i});
            continue;
        }
        if (v.stamp != st || other || v.group != (b - kAlFirst) / 3) { v.stamp = st; v.group = (b - kAlFirst) / 3; v.bound = frame_no; v.fresh = false; }
        // (10 frames on, the sets have been through the game's own update: the record's colours are taken again, whatever it was made with)
        else if (!v.fresh && frame_no - v.bound >= 10 && s.area != g_game_area && s.area != HoAreaNow() && nn_slot[i].ours.load() == st) { v.fresh = true; al_ask[i].store(st);
            std::fprintf(stderr, "albw: area light: %s slot %d: sets %d.. (%s), its record's colours taken again (frame %u)\n", areas[s.area].archive.c_str(), i, b, al_group[v.group].def.bg[0].c_str(), frame_no); }
    }
    std::sort(al_queue.begin(), al_queue.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
}
