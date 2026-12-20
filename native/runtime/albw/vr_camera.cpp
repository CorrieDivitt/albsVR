// A test switch (PWR_ALBW_VR_CAM): turns and shifts the game's world camera so both eyes, the culling and the other
// readers of the camera follow. Design: docs\RUN2.md and research\evidence\H2\camera.md (override point P1).
//   PWR_ALBW_VR_CAM=<yaw degrees>[,<sideways shift>[,<pivot distance>]]    unset: nothing is hooked.
// At the entry of the stereo camera's per-frame function (0x3880E8) the world camera's (layer 0) central view is replaced by
// a turned copy; the game's own view is put back at the thunk 0x1E30D0 that leads to its update (0x4EFB10 is reached only by a tail branch, so the
// dispatcher never sees it; override: PWR_ALBW_VR_CAM_RESTORE=<hex address>, e.g. 4ED740), so the game's logic and the
// next update see its own. Under the switch frame interpolation is forced off (frame_interp.c asks albw_vrcam_active) and
// the map-shown world/UI probe is off (pica_sw.c).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "albw.h"
#include "common/common_types.h"
#include "cpu.h"
#include "release.h"
extern "C" {
#include "kernel.h"
}

namespace {
constexpr GameAddr TaskRenderPtr{0x70B960};
constexpr GameAddr TurnFn{0x3880E8}, UpdateFn{0x1E30D0};
constexpr u32 CamSlot = 0x28D0, ViewA = 0x14, ViewB = 0x194, Flags = 0x2C8;

bool g_on;
float g_yaw_deg, g_shift, g_pivot = 21.4f;

bool g_active;
u32 g_cam_at;
u32 g_base[12], g_written[12];
u32 g_restore_at = 0x1E30D0;
unsigned g_fired, g_restored, g_rewritten, g_skips[3], g_unaccum, g_frame;
const char* const SkipName[3] = {"no camera object", "other camera (layer 1 or 2)", "view not a plain 3x4 rotation"};

bool Mapped(u32 a) { return a >= 0x00100000 && k_region_state(a) != 0; }
float F(u32 w) { float f; std::memcpy(&f, &w, 4); return f; }
u32 W(float f) { u32 w; std::memcpy(&w, &f, 4); return w; }
// the first 3 times, then once in 300
bool Say(unsigned n) { return n <= 3 || n % 300 == 0; }

void Skip(int why, u32 r0, u32 cam) {
    const unsigned n = ++g_skips[why];
    if (Say(n)) std::fprintf(stderr, "vrcam: skip #%u (%s) r0 %08x cam %08x\n", n, SkipName[why], r0, cam);
}

void TurnHook(CPU* c) {
    const u32 tr = Mapped(static_cast<u32>(TaskRenderPtr)) ? rd32(static_cast<u32>(TaskRenderPtr)) : 0;
    if (!Mapped(tr + CamSlot)) { Skip(0, c->r[0], 0); return; }
    const u32 cam = rd32(tr + CamSlot);
    if (!cam || c->r[0] != cam) { Skip(cam ? 1 : 0, c->r[0], cam); return; }
    const int slot = (rd32(cam + Flags) & 1) ? 1 : 0;
    const u32 at = cam + (slot ? ViewB : ViewA);
    u32 cur[12];
    for (int i = 0; i < 12; i++) cur[i] = rd32(at + 4 * i);
    bool same = g_active && at == g_cam_at && std::memcmp(cur, g_written, sizeof cur) == 0;
    if (same) { std::memcpy(cur, g_base, sizeof cur); g_unaccum++; }   // the game did not rewrite it: start from its own
    float V[12];
    for (int i = 0; i < 12; i++) V[i] = F(cur[i]);
    for (int i = 0; i < 12; i++) if (!std::isfinite(V[i])) { Skip(2, c->r[0], cam); return; }
    for (int r = 0; r < 3; r++) {
        const float l = V[r*4]*V[r*4] + V[r*4+1]*V[r*4+1] + V[r*4+2]*V[r*4+2];
        if (!(l > 0.9f && l < 1.1f)) { Skip(2, c->r[0], cam); return; }
    }
    const float cy = std::cos(g_yaw_deg * 3.14159265f / 180.f), sy = std::sin(g_yaw_deg * 3.14159265f / 180.f);
    float N[12];
    for (int col = 0; col < 4; col++) {
        const float x = V[0*4+col], y = V[1*4+col], z = V[2*4+col] + (col == 3 ? g_pivot : 0.f);
        N[0*4+col] = cy * x + sy * z - (col == 3 ? g_shift : 0.f);
        N[1*4+col] = y;
        N[2*4+col] = -sy * x + cy * z - (col == 3 ? g_pivot : 0.f);
    }
    std::memcpy(g_base, cur, sizeof g_base);
    for (int i = 0; i < 12; i++) { g_written[i] = W(N[i]); wr32(at + 4 * i, g_written[i]); }
    g_cam_at = at; g_active = true;
    const unsigned n = ++g_fired;
    if (n == 600 && g_restored == 0)
        std::fprintf(stderr, "vrcam: WARNING: 600 turn calls and the restore at %08x has fired 0 times; the game's view is never put back\n", g_restore_at);
    if (Say(n))
        std::fprintf(stderr, "vrcam: P1 fired #%u cam %08x view slot %d (cam+0x%X) at %08x yaw %.1f d %.2f s %.2f base t %.3f %.3f %.3f -> %.3f %.3f %.3f\n",
                     n, cam, slot, slot ? ViewB : ViewA, at, g_yaw_deg, g_pivot, g_shift, V[3], V[7], V[11], N[3], N[7], N[11]);
}

void RestoreHook(CPU*) {
    if (!g_active) return;
    bool same = true;
    for (int i = 0; i < 12; i++) if (rd32(g_cam_at + 4 * i) != g_written[i]) { same = false; break; }
    if (same) for (int i = 0; i < 12; i++) wr32(g_cam_at + 4 * i, g_base[i]);
    else g_rewritten++;
    g_active = false;
    const unsigned n = ++g_restored;
    if (Say(n)) std::fprintf(stderr, "vrcam: restore fired #%u at %08x (%s; %u P1 calls, %u rewritten by the game, %u without build-up)\n",
                             n, g_cam_at, same ? "game's view put back" : "the game had rewritten it, left", g_fired, g_rewritten, g_unaccum);
}
}

