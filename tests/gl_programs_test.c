/* gl_programs_test.c -- the queue that makes the renderer's GL programs
 * (src/gpu/gl_programs.c), as a frame loop uses it.
 *
 * Vertex stages (the fixed-function unit in made-up configurations) and pixel
 * setups are asked for in pairs, a few new ones a frame. Until a pair is there
 * the caller must get what can stand in for it, and nothing where nothing can;
 * once it is there, always the same one. Every program handed out draws a
 * white square, whatever stages it is made of. Twice: with GL calls made at
 * once, and on the GL thread (gl_thread.h), where a program may be linked next
 * to the frame that follows.
 *
 * THUG_GL_SEPARATE=0 tests linked pairs instead of separate stages. Needs an
 * OpenGL 3.3 context (a hidden window; nothing is shown); without one it exits
 * with 77, which CTest reports as skipped.
 *
 * thug-gl-programs-test [pairs] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <glad/gl.h>

#include "gl_programs.h"
#include "gl_thread.h"

#define N 8                               /* the target */
#define PAIRS 64

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)

static const float k_square[4][4] = { { 0, 0, 0, 1 }, { N, 0, 0, 1 }, { 0, N, 0, 1 }, { N, N, 0, 1 } };
/* Alpha tests, with a reference that an alpha of 1 passes. */
static const struct { uint32_t func; float ref; } k_alpha[7] = {
    { 0, 0.5f }, { 0x201, 2.0f }, { 0x202, 1.0f }, { 0x203, 1.0f },
    { 0x204, 0.5f }, { 0x205, 0.5f }, { 0x206, 0.5f } };

typedef struct {
    int    vertex, pixel;                 /* handles */
    int    setup;                         /* the pixel stage's number */
    GLuint prog;                          /* once it is there */
} Pair;

static Pair     s_pair[PAIRS];
static int      s_pairs, s_vertex_keys, s_pixel_keys, s_separate;
static unsigned s_failed0;                /* as pb_programs_init left it */
static GLuint   s_general, s_vao[2], s_ub[UB_COUNT];
static unsigned s_drawn, s_ahead_n;

static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* A vertex stage nothing asked for yet: position in attribute 0, and texture
 * matrices and coordinates in more combinations than there are pairs. */
static int new_vertex(void)
{
    Nv2aVsKey k;
    int i, n = s_vertex_keys++;

    memset(&k, 0, sizeof k);
    k.arrays = 1;
    k.color_slot = NV2A_VS_NO_SLOT;
    for (i = 0; i < 4; i++)
        k.tex_slot[i] = (n >> (4 + i)) & 1 ? 0 : NV2A_VS_NO_SLOT;
    k.texmat = (uint8_t)(n & 15);
    nv2a_vs_key_finish(&k);
    i = pb_vertex(&k, nv2a_vs_key_hash(&k));
    CHECK(i > PB_VERTEX_PLAIN);
    CHECK(pb_vertex(&k, nv2a_vs_key_hash(&k)) == i);
    return i;
}

/* Pixel setup n: the final combiner's 0 * B + D, with a B of its own, and D the
 * vertex colour or, every other time, the texture. */
static void combiner(int n, Nv2aCombiner *rc)
{
    memset(rc, 0, sizeof *rc);
    rc->stage_program = n & 1;
    rc->final0 = (uint32_t)(n / 14 % 14 + n / 196 * 32) << 16 | (n & 1 ? 0x08 : 0x04);
    rc->final1 = 0x1400;                  /* alpha: the vertex's */
}

static int new_pixel(void)
{
    Nv2aCombiner rc;
    PsKey k;
    int i, n = s_pixel_keys++;

    combiner(n, &rc);
    ps_key(&k, &rc, 0, 1, k_alpha[n / 2 % 7].func, 0);
    i = pb_pixel(&k);
    CHECK(i > 0 && pb_pixel(&k) == i);
    CHECK(pb_program(PB_VERTEX_PLAIN, i, 0) == s_general);    /* new, so not there */
    return i;
}

static void new_pair(void)
{
    Pair *p = &s_pair[s_pairs++];

    p->vertex = s_pairs % 3 == 0 ? PB_VERTEX_PLAIN : new_vertex();
    p->setup = s_pixel_keys;
    p->pixel = new_pixel();
}

