// Online co-op's shared things (coop_objects.cpp): in the same area, the players who play their co-op save have the same chests
// open, doors unlocked, switches pressed, torches lit, pots and bushes broken.
#pragma once
#include <cstdint>
#include <vector>
#include "coop_share.h"

namespace Objects {
enum : uint8_t { KindObjects = 9 };   // its message's first byte
void Install();
// (the game's thread) each of the game's frames: whether the room shares the area's things, this player's number
void Frame(const Share::Spot& h, bool on, int self, uint32_t frame);
void Came(int player, const std::vector<uint8_t>& message);
void Gone(int player);
void FlagCame(uint32_t kind, uint32_t index);   // (coop_share.cpp) one of the game's flags was set here for another player
}  // namespace Objects
