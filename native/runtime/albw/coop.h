// Online co-op in the game (coop.cpp): what the overlay and the other parts of the runtime ask of it.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct CPU;
extern "C" {
void albw_coop_install(void);          // screen.cpp, at the start: the hooks
void albw_coop_tick(void);             // main.c, each tick
void albw_coop_frame(struct CPU* c);   // neighbours.cpp, at the start of each of the game's frames, on its thread
void albw_coop_stop(void);             // main.c, at the end: out of the room
int albw_coop_tunic(uint32_t va);      // whose tunic texture lies at that address (1 to 3; 0: not one of the others')
int albw_tunic_texture(const uint8_t* level0, uint32_t w, uint32_t h, int fmt);   // tunic_colors.cpp
void albw_area_name(int course, int number, char* out, int size);   // screen.cpp: "In the Eastern Palace"
}

namespace Coop {
/// Another player's name over his Link in the view (or at its edge, with the way to him), in the drawable's pixels
struct Tag { std::string name; float x = 0, y = 0, dx = 0, dy = 0; bool on_screen = false, paused = false; unsigned color = 0; };
std::vector<Tag> Tags(float width, float height);
struct Where { bool in_play = false, same_area = false; int course = 0, stage = 0, health = 0, health_max = 0; };
Where WhereIs(int player);
uint32_t CallGame(uint32_t pc, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);   // (in coop.cpp's hook on Link's update, on the game's thread)
}
