// Link's tunics in colors the player picks (the MODS tab's "Link's tunic": settings.ini [General] tunic_green, tunic_blue,
// tunic_red, and cap_green, cap_blue, cap_red: the cap of each), as LAS Recomp's Cosmetics tab does for Link's Awakening: the game's own, a named color, a random one or any
// other. No file of the game's is changed or shipped: the cloth is colored in the textures as the renderers load them
// (pica_vk.c, pica_gl.c: tex_upload, tex_replace), the game's own or a texture pack's, and again at once when a color changes.
//
// The textures, told by their content (pica.c tex_key: the same for every player): each tunic has its own of everything the
// cloth is on: Link's model (main.0 to .2 of his model, 128 x 256), his paintings on the walls (FlatLink: bodies and heads,
// from the front and the side), the Gear screen's and the messages' icons, his head on the map, the tunics as he gets them.
//
// What is cloth: the pixels of the tunic's own hue in the game's texture (green, blue, red: nothing else in these has it; the
// belt, the trim, hair and skin are yellow to orange). A pack's texture has the same layout: the game's mask, scaled up. Each
// pixel there becomes the color picked, as light or dark beside it as it was beside the cloth's usual brightness, so the
// folds and shadows stay.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
#include "albw.h"
#include "coop.h"
#include "albw/presentation.h"

extern "C" uint8_t* g_mem;
extern "C" void pica_decode_level(uint32_t va, int fmt, uint32_t w, uint32_t h, uint32_t* out);   // pica_sw.c

namespace P = ALBW::Presentation;

namespace {

// A texture's cloth: the tunic it is of (1 green, 2 blue, 3 red) and what of it: the body, the cap, or both as his model's
// texture has them (the cap at its upper right, past the dark seam: CapAt)
enum Part { Body = 0, Cap = 4, Both = 8 };
struct Cloth { uint32_t key; int tunic; int part; };
constexpr Cloth kCloths[] = {
    // his model
    {0xfe92e46b, 1, Both}, {0xcd8ade36, 2, Both}, {0x0661d063, 3, Both},
    // his paintings: bodies and heads from the front, then from the side
    {0xdb26ccea, 1, Body}, {0x08b0d338, 1, Body}, {0xd88a71b4, 1, Body}, {0x76e1a21f, 1, Cap}, {0xdd8d7f7f, 1, Cap}, {0x98bb566e, 1, Cap},
    {0x19e766b0, 1, Body}, {0x9ab6c936, 1, Body}, {0x8dad3865, 1, Body}, {0xcd1f740a, 1, Cap}, {0xf9d59e5d, 1, Cap}, {0x963547d4, 1, Cap},
    {0x61b08c70, 2, Body}, {0x38cfbae9, 2, Body}, {0x74ca68ec, 2, Body}, {0x9ddd9896, 2, Cap}, {0x2663725b, 2, Cap}, {0x06d997ce, 2, Cap},
    {0xb3d8cf44, 2, Body}, {0x39654c2f, 2, Body}, {0x766033c9, 2, Body}, {0x6e2f4fd2, 2, Cap}, {0x33384020, 2, Cap}, {0x98bdd131, 2, Cap},
    {0xb91d1e2e, 3, Body}, {0xa309d2da, 3, Body}, {0x7e4a9876, 3, Body}, {0x5f55e39b, 3, Cap}, {0x89c7177b, 3, Cap}, {0x007e4aed, 3, Cap},
    {0x4957cbcd, 3, Body}, {0x47e51b8b, 3, Body}, {0xa7e59450, 3, Body}, {0xf2dee214, 3, Cap}, {0x730e41d6, 3, Cap}, {0x344a10d6, 3, Cap},
    // the Gear screen's icons (64 x 64) and the messages' (32 x 32)
    {0xe9f278f9, 1, Body}, {0xa9c945f5, 2, Body}, {0xb9afb0af, 3, Body}, {0x5039d5cb, 1, Body}, {0x9eb8b86a, 2, Body}, {0x52e4c24e, 3, Body},
    // his head on the map (16 x 16, and 20 x 20 in 32 x 32)
    {0xa98e0a6c, 1, Cap}, {0x7e5c780c, 2, Cap}, {0x7f31a5fc, 3, Cap}, {0xf9328348, 1, Cap}, {0x8b671627, 2, Cap}, {0x81b359ee, 3, Cap},
    // the tunics as he gets them (GtEvCloth)
    {0x1aab7028, 2, Both}, {0xc855c52a, 3, Both},
};

uint32_t KeyOf(const uint8_t* p, uint32_t w, uint32_t h, int fmt) {   // pica.c tex_key
    const uint32_t size = std::min<uint32_t>(w * h * (fmt == 4 ? 16u : 8u) / 8u, 0x10000u);
    uint32_t x = 2166136261u ^ (w << 20 | h << 8 | static_cast<uint32_t>(fmt));
    for (uint32_t i = 0; i < size; i += 4) {
        uint32_t v;
        std::memcpy(&v, p + i, 4);
        x = (x ^ v) * 16777619u;
    }
    return x ? x : 1;
}

float Smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// How much of a tunic's cloth a pixel is, by its hue (0..1). The windows reach over the cloth's own shades in all of its
// textures: the paintings' darker cap (green toward blue, blue toward green, red toward purple) and the lit folds.
float ClothOf(int tunic, const uint8_t* c) {
    const float r = c[0] / 255.f, g = c[1] / 255.f, b = c[2] / 255.f;
    const float mx = std::max({r, g, b}), d = mx - std::min({r, g, b});
    if (d < .02f) return 0.f;
    float h = mx == r ? (g - b) / d : mx == g ? 2.f + (b - r) / d : 4.f + (r - g) / d;
    h *= 60.f;   // degrees
    if (h < 0.f) h += 360.f;
    const float strong = Smooth(.12f, .3f, d / mx);
    if (tunic == 1) return strong * Smooth(66.f, 80.f, h) * (1.f - Smooth(170.f, 185.f, h));
    if (tunic == 2) return strong * Smooth(128.f, 142.f, h) * (1.f - Smooth(262.f, 275.f, h));
    const float red = h < 180.f ? h + 360.f : h;   // (round 0)
    return strong * Smooth(255.f, 270.f, red) * (1.f - Smooth(368.f, 379.f, red));
}

// The cap's part of his model's texture, and of the tunics' he gets (the same layout, 128 wide): right of the seam, down to the
// cap's trim (x, y in the game's texels)
bool CapAt(float x, float y) { return y < 102.f && x > 72.f + 21.f * std::max(0.f, 1.f - y / 42.f); }

// the colors a cloth is to have, the body's and the cap's: the player's for that tunic, or another player's own
std::array<unsigned, 2> ColorsOf(int cloth) {
    const int tunic = cloth & 3, other = cloth >> 4 & 3;
    if (!tunic) return {0u, 0u};
    if (other) return {P::coop_tunic[other - 1].load(std::memory_order_relaxed), P::coop_cap[other - 1].load(std::memory_order_relaxed)};
    return {P::tunic_color[tunic - 1].load(std::memory_order_relaxed), P::cap_color[tunic - 1].load(std::memory_order_relaxed)};
}

float Light(const uint8_t* c) { return .299f * c[0] + .587f * c[1] + .114f * c[2]; }

}  // namespace

