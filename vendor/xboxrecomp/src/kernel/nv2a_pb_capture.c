/*
 * Frame capture and replay for the pushbuffer executor. See nv2a_pb_capture.h.
 *
 * File, little-endian dwords:
 *   "NV2APBC1", contiguous high-water mark, state pairs, walks, frames, pages
 *   state:  { method, parameter } x state pairs
 *   memory: { page index, 4096 bytes } x pages (pages left out are zero)
 *   walks:  { from, put, pages } then { page index, 4096 bytes } x pages, each
 */
#include "nv2a_pb_capture.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WINDOW_VA    0x80000000u
#define WINDOW_BYTES (64u * 1024u * 1024u)
#define PAGE         4096u
#define PAGES        (WINDOW_BYTES / PAGE)

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern uint32_t  xbox_ContiguousAllocatedBytes(void);
extern void      xbox_ContiguousSetHighWater(uint32_t bytes);
extern uint32_t  nv2a_pb_exec_flips(void);
extern void      nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern void      nv2a_pb_exec_emit_state(int (*seen)(uint32_t subch, uint32_t method),
                                         void (*emit)(uint32_t method, uint32_t param));
extern int       nv2a_pb_scan_seen(uint32_t subch, uint32_t method);
extern void      nv2a_pb_scan_set_walk_hook(void (*fn)(int begin, uint32_t from_phys,
                                                       uint32_t put_phys));
extern uint32_t  nv2a_pb_scan_to_put(uint32_t from_phys, uint32_t put_phys);

static const char k_magic[8] = { 'N', 'V', '2', 'A', 'P', 'B', 'C', '1' };

static uint8_t *window(void)
{
    return (uint8_t *)xbox_GetMemoryOffset() + WINDOW_VA;
}

/* A growing buffer of bytes. */
typedef struct { uint8_t *p; size_t n, cap; } Buf;

static int put_bytes(Buf *b, const void *src, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1u << 20;
        uint8_t *g;
        while (cap < b->n + n)
            cap *= 2;
        g = (uint8_t *)realloc(b->p, cap);
        if (!g)
            return 0;
        b->p = g;
        b->cap = cap;
    }
    memcpy(b->p + b->n, src, n);
    b->n += n;
    return 1;
}

static int put_u32(Buf *b, uint32_t v) { return put_bytes(b, &v, 4); }

/* ---- capture ------------------------------------------------------------ */

static struct {
    int      on;                 /* 0 off, 1 waiting, 2 capturing */
    char     dir[1024];
    int      frames;             /* frames per capture */
    int      left;               /* frames still to come in this one */
    uint32_t flips;              /* the executor's count at the last walk */
    uint32_t first_flip, high, walks, state_pairs, pages;
    uint8_t *shadow;             /* the window as the capture last saw it */
    Buf      state, mem, stream;
    int      failed;
} s_cap;

static void cap_emit(uint32_t method, uint32_t param)
{
    if (!put_u32(&s_cap.state, method) || !put_u32(&s_cap.state, param))
        s_cap.failed = 1;
    s_cap.state_pairs++;
}

/* A frame has just ended and the next is wanted: its state and memory. */
static void cap_start(uint32_t flips)
{
    static const uint8_t zero[PAGE];
    const uint8_t *mem = window();
    uint32_t i;

    if (!s_cap.shadow)
        s_cap.shadow = (uint8_t *)malloc(WINDOW_BYTES);
    if (!s_cap.shadow)
        return;
    memcpy(s_cap.shadow, mem, WINDOW_BYTES);
    s_cap.state.n = s_cap.mem.n = s_cap.stream.n = 0;
    s_cap.state_pairs = s_cap.walks = s_cap.pages = 0;
    s_cap.failed = 0;
    s_cap.left = s_cap.frames;
    s_cap.first_flip = flips;
    s_cap.high = xbox_ContiguousAllocatedBytes();
    nv2a_pb_exec_emit_state(nv2a_pb_scan_seen, cap_emit);
    for (i = 0; i < PAGES; i++) {
        const uint8_t *pg = s_cap.shadow + (size_t)i * PAGE;
        if (!memcmp(pg, zero, PAGE))
            continue;
        if (!put_u32(&s_cap.mem, i) || !put_bytes(&s_cap.mem, pg, PAGE))
            s_cap.failed = 1;
        s_cap.pages++;
    }
    s_cap.on = 2;
}

