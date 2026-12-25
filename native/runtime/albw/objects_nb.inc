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

// PWR_ALBW_OBJ_OPENED (GRAVE, H85): the poses the game gives opened or broken objects. 1 or not set: the parts below that were seen next door against the
//   game's own (kOpenDefault); 0: none, as H84; all: every part; or a list of parts (grave,chests,walls,rubble,doors,o37).
//   grave: an opened stairs grave, its stone (bone "Tomb") where the model file's animation TombOpen ends (frame 90: x 0, y -0.15, z -1.35; the bind pose has
//   z 0; the game's state 2, 00176418, sets that frame). chests: an opened small chest, meshes 0 and 1 (the lid) switched off as 00327868-003278B4 does at
//   set-up (004CEA18). Both are kinds of their own, recorded from the game's own model; before, they were left out.
//   o37: walls and rubble apply to WallBreakO37 too (not by default).
//   walls: a whole rubble wall (O33A, O33B; O37) shows its mesh "before" only (00309548; before, every mesh was drawn). rubble: a broken one shows "after"
//   (before, left out). doors: an opened switch door (its own flag 1: the game deletes it, 003339B0 / 00333C3C) is not drawn closed.
//   PWR_ALBW_OBJ_TEST_FLAGS=scope:number=0|1[@frame][,...]: a test (until that frame): our copies and objects take these flags as not set / set (the game's memory is not touched).

constexpr GameAddr kFlagGet{0x005822A0u};     // (manager, number, scope 0..4) -> set
constexpr GameAddr kNodeSwitch{0x001340A4u};  // (unused, model, flag): after* = flag, before* = not (r0 is pushed and never read: disassembled)
constexpr uint32_t kFlagMgr = 0x0070C8E0u, kSlitByte = 0x00709C38u;
constexpr GameAddr kMeshShow{0x004CEA18u};    // (model, visible, mesh index)
constexpr GameAddr kMeshFind{0x00584C14u};    // (model, SafeString name) -> mesh index
enum : unsigned { kOpenGrave = 1, kOpenChests = 2, kOpenWalls = 4, kOpenRubble = 8, kOpenDoors = 16, kOpenO37 = 32, kOpenAll = 63 };
// (o37: walls and rubble apply to WallBreakO37 too; off, as its broken shape was in no picture: it is drawn as in H84)
constexpr unsigned kOpenDefault = kOpenAll & ~kOpenO37;
unsigned ObjOpened() {
    static const unsigned v = [] {
        constexpr const char* part[] = {"grave", "chests", "walls", "rubble", "doors", "o37"};
        const char* e = std::getenv("PWR_ALBW_OBJ_OPENED");
        unsigned m = 0;
        if (!e || !*e || !std::strcmp(e, "1")) m = kOpenDefault;
        else if (!std::strcmp(e, "all")) m = kOpenAll;
        else if (std::strcmp(e, "0")) {
            const std::string list = std::string(",") + e + ",";
            for (int k = 0; k < 6; k++) if (list.find(std::string(",") + part[k] + ",") != std::string::npos) m |= 1u << k;
        }
        std::string on;
        for (int k = 0; k < 6; k++) if (m >> k & 1) on += std::string(" ") + part[k];
        std::fprintf(stderr, "albw: obj opened: PWR_ALBW_OBJ_OPENED=%s: opened and broken poses on:%s\n", e ? e : "(not set)", on.empty() ? " none" : on.c_str());
        return m;
    }();
    return v;
}
// the rubble walls' two settings, for the wall with that stage id (O37 only with its own part)
unsigned ObjWall(int id) { const unsigned m = ObjOpened(); return id == 450 && !(m & kOpenO37) ? 0u : m & (kOpenWalls | kOpenRubble); }

bool StoryOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_STORY"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: story: PWR_ALBW_NEIGHBOUR_STORY=%d (1: the copies' rifts and before/after pieces follow the story)\n", on ? 1 : 0); return on; }(); return v; }
bool ObjAllOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_ALL"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: obj all: PWR_ALBW_OBJ_ALL=%d (1: graves, large rocks, doors and breakable walls of every loaded area)%s\n", on ? 1 : 0,
                 on && NnMode() != 1 ? ": IGNORED, PWR_ALBW_NATIVE_NB=1 is not set" : ""); return on && NnMode() == 1; }(); return v; }

// OBJMORE (2026-12-23): PWR_ALBW_OBJ_MORE (default, or 1: every group but barrier; all: with it; 0 = none, as h82; or a list of groups: tiles,signs,statues,volcanic,vanes,chests,shrubs,stumps,
//   yellow,mass,fans,props,barrier; needs PWR_ALBW_OBJ_ALL=1). fans (H83): the two windmill fans on FieldLight35's tower, at rest (the game turns or moves its own). The rest of the still objects, drawn the same way but instanced (one draw for up to 32 of a kind's mesh) and with
//   whole areas outside the view left out. mass: the Mass objects of the areas whose copies have no Mass models attached (those are the 48-unit ones).
//   PWR_ALBW_OBJ_MORE_CULL=0 and PWR_ALBW_OBJ_MORE_INST=0 are tests (no view cull, one draw an object).

// ---- the stage data (read by ReadAreas on its worker; not changed once areas_state is 2) ----
enum : int { kNobjPlain, kNobjSetRemoves, kNobjGrave, kNobjStairs, kNobjSet2Removes, kNobjWall, kNobjBarrier };
enum : int { kGrpOld, kGrpTiles, kGrpSigns, kGrpStatues, kGrpVolcanic, kGrpVanes, kGrpChests, kGrpShrubs, kGrpStumps, kGrpYellow, kGrpMass, kGrpFans, kGrpProps, kGrpBarrier, kGrpN };
constexpr const char* kGrpName[kGrpN] = {"h82", "tiles", "signs", "statues", "volcanic", "vanes", "chests", "shrubs", "stumps", "yellow", "mass", "fans", "props", "barrier"};
// (from `group` on: OBJMORE's kinds only. bch: the model file when not the name; m1, m2: its models when not just the first; arg0: only the stage entries with
// this ARG[0] (-1: all); mass: listed in System with TYP 9; light: the actor profile's LightType (ActorProfile.szs); arg18, layer: as the game makes them)
struct NobjKind { int id; const char* name; bool common; int rule; int group = kGrpOld; const char* bch = nullptr; const char* m1 = nullptr; const char* m2 = nullptr;
                  int arg0 = -1; bool mass = false; int light = 1; uint32_t arg18 = 0, layer = 0;
                  int opened_of = 0; };   // (opened_of: an opened pose of the kind with that id; it has no stage entry of its own)
