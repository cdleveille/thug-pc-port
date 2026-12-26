/* Batches offered to a back end before the executor transforms them
 * (Nv2aBackend.draw_raw): what is offered, what is in the offer, and what
 * happens after a yes and after a no. The arithmetic of the vertex stage a
 * back end then has to run is tests/nv2a_vs_glsl's business.
 *
 *   - a triangle list from DRAW_ARRAYS and one from ARRAY_ELEMENT16 arrive with
 *     the title's own vertices, their range, and indices only where the order
 *     needs them;
 *   - taken, draw() is not called; declined, draw() gets the batch transformed;
 *   - a batch that cannot be seen is dropped without a word to either, and one
 *     that might be is not;
 *   - a serial changes when what it covers does, and only then, whichever of
 *     several methods changed it and whatever the batch before was;
 *   - what the vertex stage cannot say as arrays of one stream is not offered,
 *     nor are strips as long as they are wound the executor's old way;
 *   - vertices sent in the pushbuffer itself are offered as well, at the size
 *     their formats say;
 *   - indices, inline vertices and array registers sent as whole packets
 *     (nv2a_pb_exec_run) make the same batches as word by word.
 *
 * RECOMP_PB_RAW=0 offers nothing, and everything still draws. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"

#define MEM_BYTES 0x10000u
static uint8_t s_mem[MEM_BYTES];
static uint8_t s_nv2a[0x800000];      /* the GPU's registers and PRAMIN, */
static int s_nv2a_next;               /* where the next access goes to them */

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void)
{
    return s_nv2a_next ? (ptrdiff_t)((uintptr_t)s_nv2a - (uintptr_t)0xFD000000u)
                       : (ptrdiff_t)s_mem;
}
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 0; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowSetResolution(uint32_t w, uint32_t h) { (void)w; (void)h; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

/* ---- the back end ------------------------------------------------------- */
static struct {
    int answer;                       /* what draw_raw says */
    int offers, draws;
    Nv2aRawBatch raw;                 /* the last offer, and copies of what it */
    uint32_t idx[16];                 /* points at */
    int textured;
    Nv2aVsKey vs;
    float head[8], c[NV2A_FFP_C_COUNT][4];
    uint32_t count;                   /* the last draw() */
    Nv2aVertex v[16];
} s_be;

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    (void)s; (void)rs; (void)flags; (void)argb; (void)zstencil;
}

static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    uint32_t i;

    (void)s;
    s_be.draws++;
    s_be.count = b->count;
    for (i = 0; i < b->count && i < 16; i++)
        s_be.v[i] = b->vertices[i];
}

static void be_flip(void) {}

static int be_draw_raw(const Nv2aRawBatch *b)
{
    uint32_t i;

    s_be.offers++;
    s_be.raw = *b;
    s_be.textured = b->pixel->texture != NULL;
    s_be.vs = *b->vs;
    memcpy(s_be.head, b->head, sizeof s_be.head);
    for (i = 0; b->indices && i < b->index_count && i < 16; i++)
        s_be.idx[i] = b->indices[i];
    if (!b->vs->program)
        memcpy(s_be.c, b->constants, (size_t)b->vs->constants * 16);
    return s_be.answer;
}

static const Nv2aBackend s_backend = { be_clear, be_draw, be_flip, 0, be_draw_raw };

/* ---- driving the executor ---------------------------------------------- */
extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern int nv2a_pb_exec_run(uint32_t method, int repeat, const uint32_t *w, uint32_t n);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mf(uint32_t method, float f) { m(method, f2u(f)); }
static void put32(uint32_t at, uint32_t v) { memcpy(s_mem + at, &v, 4); }
static void putf(uint32_t at, float f) { memcpy(s_mem + at, &f, 4); }

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)
static int near_(float a, float b) { return fabsf(a - b) < 1e-3f; }

#define FLOAT3 (2 | 3 << 4)
#define FLOAT2 (2 | 2 << 4)
#define COLOR  (0 | 4 << 4)
#define STRIDE 24u
#define V 0x2000u                     /* position, colour, coordinates */

static void vertex(uint32_t at, float x, float y, float z)
{
    putf(at, x); putf(at + 4, y); putf(at + 8, z);
    put32(at + 12, 0xFF000000u | at);
    putf(at + 16, 0.25f); putf(at + 20, 0.5f);
}

