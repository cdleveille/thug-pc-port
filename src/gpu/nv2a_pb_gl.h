/**
 * nv2a_pb_gl.h -- an OpenGL render back end for the pushbuffer executor.
 *
 * The executor (src/kernel/nv2a_pb_exec.c) decodes a title's NV2A methods and,
 * by default, rasterises them on the CPU into guest memory. With a back end
 * registered it hands the work over already transformed: surface state and
 * clears, triangle lists in surface pixels with per-vertex colour and
 * texel-space UVs, the texture the batch samples, and blend/depth/stencil/cull
 * state in the NV2A's own enum values (see nv2a_backend.h).
 *
 * This back end draws that on the GPU, register combiners included (in GLSL),
 * at an internal resolution, and presents the flipped surface to its own
 * window. [thug] It no longer writes frames back into guest memory unless
 * something asks (see THUG_GL_READBACK below).
 *
 * Switches (read once, at nv2a_pb_gl_init):
 *   RECOMP_PB_GL=0              keep the CPU rasteriser; without it (or with
 *                               it unset) this back end draws
 *   RECOMP_PB_GL_ZSCALE=<n>     depth divisor (default 2^24 for Z24S8, 2^16
 *                               for Z16): the title's z is compared in its own
 *                               units, so one fixed scale keeps every draw's
 *                               depth in the same units, which is what the
 *                               back-end contract asks for
 *   RECOMP_PB_GL_TEXREFRESH=<n> re-upload a texture every n frames (0: once,
 *                               on first use -- the default, and right for
 *                               every static texture)
 *   RECOMP_PB_GL_VERBOSE=1      log the device, targets and texture traffic
 *
 * Call nv2a_pb_gl_init() from the host's main thread before the guest starts:
 * SDL video and the GL context are created there, and the executor's poll
 * thread merely makes the context current when it first draws.
 */
#ifndef XBOXRECOMP_NV2A_PB_GL_H
#define XBOXRECOMP_NV2A_PB_GL_H

/* Create the device and register the back end. Returns 1 if the back end is
 * now drawing, 0 if it is disabled or unavailable (the CPU rasteriser then
 * carries on as before). Safe to call on a host without a display. */
int nv2a_pb_gl_init(void);

/* [thug] With THUG_GL_THREAD=0 (no GL thread of our own, gl_thread.h), ask the
 * driver for its own: Mesa's glthread, NVIDIA's threaded optimisations on X11.
 * Linux only: on Windows the driver's control panel owns that setting. Settings
 * already in the environment win. Called at start-up, before anything can load
 * the driver, and again once SDL video has picked its driver and before its
 * first window, which is when NVIDIA's can be decided. */
void nv2a_pb_gl_driver_thread(void);

/* [thug] Direct presentation (Linux and Windows). The back end draws every surface at an
 * internal resolution and blits the flipped one straight to its own window;
 * nothing goes back to guest memory unless asked.
 *
 * Switches, also read at nv2a_pb_gl_init:
 *   THUG_RES_SCALE=<x>      internal resolution as a multiple of 640x480
 *                           (the settings' default is 2.25, 1080 lines; 0 or
 *                           unset: desktop height / 480, 1 when headless)
 *   THUG_VSYNC=0            swap without waiting for the display
 *   THUG_FULLSCREEN=1       start in borderless fullscreen (F11 toggles)
 *   THUG_GL_DUMP=<dir>      write the presented frame as PPM every
 *   THUG_GL_DUMP_EVERY=<n>  n flips (default 60)
 *   THUG_BRIGHTNESS=<b>     gamma on the presented frame, 0.5 to 2 (1:
 *                           as rendered; above 1 lifts the midtones)
 *   THUG_MSAA=2|4|8         multisample every surface (the settings' default
 *                           is 4; off when unset); with
 *                           GL_ARB_sample_shading, alpha-tested edges are
 *                           smoothed too (THUG_GL_NO_A2C=1 turns that off)
 *   THUG_GL_READBACK=1      also write each frame into the title's surface
 *                           (on by itself with RECOMP_FB_DUMP,
 *                           RECOMP_FB_DUMP_FLIPS or RECOMP_FB_WINDOW)
 *   RECOMP_HEADLESS=1       keep the window hidden: draw, never present */

