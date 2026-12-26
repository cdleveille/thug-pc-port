/* The generated vertex shaders (nv2a_vs_glsl.c) against the executor's own
 * transform, vertex for vertex.
 *
 * Fixed-function states and vertex programs, made up at random, go in as a
 * title's pushbuffer would deliver them. The executor offers each batch to the
 * back end below (Nv2aBackend.draw_raw), which runs it through the shader that
 * nv2a_vs_glsl() writes for it, keeps what comes out (transform feedback) and
 * declines. The executor then transforms the batch itself and hands it to
 * draw(), where the two are compared: positions, 1/w, colours and coordinates
 * to the last bit, and what goes through a square root, an exponential or a
 * light nearly so.
 *
 * Between two batches only a few registers change, and the back end re-reads
 * only what a serial says has changed, so a change that the executor fails to
 * report shows as a difference too. The pixel state offered with a batch has to
 * be the one draw() then gets.
 *
 * Needs an OpenGL 3.3 core context (any driver: a hidden window, nothing is
 * shown). Without one it exits with 77, which CTest reports as skipped.
 *
 * nv2a-vs-glsl-test [batches of each kind] [seed] */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_opengl.h>
#include <SDL_opengl_glext.h>

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_backend.h"

#define MEM_BYTES 0x40000u
static uint8_t s_mem[MEM_BYTES];

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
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

/* ---- OpenGL ------------------------------------------------------------- */
#define GL_FUNCTIONS(X) \
    X(GLenum, GetError, (void)) \
    X(void, Enable, (GLenum)) \
    X(void, GetIntegerv, (GLenum, GLint *)) \
    X(const GLubyte *, GetStringi, (GLenum, GLuint)) \
    X(const GLubyte *, GetString, (GLenum)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, TransformFeedbackVaryings, (GLuint, GLsizei, const GLchar *const *, GLenum)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, UseProgram, (GLuint)) \
    X(GLuint, GetUniformBlockIndex, (GLuint, const GLchar *)) \
    X(void, UniformBlockBinding, (GLuint, GLuint, GLuint)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, GetBufferSubData, (GLenum, GLintptr, GLsizeiptr, void *)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, VertexAttribIPointer, (GLuint, GLint, GLenum, GLsizei, const void *)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DisableVertexAttribArray, (GLuint)) \
    X(void, BeginTransformFeedback, (GLenum)) \
    X(void, EndTransformFeedback, (void)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, DrawElements, (GLenum, GLsizei, GLenum, const void *))
#define X(ret, name, args) static ret (APIENTRY *gl_##name) args;
GL_FUNCTIONS(X)
#undef X

static int s_fma;                  /* GL_ARB_gpu_shader5: division is exact */
static int s_bytes = 1;            /* normalised bytes arrive as c / 255, rounded */
static SDL_Window *s_window;
static SDL_GLContext s_context;

static void probe_bytes(void);

static int gl_start(void)
{
    GLint n = 0, i;
    GLuint vao;

    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("skipped: SDL: %s\n", SDL_GetError());
        return 0;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    s_window = SDL_CreateWindow("nv2a-vs-glsl-test", 0, 0, 16, 16,
                                SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    s_context = s_window ? SDL_GL_CreateContext(s_window) : NULL;
    if (!s_context) {
        printf("skipped: no OpenGL 3.3 core context: %s\n", SDL_GetError());
        return 0;
    }
#define X(ret, name, args) \
    if (!(*(void **)&gl_##name = SDL_GL_GetProcAddress("gl" #name))) { \
        printf("skipped: no gl" #name "\n"); return 0; }
    GL_FUNCTIONS(X)
#undef X
    gl_GetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (i = 0; i < n; i++)
        if (!strcmp((const char *)gl_GetStringi(GL_EXTENSIONS, (GLuint)i),
                    "GL_ARB_gpu_shader5"))
            s_fma = 1;
    gl_GenVertexArrays(1, &vao);
    gl_BindVertexArray(vao);
    gl_Enable(GL_RASTERIZER_DISCARD);
    probe_bytes();
    printf("%s, %s%s%s\n", (const char *)gl_GetString(GL_RENDERER),
           (const char *)gl_GetString(GL_VERSION),
           s_fma ? "" : "; no fused multiply-add: division compared loosely",
           s_bytes ? "" : "; byte attributes only as colours");
    return 1;
}

/* Does this driver's fetch make c / 255 of a normalised byte, rounded as the
 * CPU rounds it? (Mesa's llvmpipe multiplies by 1 / 255, a unit off for some.) */
static void probe_bytes(void)
{
    static const char *const src =
        "#version 330 core\nlayout(location=0) in vec4 a; out vec4 o;\n"
        "void main() { o = a; gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }\n";
    static const char *const name = "o";
    GLuint sh = gl_CreateShader(GL_VERTEX_SHADER), p = gl_CreateProgram(), b[2];
    uint8_t in[256];
    float out[256];
    int i;

    for (i = 0; i < 256; i++)
        in[i] = (uint8_t)i;
    gl_ShaderSource(sh, 1, &src, NULL);
    gl_CompileShader(sh);
    gl_AttachShader(p, sh);
    gl_TransformFeedbackVaryings(p, 1, &name, GL_INTERLEAVED_ATTRIBS);
    gl_LinkProgram(p);
    gl_GenBuffers(2, b);
    gl_BindBuffer(GL_ARRAY_BUFFER, b[0]);
    gl_BufferData(GL_ARRAY_BUFFER, sizeof in, in, GL_STATIC_DRAW);
    gl_EnableVertexAttribArray(0);
    gl_VertexAttribPointer(0, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, NULL);
    gl_BindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, b[1]);
    gl_BufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof out, NULL, GL_STREAM_READ);
    gl_BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b[1]);
    gl_UseProgram(p);
    gl_BeginTransformFeedback(GL_POINTS);
    gl_DrawArrays(GL_POINTS, 0, 64);
    gl_EndTransformFeedback();
    gl_GetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof out, out);
    for (i = 0; i < 256; i++)
        s_bytes &= out[i] == (float)i / 255.0f;
}

