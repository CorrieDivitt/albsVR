// MERGEFX: the feel of wall merging in VR on the pad, played with the port's own mixer (third_party/albw-native/rumble.c).
// Included by rumble_glue.cpp, inside its namespace. No game data, no code from elsewhere.
//   PWR_ALBW_MERGE_RUMBLE=1 or not set   in VR only: (a) vibration runs while the headset's session has focus, with or without the desktop window's (without this switch:
//                                        only with it), and stops when the session loses it, the game is paused or a menu page / the map is up; (b) while Link is a painting:
//                                        a faint hum while he moves along the wall, one short bump when the wall's end or an obstacle stops him with the stick held,
//                                        and a slow pulse on low energy, quicker near the end. 0: as before. Flat play: never anything.
//   PWR_ALBW_MERGE_RUMBLE_STRENGTH=0..2  default 1: the hum, bump and pulse (never above a normal hit)
//   PWR_ALBW_MERGE_RUMBLE_LOG=1          (a test) every start, strength and stop, the motors going on and off; the cues run even with a pad that has no motors
// Game facts (research\evidence\MERGE1, USA): Link = [[0x70FB60]+0x10]; action s16 at [[0x70FB60]+0x14]+0x42 (0x67 going in ... 0x6A thrown off); energy float at
// [[0x70FB60]+0x28]+0x3F70 (600 = 10 s); the freeze kind s8 at [0x712468]+0x22 (0: the game runs).
constexpr float kLowEnergy = 240.f;   // (4 s left)
bool MergeSwitch() {
    static const bool on = [] { const char* e = std::getenv("PWR_ALBW_MERGE_RUMBLE"); const bool m = vr_xr_world() != 0 && !(e && *e == '0');
        if (vr_xr_world()) std::fprintf(stderr, "merge rumble: %s (PWR_ALBW_MERGE_RUMBLE=0|1)\n", m ? "on" : "off: vibration as before");
        return m; }();
    return on;
}
bool MergeRumbleLog() { static const bool v = [] { const char* e = std::getenv("PWR_ALBW_MERGE_RUMBLE_LOG"); return e && *e == '1'; }(); return v; }
float MergeStrength() {
    static const float v = [] { const char* e = std::getenv("PWR_ALBW_MERGE_RUMBLE_STRENGTH"); const float f = e && *e ? static_cast<float>(std::atof(e)) : 1.f; return !(f > 0.f) ? 0.f : f > 2.f ? 2.f : f; }();
    return v;
}
// -1: as without the switch (no VR session, or the switch off); 1: the headset's session has focus; 0: it has not
int MergeHeadset() { return !MergeSwitch() ? -1 : vr_xr_fake() ? 1 : vr_xr_focus(); }
bool Readable(uint32_t a) { return a >= 0x00100000u && k_region_state(a); }
uint32_t Word(uint32_t at) { return Readable(at) && Readable(at + 3) ? rd32(at) : 0; }
bool GameFrozen() { const uint32_t m = Word(0x00712468u); return Readable(m + 0x22) && static_cast<int8_t>(g_mem[m + 0x22]) > 0; }
// why vibration stops in VR (nullptr: it may run)
const char* MergeStopReason(int headset) {
    if (albw_overlay_visible()) return "the settings are open";
    if (!headset) return "the headset session has not the focus";
    if (albw_menu_page()) return "the map or a menu page is open";
    if (GameFrozen()) return "the game is paused";
    return nullptr;
}

struct MergeFeel {
    uint32_t hum, bump, pulse;
    double hum_at, moved_at, held_since, pulse_at;
    float x, z;
    bool have, humming, bumped, painting;
} feel{};

