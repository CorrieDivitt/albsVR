// Online co-op's shared enemies (coop_foes.cpp): in the same area, the players who play their co-op save fight the same ones.
#pragma once
#include <cstdint>
#include <vector>
#include "coop_share.h"

namespace Foes {
enum : uint8_t { KindPoses = 6, KindHurt = 7, KindBlow = 8 };   // its messages' first bytes
struct Other { bool here = false; float pos[3]{}; };   // another player: in this area, in play

void Install();
// (the game's thread) each of the game's frames: where this player is, whether the room shares enemies, and the others
void Frame(const Share::Spot& h, bool on, int self, const float me[3], bool able, const Other* others, uint32_t frame);
void Came(int player, const std::vector<uint8_t>& message);
void Gone(int player);
}  // namespace Foes