extern "C" int albw_vrcam_active(void) {
    static int on = -1;
    if (on < 0) { const char* e = std::getenv("PWR_ALBW_VR_CAM"); on = e && *e && std::strcmp(e, "0") != 0; }
    return on;
}

extern "C" void albw_vrcam_frame(void) {
    static bool done;
    if (done || !albw_vrcam_active()) return;
    if (const char* r = std::getenv("PWR_ALBW_VR_CAM_RESTORE")) if (*r) g_restore_at = static_cast<u32>(std::strtoul(r, nullptr, 16));
    if (!Mapped(static_cast<u32>(TurnFn)) || !Mapped(g_restore_at)) return;   // the game's code is not in memory yet: next frame
    done = true;
    const char* e = std::getenv("PWR_ALBW_VR_CAM");
    char* p; g_yaw_deg = std::strtof(e, &p);
    if (*p == ',') { g_shift = std::strtof(p + 1, &p); if (*p == ',') g_pivot = std::strtof(p + 1, &p); }
    // the stereo camera's per-frame function: push {r4-r8, lr}; mov r4, r0
    if (rd32(static_cast<u32>(TurnFn)) != 0xE92D41F0u || rd32(static_cast<u32>(TurnFn) + 4) != 0xE1A04000u) {
        std::fprintf(stderr, "vrcam: NOT installed: the code at %08x is not the camera's per-frame function (%08x %08x)\n",
                     static_cast<u32>(TurnFn), rd32(static_cast<u32>(TurnFn)), rd32(static_cast<u32>(TurnFn) + 4));
        return;
    }
    // the thunk: ldr r0, [pc, #4]; ldr r0, [r0] (only checked for the default address)
    if (g_restore_at == static_cast<u32>(UpdateFn) && (rd32(g_restore_at) != 0xE59F0004u || rd32(g_restore_at + 4) != 0xE5900000u)) {
        std::fprintf(stderr, "vrcam: NOT installed: the code at %08x is not the expected thunk (%08x %08x)\n",
                     g_restore_at, rd32(g_restore_at), rd32(g_restore_at + 4));
        return;
    }
    const int a = rt_add_call_hook(static_cast<u32>(TurnFn), TurnHook), b = rt_add_call_hook(g_restore_at, RestoreHook);
    g_on = a && b;
    std::fprintf(stderr, "vrcam: %s: hooks at %08x (turn) and %08x (restore); yaw %.1f deg, sideways shift %.2f, pivot distance %.2f; frame interpolation forced off\n",
                 g_on ? "installed" : "NOT installed (hook table full)", static_cast<u32>(TurnFn), g_restore_at, g_yaw_deg, g_shift, g_pivot);
}