uint32_t Play(float low, float high, float ms) {
    const float s = MergeStrength();
    RumblePreset p{};
    p.low = std::fmin(low * s, 0.45f); p.high = std::fmin(high * s, 0.95f);   // (never above a light hit's motors)
    p.dur_lo_ms = low > 0.f ? ms : 0.f; p.dur_hi_ms = high > 0.f ? ms : 0.f;   // (every cue ends by itself)
    p.env_lo = p.env_hi = RUMBLE_ENV_SQUARE;
    p.bus = RUMBLE_BUS_AMBIENT; p.tier = RUMBLE_TIER_AMBIENT;   // (ducked under hits, no kick-start)
    return rumble_play(&p, 1.f);
}
void HumStop(const char* why) {
    if (!feel.humming) return;
    feel.humming = false; rumble_stop(feel.hum);
    if (MergeRumbleLog()) std::fprintf(stderr, "merge rumble: %.2f hum stop (%s)\n", albw_test_clock(0.0), why);
}
// painted: he is still a painting (a pause, the map): a bump already given for this stop is not given again
void MergeFeelStop(const char* why, bool painted = true) {
    HumStop(why);
    rumble_stop(feel.bump); rumble_stop(feel.pulse);
    if (feel.painting && MergeRumbleLog()) std::fprintf(stderr, "merge rumble: %.2f end (%s)\n", albw_test_clock(0.0), why);
    const bool bumped = painted && feel.bumped;
    feel = MergeFeel{};
    feel.bumped = bumped;
}
// each frame while vibration runs in VR
void MergeFeelTick() {
    const uint32_t pd = Word(0x0070FB60u), link = Word(pd + 0x10), act = Word(pd + 0x14), energy = Word(pd + 0x28);
    const int id = Readable(act) ? static_cast<int16_t>(Word(act + 0x40) >> 16) : -1;
    if (!albw_vr_link_painted()) { MergeFeelStop("Link is out of the wall", false); return; }
    if (id >= 0x67 && id <= 0x6A) { MergeFeelStop("going in or out", false); return; }
    if (!albw_frame_play() || albw_touch_dimmed() || albw_vr_scene_view()) { MergeFeelStop("not in normal play"); return; }
    float x, z, e = -1.f;
    const uint32_t wx = Word(link + 0x3D0), wz = Word(link + 0x3D8), we = Word(energy + 0x3F70);
    std::memcpy(&x, &wx, 4); std::memcpy(&z, &wz, 4); if (energy) std::memcpy(&e, &we, 4);
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!feel.painting) {
        feel.painting = true;
        if (MergeRumbleLog()) std::fprintf(stderr, "merge rumble: %.2f painting (energy %.0f, strength %.2f)\n", albw_test_clock(0.0), e, MergeStrength());
    }
    const float d = feel.have ? std::hypot(x - feel.x, z - feel.z) : 0.f;
    if (!feel.have || d > 1.f) { feel.x = x; feel.z = z; feel.have = true; feel.moved_at = -1e9; feel.held_since = 0; }   // (the first look, or a jump: no movement)
    else if (d > 0.01f) { feel.x = x; feel.z = z; feel.moved_at = t; }
    const bool moving = t - feel.moved_at < 0.12;
    const bool held = input_move_held() != 0;   // (left / right: all the game reads in a wall)
    if (!held) feel.held_since = 0; else if (!feel.held_since) feel.held_since = t;
    if (moving) {
        if (!feel.humming || t - feel.hum_at > 0.15 || !rumble_is_playing(feel.hum)) {
            rumble_stop(feel.hum);
            feel.hum = Play(0.f, 0.10f, 220.f); feel.hum_at = t;
            if (!feel.humming && feel.hum && MergeRumbleLog()) std::fprintf(stderr, "merge rumble: %.2f hum start, high %.2f (Link %.2f %.2f)\n", albw_test_clock(0.0), std::fmin(0.10f * MergeStrength(), 0.95f), x, z);
            feel.humming = feel.hum != 0;
        }
        feel.bumped = false;
    } else {
        HumStop("Link stands still");
        if (held && !feel.bumped && t - feel.held_since > 0.25 && t - feel.moved_at > 0.25) {
            feel.bumped = true;
            feel.bump = Play(0.45f, 0.30f, 80.f);
            if (feel.bump && MergeRumbleLog()) std::fprintf(stderr, "merge rumble: %.2f bump, low %.2f high %.2f, 80 ms (stopped at Link %.2f %.2f)\n", albw_test_clock(0.0), std::fmin(0.45f * MergeStrength(), 0.45f), std::fmin(0.30f * MergeStrength(), 0.95f), x, z);
        }
    }
    if (e >= 0.f && e < kLowEnergy) {
        const double every = 0.3 + 0.7 * e / kLowEnergy;
        if (t - feel.pulse_at >= every) {
            feel.pulse_at = t;
            feel.pulse = Play(0.30f, 0.f, 110.f);
            if (feel.pulse && MergeRumbleLog()) std::fprintf(stderr, "merge rumble: %.2f pulse, low %.2f, 110 ms, next in %.2f s (energy %.0f)\n", albw_test_clock(0.0), std::fmin(0.30f * MergeStrength(), 0.45f), every, e);
        }
    } else feel.pulse_at = 0;
}
void MergeMotorLog() {
    if (!MergeRumbleLog()) return;
    RumbleDebug d; rumble_debug(&d);
    static bool on;
    const bool now = d.sent_lo || d.sent_hi;
    if (now != on) { on = now; std::fprintf(stderr, "merge rumble: %.2f motors %s (%u %u)\n", albw_test_clock(0.0), now ? "on" : "off", d.sent_lo, d.sent_hi); }
}