/* ---- the back end ------------------------------------------------------- */
typedef struct { float p[4], d0[4], d1[4], t[4][4], f; } Out;   /* p[3]: 1/w */

static int s_fail;
static uint32_t s_offered, s_drawn, s_checked, s_shaders;
static const char *s_what = "";              /* the batch, for a report */
static int s_loose_color, s_loose_tex[4], s_loose_fog;   /* not to the bit */

static struct {
    /* What the last serials stood for. */
    uint32_t pixel_serial, layout_serial, vs_serial, constants_serial;
    GLuint prog, vbo, ibo, ubo, tfb;
    Nv2aSurface surf;
    Nv2aRenderState rs;
    Nv2aTexture tex[4];
    int has_tex[4], textured, has_rc;
    Nv2aCombiner rc;
    uint32_t fog_color, clip_plane_mode;
    /* This batch, as triangles. */
    int offered;
    uint32_t n;
} s_be;
static uint32_t s_list[0x10000];
static Out s_gpu_out[0x10000];

static GLuint shader_program(const Nv2aVsKey *k)
{
    static const char *const names[] = { "oP", "oD0", "oD1", "oT0", "oT1", "oT2",
                                         "oT3", "oF" };
    static char text[0x10000], log[4096];
    const char *src[3];
    GLuint sh, p;
    GLint ok = 0;

    src[0] =
        "#version 330 core\n"
        "#extension GL_ARB_gpu_shader5 : enable\n"
        "#ifdef GL_ARB_gpu_shader5\n"
        "#define PRECISE precise\n"
        "#else\n"
        "#define PRECISE\n"
        "#endif\n";
    src[1] = text;
    src[2] =
        "out vec4 oP, oD0, oD1, oT0, oT1, oT2, oT3;\n"
        "out float oF;\n"
        "void main() {\n"
        "    vec4 P;\n"
        "    nv2a_vertex_stage(P, oD0, oD1, oF, oT0, oT1, oT2, oT3);\n"
        "    oP = vec4(P.xyz, nv_inv(P.w));\n"
        "    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);\n"
        "}\n";
    if (!nv2a_vs_glsl(k, text, sizeof text)) {
        printf("FAIL (%s): no shader for a key the executor offered\n", s_what);
        s_fail = 1;
        return 0;
    }
    sh = gl_CreateShader(GL_VERTEX_SHADER);
    gl_ShaderSource(sh, 3, src, NULL);
    gl_CompileShader(sh);
    gl_GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        gl_GetShaderInfoLog(sh, sizeof log, NULL, log);
        printf("FAIL (%s): the shader does not compile: %s\n%s\n", s_what, log, text);
        s_fail = 1;
        gl_DeleteShader(sh);
        return 0;
    }
    p = gl_CreateProgram();
    gl_AttachShader(p, sh);
    gl_TransformFeedbackVaryings(p, 8, names, GL_INTERLEAVED_ATTRIBS);
    gl_LinkProgram(p);
    gl_DeleteShader(sh);
    gl_GetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        gl_GetProgramInfoLog(p, sizeof log, NULL, log);
        printf("FAIL (%s): the shader does not link: %s\n", s_what, log);
        s_fail = 1;
        gl_DeleteProgram(p);
        return 0;
    }
    gl_UniformBlockBinding(p, gl_GetUniformBlockIndex(p, "Nv2aXf"), 0);
    s_shaders++;
    return p;
}

/* The arrays as nv2a_vs_glsl.h wants them. */
static void set_arrays(const Nv2aRawBatch *b)
{
    GLsizei st = (GLsizei)b->stride;
    GLuint i;

    for (i = 0; i < 16; i++) {
        const Nv2aRawAttr *a = &b->attr[i];
        const void *off = (const void *)(uintptr_t)a->offset;
        if (!a->size) {
            gl_DisableVertexAttribArray(i);
            continue;
        }
        gl_EnableVertexAttribArray(i);
        switch (a->type) {
        case 0:  gl_VertexAttribPointer(i, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, st, off); break;
        case 2:  gl_VertexAttribPointer(i, a->size, GL_FLOAT, GL_FALSE, st, off); break;
        case 4:  gl_VertexAttribPointer(i, a->size, GL_UNSIGNED_BYTE, GL_TRUE, st, off); break;
        case 6:  gl_VertexAttribIPointer(i, 1, GL_INT, st, off); break;
        default: gl_VertexAttribPointer(i, a->size, GL_SHORT, GL_FALSE, st, off); break;
        }
    }
}

/* A batch's triangles as indices, relative to its first vertex. */
static uint32_t as_triangles(const Nv2aRawBatch *b)
{
    uint32_t i, n = 0, k = b->index_count;
#define IX(j) ((b->indices ? b->indices[j] : b->first + (j)) - b->first)
    for (i = 0; i + 2 < k; i += b->prim == 5 ? 3 : 1) {
        uint32_t v0 = i, v1 = i + 1;
        if (b->prim == 7)
            v0 = 0;
        else if (b->prim == 6 && (i & 1))
            v0 = i + 1, v1 = i;
        /* The executor leaves out a triangle that names a vertex twice. */
        if (IX(v0) == IX(v1) || IX(v1) == IX(i + 2) || IX(v0) == IX(i + 2))
            continue;
        s_list[n++] = IX(v0);
        s_list[n++] = IX(v1);
        s_list[n++] = IX(i + 2);
    }
#undef IX
    return n;
}

