/* ps_glsl_test.c -- the pixel stage's shaders (src/gpu/gl_programs.c and
 * ps_glsl.c), one register-combiner setup at a time.
 *
 * A few hundred setups, made up at random, are drawn three times over: by the
 * general fragment shader, which interprets the combiner words for every pixel;
 * by the one ps_glsl() writes for the setup; and on the CPU, by the toolkit's
 * nv2a_rc_eval() behind a copy of the texture stages' rules. Every pixel has
 * its own colours, coordinates and fog, each drawn as a point so that nothing
 * is interpolated, into a floating-point target. All three have to agree.
 * Then an alpha-tested edge under multisampling, where the shaders write
 * their own coverage: the general and the special one again.
 *
 * Needs an OpenGL 3.3 context (a hidden window; nothing is shown); without one
 * it exits with 77, which CTest reports as skipped.
 *
 * thug-ps-glsl-test [setups] [seed] */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <glad/gl.h>

#include "gl_programs.h"

#define N 32                              /* the target, and points: N x N */
#define T 16                              /* the textures */

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)

static uint32_t s_rng = 1;
static uint32_t rnd(uint32_t n)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (s_rng >> 3) % n;
}
static uint32_t rnd32(void) { return rnd(65536) << 16 | rnd(65536); }
static float rf(float lo, float hi) { return lo + (hi - lo) * (float)rnd(1 << 20) / (float)(1 << 20); }

/* The plain vertex stage's input: GlVert in nv2a_pb_gl.c. */
typedef struct {
    float    x, y, z, rhw;
    uint32_t color, specular;
    float    st[4][4];
    float    fogf, pad[3];
} Vert;

typedef struct {
    int          combine, textured;
    Nv2aCombiner rc;
    uint32_t     clip_modes, fog_color;
    uint32_t     alpha_func;              /* 0: no test */
    float        alpha_ref;
    float        scale[4];                /* uTexScale: 1, or 1 / T for texels */
} Setup;

static float  s_tex[4][T][T][4];
static GLuint s_ub[UB_COUNT], s_vbo;

/* ---- a random setup ------------------------------------------------------ */
static void random_setup(Setup *s)
{
    static const uint8_t mode[] = { 0, 1, 1, 1, 1, 2, 3, 4, 5, 6, 7, 9 };
    Nv2aCombiner *rc = &s->rc;
    uint32_t i, j, stages = rnd(4) ? 1 + rnd(3) : 1 + rnd(8);

    memset(s, 0, sizeof *s);
    s->combine = rnd(16) != 0;
    s->textured = rnd(2) != 0;
    rc->control = stages | (rnd(4) != 0) << 8 | rnd(2) << 12 | rnd(2) << 16;
    for (i = 0; i < 8; i++) {             /* the stages past the count too */
        rc->color_icw[i] = rnd32();
        rc->alpha_icw[i] = rnd32();
        rc->color_ocw[i] = rnd(4) ? rnd32() & 0xFFFFFu : 0;
        rc->alpha_ocw[i] = rnd(4) ? rnd32() & 0x3CFFFu : 0;
        rc->factor0[i] = rnd32();
        rc->factor1[i] = rnd32();
    }
    if (rnd(3)) {
        rc->final0 = rnd32();
        rc->final1 = rnd32() & 0xFFFFFFE0u;
    }
    rc->final_c0 = rnd32();
    rc->final_c1 = rnd32();
    for (i = 0; i < 4; i++) {
        rc->stage_program |= (uint32_t)mode[rnd(12)] << (5 * i);
        s->scale[i] = rnd(2) ? 1.0f : 1.0f / T;
        if (rnd(2)) {
            rc->bump_valid |= 1u << i;
            for (j = 0; j < 4; j++)
                rc->bump_mat[i][j] = rf(-0.5f, 0.5f);
            rc->bump_scale[i] = rf(0.0f, 1.0f);
            rc->bump_offset[i] = rf(0.0f, 0.5f);
        }
    }
    for (i = 0; i < 16; i++)
        s->clip_modes |= (rnd(10) == 0) << i;
    s->fog_color = rnd32();
    s->alpha_func = rnd(2) ? 0 : 0x200 + rnd(8);
    /* Not on a byte's value: an alpha equal to it would pass or fail by the
     * rounding of its division by 1/w. */
    s->alpha_ref = ((float)rnd(255) + rf(0.2f, 0.8f)) / 255.0f;
}

