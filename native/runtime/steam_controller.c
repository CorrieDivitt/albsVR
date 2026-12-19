/* steam_controller.c: the 2026 Steam Controller read by the game itself, when Steam didn't start it (2026-12-19, #18).

   #18 (Linux, the controller's wireless receiver, started by RecompLauncher): no controller at all. To the system this one
   is a mouse and keyboard, and SDL 2 does not know it (SDL 3 does since 3.4.x). Steam has a virtual controller for it on
   the system even then, but sends nothing through it to a game it didn't start: its desktop layout (keys and the mouse)
   stays on (steam-for-linux #13899). So the game reads the controller's own reports, which Steam does not keep to itself,
   and gives them to SDL as a virtual controller: everything past SDL sees a gamepad like any other, its rumble too. What
   the reports hold is as in SDL 3's driver (src/joystick/hidapi/SDL_hidapi_steam_triton.c, zlib license; the reports'
   layout from its steam/controller_structs.h). Not read: the trackpads, the grips and the gyro (SDL 2's virtual
   controllers have no sensors).

   Started through Steam, Steam Input's virtual controller is the one to use (steam_pads.c) and nothing here runs.

   Steam's desktop layout goes on sending its keys and clicks for the same buttons (A is Enter, B Escape, the sticks the
   arrows, the triggers the mouse's buttons), so each press would count twice: while a button, trigger or stick is in use,
   those are dropped (steam_controller_echo). The trackpad stays a mouse.

   Without Steam running, the controller plays mouse and keyboard by itself unless it is told every few seconds not to
   (as SDL 3 does): only while the game's window is in front. It goes back to it on its own soon after.

   The controller has a thread of its own: looking for it opens devices (150 ms here), and its reports come every 4 ms.
   The look itself only happens when the system's list of input devices names one.

   PWR_TEST_STEAM_PAD=<s>:<buttons>[:<left x>:<left y>],...: reports made up from that time on (buttons in hex, as below), through
   the same way in, with no controller; PWR_TEST_STEAM_ECHO=1: with Steam's keys for A, B and the left stick (=2: and
   those not left out; =3: 3 ms before the reports). */
#include "steam_controller.h"
#include "steam_pads.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int steam_controller_ids(unsigned vid, unsigned pid) {   /* by cable, Bluetooth, the Puck, the receiver inside a Steam Machine */
    return vid == 0x28DE && pid >= 0x1302 && pid <= 0x1305;
}

#if (defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))) && SDL_VERSION_ATLEAST(2, 24, 0)
#include <SDL_hidapi.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