static int be_draw_raw(const Nv2aRawBatch *b)
{
    int s;

    s_offered++;
    s_be.offered = 1;
    if (b->vs_serial != s_be.vs_serial) {
        if (s_be.prog)
            gl_DeleteProgram(s_be.prog);
        if (b->vs_hash != nv2a_vs_key_hash(b->vs)) {
            printf("FAIL (%s): vs_hash is not the key's hash\n", s_what);
            s_fail = 1;
        }
        s_be.prog = shader_program(b->vs);
        s_be.vs_serial = b->vs_serial;
    }
    if (!s_be.prog)
        return 0;
    if (b->pixel_serial != s_be.pixel_serial) {
        s_be.pixel_serial = b->pixel_serial;
        s_be.surf = *b->surface;
        s_be.rs = *b->pixel->state;
        s_be.textured = b->pixel->texture != NULL;
        for (s = 0; s < 4; s++) {
            s_be.has_tex[s] = b->pixel->textures[s] != NULL;
            if (s_be.has_tex[s])
                s_be.tex[s] = *b->pixel->textures[s];
        }
        s_be.has_rc = b->pixel->combiner != NULL;
        if (s_be.has_rc)
            s_be.rc = *b->pixel->combiner;
        s_be.fog_color = b->pixel->fog_color;
        s_be.clip_plane_mode = b->pixel->clip_plane_mode;
    }
    s_be.n = as_triangles(b);
    if (!s_be.n)
        return 0;

    gl_BindBuffer(GL_ARRAY_BUFFER, s_be.vbo);
    gl_BufferData(GL_ARRAY_BUFFER, b->vertex_bytes, b->vertices, GL_STREAM_DRAW);
    if (b->layout_serial != s_be.layout_serial) {
        s_be.layout_serial = b->layout_serial;
        set_arrays(b);
    }
    gl_BindBuffer(GL_ELEMENT_ARRAY_BUFFER, s_be.ibo);
    gl_BufferData(GL_ELEMENT_ARRAY_BUFFER, s_be.n * 4, s_list, GL_STREAM_DRAW);
    if (b->constants_serial != s_be.constants_serial) {
        static float ub[2 + 192 + 16][4];
        size_t n = b->vs->constants;
        s_be.constants_serial = b->constants_serial;
        memcpy(ub, b->head, 32);
        memcpy(ub + 2, b->constants, n * 16);
        memcpy(ub + 2 + n, b->current, 16 * 16);
        gl_BindBuffer(GL_UNIFORM_BUFFER, s_be.ubo);
        gl_BufferData(GL_UNIFORM_BUFFER, sizeof ub, ub, GL_STREAM_DRAW);
    }
    gl_BindBufferBase(GL_UNIFORM_BUFFER, 0, s_be.ubo);
    gl_BindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, s_be.tfb);
    gl_BufferData(GL_TRANSFORM_FEEDBACK_BUFFER, s_be.n * sizeof(Out), NULL, GL_STREAM_READ);
    gl_BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, s_be.tfb);
    gl_UseProgram(s_be.prog);
    gl_BeginTransformFeedback(GL_POINTS);
    gl_DrawElements(GL_POINTS, (GLsizei)s_be.n, GL_UNSIGNED_INT, NULL);
    gl_EndTransformFeedback();
    gl_GetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, s_be.n * sizeof(Out), s_gpu_out);
    return 0;                                 /* now the executor's turn */
}

static int same(float a, float b, float loose)
{
    if (a == b)
        return 1;                             /* and 0 is -0 */
    return loose > 0.0f && fabsf(a - b) <= loose * (1.0f + fabsf(a));
}

static uint32_t pack(const float c[4])
{
    int k[4], i;
    for (i = 0; i < 4; i++)
        k[i] = (int)floorf(c[i] * 255.0f + 0.5f);
    return (uint32_t)k[3] << 24 | (uint32_t)k[0] << 16 | (uint32_t)k[1] << 8 | (uint32_t)k[2];
}

static int color_near(uint32_t a, uint32_t b, int by)
{
    int i;
    for (i = 0; i < 32; i += 8)
        if (abs((int)((a >> i) & 255) - (int)((b >> i) & 255)) > by)
            return 0;
    return 1;
}

#define PIXEL_CHECK(c) do { if (!(c)) { \
    printf("FAIL (%s): pixel state differs: %s\n", s_what, #c); s_fail = 1; } } while (0)

static void be_draw(const Nv2aSurface *surf, const Nv2aBatch *b)
{
    /* A division without a fused multiply-add may be a unit or two off. */
    const float div = s_fma ? 0.0f : 4e-6f;
    uint32_t i;
    int s, j, told = 0;

    s_drawn++;
    if (!s_be.offered || !s_be.prog)
        return;
    if (b->count != s_be.n) {
        printf("FAIL (%s): %u vertices offered, %u drawn\n", s_what, s_be.n, b->count);
        s_fail = 1;
        return;
    }
    PIXEL_CHECK(memcmp(surf, &s_be.surf, sizeof *surf) == 0);
    PIXEL_CHECK(memcmp(b->state, &s_be.rs, sizeof s_be.rs) == 0);
    PIXEL_CHECK((b->texture != NULL) == s_be.textured);
    PIXEL_CHECK((b->combiner != NULL) == s_be.has_rc);
    if (b->combiner && s_be.has_rc)
        PIXEL_CHECK(memcmp(b->combiner, &s_be.rc, sizeof s_be.rc) == 0);
    PIXEL_CHECK(b->fog_color == s_be.fog_color);
    PIXEL_CHECK(b->clip_plane_mode == s_be.clip_plane_mode);
    for (s = 0; s < 4; s++) {
        PIXEL_CHECK((b->textures[s] != NULL) == s_be.has_tex[s]);
        if (b->textures[s] && s_be.has_tex[s])
            PIXEL_CHECK(memcmp(b->textures[s], &s_be.tex[s], sizeof s_be.tex[s]) == 0);
    }

    for (i = 0; i < b->count && !told; i++) {
        const Nv2aVertex *c = &b->vertices[i];
        const Out *g = &s_gpu_out[i];

        s_checked++;
        if (!same(c->x, g->p[0], div) || !same(c->y, g->p[1], div)
                || !same(c->z, g->p[2], div) || !same(c->rhw, g->p[3], div)) {
            printf("FAIL (%s): vertex %u: position CPU %.9g %.9g %.9g 1/w %.9g,"
                   " GPU %.9g %.9g %.9g 1/w %.9g\n", s_what, i, c->x, c->y, c->z,
                   c->rhw, g->p[0], g->p[1], g->p[2], g->p[3]);
            told = 1;
        }
        if (!color_near(c->diffuse, pack(g->d0), s_loose_color)
                || !color_near(c->specular, pack(g->d1), s_loose_color)) {
            printf("FAIL (%s): vertex %u: colours CPU %08X %08X, GPU %08X %08X\n",
                   s_what, i, c->diffuse, c->specular, pack(g->d0), pack(g->d1));
            told = 1;
        }
        if (!same(c->fogf, g->f, s_loose_fog ? 1e-4f : 0.0f)) {
            printf("FAIL (%s): vertex %u: fog CPU %.9g, GPU %.9g\n", s_what, i, c->fogf, g->f);
            told = 1;
        }
        for (s = 0; s < 4 && !told; s++)
            for (j = 0; j < 4; j++)
                if (!same(c->st[s][j], g->t[s][j], s_loose_tex[s] ? 1e-3f : div)) {
                    printf("FAIL (%s): vertex %u: stage %d coordinate %d CPU %.9g, GPU %.9g\n",
                           s_what, i, s, j, c->st[s][j], g->t[s][j]);
                    told = 1;
                }
    }
    s_fail |= told;
}

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    (void)s; (void)rs; (void)flags; (void)argb; (void)zstencil;
}
static void be_flip(void) {}
static const Nv2aBackend s_backend = { be_clear, be_draw, be_flip, 0, be_draw_raw };

