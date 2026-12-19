/* steam_pads.c: Steam Input's virtual controllers when a launcher stands between Steam and the game, and the log's account
   of the controllers when the game finds none. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Before SDL_Init: Steam's controller settings as they reached the game, for the log, and filled in when started through
   Steam without them. */
void steam_pads_prepare(void);

/* Started through Steam (Steam's own variables are there). */
int steam_pads_through_steam(void);

/* No controller was found in the first seconds: says so, and on Linux which controllers the system has and why SDL may
   have left each out. */
void steam_pads_none(void);

#ifdef __cplusplus
}
#endif