// pica_vk.c / pica_gl.c, at a texture's new bytes: which tunic's cloth is on it (its number | its part, above), 0 none
extern "C" int albw_tunic_texture(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    const bool model = fmt == 13 && w == 128 && (h == 256 || h == 128);
    const bool icon = (fmt == 13 || fmt == 4) && w == h && (w == 16 || w == 32 || w == 64);
    if (!model && !icon) return 0;
    const uint32_t key = KeyOf(level0, w, h, fmt);
    // (online co-op: another player's, a copy in co-op's memory, colored with that player's colors)
    const int other = level0 >= g_mem ? albw_coop_tunic(static_cast<uint32_t>(level0 - g_mem)) : 0;
    for (const Cloth& c : kCloths) if (c.key == key) return c.tunic | c.part | other << 4;
    return 0;
}

// ...a draw with one of them: his model's says which tunic he wears
extern "C" void albw_tunic_drawn(int cloth, uint32_t h) {
    if ((cloth & ~3) == Both /* (his own, not another player's) */ && h == 256 && P::tunic_worn.load(std::memory_order_relaxed) != (cloth & 3)) P::tunic_worn = cloth & 3;
}

// ...and the colors it is to have now, as a number that changes with them; 0: the game's own
extern "C" unsigned albw_tunic_version(int cloth) {
    const int tunic = cloth & 3, part = cloth & 12;
    if (!tunic) return 0u;
    const auto [body, cap] = ColorsOf(cloth);
    if (part == Body) return body;
    if (part == Cap) return cap;
    return body || cap ? (body * 31u ^ cap * 2654435761u) | 0x80000000u : 0u;
}

