// OBJAB (2026-12-23): the story state of the next-door copies, and the still objects of every area. Part of neighbours.cpp (included inside its namespace,
// after native_nb_game.inc). The renderer's side is ../pica_vk_objects.inc. Design and evidence: research/evidence/OBJALL, OBJAB. No code taken from elsewhere;
// game facts (USA addresses, stage fields) as read off the game's own code and files.
//
// PWR_ALBW_NEIGHBOUR_STORY=1 (default; 0 = off): a copy's switched meshes follow the story as the game's terrain does: the wall rifts (slit_on / slit_off,
//   004D18B4) and the before* / after* pieces (001340A4, the flag of the terrain's own stage entry). The copy is made again when one of them changes.
// PWR_ALBW_OBJ_ALL=1 (default; 0 = off; needs PWR_ALBW_NATIVE_NB=1): graves, large rocks, doors and breakable walls of every loaded area but Link's. One model
//   of each kind is made for some frames far under the ground, the renderer records its draws, the model is destroyed, and the renderer draws the record at
//   every place the stage files give. The record is made with the light set the copies take (the game's own terrain's) at that moment.
// PWR_ALBW_OBJ_KEEP=1 (default; 0 = off) (H80): when Link walks into an area whose objects we were drawing, ours stay, each until the game's own draw at
//   that place is seen by the renderer (90 frames at most); before, they went on the crossing frame and the game's came later. In the area just left, ours come
//   in within 004EF004, where the game deletes its own (before: a frame later). PWR_ALBW_OBJ_SEEN_LOG=1: a test, logs.

constexpr GameAddr kFlagGet{0x005822A0u};     // (manager, number, scope 0..4) -> set
constexpr GameAddr kNodeSwitch{0x001340A4u};  // (unused, model, flag): after* = flag, before* = not (r0 is pushed and never read: disassembled)
constexpr uint32_t kFlagMgr = 0x0070C8E0u, kSlitByte = 0x00709C38u;

bool StoryOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_STORY"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: story: PWR_ALBW_NEIGHBOUR_STORY=%d (1: the copies' rifts and before/after pieces follow the story)\n", on ? 1 : 0); return on; }(); return v; }
bool ObjAllOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_ALL"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: obj all: PWR_ALBW_OBJ_ALL=%d (1: graves, large rocks, doors and breakable walls of every loaded area)%s\n", on ? 1 : 0,
                 on && NnMode() != 1 ? ": IGNORED, PWR_ALBW_NATIVE_NB=1 is not set" : ""); return on && NnMode() == 1; }(); return v; }

// ---- the stage data (read by ReadAreas on its worker; not changed once areas_state is 2) ----
enum : int { kNobjPlain, kNobjSetRemoves, kNobjGrave, kNobjStairs };
struct NobjKind { int id; const char* name; bool common; int rule; };
constexpr NobjKind kNobjKinds[] = {
    {192, "TombNormal", false, kNobjGrave}, {193, "TombBoneA", false, kNobjGrave}, {194, "TombStairs", false, kNobjStairs},
    {86, "RockLLight", true, kNobjPlain}, {249, "RockLDark", true, kNobjPlain},
    {200, "DoorHouse", false, kNobjPlain}, {404, "DoorHyruleSmall", false, kNobjPlain}, {380, "DoorHyruleLarge", false, kNobjSetRemoves}, {413, "DoorHyruleGate", false, kNobjPlain},
    {375, "DoorChurch", false, kNobjSetRemoves}, {502, "DoorOre", false, kNobjPlain}, {39, "DoorSwitchEast", false, kNobjPlain}, {374, "DoorSwitchWind", false, kNobjPlain},
    {113, "DoorSwitch", false, kNobjPlain}, {441, "DoorGanon", false, kNobjPlain},
    {239, "WallBreakFieldLight", false, kNobjSetRemoves}, {240, "WallBreakFieldDark", false, kNobjSetRemoves}, {326, "WallBreakBigM", false, kNobjSetRemoves},
    {327, "WallBreakBigL", false, kNobjSetRemoves}, {450, "WallBreakO37", false, kNobjSetRemoves}, {533, "WallBreakO33A", false, kNobjSetRemoves},
    {534, "WallBreakO33B", false, kNobjSetRemoves}, {474, "WallBreakHouseDark", false, kNobjSetRemoves}, {505, "WallBreakGateDark", false, kNobjSetRemoves},
};
constexpr int kNobjN = static_cast<int>(std::size(kNobjKinds));
struct Nobj { int kind; float x, y, z, rx, ry, rz; int flg[4]; int arg4, arg6; };
std::map<std::string, std::vector<Nobj>> nobj_areas;          // by archive
std::map<std::string, std::pair<int, int>> story_terrain;     // by archive: ARG[4] (scope), ARG[6] (number) of the terrain's stage entry
std::vector<uint8_t> nobj_bch[kNobjN];

