// NATIVE2 (2026-12-22): the game-thread side of PWR_ALBW_NATIVE_NB=0|1|check (default 0: nothing here runs). Part of neighbours.cpp (included inside its
// namespace). The renderer's side is ../pica_vk_native.inc. Design: research/evidence/NATIVE1. No code taken from elsewhere.
//   PWR_ALBW_NATIVE_AREA=<archive name>|all (default all): whose land the renderer records.
// A selected area's copy gets cull boxes so large that the game draws every part of its land each frame (so all of it can be recorded). Once the renderer has
// recorded a slot (=1), the slot's terrain model gets flag 0x1000, which the game's draw-list build (0x1312BC) skips; the renderer draws it from its record.
int NnMode() {   // 0 off, 1 replay, 2 check
    static const int v = [] { const char* e = std::getenv("PWR_ALBW_NATIVE_NB"); int m = !e || !*e || !std::strcmp(e, "0") ? 0 : !std::strcmp(e, "check") ? 2 : 1;
        if (m) std::fprintf(stderr, "albw: native: PWR_ALBW_NATIVE_NB=%s: the land of %s is recorded%s\n", m == 2 ? "check" : "1", std::getenv("PWR_ALBW_NATIVE_AREA") ? std::getenv("PWR_ALBW_NATIVE_AREA") : "all", m == 2 ? " and compared with the game's draws" : " and drawn by our own renderer"); return m; }();
    return v;
}
bool NnArea(const std::string& archive) {
    if (!NnMode()) return false;
    static const std::string want = [] { const char* e = std::getenv("PWR_ALBW_NATIVE_AREA"); return std::string(e && *e ? e : "all"); }();
    return want == "all" || want == archive;
}
// the offsets of every cull box of the terrain model's meshes (the whole mesh's and its halves' and parts'); indices: how many the model has in all
std::vector<size_t> NnFindBoxes(const std::vector<uint8_t>& raw, const Area& a, int* indices, std::vector<int>* counts, int model) {   // (model: OBJMORE)
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    std::vector<size_t> at;
    int meshes = 0, missed = 0, total = 0, twice = 0;
    // H83: two meshes (or a part of one and another) can have the same bounds, and the first place found need not be this mesh's: the sand in Kakariko's chicken
    // yard has the box of a part of the grass edge round it, so its own stayed shut, the game left it out from afar and the record never had it (a blue hole).
    // Every place that holds these bounds is opened. PWR_ALBW_BOX_ALL=0: the first only, as before
    static const bool every = [] { const char* e = std::getenv("PWR_ALBW_BOX_ALL"); const bool on = !(e && *e == '0');
        std::fprintf(stderr, "albw: box all: PWR_ALBW_BOX_ALL=%d (1: every place holding a mesh's cull box is opened)\n", on ? 1 : 0); return on; }();
    if (bch_load(&bf, raw.data(), raw.size()) == 0 && model >= 0 && model < bf.model_count) {
        for (int k = 0; k < bf.models[model].mesh_count; k++) {
            const BchMesh* m = &bf.models[model].meshes[k];
            if (!m->vertices || m->submesh_count <= 0 || !bch_mesh_attr(m, BCH_ATTR_POSITION)) continue;
            int p = 0;
            for (int s = 0; s < m->submesh_count; s++) p += static_cast<int>(m->submeshes[s].index_count);
            if (!p) continue;
            total += p; meshes++;
            counts->push_back(p);   // (the game draws a mesh in one piece)
            Boxes b;
            int found = 0;
            for (size_t from = 0; found < (every ? 8 : 1) && FindBoxes(raw, bf, m, b, from); from = b.first + 4, found++)
                for (size_t n = 0; n < 2 * static_cast<size_t>(m->submesh_count) - 1; n++) at.push_back(b.first + n * 24);
            if (!found) missed++; else if (found > 1) twice++;
        }
    }
    bch_free(&bf);
    *indices = total;
    std::fprintf(stderr, "albw: native: %s: %d meshes, %d indices; boxes of %d meshes not found, %d found at more than one place, %zu boxes to open\n", a.archive.c_str(), meshes, total, missed, twice, at.size());
    return at;
}
void NnOpenBoxes(std::vector<uint8_t>& raw, const std::vector<size_t>& at) {
    const float big[3] = {1e5f, 1e5f, 1e5f};
    for (size_t o : at) if (o + 24 <= raw.size()) std::memcpy(&raw[o + 12], big, sizeof big);
}
extern std::atomic<uint32_t> al_ask[64];   // LIGHT3 (area_light.inc)
struct NnSlotInfo { std::atomic<uint32_t> ours{0}, hide{0}; std::atomic<int> parts{0}, ncounts{0}; int counts[128] = {}; char name[40] = ""; bool hidden = false; };
std::atomic<unsigned> nn_ran{0};   // the last frame NnFrame ran: our land is drawn only while the neighbours are being looked after
NnSlotInfo nn_slot[64];
// FLASHFIX (2026-12-23): PWR_ALBW_NATIVE_FADE (default on; 0 = h83's way). While the game fades out of an area the neighbours' hook returns early with the land
// left in place; our renderer went by nn_ran, five frames old by then, and took the land away: the sky's blue through the fade.
bool NnFadeKeep() {
    static const bool on = [] {
        const char* e = std::getenv("PWR_ALBW_NATIVE_FADE");
        const bool v = !(e && *e == '0');
        std::fprintf(stderr, "albw: native: our land kept through the fade out of an area %s (PWR_ALBW_NATIVE_FADE=0: off)\n", v ? "ON" : "off");
        return v;
    }();
    return on;
}
void NnLoaded(int i, const Area& a, const Prepared& p) {
    if (i < 0 || i >= 64 || !NnMode()) return;
    nn_slot[i].hidden = false;
    nn_slot[i].hide.store(0);
    std::snprintf(nn_slot[i].name, sizeof nn_slot[i].name, "%s", a.archive.c_str());
    nn_slot[i].parts.store(p.parts);
    const int nc = a.wood >= 0 ? 0 : static_cast<int>(std::min<size_t>(p.counts.size(), 128));   // (a forest's meshes are made by us: the model's counts do not say what is drawn)
    for (int k = 0; k < nc; k++) nn_slot[i].counts[k] = p.counts[k];
    nn_slot[i].ncounts.store(nc);
    nn_slot[i].ours.store(NnArea(a.archive) && p.parts ? slot_stamp[i].load() : 0);   // (the stamp of the write just made; later writes of the record change it)
}
// a state loaded: copies it holds were not made with opened boxes: freed, made again
void NnStateLoaded(const CPU& at) {
    if (!NnMode()) return;
    nn_nout = 0;
    for (int i = 0; i < kSlots && i < 64; i++) {
        nn_slot[i].ours.store(0); nn_slot[i].hide.store(0); nn_slot[i].hidden = false;
        const SlotRec s = ReadSlot(i);
        if (s.area >= 0 && areas_state.load() == 2 && s.area < static_cast<int>(areas.size())) { if (NnArea(areas[s.area].archive)) SlotFree(at, i, "native: made again with its boxes opened"); }
        else if (s.area >= 0) SlotFree(at, i, "native: made again (the area table is not read yet)");
    }
}
// each frame (the end of the neighbours' hook): the models of recorded slots, whose items DrawAddHook (0x12F880) keeps out of the game's scene list; not while
// the game is in that area. (Model flag 0x1000, which XOVER2 sets, was tried first: the game drew all 20 meshes of these copies on.)
void NnGameMs() {   // PWR_ALBW_NATIVE_GAMEMS=1: this (the game's) thread's processor time per call, printed every 300
    static const bool on = std::getenv("PWR_ALBW_NATIVE_GAMEMS") != nullptr;
    if (!on) return;
    static timespec last; static unsigned n;
    if (n++ % 300) return;
    timespec now; if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now)) return;
    if (n > 1) std::fprintf(stderr, "albw: native: the game's thread: %.3f ms of processor a frame over 300 frames (frame %u)\n",
                            ((now.tv_sec - last.tv_sec) * 1e3 + (now.tv_nsec - last.tv_nsec) / 1e6) / 300.0, frame_no);
    last = now;
}
void NnFrame() {
    NnGameMs();
    if (!NnMode()) return;
    NnFadeKeep();   // (its log line, once)
    nn_ran.store(frame_no);
    if (NnMode() != 1) return;
    int n = 0;
    for (int i = 0; i < kSlots && i < 64; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0 || !s.model) { nn_slot[i].hidden = false; continue; }
        const uint32_t want = nn_slot[i].hide.load();
        const bool hide = want && want == nn_slot[i].ours.load() && s.area != g_game_area && s.area != HoAreaNow() && !(al_ask[i].load() && al_ask[i].load() == slot_stamp[i].load());   // (LIGHT3: shown while its colours are taken again)
        if (hide) { nn_out[n++] = s.model; if (!nn_slot[i].hidden) std::fprintf(stderr, "albw: native: %s slot %d: the items of its land model %08x kept out of the game's scene list from frame %u\n", nn_slot[i].name, i, s.model, frame_no); }
        nn_slot[i].hidden = hide;
    }
    nn_nout = n;
    static unsigned last;
    if (n && frame_no - last >= 300) { std::fprintf(stderr, "albw: native: %d land models kept out; %llu items refused at the add so far (frame %u)\n", n, static_cast<unsigned long long>(nn_kept_out), frame_no); last = frame_no; }
}