constexpr NobjKind kNobjKinds[] = {
    {192, "TombNormal", false, kNobjGrave}, {193, "TombBoneA", false, kNobjGrave}, {194, "TombStairs", false, kNobjStairs},
    {86, "RockLLight", true, kNobjPlain}, {249, "RockLDark", true, kNobjPlain},
    {200, "DoorHouse", false, kNobjPlain}, {404, "DoorHyruleSmall", false, kNobjPlain}, {380, "DoorHyruleLarge", false, kNobjSetRemoves}, {413, "DoorHyruleGate", false, kNobjPlain},
    {375, "DoorChurch", false, kNobjSetRemoves}, {502, "DoorOre", false, kNobjPlain}, {39, "DoorSwitchEast", false, kNobjSet2Removes}, {374, "DoorSwitchWind", false, kNobjSet2Removes},
    {113, "DoorSwitch", false, kNobjPlain}, {441, "DoorGanon", false, kNobjPlain},
    {239, "WallBreakFieldLight", false, kNobjSetRemoves}, {240, "WallBreakFieldDark", false, kNobjSetRemoves}, {326, "WallBreakBigM", false, kNobjSetRemoves},
    {327, "WallBreakBigL", false, kNobjSetRemoves}, {450, "WallBreakO37", false, kNobjWall}, {533, "WallBreakO33A", false, kNobjWall},
    {534, "WallBreakO33B", false, kNobjWall}, {474, "WallBreakHouseDark", false, kNobjSetRemoves}, {505, "WallBreakGateDark", false, kNobjSetRemoves},
    // ---- OBJMORE (model names as in the BCHs; TileTornado and grass make their own material states and take layer 0x24, OBJS2 and OBJ2) ----
    {303, "TileTornado", false, kNobjPlain, kGrpTiles, nullptr, nullptr, nullptr, -1, false, 1, 1, 0x24},
    {120, "Signboard", false, kNobjPlain, kGrpSigns, nullptr, "Signboard_Upper", "Signboard_Lower"},
    {542, "SignboardRental", false, kNobjPlain, kGrpSigns, nullptr, "Signboard_Upper", "Signboard_Lower"},
    // (the statue's second model is the item its ARG[0] names: the case table at 0x240F00 of the USA code)
    {183, "StatueHint-Bow", false, kNobjPlain, kGrpStatues, "StatueHint", "StatueHint", "Bow", 2, false, 0},
    {183, "StatueHint-Hammer", false, kNobjPlain, kGrpStatues, "StatueHint", "StatueHint", "Hammer", 3, false, 0},
    {183, "StatueHint-Tornado", false, kNobjPlain, kGrpStatues, "StatueHint", "StatueHint", "Tornado", 8, false, 0},
    // (MojVolcanicRock: own flag 0 set = gone, ctor 002CAED0; its model is its resource list's entry ARG[0]: RockSLight / RockSLightB is INFERRED)
    {100, "VolcanicRock0", true, kNobjSetRemoves, kGrpVolcanic, "RockSLight", nullptr, nullptr, 0, false, 0},
    {100, "VolcanicRock1", true, kNobjSetRemoves, kGrpVolcanic, "RockSLightB", nullptr, nullptr, 1, false, 0},
    {165, "Telephone", false, kNobjPlain, kGrpVanes, nullptr, nullptr, nullptr, -1, false, 0},
    // (opening a chest sets its own flag 1 (ARG[5], ARG[7]): 003263A0-003263AC. An opened one is left out until Link is there)
    {35, "TreasureBoxS", false, kNobjSet2Removes, kGrpChests, nullptr, nullptr, nullptr, -1, false, 0},
    {410, "ShrubLight", false, kNobjPlain, kGrpShrubs, nullptr, "ShrubLight_Lower", "ShrubLight_Upper", -1, true, 1},
    {122, "TreeStumpLight", false, kNobjPlain, kGrpStumps, nullptr, nullptr, nullptr, -1, true, 1},
    {251, "TreeLight_Yellow", false, kNobjPlain, kGrpYellow, nullptr, nullptr, nullptr, -1, true, 1},
    {51, "GrassLight", true, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 0, 1, 0x24},
    {118, "LawnLight", false, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 0},
    {89, "PotLight", true, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 0},
    {106, "HammerStopLight", false, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 0, 0, 0x24},
    {69, "RockSLight", true, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 0},
    {110, "TreeLight", false, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 1},
    {256, "TreeApple", false, kNobjPlain, kGrpMass, nullptr, nullptr, nullptr, -1, true, 1},
    // (H83: MojOutFanS / MojOutFanL draw FanSWind / FanLWind of FieldLight35's pack: the only fan models there; LightType 1)
    {352, "OutFanS", false, kNobjPlain, kGrpFans, "FanSWind"},
    {353, "OutFanL", false, kNobjPlain, kGrpFans, "FanLWind"},
    // ---- GRAVE: still objects that were never drawn next door (left out: CrossBoard, SwitchHit, SwitchStep, StoneBeauty: research/evidence/GRAVE) ----
    {400, "PebbleLight", false, kNobjPlain, kGrpProps},
    {320, "Scarecrow", false, kNobjPlain, kGrpProps},
    // (there only with its own flag 0 set and its flag 1 not: 00135D70-00135DB8)
    {174, "Barrier", true, kNobjBarrier, kGrpBarrier},
    // ---- GRAVE: opened poses (ids below 0: never matched with a stage entry) ----
    {-2, "TombStairsOpen", false, kNobjPlain, kGrpOld, "TombStairs", nullptr, nullptr, -1, false, 1, 0, 0, 194},
    {-3, "TreasureBoxSOpen", false, kNobjPlain, kGrpChests, "TreasureBoxS", nullptr, nullptr, -1, false, 0, 0, 0, 35},
    // (a broken wall with rubble: its meshes "before" and "after" swap, 00309548; the other walls vanish)
    {-4, "WallBreakO37Broken", false, kNobjPlain, kGrpOld, "WallBreakO37", nullptr, nullptr, -1, false, 1, 0, 0, 450},
    {-5, "WallBreakO33ABroken", false, kNobjPlain, kGrpOld, "WallBreakO33A", nullptr, nullptr, -1, false, 1, 0, 0, 533},
    {-6, "WallBreakO33BBroken", false, kNobjPlain, kGrpOld, "WallBreakO33B", nullptr, nullptr, -1, false, 1, 0, 0, 534},
};
constexpr int kNobjN = static_cast<int>(std::size(kNobjKinds));
static_assert(kNobjN <= 64, "pica_vk_objects.inc NOBJ_KINDS");
constexpr int NobjIndexOf(int id) { for (int k = 0; k < kNobjN; k++) if (kNobjKinds[k].id == id) return k; return -1; }
int NobjPoseOf(int id) { for (int k = 0; k < kNobjN; k++) if (kNobjKinds[k].opened_of == id) return k; return -1; }
struct Nobj { int kind; float x, y, z, rx, ry, rz; int flg[4]; int arg4, arg6, arg5, arg7; };
// which groups are on: bit 1 << group (PWR_ALBW_OBJ_MORE)
unsigned ObjMore() {
    static const unsigned v = [] {
        const char* e = std::getenv("PWR_ALBW_OBJ_MORE");
        const unsigned all = ((1u << kGrpN) - 1u) & ~1u;
        unsigned m = 0;
        if (!e || !*e || !std::strcmp(e, "1")) m = all & ~(1u << kGrpBarrier);   // (H85: the barrier is drawn as streaks, not as the game's curtain: only when asked for)
        else if (!std::strcmp(e, "all")) m = all;
        else if (std::strcmp(e, "0")) {
            const std::string list = std::string(",") + e + ",";
            for (int g = 1; g < kGrpN; g++) if (list.find(std::string(",") + kGrpName[g] + ",") != std::string::npos) m |= 1u << g;
        }
        std::string on;
        for (int g = 1; g < kGrpN; g++) if (m >> g & 1) on += std::string(" ") + kGrpName[g];
        // (the game's lean is not applied to ours: with the lean on, the Mass objects stay the game's models)
        if ((m >> kGrpMass & 1) && !(NoLean() && ObjMgrOn())) { m &= ~(1u << kGrpMass); std::fprintf(stderr, "albw: obj more: mass: OFF, it needs PWR_ALBW_NEIGHBOUR_OBJECTS=1 and PWR_ALBW_NO_LEAN=1: the Mass objects as before\n"); on = ""; for (int g = 1; g < kGrpN; g++) if (m >> g & 1) on += std::string(" ") + kGrpName[g]; }
        const bool all_on = ObjAllOn();
        std::fprintf(stderr, "albw: obj more: PWR_ALBW_OBJ_MORE=%s: groups on:%s%s\n", e ? e : "(not set)", on.empty() ? " none" : on.c_str(), !all_on && m ? ": IGNORED, PWR_ALBW_OBJ_ALL is off" : "");
        return all_on ? m : 0u;
    }();
    return v;
}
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
            int argv[8]; ints(ev, "ARG", argv, 8);
            int k = 0;
            while (k < kNobjN && !(kNobjKinds[k].id == id && (kNobjKinds[k].arg0 < 0 || kNobjKinds[k].arg0 == argv[0]))) k++;
            if (k == kNobjN) continue;
            const NobjKind& kd = kNobjKinds[k];
            if (kd.group != kGrpOld && !(ObjMore() >> kd.group & 1)) continue;
            const bool rock = kd.group == kGrpOld ? kd.common : kd.mass;   // (rocks and the Mass kinds are listed twice: the System entry only)
            if (rock == objs) continue;
            int tt; uint32_t tv;
            if (!stage.Get(ev, "TYP", tt, tv)) continue;
            const int typ = static_cast<int32_t>(tv);
            if (!(rock ? typ == 9 : typ == 1 || (kd.group != kGrpOld && (typ == 3 || typ == 4))) || !stage.Get(ev, "SRT", t, v)) continue;
            const auto srt = stage.Items(v);
            if (srt.size() < 9) continue;
            float f[9];
            for (int i = 0; i < 9; i++) f[i] = Byaml::Num(srt[i].first, srt[i].second);
            Nobj o{};
            o.kind = k; o.x = px + f[6]; o.y = py + f[7]; o.z = pz + f[8]; o.rx = f[3]; o.ry = f[4]; o.rz = f[5];
            ints(ev, "FLG", o.flg, 4);
            o.arg4 = argv[4]; o.arg6 = argv[6]; o.arg5 = argv[5]; o.arg7 = argv[7];
            nobj_areas[archive].push_back(o);
            if (nobj_bch[k].empty()) {
                const std::vector<uint8_t>& a2 = kd.common ? Common().arc : arc;
                const auto& f2 = kd.common ? Common().files : files;
                const auto it = f2.find(SarcHash(std::string("World/Actor/") + (kd.bch ? kd.bch : kd.name) + ".bch", kd.common ? Common().key : key));
                if (it != f2.end()) nobj_bch[k].assign(a2.begin() + it->second.first, a2.begin() + it->second.second);
            }
        }
    }
}