/* The square with it: all white, whichever program it is. */
static void draw(const Pair *p, GLuint prog)
{
    static uint8_t px[N][N][4];
    UbDraw d;
    UbRc u;
    Nv2aCombiner rc;
    int raw = p->vertex != PB_VERTEX_PLAIN, alpha = p->setup / 2 % 7, i, white = 0;

    memset(&d, 0, sizeof d);
    d.surf[0] = d.surf[1] = N;
    d.inv_z = 1.0f;
    d.alpha_ref = k_alpha[alpha].ref;
    d.alpha_test = k_alpha[alpha].func != 0;
    d.alpha_func = (int32_t)k_alpha[alpha].func;
    d.textured = d.rc_on = 1;
    for (i = 0; i < 4; i++)
        d.tex_scale[i][0] = d.tex_scale[i][1] = 1.0f;
    glBindBuffer(GL_UNIFORM_BUFFER, s_ub[UB_DRAW]);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof d, &d);
    combiner(p->setup, &rc);
    pb_rc_block(&u, &rc, 0, 0);
    glBindBuffer(GL_UNIFORM_BUFFER, s_ub[UB_RC]);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof u, &u);
    glBindVertexArray(s_vao[raw]);
    glClear(GL_COLOR_BUFFER_BIT);
    pb_use(prog);
    if (raw)
        glEnable(GL_CLIP_DISTANCE0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_CLIP_DISTANCE0);
    glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (i = 0; i < N * N; i++)
        white += px[i / N][i % N][0] == 255 && px[i / N][i % N][1] == 255
              && px[i / N][i % N][2] == 255 && px[i / N][i % N][3] == 255;
    if (white != N * N) {
        printf("FAIL: program %u (vertex %d, pixel %d) drew %d of %d pixels\n",
               prog, p->vertex, p->pixel, white, N * N);
        s_fail = 1;
    }
    s_drawn++;
}

/* What the flip does: pb_programs_work, then what it leaves next to a frame. */
static struct { double idle; int left; } s_work;
static void work(void *unused)
{
    (void)unused;
    s_work.left = pb_programs_work(s_work.idle);
}

static unsigned flip(double idle)
{
    unsigned ready, pending, failed;

    s_work.idle = idle;
    glt_run(work, NULL);
    if (s_work.left) {
        glt_post(pb_programs_link, NULL);
        s_ahead_n++;
    }
    pb_programs_count(&ready, &pending, &failed);
    CHECK(failed == s_failed0);
    return pending;
}

/* Several at once in a game that never has time to spare: still a new one
 * every few frames, and no pixel stage while a vertex stage is waited for. */
static void order(void)
{
    enum { K = 4 };
    int vertex[K], pixel[K], i, f, v = 0, p = 0;
    unsigned pending = 1;

    for (i = 0; i < K; i++) {
        vertex[i] = new_vertex();
        pixel[i] = new_pixel();
    }
    for (f = 0; f < 4 * 2 * K && pending && !s_fail; f++) {
        for (i = 0; i < K; i++)
            pb_program(vertex[i], pixel[i], 100);
        pending = flip(-1.0);
        for (i = v = p = 0; i < K; i++) {
            v += pb_program(vertex[i], 0, 0) != 0;
            p += pb_program(PB_VERTEX_PLAIN, pixel[i], 0) != s_general;
        }
        CHECK(!s_separate || v == K || p == 0);
    }
    CHECK(pending == 0);
    CHECK(!s_separate || (v == K && p == K));
}

static void ask(Pair *p)
{
    int raw = p->vertex != PB_VERTEX_PLAIN;
    GLuint got = pb_program(p->vertex, p->pixel, 100);
    GLuint standin = !raw ? s_general : s_separate ? pb_program(p->vertex, 0, 0) : 0;

    if (p->prog)
        CHECK(got == p->prog);            /* once there, always the same */
    else if (got != standin)
        p->prog = got;                    /* else what there is in its place */
    CHECK(got != 0 || (raw && standin == 0));
}

static void frames(int pairs)
{
    static const double idle[5] = { -1.0, 0.0, 12.0, 3.0, 100.0 };
    unsigned pending = 1;
    int f, i, first = s_pairs, last = first + pairs;

    for (f = 0; f < 2000 && !s_fail && (s_pairs < last || pending); f++) {
        for (i = 0; i < 3 && s_pairs < last; i++)
            new_pair();
        for (i = 0; i < s_pairs; i++)
            ask(&s_pair[i]);
        for (i = first; i < s_pairs; i++) {
            GLuint prog = pb_program(s_pair[i].vertex, s_pair[i].pixel, 0);
            if (prog && (i + f) % 4 == 0)
                draw(&s_pair[i], prog);
        }
        pending = flip(idle[f % 5]);
    }
    CHECK(pending == 0);
    for (i = first; i < s_pairs && !s_fail; i++) {
        ask(&s_pair[i]);
        CHECK(s_pair[i].prog != 0 && s_pair[i].prog != s_general);
        draw(&s_pair[i], s_pair[i].prog);
    }
}

