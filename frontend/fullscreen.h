/* Adapted from Neo Geo Launcher (MIT, Copyright (c) 2026 Neo Geo Launcher contributors; see
 * frontend/THIRD_PARTY.md). */
#ifndef NBBM_FULLSCREEN_H
#define NBBM_FULLSCREEN_H

struct SDL_Window;

/* Returns a menu message if fullscreen failed or fell back to borderless. */
const char *set_window_fullscreen(SDL_Window *window, bool enabled, bool exclusive);

#endif