static void random_points(const Setup *s, Vert *v)
{
    int i, st;

    for (i = 0; i < N * N; i++, v++) {
        memset(v, 0, sizeof *v);
        v->x = (float)(i % N) + 0.5f;
        v->y = (float)(i / N) + 0.5f;
        v->rhw = rnd(2) ? 1.0f : rf(0.1f, 2.0f);
        v->color = rnd32();
        v->specular = rnd32();
        v->fogf = rf(0.0f, 1.0f);
        for (st = 0; st < 4; st++) {
            /* Inside a texel, away from its edges; q 0 stands for 1. Not 0.5,
             * which a passed-through coordinate would hand to the mux. */
            static const float qs[] = { 0.0f, 1.0f, 1.0f, 2.0f, 0.6f };
            float q = s->combine ? qs[rnd(5)] : 1.0f, m = (q != 0.0f ? q : 1.0f) / s->scale[st];
            v->st[st][0] = ((float)((int)rnd(3 * T) - T) + rf(0.2f, 0.8f)) / T * m;
            v->st[st][1] = ((float)((int)rnd(3 * T) - T) + rf(0.2f, 0.8f)) / T * m;
            v->st[st][2] = rf(-0.3f, 1.2f);
            v->st[st][3] = q;
        }
    }
}

/* ---- on the CPU ----------------------------------------------------------- */
static float clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static float sign3(float x) { x *= 255.0f; return x >= 128.0f ? (x - 256.0f) / 127.0f : x / 127.0f; }

static const float *texel(int st, float u, float v)
{
    int i = (int)floorf(u * T), j = (int)floorf(v * T);
    return s_tex[st][((j % T) + T) % T][((i % T) + T) % T];
}

/* 0: the pixel is not written. */
static int cpu_pixel(const Setup *s, const Vert *p, float out[4])
{
    float v0[4], v1[4], fog[4], t[4][4], r;
    int st, j;

    nv2a_rc_unpack(p->color, v0);
    nv2a_rc_unpack(p->specular, v1);
    nv2a_rc_unpack(s->fog_color, fog);        /* R in the low byte */
    r = fog[0]; fog[0] = fog[2]; fog[2] = r;
    fog[3] = p->fogf;
    memset(t, 0, sizeof t);
    for (st = 0; st < 4 && s->combine; st++) {
        uint32_t mode = (s->rc.stage_program >> (5 * st)) & 0x1F;
        const float *c = p->st[st], *in = st ? t[st - 1] : t[3];
        float q = c[3] != 0.0f ? c[3] : 1.0f, u = c[0] / q, v = c[1] / q, k = 1.0f;

        switch (mode) {
        case 0: t[st][3] = 1.0f; break;
        case 4:
            for (j = 0; j < 4; j++)
                t[st][j] = clamp01(c[j]);
            break;
        case 5:
            for (j = 0; j < 4; j++)
                if ((s->clip_modes >> (4 * st + j)) & 1 ? c[j] >= 0.0f : c[j] < 0.0f)
                    return 0;
            break;
        case 6: case 7: {
            static const float one[4] = { 1, 0, 0, 1 };
            int set = (s->rc.bump_valid >> st) & 1;
            const float *m = set ? s->rc.bump_mat[st] : one;
            float du = sign3(in[2]), dv = sign3(in[1]);
            u += m[0] * du + m[1] * dv;
            v += m[2] * du + m[3] * dv;
            if (mode == 7)
                k = (set ? s->rc.bump_scale[st] : 1.0f) * (sign3(in[0]) * 0.5f + 0.5f)
                  + (set ? s->rc.bump_offset[st] : 0.0f);
        }   /* fall through */
        case 1: case 2: case 3:
            for (j = 0; j < 4; j++)
                t[st][j] = texel(st, u * s->scale[st], v * s->scale[st])[j] * k;
            break;
        default: break;                       /* reads zero */
        }
    }
    if (s->combine) {
        nv2a_rc_eval(&s->rc, v0, v1, fog, (const float (*)[4])t, out);
    } else {
        const float *x = texel(0, p->st[0][0] * s->scale[0], p->st[0][1] * s->scale[0]);
        for (j = 0; j < 4; j++)
            out[j] = v0[j] * (s->textured ? x[j] : 1.0f);
    }
    switch (s->alpha_func) {
    case 0x200: return 0;
    case 0x201: return out[3] <  s->alpha_ref;
    case 0x202: return out[3] == s->alpha_ref;
    case 0x203: return out[3] <= s->alpha_ref;
    case 0x204: return out[3] >  s->alpha_ref;
    case 0x205: return out[3] != s->alpha_ref;
    case 0x206: return out[3] >= s->alpha_ref;
    default:    return 1;
    }
}

