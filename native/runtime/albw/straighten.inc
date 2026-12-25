// STRAIGHT2 (2026-12-23): PWR_ALBW_STRAIGHTEN (default: on). Part of neighbours.cpp (included inside its namespace, after wall_end.inc).
// Some buildings have their slant in their vertices (research/evidence/STRAIGHT1): the sanctuary's front leans north by 29 degrees. The listed meshes are
// sheared upright, z += tan(angle) * (y - base), so the foot does not move; the normals are left as authored unless asked. The same is done to our next-door copy
// (as its bytes are read), to the next-door copy of an actor's model (the church door) and, for the game's own models, to their vertices in the game's memory,
// found by their bytes when the renderer draws them (straighten_api.inc), and put back the same way when switched off. Bytes that are already straight (a saved
// state) are recognised, so nothing is sheared twice. Only our own numbers are written here; no game data, no code from elsewhere.
// STRAIGHT4: the things STRAIGHT3 found easy (its list A: bushes, signposts, garden walls, the two village arches, fences and the ranch gate, palms), and the
// game's cull boxes of a moved mesh widened by what moved (the file's, and the game's own in memory).
//   PWR_ALBW_STRAIGHTEN=1 or not set  everything but bushes and hera; View + D-pad down / up then shows the original / the straightened shape while playing
//   PWR_ALBW_STRAIGHTEN=0             off: the game's shapes
//   PWR_ALBW_STRAIGHTEN=<list>        only these groups: sanctuary,signs,walls,arches,fences,palms,bushes,graves,castle,statues,gales,palace,tent,hera,outer
//                                     (all: every group; the painted figures on straightened walls: paint.inc)
//   PWR_ALBW_STRAIGHTEN_NORMALS=1   the normals follow the shear too (the front is then lit a shade greyer; default: the authored ones, lit as before)
// kStraightFence: a shear for fences. A post (higher than wide) that already stands (leans under 8 degrees: the north-south runs) stays; a rail's points go with
// the post nearest to them, so a rail stays joined at both ends; a water trough (wide both ways and high) stays. Measured per connected piece from the points.
// GRAVES1 (research/evidence/WEDGE1): the graveyard (group graves). kStraightFront: only the front stands up. From `full` southward a point moves as in a shear;
// at `still` and north of it not at all; between, in proportion. With h = height above the base, t = tan(degrees):
// s = clamp((z - still) / max(full - t*h - still, 0.05), 0, 1), dz = t*h*s. (z: the world's for terrain, the model's for an actor.) The first box wins.
enum : int { kStraightShear, kStraightFence, kStraightFront };
enum : int { kGsSanctuary, kGsSigns, kGsWalls, kGsArches, kGsFences, kGsPalms, kGsBushes, kGsGraves, kGsCastle, kGsStatues, kGsGales, kGsPalace, kGsTent, kGsHera, kGsOuter, kGsN };
constexpr const char* kGsName[kGsN] = {"sanctuary", "signs", "walls", "arches", "fences", "palms", "bushes", "graves", "castle", "statues", "gales", "palace", "tent", "hera", "outer"};
// archive: the area; actor: nullptr = the area's terrain model, else World/Actor/<actor>.bch in the area's archive; material: nullptr = every mesh; place: an
// actor's place (the terrain's is the area's middle); lo..hi: the world box the rule takes; base: the height that stays put. A point takes the first rule it is in.
struct StraightRule { const char* archive; const char* actor; const char* material; float place[3]; float lo[3], hi[3]; float base, degrees; int mode, group; float full = 0.f, still = 0.f; };
constexpr StraightRule kStraightRules[] = {
    // the sanctuary. The back and sides of its doorway recess were authored at about 15 degrees, not 29: their own rule, or they would tip the other way
    {"FieldLight11", nullptr, "m_sp_church_parts", {0, 0, 0}, {-11.35f, -.1f, -62.f}, {-8.65f, 2.3f, -60.5f}, 0.f, 15.f, kStraightShear, kGsSanctuary},
    {"FieldLight11", nullptr, "m_sp_church_parts", {0, 0, 0}, {-15.f, -.1f, -64.7f}, {-5.f, 4.5f, -57.4f}, 0.f, 29.f, kStraightShear, kGsSanctuary},
    {"FieldLight11", nullptr, "m_sp_church_wall", {0, 0, 0}, {-15.f, -.1f, -64.7f}, {-5.f, 4.5f, -57.4f}, 0.f, 29.f, kStraightShear, kGsSanctuary},
    // the grass fringe round its foot: left alone, the upright wall would stand in front of it and hide it
    {"FieldLight11", nullptr, "m_o_grassAalp", {0, 0, 0}, {-15.f, -.1f, -64.7f}, {-5.f, .35f, -57.4f}, 0.f, 29.f, kStraightShear, kGsSanctuary},
    // the church door (an actor), authored to lie against the slanted front
    {"FieldLight11", "DoorChurch", nullptr, {-10.f, 0.f, -58.5f}, {-12.f, -1.f, -61.f}, {-8.f, 3.f, -57.f}, 0.f, 29.f, kStraightShear, kGsSanctuary},
    // STRAIGHT4 (research/evidence/STRAIGHT3 rows.txt; its north-south and trough rows are kStraightFence's now)
    {"FieldLight18", nullptr, "m_o_fence", {0, 0, 0}, {-27.98f, -0.40f, -28.15f}, {28.32f, 1.70f, 26.96f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight26", nullptr, "m_sp_fence", {0, 0, 0}, {-11.10f, 2.60f, 42.01f}, {0.10f, 4.70f, 42.99f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight21", nullptr, "m_o_fence", {0, 0, 0}, {-60.10f, -0.40f, -0.10f}, {-41.19f, 1.70f, 26.05f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight21", nullptr, "m_o_fence", {0, 0, 0}, {-60.10f, 2.60f, -0.10f}, {-41.19f, 4.70f, 26.05f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight35", nullptr, "m_o_fence", {0, 0, 0}, {41.85f, -0.40f, 69.90f}, {50.54f, 1.70f, 85.49f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight17", nullptr, "m_o_fence", {0, 0, 0}, {-59.10f, 2.60f, -2.74f}, {-41.20f, 4.70f, 0.10f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight24", nullptr, "m_o_fence", {0, 0, 0}, {-92.61f, -0.40f, 36.97f}, {-76.02f, 1.70f, 52.94f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight16", nullptr, "m_o_fence", {0, 0, 0}, {-110.10f, -0.40f, -32.10f}, {-65.90f, 1.70f, 26.99f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight16", nullptr, "m_o_fence", {0, 0, 0}, {-110.10f, 2.60f, -32.10f}, {-65.90f, 4.70f, 26.99f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight12", nullptr, "m_o_fence", {0, 0, 0}, {28.60f, -0.40f, -36.99f}, {36.85f, 1.70f, -36.01f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight13", nullptr, "m_o_fence", {0, 0, 0}, {54.40f, -0.40f, -52.49f}, {64.10f, 1.70f, -51.51f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight14", nullptr, "m_o_fence", {0, 0, 0}, {63.90f, -0.40f, -54.10f}, {82.10f, 1.70f, -49.01f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight23", nullptr, "m_o_fence", {0, 0, 0}, {-111.75f, -0.40f, 56.15f}, {-98.70f, 1.70f, 60.49f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight9", nullptr, "m_o_fence", {0, 0, 0}, {-88.15f, -0.40f, -54.49f}, {-77.90f, 1.70f, -31.40f}, 0.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight9", nullptr, "m_o_fence", {0, 0, 0}, {-88.15f, 2.60f, -54.49f}, {-77.90f, 4.70f, -31.40f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight6", nullptr, "m_o_fence", {0, 0, 0}, {-59.40f, 5.60f, -82.09f}, {-55.20f, 7.70f, -81.11f}, 6.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight8", nullptr, "m_o_fence", {0, 0, 0}, {-123.30f, 2.60f, -43.99f}, {-102.04f, 4.70f, -31.90f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight2", nullptr, "m_o_fence", {0, 0, 0}, {-47.15f, 5.60f, -116.10f}, {-40.15f, 7.70f, -109.06f}, 6.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight27", nullptr, "m_sp_fence", {0, 0, 0}, {-0.10f, 2.60f, 40.00f}, {8.14f, 4.70f, 42.99f}, 3.f, 17.0f, kStraightFence, kGsFences},   // fence
    {"FieldLight24", nullptr, "m_sp_fencedoor", {0, 0, 0}, {-84.00f, -0.70f, 45.00f}, {-80.00f, 1.80f, 47.50f}, 0.f, 15.0f, kStraightShear, kGsFences},   // ranch gate
    {"FieldLight9", nullptr, "m_sp_arch", {0, 0, 0}, {-80.40f, -0.50f, -38.30f}, {-73.60f, 4.70f, -35.50f}, 0.f, 19.0f, kStraightShear, kGsArches},   // arch by the fortune teller
    {"FieldLight16", nullptr, "m_sp_arch", {0, 0, 0}, {-75.90f, -0.50f, 26.20f}, {-69.10f, 4.70f, 29.00f}, 0.f, 19.0f, kStraightShear, kGsArches},   // village south-east arch
    {"FieldLight16", nullptr, "sp_gardener", {0, 0, 0}, {-120.30f, -0.10f, -16.10f}, {-70.80f, 1.40f, 27.10f}, 0.f, 21.3f, kStraightShear, kGsWalls},   // garden wall
    {"FieldLight16", nullptr, "sp_gardener", {0, 0, 0}, {-120.30f, 2.90f, -18.00f}, {-70.80f, 4.40f, -15.00f}, 3.f, 21.3f, kStraightShear, kGsWalls},   // garden wall
    {"FieldLight1", "Signboard", nullptr, {0, 0, 0}, {-9.00f, -9.00f, -9.00f}, {9.00f, 9.00f, 9.00f}, 0.f, 11.3f, kStraightShear, kGsSigns},   // signposts (turn 0 everywhere, one model in every archive)
    {"FieldLight10", "SignboardRental", nullptr, {0, 0, 0}, {-9.00f, -9.00f, -9.00f}, {9.00f, 9.00f, 9.00f}, 0.f, 11.0f, kStraightShear, kGsSigns},   // rental signs (turn 0 everywhere, one model in every archive)
    {"FieldLight10", "LawnLight", nullptr, {0, 0, 0}, {-9.00f, -9.00f, -9.00f}, {9.00f, 9.00f, 9.00f}, 0.f, 28.0f, kStraightShear, kGsBushes},   // bushes (turn 0 everywhere, one model in every archive)
    {"FieldLight11", "ShrubLight", nullptr, {0, 0, 0}, {-9.00f, -9.00f, -9.00f}, {9.00f, 9.00f, 9.00f}, 0.f, 14.0f, kStraightShear, kGsPalms},   // palms (turn 0 everywhere, one model in every archive)
    // GRAVES1: the graveyard (FieldLight12) and what continues in the sanctuary yard (11); research/evidence/WEDGE1 rows.txt, in its order
    {"FieldLight12", "TombNormal", nullptr, {0, 0, 0}, {-0.9000f, 0.2850f, -1.0000f}, {0.9000f, 2.1000f, 0.8000f}, 0.19f, 23.5000f, kStraightFront, kGsGraves, 0.53f, -0.68f},   // gravestone
    {"FieldLight12", "TombBoneA", nullptr, {0, 0, 0}, {-0.9000f, 0.2850f, -1.0000f}, {0.9000f, 2.1000f, 0.8000f}, 0.19f, 23.5000f, kStraightFront, kGsGraves, 0.53f, -0.68f},   // gravestone
    {"FieldLight12", "TombStairs", nullptr, {0, 0, 0}, {-0.9000f, 0.0600f, -1.0000f}, {0.9000f, 1.9500f, 0.8000f}, 0.04f, 23.5000f, kStraightFront, kGsGraves, 0.53f, -0.68f},   // gravestone over the stairs
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {19.0005f, -0.0100f, -42.0500f}, {20.4500f, 1.5050f, -40.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {18.9900f, 1.3000f, -42.0500f}, {19.0005f, 1.5050f, -40.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf, its edge on the post
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {18.9200f, 0.2600f, -40.9800f}, {19.0005f, 0.6000f, -40.4400f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // lower hinge
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {18.9200f, 0.9350f, -41.3600f}, {19.0005f, 1.2300f, -40.9150f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // upper hinge
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {22.5500f, -0.0100f, -42.0500f}, {23.9995f, 1.5050f, -40.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {23.9995f, 1.3000f, -42.0500f}, {24.0100f, 1.5050f, -40.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf, its edge on the post
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {23.9995f, 0.2600f, -40.9800f}, {24.0800f, 0.6000f, -40.4400f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // lower hinge
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {23.9995f, 0.9350f, -41.3600f}, {24.0800f, 1.2300f, -40.9150f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // upper hinge
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {17.9950f, 1.5100f, -42.0500f}, {19.0050f, 2.0500f, -41.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {17.9950f, 0.1900f, -42.0500f}, {19.0050f, 1.5050f, -40.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -40.55f, -41.58f},   // gate post, body
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {23.9950f, 1.5100f, -42.0500f}, {25.0050f, 2.0500f, -41.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {23.9950f, 0.1900f, -42.0500f}, {25.0050f, 1.5050f, -40.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -40.55f, -41.58f},   // gate post, body
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {4.9950f, 1.5100f, -44.0500f}, {6.0050f, 2.0500f, -43.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {4.9950f, 0.1900f, -44.0500f}, {6.0050f, 1.5050f, -42.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -42.55f, -43.58f},   // gate post, body
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {7.9950f, 1.5100f, -44.0500f}, {9.0050f, 2.0500f, -43.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {7.9950f, 0.1900f, -44.0500f}, {9.0050f, 1.5050f, -42.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -42.55f, -43.58f},   // gate post, body
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-11.9995f, -0.0100f, -53.0500f}, {-10.5500f, 1.5050f, -51.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-12.0100f, 1.3000f, -53.0500f}, {-11.9995f, 1.5050f, -51.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf, its edge on the post
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-12.0800f, 0.2600f, -51.9800f}, {-11.9995f, 0.6000f, -51.4400f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // lower hinge
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-12.0800f, 0.9350f, -52.3600f}, {-11.9995f, 1.2300f, -51.9150f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // upper hinge
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-9.4500f, -0.0100f, -53.0500f}, {-8.0005f, 1.5050f, -51.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-8.0005f, 1.3000f, -53.0500f}, {-7.9900f, 1.5050f, -51.1500f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // gate leaf, its edge on the post
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-8.0005f, 0.2600f, -51.9800f}, {-7.9200f, 0.6000f, -51.4400f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // lower hinge
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-8.0005f, 0.9350f, -52.3600f}, {-7.9200f, 1.2300f, -51.9150f}, 0.00f, 33.7000f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // upper hinge
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-13.0050f, 1.5100f, -53.0500f}, {-11.9950f, 2.0500f, -52.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-13.0050f, 0.1900f, -53.0500f}, {-11.9950f, 1.5050f, -51.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -51.55f, -52.58f},   // gate post, body
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-8.0050f, 1.5100f, -53.0500f}, {-6.9950f, 2.0500f, -52.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-8.0050f, 0.1900f, -53.0500f}, {-6.9950f, 1.5050f, -51.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -51.55f, -52.58f},   // gate post, body
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-12.0050f, 1.5100f, -44.0500f}, {-10.9950f, 2.0500f, -43.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-12.0050f, 0.1900f, -44.0500f}, {-10.9950f, 1.5050f, -42.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -42.55f, -43.58f},   // gate post, body
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-9.0050f, 1.5100f, -44.0500f}, {-7.9950f, 2.0500f, -43.1000f}, -100.00f, 0.2578f, kStraightShear, kGsGraves, 0.00f, 0.00f},   // post, ball (0.45 south, whole)
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-9.0050f, 0.1900f, -44.0500f}, {-7.9950f, 1.5050f, -42.0000f}, 0.20f, 35.8000f, kStraightFront, kGsGraves, -42.55f, -43.58f},   // gate post, body
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {23.9950f, 0.3500f, -54.9500f}, {25.0050f, 0.5500f, -53.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -54.12f, -54.88f},   // low wall, front foot at z -54
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {22.9950f, 0.3500f, -53.9500f}, {24.0050f, 0.5500f, -52.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -53.12f, -53.88f},   // low wall, front foot at z -53
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {-0.0050f, 0.3500f, -51.9500f}, {4.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {5.9950f, 0.3500f, -51.9500f}, {8.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {9.9950f, 0.3500f, -51.9500f}, {12.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {12.9950f, 0.3500f, -51.9500f}, {22.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {22.9950f, 0.3500f, -51.9500f}, {24.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {25.9950f, 0.3500f, -51.9500f}, {27.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {12.9950f, 0.3500f, -49.9500f}, {14.0050f, 0.5500f, -48.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -49.12f, -49.88f},   // low wall, front foot at z -49
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {17.9950f, 0.3500f, -49.9500f}, {19.0050f, 0.5500f, -48.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -49.12f, -49.88f},   // low wall, front foot at z -49
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {25.9950f, 0.3500f, -48.9500f}, {27.0050f, 0.5500f, -47.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -48.12f, -48.88f},   // low wall, front foot at z -48
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {12.9950f, 0.3500f, -46.9500f}, {15.0050f, 0.5500f, -45.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -46.12f, -46.88f},   // low wall, front foot at z -46
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {16.9950f, 0.3500f, -46.9500f}, {19.0050f, 0.5500f, -45.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -46.12f, -46.88f},   // low wall, front foot at z -46
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {25.9950f, 0.3500f, -45.9500f}, {27.0050f, 0.5500f, -44.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -45.12f, -45.88f},   // low wall, front foot at z -45
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {25.9950f, 0.3500f, -43.9500f}, {27.0050f, 0.5500f, -42.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -43.12f, -43.88f},   // low wall, front foot at z -43
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {-0.0050f, 0.3500f, -42.9500f}, {5.0050f, 0.5500f, -41.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -42.12f, -42.88f},   // low wall, front foot at z -42
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {8.9950f, 0.3500f, -42.9500f}, {10.0050f, 0.5500f, -41.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -42.12f, -42.88f},   // low wall, front foot at z -42
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {9.9950f, 0.3500f, -40.9500f}, {12.0050f, 0.5500f, -39.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -40.12f, -40.88f},   // low wall, front foot at z -40
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {12.9950f, 0.3500f, -40.9500f}, {15.0050f, 0.5500f, -39.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -40.12f, -40.88f},   // low wall, front foot at z -40
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {15.9950f, 0.3500f, -40.9500f}, {18.0050f, 0.5500f, -39.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -40.12f, -40.88f},   // low wall, front foot at z -40
    {"FieldLight12", nullptr, "m_sp_churchyard", {0, 0, 0}, {24.9950f, 0.3500f, -40.9500f}, {27.0050f, 0.5500f, -39.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -40.12f, -40.88f},   // low wall, front foot at z -40
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-17.0050f, 0.3500f, -54.9500f}, {-15.9950f, 0.5500f, -53.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -54.12f, -54.88f},   // low wall, front foot at z -54
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-17.0050f, 0.3500f, -51.9500f}, {-12.9950f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-7.0050f, 0.3500f, -51.9500f}, {0.0050f, 0.5500f, -50.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -51.12f, -51.88f},   // low wall, front foot at z -51
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-17.0050f, 0.3500f, -49.9500f}, {-15.9950f, 0.5500f, -48.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -49.12f, -49.88f},   // low wall, front foot at z -49
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-17.0050f, 0.3500f, -46.9500f}, {-15.9950f, 0.5500f, -45.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -46.12f, -46.88f},   // low wall, front foot at z -46
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-17.0050f, 0.3500f, -42.9500f}, {-11.9950f, 0.5500f, -41.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -42.12f, -42.88f},   // low wall, front foot at z -42
    {"FieldLight11", nullptr, "m_sp_churchyard", {0, 0, 0}, {-8.0050f, 0.3500f, -42.9500f}, {0.0050f, 0.5500f, -41.9900f}, 0.00f, 45.0000f, kStraightFront, kGsGraves, -42.12f, -42.88f},   // low wall, front foot at z -42
    // CASTLE2 (research/evidence/CASTLE1 rows.txt, stage A, in its order): the inner part of Hyrule Castle (FieldLight18). The first box wins, keep the order.
    // Stage B (the outer front wall, its towers, the main gate) is group outer, further down (CASTLE3)
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-2.1f, -0.1f, -19.7f}, {2.1f, 2.8f, -18.2f}, 0.f, 27.f, kStraightShear, kGsCastle},   // porch, panel behind the door
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-3.1f, -0.1f, -14.f}, {3.1f, 1.02f, -12.4f}, 0.f, 27.f, kStraightShear, kGsCastle},   // porch, plinths
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-3.1f, -0.1f, -19.7f}, {3.1f, 5.3f, -12.4f}, 0.5f, 33.69f, kStraightShear, kGsCastle},   // porch (base .5, as its door)
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-4.13f, 2.9f, -17.f}, {4.13f, 3.6f, -15.9f}, 0.5f, 33.69f, kStraightShear, kGsCastle},   // porch, ends of its gable
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-9.f, 3.93f, -18.f}, {-4.5f, 5.3f, -16.6f}, -3.17f, 20.f, kStraightShear, kGsCastle},   // lantern towers, knobs
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {4.5f, 3.93f, -18.f}, {9.f, 5.3f, -16.6f}, -3.17f, 20.f, kStraightShear, kGsCastle},   // lantern towers, knobs
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-10.f, -0.1f, -19.7f}, {10.f, 5.3f, -12.4f}, 0.f, 33.69f, kStraightShear, kGsCastle},   // the four lantern towers
    {"FieldLight18", nullptr, "m_sp_casroof", {0, 0, 0}, {-3.3f, 3.2f, -19.6f}, {3.3f, 3.3f, -18.9f}, -100.f, 0.9502f, kStraightShear, kGsCastle},   // porch roof, foot at the back
    {"FieldLight18", nullptr, "m_sp_casroof", {0, 0, 0}, {-3.3f, 3.2f, -19.6f}, {3.3f, 5.1f, -16.9f}, 0.5f, 33.69f, kStraightShear, kGsCastle},   // porch roof
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-15.05f, 2.9f, -22.9f}, {15.05f, 3.05f, -21.6f}, -100.f, 0.9502f, kStraightShear, kGsCastle},   // side doors, back of the lintel: with the terrace edge that hides it (CASTLE4)
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-15.05f, 2.05f, -22.9f}, {15.05f, 2.2f, -21.6f}, -100.f, 0.9502f, kStraightShear, kGsCastle},   // and its lower corners (not the panel's top at 2.4)
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-15.05f, -0.1f, -22.9f}, {15.05f, 3.05f, -21.6f}, 0.f, 15.f, kStraightShear, kGsCastle},   // side doors, panel
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-15.05f, -0.1f, -21.5f}, {15.05f, 3.05f, -19.3f}, 0.f, 33.69f, kStraightShear, kGsCastle},   // side doors, frame
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-10.7f, 1.9f, -20.5f}, {10.7f, 3.1f, -18.9f}, -100.f, 0.9502f, kStraightShear, kGsCastle},   // 2 corbels beside the side doors
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-16.2f, 1.9f, -20.5f}, {16.2f, 3.1f, -19.f}, -100.f, 0.559f, kStraightShear, kGsCastle},   // 2 corbels beside the side doors
    {"FieldLight18", nullptr, "m_sp_caswall", {0, 0, 0}, {-14.99f, -0.1f, -22.1f}, {14.99f, 3.1f, -14.9f}, 0.f, 33.69f, kStraightFront, kGsCastle, -19.f, -26.f},   // courtyard front wall
    {"FieldLight18", nullptr, "m_sp_caswall", {0, 0, 0}, {-16.1f, -0.1f, -22.1f}, {16.1f, 3.1f, -21.5f}, 0.f, 33.69f, kStraightFront, kGsCastle, -19.f, -26.f},   // courtyard front wall, its corners
    {"FieldLight18", nullptr, "m_sp_casedge", {0, 0, 0}, {-16.6f, 1.7f, -24.49f}, {16.6f, 3.3f, -18.9f}, -100.f, 0.9502f, kStraightFront, kGsCastle, -21.9f, -24.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_sp_casedge", {0, 0, 0}, {-11.6f, 1.7f, -18.9f}, {11.6f, 3.3f, -14.9f}, -100.f, 0.9502f, kStraightFront, kGsCastle, -21.9f, -24.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_sp_casfioor", {0, 0, 0}, {-16.6f, 1.7f, -24.49f}, {16.6f, 3.3f, -18.9f}, -100.f, 0.9502f, kStraightFront, kGsCastle, -21.9f, -24.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_sp_casfioor", {0, 0, 0}, {-11.6f, 1.7f, -18.9f}, {11.6f, 3.3f, -14.9f}, -100.f, 0.9502f, kStraightFront, kGsCastle, -21.9f, -24.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_sp_simbolhyrule", {0, 0, 0}, {-16.6f, 1.7f, -24.49f}, {16.6f, 3.3f, -18.9f}, -100.f, 0.9502f, kStraightFront, kGsCastle, -21.9f, -24.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_o_grassAalp", {0, 0, 0}, {-15.2f, 0.2f, -20.3f}, {15.2f, 0.4f, -13.4f}, 0.f, 33.69f, kStraightShear, kGsCastle},   // grass fringe
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-2.1f, 2.45f, -29.7f}, {2.1f, 5.65f, -27.9f}, 2.5f, 28.f, kStraightShear, kGsCastle},   // upper porch, panel behind the door
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-3.1f, 2.45f, -24.7f}, {3.1f, 3.52f, -23.4f}, 2.5f, 27.f, kStraightShear, kGsCastle},   // upper porch, plinths
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-5.f, 6.43f, -28.f}, {-4.f, 7.8f, -26.6f}, -0.67f, 20.f, kStraightShear, kGsCastle},   // upper lantern towers, knobs
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {4.f, 6.43f, -28.f}, {5.f, 7.8f, -26.6f}, -0.67f, 20.f, kStraightShear, kGsCastle},   // upper lantern towers, knobs
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-6.f, 2.45f, -29.8f}, {6.f, 7.8f, -23.4f}, 2.5f, 33.69f, kStraightShear, kGsCastle},   // upper porch and two lantern towers
    {"FieldLight18", nullptr, "m_sp_casroof", {0, 0, 0}, {-3.3f, 5.2f, -30.6f}, {3.3f, 7.6f, -26.9f}, 2.5f, 33.69f, kStraightShear, kGsCastle},   // upper porch roof
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-16.6f, 2.45f, -32.1f}, {16.6f, 5.6f, -26.9f}, 2.5f, 33.69f, kStraightFront, kGsCastle, -28.5f, -32.f},   // upper side doors, frames
    {"FieldLight18", nullptr, "m_sp_casedge", {0, 0, 0}, {-24.f, 4.2f, -40.1f}, {24.f, 5.8f, -26.3f}, -100.f, 0.9502f, kStraightFront, kGsCastle, -29.6f, -40.f},   // upper block, lower ledge
    {"FieldLight18", nullptr, "m_sp_casedge", {0, 0, 0}, {-24.f, 7.2f, -34.1f}, {24.f, 8.8f, -30.3f}, -100.f, 1.9886f, kStraightFront, kGsCastle, -27.45f, -40.f},   // upper block, top ledge
    {"FieldLight18", nullptr, "m_sp_caswall", {0, 0, 0}, {-24.f, 2.45f, -40.2f}, {24.f, 8.6f, -24.9f}, 2.5f, 33.69f, kStraightFront, kGsCastle, -28.4f, -40.f},   // upper block, walls
    {"FieldLight18", nullptr, "m_sp_casroof", {0, 0, 0}, {-24.f, 4.9f, -33.1f}, {24.f, 6.9f, -27.5f}, 2.5f, 33.69f, kStraightFront, kGsCastle, -28.4f, -40.f},   // upper block, roof
    // the castle doors, to follow their frames (place 0,0,0: the model's own space through its bones)
    {"FieldLight18", "DoorHyruleLarge", nullptr, {0, 0, 0}, {-9.f, -9.f, -9.f}, {9.f, 9.f, 9.f}, 0.f, 33.69f, kStraightShear, kGsCastle},   // doors
    {"FieldLight18", "DoorHyruleSmall", nullptr, {0, 0, 0}, {-9.f, -9.f, -9.f}, {9.f, 9.f, 9.f}, 0.f, 28.8f, kStraightShear, kGsCastle},   // doors
    // CASTLE3 (research/evidence/CASTLE1 rows.txt, stage B, in its order; group outer): the outer front wall, its towers and the main gate. The painted soldiers
    // and the merged Link follow it (paint.inc)
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-3.9f, -0.1f, 4.8f}, {3.9f, 3.7f, 8.1f}, 0.f, 33.69f, kStraightFront, kGsOuter, 8.7f, 5.f},   // main gate house
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-20.8f, 1.9f, 6.9f}, {20.8f, 3.1f, 12.f}, -100.f, 0.9502f, kStraightFront, kGsOuter, 8.1f, 4.5f},   // corbels, outer front
    {"FieldLight18", nullptr, "m_sp_castlehyrule", {0, 0, 0}, {-20.8f, 1.9f, 4.9f}, {20.8f, 3.1f, 6.6f}, -100.f, 0.4751f, kStraightShear, kGsOuter},   // 2 corbels, end of the side walls
    {"FieldLight18", nullptr, "m_sp_caswall", {0, 0, 0}, {-24.f, -0.1f, 5.01f}, {24.f, 3.1f, 13.1f}, 0.f, 33.69f, kStraightFront, kGsOuter, 8.75f, 5.f},   // outer wall and its towers
    {"FieldLight18", nullptr, "m_sp_casedge", {0, 0, 0}, {-24.f, 1.7f, 4.5f}, {24.f, 3.3f, 11.7f}, -100.f, 0.9502f, kStraightFront, kGsOuter, 8.1f, 4.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_sp_casfioor", {0, 0, 0}, {-24.f, 1.7f, 4.5f}, {24.f, 3.3f, 11.7f}, -100.f, 0.9502f, kStraightFront, kGsOuter, 8.1f, 4.5f},   // terrace over it
    {"FieldLight18", nullptr, "m_o_grassAalp", {0, 0, 0}, {-21.2f, 0.2f, 8.5f}, {21.2f, 0.4f, 13.1f}, 0.f, 33.69f, kStraightShear, kGsOuter},   // grass fringe
    {"FieldLight18", "DoorHyruleGate", nullptr, {0, 0, 0}, {-9.f, -9.f, -9.f}, {9.f, 9.f, 9.f}, 0.f, 33.f, kStraightShear, kGsOuter},   // the main gate
    // the hint statues (one model in every archive)
    {"FieldLight20", "StatueHint", nullptr, {0, 0, 0}, {-9.f, -9.f, -9.f}, {9.f, 9.f, 9.f}, 0.f, 15.f, kStraightFront, kGsStatues, 1.03f, -0.45f},   // hint statues
    // STRAIGHT6 (research/evidence/STRAIGHT5 rows.txt, in its order): the lion statues (group statues), the House of Gales, the Eastern Palace, the fortune
    // teller's two stone posts and the Tower of Hera's doorway
    // lion statues, FieldLight33
    {"FieldLight33", nullptr, "m_sp_statue_A", {0, 0, 0}, {-33.f, -3.1f, 100.f}, {33.f, -0.9f, 115.f}, -3.f, 25.f, kStraightShear, kGsStatues},   // lion statues in the hollow (2)
    {"FieldLight33", nullptr, "m_sp_statue_A", {0, 0, 0}, {12.8f, -0.1f, 82.9f}, {15.2f, 2.f, 86.1f}, 0.f, 25.f, kStraightFront, kGsStatues, 85.8f, 83.1f},   // the lion statue with a Maiamai on its head: its back stays
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {12.8f, 0.1f, 82.9f}, {15.2f, 0.4f, 86.1f}, 0.f, 25.f, kStraightFront, kGsStatues, 85.8f, 83.1f},   // the lion statue with a Maiamai on its head: its back stays
    {"FieldLight33", nullptr, "m_sp_statue_A", {0, 0, 0}, {-33.f, -0.1f, 63.f}, {33.f, 2.f, 127.f}, 0.f, 25.f, kStraightShear, kGsStatues},   // lion statues (24)
    // lion statues, FieldLight28
    {"FieldLight28", nullptr, "m_sp_statue_A", {0, 0, 0}, {31.f, -0.1f, 31.f}, {65.f, 2.f, 65.f}, 0.f, 25.f, kStraightShear, kGsStatues},   // lion statues (6)
    // House of Gales, FieldLight35
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {76.05f, -0.1f, 89.3f}, {77.95f, 0.96f, 92.5f}, 0.f, 0.f, kStraightShear, kGsGales},   // steps and floor of the entrance: stay
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {75.8f, 4.4f, 85.1f}, {78.2f, 9.f, 88.65f}, 0.f, 22.f, kStraightShear, kGsGales},   // tower on the roof
    {"FieldLight35", nullptr, "m_sp_wind_walledge", {0, 0, 0}, {75.8f, 4.4f, 85.1f}, {78.2f, 9.f, 88.65f}, 0.f, 22.f, kStraightShear, kGsGales},   // tower on the roof
    {"FieldLight35", nullptr, "m_sp_wind_Fan", {0, 0, 0}, {75.8f, 4.4f, 85.1f}, {78.2f, 9.f, 88.65f}, 0.f, 22.f, kStraightShear, kGsGales},   // tower on the roof
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {75.8f, 3.5f, 87.05f}, {78.2f, 4.4f, 88.75f}, 0.f, 22.f, kStraightShear, kGsGales},   // tower on the roof, foot
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {70.8f, -0.1f, 90.42f}, {71.4f, 2.3f, 92.6f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house front, west corner
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {70.8f, -0.1f, 85.2f}, {71.4f, 2.3f, 86.1f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house back, west corner
    {"FieldLight35", nullptr, "m_o_grassAalp", {0, 0, 0}, {70.8f, -0.1f, 90.6f}, {71.4f, 0.4f, 92.6f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house front, west corner
    {"FieldLight35", nullptr, "m_o_grassAalp", {0, 0, 0}, {70.8f, -0.1f, 85.2f}, {71.4f, 0.4f, 86.1f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house back, west corner
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {71.4f, 7.f, 91.7f}, 0.f, 19.f, kStraightShear, kGsGales},   // west turret
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {79.55f, -0.1f, 86.8f}, {82.8f, 7.f, 90.6f}, 0.f, 27.f, kStraightFront, kGsGales, 90.3f, 87.3f},   // wing on the east
    {"FieldLight35", nullptr, "m_sp_wind_walledge", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {71.4f, 7.f, 91.7f}, 0.f, 19.f, kStraightShear, kGsGales},   // west turret
    {"FieldLight35", nullptr, "m_sp_wind_walledge", {0, 0, 0}, {79.55f, -0.1f, 86.8f}, {82.8f, 7.f, 90.6f}, 0.f, 27.f, kStraightFront, kGsGales, 90.3f, 87.3f},   // wing on the east
    {"FieldLight35", nullptr, "m_o_grassAalp", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {71.4f, 0.4f, 91.7f}, 0.f, 19.f, kStraightShear, kGsGales},   // west turret
    {"FieldLight35", nullptr, "m_o_grassAalp", {0, 0, 0}, {79.55f, -0.1f, 86.8f}, {82.8f, 0.4f, 90.6f}, 0.f, 27.f, kStraightFront, kGsGales, 90.3f, 87.3f},   // wing on the east
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {71.4f, 4.88f, 85.2f}, {75.5f, 7.f, 89.f}, -100.f, 1.4475f, kStraightFront, kGsGales, 90.85f, 85.4f},   // battlement (an even shift)
    {"FieldLight35", nullptr, "m_sp_wind_walledge", {0, 0, 0}, {71.4f, 4.88f, 85.2f}, {75.5f, 7.f, 89.f}, -100.f, 1.4475f, kStraightFront, kGsGales, 90.85f, 85.4f},   // battlement (an even shift)
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {76.05f, 2.9f, 88.9f}, {77.95f, 3.1f, 89.1f}, -100.f, 1.2235f, kStraightShear, kGsGales},   // wall behind the door, top (2.2 south)
    {"FieldLight35", nullptr, "m_sp_wind_wall00", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {79.55f, 7.f, 92.6f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house front, arch, windows
    {"FieldLight35", nullptr, "m_sp_wind_walledge", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {79.55f, 7.f, 92.6f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house front, arch, windows
    {"FieldLight35", nullptr, "m_sp_wind_Fan", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {79.55f, 7.f, 92.6f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house front, arch, windows
    {"FieldLight35", nullptr, "m_o_grassAalp", {0, 0, 0}, {67.5f, -0.1f, 85.2f}, {79.55f, 0.4f, 92.6f}, 0.f, 30.f, kStraightFront, kGsGales, 92.f, 85.4f},   // house front, arch, windows
    {"FieldLight35", "DoorSwitchWind", nullptr, {0, 0, 0}, {-9.f, -9.f, -9.f}, {9.f, 9.f, 9.f}, 1.f, 40.f, kStraightShear, kGsGales},   // door
    // Eastern Palace, FieldLight20
    {"FieldLight20", nullptr, "m_sp_east_pillar_gray", {0, 0, 0}, {75.f, 4.4f, -1.6f}, {79.f, 6.9f, 0.7f}, 4.5f, 32.7f, kStraightShear, kGsPalace},   // lower gate, pillars
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {74.4f, 3.9f, -1.2f}, {79.6f, 6.51f, 0.3f}, 4.f, 29.f, kStraightShear, kGsPalace},   // lower gate, wall
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {74.4f, 6.49f, -3.4f}, {79.6f, 7.3f, -0.5f}, 4.5f, 32.7f, kStraightFront, kGsPalace, 0.5f, -2.9f},   // lower gate, lintel
    {"FieldLight20", nullptr, "m_sp_east_pillar_gray", {0, 0, 0}, {76.9f, 1.4f, -13.2f}, {82.1f, 3.9f, -10.1f}, 1.5f, 32.7f, kStraightShear, kGsPalace},   // upper gate, pillars
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {76.9f, 3.45f, -13.5f}, {82.1f, 3.51f, -13.3f}, 1.f, 29.f, kStraightShear, kGsPalace},   // upper gate, wall
    {"FieldLight20", nullptr, "m_sp_east_tile04", {0, 0, 0}, {76.9f, 3.6f, -13.5f}, {82.1f, 3.8f, -13.2f}, 1.f, 27.f, kStraightShear, kGsPalace},   // upper gate, wall
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {76.9f, 3.45f, -15.1f}, {82.1f, 4.3f, -11.2f}, 1.5f, 32.7f, kStraightFront, kGsPalace, -11.25f, -14.6f},   // upper gate, lintel
    {"FieldLight20", nullptr, "m_sp_east_pillar", {0, 0, 0}, {71.3f, 4.9f, 4.7f}, {82.7f, 5.9f, 6.3f}, 5.f, 34.f, kStraightFront, kGsPalace, 6.2f, 4.9f},   // stands of the two lamps
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {71.3f, 5.7f, 4.7f}, {82.7f, 6.1f, 6.f}, 5.f, 34.f, kStraightFront, kGsPalace, 6.2f, 4.9f},   // stands of the two lamps, slab
    {"FieldLight20", nullptr, "m_sp_east_pillar", {0, 0, 0}, {109.5f, 14.45f, -31.6f}, {125.5f, 17.8f, -26.9f}, 14.5f, 32.7f, kStraightShear, kGsPalace},   // palace front, pillars
    {"FieldLight20", nullptr, "m_sp_east_statue", {0, 0, 0}, {109.5f, 14.45f, -31.6f}, {125.5f, 17.8f, -26.9f}, 14.5f, 31.f, kStraightShear, kGsPalace},   // palace front, four owls
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {109.5f, 17.4f, -31.f}, {125.5f, 17.51f, -29.6f}, 14.5f, 31.f, kStraightShear, kGsPalace},   // palace front, wall
    {"FieldLight20", nullptr, "m_sp_east_tile04", {0, 0, 0}, {109.5f, 17.4f, -31.f}, {125.5f, 17.51f, -29.6f}, 14.5f, 31.f, kStraightShear, kGsPalace},   // palace front, wall
    {"FieldLight20", nullptr, "m_sp_east_tile01", {0, 0, 0}, {109.5f, 17.4f, -30.5f}, {125.5f, 18.1f, -28.6f}, 14.5f, 31.f, kStraightShear, kGsPalace},   // palace front, lintel
    {"FieldLight20", "DoorSwitchEast", nullptr, {0, 0, 0}, {-9.f, -9.f, -9.f}, {9.f, 9.f, 9.f}, 0.f, 24.5f, kStraightShear, kGsPalace},   // door
    {"FieldLight20", nullptr, "m_sp_arch", {0, 0, 0}, {70.f, 0.3f, 19.3f}, {77.f, 3.1f, 27.1f}, 0.45f, 27.f, kStraightFront, kGsPalace, -200.f, -200.f},   // two urn gates
    // fortune teller's tent (its two stone posts), FieldLight9
    {"FieldLight9", nullptr, "m_sp_fortune_roof", {0, 0, 0}, {-79.4f, -0.1f, -43.52f}, {-78.2f, 1.75f, -41.9f}, 0.f, 15.f, kStraightShear, kGsTent},   // stone post by the tent
    {"FieldLight9", nullptr, "m_sp_fortune_roof", {0, 0, 0}, {-75.76f, -0.1f, -43.52f}, {-74.6f, 1.75f, -41.9f}, 0.f, 15.f, kStraightShear, kGsTent},   // stone post by the tent
    // Tower of Hera, the doorway, FieldLight3
    {"FieldLight3", nullptr, "m_sp_hera_ent", {0, 0, 0}, {22.f, 22.9f, -128.3f}, {28.f, 25.01f, -125.3f}, 23.f, 17.f, kStraightFront, kGsHera, -125.5f, -127.6f},   // doorway, uprights
    {"FieldLight3", nullptr, "m_sp_hera_ent", {0, 0, 0}, {22.f, 25.01f, -128.3f}, {28.f, 27.6f, -125.3f}, 23.94f, 30.f, kStraightShear, kGsHera},   // doorway, gable
    // lion statues, FieldLight33
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {-13.13f, 0.1f, 71.95f}, {-6.87f, 0.4f, 75.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {-15.13f, 0.1f, 73.95f}, {-12.87f, 0.4f, 77.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {-7.13f, 0.1f, 73.95f}, {-4.87f, 0.4f, 77.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {3.87f, 0.1f, 75.95f}, {6.13f, 0.4f, 79.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {21.87f, 0.1f, 75.95f}, {24.13f, 0.4f, 79.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {7.87f, 0.1f, 77.95f}, {20.13f, 0.4f, 81.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {7.87f, 0.1f, 82.95f}, {20.13f, 0.4f, 86.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {7.87f, 0.1f, 87.95f}, {20.13f, 0.4f, 91.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {3.87f, 0.1f, 89.95f}, {6.13f, 0.4f, 93.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {21.87f, 0.1f, 89.95f}, {24.13f, 0.4f, 93.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {10.87f, 0.1f, 97.45f}, {13.13f, 0.4f, 100.6f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {16.87f, 0.1f, 97.45f}, {19.13f, 0.4f, 100.6f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {11.87f, 0.1f, 99.45f}, {14.13f, 0.4f, 102.6f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {15.87f, 0.1f, 99.45f}, {18.13f, 0.4f, 102.6f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {13.87f, 0.1f, 100.95f}, {16.13f, 0.4f, 104.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {20.07f, -2.9f, 108.7f}, {26.38f, -2.6f, 111.85f}, -3.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {-12.13f, 0.1f, 114.95f}, {-9.87f, 0.4f, 118.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight33", nullptr, "m_o_grassAalp", {0, 0, 0}, {-6.13f, 0.1f, 114.95f}, {-3.87f, 0.4f, 118.1f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    // lion statues, FieldLight28
    {"FieldLight28", nullptr, "m_o_grassAalp", {0, 0, 0}, {51.87f, 0.1f, 36.05f}, {57.13f, 0.4f, 39.2f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    {"FieldLight28", nullptr, "m_o_grassAalp", {0, 0, 0}, {44.87f, 0.1f, 41.05f}, {60.13f, 0.4f, 44.2f}, 0.f, 25.f, kStraightShear, kGsStatues},   // grass at the feet of the statues
    // fortune teller's tent (its two stone posts), FieldLight9
    {"FieldLight9", nullptr, "m_o_grassAalp", {0, 0, 0}, {-79.48f, 0.1f, -43.67f}, {-78.15f, 0.4f, -41.77f}, 0.f, 15.f, kStraightShear, kGsTent},   // grass at the feet of the posts
    {"FieldLight9", nullptr, "m_o_grassAalp", {0, 0, 0}, {-75.85f, 0.1f, -43.67f}, {-74.52f, 0.4f, -41.77f}, 0.f, 15.f, kStraightShear, kGsTent},   // grass at the feet of the posts
};
std::atomic<int> straight_want{-1};   // -1: not read yet
std::atomic<unsigned> straight_switches{0};
// which groups are on: bit 1 << group (PWR_ALBW_STRAIGHTEN)
unsigned StraightGroups() {
    static const unsigned v = [] {
        const char* e = std::getenv("PWR_ALBW_STRAIGHTEN");
        unsigned m = 0;
        if (!e || !*e || !std::strcmp(e, "1") || !std::strcmp(e, "all")) {
            m = (1u << kGsN) - 1u;   // (1 leaves out "bushes", the tall grass: upright its flat blades look thin, and "hera": its arch leaves a dark gap; all takes them too)
            if (!e || std::strcmp(e, "all")) m &= ~(1u << kGsBushes | 1u << kGsHera);
        }
        else if (std::strcmp(e, "0")) {
            const std::string list = std::string(",") + e + ",";
            for (int g = 0; g < kGsN; g++) if (list.find(std::string(",") + kGsName[g] + ",") != std::string::npos) m |= 1u << g;
        }
        std::string on;
        for (int g = 0; g < kGsN; g++) if (m >> g & 1) on += std::string(" ") + kGsName[g];
        std::fprintf(stderr, "albw: straighten: PWR_ALBW_STRAIGHTEN=%s: upright:%s%s\n", e && *e ? e : "(not set, taken as 1)", on.empty() ? " nothing" : on.c_str(),
                     m ? " (0: off; Select + D-pad down = original, D-pad up = straightened)" : "");
        return m;
    }();
    return v;
}
bool StraightSwitchable() { return StraightGroups() != 0; }
bool StraightOn() { const int w = straight_want.load(); return w < 0 ? StraightSwitchable() : w != 0; }
bool StraightNormals() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_STRAIGHTEN_NORMALS"); return e && *e == '1'; }(); return v; }
bool StraightArea(const std::string& archive) {
    for (const StraightRule& r : kStraightRules) if (archive == r.archive) return true;
    return false;
}
struct StraightBox { int64_t off; std::array<float, 6> was, now; std::vector<std::array<float, 6>> known; };   // (a cull box: middle and half size; off: from the start of its mesh's vertices in the file)
// (now: straight by the groups that are on, of those that move this mesh (groups, bit 1 << group); known: straight by any other choice of them, or with the other
// choice of normals, as a saved state may hold)
struct StraightMesh { std::string name; uint32_t stride = 0; std::vector<uint8_t> was, now; std::vector<std::vector<uint8_t>> known; bool told = false;
                      unsigned groups = 0; std::vector<StraightBox> boxes;
                      std::vector<float> rest; float slope = 0.f, base = 0.f; };   // (DOOR2: a door's bones, their heights in the file's pose; its shear. straighten_api.inc)
std::vector<StraightMesh> straight_game;    // built once by ReadAreas, then read on the GX thread
std::atomic<bool> straight_ready{false};
// kStraightFence: which of a fence mesh's points stay (stays[i] = 1). at: their world places; tri: the triangles, three indices each
void StraightFenceStays(const std::vector<std::array<float, 3>>& at, const std::vector<uint32_t>& tri, std::vector<char>& stays) {
    const uint32_t nv = static_cast<uint32_t>(at.size());
    std::vector<uint32_t> par(nv);
    std::map<std::array<long, 3>, uint32_t> place;   // (points at the same place are one)
    for (uint32_t i = 0; i < nv; i++) par[i] = i;
    for (uint32_t i = 0; i < nv; i++) {
        const auto [it, first] = place.try_emplace({std::lround(at[i][0] * 64.f), std::lround(at[i][1] * 64.f), std::lround(at[i][2] * 64.f)}, i);
        if (!first) par[UfFind(par, i)] = UfFind(par, it->second);
    }
    std::vector<char> used(nv, 0);
    for (size_t t = 0; t + 2 < tri.size(); t += 3) {
        for (int c = 0; c < 3; c++) used[tri[t + c]] = 1;
        for (int c = 1; c < 3; c++) { const uint32_t r = UfFind(par, tri[t]); par[UfFind(par, tri[t + c])] = r; }
    }
    struct Piece { std::vector<uint32_t> v; float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, mid[3] = {0, 0, 0}; int kind = 0; bool stays = false; };   // (kind: 0 rail, 1 post, 2 trough)
    std::map<uint32_t, Piece> pieces;
    for (uint32_t i = 0; i < nv; i++) {
        stays[i] = 1;
        if (!used[i]) continue;
        Piece& p = pieces[UfFind(par, i)];
        p.v.push_back(i);
        for (int c = 0; c < 3; c++) { p.lo[c] = std::min(p.lo[c], at[i][c]); p.hi[c] = std::max(p.hi[c], at[i][c]); p.mid[c] += at[i][c]; }
    }
    for (auto& [root, p] : pieces) {
        for (int c = 0; c < 3; c++) p.mid[c] /= static_cast<float>(p.v.size());
        const float ex = p.hi[0] - p.lo[0], ey = p.hi[1] - p.lo[1], ez = p.hi[2] - p.lo[2];
        p.kind = std::min(ex, ez) > .8f && ey > .5f ? 2 : ey > std::max(ex, ez) ? 1 : 0;
        p.stays = p.kind == 2;
        if (p.kind != 1) continue;
        float b[2] = {1e30f, -1e30f}, t[2] = {1e30f, -1e30f};   // least and most z of the lowest and of the highest 12 %
        for (const uint32_t i : p.v) {
            if (at[i][1] <= p.lo[1] + .12f * ey) { b[0] = std::min(b[0], at[i][2]); b[1] = std::max(b[1], at[i][2]); }
            if (at[i][1] >= p.hi[1] - .12f * ey) { t[0] = std::min(t[0], at[i][2]); t[1] = std::max(t[1], at[i][2]); }
        }
        float bl[2] = {1e30f, -1e30f}, th[2] = {1e30f, -1e30f};   // and their heights
        for (const uint32_t i : p.v) {
            if (at[i][1] <= p.lo[1] + .12f * ey) { bl[0] = std::min(bl[0], at[i][1]); bl[1] = std::max(bl[1], at[i][1]); }
            if (at[i][1] >= p.hi[1] - .12f * ey) { th[0] = std::min(th[0], at[i][1]); th[1] = std::max(th[1], at[i][1]); }
        }
        const float dy = (th[0] + th[1] - bl[0] - bl[1]) / 2.f, dz = (t[0] + t[1] - b[0] - b[1]) / 2.f;
        p.stays = std::atan2(-dz, dy) < 8.f * 0.01745329252f;
    }
    for (const auto& [root, p] : pieces) {
        if (p.stays) continue;
        if (p.kind == 1) { for (const uint32_t i : p.v) stays[i] = 0; continue; }
        bool in_trough = false;
        for (const auto& [r2, t] : pieces)
            in_trough |= t.kind == 2 && p.mid[0] >= t.lo[0] - .2f && p.mid[0] <= t.hi[0] + .2f && p.mid[2] >= t.lo[2] - .2f && p.mid[2] <= t.hi[2] + .2f && p.lo[1] < t.hi[1] && p.hi[1] > t.lo[1];
        if (in_trough) continue;
        for (const uint32_t i : p.v) {
            const Piece* closest = nullptr;
            float best = 1e30f;
            for (const auto& [r2, q] : pieces) {
                if (q.kind != 1 || at[i][1] < q.lo[1] - .5f || at[i][1] > q.hi[1] + .5f) continue;
                const float dx = at[i][0] - q.mid[0], dz = at[i][2] - q.mid[2], d = dx * dx + dz * dz;
                if (d < best) { best = d; closest = &q; }
            }
            stays[i] = closest && closest->stays ? 1 : 0;
        }
    }
}
// The listed meshes of a model's file bytes sheared in place, their cull boxes widened. actor: nullptr for the terrain of the area `archive` whose middle is at ox, oz. Returns points moved
int StraightBytes(std::vector<uint8_t>& raw, const char* archive, const char* actor, float ox, float oz, bool normals, std::vector<StraightMesh>* out, unsigned groups) {
    std::vector<const StraightRule*> mine;
    for (const StraightRule& r : kStraightRules)
        if ((groups >> r.group & 1) && (actor ? r.actor && !std::strcmp(r.actor, actor) : !r.actor) && (!archive || !std::strcmp(r.archive, archive))) mine.push_back(&r);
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
            // CASTLE2: which of the sub-mesh's bones, per point (the castle doors and the church door: 4 in one). Every other model has been checked
            // with the first one and is kept that way (research/evidence/CASTLE2)
            const BchAttrib* ba = rules[0]->group == kGsCastle || rules[0]->group == kGsOuter || (rules[0]->actor && !std::strcmp(rules[0]->actor, "DoorChurch")) ? bch_mesh_attr(m, BCH_ATTR_BONE_INDEX) : nullptr;
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->skinning != 2 || !sm->bone_count || (!ba && sm->bones[0] >= md->bone_count)) continue;
                const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                for (uint32_t e = 0; e < sm->index_count; e++) {
                    const uint32_t v = sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                    if (v >= nv) continue;
                    int of = 0;
                    if (ba) { float b[4]; bch_vertex_attr(m, ba, v, b); const int n = static_cast<int>(b[0] + .5f); if (n >= 0 && n < sm->bone_count && n < 20) of = n; }
                    if (sm->bones[of] < md->bone_count) bone[v] = sm->bones[of];
                }
            }
            uint8_t* vb = raw.data() + (m->vertices - bf.data);
            const size_t bytes = static_cast<size_t>(nv) * m->stride;
            std::vector<uint8_t> was(vb, vb + bytes);
            int moved = 0;
            const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            std::vector<std::array<float, 3>> local(nv), world(nv);
            std::vector<const StraightRule*> took(nv, nullptr);
            bool fence = false;
            for (uint32_t i = 0; i < nv; i++) {
                float p[4];
                bch_vertex_attr(m, pa, i, p);
                for (int c = 0; c < 3; c++) local[i][c] = p[c] + m->position_offset[c];
                const float* w = bone[i] >= 0 ? &bones[static_cast<size_t>(bone[i]) * 12] : identity;
                const float* place = rules[0]->place;
                for (int c = 0; c < 3; c++) world[i][c] = w[4 * c] * local[i][0] + w[4 * c + 1] * local[i][1] + w[4 * c + 2] * local[i][2] + w[4 * c + 3] + (actor ? place[c] : c == 0 ? ox : c == 2 ? oz : 0.f);
                const std::array<float, 3>& at = world[i];
                for (const StraightRule* r : rules)
                    if (at[0] >= r->lo[0] && at[0] <= r->hi[0] && at[1] >= r->lo[1] && at[1] <= r->hi[1] && at[2] >= r->lo[2] && at[2] <= r->hi[2]) { took[i] = r; break; }
                fence |= took[i] && took[i]->mode == kStraightFence;
            }
            if (fence) {
                std::vector<uint32_t> tri;
                for (int si = 0; si < m->submesh_count; si++) {
                    const BchSubMesh* sm = &m->submeshes[si];
                    const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                    const auto v = [&](uint32_t e) { const uint32_t n = sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e]; return n < nv ? n : 0u; };
                    for (uint32_t e = 0; e + 2 < sm->index_count; e += sm->primitive == 0 ? 3 : 1) { tri.push_back(v(sm->primitive == 2 ? 0 : e)); tri.push_back(v(e + 1)); tri.push_back(v(e + 2)); }
                }
                std::vector<char> stays(nv, 0);
                StraightFenceStays(world, tri, stays);
                for (uint32_t i = 0; i < nv; i++) if (took[i] && took[i]->mode == kStraightFence && stays[i]) took[i] = nullptr;
            }
            float dmin[3] = {0, 0, 0}, dmax[3] = {0, 0, 0};   // how far the points moved, as the cull boxes are measured
            for (uint32_t i = 0; i < nv; i++) {
                const StraightRule* rule = took[i];
                if (!rule) continue;
                float n[4] = {0, 0, 0, 0};
                const float* p = local[i].data();
                const float* at = world[i].data();
                const float* w = bone[i] >= 0 ? &bones[static_cast<size_t>(bone[i]) * 12] : identity;
                const float t = std::tan(rule->degrees * 0.01745329252f);
                float dz = t * (at[1] - rule->base), s = 1.f;
                if (rule->mode == kStraightFront) {   // GRAVES1
                    const float up = std::max(at[1] - rule->base, 0.f);
                    s = std::max(0.f, std::min(1.f, (at[2] - rule->still) / std::max(rule->full - t * up - rule->still, .05f)));
                    dz = t * up * s;
                }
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
                        dmin[cc] = std::min(dmin[cc], inv[3 * cc + 2] * dz);
                        dmax[cc] = std::max(dmax[cc], inv[3 * cc + 2] * dz);
                    }
                    moved++;
                }
                if (normals && na && !na->fixed && na->type == BCH_TYPE_S8 && na->components >= 3 && na->scale != 0.f) {
                    bch_vertex_attr(m, na, i, n);
                    float nw[3];
                    for (int cc = 0; cc < 3; cc++) nw[cc] = w[4 * cc] * n[0] + w[4 * cc + 1] * n[1] + w[4 * cc + 2] * n[2];
                    nw[1] -= t * s * nw[2];   // (kStraightFront: an approximation)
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
            // the game culls by boxes (FindBoxes): every place holding this mesh's (up to 8, as NnFindBoxes) takes in what moved
            std::vector<StraightBox> boxes;
            Boxes found;
            for (size_t from = 0, n = 0; moved && n < 8 && FindBoxes(raw, bf, m, found, from); from = found.first + 4, n++)
                for (size_t node = 0; node < 2 * static_cast<size_t>(m->submesh_count) - 1; node++) {
                    StraightBox box;
                    box.off = static_cast<int64_t>(found.first + node * 24) - static_cast<int64_t>(m->vertices - bf.data);
                    std::memcpy(box.was.data(), raw.data() + found.first + node * 24, 24);
                    for (int c = 0; c < 3; c++) {
                        const float lo = box.was[c] - box.was[3 + c] + dmin[c], hi = box.was[c] + box.was[3 + c] + dmax[c];
                        box.now[c] = (lo + hi) / 2.f;
                        box.now[3 + c] = (hi - lo) / 2.f;
                    }
                    std::memcpy(raw.data() + found.first + node * 24, box.now.data(), 24);
                    boxes.push_back(box);
                }
            if (out && std::memcmp(was.data(), vb, bytes)) {
                StraightMesh s;
                for (const StraightRule* r : rules) s.groups |= 1u << r->group;   // (StraightBuild narrows it to those that move points)
                s.boxes = std::move(boxes);
                if (ba && rules[0]->actor && m->submesh_count == 1 && m->submeshes[0].skinning == 2)   // DOOR2: one sub-mesh, all its points by one rule
                    for (int b = 0; b < m->submeshes[0].bone_count && b < 4; b++) {
                        s.rest.push_back(bones[static_cast<size_t>(std::min<int>(m->submeshes[0].bones[b], md->bone_count - 1)) * 12 + 7]);
                        s.slope = std::tan(rules[0]->degrees * 0.01745329252f);
                        s.base = rules[0]->base;
                    }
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
    StraightGroups();   // (its log line)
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
            const std::vector<uint8_t> file(arc.begin() + f->second.first, arc.begin() + f->second.second);
            // every group and every choice of them, whatever is on: a saved state may hold any of them, and it has to be put back or made what is on.
            // (A mesh can be moved by two groups, as the castle's outer wall and courtyard wall are one: castle, outer)
            unsigned present = 0;
            for (const StraightRule& q : kStraightRules)
                if (a.archive == q.archive && (r.actor ? q.actor && !std::strcmp(q.actor, r.actor) : !q.actor)) present |= 1u << q.group;
            struct Choice { unsigned set; bool normals; StraightMesh s; };
            std::vector<std::vector<Choice>> meshes;
            int moved = 0;
            for (unsigned set = present; set; set = (set - 1) & present)
                for (const bool normals : {StraightNormals(), !StraightNormals()}) {
                    std::vector<uint8_t> one = file;
                    std::vector<StraightMesh> got;
                    const int n = StraightBytes(one, r.archive, r.actor, a.x, a.z, normals, &got, set);
                    if (set == present && normals == StraightNormals()) moved = n;
                    for (StraightMesh& s : got) {
                        auto m = std::find_if(meshes.begin(), meshes.end(), [&](const std::vector<Choice>& c) { return c[0].s.stride == s.stride && c[0].s.was == s.was; });
                        if (m == meshes.end()) m = meshes.insert(meshes.end(), std::vector<Choice>());
                        m->push_back({set, normals, std::move(s)});
                    }
                }
            size_t boxes = 0, count = 0;
            for (std::vector<Choice>& m : meshes) {
                unsigned mine = 0;   // the groups that move it: those that do so alone
                for (const Choice& c : m) if (!(c.set & (c.set - 1u))) mine |= c.set;
                const unsigned pick = StraightGroups() & mine ? StraightGroups() & mine : mine;
                const auto is = std::find_if(m.begin(), m.end(), [&](const Choice& c) { return c.set == pick && c.normals == StraightNormals(); });
                if (is == m.end()) continue;
                StraightMesh s = is->s;
                s.groups = mine;
                for (const Choice& c : m) {
                    if (c.s.now != s.now && std::find(s.known.begin(), s.known.end(), c.s.now) == s.known.end()) s.known.push_back(c.s.now);
                    for (StraightBox& b : s.boxes)
                        for (const StraightBox& o : c.s.boxes)
                            if (o.off == b.off && o.now != b.now && o.now != b.was && std::find(b.known.begin(), b.known.end(), o.now) == b.known.end()) b.known.push_back(o.now);
                }
                boxes += s.boxes.size();
                count++;
                straight_game.push_back(std::move(s));
            }
            std::fprintf(stderr, "albw: straighten: %s %s: %d points to move in %zu meshes, %zu cull boxes widened (normals %s)\n", a.archive.c_str(), r.actor ? r.actor : "terrain", moved, count, boxes,
                         StraightNormals() ? "sheared" : "as authored");
        }
    }
    straight_ready = !straight_game.empty();
}