// ---- flags ----
std::map<std::pair<int, int>, bool> flag_cache;   // (scope, number); emptied every 30 frames
bool NFlag(const CPU& at, int scope, int number) {
    if (number <= 0 || scope == 1 || scope < 0 || scope > 4) return false;   // (scope 1 is the current AREA's own: not readable for another one: taken as not set, a guess)
    static const std::map<std::pair<int, int>, std::pair<bool, unsigned>> forced = [] {   // (PWR_ALBW_OBJ_TEST_FLAGS)
        std::map<std::pair<int, int>, std::pair<bool, unsigned>> m;
        for (const char* p = std::getenv("PWR_ALBW_OBJ_TEST_FLAGS"); p && *p; p = std::strchr(p, ',') ? std::strchr(p, ',') + 1 : nullptr) {
            int sc, num, v; unsigned until = ~0u;
            if (std::sscanf(p, "%d:%d=%d@%u", &sc, &num, &v, &until) >= 3) { m[{sc, num}] = {v != 0, until}; std::fprintf(stderr, "albw: obj opened: TEST: flag %d:%d taken as %s until frame %u\n", sc, num, v ? "set" : "not set", until); }
        }
        return m;
    }();
    if (const auto f = forced.find({scope, number}); f != forced.end() && frame_no < f->second.second) return f->second.first;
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

struct AlVals { bool ok = false; int set[3] = {0, 0, 0}; uint8_t col[3][16] = {}; float dir[3][3] = {}, amb[3][3] = {}; };   // CROSSCOST (area_light.inc)
AlVals AlValsOf(int32_t base); bool AlSame(const AlVals& a, const AlVals& b); void AlValsLog(const char* what, const AlVals& a); bool AlKeep(); bool LightLog();
struct NobjState { int state = 0, got = 0, meshes = 0; unsigned tries = 0; int32_t base = -1; bool had = false; uint32_t lights = 0; AlVals vals; };
bool AreaLightOn(); uint32_t AlHash(int32_t base);   // LIGHT3 (area_light.inc)   // (had: recorded before)   // state: 0 wanted, 1 recorded, 2 given up
NobjState nobj_state[kNobjN];
int nobj_loaded = -1;                  // the kind whose template model is up
unsigned nobj_since = 0, nobj_free_at = 0;
std::mutex nobj_lock;                  // the template and the instances, shared with the renderer
struct NobjTemplate { uint32_t lo = 0, hi = 0, serial = 0; int kind = -1, got = 0; float pos[3] = {0, 0, 0}; } nobj_tmpl;
struct NobjInst { int kind; float r[9]; float p[3]; int own; int area; };   // (own, H80: 1 in the area the game has just taken over: ours until the game's own is drawn; 2 in the one just left: not yet ours. area: OBJMORE, for the view cull)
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
// DOORREC (2026-12-24): PWR_ALBW_OBJ_UNJAM=1 (default; 0 = off): a state loaded while a template was up takes its model and its marker (kNobjKeep) away. The template
//   is then let go here too, and its kind made again; before, nobj_loaded kept it for good, and no other kind was recorded for the rest of the run.
// PWR_ALBW_OBJ_TEST_HOLD=<kind's name>: a test: that kind's template stays up until a state is loaded.
bool ObjUnjamOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_UNJAM"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: obj all: PWR_ALBW_OBJ_UNJAM=%d (1: a model kind whose recording a loaded state cut off is recorded again)\n", on ? 1 : 0); return on; }(); return v; }
// FAULTS4 (2026-12-25): PWR_ALBW_OBJ_SOON=1 (default; 0 = off): a kind that has no record yet is recorded before those that are only made again for another light (the castle's
//   doors: the title's map has every kind but them, as the castle is the game's own area there), and h82's kinds keep their old record on show meanwhile, as OBJMORE's do.
bool ObjSoonOn() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_OBJ_SOON"); const bool on = !(e && *e == '0');
    std::fprintf(stderr, "albw: obj all: PWR_ALBW_OBJ_SOON=%d (1: a kind without a record is recorded before those made again, and an old record stays on show till then)\n", on ? 1 : 0); return on; }(); return v; }
