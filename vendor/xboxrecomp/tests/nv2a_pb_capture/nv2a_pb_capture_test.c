/* A frame capture replayed (nv2a_pb_capture.c): the back end has to see what
 * it saw when the title drew the frames.
 *
 * The title here is a loop that writes a pushbuffer into the contiguous
 * window: state once, at the start, then per frame a moved matrix, a vertex
 * program or the fixed-function unit, and two kicks with the vertices changed
 * between them, so a replay needs the state from before the capture, the
 * memory, and the changes to it at the right walk. The state includes a texture
 * stage that held a linear texture before its swizzled one: each gives its size
 * by another method, and the first one's is left over. Two frames are captured;
 * then everything is overwritten, and the file played back three times: each
 * pass has to start from the memory the capture did. A file cut short is
 * refused.
 *
 * nv2a-pb-capture-test <directory for the capture> */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_backend.h"
#include "nv2a_pb_capture.h"

#define WINDOW_BYTES (64u * 1024u * 1024u)
static uint8_t *s_window;             /* guest 0x80000000 */

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void)
{
    return (ptrdiff_t)((uintptr_t)s_window - (uintptr_t)0x80000000u);
}
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
static uint32_t s_high = 0x123000;
uint32_t xbox_ContiguousAllocatedBytes(void) { return s_high; }
void xbox_ContiguousSetHighWater(uint32_t bytes) { s_high = bytes; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowSetResolution(uint32_t w, uint32_t h) { (void)w; (void)h; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_Nv2aFrameCounterFlip(void) {}
void xbox_Nv2aAckBusyBits(void) {}
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

/* ---- the back end: a digest of everything it is handed ------------------- */
static uint64_t s_digest;
static int s_draws, s_flips;
static uint32_t s_width;              /* of the last texture drawn with */

static void mix(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n--)
        s_digest = (s_digest ^ *b++) * 0x100000001b3ull;
}

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    mix(s, sizeof *s); mix(rs, sizeof *rs);
    mix(&flags, 4); mix(&argb, 4); mix(&zstencil, 4);
}

static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    int i;

    s_draws++;
    if (b->textures[0])
        s_width = b->textures[0]->width;
    mix(s, sizeof *s);
    mix(b->state, sizeof *b->state);
    mix(b->vertices, b->count * sizeof *b->vertices);
    for (i = 0; i < 4; i++)
        if (b->textures[i])
            mix(b->textures[i], sizeof *b->textures[i]);
    if (b->combiner)
        mix(b->combiner, sizeof *b->combiner);
    mix(&b->fog_color, 4);
}

static void be_flip(void) { s_flips++; }
static const Nv2aBackend s_backend = { be_clear, be_draw, be_flip };

/* ---- the title ----------------------------------------------------------- */
#define A 0x300000u                   /* two vertex buffers, pages apart */
#define B 0x302000u
extern uint32_t nv2a_pb_scan_to_put(uint32_t from_phys, uint32_t put_phys);
static uint32_t s_get, s_put;

static void w32(uint32_t v) { memcpy(s_window + s_put, &v, 4); s_put += 4; }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void method(uint32_t m, uint32_t n) { w32(n << 18 | m); }
static void m1(uint32_t m, uint32_t v) { method(m, 1); w32(v); }
static void kick(void) { s_get = nv2a_pb_scan_to_put(s_get, s_put); }

/* Two triangles, a little further along each time. */
static void vertices(uint32_t phys, int seed)
{
    static const float at[6][2] = { { -0.8f, -0.8f }, { -0.1f, -0.7f }, { -0.5f, 0.2f },
                                    {  0.1f, -0.2f }, {  0.7f,  0.1f }, {  0.3f, 0.7f } };
    int i;
    for (i = 0; i < 6; i++) {
        float p[3] = { at[i][0] + 0.01f * (float)seed, at[i][1], 0.5f };
        memcpy(s_window + phys + 12 * i, p, 12);
    }
}

/* mov oPos, v0; then the final mov oD0, c[96]: colour from a constant. */
static const uint32_t k_program[8] = {
    0, 1u << 21 | 0x1B, 2u << 26, 15u << 12 | 1u << 11,
    0, 1u << 21 | 96u << 13 | 0x1B, 3u << 26, 15u << 12 | 1u << 11 | 3u << 3 | 1
};

static void once(void)
{
    uint32_t i;

    m1(0x0208, 0x0008);                      /* the surface */
    m1(0x0200, 640u << 16);
    m1(0x0204, 480u << 16);
    m1(0x020C, 2560);
    m1(0x0210, 0x400000);
    m1(0x0304, 1);                           /* blending */
    m1(0x0344, 0x302);
    m1(0x0348, 0x303);
    m1(0x0354, 0x203);
    m1(0x0288, 0x0C000000u);                 /* final combiner: r0 */
    m1(0x028C, 0x00001C00u);
    m1(0x0AC0, 0x04200000u);                 /* one stage: r0 = v0 */
    m1(0x0260, 0x14200000u);
    m1(0x1E40, 0x00000C00u);
    m1(0x0AA0, 0x00000C00u);
    m1(0x1E60, 1);
    m1(0x02A8, 0x00332211u);                 /* fog colour */
    m1(0x1760, 2 | 3 << 4 | 12 << 8);
    m1(0x1720, 0x80000000u | A);
    method(0x1A30, 4);                       /* the current diffuse colour */
    w32(f2u(0.25f)); w32(f2u(0.5f)); w32(f2u(0.75f)); w32(f2u(1.0f));
    m1(0x1B00, 0x500000);                    /* 100 x 50, linear; then 32 x 16 */
    m1(0x1B04, 0x00011229u);
    m1(0x1B10, 400u << 16);
    m1(0x1B1C, 100u << 16 | 50);
    m1(0x1B0C, 0x4003FFC0u);
    m1(0x1B04, 4u << 24 | 5u << 20 | 1u << 16 | 0x0629u);
    m1(0x1E9C, 5);                           /* the program, at 5 */
    method(0x0B00, 8);
    for (i = 0; i < 8; i++)
        w32(k_program[i]);
    m1(0x1EA0, 5);
}