static void arrays(void)
{
    uint32_t a;

    for (a = 0; a < 16; a++) {
        m(0x1720 + 4 * a, 0);
        m(0x1760 + 4 * a, 2);
    }
    m(0x1720, V);          m(0x1760, FLOAT3 | STRIDE << 8);
    m(0x172C, V + 12);     m(0x176C, COLOR | STRIDE << 8);
    m(0x1744, V + 16);     m(0x1784, FLOAT2 | STRIDE << 8);
}

static void composite(const float M[16])
{
    uint32_t i;
    for (i = 0; i < 16; i++)
        mf(0x0680 + 4 * i, M[i]);
}

static void list(uint32_t first, uint32_t n)
{
    m(0x17FC, 5); m(0x1810, first | (n - 1) << 24); m(0x17FC, 0);
}

int main(void)
{
    static const float M[16] = { 320, 0, 0, 320,  0, -240, 0, 240,  0, 0, 1, 0,  0, 0, 0, 1 };
    const char *e = getenv("RECOMP_PB_RAW");
    const int off = e && *e == '0', alt = getenv("RECOMP_STRIP_ALT_WINDING") != NULL;
    uint32_t i;

    nv2a_backend_register(&s_backend);
    m(0x0208, 0x0008);                       /* A8R8G8B8, 640 x 480 */
    m(0x0200, 640u << 16);
    m(0x0204, 480u << 16);
    m(0x020C, 2560);
    m(0x0210, 0x8000);
    composite(M);
    m(0x1E94, 0);                            /* fixed function */
    for (i = 0; i < 8; i++)                  /* a fan around the middle */
        vertex(V + STRIDE * i, 0.9f * cosf((float)i), 0.9f * sinf((float)i), 0.5f);
    arrays();

    if (off) {
        s_be.answer = 1;
        list(1, 3);
        CHECK(s_be.offers == 0 && s_be.draws == 1 && s_be.count == 3);
        if (!s_fail)
            printf("nv2a raw batches, switched off: ok\n");
        return s_fail;
    }

    /* Taken. DRAW_ARRAYS: no indices, and the vertices from the first on. */
    s_be.answer = 1;
    list(1, 3);
    CHECK(s_be.offers == 1 && s_be.draws == 0);
    CHECK(s_be.raw.prim == 5 && s_be.raw.indices == NULL);
    CHECK(s_be.raw.first == 1 && s_be.raw.index_count == 3 && s_be.raw.vertex_count == 3);
    CHECK(s_be.raw.vertices == s_mem + V + STRIDE);
    CHECK(s_be.raw.vertex_bytes == 3 * STRIDE && s_be.raw.stride == STRIDE);
    CHECK(s_be.raw.attr[0].size == 3 && s_be.raw.attr[0].type == 2 && s_be.raw.attr[0].offset == 0);
    CHECK(s_be.raw.attr[3].size == 4 && s_be.raw.attr[3].type == 0 && s_be.raw.attr[3].offset == 12);
    CHECK(s_be.raw.attr[9].size == 2 && s_be.raw.attr[9].type == 2 && s_be.raw.attr[9].offset == 16);
    CHECK(s_be.raw.attr[2].size == 0);
    CHECK(s_be.vs.arrays == (1u | 1u << 3 | 1u << 9) && !s_be.vs.program);
    CHECK(s_be.raw.vs_hash == nv2a_vs_key_hash(&s_be.vs));
    CHECK(s_be.vs.constants <= NV2A_FFP_C_COUNT);
    CHECK(memcmp(s_be.c[NV2A_FFP_C_COMPOSITE], M, sizeof M) == 0);
    CHECK(s_be.raw.surface->width == 640 && s_be.raw.surface->height == 480);

    /* Declined: the same batch transformed, as a back end without draw_raw
     * gets it. */
    s_be.answer = 0;
    list(1, 3);
    CHECK(s_be.offers == 2 && s_be.draws == 1 && s_be.count == 3);
    CHECK(near_(s_be.v[0].x, 320 + 320 * 0.9f * cosf(1.0f)));
    CHECK(near_(s_be.v[0].y, 240 - 240 * 0.9f * sinf(1.0f)));

    /* ARRAY_ELEMENT16, out of order and with one word at a time: the range is
     * the lowest index to the highest. */
    s_be.answer = 1;
    m(0x17FC, 5);
    m(0x1800, 5u | 3u << 16); m(0x1800, 6u | 3u << 16); m(0x1800, 6u | 7u << 16);
    m(0x17FC, 0);
    CHECK(s_be.offers == 3 && s_be.draws == 1);
    CHECK(s_be.raw.indices != NULL && s_be.raw.index_count == 6);
    CHECK(s_be.raw.first == 3 && s_be.raw.vertex_count == 5);
    CHECK(s_be.raw.vertices == s_mem + V + 3 * STRIDE && s_be.raw.vertex_bytes == 5 * STRIDE);
    CHECK(s_be.idx[0] == 5 && s_be.idx[1] == 3 && s_be.idx[4] == 6 && s_be.idx[5] == 7);

    /* The same as one packet. In order, it is a range again. */
    {
        const uint32_t w[3] = { 5u | 3u << 16, 6u | 3u << 16, 6u | 7u << 16 };
        const uint32_t in_order[3] = { 2u | 3u << 16, 4u | 5u << 16, 6u | 7u << 16 };
        uint32_t was[16];

        memcpy(was, s_be.idx, sizeof was);
        memset(s_be.idx, 0, sizeof s_be.idx);
        m(0x17FC, 5);
        CHECK(nv2a_pb_exec_run(0x1800, 1, w, 3) == 1);
        m(0x17FC, 0);
        CHECK(s_be.offers == 4 && s_be.raw.index_count == 6);
        CHECK(memcmp(was, s_be.idx, sizeof was) == 0);
        m(0x17FC, 5);
        CHECK(nv2a_pb_exec_run(0x1800, 1, in_order, 3) == 1);
        m(0x17FC, 0);
        CHECK(s_be.offers == 5 && s_be.raw.indices == NULL && s_be.raw.first == 2
              && s_be.raw.index_count == 6);
    }

    /* Quads come as triangles, a fan as itself, a strip only if the executor
     * winds strips as hardware does. */
    m(0x17FC, 8); m(0x1810, 1u | 3u << 24); m(0x17FC, 0);
    CHECK(s_be.offers == 6 && s_be.raw.prim == 5 && s_be.raw.index_count == 6);
    CHECK(s_be.idx[0] == 1 && s_be.idx[1] == 2 && s_be.idx[2] == 3
          && s_be.idx[3] == 1 && s_be.idx[4] == 3 && s_be.idx[5] == 4);
    m(0x17FC, 7); m(0x1810, 1u | 4u << 24); m(0x17FC, 0);
    CHECK(s_be.offers == 7 && s_be.raw.prim == 7 && s_be.raw.index_count == 5);
    m(0x17FC, 6); m(0x1810, 1u | 4u << 24); m(0x17FC, 0);
    CHECK(s_be.offers == 7 + alt && s_be.draws == 2 - alt);
    if (alt)
        CHECK(s_be.raw.prim == 6 && s_be.raw.index_count == 5);

    /* Serials: the same again changes none of them. */
    {
        Nv2aRawBatch was;
        int offers;
        Nv2aVertex first = { 0 };

#define SAME(f) (s_be.raw.f == was.f)
        list(1, 3);
        was = s_be.raw;
        list(1, 3);
        CHECK(SAME(pixel_serial) && SAME(layout_serial) && SAME(vs_serial)
              && SAME(constants_serial));
        /* A move: only the constants. */
        mf(0x0680 + 12, 300.0f);
        list(1, 3);
        CHECK(SAME(pixel_serial) && SAME(layout_serial) && SAME(vs_serial)
              && !SAME(constants_serial));
        CHECK(near_(s_be.c[NV2A_FFP_C_COMPOSITE][3], 300.0f));
        mf(0x0680 + 12, 320.0f);
        list(1, 3);
        was = s_be.raw;
        /* A register written with what it holds, one there and back, and a light
         * no shader reads: nothing. */
        mf(0x0680 + 12, 320.0f);
        m(0x0354, 0x203); m(0x0354, 0x201); m(0x0354, 0x203);
        list(1, 3);
        was.pixel_serial = s_be.raw.pixel_serial;     /* 0x203 was new */
        m(0x0354, 0x204); m(0x0354, 0x203);
        mf(0x100C, 0.5f);
        list(1, 3);
        CHECK(SAME(pixel_serial) && SAME(layout_serial) && SAME(vs_serial)
              && SAME(constants_serial));
        /* Pixel state: only that. */
        m(0x0354, 0x206);
        list(1, 3);
        CHECK(!SAME(pixel_serial) && SAME(layout_serial) && SAME(vs_serial)
              && SAME(constants_serial));
        CHECK(s_be.raw.pixel->state->depth_func == 0x206);
        was = s_be.raw;
        /* Another array offset: the same layout, other vertices. */
        m(0x1720, V + STRIDE); m(0x172C, V + STRIDE + 12); m(0x1744, V + STRIDE + 16);
        list(1, 3);
        CHECK(SAME(pixel_serial) && SAME(layout_serial) && SAME(vs_serial)
              && SAME(constants_serial));
        CHECK(s_be.raw.vertices == s_mem + V + 2 * STRIDE);
        /* No colour array: another shader and layout. */
        m(0x176C, 2); m(0x172C, 0);
        list(1, 3);
        CHECK(SAME(pixel_serial) && !SAME(layout_serial) && !SAME(vs_serial));
        CHECK(s_be.vs.color_slot == NV2A_VS_NO_SLOT && s_be.raw.attr[3].size == 0);
        arrays();
        list(1, 3);
        was = s_be.raw;

        /* Coordinates: an array of size 0 that still has an address is one that
         * reads 0, 0, 0, 1, and samples a texture. Without an address there
         * are none, and the batch is untextured. */
        m(0x1B00, 0x4000); m(0x1B04, 0x00033 << 20 | 1u << 16 | 0x06u << 8 | 0x29u);
        m(0x1B0C, 0x4003FFC0u);
        list(1, 3);
        CHECK(s_be.textured);
        m(0x1784, 2 | STRIDE << 8);
        list(1, 3);
        CHECK(s_be.textured && s_be.vs.tex_slot[0] == NV2A_VS_NO_SLOT);
        m(0x1744, 0); m(0x1784, 2);
        list(1, 3);
        CHECK(!s_be.textured);
        m(0x1B0C, 0);
        arrays();

        /* Out of sight: left of the surface, or behind the viewer. Half in
         * sight, it is offered. */
        offers = s_be.offers;
        s_be.draws = 0;
        mf(0x0680 + 12, -400.0f);
        list(1, 3);
        CHECK(s_be.offers == offers && s_be.draws == 0);
        mf(0x0680 + 12, 1100.0f);                     /* and to its right */
        list(1, 3);
        CHECK(s_be.offers == offers && s_be.draws == 0);
        mf(0x0680 + 12, 0.0f);
        list(1, 3);
        CHECK(s_be.offers == offers + 1 && s_be.draws == 0);
        mf(0x0680 + 12, 320.0f);
        mf(0x0680 + 60, -1.0f);                       /* w = -1 */
        list(1, 3);
        CHECK(s_be.offers == offers + 1 && s_be.draws == 0);
        mf(0x0680 + 60, 1.0f);

        /* Two streams, two strides, or an array past the end of guest memory:
         * not offered, and drawn, or dropped, as ever. */
        m(0x172C, 0x5000); m(0x176C, COLOR | STRIDE << 8);
        list(1, 3);
        CHECK(s_be.offers == offers + 1 && s_be.draws == 1);
        arrays();
        m(0x176C, COLOR | (STRIDE + 4) << 8);
        list(1, 3);
        CHECK(s_be.offers == offers + 1 && s_be.draws == 2);
        arrays();
        m(0x1720, 0x03FFFFF0u); m(0x172C, 0x03FFFFFCu); m(0x1744, 0x04000000u);
        list(1, 3);
        CHECK(s_be.offers == offers + 1 && s_be.draws == 2);
        arrays();

        /* An array in a second stream sends a batch the old way, and the one
         * after it has a layout of its own again. */
        s_be.draws = 0;
        m(0x1784, 2); m(0x1744, 0); m(0x176C, 2); m(0x172C, 0);
        list(1, 3);                                   /* position alone */
        was = s_be.raw;
        m(0x172C, V + 12); m(0x176C, COLOR | STRIDE << 8);
        m(0x1744, 0x6000); m(0x1784, FLOAT2 | STRIDE << 8);
        list(1, 3);
        CHECK(s_be.draws == 1);
        m(0x1784, 2); m(0x1744, 0);
        list(1, 3);
        CHECK(s_be.draws == 1 && !SAME(layout_serial) && s_be.raw.attr[3].size == 4);
        arrays();

        /* A position that is not a number hides nothing: a triangle in sight,
         * then one with such a corner and the rest far to the left. */
        for (i = 0; i < 6; i++)
            vertex(0x6000 + STRIDE * i, i < 3 ? 0.2f * (float)i : -9.0f, 0.1f * (float)(i % 2), 0.5f);
        put32(0x6000 + STRIDE * 3, 0xFFFFFFFFu);
        m(0x1720, 0x6000); m(0x172C, 0x6000 + 12); m(0x1744, 0x6000 + 16);
        offers = s_be.offers;
        list(0, 6);
        CHECK(s_be.offers == offers + 1);
        arrays();

        /* The surface's DMA object given another base under the same handle. */
        put32(0, 0);
        {
            static const uint32_t entry[2] = { 0x77, 0x80000000u | 0x1000u >> 4 };
            uint32_t base;
            memcpy(s_nv2a + 0x700000, entry, sizeof entry);
            for (base = 0; base < 0x2000; base += 0x1000) {
                memcpy(s_nv2a + 0x701008, &base, 4);
                s_nv2a_next = 1;
                m(0x0194, 0x77);
                s_nv2a_next = 0;
                list(1, 3);
                CHECK(s_be.raw.surface->color_va == 0x8000 + base);
            }
            base = 0;
            memcpy(s_nv2a + 0x701008, &base, 4);
            s_nv2a_next = 1;
            m(0x0194, 0x77);
            s_nv2a_next = 0;
        }

        /* A current value has several methods: floats, bytes, then the first
         * floats again, which those registers still hold. The program is
         * mov oPos, v0; mov oD0, v3. */
        {
            static const uint32_t code[8] = {
                0, 1u << 21 | 0x1B, 2u << 26, 15u << 12 | 1u << 11,
                0, 1u << 21 | 3u << 9 | 0x1B, 2u << 26, 15u << 12 | 1u << 11 | 3u << 3 | 1 };
            uint32_t k;
            m(0x1E9C, 0);
            for (i = 0; i < 8; i++)
                m(0x0B00 + 4 * i, code[i]);
            m(0x1EA0, 0);
            m(0x1E94, 2);
            m(0x176C, 2); m(0x172C, 0);
            for (k = 0; k < 4; k++) {
                if (k == 1)
                    m(0x194C, 0xFFFF0000u);               /* bytes: x is the lowest */
                else
                    for (i = 0; i < 4; i++)
                        mf(0x1A30 + 4 * i, i == 0 || i == 3 ? 1.0f : 0.0f);
                list(1, 3);
                CHECK(s_be.vs.program && s_be.vs.current == 1u << 3);
                CHECK(s_be.raw.current[3][0] == (k == 1 ? 0.0f : 1.0f)
                      && s_be.raw.current[3][2] == (k == 1 ? 1.0f : 0.0f));
                if (k)
                    CHECK(SAME(constants_serial) == (k == 3));
                was = s_be.raw;
            }
            m(0x1E94, 0);
            arrays();
        }

        /* Vertices in the pushbuffer itself, word by word, then as a packet:
         * offered like an array of them, wherever the title's own arrays are;
         * and declined. */
        offers = s_be.offers;
        s_be.draws = 0;
        for (i = 0; i < 4; i++) {
            s_be.answer = i < 2;
            m(0x1720, 0); m(0x172C, 12); m(0x1744, 16);
            m(0x17FC, 5);
            if (i & 1) {
                uint32_t w[18];
                memcpy(w, s_mem + V, sizeof w);
                CHECK(nv2a_pb_exec_run(0x1818, 1, w, 18) == 1);
            } else {
                uint32_t k, w;
                for (k = 0; k < 18; k++) {
                    memcpy(&w, s_mem + V + 4 * k, 4);
                    m(0x1818, w);
                }
            }
            m(0x17FC, 0);
            CHECK(s_be.offers == offers + 1 + (int)i);
            CHECK(s_be.raw.indices == NULL && s_be.raw.first == 0 && s_be.raw.index_count == 3);
            CHECK(s_be.raw.stride == STRIDE && s_be.raw.vertex_bytes == 3 * STRIDE);
            CHECK(memcmp(s_be.raw.vertices, s_mem + V, 3 * STRIDE) == 0);
            CHECK(s_be.raw.attr[3].offset == 12 && s_be.raw.attr[9].offset == 16);
            if (i < 2) {
                CHECK(s_be.draws == 0);
                continue;
            }
            CHECK(s_be.draws == (int)i - 1 && s_be.count == 3);
            CHECK(near_(s_be.v[0].x, 320 + 320 * 0.9f));
            if (i & 1)
                CHECK(memcmp(&first, &s_be.v[1], sizeof first) == 0);
            first = s_be.v[1];
        }
        /* The title's arrays are back after it. */
        s_be.answer = 1;
        arrays();
        list(1, 3);
        CHECK(s_be.raw.vertices == s_mem + V + STRIDE);

        /* A particle: a quad of 12-byte vertices, two colours and a pair of
         * shorts that number its corners. (Counted as 16 bytes each it had
         * three, and nothing was drawn.) Then as the title's own calls make a
         * vertex, one method at a time, which has a layout of its own. */
        for (i = 0; i < 2; i++) {
            uint32_t k;
            s_be.answer = !i;
            m(0x1760, COLOR | STRIDE << 8);
            m(0x1784, 5 | 2 << 4 | STRIDE << 8);
            m(0x17FC, 8);
            for (k = 0; k < 4; k++) {
                static const uint32_t corner[4] = { 0xFF000080u, 0xFFFF0080u, 0xFFFFFF80u, 0xFF00FF80u };
                m(0x1818, corner[k]); m(0x1818, 0x20808080u); m(0x1818, k | k << 16);
            }
            m(0x17FC, 0);
            CHECK(s_be.raw.prim == 5 && s_be.raw.index_count == 6 && s_be.raw.vertex_count == 4);
            CHECK(s_be.raw.stride == 12 && s_be.raw.vertex_bytes == 48);
            CHECK(s_be.raw.attr[9].type == 5 && s_be.raw.attr[9].size == 2
                  && s_be.raw.attr[9].offset == 8);
        }
        CHECK(s_be.draws == 3 && s_be.count == 6);
        CHECK(near_(s_be.v[0].st[0][0], 0) && near_(s_be.v[1].st[0][0], 1)
              && near_(s_be.v[2].st[0][1], 2) && near_(s_be.v[5].st[0][1], 3));
        arrays();
        s_be.answer = 1;
        offers = s_be.offers;
        m(0x17FC, 5);
        for (i = 0; i < 3; i++) {
            mf(0x1518, 0.1f * (float)i); mf(0x151C, 0.5f); mf(0x1520, 0.5f); mf(0x1524, 1.0f);
        }
        m(0x17FC, 0);
        CHECK(s_be.offers == offers + 1 && s_be.raw.stride == 256 && s_be.raw.vertex_count == 3);
        CHECK(near_(((const float *)s_be.raw.vertices)[64], 0.1f));
        list(1, 3);
        CHECK(s_be.raw.vertices == s_mem + V + STRIDE && s_be.raw.stride == STRIDE);

        /* The array registers as a packet: offsets and formats together. */
        {
            uint32_t w[32];
            arrays();
            list(1, 3);
            was = s_be.raw;
            for (i = 0; i < 16; i++) {
                w[i] = 0;
                w[16 + i] = 2;
            }
            w[0] = V;       w[16] = FLOAT3 | STRIDE << 8;
            w[3] = V + 12;  w[19] = COLOR | STRIDE << 8;
            w[9] = V + 16;  w[25] = FLOAT2 | STRIDE << 8;
            CHECK(nv2a_pb_exec_run(0x1720, 0, w, 32) == 1);
            list(1, 3);
            CHECK(SAME(layout_serial) && SAME(vs_serial) && SAME(constants_serial));
            w[3] = 0; w[19] = 2;                      /* the colour array goes */
            CHECK(nv2a_pb_exec_run(0x1720, 0, w, 32) == 1);
            list(1, 3);
            CHECK(!SAME(vs_serial) && s_be.vs.color_slot == NV2A_VS_NO_SLOT);
            CHECK(nv2a_pb_exec_run(0x1720, 0, w, 33) == 0);      /* past them */
        }
    }

    if (!s_fail)
        printf("nv2a raw batches: ok\n");
    return s_fail;
}