void NobjDrop(const CPU& at, const char* why) {
    if (rd32(kNobjKeep) != kNobjMagic) {
        if (nobj_loaded < 0 || !ObjUnjamOn()) return;
        std::fprintf(stderr, "albw: obj all: %s: its model went while it was being recorded (%s): it is made again (frame %u)\n", kNobjKinds[nobj_loaded].name, why, frame_no);
        { std::lock_guard<std::mutex> g(nobj_lock); nobj_tmpl.lo = nobj_tmpl.hi = 0; }
        nobj_loaded = -1;
        nobj_free_at = frame_no;
        return;
    }
    { std::lock_guard<std::mutex> g(nobj_lock); nobj_tmpl.lo = nobj_tmpl.hi = 0; }
    const uint32_t model = rd32(kNobjKeep + 4), res = rd32(kNobjKeep + 8), heap = rd32(kNobjKeep + 12), model2 = rd32(kNobjKeep + 16);
    wr32(kNobjKeep + 16, 0);
    wr32(kNobjKeep, 0);
    nobj_loaded = -1;
    nobj_free_at = frame_no;
    if (heap < kNobjBase || heap >= kNobjBase + kNobjSize) return;
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, heap);
    if (model && InScene(model)) VCall(at, model, 0);
    if (model2 && InScene(model2)) VCall(at, model2, 0);
    if (res) VCall(at, res, 0x0C);
    Call(at, kSetCurrentHeap, mgr, prev);
    (void)why;
}