static SDL_Window   *s_win;
static SDL_GLContext s_ctx;
static int take(void) { return SDL_GL_MakeCurrent(s_win, s_ctx) == 0; }

int main(int argc, char **argv)
{
    static float xf[2 + 75][4];           /* Nv2aVsHead, then c[] */
    static struct { float pos[4]; uint32_t color[2]; } plain[4];
    uint32_t white = 0xFFFFFFFFu;
    const char *e = getenv("THUG_GL_SEPARATE");
    int i, pairs = argc > 1 ? atoi(argv[1]) : 24;
    unsigned ready, pending;
    GLuint fbo, rb, tex, vbo[2];

    if (pairs < 1 || pairs > PAIRS / 2)
        pairs = PAIRS / 2;
    /* Real compiling, and nothing of this in the player's shader cache. */
    set_env("__GL_SHADER_DISK_CACHE", "0");
    set_env("MESA_SHADER_CACHE_DISABLE", "true");
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("skipped: SDL: %s\n", SDL_GetError());
        return 77;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    s_win = SDL_CreateWindow("thug-gl-programs-test", 0, 0, N, N, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    s_ctx = s_win ? SDL_GL_CreateContext(s_win) : NULL;
    if (!s_ctx || !gladLoadGL((GLADloadfunc)SDL_GL_GetProcAddress)) {
        printf("skipped: no OpenGL 3.3 core context: %s\n", SDL_GetError());
        return 77;
    }
    printf("%s, %s\n", (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));
    s_separate = !(e && *e == '0') && SDL_GL_ExtensionSupported("GL_ARB_separate_shader_objects");
    if (!pb_programs_init()) {
        printf("FAIL: no programs\n");
        return 1;
    }
    s_general = pb_program(PB_VERTEX_PLAIN, 0, 0);
    CHECK(s_general != 0);
    pb_programs_count(&ready, &pending, &s_failed0);

    glGenVertexArrays(2, s_vao);
    glGenBuffers(2, vbo);
    for (i = 0; i < 4; i++) {
        memcpy(plain[i].pos, k_square[i], sizeof plain[i].pos);
        plain[i].color[0] = plain[i].color[1] = white;
    }
    glBindVertexArray(s_vao[0]);
    glBindBuffer(GL_ARRAY_BUFFER, vbo[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof plain, plain, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof plain[0], (const void *)0);
    glVertexAttribIPointer(1, 2, GL_UNSIGNED_INT, sizeof plain[0], (const void *)16);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glBindVertexArray(s_vao[1]);
    glBindBuffer(GL_ARRAY_BUFFER, vbo[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof k_square, k_square, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, (const void *)0);
    glEnableVertexAttribArray(0);

    xf[0][0] = xf[0][1] = 1.0f;           /* no anti-aliasing */
    for (i = 0; i < 4; i++)               /* the composite matrix: identity */
        xf[2 + NV2A_FFP_C_COMPOSITE + i][i] = 1.0f;
    glGenBuffers(UB_COUNT, s_ub);
    for (i = 0; i < UB_COUNT; i++) {
        glBindBuffer(GL_UNIFORM_BUFFER, s_ub[i]);
        glBufferData(GL_UNIFORM_BUFFER, i == UB_XF ? sizeof xf : i == UB_RC ? sizeof(UbRc)
                                                               : sizeof(UbDraw),
                     i == UB_XF ? xf : NULL, GL_DYNAMIC_DRAW);
        glBindBufferBase(GL_UNIFORM_BUFFER, (GLuint)i, s_ub[i]);
    }
    glGenTextures(1, &tex);
    for (i = 0; i < 4; i++) {
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glBindTexture(GL_TEXTURE_2D, tex);
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, N, N);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, N, N);

    order();
    frames(pairs);
    CHECK(glGetError() == GL_NO_ERROR);
    printf("GL calls made at once: %u squares drawn, %u links next to a frame\n",
           s_drawn, s_ahead_n);
    s_drawn = s_ahead_n = 0;
    SDL_GL_MakeCurrent(s_win, NULL);
    CHECK(glt_start(take));
    if (!s_fail) {
        order();
        frames(pairs);
        CHECK(glGetError() == GL_NO_ERROR);
        printf("on the GL thread: %u squares drawn, %u links next to a frame\n",
               s_drawn, s_ahead_n);
    }
    if (!s_fail)
        printf("the program queue, %s: ok\n", s_separate ? "separate stages" : "linked pairs");
    fflush(stdout);
    _Exit(s_fail);                        /* the GL thread has the context */
}