/* ---- driving the executor ---------------------------------------------- */
extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static void mf(uint32_t method, float f) { uint32_t u; memcpy(&u, &f, 4); m(method, u); }

static uint32_t s_rng = 1;
static uint32_t rnd(uint32_t n)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (s_rng >> 3) % n;
}
/* Between lo and hi, in 4096 steps. */
static float rf(float lo, float hi) { return lo + (hi - lo) * (float)rnd(4097) / 4096.0f; }
static float rf_not0(float hi) { float f = rf(0.1f, hi); return rnd(2) ? f : -f; }

/* ---- vertices ----------------------------------------------------------- */
#define VERTICES 96u
static struct { uint32_t type, size, offset; } s_at[16];   /* size 0: no array */
static uint32_t s_base, s_stride;
static float s_reach;               /* how far positions go from the origin */

/* A format from the list. Bytes only where the driver converts them exactly,
 * or for a colour, which ends up as bytes again. */
static const uint8_t *format(const uint8_t (*t)[2], uint32_t n, int color)
{
    const uint8_t *f;
    do
        f = t[rnd(n)];
    while ((f[0] == 0 || f[0] == 4) && !s_bytes && !color);
    return f;
}

static uint32_t elem_bytes(uint32_t type, uint32_t size)
{
    return type == 0 || type == 6 ? 4 : type == 4 ? (size + 3) & ~3u
         : type == 2 ? 4 * size : (2 * size + 3) & ~3u;
}

static void put(uint32_t at, const void *p, uint32_t n) { memcpy(s_mem + at, p, n); }

static void fill(uint32_t a, uint32_t v, int small)
{
    uint32_t at = s_base + v * s_stride + s_at[a].offset, i, u;
    uint32_t n = s_at[a].size;
    float f;
    int16_t h;

    switch (s_at[a].type) {
    case 2:
        for (i = 0; i < n; i++) {
            f = a == 0 && i == 3 ? 1.0f : rf(-10.0f, 10.0f);
            put(at + 4 * i, &f, 4);
        }
        break;
    case 1: case 5:
        for (i = 0; i < n; i++) {
            h = (int16_t)(small && s_at[a].type == 5 ? (int)rnd(81) - 40
                                                     : (int)rnd(65536) - 32768);
            put(at + 2 * i, &h, 2);
        }
        break;
    default:
        u = rnd(65536) << 16 | rnd(65536);
        put(at, &u, 4);
        break;
    }
}

/* A new layout, `want` saying which attributes might have an array. */
static void random_layout(uint32_t want, int program)
{
    static const uint8_t pos[][2] = { {2, 3}, {2, 3}, {2, 3}, {2, 4}, {5, 3}, {1, 3} };
    static const uint8_t nrm[][2] = { {2, 3}, {6, 1}, {6, 1}, {1, 3} };
    static const uint8_t col[][2] = { {0, 4}, {0, 4}, {4, 4}, {4, 3}, {2, 4} };
    static const uint8_t any[][2] = { {2, 2}, {2, 2}, {2, 3}, {2, 4}, {2, 1}, {5, 2},
                                      {1, 2}, {1, 4}, {4, 4}, {0, 4}, {6, 1} };
    uint32_t a, v, off = 0;

    s_base = 0x4000 + 4 * rnd(64);
    for (a = 0; a < 16; a++) {
        const uint8_t *t = a == 0 ? format(pos, program ? 4 : 6, 0)
                         : a == 2 ? format(nrm, 4, 0)
                         : a == 3 || a == 4 ? format(col, 5, !program)
                         : format(any, 11, 0);
        s_at[a].size = 0;
        if (a && (!(want & (1u << a)) || rnd(3) == 0))
            continue;
        s_at[a].type = t[0];
        s_at[a].size = t[1];
        s_at[a].offset = off;
        off += elem_bytes(t[0], t[1]);
    }
    s_stride = off + 4 * rnd(3);
    s_reach = s_at[0].type == 2 ? 10.0f : s_at[0].type == 5 ? 32768.0f : 1.0f;
    /* Now and then the last set of coordinates lies past the end of the
     * vertex, in the next one's position, as Tony Hawk's Underground has it. */
    if (s_at[0].type == 2 && rnd(6) == 0) {
        s_at[12].type = 2;
        s_at[12].size = 2;
        s_at[12].offset = s_stride;
    }
    for (a = 0; a < 16; a++) {
        if (s_at[a].size) {
            m(0x1720 + 4 * a, s_base + s_at[a].offset);
            m(0x1760 + 4 * a, s_at[a].type | s_at[a].size << 4 | s_stride << 8);
        } else {
            /* Off: size 0, and either nothing else or an address left behind,
             * which still counts as an array to some of the executor's rules. */
            int left = rnd(2) != 0;
            m(0x1720 + 4 * a, left ? s_base : 0);
            m(0x1760 + 4 * a, 2 | (left ? s_stride << 8 : 0));
        }
    }
    for (v = 0; v <= VERTICES; v++)
        for (a = 0; a < 16; a++)
            if (s_at[a].size && s_at[a].offset < s_stride)
                fill(a, v, program);
}