void NobjRead(const Byaml& stage, const std::string& archive, const std::string& terrain, float px, float py, float pz, const std::vector<uint8_t>& arc,
              const std::map<uint32_t, std::pair<uint32_t, uint32_t>>& files, uint32_t key) {
    auto ints = [&](uint32_t e, const char* k, int* out, int n) {
        for (int i = 0; i < n; i++) out[i] = 0;
        int t; uint32_t v;
        if (!stage.Get(e, k, t, v) || t != 0xC0) return;
        const auto it = stage.Items(v);
        for (int i = 0; i < n && i < static_cast<int>(it.size()); i++) out[i] = static_cast<int>(Byaml::Num(it[i].first, it[i].second));
    };
    for (const char* list : {"Objs", "System"}) {
        const bool objs = list[0] == 'O';
        int lt; uint32_t lv;
        if (!stage.Get(stage.Root(), list, lt, lv) || lt != 0xC0) continue;
        for (const auto& [et, ev] : stage.Items(lv)) {
            if (et != 0xC1) continue;
            int t; uint32_t v;
            if (objs && stage.Get(ev, "NME", t, v) && stage.Str(t, v) == terrain) {
                int arg[8]; ints(ev, "ARG", arg, 8);
                if (arg[6]) story_terrain[archive] = {arg[4], arg[6]};
                continue;
            }
            if (!stage.Get(ev, "ID", t, v)) continue;
            const int id = static_cast<int32_t>(v);
            int k = 0;
            while (k < kNobjN && kNobjKinds[k].id != id) k++;
            if (k == kNobjN) continue;
            const bool rock = kNobjKinds[k].common;   // (rocks are listed twice: the System entry only)
            if (rock == objs) continue;
            int tt; uint32_t tv;
            if (!stage.Get(ev, "TYP", tt, tv) || static_cast<int32_t>(tv) != (rock ? 9 : 1) || !stage.Get(ev, "SRT", t, v)) continue;
            const auto srt = stage.Items(v);
            if (srt.size() < 9) continue;
            float f[9];
            for (int i = 0; i < 9; i++) f[i] = Byaml::Num(srt[i].first, srt[i].second);
            Nobj o{};
            o.kind = k; o.x = px + f[6]; o.y = py + f[7]; o.z = pz + f[8]; o.rx = f[3]; o.ry = f[4]; o.rz = f[5];
            ints(ev, "FLG", o.flg, 4);
            int arg[8]; ints(ev, "ARG", arg, 8); o.arg4 = arg[4]; o.arg6 = arg[6];
            nobj_areas[archive].push_back(o);
            if (nobj_bch[k].empty()) {
                const std::vector<uint8_t>& a2 = kNobjKinds[k].common ? Common().arc : arc;
                const auto& f2 = kNobjKinds[k].common ? Common().files : files;
                const auto it = f2.find(SarcHash(std::string("World/Actor/") + kNobjKinds[k].name + ".bch", kNobjKinds[k].common ? Common().key : key));
                if (it != f2.end()) nobj_bch[k].assign(a2.begin() + it->second.first, a2.begin() + it->second.second);
            }
        }
    }
}

