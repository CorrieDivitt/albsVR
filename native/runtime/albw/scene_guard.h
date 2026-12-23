// OBJFIX: what scene_guard.cpp asks neighbours.cpp about the loaded copies (one per slot)
#pragma once
#include <cstdint>
struct AlbwGuardSlot {
    uint32_t base, size, land;   // the slot's range of the block and its terrain model
    int area;                    // the areas' table index (the same area keeps it)
    float dist;                  // from Link to the area's square (0: he stands in it)
    int near_link;               // 1: next to Link: never left out
    char name[24];
};
extern "C" int albw_neighbour_guard_slots(AlbwGuardSlot* out, int max);   // neighbours.cpp; -1: not known this time
extern "C" void albw_scene_guard_install(void);                            // scene_guard.cpp
extern "C" int albw_scene_guard_land_out(int area);                        // 1: items of that area's land were refused within the last 120 frames
