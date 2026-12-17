// Online co-op's shared progress (coop_share.cpp): the story, opened chests and doors, items, keys and hearts of the players
// of a room who play their co-op save.
#pragma once
#include <cstdint>
#include <vector>

namespace Share {
enum : uint8_t { KindFlags = 3, KindCourses = 4, KindCounts = 5 };   // its messages' first bytes (coop.cpp has 0 to 2)
struct Spot { uint32_t player = 0; int course = 0; uint32_t stage = 0; };

bool On();                                                           // this copy plays the co-op save (ALBW_COOP_SAVE, set at the start)
void Install();                                                      // its hooks
void Frame(const Spot& h, bool in_room, int self, uint32_t frame);   // (the game's thread) each of the game's frames in play
void Came(int player, const std::vector<uint8_t>& message);          // (the game's thread)
void Gone(int player);                                               // a player left
int With(int player);                                                // 1 they share progress with this copy, 2 they play another seed, 0 neither
}  // namespace Share