// ---- flags ----
std::map<std::pair<int, int>, bool> flag_cache;   // (scope, number); emptied every 30 frames
bool NFlag(const CPU& at, int scope, int number) {
    if (number <= 0 || scope == 1 || scope < 0 || scope > 4) return false;   // (scope 1 is the current AREA's own: not readable for another one: taken as not set, a guess)
    const auto it = flag_cache.find({scope, number});
    if (it != flag_cache.end()) return it->second;
    const uint32_t mgr = rd32(Rel(kFlagMgr));
    const uint32_t fn = kFlagGet;
    if (mgr < 0x00100000u || !k_region_state(mgr) || !rt_has_code(fn)) return false;
    const bool set = (Call(at, fn, mgr, static_cast<uint32_t>(number), static_cast<uint32_t>(scope)) & 0xFF) != 0;
    flag_cache[{scope, number}] = set;
    return set;
}

// ---- step A: the copies' switched meshes ----
struct StorySlot { uint32_t stamp = 0; int slit = -1, flag = -1; };
StorySlot story_slot[64];
// after the slot's terrain model was made (SlotLoad), before the renderer sees it
void StoryApply(const CPU& at, int i, const Area& a, uint32_t model) {
    if (i < 0 || i >= 64) return;
    story_slot[i] = StorySlot{};
    if (!StoryOn() || a.wood >= 0 || !model) return;
    StorySlot s;
    s.stamp = slot_stamp[i].load();
    const uint32_t slit = kAnSlit, sw = kNodeSwitch;
    if (a.course == 0 && rt_has_code(slit)) { s.slit = g_mem[Rel(kSlitByte)]; Call(at, slit, model); }   // (the game does this in courses 0, 2, 4; ours are 0 Hyrule, 1 Lorule)
    const auto t = story_terrain.find(a.archive);
    if (t != story_terrain.end() && rt_has_code(sw)) { flag_cache.clear(); s.flag = NFlag(at, t->second.first, t->second.second) ? 1 : 0; Call(at, sw, 0, model, static_cast<uint32_t>(s.flag)); }
    story_slot[i] = s;
    static std::map<std::string, std::pair<int, int>> told;
    const std::pair<int, int> now{s.slit, s.flag};
    const auto it = told.find(a.archive);
    if (it == told.end() || it->second != now) {
        told[a.archive] = now;
        if (s.slit >= 0 || s.flag >= 0)
            std::fprintf(stderr, "albw: story: %s slot %d: rift byte %d%s; before/after flag %s%d (frame %u)\n", a.archive.c_str(), i, s.slit, s.slit < 0 ? " (not Hyrule)" : s.slit ? " (rifts open)" : " (rifts shut)",
                         s.flag < 0 ? "none " : s.flag ? "set, scope*1000+number " : "not set, scope*1000+number ", s.flag < 0 ? 0 : t->second.first * 1000 + t->second.second, frame_no);
    }
}
void StoryCheck(const CPU& at) {
    if (!StoryOn() || frame_no % 30 != 7 || areas_state.load() != 2) return;
    flag_cache.clear();
    for (int i = 0; i < kSlots && i < 64; i++) {
        const SlotRec s = ReadSlot(i);
        const StorySlot& v = story_slot[i];
        if (s.area < 0 || s.area >= static_cast<int>(areas.size()) || v.stamp != slot_stamp[i].load()) continue;
        const Area& a = areas[s.area];
        bool changed = v.slit >= 0 && v.slit != g_mem[Rel(kSlitByte)];
        const auto t = story_terrain.find(a.archive);
        if (v.flag >= 0 && t != story_terrain.end()) changed = changed || v.flag != (NFlag(at, t->second.first, t->second.second) ? 1 : 0);
        if (changed) { std::fprintf(stderr, "albw: story: %s slot %d: the story changed: the copy is made again (frame %u)\n", a.archive.c_str(), i, frame_no); SlotFree(at, i, "story changed"); }
    }
}