static void cap_write(void)
{
    char path[1100];
    uint32_t head[5];
    FILE *f;
    int ok;

    snprintf(path, sizeof path, "%s/frame_%06u.pbc", s_cap.dir, s_cap.first_flip);
    f = s_cap.failed ? NULL : fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "[PBCAP] cannot write %s\n", path);
        return;
    }
    head[0] = s_cap.high;
    head[1] = s_cap.state_pairs;
    head[2] = s_cap.walks;
    head[3] = (uint32_t)s_cap.frames;
    head[4] = s_cap.pages;
    ok = fwrite(k_magic, 1, sizeof k_magic, f) == sizeof k_magic
      && fwrite(head, 1, sizeof head, f) == sizeof head
      && fwrite(s_cap.state.p, 1, s_cap.state.n, f) == s_cap.state.n
      && fwrite(s_cap.mem.p, 1, s_cap.mem.n, f) == s_cap.mem.n
      && fwrite(s_cap.stream.p, 1, s_cap.stream.n, f) == s_cap.stream.n;
    ok = fclose(f) == 0 && ok;
    fprintf(stderr, "[PBCAP] %s %s: %d frame(s) from flip %u, %u walks, %u state"
            " words, %.1f MB\n", ok ? "wrote" : "FAILED writing", path, s_cap.frames,
            s_cap.first_flip, s_cap.walks, s_cap.state_pairs,
            (double)(s_cap.mem.n + s_cap.stream.n) / 1e6);
}

static void cap_walk_begin(uint32_t from_phys, uint32_t put_phys)
{
    const uint8_t *mem = window();
    size_t count_at;
    uint32_t i, n = 0;

    if (s_cap.on != 2)
        return;
    if (!put_u32(&s_cap.stream, from_phys) || !put_u32(&s_cap.stream, put_phys))
        s_cap.failed = 1;
    count_at = s_cap.stream.n;
    if (!put_u32(&s_cap.stream, 0))
        s_cap.failed = 1;
    for (i = 0; i < PAGES; i++) {
        uint8_t *was = s_cap.shadow + (size_t)i * PAGE;
        const uint8_t *now = mem + (size_t)i * PAGE;
        if (!memcmp(was, now, PAGE))
            continue;
        memcpy(was, now, PAGE);
        if (!put_u32(&s_cap.stream, i) || !put_bytes(&s_cap.stream, was, PAGE))
            s_cap.failed = 1;
        n++;
    }
    if (!s_cap.failed)
        memcpy(s_cap.stream.p + count_at, &n, 4);
    s_cap.walks++;
}

static void cap_walk_end(void)
{
    char go[1100];
    uint32_t flips = nv2a_pb_exec_flips();
    FILE *f;

    if (flips == s_cap.flips)
        return;
    if (s_cap.on == 2) {
        s_cap.left -= (int)(flips - s_cap.flips);
        if (s_cap.left <= 0) {
            cap_write();
            s_cap.on = 1;
        }
    }
    s_cap.flips = flips;
    if (s_cap.on == 1) {
        snprintf(go, sizeof go, "%s/go", s_cap.dir);
        f = fopen(go, "rb");
        if (f) {
            fclose(f);
            remove(go);
            cap_start(flips);
        }
    }
}

static void cap_walk(int begin, uint32_t from_phys, uint32_t put_phys)
{
    if (begin)
        cap_walk_begin(from_phys, put_phys);
    else
        cap_walk_end();
}

void nv2a_pb_capture_init(void)
{
    const char *e = getenv("RECOMP_PB_CAPTURE"), *n;

    if (!e || !*e)
        return;
    snprintf(s_cap.dir, sizeof s_cap.dir, "%s", e);
    n = getenv("RECOMP_PB_CAPTURE_FRAMES");
    s_cap.frames = n && atoi(n) > 0 ? atoi(n) : 1;
    s_cap.on = 1;
    nv2a_pb_scan_set_walk_hook(cap_walk);
    fprintf(stderr, "[PBCAP] captures into %s when %s/go appears\n", s_cap.dir, s_cap.dir);
}

/* ---- replay ------------------------------------------------------------- */

static struct {
    uint8_t *file;
    size_t   bytes;
    uint32_t state_pairs, walks, frames;
    const uint8_t *state, *stream;
    uint32_t *dirty;             /* pages any walk changes */
    uint32_t  dirty_n;
    uint8_t  *start;             /* those pages as the capture starts */
} s_rep;

static uint32_t get_u32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

