// INTRO1: the title's Triforce intro (PWR_ALBW_VR_INTRO). Included by vr_camera.cpp before TurnHook's own code, after the separation's.
// Game facts (USA addresses; the object ObjTitleTriforce and its parts: albw-native bb279d08's reading of 0x25EE50, 0x25F4BC, 0x25F794 (addresses and names only), values read from the game's
// code and checked in our runs): the Triforce, its sparkles and a black sheet are models drawn by a camera of their own (layer 1, *(TaskRender+0x28D4)), over the world's picture. Left as it
// is, that 25 degree picture is stretched over the whole rendered field, the same pixels in both eyes, whose fields lean apart: huge, and the two pictures cannot be joined into one.
//   PWR_ALBW_VR_INTRO=1|0       default 1: that camera gets the headset's eyes too, while the title scene runs. The game's picture, at the Triforce's depth, lies where the title card's panel
//                               is (albw_vr_title_card), so the Triforce ends on the card's own.  0: as before
//   PWR_ALBW_VR_INTRO_LOG=1     a line every 10 frames
// The black sheet (4000 x 4000 units, 1.6 in front) hangs on that camera's inverse view (cam+0x120), which the game makes at P1 from the view it finds, ours: it follows the head.
constexpr u32 IntroCamSlot = CamSlot + 4;
struct {
    bool want = true, log, on, turned, have_d;
    u32 cam, at, base[12], written[12];
    float used, nat;             // the slider written for this camera, and the half separation per unit of slider it gave
    double D = 1.6, k = 1.0;     // the Triforce's distance from the game's camera now (units), units a metre
    unsigned n;
} g_in;
std::atomic<int> g_intro_eye{-1};         // the eye of a draw by this camera, else -1
std::atomic<float> g_intro_half{0.2939f}; // its picture's half width (a tangent), as the game sets it (0.3695: 25 degrees up and down, 5:3)

void IntroRestore() {
    if (!g_in.turned) return;
    g_in.turned = false;
    for (int i = 0; i < 12; i++) if (rd32(g_in.at + 4 * i) != g_in.written[i]) return;   // the game has made a new one
    for (int i = 0; i < 12; i++) wr32(g_in.at + 4 * i, g_in.base[i]);
}
// P1 of another camera than the world's: true if it was the Triforce's and has been given the head's view
bool IntroTurn(u32 cam, u32 tr) {
    const bool on = g_in.want && g_mode2 && g_vr2_ready.load(std::memory_order_acquire) && g_tc.age < 4 && Mapped(tr + IntroCamSlot) && rd32(tr + IntroCamSlot) == cam;
    if (on != g_in.on) {
        if (!on && !(Mapped(tr + IntroCamSlot) && rd32(tr + IntroCamSlot) == cam)) return false;   // (some other camera: nothing changes)
        std::fprintf(stderr, "vr view: %s the Triforce intro's camera (title scene state %d, calc %u)\n", on ? "enter" : "exit", g_tc.state, g_tc.calc);
        g_in.on = on; g_in.have_d = false; g_in.used = 0.f; g_in.n = 0;
    }
    if (!on) return false;
    IntroRestore();   // (if the last one was never put back)
    const u32 at = cam + ((rd32(cam + Flags) & 1) ? ViewB : ViewA);
    float V[12], N[12];
    for (int i = 0; i < 12; i++) { g_in.base[i] = rd32(at + 4 * i); V[i] = F(g_in.base[i]); if (!std::isfinite(V[i])) return false; }
    // the Triforce's place: its first bone (the model's instance, object +0x6C, +0x24; matrix +0x54). It stands still, 1.6 in front, while the pieces come together, then goes back to 2.77
    const u32 md = Rd(g_tc.obj + 0x6C), in = md ? Rd(md + 0x24) : 0;
    const double p[3] = {F(Rd(in + 0x60)), F(Rd(in + 0x70)), F(Rd(in + 0x80))};
    const double d = -(V[8] * p[0] + V[9] * p[1] + V[10] * p[2] + V[11]);
    if (in && std::isfinite(d) && d > 1.0 && d < 5.0) g_in.D = d; else if (!g_in.have_d) g_in.D = 1.6;
    if (!g_in.have_d) { g_in.have_d = true; std::fprintf(stderr, "vr view: the Triforce stands %.3f units from its camera\n", g_in.D); }
    const double dist = 3.0, width = 3.2, up = g_vs.title == 2 ? 13.0 : 5.0;   // the title card's panel (albw_vr_title_card)
    g_in.k = 2.0 * g_in.D * g_intro_half.load() / width;
    // the whole little scene is set out about the Triforce, 3 m away and as large as in the game's picture on the panel: at its end it lies on the card's own, in place, size and depth
    if (!GameView(V, N, false, g_in.D - dist * g_in.k, g_in.k, 0.0, g_pose.p.centre_rot, g_pose.p.centre_pos, up * 0.017453292519943295, false)) return false;
    const float half = Mapped(cam + SplitParams + HalfSep) ? F(rd32(cam + SplitParams + HalfSep)) : 0.f;
    if (g_in.used > 0.f && half > 1e-7f && std::isfinite(half)) g_in.nat = half / g_in.used;
    const float want = static_cast<float>(0.5 * g_fx.ipd * g_in.k);
    float s = g_in.nat > 0.f ? want / g_in.nat : 0.05f;
    s = std::isfinite(s) ? std::fmax(0.0005f, std::fmin(50.f, s)) : 0.05f;
    wr32(kSlider, W(s)); g_in.used = s;   // (the world camera's own is written at its P1 each frame)
    for (int i = 0; i < 12; i++) { g_in.written[i] = W(N[i]); wr32(at + 4 * i, g_in.written[i]); }
    g_in.at = at; g_in.cam = cam; g_in.turned = true;
    if (g_in.log && g_in.n++ % 10 == 0)
        std::fprintf(stderr, "vr intro: calc %u state %d pose %u P1s of the world %u: D %.3f now %.3f k %.4f; V %.3f %.3f %.3f %.3f / %.3f %.3f %.3f %.3f / %.3f %.3f %.3f %.3f; eye %.2f %.2f %.2f target %.2f %.2f %.2f; Triforce %.3f %.3f %.3f; half sep %.5f want %.5f slider %.4f; black %.2f\n",
                     g_tc.calc, g_tc.state, g_pose.id, g_fired, g_in.D, d, g_in.k, V[0], V[1], V[2], V[3], V[4], V[5], V[6], V[7], V[8], V[9], V[10], V[11],
                     F(Rd(cam + 0x44)), F(Rd(cam + 0x48)), F(Rd(cam + 0x4C)), F(Rd(cam + 0x50)), F(Rd(cam + 0x54)), F(Rd(cam + 0x58)), p[0], p[1], p[2], half, want, s, F(Rd(g_tc.obj + 0x7C)));
    return true;
}
void IntroInstall() {
    if (const char* e = std::getenv("PWR_ALBW_VR_INTRO")) if (*e) g_in.want = *e != '0';
    if (const char* e = std::getenv("PWR_ALBW_VR_INTRO_LOG")) g_in.log = *e && *e != '0';
    std::fprintf(stderr, "vr view: the title's Triforce intro %s (PWR_ALBW_VR_INTRO=1|0)\n", g_in.want ? "in the room, at the title card's place" : "as before");
}