bool NobjLoad(const CPU& at, int k, int32_t light, float lx, float lz) {
    const NobjKind& kd = kNobjKinds[k];
    NobjState& st = nobj_state[k];
    auto give_up = [&](const char* why) { st.state = 2; std::fprintf(stderr, "albw: obj all: %s: LEFT OUT everywhere: %s\n", kd.name, why); return false; };
    const int from = kd.opened_of ? NobjIndexOf(kd.opened_of) : k;   // (an opened pose: the closed kind's file)
    if (from < 0 || nobj_bch[from].empty()) return give_up("no model file in the game's archives");
    std::vector<uint8_t> bch = nobj_bch[from];
    const bool lid_off = kd.opened_of == 35;
    // a rubble wall: one of its meshes "before" / "after" off, as the game has it whole or broken
    const bool wall = kNobjKinds[from].rule == kNobjWall && (ObjWall(kNobjKinds[from].id) & (kd.opened_of ? kOpenRubble : kOpenWalls));
    const char* wall_off = !wall ? nullptr : kd.opened_of ? "before" : "after";
    if ((lid_off || wall) && (!rt_has_code(kMeshShow) || !rt_has_code(kMeshFind))) return give_up("no code to switch its meshes off");
    std::string names[2];
    int which[2] = {0, -1};
    {
        BchFile bf;
        std::memset(&bf, 0, sizeof bf);
        std::vector<uint8_t> copy = bch;
        if (bch_load(&bf, copy.data(), copy.size()) == 0 && bf.model_count > 0) {
            const char* want[2] = {kd.m1, kd.m2};
            if (!kd.m1) { if (bf.models[0].name) names[0] = bf.models[0].name; }
            else for (int m = 0; m < 2 && want[m]; m++)
                for (int i = 0; i < bf.model_count; i++)
                    if (bf.models[i].name && !std::strcmp(bf.models[i].name, want[m])) { names[m] = bf.models[i].name; which[m] = i; break; }
        }
        bch_free(&bf);
    }
    if (names[0].empty() || (kd.m2 && names[1].empty())) return give_up("its file has no such model");
    int meshes = 0;
    for (int m = 0; m < 2; m++) {
        if (names[m].empty()) continue;
        Area named{};
        named.archive = names[m];
        int indices = 0;
        std::vector<int> counts;
        const std::vector<size_t> boxes = NnFindBoxes(bch, named, &indices, &counts, which[m]);
        NnOpenBoxes(bch, boxes);   // (every mesh drawn wherever the model is)
        meshes += static_cast<int>(counts.size());
    }
    st.meshes = wall ? (kd.opened_of ? 4 : 3) : meshes - (lid_off ? 2 : 0);   // (a rubble wall: node "before" has 3 meshes, "after" 4)
    if (StraightOn()) StraightBytes(bch, nullptr, kd.bch ? kd.bch : kd.name, 0.f, 0.f, StraightNormals(), nullptr, StraightGroups());   // STRAIGHT2 (the church door), STRAIGHT4 (signs, bushes, palms)
    // (GRAVES1: after the straightening, which goes by the points' places in the file's pose; the bone then carries the straightened stone)
    if (kd.opened_of == 194) {   // the bone "Tomb" (scale 1, turn 0, place 0 -0.15 0 in the file): where TombOpen ends
        const float bind[9] = {1.f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.f, -0.15f, 0.f};
        size_t at_bone = 0; int found = 0;
        for (size_t o = 0; o + sizeof bind <= bch.size(); o += 4) if (!std::memcmp(bch.data() + o, bind, sizeof bind)) { at_bone = o; found++; }
        if (found != 1) return give_up("the grave stone's bone was not found in its file");
        const float z = -1.35f;
        std::memcpy(bch.data() + at_bone + 8 * 4, &z, 4);
    }
    const uint32_t n = static_cast<uint32_t>(bch.size());
    std::memset(g_mem + kNobjBase, 0, kNobjSize);
    uint32_t scratch = kScratch;
    const uint32_t heap = Call(at, kExpHeapCreate, kNobjBase, kNobjSize, PutString(scratch, "NeighbourObject"), 0);
    if (!heap) return give_up("no heap");
    wr32(kNobjKeep + 4, 0); wr32(kNobjKeep + 8, 0); wr32(kNobjKeep + 16, 0); wr32(kNobjKeep + 12, heap); wr32(kNobjKeep, kNobjMagic);
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, heap);
    const uint32_t data = Call(at, kNew, n, heap, 0x80);
    const uint32_t res = data ? Call(at, kNewBchResource, 0, heap, 4) : 0;
    uint32_t model = 0;
    bool all_made = true;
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
        uint32_t mres[2] = {0, 0};
        for (int m = 0; m < 2; m++) if (!names[m].empty()) { uint32_t es = kScratch; mres[m] = Call(at, kModelResource, res, PutString(es, names[m])); all_made = all_made && mres[m] != 0; }
        if (all_made) {
            {   // known to the renderer before the model can be drawn
                std::lock_guard<std::mutex> g(nobj_lock);
                nobj_tmpl.lo = kNobjBase; nobj_tmpl.hi = kNobjBase + kNobjSize; nobj_tmpl.serial++; nobj_tmpl.kind = k; nobj_tmpl.got = 0;
                std::memcpy(nobj_tmpl.pos, pos, sizeof pos);
            }
            for (int m = 0; m < 2; m++) {
                if (names[m].empty()) continue;
                const uint32_t arg = (scratch + 15) & ~15u;
                std::memset(g_mem + arg, 0, 64);
                uint32_t es = arg + 64;
                const uint32_t empty = PutString(es, "");
                wr32(arg + 0x00, rd32(empty)); wr32(arg + 0x04, rd32(empty + 4));
                wr32(arg + 0x08, rd32(empty)); wr32(arg + 0x0C, rd32(empty + 4));
                wr32(arg + 0x10, mres[m]);
                wr32(arg + 0x18, kd.arg18);
                g_mem[arg + 0x38] = 1;
                g_mem[arg + 0x39] = 0xC4;
                const uint32_t made = Call(at, kModelCreate, arg);
                if (!made) { all_made = false; continue; }
                wr32(kNobjKeep + (m ? 16u : 4u), made);
                if (!m) model = made;
                if (lid_off && !m) { Call(at, kMeshShow, made, 0, 0); Call(at, kMeshShow, made, 0, 1); }
                if (wall_off && !m) { uint32_t ws = arg + 64; const uint32_t idx = Call(at, kMeshFind, made, PutString(ws, wall_off)); Call(at, kMeshShow, made, 0, idx);
                    std::fprintf(stderr, "albw: obj opened: %s: mesh \"%s\" (%d) off\n", kd.name, wall_off, static_cast<int>(idx)); }
                const float mat[12] = {1, 0, 0, pos[0], 0, 1, 0, pos[1], 0, 0, 1, pos[2]};
                std::memcpy(g_mem + made + MLocal, mat, sizeof mat);
                wr32(made + MFlags, rd32(made + MFlags) | MFlagDirty);
                const float one = 1.f;
                for (uint32_t o = 0x74; o <= 0x7C; o += 4) std::memcpy(g_mem + made + o, &one, 4);
                if (LightSetOn()) LightSetBind(at, made, light);
                Call(at, kWorldMatrix, made);
                if (kd.layer) VCall(at, made, 0x10, kd.layer);
            }
        }
    }
    Call(at, kSetCurrentHeap, mgr, prev);
    if (!model || !all_made) { NobjDrop(at, "failed"); return give_up("the game did not make its model"); }
    nobj_loaded = k;
    nobj_since = frame_no;
    st.base = light;
    st.lights = AreaLightOn() ? AlHash(light) : 0;   // LIGHT3
    st.vals = AreaLightOn() ? AlValsOf(light) : AlVals{};
    return true;
}