// ---- step B: the objects ----
constexpr uint32_t kNobjSize = 0x100000u;                                                    // the template's heap (the largest BCH is 75 KB)
constexpr uint32_t kNobjBase = kBlock + kBlockSize - kModelTailSize - kNobjSize;             // at the block's end, below the model array's 16 KB
constexpr uint32_t kNobjKeep = kBlock + 0xC00u, kNobjMagic = 0x4A424F4Eu;                    // {magic, model, resource, heap}: in the block, so a save state brings it
uint32_t NobjReserve() { return ObjAllOn() ? kNobjSize + kModelTailSize : 0u; }              // (BlockEnd: the slots' heaps stay below)

struct NobjState { int state = 0, got = 0, meshes = 0; unsigned tries = 0; int32_t base = -1; };   // state: 0 wanted, 1 recorded, 2 given up
NobjState nobj_state[kNobjN];
int nobj_loaded = -1;                  // the kind whose template model is up
unsigned nobj_since = 0, nobj_free_at = 0;
std::mutex nobj_lock;                  // the template and the instances, shared with the renderer
struct NobjTemplate { uint32_t lo = 0, hi = 0, serial = 0; int kind = -1, got = 0; float pos[3] = {0, 0, 0}; } nobj_tmpl;
struct NobjInst { int kind; float r[9]; float p[3]; int own; };   // (own, H80: 1 in the area the game has just taken over: ours until the game's own is drawn; 2 in the one just left: not yet ours)
bool ObjKeepOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_KEEP"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: obj keep: PWR_ALBW_OBJ_KEEP=%d (1: entering an area, our objects stay until the game's own are drawn)\n", on ? 1 : 0); return on; }(); return v; }
bool ObjSeenLog() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_SEEN_LOG"); return e && *e == '1'; }(); return v; }
std::set<int> nobj_shown;                 // areas whose objects were ours at the last frame
std::map<int, unsigned> nobj_entered;     // areas the game took over while ours were shown: since which frame
constexpr unsigned kNobjKeepMost = 90;
std::vector<NobjInst> nobj_inst;
std::atomic<uint32_t> nobj_gen{1};

// HoShow (inside 004EF004, or its timeout): the area left is ours from this frame
void NobjLeft() {
    std::lock_guard<std::mutex> g(nobj_lock);
    bool changed = false;
    for (NobjInst& i : nobj_inst)
        if (i.own == 2) { i.own = 0; changed = true; }
    if (changed) nobj_gen++;
}
void NobjDrop(const CPU& at, const char* why) {
    if (rd32(kNobjKeep) != kNobjMagic) return;
    { std::lock_guard<std::mutex> g(nobj_lock); nobj_tmpl.lo = nobj_tmpl.hi = 0; }
    const uint32_t model = rd32(kNobjKeep + 4), res = rd32(kNobjKeep + 8), heap = rd32(kNobjKeep + 12);
    wr32(kNobjKeep, 0);
    nobj_loaded = -1;
    nobj_free_at = frame_no;
    if (heap < kNobjBase || heap >= kNobjBase + kNobjSize) return;
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, heap);
    if (model && InScene(model)) VCall(at, model, 0);
    if (res) VCall(at, res, 0x0C);
    Call(at, kSetCurrentHeap, mgr, prev);
    (void)why;
}

