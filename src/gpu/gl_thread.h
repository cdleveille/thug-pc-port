/**
 * gl_thread.h -- the renderer's GL calls on a thread of their own.
 *
 * The executor's thread decodes the pushbuffer, works out what to draw and
 * fills the vertex ring, and the game waits for it, so its time is the
 * frame's. About a third of that was spent inside the driver. With the GL
 * thread, a call that only passes numbers goes into a queue, which takes a few
 * nanoseconds, and the GL thread makes it while the executor goes on. A call
 * that returns something or is given memory (a query, a texture upload) waits
 * for its turn. GL sees the same calls in the same order from one thread, so
 * the picture is the same.
 *
 * It works behind glad's function pointers: glt_start() points the ones the
 * renderer uses at functions that queue or wait, or, on the GL thread itself,
 * make the call at once. The renderer's code stays as it is. A GL function it
 * starts to use has to be listed in gl_thread.c; tests/gl_thread_list.py fails
 * when one is not.
 *
 * NVIDIA's and Mesa's drivers offer a thread like it. NVIDIA's works on X11
 * only, and only as long as no call makes it stop and wait; this one is the
 * same on X11, Wayland and Windows, and a driver's on top of it gains nothing.
 * THUG_GL_THREAD=0 goes without it (A/B).
 *
 * One thread queues: the one that called glt_start().
 */
#ifndef THUG_GL_THREAD_H
#define THUG_GL_THREAD_H

#include <stdint.h>

/* Whether there is to be a thread: unless THUG_GL_THREAD=0. */
int glt_wanted(void);

/* Start the thread. take() runs on it first and makes the context current
 * there, so it must not be current anywhere else. 0 if there is to be no
 * thread or take() returns 0: GL calls are then direct, as they were. */
int glt_start(int (*take)(void));

/* Run fn(arg) on the GL thread, after everything queued so far, and wait for
 * it to return: for work that asks GL things or makes many calls that would
 * wait. Without the thread, a plain call. */
void glt_run(void (*fn)(void *), void *arg);

/* The same without waiting: fn runs next to whatever this side does until its
 * next wait. Without the thread, a plain call. */
void glt_post(void (*fn)(void *), void *arg);

/* Totals since the start: the time the GL thread spent in all of this but
 * glt_run's functions, and how often this side waited for it. From this side,
 * or inside a glt_run function; 0 without the thread. */
void glt_stats(uint64_t *busy_ns, uint64_t *waits);

#endif
