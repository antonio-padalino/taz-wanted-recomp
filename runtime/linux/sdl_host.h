/* Linux build: shared by the SDL-based host layers (user32_host.c, input_sdl.c, dsound_sdl.c). */
#pragma once
#include <SDL2/SDL.h>

void sdl_host_init(void);                       /* SDL video, events, game controllers (once) */
void sdl_host_set_icon(SDL_Window *w);          /* local/icon.bmp or assets/taz_icon.bmp, if present */
void input_sdl_event(const SDL_Event *e);       /* every event pumped by PeekMessageA */
int sdl_to_dik(SDL_Scancode sc);                /* DirectInput scan code (0 = none) */