/* Triangles, a fan, quads or a quad strip, with or without indices. */
static void draw(void)
{
    static const uint32_t prims[] = { 5, 5, 5, 5, 5, 6, 7, 8, 9, 10 };
    uint32_t prim = prims[rnd(10)], n = 3 * (1 + rnd(VERTICES / 3)), i;
    uint32_t offered = s_offered, drawn = s_drawn, expect;

    s_be.offered = 0;
    m(0x17FC, prim);
    switch (rnd(3)) {
    case 0:
        m(0x1810, rnd(VERTICES - n + 1) | (n - 1) << 24);
        break;
    case 1:
        for (i = 0; i + 1 < n; i += 2)
            m(0x1800, rnd(VERTICES) | rnd(VERTICES) << 16);
        if (n & 1)
            m(0x1808, rnd(VERTICES));
        break;
    default:
        for (i = 0; i < n; i++)
            m(0x1808, rnd(VERTICES));
        break;
    }
    m(0x17FC, 0);
    /* A strip is only offered as the hardware winds it. */
    expect = prim != 6 || getenv("RECOMP_STRIP_ALT_WINDING") != NULL;
    if ((prim == 8 || prim == 9) && n < 4)
        expect = 0;                           /* not one whole quad */
    if (n >= 3 && s_offered != offered + expect) {
        printf("FAIL (%s): prim %u, %u indices: offered %u times\n", s_what, prim, n,
               s_offered - offered);
        s_fail = 1;
    }
    if (s_be.offered && s_drawn != drawn + (s_be.n != 0)) {
        printf("FAIL (%s): prim %u, %u indices: drawn %u times\n", s_what, prim, n,
               s_drawn - drawn);
        s_fail = 1;
    }
}

/* ---- the state both kinds of vertex stage share --------------------------- */
static void surface(void)
{
    static const uint32_t aa[] = { 0x0008, 0x0008, 0x1008, 0x2008 };
    m(0x0208, aa[rnd(4)]);
    m(0x0200, 640u << 16);
    m(0x0204, 480u << 16);
    m(0x020C, 5120);
    m(0x0210, 0x20000);
}

static void fog(void)
{
    switch (rnd(3)) {
    case 0: m(0x02A4, rnd(3) != 0); break;
    case 1: m(0x029C, 0x800 + rnd(5)); break;
    default:
        mf(0x09C0, rf(1.0f, 2.0f));
        mf(0x09C4, rf(-0.05f, 0.05f));
        break;
    }
}

/* Registers of the pixel side: only that the two paths report the same. */
static void pixel_state(void)
{
    uint32_t s = rnd(4), i;

    switch (rnd(6)) {
    case 0:
        m(0x0304, rnd(2));                    /* blend */
        m(0x0344, 0x302);
        m(0x0348, 0x303 - rnd(3));
        break;
    case 1:
        m(0x0300, rnd(2));                    /* alpha test */
        m(0x0340, rnd(256));
        break;
    case 2:
        m(0x030C, rnd(2));                    /* depth */
        m(0x0354, 0x200 + rnd(8));
        m(0x035C, rnd(2));
        break;
    case 3:
        for (i = 0; i < 4; i++) {             /* combiners */
            m(0x0AC0 + 4 * i, rnd(65536) << 16 | rnd(65536));
            m(0x0A60 + 4 * i, rnd(65536) << 16 | rnd(65536));
        }
        m(0x1E60, 1 + rnd(4));
        break;
    case 4:                                   /* a texture: on or off, its size */
        m(0x1B00 + 64 * s, 0x30000 + 0x80 * rnd(8));
        m(0x1B04 + 64 * s, 0x0001062Au | (3 + rnd(4)) << 20 | (3 + rnd(4)) << 24);
        m(0x1B0C + 64 * s, rnd(3) ? 0x4003FFC0u : 0);
        break;
    default:
        m(0x02A8, rnd(65536) << 16 | rnd(65536));   /* fog colour */
        break;
    }
}

/* ---- fixed function ------------------------------------------------------- */
static int s_mode[4][4], s_lit;

static void composite(void)
{
    uint32_t i, k;

    for (i = 0; i < 4; i++) {
        float reach = i == 0 ? 300.0f : i == 1 ? 200.0f : i == 2 ? 0.3f : 0.6f;
        for (k = 0; k < 3; k++)
            mf(0x0680 + 4 * (4 * i + k), rf(-reach, reach) / s_reach);
    }
    /* w stays in front of the viewer, and z of the near plane. */
    mf(0x0680 + 4 * 3, rf(-100.0f, 100.0f));
    mf(0x0680 + 4 * 7, rf(-100.0f, 100.0f));
    mf(0x0680 + 4 * 11, rf(1.0f, 3.0f));
    mf(0x0680 + 4 * 15, rf(2.0f, 40.0f));
}

static void texgen(void)
{
    static const uint32_t gen[] = { 0, 0x2400, 0x2401, 0x2402, 0x8511, 0x8512 };
    uint32_t s = rnd(4), how = rnd(6), all = rnd(6), j, c;

    for (j = 0; j < 4; j++) {
        if (how < 4) {                        /* off, one mode, or a mix */
            uint32_t mode = how == 0 ? 0 : how == 1 ? all : rnd(6);
            s_mode[s][j] = (int)mode;
            m(0x03C0 + 16 * s + 4 * j, gen[mode]);
        } else {
            for (c = 0; c < 4; c++)
                mf(0x0840 + 64 * s + 16 * j + 4 * c,
                   rf(-2.0f, 2.0f) / (c < 3 ? s_reach : 1.0f));
        }
    }
}