// ---- OBJMORE: the light-set base of the new kinds ----
// The game's own model of a kind, found where the stage puts one, says which base it carries; until one has been seen (at the terrain's present base), the
// profile's LightType decides: 1 (signs, tiles, shrubs, stumps, trees) the terrain's base, 0 (grass, chests, statues, vanes, rocks) three less (the game's
// terrain at base 3 has its grass at 0; at 15 at 12).
struct NobjSeen { int32_t base = -1, terrain = -1; } nobj_seen[kNobjN];
int32_t NobjWantBase(int k, int32_t terrain) {
    if (kNobjKinds[k].opened_of) k = NobjIndexOf(kNobjKinds[k].opened_of);
    const NobjKind& kd = kNobjKinds[k];
    if (kd.group == kGrpOld) return terrain;
    if (nobj_seen[k].base >= 0 && nobj_seen[k].terrain == terrain) return nobj_seen[k].base;
    for (int j = 0; j < kNobjN; j++) if (kNobjKinds[j].group != kGrpOld && kNobjKinds[j].light == kd.light && nobj_seen[j].base >= 0 && nobj_seen[j].terrain == terrain) return nobj_seen[j].base;
    return kd.light ? terrain : terrain >= 3 ? terrain - 3 : 0;
}
void NobjSeenScan(int32_t terrain) {
    static std::map<std::pair<int, int>, std::vector<std::pair<std::array<float, 3>, int>>> cells;   // (the new kinds' places of the whole map)
    static bool built;
    if (!built) {
        built = true;
        for (const Area& a : areas) {
            const auto list = a.wood < 0 ? nobj_areas.find(a.archive) : nobj_areas.end();
            if (list == nobj_areas.end()) continue;
            for (const Nobj& o : list->second)
                if (kNobjKinds[o.kind].group != kGrpOld) cells[{static_cast<int>(std::floor(o.x / 2.f)), static_cast<int>(std::floor(o.z / 2.f))}].push_back({{o.x, o.y, o.z}, o.kind});
        }
    }
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (cells.empty() || scene < 0x00100000u || !k_region_state(scene)) return;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    std::map<int, std::map<int32_t, int>> hist;
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) break;
        const uint32_t model = n - 0x10;
        n = rd32(n + 4);
        if (!k_region_state(model + 0x170)) continue;
        float t[3];
        std::memcpy(&t[0], g_mem + model + MLocal + 12, 4); std::memcpy(&t[1], g_mem + model + MLocal + 28, 4); std::memcpy(&t[2], g_mem + model + MLocal + 44, 4);
        if (!(std::fabs(t[0]) < 1e5f) || !(std::fabs(t[2]) < 1e5f)) continue;
        const int cx = static_cast<int>(std::floor(t[0] / 2.f)), cz = static_cast<int>(std::floor(t[2] / 2.f));
        int hit = -1;
        for (int dx = -1; dx <= 1 && hit < 0; dx++) for (int dz = -1; dz <= 1 && hit < 0; dz++) {
            const auto it = cells.find({cx + dx, cz + dz});
            if (it == cells.end()) continue;
            for (const auto& [p, k] : it->second) if (std::fabs(p[0] - t[0]) < .05f && std::fabs(p[1] - t[1]) < .3f && std::fabs(p[2] - t[2]) < .05f) { hit = k; break; }
        }
        if (hit < 0) continue;
        bool ours = false;
        for (uint32_t k = 0; k < kObjMax && !ours; k++) ours = ObjSlot(k) && ObjPtr(k) == model;
        for (int i = 0; i < kSlots && !ours; i++) ours = ReadSlot(i).area >= 0 && ReadSlot(i).model == model;
        if (ours) continue;
        const int32_t b = static_cast<int32_t>(rd32(model + 0x15c));
        if (b >= 0 && b <= 15) hist[hit][b]++;
    }
    for (const auto& [k, h] : hist) {
        int32_t best = h.begin()->first;
        for (const auto& [b, c] : h) if (c > h.at(best)) best = b;
        if (nobj_seen[k].base != best || nobj_seen[k].terrain != terrain)
            std::fprintf(stderr, "albw: obj more: light: the game's own %s models carry base %d (the terrain %d, LightType %d; frame %u)\n", kNobjKinds[k].name, best, terrain, kNobjKinds[k].light, frame_no);
        nobj_seen[k] = {best, terrain};
    }
}