bool NobjLoad(const CPU& at, int k, int32_t light, float lx, float lz) {
    const NobjKind& kd = kNobjKinds[k];
    NobjState& st = nobj_state[k];
    auto give_up = [&](const char* why) { st.state = 2; std::fprintf(stderr, "albw: obj all: %s: LEFT OUT everywhere: %s\n", kd.name, why); return false; };
    if (nobj_bch[k].empty()) return give_up("no model file in the game's archives");
    std::vector<uint8_t> bch = nobj_bch[k];
    std::string name;
    {
        BchFile bf;
        std::memset(&bf, 0, sizeof bf);
        std::vector<uint8_t> copy = bch;
        if (bch_load(&bf, copy.data(), copy.size()) == 0 && bf.model_count > 0 && bf.models[0].name) name = bf.models[0].name;
        bch_free(&bf);
    }
    if (name.empty()) return give_up("its file has no model");
    Area named{};
    named.archive = kd.name;
    int indices = 0;
    std::vector<int> counts;
    const std::vector<size_t> boxes = NnFindBoxes(bch, named, &indices, &counts);
    NnOpenBoxes(bch, boxes);   // (every mesh drawn wherever the model is)
    st.meshes = static_cast<int>(counts.size());
    const uint32_t n = static_cast<uint32_t>(bch.size());
    std::memset(g_mem + kNobjBase, 0, kNobjSize);
    uint32_t scratch = kScratch;
    const uint32_t heap = Call(at, kExpHeapCreate, kNobjBase, kNobjSize, PutString(scratch, "NeighbourObject"), 0);
    if (!heap) return give_up("no heap");
    wr32(kNobjKeep + 4, 0); wr32(kNobjKeep + 8, 0); wr32(kNobjKeep + 12, heap); wr32(kNobjKeep, kNobjMagic);
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, heap);
    const uint32_t data = Call(at, kNew, n, heap, 0x80);
    const uint32_t res = data ? Call(at, kNewBchResource, 0, heap, 4) : 0;
    uint32_t model = 0;
    // under the ground at Link (seen by no one), its height unlike any uniform's: the renderer finds the model's matrix by it
    const float pos[3] = {lx + 0.625f, -437.25f, lz + 0.375f};
    if (res) {
        std::memcpy(g_mem + data, bch.data(), n);
        wr32(res + RData, data);
        wr32(res + RSize, n);
        wr32(res + RBufSize, n);
        wr32(res + RFlags, rd32(res + RFlags) & ~1u);
        wr32(kNobjKeep + 8, res);
        VCall(at, res, 0x18, data, n, heap);
        Call(at, kBchSetUp, res, heap);
        const uint32_t mres = Call(at, kModelResource, res, PutString(scratch, name));
        if (mres) {
            {   // known to the renderer before the model can be drawn
                std::lock_guard<std::mutex> g(nobj_lock);
                nobj_tmpl.lo = kNobjBase; nobj_tmpl.hi = kNobjBase + kNobjSize; nobj_tmpl.serial++; nobj_tmpl.kind = k; nobj_tmpl.got = 0;
                std::memcpy(nobj_tmpl.pos, pos, sizeof pos);
            }
            const uint32_t arg = (scratch + 15) & ~15u;
            std::memset(g_mem + arg, 0, 64);
            uint32_t es = arg + 64;
            const uint32_t empty = PutString(es, "");
            wr32(arg + 0x00, rd32(empty)); wr32(arg + 0x04, rd32(empty + 4));
            wr32(arg + 0x08, rd32(empty)); wr32(arg + 0x0C, rd32(empty + 4));
            wr32(arg + 0x10, mres);
            g_mem[arg + 0x38] = 1;
            g_mem[arg + 0x39] = 0xC4;
            model = Call(at, kModelCreate, arg);
            if (model) {
                wr32(kNobjKeep + 4, model);
                const float m[12] = {1, 0, 0, pos[0], 0, 1, 0, pos[1], 0, 0, 1, pos[2]};
                std::memcpy(g_mem + model + MLocal, m, sizeof m);
                wr32(model + MFlags, rd32(model + MFlags) | MFlagDirty);
                const float one = 1.f;
                for (uint32_t o = 0x74; o <= 0x7C; o += 4) std::memcpy(g_mem + model + o, &one, 4);
                if (LightSetOn()) LightSetBind(at, model, light);
                Call(at, kWorldMatrix, model);
            }
        }
    }
    Call(at, kSetCurrentHeap, mgr, prev);
    if (!model) { NobjDrop(at, "failed"); return give_up("the game did not make its model"); }
    nobj_loaded = k;
    nobj_since = frame_no;
    st.base = light;
    return true;
}