static void texture_matrix(void)
{
    uint32_t s = rnd(4), i;

    if (rnd(2))
        m(0x0420 + 4 * s, rnd(2));
    else
        for (i = 0; i < 16; i++)
            mf(0x06C0 + 64 * s + 4 * i, rf(-2.0f, 2.0f));
}

static void lights(void)
{
    uint32_t l, i;

    switch (rnd(4)) {
    case 0:
        s_lit = rnd(4) != 0;
        m(0x0314, (uint32_t)s_lit);
        break;
    case 1:
        m(0x03BC, rnd(65536));                /* light mask, 2 bits each */
        break;
    case 2:
        m(0x0298, rnd(64));                   /* colour material */
        for (i = 0; i < 3; i++) {
            mf(0x0A10 + 4 * i, rf(0.0f, 0.3f));
            mf(0x03A8 + 4 * i, rf(0.0f, 0.3f));
        }
        mf(0x03B4, rf(0.0f, 1.0f));
        break;
    default:                                  /* dim ones, so eight add up */
        l = 0x1000 + 0x80 * rnd(8);
        for (i = 0; i < 3; i++) {
            mf(l + 4 * i, rf(0.0f, 0.05f));
            mf(l + 0x0C + 4 * i, rf(0.0f, 0.4f));
            mf(l + 0x34 + 4 * i, rf(-1.0f, 1.0f));
            mf(l + 0x5C + 4 * i, rf(-20.0f, 20.0f));
        }
        mf(l + 0x24, rnd(4) ? rf(5.0f, 60.0f) : 0.0f);
        mf(l + 0x68, rf(0.1f, 1.0f));
        mf(l + 0x6C, rf(0.0f, 0.1f));
        mf(l + 0x70, rf(0.0f, 0.01f));
        break;
    }
}

static void model_view(void)
{
    uint32_t i, k;

    for (i = 0; i < 3; i++) {
        for (k = 0; k < 3; k++)
            mf(0x0480 + 4 * (4 * i + k), rf(-1.0f, 1.0f) * (s_reach > 10.0f ? 10.0f / s_reach : 1.0f));
        mf(0x0480 + 4 * (4 * i + 3), rf(-5.0f, 5.0f));
    }
    for (k = 0; k < 4; k++)
        mf(0x0480 + 4 * (12 + k), k == 3);
}

static void viewport(void)
{
    mf(0x0A20, rf(200.0f, 440.0f));
    mf(0x0A24, rf(150.0f, 330.0f));
    mf(0x0A28, rnd(3) ? 0.0f : rf(0.0f, 0.5f));
}

static void current(void)
{
    uint32_t a, k;
    for (a = 1; a < 16; a++)
        for (k = 0; k < 4; k++)
            mf(0x1A00 + 16 * a + 4 * k, rf_not0(2.0f));
}

/* What of a fixed-function vertex cannot be the same to the bit. */
static void ffp_loose(void)
{
    int s, j;

    s_loose_color = s_lit;
    s_loose_fog = 1;
    for (s = 0; s < 4; s++)
        for (s_loose_tex[s] = 0, j = 0; j < 4; j++)
            s_loose_tex[s] |= s_mode[s][j] >= 3;
}

static void fixed_function(int batches)
{
    int i, k;
    static char what[64];

    m(0x1E94, 0);                             /* TRANSFORM_EXECUTION_MODE: fixed */
    surface();
    random_layout(0x1E1C, 0);
    composite();
    model_view();
    viewport();
    for (i = 0; i < batches && !s_fail; i++) {
        for (k = rnd(3) ? 1 : (int)rnd(5); k > 0; k--)
            switch (rnd(14)) {
            case 0: random_layout(0x1E1C, 0); composite(); break;
            case 1: composite(); break;
            case 2: model_view(); break;
            case 3: viewport(); break;
            case 4: case 5: case 12: case 13: lights(); break;
            case 6: texgen(); break;
            case 7: texture_matrix(); break;
            case 8: fog(); break;
            case 9: current(); break;
            case 10: surface(); break;
            default: pixel_state(); break;
            }
        ffp_loose();
        snprintf(what, sizeof what, "fixed function, batch %d", i);
        s_what = what;
        draw();
    }
}

/* ---- vertex programs -------------------------------------------------------- */
enum { TEMP = 1, INPUT = 2, CONST = 3 };
typedef struct { uint32_t mux, reg, neg, swz; } Arg;
#define XYZW 0x1Bu

typedef struct {
    uint32_t mac, ilu;
    Arg a, b, c;
    uint32_t input, constant, relative;
    uint32_t dst, mac_mask, ilu_mask;         /* a temp, x = 8 ... w = 1 */
    uint32_t out, out_mask, out_ilu;
    uint32_t final;
} Ins;

static uint32_t s_code[136][4], s_len;

static void emit(const Ins *i)
{
    uint32_t *w = s_code[s_len++];

    w[0] = 0;
    w[1] = i->ilu << 25 | i->mac << 21 | i->constant << 13 | i->input << 9
         | i->a.neg << 8 | i->a.swz;
    w[2] = i->a.reg << 28 | i->a.mux << 26 | i->b.neg << 25 | i->b.swz << 17
         | i->b.reg << 13 | i->b.mux << 11 | i->c.neg << 10 | i->c.swz << 2
         | i->c.reg >> 2;
    w[3] = (i->c.reg & 3) << 30 | i->c.mux << 28 | i->mac_mask << 24 | i->dst << 20
         | i->ilu_mask << 16 | i->out_mask << 12 | 1u << 11 | i->out << 3
         | i->out_ilu << 2 | i->relative << 1 | i->final;
}