// The cloth of a texture colored: src to dst (RGBA, pw x ph, the renderers' row order; the same for both is fine), a level of
// the game's own or a pack's; va, w, h, fmt: the game's texture in its memory, which says what is cloth
extern "C" void albw_tunic_tint(int cloth, uint32_t va, uint32_t w, uint32_t h, int fmt, const uint8_t* src, uint8_t* dst,
                                uint32_t pw, uint32_t ph) {
    const int tunic = cloth & 3, part = cloth & 12;
    const std::array<unsigned, 2> colors = ColorsOf(cloth);   // the body's, the cap's
    if (!albw_tunic_version(cloth) || !w || !h || !pw || !ph) {
        if (src != dst) std::memcpy(dst, src, std::size_t{pw} * ph * 4);
        return;
    }
    static const bool trace = std::getenv("PWR_TEXPACK_TRACE") != nullptr;
    const auto start = std::chrono::steady_clock::now();
    static thread_local std::vector<uint32_t> own;
    static thread_local std::vector<float> mask;
    own.resize(std::size_t{w} * h);
    mask.resize(own.size());
    pica_decode_level(va, fmt, w, h, own.data());
    // (his model's cloth ends at line 150: below are the red tunic's dark tights, his face and his hair)
    for (std::size_t i = 0; i < own.size(); i++)
        mask[i] = part == Both && i / w >= 150 ? 0.f : ClothOf(tunic, reinterpret_cast<const uint8_t*>(&own[i]));
    const float* const m = mask.data();
    const bool same = pw == w && ph == h, smaller = pw < w;
    const float ux = static_cast<float>(w) / static_cast<float>(pw), uy = static_cast<float>(h) / static_cast<float>(ph);
    // the mask at a pixel: between the game's four texels round it, its edge drawn in to about half a texel in a larger
    // texture, where a pixel that shows the tunic's own hue is cloth to the edge
    const auto at = [&](uint32_t x, uint32_t y, const uint8_t* c) {
        if (same) return m[y * w + x];
        const float fx = std::clamp((x + .5f) * ux - .5f, 0.f, w - 1.f), fy = std::clamp((y + .5f) * uy - .5f, 0.f, h - 1.f);
        const uint32_t x0 = static_cast<uint32_t>(fx), y0 = static_cast<uint32_t>(fy), x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const float ax = fx - x0, ay = fy - y0;
        const float v = (m[y0 * w + x0] * (1 - ax) + m[y0 * w + x1] * ax) * (1 - ay) + (m[y1 * w + x0] * (1 - ax) + m[y1 * w + x1] * ax) * ay;
        if (smaller) return v;
        const float sharp = std::clamp(v * 2.f - .5f, 0.f, 1.f);
        return v > .02f && sharp < 1.f ? std::max(sharp, ClothOf(tunic, c)) : sharp;
    };
    const auto which = [&](uint32_t x, uint32_t y) { return part == Both ? CapAt((x + .5f) * ux, (y + .5f) * uy) ? 1 : 0 : part == Cap ? 1 : 0; };
    // the usual brightness of the body's cloth and of the cap's in this texture: 60% of it is darker
    float histogram[2][256] = {}, total[2] = {}, usual[2] = {80.f, 80.f};
    const uint32_t step = std::max<uint32_t>(1, pw / 256);
    for (uint32_t y = 0; y < ph; y += step)
        for (uint32_t x = 0; x < pw; x += step) {
            const uint8_t* c = src + (std::size_t{y} * pw + x) * 4;
            const float v = at(x, y, c);
            if (v <= 0.f) continue;
            const int n = which(x, y);
            histogram[n][static_cast<int>(std::min(255.f, Light(c)))] += v;
            total[n] += v;
        }
    float to[2][3];
    for (int n = 0; n < 2; n++) {
        float sum = 0.f;
        for (int i = 0; i < 256 && total[n] > 0.f; i++)
            if ((sum += histogram[n][i]) >= total[n] * .6f) { usual[n] = std::max(8.f, static_cast<float>(i)); break; }
        for (int i = 0; i < 3; i++) to[n][i] = static_cast<float>(colors[n] >> (16 - 8 * i) & 255);
    }
    const auto rows = [&](uint32_t from, uint32_t until) {
        for (uint32_t y = from; y < until; y++)
            for (uint32_t x = 0; x < pw; x++) {
                const std::size_t i = (std::size_t{y} * pw + x) * 4;
                const uint8_t c[4] = {src[i], src[i + 1], src[i + 2], src[i + 3]};
                uint8_t o[4] = {c[0], c[1], c[2], c[3]};
                const float v = at(x, y, c);
                if (const int n = v > 0.f ? which(x, y) : 0; v > 0.f && colors[n]) {
                    // as light beside the color as it was beside the cloth's usual; lighter than that, toward white
                    const float k = Light(c) / usual[n], dark = std::min(k, 1.f), lit = std::clamp((k - 1.f) * .4f, 0.f, .6f);
                    for (int e = 0; e < 3; e++) {
                        const float t = to[n][e] * dark + (255.f - to[n][e] * dark) * lit;
                        o[e] = static_cast<uint8_t>(c[e] + (t - c[e]) * v + .5f);
                    }
                }
                std::memcpy(dst + i, o, 4);
            }
    };
    const unsigned jobs = std::size_t{pw} * ph > 300000u ? std::clamp(std::thread::hardware_concurrency(), 1u, 6u) : 1u;
    std::vector<std::thread> threads;
    for (unsigned j = 1; j < jobs; j++) threads.emplace_back(rows, ph * j / jobs, ph * (j + 1) / jobs);
    rows(0, ph / jobs);
    for (auto& t : threads) t.join();
    if (trace) std::fprintf(stderr, "tunic: %ux%u (of %ux%u, tunic %d) colored in %.1f ms\n", pw, ph, w, h, tunic,
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}