// each frame, after the loads: the template in hand taken down once recorded, the next one made, the places published
void NobjFrame(const CPU& at, float lx, float lz) {
    if (!ObjAllOn()) return;
    if (frame_no % 30 == 0) flag_cache.clear();
    {   static unsigned loads = albw_state_loads();   // a state loaded: what it brought of a template is taken down; the records are our own and stay
        if (loads != albw_state_loads()) { loads = albw_state_loads(); NobjDrop(at, "a state loaded"); } }
    // the places of the loaded areas, but Link's own and the one still hidden at a crossing: the game draws those itself
    std::vector<NobjInst> inst;
    bool wanted[kNobjN] = {};
    static std::map<std::string, std::string> told;
    // the loaded copies' areas, and (H80) the areas just entered, whose copy may be gone already
    std::vector<std::pair<int, int>> todo;   // (area, slot or -1)
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area >= 0 && s.model && s.area < static_cast<int>(areas.size())) todo.push_back({s.area, i});
    }
    const bool keep = ObjKeepOn() || ObjSeenLog();
    if (keep && g_game_area >= 0) {
        if (nobj_shown.count(g_game_area) && !nobj_entered.count(g_game_area)) {
            nobj_entered[g_game_area] = frame_no;
            if (ObjSeenLog()) std::fprintf(stderr, "albw: obj keep: %s entered at frame %u\n", areas[g_game_area].archive.c_str(), frame_no);
        }
        for (auto it = nobj_entered.begin(); it != nobj_entered.end();) {
            if ((it->first != g_game_area && it->first != HoAreaNow()) || frame_no - it->second > kNobjKeepMost) { it = nobj_entered.erase(it); continue; }
            bool have = false;
            for (const auto& [area, slot] : todo) have = have || area == it->first;
            if (!have) todo.push_back({it->first, -1});
            ++it;
        }
    }
    const int leaving = ObjKeepOn() ? HoAreaNow() : -1;
    if (leaving >= 0 && leaving < static_cast<int>(areas.size())) {
        bool have = false;
        for (const auto& [area, slot] : todo) have = have || area == leaving;
        if (!have) todo.push_back({leaving, -1});
    }
    std::set<int> shown;
    for (const auto& [area, i] : todo) {
        const Area& a = areas[area];
        const auto list = a.wood < 0 ? nobj_areas.find(a.archive) : nobj_areas.end();
        if (list == nobj_areas.end()) continue;
        const bool own = area == g_game_area || area == HoAreaNow();
        const bool entered = own && nobj_entered.count(area) != 0;
        if (!own) shown.insert(area);
        std::map<int, int> drawn, at_place;
        std::map<std::pair<int, std::string>, int> out;
        for (const Nobj& o : list->second) {
            const NobjKind& kd = kNobjKinds[o.kind];
            const bool appears = !o.flg[2] || NFlag(at, o.flg[0], o.flg[2]);
            const bool goes = o.flg[3] && NFlag(at, o.flg[1], o.flg[3]);
            if (!appears) { out[{o.kind, "not there yet (event " + std::to_string(o.flg[2]) + ")"}]++; continue; }
            if (goes) { out[{o.kind, "gone (flag " + std::to_string(o.flg[3]) + " set)"}]++; continue; }
            const bool set = o.arg6 && NFlag(at, o.arg4, o.arg6);
            if (set && kd.rule == kNobjSetRemoves) { out[{o.kind, "opened or broken (flag " + std::to_string(o.arg6) + " set)"}]++; continue; }
            if (set && kd.rule == kNobjStairs) { out[{o.kind, "opened (flag " + std::to_string(o.arg6) + " set): the opened pose is not built"}]++; continue; }
            if (set && kd.rule == kNobjGrave) at_place[o.kind]++;
            wanted[o.kind] = true;
            const NobjState& st = nobj_state[o.kind];
            if (st.state != 1) { out[{o.kind, st.state == 2 ? "no record (see its LEFT OUT line)" : "not recorded yet"}]++; continue; }
            drawn[o.kind]++;
            const bool held = own && !entered && area == leaving;   // (published, switched on by NobjLeft)
            if (own && !entered && !held) continue;
            const float ax = o.rx * 0.01745329252f, ay = o.ry * 0.01745329252f, az = o.rz * 0.01745329252f;
            const float sa = std::sin(ax), ca = std::cos(ax), sb = std::sin(ay), cb = std::cos(ay), sc = std::sin(az), cc = std::cos(az);
            inst.push_back({o.kind, {cb * cc, sa * sb * cc - ca * sc, ca * sb * cc + sa * sc, cb * sc, sa * sb * sc + ca * cc, ca * sb * sc - sa * cc, -sb, sa * cb, ca * cb}, {o.x, o.y, o.z}, held ? 2 : own ? 1 : 0});
        }
        if (i < 0) continue;
        std::string line;
        if (own) line = "Link's area or the one being crossed from: the game draws its own, none of ours";
        else {
            line = "drawn";
            for (const auto& [k, c] : drawn) line += std::string(" ") + kNobjKinds[k].name + " " + std::to_string(c) + (at_place.count(k) ? " (" + std::to_string(at_place[k]) + " with their flag set, at the stage's place)" : "") + ",";
            if (drawn.empty()) line += " none,";
            line += " left out:";
            for (const auto& [k, c] : out) line += std::string(" ") + kNobjKinds[k.first].name + " " + std::to_string(c) + " " + k.second + ";";
            if (out.empty()) line += " none";
        }
        std::string& was = told[a.archive];
        if (was != line) { was = line; std::fprintf(stderr, "albw: obj all: %s (slot %d): %s (frame %u)\n", a.archive.c_str(), i, line.c_str(), frame_no); }
    }
    {
        nobj_shown.swap(shown);
        std::lock_guard<std::mutex> g(nobj_lock);
        if (inst.size() != nobj_inst.size() || (inst.size() && std::memcmp(inst.data(), nobj_inst.data(), inst.size() * sizeof(NobjInst)))) { nobj_inst.swap(inst); nobj_gen++; }
    }
    // the template
    if (nobj_loaded >= 0) {
        NobjState& st = nobj_state[nobj_loaded];
        int got;
        { std::lock_guard<std::mutex> g(nobj_lock); got = nobj_tmpl.got; }
        const unsigned age = frame_no - nobj_since;
        if (got >= st.meshes || age > 240) {
            const NobjKind& kd = kNobjKinds[nobj_loaded];
            if (got > 0) {
                st.state = 1; st.got = got; nobj_gen++;
                std::fprintf(stderr, "albw: obj all: %s recorded: %d of %d meshes, light set base %d, after %u frames (frame %u)\n", kd.name, got, st.meshes, st.base, age, frame_no);
            } else if (++st.tries >= 3) {
                st.state = 2;
                std::fprintf(stderr, "albw: obj all: %s: LEFT OUT everywhere: the renderer recorded none of its %d meshes\n", kd.name, st.meshes);
            }
            NobjDrop(at, "recorded");
        }
        return;
    }
    if (rd32(kNobjKeep) == kNobjMagic) { NobjDrop(at, "left over"); return; }
    if (frame_no - nobj_free_at < 4) return;   // (the last command lists may still read the bytes of the one taken down)
    int next = -1;
    for (int k = 0; k < kNobjN && next < 0; k++) if (wanted[k] && nobj_state[k].state == 0) next = k;
    if (next < 0 || ModelRoom() <= ObjMargin()) return;
    for (int i = 0; i < kSlots; i++) {   // (a slot of a loaded state reaching into the reserved range: wait for it to go)
        const SlotRec s = ReadSlot(i);
        if (s.size && (s.area >= 0 || frame_no - s.freed_frame <= 3) && s.base + s.size > kNobjBase) return;
    }
    bool found = false;
    const int32_t light = LightSetBaseFor(areas[g_game_area >= 0 ? g_game_area : 0], &found);
    if (LightSetOn() && !found) return;   // (the game's terrain has no light set yet)
    NobjLoad(at, next, light, lx, lz);
}
