/**
 * display.c -- the monitor the game is on. See display.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "display.h"
#include "window_icon.h"
#include "../gpu/nv2a_pb_gl.h"
#include "../ui/settings.h"

static int s_boot_wide = -1;    /* the layout the game started with */

int thug_display_pixels(int index, int *w, int *h)
{
    const char *driver = SDL_GetCurrentVideoDriver();
    SDL_DisplayMode m;

    /* On a scaled Wayland desktop SDL2's desktop mode is the scaled size (a 4K
     * monitor at 175% is 2194x1234); the mode list, largest first, starts with
     * the real one. Elsewhere the desktop mode is in pixels, and the list may
     * offer more than the desktop is set to. */
    if (driver && !strcmp(driver, "wayland") && SDL_GetNumDisplayModes(index) > 0) {
        if (SDL_GetDisplayMode(index, 0, &m) != 0)
            return 0;
    } else if (SDL_GetDesktopDisplayMode(index, &m) != 0) {
        return 0;
    }
    if (m.w <= 0 || m.h <= 0)
        return 0;
    *w = m.w;
    *h = m.h;
    return 1;
}

int thug_display_start(void)
{
    const int x = g_thug_settings.window_x, y = g_thug_settings.window_y;
    int i, n = SDL_GetNumVideoDisplays();

    if (x != THUG_WINDOW_POS_UNSET && y != THUG_WINDOW_POS_UNSET) {
        SDL_Point mid;

        mid.x = x + g_thug_settings.window_w / 2;
        mid.y = y + g_thug_settings.window_h / 2;
        for (i = 0; i < n; i++) {
            SDL_Rect b;
            if (SDL_GetDisplayBounds(i, &b) == 0 && SDL_PointInRect(&mid, &b))
                return i;
        }
    }
    return 0;
}

void thug_display_detect_aspect(void)
{
    const char *e = getenv("RECOMP_HEADLESS");
    int w, h;

    if (!(e && *e && *e != '0')) {
        /* As the renderer does it, which finds SDL video already up. */
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        thug_window_hints();
        if (SDL_WasInit(SDL_INIT_VIDEO) || SDL_InitSubSystem(SDL_INIT_VIDEO) == 0) {
            nv2a_pb_gl_driver_thread();
            if (thug_display_pixels(thug_display_start(), &w, &h)) {
                thug_settings_set_display_aspect(thug_aspect_for_display(w, h));
                fprintf(stderr, "[thug] monitor %dx%d; aspect ratio %s%s\n", w, h,
                        thug_aspect_name(g_thug_settings.aspect),
                        g_thug_settings.aspect_auto ? " (auto)" : "");
            }
        }
    }
    s_boot_wide = thug_aspect_is_wide(g_thug_settings.aspect);
}

void thug_display_follow(void *window)
{
    static int last_w, last_h;
    int index = SDL_GetWindowDisplayIndex((SDL_Window *)window), w, h;
    float a;

    if (index < 0 || !thug_display_pixels(index, &w, &h) || (w == last_w && h == last_h))
        return;
    last_w = w;
    last_h = h;
    /* Between 4:3 and a wide shape the game needs a restart for its menus and
     * HUD, so a window dragged across keeps the shape it has. */
    a = thug_aspect_for_display(w, h);
    if (thug_aspect_is_wide(a) == s_boot_wide) {
        thug_settings_set_display_aspect(a);
        if (g_thug_settings.aspect_auto)
            nv2a_pb_gl_set_aspect(a);
    }
    nv2a_pb_gl_set_display(w, h);
}