/* the buttons of a report */
enum {
    B_A = 0x1, B_B = 0x2, B_X = 0x4, B_Y = 0x8, B_QAM = 0x10, B_R3 = 0x20, B_START = 0x40, B_R4 = 0x80,
    B_R5 = 0x100, B_RB = 0x200, B_DOWN = 0x400, B_RIGHT = 0x800, B_LEFT = 0x1000, B_UP = 0x2000, B_BACK = 0x4000, B_L3 = 0x8000,
    B_STEAM = 0x10000, B_L4 = 0x20000, B_L5 = 0x40000, B_LB = 0x80000,
};
static const struct { unsigned bit; int button; } buttons_of[] = {
    { B_A, SDL_CONTROLLER_BUTTON_A }, { B_B, SDL_CONTROLLER_BUTTON_B }, { B_X, SDL_CONTROLLER_BUTTON_X }, { B_Y, SDL_CONTROLLER_BUTTON_Y },
    { B_BACK, SDL_CONTROLLER_BUTTON_BACK }, { B_STEAM, SDL_CONTROLLER_BUTTON_GUIDE }, { B_START, SDL_CONTROLLER_BUTTON_START },
    { B_L3, SDL_CONTROLLER_BUTTON_LEFTSTICK }, { B_R3, SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    { B_LB, SDL_CONTROLLER_BUTTON_LEFTSHOULDER }, { B_RB, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
    { B_UP, SDL_CONTROLLER_BUTTON_DPAD_UP }, { B_DOWN, SDL_CONTROLLER_BUTTON_DPAD_DOWN },
    { B_LEFT, SDL_CONTROLLER_BUTTON_DPAD_LEFT }, { B_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
    { B_QAM, SDL_CONTROLLER_BUTTON_MISC1 },   /* (the paddles as SDL names an Elite's: the right hand's upper one first) */
    { B_R4, SDL_CONTROLLER_BUTTON_PADDLE1 }, { B_L4, SDL_CONTROLLER_BUTTON_PADDLE2 },
    { B_R5, SDL_CONTROLLER_BUTTON_PADDLE3 }, { B_L5, SDL_CONTROLLER_BUTTON_PADDLE4 },
};
#define BUTTONS ((int)(sizeof buttons_of / sizeof *buttons_of))

typedef struct {
    SDL_hid_device *dev; char path[512];
    SDL_Joystick *joy; SDL_JoystickID id;      /* the virtual controller, from its first report to its going */
    unsigned held; Sint16 axis[SDL_CONTROLLER_AXIS_MAX];
    SDL_atomic_t rumble;                       /* asked for: the low motor << 16 | the high one */
    unsigned rumbling; Uint32 rumbled, kept;   /* sent last, and when; when it was last told to be no mouse */
} Link;
static Link links[8];                          /* (a receiver has four places) */
static SDL_Thread *thread;
static SDL_atomic_t quitting, in_front, used_at, there, found, refused, dropped_keys, dropped_clicks;

/* ---- what a report says ---- */
static int SDLCALL on_rumble(void *link, Uint16 low, Uint16 high) {   /* (sent by the thread) */
    SDL_AtomicSet(&((Link *)link)->rumble, (int)((unsigned)low << 16 | high));
    return 0;
}
static int arrived(Link *l) {
    SDL_VirtualJoystickDesc d; SDL_zero(d);
    d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION; d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d.name = getenv("PWR_TEST_PAD") ? "PWR_TEST_PAD" : "Steam Controller";   /* (a test run takes only pads of that name: video.c) */
    d.vendor_id = 0x28DE; d.product_id = 0x1302;
    d.naxes = SDL_CONTROLLER_AXIS_MAX; d.axis_mask = (1u << SDL_CONTROLLER_AXIS_MAX) - 1;
    d.nbuttons = SDL_CONTROLLER_BUTTON_MAX; d.button_mask = (1u << SDL_CONTROLLER_BUTTON_MAX) - 1;
    d.userdata = l; d.Rumble = on_rumble;
    SDL_LockJoysticks();
    const int at = SDL_JoystickAttachVirtualEx(&d);
    l->joy = at >= 0 ? SDL_JoystickOpen(at) : NULL;
    if (l->joy) l->id = SDL_JoystickInstanceID(l->joy);
    l->held = 0; l->kept = 0; l->rumbling = 0; SDL_AtomicSet(&l->rumble, 0);
    for (int a = 0; l->joy && a < SDL_CONTROLLER_AXIS_MAX; a++) {   /* (a trigger at rest is the axis' bottom) */
        l->axis[a] = a >= SDL_CONTROLLER_AXIS_TRIGGERLEFT ? -32768 : 0;
        SDL_JoystickSetVirtualAxis(l->joy, a, l->axis[a]);
    }
    SDL_UnlockJoysticks();
    if (!l->joy) { static int told; if (!told++) fprintf(stderr, "[input] Steam Controller: no virtual controller for it: %s\n", SDL_GetError()); }
    return l->joy != NULL;
}
static void gone(Link *l) {
    if (!l->joy) return;
    SDL_LockJoysticks();
    for (int i = SDL_NumJoysticks() - 1; i >= 0; i--)
        if (SDL_JoystickGetDeviceInstanceID(i) == l->id) { SDL_JoystickDetachVirtual(i); break; }
    SDL_JoystickClose(l->joy);
    SDL_UnlockJoysticks();
    l->joy = NULL;
}
static Sint16 word(const Uint8 *b) { return (Sint16)(b[0] | b[1] << 8); }
static Sint16 upside(Sint16 v) { return v == -32768 ? 32767 : (Sint16)-v; }
static Sint16 pulled(Sint16 v) { return (Sint16)((v < 0 ? 0 : v) * 2 - 32768 + (v == 32767)); }
static void state(Link *l, const Uint8 *b) {   /* id, count, buttons (4), triggers, left stick, right stick (2 each) ... */
    if (!l->joy && !arrived(l)) return;
    const unsigned held = b[2] | (unsigned)b[3] << 8 | (unsigned)b[4] << 16 | (unsigned)b[5] << 24;
    const Sint16 axis[SDL_CONTROLLER_AXIS_MAX] = { word(b + 10), upside(word(b + 12)), word(b + 14), upside(word(b + 16)), pulled(word(b + 6)), pulled(word(b + 8)) };
    int in_use = 0;
    for (int i = 0; i < BUTTONS; i++) if (held & buttons_of[i].bit) in_use = 1;
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) if (a < SDL_CONTROLLER_AXIS_TRIGGERLEFT ? abs(axis[a]) > 6000 : axis[a] > -28000) in_use = 1;
    if (in_use) SDL_AtomicSet(&used_at, (int)(SDL_GetTicks() | 1));   /* (first: what follows may wait for SDL's look at the controllers) */
    for (int i = 0; i < BUTTONS; i++) {
        if ((held ^ l->held) & buttons_of[i].bit) SDL_JoystickSetVirtualButton(l->joy, buttons_of[i].button, (held & buttons_of[i].bit) ? SDL_PRESSED : SDL_RELEASED);
    }
    l->held = held;
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
        if (axis[a] != l->axis[a]) SDL_JoystickSetVirtualAxis(l->joy, a, l->axis[a] = axis[a]);
    }
}
static void report(Link *l, const Uint8 *b, int n) {
    if ((b[0] == 0x42 || b[0] == 0x45 || b[0] == 0x47) && n >= 18) state(l, b);   /* (alike as far as the sticks) */
    else if ((b[0] == 0x46 || b[0] == 0x79) && n >= 2 && b[1] == 1) {             /* the receiver: it turned off */
        if (l->joy) fprintf(stderr, "[input] Steam Controller: turned off, or out of reach\n");
        gone(l);
    }
}

/* ---- what it is told ---- */
static void command(Link *l) {
    if (!l->dev || !l->joy) return;
    const Uint32 now = SDL_GetTicks();
    if (SDL_AtomicGet(&in_front) && (!l->kept || now - l->kept >= 3000)) {   /* no mouse and keyboard of its own for now */
        Uint8 m[64] = { 1, 0x87, 3, 9, 0, 0 };   /* (its settings: one of 3 bytes, number 9, off) */
        SDL_hid_send_feature_report(l->dev, m, sizeof m);
        l->kept = now | 1;
    }
    const unsigned want = (unsigned)SDL_AtomicGet(&l->rumble);
    if (want != l->rumbling || (want && now - l->rumbled >= 40)) {   /* (it stops by itself after 50 ms) */
        const Uint8 m[10] = { 0x80, 0, 0, 0, (Uint8)(want >> 16), (Uint8)(want >> 24), 0, (Uint8)want, (Uint8)(want >> 8), 0 };
        SDL_hid_write(l->dev, m, sizeof m);
        l->rumbling = want; l->rumbled = now;
    }
}

/* ---- finding it ---- */
/* What the system's list of input devices has of it: a number that changes with them, 0 for none. Cheap, no device is opened */
static unsigned mark(unsigned h, const char *name) { for (; *name; name++) h = (h ^ (unsigned char)*name) * 16777619u; return h | 1; }
#ifdef _WIN32
static unsigned listed(void) {
    UINT n = 0;
    if (GetRawInputDeviceList(NULL, &n, sizeof(RAWINPUTDEVICELIST)) || !n) return 0;
    n += 8;
    RAWINPUTDEVICELIST *list = malloc(n * sizeof *list);
    if (!list) return 0;
    n = GetRawInputDeviceList(list, &n, sizeof *list);
    unsigned h = 0;
    for (UINT i = 0; n != (UINT)-1 && i < n; i++) {
        char name[512] = ""; UINT size = sizeof name - 1;
        if ((int)GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICENAME, name, &size) <= 0) continue;
        for (char *c = name; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        const char *pid = strstr(name, "PID");   /* (VID_28DE&PID_1304; over Bluetooth VID&0228DE_PID&1303) */
        if (pid && strstr(name, "28DE") && steam_controller_ids(0x28DE, (unsigned)strtoul(pid + 4, NULL, 16))) h = (h + mark(2166136261u, name)) | 1;   /* (in any order) */
    }
    free(list);
    return h;
}
#else
#ifndef HIDRAW
#define HIDRAW "/sys/class/hidraw"
#endif
static unsigned listed(void) {
    DIR *d = opendir(HIDRAW);
    if (!d) return 0;
    unsigned h = 0;
    for (struct dirent *e; (e = readdir(d)); ) {
        char path[400], line[256]; snprintf(path, sizeof path, HIDRAW "/%s/device/uevent", e->d_name);
        FILE *f = e->d_name[0] == '.' ? NULL : fopen(path, "r");
        if (!f) continue;
        while (fgets(line, sizeof line, f)) {
            unsigned bus, vid, pid;   /* HID_ID=0003:000028DE:00001304 */
            if (sscanf(line, "HID_ID=%x:%x:%x", &bus, &vid, &pid) == 3 && steam_controller_ids(vid, pid)) h = (h + mark(2166136261u, e->d_name)) | 1;
        }
        fclose(f);
    }
    closedir(d);
    return h;
}
#endif
static int look(void) {   /* opens what is there and not open yet; the number it could not open */
    int failed = 0, opened = 0; unsigned pid = 0;
    SDL_LockJoysticks();   /* (SDL's own look for controllers goes through the same code) */
    SDL_hid_device_info *all = SDL_hid_enumerate(0x28DE, 0);
    for (const SDL_hid_device_info *i = all; i; i = i->next) {
        if (!i->path || !steam_controller_ids(i->vendor_id, i->product_id)) continue;
        if (i->product_id >= 0x1304 && (i->interface_number < 2 || i->interface_number > 5)) continue;   /* (a receiver's four places) */
        if (i->usage_page && i->usage_page < 0xFF00) continue;   /* (its mouse and its keyboard; Linux tells no usages) */
        Link *l = NULL; int have = 0;
        for (int k = 0; k < (int)SDL_arraysize(links); k++) {
            if (links[k].dev && !strcmp(links[k].path, i->path)) have = 1;
            else if (!links[k].dev && !l) l = &links[k];
        }
        if (have || !l) continue;
        pid = i->product_id;
        if (!(l->dev = SDL_hid_open_path(i->path, 0))) { failed++; continue; }
        SDL_hid_set_nonblocking(l->dev, 1);
        snprintf(l->path, sizeof l->path, "%s", i->path);
        opened++;
    }
    SDL_hid_free_enumeration(all);
    SDL_UnlockJoysticks();
    if (opened) {
        SDL_AtomicSet(&found, 1); SDL_AtomicSet(&refused, 0);
        fprintf(stderr, "[input] Steam Controller (28de:%04x, %s): read by the game itself (Steam didn't start it); it is there once it is turned on\n", pid,
                pid == 0x1302 ? "by cable" : pid == 0x1303 ? "Bluetooth" : "its wireless receiver");
    } else if (failed && !SDL_AtomicGet(&found) && !SDL_AtomicGet(&refused)) {
        SDL_AtomicSet(&refused, 1);
        fprintf(stderr, "[input] Steam Controller (28de:%04x): the game may not read it (%s)\n", pid,
#ifdef _WIN32
                "another program keeps it to itself"
#else
                "its /dev/hidraw files are the administrator's: Steam's device rules, the steam-devices package, change that"
#endif
                );
    }
    return failed;
}
static void lost(Link *l) {
    fprintf(stderr, "[input] Steam Controller: %s\n", l->joy ? "gone" : "its receiver is gone");
    gone(l);
    SDL_LockJoysticks(); SDL_hid_close(l->dev); SDL_UnlockJoysticks();
    l->dev = NULL; l->path[0] = '\0';
}

/* ---- made-up reports, for tests ---- */
static void key(SDL_Keycode k, int down) {
    SDL_Event e; SDL_zero(e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP; e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.sym = k; e.key.keysym.scancode = SDL_GetScancodeFromKey(k);
    SDL_PushEvent(&e);
}
static void test_reports(const char *script) {
    const char *const way = getenv("PWR_TEST_STEAM_ECHO"); const int echo = way != NULL, early = way && *way == '3';
    SDL_AtomicSet(&there, 1);
    extern double albw_test_clock(double t0);
    const double start = (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency();
    unsigned was = 0; int wx = 0, wy = 0; Uint8 count = 0;
    while (!SDL_AtomicGet(&quitting)) {
        const double t = albw_test_clock(start);
        unsigned b = 0; int x = 0, y = 0;
        for (const char *p = script; p && *p; p = (p = strchr(p, ',')) ? p + 1 : NULL) {   /* the last one whose time has come */
            double at; unsigned nb = 0; int nx = 0, ny = 0;
            if (sscanf(p, "%lf:%x:%d:%d", &at, &nb, &nx, &ny) < 2 || at > t) break;
            b = nb; x = nx; y = ny;
        }
        Uint8 r[54] = { 0x42, count++, (Uint8)b, (Uint8)(b >> 8), (Uint8)(b >> 16), (Uint8)(b >> 24) };
        r[10] = (Uint8)x; r[11] = (Uint8)(x >> 8); r[12] = (Uint8)y; r[13] = (Uint8)(y >> 8);
        if (!early) report(&links[0], r, sizeof r);
        if (b != was || x != wx || y != wy) {
            fprintf(stderr, "native: PWR_TEST_STEAM_PAD at %.1f s: %x, left stick %d %d\n", t, b, x, y);
            if (echo) {
                if (!early) SDL_Delay(5);   /* (Steam's mostly come after) */
                if ((b ^ was) & B_A) key(SDLK_RETURN, (b & B_A) != 0);
                if ((b ^ was) & B_B) key(SDLK_ESCAPE, (b & B_B) != 0);
                if ((x > 9000) != (wx > 9000)) key(SDLK_RIGHT, x > 9000);
                if ((x < -9000) != (wx < -9000)) key(SDLK_LEFT, x < -9000);
                if ((y > 9000) != (wy > 9000)) key(SDLK_UP, y > 9000);
                if ((y < -9000) != (wy < -9000)) key(SDLK_DOWN, y < -9000);
            }
        }
        if (early) { if (b != was || x != wx || y != wy) SDL_Delay(3); report(&links[0], r, sizeof r); }
        was = b; wx = x; wy = y;
        SDL_Delay(4);
    }
}

/* ---- the thread ---- */
static int SDLCALL run(void *unused) {
    (void)unused;
    const char *script = getenv("PWR_TEST_STEAM_PAD");
    if (script) { test_reports(script); return 0; }
    unsigned last = 0; int again = 0; Uint32 next = 0;
    while (!SDL_AtomicGet(&quitting)) {
        const Uint32 now = SDL_GetTicks();
        if (!next || SDL_TICKS_PASSED(now, next)) {
            const unsigned m = listed();
            /* (again a few times when one could not be opened: Linux hands a new device over a moment after it shows) */
            if (m && (m != last || again > 0)) again = look() ? (m != last ? 5 : again - 1) : 0;
            last = m;
            next = (SDL_GetTicks() + 2000) | 1;
        }
        int open = 0, live = 0;
        for (int k = 0; k < (int)SDL_arraysize(links); k++) {
            Link *l = &links[k];
            if (!l->dev) continue;
            open = 1;
            Uint8 b[64]; int n = 0;
            for (int i = 0; i < 32 && (n = SDL_hid_read(l->dev, b, sizeof b)) > 0; i++) report(l, b, n);
            if (n < 0) { lost(l); last = 0; continue; }
            command(l);
            live |= l->joy != NULL;
        }
        SDL_AtomicSet(&there, live);
        SDL_Delay(live ? 2 : open ? 20 : 100);
    }
    for (int k = 0; k < (int)SDL_arraysize(links); k++) {
        Link *l = &links[k];
        if (!l->dev) continue;
        SDL_AtomicSet(&l->rumble, 0); command(l);
        SDL_LockJoysticks(); SDL_hid_close(l->dev); SDL_UnlockJoysticks();
        l->dev = NULL;
    }
    return 0;
}
void steam_controller_start(void) {
    if (thread || (getenv("PWR_TEST_PAD") && !getenv("PWR_TEST_STEAM_PAD"))) return;   /* (a test run reads no real controller) */
    if (steam_pads_through_steam() && !getenv("PWR_TEST_STEAM_PAD")) return;
    SDL_hid_init();   /* (here, before any other thread asks) */
    SDL_AtomicSet(&quitting, 0);
    if (!(thread = SDL_CreateThread(run, "Steam Controller", NULL))) fprintf(stderr, "[input] Steam Controller: no thread: %s\n", SDL_GetError());
}
void steam_controller_stop(void) {
    if (!thread) return;
    SDL_AtomicSet(&quitting, 1);
    SDL_WaitThread(thread, NULL);
    thread = NULL;
    SDL_hid_exit();
    const int k = SDL_AtomicGet(&dropped_keys), c = SDL_AtomicGet(&dropped_clicks);
    if (k || c) fprintf(stderr, "[input] Steam Controller: %d key presses and %d clicks left out: Steam's desktop layout sent them for its buttons\n", k, c);
}
void steam_controller_front(int on) { SDL_AtomicSet(&in_front, on); }

/* 1: the controller is in use. Steam sends its keys and clicks a few ms after the controller's report, but it reads that
   report too, and now and then its key is here first (2026-12-19, the first session with a real one: the button symbols
   turned to the keyboard's for a moment in the file select): with the controller on, a key or click of nobody's waits up
   to 8 ms for the report it may belong to. */
static int in_use_now(void) {
    for (int i = 0; ; i++) {
        const Uint32 used = (Uint32)SDL_AtomicGet(&used_at);
        if (used && SDL_GetTicks() - used < 150) return 1;
        if (i == 8 || !SDL_AtomicGet(&there)) return 0;
        SDL_Delay(1);
    }
}
/* A held stick's or button's keys repeat: what came down here goes on being left out until it comes up. The F keys are in
   no desktop layout: they always count. */
int steam_controller_echo(const SDL_Event *e, int typing) {
    static Uint8 keys[SDL_NUM_SCANCODES]; static unsigned clicks;
    static int off = -1;
    if (off < 0) { const char *t = getenv("PWR_TEST_STEAM_ECHO"); off = t && *t == '2'; }
    if (!thread || off) return 0;
    if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) {
        const SDL_Keycode k = e->key.keysym.sym; const unsigned s = (unsigned)e->key.keysym.scancode;
        if (s >= SDL_NUM_SCANCODES) return 0;
        if (keys[s]) { if (e->type == SDL_KEYUP) keys[s] = 0; return 1; }
        if (e->type == SDL_KEYUP || e->key.repeat || typing || (k >= SDLK_F1 && k <= SDLK_F12) || !in_use_now()) return 0;   /* (typing: perhaps Steam's on-screen keyboard) */
        keys[s] = 1; SDL_AtomicAdd(&dropped_keys, 1);
        return 1;
    }
    if (e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) {
        const unsigned bit = 1u << (e->button.button & 31);
        if (e->type == SDL_MOUSEBUTTONUP) { const int was = (clicks & bit) != 0; clicks &= ~bit; return was; }
        if (!in_use_now()) return 0;
        clicks |= bit; SDL_AtomicAdd(&dropped_clicks, 1);
        return 1;
    }
    return 0;
}
const char *steam_controller_about(void) {
    return SDL_AtomicGet(&refused) ? "a Steam Controller is there, but the game may not read it"
         : SDL_AtomicGet(&found) ? "a Steam Controller's receiver is there, the controller has not sent anything yet (turned off?)" : NULL;
}
#else
void steam_controller_start(void) {}
void steam_controller_stop(void) {}
void steam_controller_front(int on) { (void)on; }
int steam_controller_echo(const SDL_Event *e, int typing) { (void)e; (void)typing; return 0; }
const char *steam_controller_about(void) { return NULL; }
#endif
