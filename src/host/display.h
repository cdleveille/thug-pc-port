/**
 * display.h -- the monitor the game is on: its real size in pixels, for the
 * native resolution and the automatic aspect ratio. Main thread, SDL video up.
 */
#ifndef THUG_DISPLAY_H
#define THUG_DISPLAY_H

/* The size of an SDL display in real pixels; 0 when it is not known. */
int  thug_display_pixels(int index, int *w, int *h);

/* The display the window will open on: the one that holds its saved position,
 * where the desktop allows one, else SDL's first (the primary). */
int  thug_display_start(void);

/* Before the renderer and before the game reads the dashboard's widescreen
 * flag: starts SDL video and settles an automatic aspect ratio. Nothing when
 * headless. */
void thug_display_detect_aspect(void);

/* The window (an SDL_Window) may have moved to another monitor: the native
 * resolution and an automatic aspect follow it. Cheap when it has not. */
void thug_display_follow(void *window);

#endif /* THUG_DISPLAY_H */