/* ---- on the GPU ----------------------------------------------------------- */
static void blocks(const Setup *s, int a2c)
{
    UbDraw d;
    UbRc rc;
    int i;

    memset(&d, 0, sizeof d);
    d.surf[0] = d.surf[1] = N;
    d.inv_z = 1.0f;
    d.alpha_ref = s->alpha_ref;
    d.alpha_test = s->alpha_func != 0;
    d.alpha_func = (int32_t)s->alpha_func;
    d.a2c = a2c;
    d.textured = s->textured;
    d.rc_on = s->combine;
    for (i = 0; i < 4; i++)
        d.tex_scale[i][0] = d.tex_scale[i][1] = s->scale[i];
    pb_rc_block(&rc, &s->rc, s->clip_modes, s->fog_color);
    glBindBuffer(GL_UNIFORM_BUFFER, s_ub[UB_DRAW]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof d, &d, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, UB_DRAW, s_ub[UB_DRAW]);
    glBindBuffer(GL_UNIFORM_BUFFER, s_ub[UB_RC]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof rc, &rc, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, UB_RC, s_ub[UB_RC]);
}

static GLuint special_program(const Setup *s, int a2c)
{
    PsKey k;
    int pixel;

    ps_key(&k, s->combine ? &s->rc : NULL, s->clip_modes, s->textured, s->alpha_func, a2c);
    pixel = pb_pixel(&k);
    if (!pixel)
        return 0;
    return pb_program(PB_VERTEX_PLAIN, pixel, 1);
}