// the Mass group on, and no Mass kind given up: then the Mass objects of every loaded area are ours (else as before: h82's models within the radius)
bool NobjMassOurs() {
    if (!(ObjMore() >> kGrpMass & 1)) return false;
    for (int k = 0; k < kNobjN; k++) if (kNobjKinds[k].group == kGrpMass && nobj_state[k].state == 2) return false;
    return true;
}
// a stage entry's turn (rows)
void NobjTurn(const Nobj& o, float r[9]) {
    const float ax = o.rx * 0.01745329252f, ay = o.ry * 0.01745329252f, az = o.rz * 0.01745329252f;
    const float sa = std::sin(ax), ca = std::cos(ax), sb = std::sin(ay), cb = std::cos(ay), sc = std::sin(az), cc = std::cos(az);
    const float m[9] = {cb * cc, sa * sb * cc - ca * sc, ca * sb * cc + sa * sc, cb * sc, sa * sb * sc + ca * cc, ca * sb * sc - sa * cc, -sb, sa * cb, ca * cb};
    std::memcpy(r, m, sizeof m);
}
// each frame, after the loads: the template in hand taken down once recorded, the next one made, the places published
void NobjFrame(const CPU& at, float lx, float lz) {
    if (!ObjAllOn()) return;
    ObjOpened();   // (its log line)
    ObjUnjamOn();
    if (frame_no % 30 == 0) flag_cache.clear();
    {   static unsigned loads = albw_state_loads();   // a state loaded: what it brought of a template is taken down; the records are our own and stay
        if (loads != albw_state_loads()) { loads = albw_state_loads(); NobjDrop(at, "a state loaded"); flag_cache.clear(); nobj_shown.clear(); nobj_entered.clear(); } }   // (the state's story and places, not the ones before)
    // the places of the loaded areas, but Link's own and the one still hidden at a crossing: the game draws those itself
    std::vector<NobjInst> inst;
    bool wanted[kNobjN] = {};
    static std::map<std::string, std::string> told, told_more;
    const bool more_log = ObjMore() && frame_no % 30 == 1;
    static unsigned stat_since[kSlots];   // (OBJMORE: the frame the copy's attached static models were first there; 0: not)
    const bool mass_ours = NobjMassOurs();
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
        // OBJMORE: the copy's own attached static models (OBJS2's tiles and signs): ours stay out of an area that has them, from 3 frames after they are there
        bool has_stat = false;
        if (ObjMore() && i >= 0 && ObjMgrOn()) {
            const bool t = !a.stat.empty() && ObjCountOf(i, nullptr, 2) > 0;
            if (!t) stat_since[i] = 0; else if (!stat_since[i]) stat_since[i] = frame_no;
            has_stat = t && frame_no - stat_since[i] >= 3;
        }
        int more_drawn[kGrpN] = {}, more_left[kGrpN] = {}, more_near = 0, more_opened = 0;
        std::map<std::string, int> more_out;
        for (const Nobj& o : list->second) {
            const NobjKind& kd = kNobjKinds[o.kind];
            const bool appears = !o.flg[2] || NFlag(at, o.flg[0], o.flg[2]);
            const bool goes = o.flg[3] && NFlag(at, o.flg[1], o.flg[3]);
            if (kd.group == kGrpMass && (!mass_ours || !KindWanted(kd.id))) continue;
            if (kd.group != kGrpOld) {
                const bool opened = (kd.rule == kNobjSetRemoves && o.arg6 && NFlag(at, o.arg4, o.arg6)) || (kd.rule == kNobjSet2Removes && o.arg7 && NFlag(at, o.arg5, o.arg7))
                    || (kd.rule == kNobjBarrier && ((o.arg6 && !NFlag(at, o.arg4, o.arg6)) || (o.arg7 && NFlag(at, o.arg5, o.arg7))));
                const int pose = opened && (ObjOpened() & kOpenChests) ? NobjPoseOf(kd.id) : -1;   // (the chest is the one kind here with a pose)
                const int kind = pose >= 0 ? pose : o.kind;
                if (!appears || goes || (opened && pose < 0)) { if (more_log) more_out[std::string(kGrpName[kd.group]) + (!appears ? " not there yet" : goes ? " gone" : " opened or broken")]++; continue; }
                wanted[kind] = true;
                const NobjState& st = nobj_state[kind];
                if (st.state != 1 && !st.had) { more_left[kd.group]++; continue; }
                const bool held = own && !entered && area == leaving;
                if (own && !entered && !held) continue;
                if (!entered && has_stat && (kd.id == 303 || kd.id == 120)) { more_near++; continue; }
                more_drawn[kd.group]++;
                if (pose >= 0) more_opened++;
                inst.push_back({kind, {}, {o.x, o.y, o.z}, held ? 2 : own ? 1 : 0, area});
                NobjTurn(o, inst.back().r);
                continue;
            }
            if (!appears) { out[{o.kind, "not there yet (event " + std::to_string(o.flg[2]) + ")"}]++; continue; }
            if (goes) { out[{o.kind, "gone (flag " + std::to_string(o.flg[3]) + " set)"}]++; continue; }
            const bool set = o.arg6 && NFlag(at, o.arg4, o.arg6);
            if (set && kd.rule == kNobjSetRemoves) { out[{o.kind, "opened or broken (flag " + std::to_string(o.arg6) + " set)"}]++; continue; }
            if (kd.rule == kNobjSet2Removes && (ObjOpened() & kOpenDoors) && o.arg7 && NFlag(at, o.arg5, o.arg7)) { out[{o.kind, "opened (flag " + std::to_string(o.arg7) + " set)"}]++; continue; }
            const int pose = set && ((kd.rule == kNobjStairs && (ObjOpened() & kOpenGrave)) || (kd.rule == kNobjWall && (ObjWall(kd.id) & kOpenRubble))) ? NobjPoseOf(kd.id) : -1;
            const int kind = pose >= 0 ? pose : o.kind;
            if (set && kd.rule == kNobjStairs && pose < 0) { out[{o.kind, "opened (flag " + std::to_string(o.arg6) + " set): the opened pose is not built"}]++; continue; }
            if (set && kd.rule == kNobjWall && pose < 0) { out[{o.kind, "broken (flag " + std::to_string(o.arg6) + " set)"}]++; continue; }
            if (set && kd.rule == kNobjGrave) at_place[o.kind]++;
            wanted[kind] = true;
            const NobjState& st = nobj_state[kind];
            if (st.state != 1 && !(st.had && st.state == 0 && ObjSoonOn())) { out[{kind, st.state == 2 ? "no record (see its LEFT OUT line)" : "not recorded yet"}]++; continue; }
            drawn[kind]++;
            const bool held = own && !entered && area == leaving;   // (published, switched on by NobjLeft)
            if (own && !entered && !held) continue;
            inst.push_back({kind, {}, {o.x, o.y, o.z}, held ? 2 : own ? 1 : 0, area});
            NobjTurn(o, inst.back().r);
        }
        if (i < 0) continue;
        if (more_log) {
            std::string line = own ? "Link's area or the one being crossed from: the game draws its own" : "drawn";
            if (!own) {
                for (int g = 1; g < kGrpN; g++) if (more_drawn[g]) line += std::string(" ") + kGrpName[g] + " " + std::to_string(more_drawn[g]) + ",";
                for (int g = 1; g < kGrpN; g++) if (more_left[g]) line += std::string(" ") + kGrpName[g] + " not recorded " + std::to_string(more_left[g]) + ",";
                if (more_opened) line += " (chests opened: " + std::to_string(more_opened) + "),";
                line += " left to the copy's static models " + std::to_string(more_near) + "; left out:";
                for (const auto& [why, c] : more_out) line += " " + std::to_string(c) + " " + why + ";";
                if (more_out.empty()) line += " none";
            }
            std::string& was = told_more[a.archive];
            if (was != line) { was = line; std::fprintf(stderr, "albw: obj more: %s (slot %d): %s (frame %u)\n", a.archive.c_str(), i, line.c_str(), frame_no); }
        }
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
    // OBJMORE: the game's own models' light bases, and a record made with another base is made again
    bool tfound = false;
    const int32_t terrain = LightSetBaseFor(areas[g_game_area >= 0 ? g_game_area : 0], &tfound);
    if (ObjMore() && LightSetOn() && tfound && nobj_loaded < 0) {
        if (frame_no % 20 == 3) NobjSeenScan(terrain);
        for (int k = 0; k < kNobjN; k++) {
            NobjState& st = nobj_state[k];
            if (kNobjKinds[k].group == kGrpOld || st.state != 1 || NobjWantBase(k, terrain) == st.base) continue;
            std::fprintf(stderr, "albw: obj more: %s: its light set base %d is now %d: recorded again (frame %u)\n", kNobjKinds[k].name, st.base, NobjWantBase(k, terrain), frame_no);
            st.state = 0; st.had = true;
        }
    }
    // LIGHT3: and a record made with other lights than the base's present ones, once those have stood still for 30 frames (the game fades them)
    if (AreaLightOn() && tfound && nobj_loaded < 0 && frame_no % 30 == 11) {
        static std::map<int32_t, uint32_t> before; std::map<int32_t, uint32_t> now; int again = 0;
        for (int k = 0; k < kNobjN; k++) {
            NobjState& st = nobj_state[k]; if (st.state != 1) continue;
            const int32_t b = NobjWantBase(k, terrain);
            if (!now.count(b)) now[b] = AlHash(b);
            if (!now[b] || now[b] == st.lights || !before.count(b) || before[b] != now[b]) continue;
            if (AlKeep()) {   // CROSSCOST: other words, the same light
                const AlVals v = AlValsOf(b); const bool same = AlSame(v, st.vals);
                if (LightLog()) { AlValsLog((std::string(kNobjKinds[k].name) + " base " + std::to_string(st.base) + ", recorded with").c_str(), st.vals); AlValsLog((std::string(same ? "SAME" : "OTHER") + ", now base " + std::to_string(b)).c_str(), v); }
                if (same) { st.lights = now[b]; continue; }
            }
            st.state = 0; st.had = true; again++;
        }
        before.swap(now);
        if (again) std::fprintf(stderr, "albw: area light: %d kinds of objects recorded again: the scene's lights are others (frame %u)\n", again, frame_no);
    }
    // the template
    if (nobj_loaded >= 0) {
        NobjState& st = nobj_state[nobj_loaded];
        int got;
        { std::lock_guard<std::mutex> g(nobj_lock); got = nobj_tmpl.got; }
        const unsigned age = frame_no - nobj_since;
        static const char* const hold = std::getenv("PWR_ALBW_OBJ_TEST_HOLD");
        if (hold && !albw_state_loads() && !std::strcmp(hold, kNobjKinds[nobj_loaded].name)) return;
        if (got >= st.meshes || age > 240) {
            const NobjKind& kd = kNobjKinds[nobj_loaded];
            if (got > 0) {
                st.state = 1; st.got = got; st.had = true; nobj_gen++;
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
    // (the Mass kinds first, then tiles, signs, the rest, h82's: what is missing longest is what is seen most)
    if (ObjSoonOn()) {   // FAULTS4
        bool again = false;
        for (int k = 0; k < kNobjN; k++) again = again || (nobj_state[k].had && nobj_state[k].state == 0);
        for (int k = 0; again && k < kNobjN && next < 0; k++) if (wanted[k] && nobj_state[k].state == 0 && !nobj_state[k].had && !nobj_state[k].tries) next = k;
    }
    for (const int g : {static_cast<int>(kGrpMass), static_cast<int>(kGrpTiles), static_cast<int>(kGrpSigns), -1})
        for (int k = 0; k < kNobjN && next < 0; k++) if (wanted[k] && nobj_state[k].state == 0 && (g < 0 || kNobjKinds[k].group == g)) next = k;
    if (next < 0 || ModelRoom() <= ObjMargin()) return;
    for (int i = 0; i < kSlots; i++) {   // (a slot of a loaded state reaching into the reserved range: wait for it to go)
        const SlotRec s = ReadSlot(i);
        if (s.size && (s.area >= 0 || frame_no - s.freed_frame <= 3) && s.base + s.size > kNobjBase) return;
    }
    if (LightSetOn() && !tfound) return;   // (the game's terrain has no light set yet)
    NobjLoad(at, next, NobjWantBase(next, terrain), lx, lz);
}
