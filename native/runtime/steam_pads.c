/* steam_pads.c: Steam Input's virtual controllers when a launcher stands between Steam and the game (2026-12-14, #18).

   SDL leaves Steam Input's virtual controller (28de:11ff) out unless SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD is
   set, and every controller listed in SDL_GAMECONTROLLER_IGNORE_DEVICES: Steam sets both in the environment of what it
   starts, so the game takes the virtual controller (with the player's Steam layout) and not the real one behind it as
   well. #18 (Linux, a 2026 Steam Controller, started by RecompLauncher from Steam) found no controller at all, while the
   same AppImage started by Steam itself on the Steam Deck opens the virtual "Steam Deck Controller": the settings did not
   reach the game through the launcher. SDL 2.32 does not know that controller model itself, so Steam's virtual one is its
   only way in.

   Started through Steam (Steam's own variables are there) without them, the game sets them itself: the virtual
   controllers allowed, and the real ones behind them, from Steam's file naming them (SteamVirtualGamepadInfo, as SDL reads
   it: "[slot N]", then VID= and PID=), left out so that no controller comes twice. Without that file the real ones are
   not known, and a controller Steam handles that SDL can read as well would come twice: the log says so then. */
#include "steam_pads.h"
#include "steam_controller.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#endif

#define ALLOW "SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD"
#define IGNORE "SDL_GAMECONTROLLER_IGNORE_DEVICES"
#define EXCEPT "SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"

int steam_pads_through_steam(void) {   /* (as log.c tells it) */
    static const char *const vars[] = { "SteamGameId", "SteamOverlayGameId", "SteamClientLaunch", "SteamAppId", "SteamEnv" };
    for (size_t i = 0; i < sizeof vars / sizeof *vars; i++) if (getenv(vars[i])) return 1;
    return 0;
}
static int env_has(const char *k) { const char *v = getenv(k); return v && *v; }
static void env_set(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v);
#else
    setenv(k, v, 1);
#endif
}
static int allowed(void) { const char *v = getenv(ALLOW); return v && *v && strcmp(v, "0"); }

/* a controller in one of SDL's lists ("0x28de/0x1302,0x045e/0x0b12") */
static int in_list(const char *list, unsigned vid, unsigned pid) {
    for (const char *p = list; p && *p; ) {
        unsigned v, q;
        if (sscanf(p, "%x/%x", &v, &q) == 2 && v == vid && q == pid) return 1;
        if ((p = strchr(p, ','))) p++;
    }
    return 0;
}
static int list_count(const char *list) {
    int n = 0;
    for (const char *p = list; p && *p; ) { n++; if ((p = strchr(p, ','))) p++; }
    return n;
}

/* the real controllers behind Steam's virtual ones, from Steam's file of them, as SDL's list; the number of its slots, or
   -1 without the file */
static int steam_file_ids(char *ids, size_t n) {
    ids[0] = '\0';
    const char *path = getenv("SteamVirtualGamepadInfo");
    if (!path || !*path) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256]; int slots = 0, in_slot = 0; unsigned vid = 0, pid = 0;
    for (int more = 1; more; ) {
        more = fgets(line, sizeof line, f) != NULL;
        int slot;
        if (!more || sscanf(line, "[slot %d]", &slot) == 1) {
            if (in_slot && vid && !(vid == 0x28DE && pid == 0x11FF)) {   /* (the slot's real controller) */
                char one[24]; snprintf(one, sizeof one, "0x%04x/0x%04x", vid, pid);
                if (!strstr(ids, one) && strlen(ids) + strlen(one) + 2 < n) { if (*ids) strcat(ids, ","); strcat(ids, one); }
            }
            if (more) { in_slot = 1; slots++; vid = pid = 0; }
        } else if (!strncmp(line, "VID=", 4)) vid = (unsigned)strtoul(line + 4, NULL, 0);
        else if (!strncmp(line, "PID=", 4)) pid = (unsigned)strtoul(line + 4, NULL, 0);
    }
    fclose(f);
    return slots;
}

void steam_pads_prepare(void) {
#ifndef __ANDROID__
    if (!steam_pads_through_steam()) return;
    const int had_allow = env_has(ALLOW), had_list = env_has(IGNORE) || env_has(EXCEPT);
    char ids[512]; const int slots = steam_file_ids(ids, sizeof ids);
    int list_added = 0;
    if (!had_allow) env_set(ALLOW, "1");
    if (!had_allow && !had_list && *ids) { env_set(IGNORE, ids); list_added = 1; }
    const char *list = env_has(EXCEPT) ? getenv(EXCEPT) : getenv(IGNORE);
    char shown[160]; snprintf(shown, sizeof shown, "%s", list ? list : "");
    if (list && strlen(list) >= sizeof shown) strcpy(shown + sizeof shown - 4, "...");
    char file[48]; if (slots < 0) snprintf(file, sizeof file, "none"); else snprintf(file, sizeof file, "%d slot%s", slots, slots == 1 ? "" : "s");
    fprintf(stderr, "[input] Steam's controller settings: its virtual controllers %s; %s %d (%s)%s; its file naming them: %s\n",
            !had_allow ? "allowed by the game (Steam's settings for the controllers did not reach it: a launcher in between?)"
                       : allowed() ? "allowed by Steam" : "left out (Steam's setting says 0)",
            env_has(EXCEPT) ? "the only real controllers to use:" : "real controllers left to them:",
            list_count(list), *shown ? shown : "none named", list_added ? ", the game's list, from Steam's file" : "", file);
    if (!had_allow && !had_list && !*ids)
        fprintf(stderr, "[input] Steam: the real controllers behind its virtual ones are not known (no list, no file naming them): one that "
                        "Steam handles and the game can read as well would come twice\n");
#endif
}