int nv2a_pb_replay_open(const char *path)
{
    uint8_t *mem = window(), *seen = NULL;
    const uint8_t *p, *end;
    uint32_t high, pages, i, k;
    FILE *f = fopen(path, "rb");
    long size;

    if (!f) {
        fprintf(stderr, "[REPLAY] cannot open %s\n", path);
        return 0;
    }
    free(s_rep.file);                          /* the capture before this one */
    free(s_rep.dirty);
    free(s_rep.start);
    memset(&s_rep, 0, sizeof s_rep);
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    s_rep.file = size > 28 ? (uint8_t *)malloc((size_t)size) : NULL;
    if (!s_rep.file || fread(s_rep.file, 1, (size_t)size, f) != (size_t)size
            || memcmp(s_rep.file, k_magic, sizeof k_magic)) {
        fprintf(stderr, "[REPLAY] %s is not a capture\n", path);
        fclose(f);
        free(s_rep.file);
        s_rep.file = NULL;
        return 0;
    }
    fclose(f);
    s_rep.bytes = (size_t)size;
    end = s_rep.file + s_rep.bytes;
    p = s_rep.file + sizeof k_magic;
    high = get_u32(p);
    s_rep.state_pairs = get_u32(p + 4);
    s_rep.walks = get_u32(p + 8);
    s_rep.frames = get_u32(p + 12);
    pages = get_u32(p + 16);
    p += 20;
    s_rep.state = p;
    p += (size_t)s_rep.state_pairs * 8;
    if (p > end || (size_t)(end - p) < (size_t)pages * (PAGE + 4))
        goto bad;
    memset(mem, 0, WINDOW_BYTES);
    for (i = 0; i < pages; i++, p += PAGE + 4) {
        k = get_u32(p);
        if (k >= PAGES)
            goto bad;
        memcpy(mem + (size_t)k * PAGE, p + 4, PAGE);
    }
    s_rep.stream = p;

    /* The pages the walks change, as they are now: what a pass puts back. */
    seen = (uint8_t *)calloc(PAGES, 1);
    if (!seen)
        goto bad;
    for (i = 0; i < s_rep.walks; i++) {
        uint32_t n;
        if ((size_t)(end - p) < 12)
            goto bad;
        n = get_u32(p + 8);
        p += 12;
        if ((size_t)(end - p) < (size_t)n * (PAGE + 4))
            goto bad;
        for (; n; n--, p += PAGE + 4) {
            k = get_u32(p);
            if (k >= PAGES)
                goto bad;
            if (!seen[k]) {
                seen[k] = 1;
                s_rep.dirty_n++;
            }
        }
    }
    s_rep.dirty = (uint32_t *)malloc((size_t)s_rep.dirty_n * 4 + 4);
    s_rep.start = (uint8_t *)malloc((size_t)s_rep.dirty_n * PAGE + 1);
    if (!s_rep.dirty || !s_rep.start)
        goto bad;
    for (k = i = 0; k < PAGES; k++)
        if (seen[k]) {
            s_rep.dirty[i] = k;
            memcpy(s_rep.start + (size_t)i * PAGE, mem + (size_t)k * PAGE, PAGE);
            i++;
        }
    free(seen);
    xbox_ContiguousSetHighWater(high);
    fprintf(stderr, "[REPLAY] %s: %u frame(s), %u walks, %u pages (%u changed on"
            " the way)\n", path, s_rep.frames, s_rep.walks, pages, s_rep.dirty_n);
    return 1;
bad:
    fprintf(stderr, "[REPLAY] %s is cut short, or out of memory\n", path);
    free(seen);
    free(s_rep.file);
    s_rep.file = NULL;                         /* nothing for a pass to run */
    return 0;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

int nv2a_pb_replay_pass(uint64_t *walk_ns)
{
    uint8_t *mem = window();
    const uint8_t *p = s_rep.stream;
    uint64_t sum = 0;
    uint32_t i;

    if (!s_rep.file)
        return 0;
    for (i = 0; i < s_rep.dirty_n; i++)
        memcpy(mem + (size_t)s_rep.dirty[i] * PAGE, s_rep.start + (size_t)i * PAGE, PAGE);
    for (i = 0; i < s_rep.state_pairs; i++)
        nv2a_pb_exec_method(0, get_u32(s_rep.state + (size_t)i * 8),
                            get_u32(s_rep.state + (size_t)i * 8 + 4));
    for (i = 0; i < s_rep.walks; i++) {
        uint32_t from = get_u32(p), put = get_u32(p + 4), n = get_u32(p + 8);
        uint64_t t0;

        p += 12;
        for (; n; n--, p += PAGE + 4)
            memcpy(mem + (size_t)get_u32(p) * PAGE, p + 4, PAGE);
        t0 = now_ns();
        nv2a_pb_scan_to_put(from, put);
        sum += now_ns() - t0;
    }
    if (walk_ns)
        *walk_ns = sum;
    return (int)s_rep.frames;
}