static void draw(GLuint prog, GLenum mode, GLsizei n)
{
    pb_use(prog);
    glClearColor(-1.0f, -1.0f, -1.0f, -1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(mode, 0, n);
}

/* Pixels where the two differ by more than `by`; one drawn by only one of them
 * counts, unless its alpha is within a quarter of a byte's step of the alpha
 * test's reference (NVIDIA's compiler makes that test in fewer bits). */
static int differ(const Setup *s, const float (*a)[4], const float (*b)[4], float by,
                  int *first)
{
    int i, j, n = 0;

    for (i = 0; i < N * N; i++) {
        if ((a[i][3] < 0.0f) != (b[i][3] < 0.0f) && s->alpha_func
                && fabsf(fmaxf(a[i][3], b[i][3]) - s->alpha_ref) < 1e-3f)
            continue;
        for (j = 0; j < 4; j++)
            if (!(fabsf(a[i][j] - b[i][j]) <= by))
                break;
        if (j < 4 && !n++)
            *first = i;
    }
    return n;
}

static void report(const char *what, int setup, const Setup *s, int n, int at,
                   const float *a, const float *b)
{
    int i, k = (int)(s->rc.control & 0xFF);

    printf("FAIL: setup %d: %s differ at %d of %d pixels; pixel %d: %g %g %g %g, %g %g %g %g\n",
           setup, what, n, N * N, at, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
    printf("  combine %d textured %d control %08X stages %05X clip %04X final %08X %08X"
           " alpha %X %g\n", s->combine, s->textured, s->rc.control, s->rc.stage_program,
           s->clip_modes, s->rc.final0, s->rc.final1, s->alpha_func, s->alpha_ref);
    for (i = 0; i < k && i < 8; i++)
        printf("  stage %d: icw %08X %08X ocw %05X %05X\n", i, s->rc.color_icw[i],
               s->rc.alpha_icw[i], s->rc.color_ocw[i], s->rc.alpha_ocw[i]);
    s_fail = 1;
}

/* Does any stage choose by the lowest bit of r0.a? Where that lies on the edge
 * between two values, 128 / 255 * 255 say, each side may round its own way. */
static int picky_mux(const Setup *s)
{
    uint32_t i;

    if (!s->combine || (s->rc.control & 0x100))
        return 0;
    for (i = 0; i < (s->rc.control & 0xFF); i++)
        if ((s->rc.color_ocw[i] | s->rc.alpha_ocw[i]) & 0x4000)
            return 1;
    return 0;
}

static void random_setups(int setups)
{
    static Vert v[N * N];
    static float gen[N * N][4], spec[N * N][4], cpu[N * N][4];
    GLuint general = pb_program(PB_VERTEX_PLAIN, 0, 0), sp;
    int i, j, n, at = 0, drawn = 0, compared = 0;

    CHECK(general != 0);
    for (i = 0; i < setups && !s_fail; i++) {
        Setup s;

        random_setup(&s);
        random_points(&s, v);
        glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
        blocks(&s, 0);
        sp = special_program(&s, 0);
        if (!sp || sp == general) {
            printf("FAIL: setup %d has no shader of its own\n", i);
            s_fail = 1;
            break;
        }
        draw(general, GL_POINTS, N * N);
        glReadPixels(0, 0, N, N, GL_RGBA, GL_FLOAT, gen);
        draw(sp, GL_POINTS, N * N);
        glReadPixels(0, 0, N, N, GL_RGBA, GL_FLOAT, spec);
        for (j = 0; j < N * N; j++) {
            if (!cpu_pixel(&s, &v[j], cpu[j]))
                cpu[j][0] = cpu[j][1] = cpu[j][2] = cpu[j][3] = -1.0f;
            drawn += gen[j][0] >= 0.0f;
        }
        /* A comparison on the edge may fall either way once in a while. */
        n = differ(&s, (const float (*)[4])gen, (const float (*)[4])spec, 2e-3f, &at);
        if (n > (picky_mux(&s) ? N * N / 8 : 2))
            report("general and special shader", i, &s, n, at, gen[at], spec[at]);
        if (picky_mux(&s))
            continue;
        compared++;
        n = differ(&s, (const float (*)[4])gen, (const float (*)[4])cpu, 4e-3f, &at);
        if (n > 4)
            report("general shader and CPU", i, &s, n, at, gen[at], cpu[at]);
    }
    CHECK(s_fail || drawn > setups * N * N / 4);      /* there was something to see */
    CHECK(s_fail || compared > setups / 2);
    printf("%d setups, %d of them on the CPU too; %d%% of the pixels drawn\n", i, compared,
           (int)(100.0 * drawn / ((double)N * N * (i ? i : 1))));
}

/* A quad whose alpha runs from 0 to 1, tested against 0.51 at 4 samples. */
static void smooth_edge(void)
{
    static uint8_t px[2][N][N][4];
    static Vert v[4];
    GLuint fbo[2], rb[2], prog[2];
    Setup s;
    int i, x, partly = 0;

    if (!g_pb_sample_mask) {
        printf("no GL_ARB_sample_shading: smoothed edges not checked\n");
        return;
    }
    memset(&s, 0, sizeof s);
    s.alpha_func = 0x206;
    s.alpha_ref = 0.51f;                      /* inside pixel N / 2 */
    for (i = 0; i < 4; i++) {
        s.scale[i] = 1.0f;
        v[i].x = i & 1 ? N : 0.0f;
        v[i].y = i & 2 ? N : 0.0f;
        v[i].rhw = 1.0f;
        v[i].color = i & 1 ? 0xFFFFFFFFu : 0x00FFFFFFu;
    }
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glGenFramebuffers(2, fbo);
    glGenRenderbuffers(2, rb);
    for (i = 0; i < 2; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
        glBindRenderbuffer(GL_RENDERBUFFER, rb[i]);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, i ? 0 : 4, GL_RGBA8, N, N);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    }
    glEnable(GL_MULTISAMPLE);
    blocks(&s, 4);
    prog[0] = pb_program(PB_VERTEX_PLAIN, 0, 0);
    prog[1] = special_program(&s, 4);
    CHECK(prog[1] && prog[1] != prog[0]);
    for (i = 0; i < 2; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
        draw(prog[i], GL_TRIANGLE_STRIP, 4);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[1]);
        glBlitFramebuffer(0, 0, N, N, 0, 0, N, N, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[1]);
        glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px[i]);
    }
    CHECK(memcmp(px[0], px[1], sizeof px[0]) == 0);
    for (x = 0; x < N; x++)
        partly += px[0][N / 2][x][0] > 0 && px[0][N / 2][x][0] < 255;
    CHECK(px[0][N / 2][2][0] == 0 && px[0][N / 2][N - 3][0] == 255);
    CHECK(partly == 1);                       /* one pixel wide, and smooth */
}

