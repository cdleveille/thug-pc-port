/**
 * replay.c -- draw captured frames instead of booting. See replay.h.
 */
#include "replay.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gpu/gl_thread.h"
#include "gpu/nv2a_pb_gl.h"
#include "nv2a_pb_capture.h"

/* src/kernel/xbox_memory_layout.h, whose other declarations this has no use
 * for. */
void xbox_Nv2aAckStop(void);

#define REPLAY_SAMPLES 8192

int thug_replay_wanted(void)
{
    const char *e = getenv("THUG_REPLAY");
    return e && *e;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* The file's name without folders or extension. */
static void base_name(const char *path, char *out, size_t n)
{
    const char *s = path, *p;
    char *dot;

    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\')
            s = p + 1;
    snprintf(out, n, "%s", s);
    dot = strrchr(out, '.');
    if (dot)
        *dot = 0;
}

static void replay_pass_quiet(void)
{
    nv2a_pb_replay_pass(NULL);
}

static int replay_one(const char *path, double seconds, const char *dump)
{
    static double ms[REPLAY_SAMPLES];
    char name[256], out[1400];
    uint64_t ns = 0, busy0, busy, waits0, waits;
    double t0, t1, gpu, total, worst = 0.0, ready = 0.0;
    double early[512];
    int i, n = 0, frames, passes = 0;

    if (!nv2a_pb_replay_open(path))
        return 0;
    base_name(path, name, sizeof name);

    /* Warm up: textures, shaders and the render targets' contents (a frame
     * that reads what the one before it drew settles after a pass or two;
     * the magnified text swaps in from its worker thread). What the first
     * passes cost is what a player meets on entering a level. */
    t0 = now_s();
    for (i = 0; i < 40 || (nv2a_pb_gl_shaders_pending() && now_s() - t0 < 30.0); i++) {
        double t;
        nv2a_pb_replay_pass(&ns);
        t = (double)ns / 1e6;
        if (i < 512)
            early[i] = t;
        if (i && t > worst)
            worst = t;
        if (!nv2a_pb_gl_shaders_pending()) {
            if (!ready)
                ready = now_s() - t0;
        } else {
            ready = 0.0;
        }
    }
    fprintf(stderr, "[REPLAY] %s: cold: first pass %.1f ms, slowest after it %.1f ms, shaders"
            " ready after %.2f s; passes 2, 4, 8...:", name, early[0], worst, ready);
    for (n = 1; n < i && n < 512; n = n * 2 + 1)
        fprintf(stderr, " %.1f", early[n]);
    fprintf(stderr, " ms\n");
    n = 0;

    glt_stats(&busy0, &waits0);
    t0 = now_s();
    do {
        frames = nv2a_pb_replay_pass(&ns);
        passes++;
        if (n < REPLAY_SAMPLES && frames > 0)
            ms[n++] = (double)ns / 1e6 / frames;
        t1 = now_s();
    } while (t1 - t0 < seconds || passes < 20);
    glt_stats(&busy, &waits);
    total = passes * (frames > 0 ? frames : 1);

    qsort(ms, (size_t)n, sizeof ms[0], by_value);
    gpu = nv2a_pb_gl_measure_gpu(replay_pass_quiet, 12) / (frames > 0 ? frames : 1);
    fprintf(stderr, "[REPLAY] %s: walk %.3f ms a frame (best %.3f, 90%% under %.3f), GPU"
            " %.3f ms | alone %.0f fps and %.0f fps | %d passes, %.1f fps as run"
            " | GL thread %.3f ms, waited for %.1f times\n",
            name, ms[n / 2], ms[n / 20], ms[n * 9 / 10], gpu, 1000.0 / ms[n / 2],
            gpu > 0.0 ? 1000.0 / gpu : 0.0, passes, passes * frames / (t1 - t0),
            (double)(busy - busy0) / total / 1e6, (double)(waits - waits0) / total);
    if (dump && *dump) {
        snprintf(out, sizeof out, "%s/%s.ppm", dump, name);
        nv2a_pb_gl_dump_next(out);
        nv2a_pb_replay_pass(&ns);
    }
    return 1;
}

int thug_replay_run(void)
{
    const char *list = getenv("THUG_REPLAY"), *e = getenv("THUG_REPLAY_SECONDS");
    double seconds = e && atof(e) > 0.0 ? atof(e) : 3.0;
    char path[1024];
    int ok = 1;

    xbox_Nv2aAckStop();                /* this thread runs the walks */
    while (list && *list) {
        size_t n = strcspn(list, ",");
        if (n && n < sizeof path) {
            memcpy(path, list, n);
            path[n] = 0;
            ok &= replay_one(path, seconds, getenv("THUG_REPLAY_DUMP"));
        }
        list += n;
        if (*list)
            list++;
    }
    return ok ? 0 : 1;
}