/* The visible window (an SDL_Window *), or NULL when headless or not up. */
void *nv2a_pb_gl_window(void);

/* Main thread: the window's drawable size may have changed. */
void nv2a_pb_gl_drawable_changed(void);

/* Flips so far, and the size the presented frame was rendered at. */
#include <stdint.h>
void nv2a_pb_gl_stats(uint64_t *flips, uint32_t *w, uint32_t *h);

/* [thug] Runtime settings, callable from any thread; the executor's thread
 * applies them at the next flip. */
void  nv2a_pb_gl_set_scale(float scale);   /* internal scale; 0 = native */
float nv2a_pb_gl_scale(void);              /* the scale in effect */
float nv2a_pb_gl_native_scale(void);       /* the picture filling the monitor / 480 */
void  nv2a_pb_gl_set_display(int w, int h); /* the monitor's pixels: what native means */
float nv2a_pb_gl_aspect(void);             /* presented aspect (4:3, 16:10, 16:9) */
/* A new aspect, applied at the next flip: every surface is rebuilt at the
 * new width, as for a resolution change. Any thread. */
void  nv2a_pb_gl_set_aspect(float aspect);
void  nv2a_pb_gl_set_vsync(int on);
int   nv2a_pb_gl_vsync(void);
void  nv2a_pb_gl_set_fps_limit(int fps);   /* 0 = off */
int   nv2a_pb_gl_fps_limit(void);
void  nv2a_pb_gl_set_aniso(int n);         /* 1 = off */
int   nv2a_pb_gl_aniso(void);
int   nv2a_pb_gl_aniso_max(void);
void  nv2a_pb_gl_set_brightness(float b);  /* gamma on the presented frame:
                                              1 = as rendered, 0.5..2 */
float nv2a_pb_gl_brightness(void);
void  nv2a_pb_gl_set_msaa(int samples);    /* 1 (off), 2, 4 or 8 */
int   nv2a_pb_gl_msaa(void);
int   nv2a_pb_gl_msaa_max(void);           /* what the driver allows, up to 8 */
/* [thug] Smooth text and icons: the game's text, icon and logo textures
 * magnified with xBR (src/gpu/xbr.c) instead of plain bilinear filtering.
 * THUG_UI_UPSCALE=0 starts with it off. Renderer thread (the overlay). */
void  nv2a_pb_gl_set_ui_upscale(int on);
int   nv2a_pb_gl_ui_upscale(void);

/* [thug] Glitch capture (F10): the next two frames' draws to the log and
 * their render targets as PPM under <state dir>/captures/<time>/. */
void  nv2a_pb_gl_request_capture(void);
/* [thug] Shift+F10: every presented frame for the next two seconds, as PPM. */
void  nv2a_pb_gl_request_recording(void);

/* Called on the executor's thread after each frame is blitted to the window
 * and before the swap, with the default framebuffer bound and its size. */
void  nv2a_pb_gl_set_overlay(void (*fn)(int dw, int dh));

/* [thug] For replays (src/host/replay.h), on the executor's thread. Write the
 * next frame presented to `path` as PPM, at the internal resolution. */
void  nv2a_pb_gl_dump_next(const char *path);
/* The GPU's own milliseconds for one call of pass() (a frame), the median of
 * n: a filler job queued first keeps the GPU busy while the CPU submits, so no
 * idle time is counted, as it is in THUG_GL_STATS' figure whenever the CPU is
 * the slower of the two. */
double nv2a_pb_gl_measure_gpu(void (*pass)(void), int n);

/* Programs waiting to be compiled (gl_programs.h); batches that want one are
 * drawn another way meanwhile. */
unsigned nv2a_pb_gl_shaders_pending(void);

typedef struct {
    float    fps, frame_ms;                /* over the last half second */
    uint32_t draws, tris;                  /* last frame */
    uint32_t out_w, out_h;                 /* output resolution */
    float    scale;
    float    hist[240];                    /* flip intervals in ms, oldest first */
    int      hist_n;
} Nv2aGlFrameInfo;
void  nv2a_pb_gl_frame_info(Nv2aGlFrameInfo *out);

#endif /* XBOXRECOMP_NV2A_PB_GL_H */