/* Two setups that need the same code share a shader. */
static void keys(void)
{
    static char text[32768];
    PsKey a, b;
    Setup s;
    size_t n;

    do
        random_setup(&s);
    while ((s.rc.control & 0xFF) > 7);
    s.rc.color_ocw[0] = 0xC00;
    s.rc.alpha_ocw[0] = 0;
    s.rc.stage_program = 1;
    ps_key(&a, &s.rc, s.clip_modes, 1, 0x207, 4);
    s.rc.color_icw[7] ^= 0x01000000u;         /* a stage that does not run */
    s.rc.alpha_icw[0] ^= 0x01000000u;         /* inputs of no output */
    s.rc.factor0[0] ^= 0xFFu;                 /* a colour */
    s.rc.final_c0 ^= 0xFFu;
    ps_key(&b, &s.rc, s.clip_modes ^ 0xF0u, 0, 0, 0);   /* no clip-plane stage */
    CHECK(memcmp(&a, &b, sizeof a) == 0 && ps_key_hash(&a) == ps_key_hash(&b));
    s.rc.color_icw[0] ^= 0x01000000u;
    ps_key(&b, &s.rc, s.clip_modes, 1, 0, 0);
    CHECK(memcmp(&a, &b, sizeof a) != 0 && ps_key_hash(&a) != ps_key_hash(&b));
    n = ps_glsl(&a, text, sizeof text);
    CHECK(n > 0 && strlen(text) == n);
    CHECK(ps_glsl(&a, text, n) == 0 && ps_glsl(&a, text, n + 1) == n);
}

int main(int argc, char **argv)
{
    SDL_Window *w;
    SDL_GLContext c;
    GLuint fbo, tex[5], vao;
    int i;

    if (argc > 2)
        s_rng = (uint32_t)strtoul(argv[2], NULL, 0) | 1u;
    keys();

    /* Programs made when they are asked for, not between frames. */
#ifdef _WIN32
    _putenv("THUG_GL_SYNC_PROGRAMS=1");
#else
    setenv("THUG_GL_SYNC_PROGRAMS", "1", 1);
#endif
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("skipped: SDL: %s\n", SDL_GetError());
        return s_fail ? 1 : 77;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    w = SDL_CreateWindow("thug-ps-glsl-test", 0, 0, N, N, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    c = w ? SDL_GL_CreateContext(w) : NULL;
    if (!c || !gladLoadGL((GLADloadfunc)SDL_GL_GetProcAddress)) {
        printf("skipped: no OpenGL 3.3 core context: %s\n", SDL_GetError());
        return s_fail ? 1 : 77;
    }
    printf("%s, %s\n", (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));
    if (!pb_programs_init()) {
        printf("FAIL: no programs\n");
        return 1;
    }

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &s_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
#define AT(f) ((const void *)offsetof(Vert, f))
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vert), AT(x));
    glVertexAttribIPointer(1, 2, GL_UNSIGNED_INT, sizeof(Vert), AT(color));
    for (i = 0; i < 4; i++)
        glVertexAttribPointer((GLuint)(2 + i), 4, GL_FLOAT, GL_FALSE, sizeof(Vert), AT(st[i]));
    glVertexAttribPointer(6, 1, GL_FLOAT, GL_FALSE, sizeof(Vert), AT(fogf));
    for (i = 0; i < 7; i++)
        glEnableVertexAttribArray((GLuint)i);
    glGenBuffers(UB_COUNT, s_ub);
    glViewport(0, 0, N, N);
    glDisable(GL_DITHER);

    glGenTextures(5, tex);
    for (i = 0; i < 4; i++) {
        float *p = &s_tex[i][0][0][0];
        int j;
        for (j = 0; j < T * T * 4; j++)
            p[j] = rf(0.0f, 1.0f);
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, T, T, 0, GL_RGBA, GL_FLOAT, p);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, tex[4]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, N, N, 0, GL_RGBA, GL_FLOAT, NULL);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[4], 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

    random_setups(argc > 1 ? atoi(argv[1]) : 300);
    smooth_edge();
    CHECK(glGetError() == GL_NO_ERROR);
    if (!s_fail)
        printf("the pixel stage's shaders: ok\n");
    SDL_GL_DeleteContext(c);
    SDL_DestroyWindow(w);
    SDL_Quit();
    return s_fail;
}