static void six_vertices(void)
{
    m1(0x17FC, 5); m1(0x1810, 5u << 24); m1(0x17FC, 0);
}

static void frame(int n)
{
    uint32_t i;
    float M[16] = { 320, 0, 0, 320, 0, -240, 0, 240, 0, 0, 1, 0, 0, 0, 0, 1 };

    m1(0x1D90, 0xFF000000u | (uint32_t)n);
    m1(0x1D94, 0xF3);                        /* a clear */
    M[3] += (float)n;
    m1(0x1E94, 0);
    method(0x0680, 16);
    for (i = 0; i < 16; i++)
        w32(f2u(M[i]));
    vertices(A, 2 * n);
    six_vertices();
    m1(0x1720, 0x80000000u | B);             /* what the last frame left there */
    six_vertices();
    m1(0x1720, 0x80000000u | A);
    kick();
    vertices(A, 2 * n + 1);                  /* between the kicks */
    vertices(B, 2 * n + 1);
    m1(0x1E94, 2);
    m1(0x1EA4, 96);
    method(0x0B80, 4);
    w32(f2u((float)(n % 4) / 4.0f)); w32(f2u(0.5f)); w32(0); w32(f2u(1.0f));
    six_vertices();
    kick();
    m1(0x012C, 0);                           /* the flip, as D3D sends it: */
    m1(0x0130, 0);                           /* the next buffer, and the stall */
    kick();
}

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)

static void env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    char go[1100], file[1100], cut[1100];
    uint64_t want, ns = 0;
    int n, i, draws;
    FILE *f, *g;

    s_window = (uint8_t *)calloc(WINDOW_BYTES, 1);
    if (!s_window)
        return 1;
    env("RECOMP_PB_EXEC", "1");
    env("RECOMP_PB_CAPTURE", dir);
    env("RECOMP_PB_CAPTURE_FRAMES", "2");
    nv2a_backend_register(&s_backend);
    nv2a_pb_capture_init();

    snprintf(go, sizeof go, "%s/go", dir);
    remove(go);                              /* a failed run's */
    s_get = s_put = 0x100000;
    once();
    for (n = 0; n < 3; n++)
        frame(n);
    /* Asked for now, it starts at the next flip. */
    f = fopen(go, "wb");
    CHECK(f != NULL);
    if (!f)
        return 1;
    fclose(f);
    frame(3);
    f = fopen(go, "rb");
    CHECK(f == NULL);                        /* seen, and removed */
    if (f)
        fclose(f);
    s_digest = 1;
    s_draws = 0;
    frame(4);
    frame(5);
    want = s_digest;
    draws = s_draws;
    CHECK(draws == 6 && s_width == 32);
    frame(6);

    /* Now make a mess of it all. */
    snprintf(file, sizeof file, "%s/frame_%06d.pbc", dir, 4);
    snprintf(cut, sizeof cut, "%s/cut.pbc", dir);
    s_get = s_put = 0x200000;
    m1(0x0208, 0x2008); m1(0x0344, 1); m1(0x02A8, 0); m1(0x1E40, 0);
    m1(0x1B04, 1u << 24 | 1u << 20 | 0x0629u);
    method(0x1A30, 4); w32(0); w32(0); w32(0); w32(0);
    m1(0x1E9C, 0); method(0x0B00, 32);
    for (i = 0; i < 32; i++)
        w32(0);
    m1(0x1EA0, 0);
    kick();
    memset(s_window, 0xA5, 0x800000);
    s_high = 0;

    CHECK(nv2a_pb_replay_open(file) == 1);
    CHECK(s_high == 0x123000);
    for (i = 0; i < 3; i++) {
        s_digest = 1;
        s_draws = s_flips = 0;
        CHECK(nv2a_pb_replay_pass(&ns) == 2);
        CHECK(s_draws == draws && s_flips == 2 && s_width == 32 && s_digest == want);
    }

    /* Cut short in the last walk: refused, and there is nothing to run. */
    f = fopen(file, "rb");
    g = fopen(cut, "wb");
    CHECK(f && g);
    if (f && g) {
        static uint8_t buf[4096];
        long size, left;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        for (left = size - 100; left > 0; left -= (long)sizeof buf) {
            size_t k = left < (long)sizeof buf ? (size_t)left : sizeof buf;
            CHECK(fread(buf, 1, k, f) == k && fwrite(buf, 1, k, g) == k);
        }
    }
    if (f) fclose(f);
    if (g) fclose(g);
    CHECK(nv2a_pb_replay_open(cut) == 0);
    CHECK(nv2a_pb_replay_pass(NULL) == 0);
    remove(cut);
    remove(file);

    if (!s_fail)
        printf("nv2a frame capture and replay: ok\n");
    return s_fail;
}
