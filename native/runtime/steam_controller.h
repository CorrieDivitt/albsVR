/* steam_controller.c: the 2026 Steam Controller read by the game itself, when Steam didn't start it (#18). */
#pragma once
#include <SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

void steam_controller_start(void);   /* after SDL_Init: nothing to do when Steam started the game */
void steam_controller_stop(void);    /* before SDL_Quit */
void steam_controller_front(int on); /* the game's window has the keyboard (each frame) */

/* 1: this key or click is Steam's copy of what the controller did (its desktop layout), not for the game. typing: a text
   field has the keyboard */
int steam_controller_echo(const SDL_Event *e, int typing);

/* For the log, when the game has no controller: what came of this one, or NULL without one */
const char *steam_controller_about(void);

/* Whether these are the controller's ids (by cable, Bluetooth, or its receivers') */
int steam_controller_ids(unsigned vid, unsigned pid);

#ifdef __cplusplus
}
#endif