static Arg arg(uint32_t mux, uint32_t reg, uint32_t swz)
{
    Arg a = { mux, reg, 0, swz };
    return a;
}

static Arg random_arg(int bounded)
{
    Arg a = { bounded ? INPUT + rnd(2) : TEMP + rnd(3), rnd(13), rnd(2), 0 };
    a.swz = rnd(3) ? rnd(256) : XYZW;
    return a;
}

/* Anything whose result a GPU has to get right to the bit. Values stay finite:
 * a product has an input or a constant for one factor, and only constants,
 * none of them 0, are divided by. */
static void random_instruction(void)
{
    static const uint32_t outs[] = { 3, 4, 9, 10, 11, 12, 9, 10, 11, 12, 1, 5 };
    Ins i;

    memset(&i, 0, sizeof i);
    i.mac = rnd(14);
    i.ilu = i.mac == 0 ? 1 + rnd(3) : rnd(3) ? 0 : 1 + rnd(3);
    i.a = random_arg(0);
    i.b = random_arg(1);
    i.c = random_arg(i.ilu == 2 || i.ilu == 3);
    if (i.ilu == 2 || i.ilu == 3)
        i.c.mux = CONST;
    if (i.mac == 13)
        i.a = arg(CONST, 0, XYZW);            /* a0: -1, 0 or 1 */
    i.input = rnd(16);
    i.constant = 4 + rnd(44);
    i.relative = rnd(4) == 0;
    i.dst = rnd(3) ? 2 + rnd(10) : 13 + rnd(3);
    i.mac_mask = rnd(16);
    i.ilu_mask = rnd(16);
    if (rnd(3) == 0) {
        i.out = outs[rnd(12)];
        i.out_mask = 1 + rnd(15);
        i.out_ilu = i.ilu && rnd(2);
    }
    emit(&i);
}

/* An approximate function's result in T0, of the constant c[2] or a colour. */
static void approximate_instruction(uint32_t ilu)
{
    Ins i;

    memset(&i, 0, sizeof i);
    i.ilu = ilu;
    i.c = rnd(2) ? arg(CONST, 0, XYZW) : arg(INPUT, 0, XYZW);
    i.constant = 4 + rnd(44);
    i.input = 3;
    i.out = 9;
    i.out_mask = 15;
    i.out_ilu = 1;
    emit(&i);
}

/* The position the way D3D's own programs end: four dp4s, then the epilogue
 * that divides by w and applies the viewport. */
static void epilogue(void)
{
    uint32_t k;
    Ins i;

    for (k = 0; k < 4; k++) {
        memset(&i, 0, sizeof i);
        i.mac = 7;                            /* dp4 oPos.k, v0, c[96 + k] */
        i.a = arg(INPUT, 0, XYZW);
        i.b = arg(CONST, 0, XYZW);
        i.constant = 96 + k;
        i.out_mask = 8 >> k;
        emit(&i);
    }
    memset(&i, 0, sizeof i);                  /* mul oPos.xyz, r12, c[58] */
    i.mac = 2;                                /* + rcc r1.x, r12.w */
    i.ilu = 3;
    i.a = arg(TEMP, 12, XYZW);
    i.b = arg(CONST, 0, XYZW);
    i.c = arg(TEMP, 12, 0xFF);
    i.constant = 58;
    i.out_mask = 14;
    i.ilu_mask = 8;
    emit(&i);
    memset(&i, 0, sizeof i);                  /* mad oPos.xyz, r12, r1.x, c[59] */
    i.mac = 4;
    i.a = arg(TEMP, 12, XYZW);
    i.b = arg(TEMP, 1, 0);
    i.c = arg(CONST, 0, XYZW);
    i.constant = 59;
    i.out_mask = 14;
    i.final = 1;
    emit(&i);
}

static void load_program(void)
{
    uint32_t at = rnd(136 - s_len + 1), i, k;

    m(0x1E9C, at);
    for (i = 0; i < s_len; i++)
        for (k = 0; k < 4; k++)
            m(0x0B00 + 4 * k, s_code[i][k]);
    m(0x1EA0, at);
}

static void constant(uint32_t at, float x, float y, float z, float w)
{
    m(0x1EA4, at);
    mf(0x0B80, x); mf(0x0B84, y); mf(0x0B88, z); mf(0x0B8C, w);
}

static void random_constants(int all)
{
    uint32_t i;

    for (i = all ? 0 : 2 + rnd(46); i < 52; i += all ? 1 : 52)
        constant(i, rf_not0(1.5f), rf_not0(1.5f), rf_not0(1.5f), rf_not0(1.5f));
}

static void program_position(void)
{
    uint32_t i;
    float d[4] = { rf(-1.0f, 1.0f), rf(-1.0f, 1.0f), rf(1.0f, 3.0f), rf(2.0f, 40.0f) };

    for (i = 0; i < 4; i++) {
        float r = (i < 2 ? 2.0f : i == 2 ? 0.3f : 0.6f) / s_reach;
        constant(96 + i, rf(-r, r), rf(-r, r), rf(-r, r), d[i]);
    }
}

static void program_viewport(void)
{
    mf(0x0AF0, rf(200.0f, 320.0f));           /* c[58]: scale */
    mf(0x0AF4, rf(-240.0f, -150.0f));
    mf(0x0AF8, rf(0.5f, 1.0f));
    mf(0x0AFC, 0.0f);
    viewport();                               /* c[59]: offset */
}