#if defined(__linux__) && !defined(__ANDROID__)
/* a device's buttons (the kernel's "B: KEY=" words, highest first, a long each) include a joystick's or gamepad's
   (BTN_JOYSTICK 0x120 to BTN_THUMBR 0x13e) */
static int has_pad_buttons(const char *key) {
    unsigned long long w[48]; int n = 0; const char *p = key;
    while (n < 48) {
        char *end; while (*p == ' ') p++;
        if (!*p || *p == '\n') break;
        w[n++] = strtoull(p, &end, 16);
        if (end == p) break;
        p = end;
    }
    const int lbits = (int)(sizeof(long) * 8);
    for (int b = 0x120; b < 0x140; b++) {
        const int wi = b / lbits, off = b % lbits;
        if (wi < n && (w[n - 1 - wi] >> off & 1)) return 1;
    }
    return 0;
}
static void device_note(unsigned vid, unsigned pid, const char *name, const char *handlers, const char *key, int *shown) {
    const int pad = has_pad_buttons(key) || strstr(handlers, "js"), valve = vid == 0x28DE;
    if (!pad && !valve) return;
    if (++*shown > 12) { if (*shown == 13) fprintf(stderr, "[input]   (more not listed)\n"); return; }
    char ev[32] = "";
    const char *e = strstr(handlers, "event");
    if (e) sscanf(e, "%31[a-z0-9]", ev);
    char path[64]; snprintf(path, sizeof path, "/dev/input/%s", ev);
    const int readable = *ev && access(path, R_OK) == 0;
    const char *ig = getenv(IGNORE), *ex = getenv(EXCEPT);
    const char *why =
        vid == 0x28DE && pid == 0x11FF ? (allowed() ? "Steam Input's virtual controller, allowed, yet not taken"
                                                    : "Steam Input's virtual controller: left out, Steam sends nothing through it to a game it didn't start")
        : steam_controller_ids(vid, pid) && !steam_pads_through_steam() ? "a Steam Controller, a mouse and keyboard to the system: the game goes by its own reports instead (above)"
        : !pad ? "a Valve device that is no controller to the system (a Steam Controller is a mouse and keyboard until Steam Input "
                 "gives the game its virtual controller)"
        : ex && *ex && !in_list(ex, vid, pid) ? "left out: not on Steam's list of controllers to use"
        : !(ex && *ex) && ig && in_list(ig, vid, pid) ? "left out: Steam handles it, its buttons come through Steam's virtual controller"
        : !readable ? "the game may not read it (its device file isn't readable: the user needs access to input devices)"
        : "readable, yet not taken as a controller";
    fprintf(stderr, "[input]   %s (%04x:%04x, %s): %s\n", *name ? name : "?", vid, pid, *ev ? ev : "no event device", why);
}
#endif

void steam_pads_none(void) {
    fprintf(stderr, "[input] no controller found in the first seconds (the keyboard and mouse work; a controller connected later is "
                    "taken when it comes)%s\n", steam_pads_through_steam() ? "" : "; not started through Steam");
    if (steam_controller_about()) fprintf(stderr, "[input] %s\n", steam_controller_about());
#if defined(__linux__) && !defined(__ANDROID__)
    FILE *f = fopen("/proc/bus/input/devices", "r");
    if (!f) { fprintf(stderr, "[input] the system's input devices could not be read (/proc/bus/input/devices)\n"); return; }
    fprintf(stderr, "[input] the system's controllers (and Valve devices), as the kernel lists them:\n");
    char line[1024], name[128] = "", handlers[256] = "", key[1024] = "";
    unsigned vid = 0, pid = 0; int shown = 0, any = 0;
    for (int more = 1; more; ) {
        more = fgets(line, sizeof line, f) != NULL;
        if (!more || line[0] == '\n') {   /* (a blank line ends a device) */
            if (any) device_note(vid, pid, name, handlers, key, &shown);
            vid = pid = 0; name[0] = handlers[0] = key[0] = '\0'; any = 0;
            continue;
        }
        line[strcspn(line, "\n")] = '\0';
        any = 1;
        if (!strncmp(line, "I: ", 3)) {
            const char *v = strstr(line, "Vendor="), *p = strstr(line, "Product=");
            if (v) vid = (unsigned)strtoul(v + 7, NULL, 16);
            if (p) pid = (unsigned)strtoul(p + 8, NULL, 16);
        } else if (!strncmp(line, "N: Name=\"", 9)) {
            snprintf(name, sizeof name, "%.127s", line + 9);
            char *q = strrchr(name, '"'); if (q) *q = '\0';
        } else if (!strncmp(line, "H: Handlers=", 12)) snprintf(handlers, sizeof handlers, "%.255s", line + 12);
        else if (!strncmp(line, "B: KEY=", 7)) snprintf(key, sizeof key, "%.1016s", line + 7);
    }
    fclose(f);
    if (!shown) fprintf(stderr, "[input]   none: no controller is connected as one (without Steam Input a Steam Controller is a mouse "
                                "and keyboard)\n");
#endif
}
