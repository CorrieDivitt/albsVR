// Link's tunics and caps in colors the player picks: the MODS tab's choices and how settings.ini keeps them (the green, the
// blue and the red tunic and the cap of each: the game's own, a named color, a random one or any other as #RRGGBB; a cap also
// its tunic's, as it starts). The cloth itself is colored in native/runtime/albw/tunic_colors.cpp.
#pragma once

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

namespace ALBW::Tunic {

struct Named { const char* name; std::uint32_t rgb; };
inline constexpr std::array<Named, 12> Colors{{{"Green", 0x1F8A1C}, {"Blue", 0x1A5FE0}, {"Red", 0xD3203C}, {"Purple", 0x7A35C8},
                                               {"Pink", 0xF078B4}, {"Orange", 0xF07A1A}, {"Gold", 0xE3B21F}, {"Teal", 0x14A39A},
                                               {"Brown", 0x7C4B26}, {"White", 0xE6E4DE}, {"Silver", 0x98A2AC}, {"Black", 0x2B2B31}}};
// A choice: (a cap's) its tunic's color, the game's own, one of those above (1 to 12), another each session, the player's own
enum : int { Same = -1, Default = 0, Random = static_cast<int>(Colors.size()) + 1, Custom = Random + 1, Count = Custom + 1 };

struct Choice {
    int pick = Default;
    std::uint32_t rgb = 0x1F8A1C;   ///< Custom's
    bool operator==(const Choice&) const = default;
};
inline constexpr std::array<const char*, 3> Keys{"tunic_green", "tunic_blue", "tunic_red"};   // (settings.ini [General])
inline constexpr std::array<const char*, 3> CapKeys{"cap_green", "cap_blue", "cap_red"};
inline constexpr std::array<const char*, 3> Names{"Green tunic", "Blue tunic", "Red tunic"};
inline constexpr std::array<std::uint32_t, 3> Own{0x1F8A1C, 0x1A5FE0, 0xD3203C};   // (the game's, about)

inline const char* NameOf(int pick) {
    return pick == Same ? "Same as the tunic" : pick == Default ? "Default" : pick == Random ? "Random" : pick == Custom ? "Custom" : Colors[static_cast<std::size_t>(pick - 1)].name;
}
inline std::string Format(const Choice& c) {
    if (c.pick == Same) return "Same";
    if (c.pick != Custom) return NameOf(c.pick);
    char text[8];
    std::snprintf(text, sizeof text, "#%06X", static_cast<unsigned>(c.rgb & 0xFFFFFFu));
    return text;
}
inline Choice Parse(const std::string& text, int otherwise = Default) {
    Choice c;
    c.pick = otherwise;
    if (text.size() == 7 && text[0] == '#') {
        char* end = nullptr;
        const unsigned long v = std::strtoul(text.c_str() + 1, &end, 16);
        if (end && !*end) { c.pick = Custom; c.rgb = static_cast<std::uint32_t>(v); }
        return c;
    }
    const auto same = [&](const char* name) {
        std::size_t i = 0;
        for (; i < text.size() && name[i]; i++)
            if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(name[i]))) return false;
        return i == text.size() && !name[i];
    };
    for (int i = 0; i < Custom; i++) if (same(NameOf(i))) c.pick = i;
    if (same("Same")) c.pick = Same;
    return c;
}
/// The color to show for a tunic (0 to 2) or a cap (3 to 5; not Same), 0: the game's own, else 0x1RRGGBB. Random: one of the
/// named ones but the tunic's own, kept for the session until the choice leaves Random.
inline std::uint32_t Target(const Choice& c, int slot) {
    static std::array<int, 6> random{};
    static unsigned seed = static_cast<unsigned>(std::time(nullptr));
    int& r = random[static_cast<std::size_t>(slot)];
    if (c.pick != Random) r = 0;
    if (c.pick == Default || c.pick == Same) return 0;
    if (c.pick == Custom) return 0x1000000u | (c.rgb & 0xFFFFFFu);
    int at = c.pick;
    if (c.pick == Random) {
        while (!r || r - 1 == slot % 3) {   // (the first three are the tunics' own)
            seed = seed * 1103515245u + 12345u;
            r = 1 + static_cast<int>((seed >> 16) % Colors.size());
        }
        at = r;
    }
    return 0x1000000u | Colors[static_cast<std::size_t>(at - 1)].rgb;
}

/// A cap's: its tunic's with Same
inline std::uint32_t CapTarget(const Choice& cap, const Choice& tunic, int at) {
    const std::uint32_t own = Target(cap, at + 3);
    return cap.pick == Same ? Target(tunic, at) : own;
}

} // namespace ALBW::Tunic