static void programs(int batches)
{
    static char what[64];
    int i, k, loose = 0;

    m(0x1E94, 2);                             /* TRANSFORM_EXECUTION_MODE: program */
    surface();
    random_layout(0xFFFE, 1);
    random_constants(1);
    program_position();
    program_viewport();
    current();
    for (i = 0; i < batches && !s_fail; i++) {
        if (i == 0 || rnd(3) == 0) {
            s_len = 0;
            loose = rnd(6) == 0;
            if (loose)
                approximate_instruction(4 + rnd(4));
            for (k = loose ? 0 : (int)rnd(12); k > 0; k--)
                random_instruction();
            epilogue();
            load_program();
        }
        for (k = rnd(3) ? 1 : (int)rnd(5); k > 0; k--)
            switch (rnd(9)) {
            case 0: random_layout(0xFFFE, 1); program_position(); break;
            case 1: program_position(); break;
            case 2: program_viewport(); break;
            case 3: random_constants(1); break;
            case 4: random_constants(0); break;
            case 5: fog(); break;
            case 6: current(); break;
            case 7: surface(); break;
            default: pixel_state(); break;
            }
        s_loose_color = 0;
        s_loose_fog = 1;
        s_loose_tex[0] = loose;
        s_loose_tex[1] = s_loose_tex[2] = s_loose_tex[3] = 0;
        snprintf(what, sizeof what, "vertex program, batch %d", i);
        s_what = what;
        draw();
    }

    /* A position given in surface pixels, its w 0 or infinite: w is 1. And the
     * program never reads c[59], so what is there is not its near plane: nothing
     * in front of 0.4 is cut away. */
    mf(0x0A28, 0.4f);
    for (i = 0; i < 2 && !s_fail; i++) {
        static const float p[3][3] = { { 10, 10, 0.5f }, { 600, 20, 0.25f }, { 30, 400, 0 } };
        const float w = i ? INFINITY : 0.0f;
        Ins mov;

        s_len = 0;
        memset(&mov, 0, sizeof mov);
        mov.mac = 1;                          /* mov oPos, v0 */
        mov.a = arg(INPUT, 0, XYZW);
        mov.out_mask = 15;
        mov.final = 1;
        emit(&mov);
        load_program();
        for (k = 0; k < 16; k++)
            m(0x1760 + 4 * (uint32_t)k, 2);
        m(0x1720, 0x4000);
        m(0x1760, 2 | 4 << 4 | 16 << 8);
        for (k = 0; k < 3; k++) {
            put(0x4000 + 16 * (uint32_t)k, p[k], 12);
            put(0x400C + 16 * (uint32_t)k, &w, 4);
        }
        s_what = i ? "a position with infinite w" : "a position with w 0";
        s_loose_tex[0] = 0;
        s_be.offered = 0;
        m(0x17FC, 5); m(0x1810, 2u << 24); m(0x17FC, 0);
        if (!s_be.offered || s_be.n != 3 || s_gpu_out[0].p[3] != 1.0f) {
            printf("FAIL (%s): not drawn as w = 1\n", s_what);
            s_fail = 1;
        }
    }
}

/* ---- the generator's own limits, and the key ------------------------------- */
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)

static void generator(void)
{
    static char text[0x10000];
    static Nv2aVsKey k, j;
    size_t n;

    memset(&k, 0, sizeof k);
    s_len = 0;
    epilogue();
    k.program = 1;
    k.arrays = 1;
    k.count = (uint16_t)s_len;
    memcpy(k.code, s_code, s_len * sizeof s_code[0]);
    nv2a_vs_key_finish(&k);
    CHECK(k.constants == 100);                /* c[99] is the last it reads */
    n = nv2a_vs_glsl(&k, text, sizeof text);
    CHECK(n > 0 && n < sizeof text && strlen(text) == n);
    CHECK(nv2a_vs_glsl(&k, text, n) == 0);    /* does not fit */
    CHECK(nv2a_vs_glsl(&k, text, n + 1) == n);

    j = k;
    CHECK(nv2a_vs_key_equal(&j, &k) && nv2a_vs_key_hash(&j) == nv2a_vs_key_hash(&k));
    j.code[0][1] ^= 1u << 13;                 /* another constant */
    CHECK(!nv2a_vs_key_equal(&j, &k) && nv2a_vs_key_hash(&j) != nv2a_vs_key_hash(&k));
    j = k;
    j.packed = 1;
    CHECK(!nv2a_vs_key_equal(&j, &k) && nv2a_vs_key_hash(&j) != nv2a_vs_key_hash(&k));
    j = k;                                    /* past `count` nothing matters */
    j.code[j.count][1] = 0xFFFFFFFFu;
    CHECK(nv2a_vs_key_equal(&j, &k) && nv2a_vs_key_hash(&j) == nv2a_vs_key_hash(&k));

    j = k;                                    /* no FINAL instruction */
    j.code[j.count - 1][3] &= ~1u;
    CHECK(nv2a_vs_glsl(&j, text, sizeof text) == 0);
    j = k;                                    /* writes c[] */
    j.code[0][3] &= ~(1u << 11);
    CHECK(nv2a_vs_glsl(&j, text, sizeof text) == 0);
    j = k;                                    /* reads c[] through a0: all of it */
    j.code[0][3] |= 2u;
    nv2a_vs_key_finish(&j);
    CHECK(j.constants == 192);
}

int main(int argc, char **argv)
{
    int batches = argc > 1 ? atoi(argv[1]) : 400;

    if (argc > 2)
        s_rng = (uint32_t)strtoul(argv[2], NULL, 0) | 1u;
    generator();
    if (!gl_start())
        return s_fail ? 1 : 77;
    gl_GenBuffers(1, &s_be.vbo);
    gl_GenBuffers(1, &s_be.ibo);
    gl_GenBuffers(1, &s_be.ubo);
    gl_GenBuffers(1, &s_be.tfb);
    s_be.pixel_serial = s_be.layout_serial = s_be.vs_serial = s_be.constants_serial = ~0u;
    nv2a_backend_register(&s_backend);
    fixed_function(batches);
    programs(batches);
    CHECK(gl_GetError() == GL_NO_ERROR);
    if (!s_fail)
        printf("nv2a vertex stage as GLSL: ok (%u batches, %u vertices, %u shaders)\n",
               s_offered, s_checked, s_shaders);
    SDL_GL_DeleteContext(s_context);
    SDL_DestroyWindow(s_window);
    SDL_Quit();
    return s_fail;
}
