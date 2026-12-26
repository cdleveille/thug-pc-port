/**
 * gl_thread.c -- see gl_thread.h.
 *
 * The queue is a ring of 64-bit words with one writer and one reader. A
 * command is the function that runs it, then its arguments; that function
 * returns how many words it took. The writer makes commands visible (s_head)
 * a few at a time, since each time costs both sides a cache line; the reader
 * says how far it has come (s_tail). Whichever side has nothing to do spins
 * for a moment and then sleeps.
 */
#include "gl_thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <immintrin.h>

#include <SDL.h>
#include <glad/gl.h>

#define RING_WORDS 0x20000u               /* 1 MB; a heavy frame is about half */
#define PAST_END 16u                      /* room for the last command to run over */
#define SHOW_WORDS 64u                    /* made visible at least this often */
#define SPIN_TICKS 100000u                /* of the TSC, 25-50 us, before a sleep */

typedef uint32_t (*Step)(const uint64_t *p);

static uint64_t s_ring[RING_WORDS + PAST_END];
/* Positions only grow; the ring's index is their low bits. A command is in one
 * piece: one that starts just before the end runs past it. */
static _Alignas(64) uint64_t s_head;      /* the reader may go this far */
static _Alignas(64) uint64_t s_tail;      /* and has come this far */
static _Alignas(64) uint64_t s_at;        /* the writer's own: its position, */
static uint64_t s_shown, s_tail_seen;     /* s_head, and s_tail at its last look */
static uint64_t s_waits;

static _Alignas(64) int s_asleep;         /* the reader waits for s_wake */
static int s_done, s_waiting;             /* a call was made; the writer waits for s_back */
static int s_on;
static SDL_sem *s_wake, *s_back;
static _Thread_local int t_gl;            /* this is the GL thread */

static uint64_t s_t0_ns, s_idle_ns, s_run_ns;   /* the reader's, for glt_stats */
static uint64_t s_run_t0;                 /* when the glt_run function it is in began */

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* ---- the writer ----------------------------------------------------------- */

/* Let the reader have everything written so far. The store is a locked
 * instruction, which also empties this core's write-combining buffers: vertices
 * written to the mapped ring just before are in memory when the draw is made. */
static void show(void)
{
    if (s_at == s_shown)
        return;
    s_shown = s_at;
    __atomic_store_n(&s_head, s_at, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_asleep, __ATOMIC_SEQ_CST)
            && __atomic_exchange_n(&s_asleep, 0, __ATOMIC_SEQ_CST))
        SDL_SemPost(s_wake);
}

static void need_room(uint32_t words)
{
    unsigned n = 0;

    while (s_at + words - s_tail_seen > RING_WORDS) {
        s_tail_seen = __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE);
        if (s_at + words - s_tail_seen <= RING_WORDS)
            break;
        show();
        if (++n < 1000)
            _mm_pause();
        else
            SDL_Delay(1);
    }
}

/* Room for a command, its first word set: where its arguments go. */
static void *put(Step step, uint32_t words)
{
    uint64_t *p = &s_ring[s_at & (RING_WORDS - 1)];

    if (s_at - s_shown >= SHOW_WORDS)
        show();
    need_room(words);
    *p = (uint64_t)(uintptr_t)step;
    s_at += words;
    return p + 1;
}

typedef struct {
    void (*fn)(void *);
    void *arg;
} Call;

enum { CALL_WORDS = 1 + sizeof(Call) / 8 };

static uint32_t run_post(const uint64_t *p)
{
    Call c;

    memcpy(&c, p + 1, sizeof c);
    c.fn(c.arg);
    return CALL_WORDS;
}

static uint32_t run_call(const uint64_t *p)
{
    run_post(p);
    __atomic_store_n(&s_done, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_waiting, __ATOMIC_SEQ_CST)
            && __atomic_exchange_n(&s_waiting, 0, __ATOMIC_SEQ_CST))
        SDL_SemPost(s_back);
    return CALL_WORDS;
}

static void call_and_wait(void (*fn)(void *), void *arg)
{
    Call c = { fn, arg };
    uint64_t t;

    __atomic_store_n(&s_done, 0, __ATOMIC_RELAXED);
    memcpy(put(run_call, CALL_WORDS), &c, sizeof c);
    show();
    s_waits++;
    for (;;) {
        for (t = __rdtsc(); __rdtsc() - t < SPIN_TICKS; _mm_pause())
            if (__atomic_load_n(&s_done, __ATOMIC_ACQUIRE))
                return;
        /* Whoever takes s_waiting back to 0 decides: the reader posts, this
         * side does not wait. A post may be the call before's, from a reader
         * that was held up just after s_done, hence the loop. */
        __atomic_store_n(&s_waiting, 1, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&s_done, __ATOMIC_SEQ_CST)
                || !__atomic_exchange_n(&s_waiting, 0, __ATOMIC_SEQ_CST))
            SDL_SemWait(s_back);
    }
}

/* ---- the GL functions the renderer uses ----------------------------------- */

/* Name, number of parameters, their types. A function is queued when it
 * returns nothing and no parameter points to memory (offsets into a buffer
 * object are numbers). */
#define QUEUED(F)                                                             \
    F(ActiveTexture, 1, GLenum)                                               \
    F(AttachShader, 2, GLuint, GLuint)                                        \
    F(BeginQuery, 2, GLenum, GLuint)                                          \
    F(BindBuffer, 2, GLenum, GLuint)                                          \
    F(BindBufferBase, 3, GLenum, GLuint, GLuint)                              \
    F(BindBufferRange, 5, GLenum, GLuint, GLuint, GLintptr, GLsizeiptr)       \
    F(BindFramebuffer, 2, GLenum, GLuint)                                     \
    F(BindRenderbuffer, 2, GLenum, GLuint)                                    \
    F(BindSampler, 2, GLuint, GLuint)                                         \
    F(BindTexture, 2, GLenum, GLuint)                                         \
    F(BindVertexArray, 1, GLuint)                                             \
    F(BlendColor, 4, GLfloat, GLfloat, GLfloat, GLfloat)                      \
    F(BlendEquation, 1, GLenum)                                               \
    F(BlendFunc, 2, GLenum, GLenum)                                           \
    F(BlitFramebuffer, 10, GLint, GLint, GLint, GLint, GLint, GLint, GLint,   \
      GLint, GLbitfield, GLenum)                                              \
    F(Clear, 1, GLbitfield)                                                   \
    F(ClearColor, 4, GLfloat, GLfloat, GLfloat, GLfloat)                      \
    F(ClearDepth, 1, GLdouble)                                                \
    F(ClearStencil, 1, GLint)                                                 \
    F(ColorMask, 4, GLboolean, GLboolean, GLboolean, GLboolean)               \
    F(CompileShader, 1, GLuint)                                               \
    F(CullFace, 1, GLenum)                                                    \
    F(DeleteProgram, 1, GLuint)                                               \
    F(DeleteShader, 1, GLuint)                                                \
    F(DeleteSync, 1, GLsync)                                                  \
    F(DepthFunc, 1, GLenum)                                                   \
    F(DepthMask, 1, GLboolean)                                                \
    F(Disable, 1, GLenum)                                                     \
    F(DrawArrays, 3, GLenum, GLint, GLsizei)                                  \
    F(DrawElementsBaseVertex, 5, GLenum, GLsizei, GLenum, const void *, GLint) \
    F(Enable, 1, GLenum)                                                      \
    F(EnableVertexAttribArray, 1, GLuint)                                     \
    F(EndQuery, 1, GLenum)                                                    \
    F(Flush, 0, )                                                             \
    F(FramebufferRenderbuffer, 4, GLenum, GLenum, GLenum, GLuint)             \
    F(FramebufferTexture2D, 5, GLenum, GLenum, GLenum, GLuint, GLint)         \
    F(FrontFace, 1, GLenum)                                                   \
    F(GenerateMipmap, 1, GLenum)                                              \
    F(LinkProgram, 1, GLuint)                                                 \
    F(PixelStorei, 2, GLenum, GLint)                                          \
    F(PolygonOffset, 2, GLfloat, GLfloat)                                     \
    F(QueryCounter, 2, GLuint, GLenum)                                        \
    F(ReadBuffer, 1, GLenum)                                                  \
    F(RenderbufferStorage, 4, GLenum, GLenum, GLsizei, GLsizei)               \
    F(RenderbufferStorageMultisample, 5, GLenum, GLsizei, GLenum, GLsizei,    \
      GLsizei)                                                                \
    F(SamplerParameterf, 3, GLuint, GLenum, GLfloat)                          \
    F(SamplerParameteri, 3, GLuint, GLenum, GLint)                            \
    F(Scissor, 4, GLint, GLint, GLsizei, GLsizei)                             \
    F(StencilFunc, 3, GLenum, GLint, GLuint)                                  \
    F(StencilMask, 1, GLuint)                                                 \
    F(StencilOp, 3, GLenum, GLenum, GLenum)                                   \
    F(TexParameteri, 3, GLenum, GLenum, GLint)                                \
    F(Uniform1f, 2, GLint, GLfloat)                                           \
    F(Uniform1i, 2, GLint, GLint)                                             \
    F(UniformBlockBinding, 3, GLuint, GLuint, GLuint)                         \
    F(UseProgram, 1, GLuint)                                                  \
    F(VertexAttribIPointer, 5, GLuint, GLint, GLenum, GLsizei, const void *)  \
    F(VertexAttribPointer, 6, GLuint, GLint, GLenum, GLboolean, GLsizei,      \
      const void *)                                                           \
    F(Viewport, 4, GLint, GLint, GLsizei, GLsizei)

#define WAITED(F)                                                             \
    F(BufferData, 4, GLenum, GLsizeiptr, const void *, GLenum)                \
    F(BufferStorage, 4, GLenum, GLsizeiptr, const void *, GLbitfield)         \
    F(BufferSubData, 4, GLenum, GLintptr, GLsizeiptr, const void *)           \
    F(DebugMessageCallback, 2, GLDEBUGPROC, const void *)                     \
    F(DeleteFramebuffers, 2, GLsizei, const GLuint *)                         \
    F(DeleteQueries, 2, GLsizei, const GLuint *)                              \
    F(DeleteRenderbuffers, 2, GLsizei, const GLuint *)                        \
    F(DeleteTextures, 2, GLsizei, const GLuint *)                             \
    F(DeleteVertexArrays, 2, GLsizei, const GLuint *)                         \
    F(Finish, 0, )                                                            \
    F(GenBuffers, 2, GLsizei, GLuint *)                                       \
    F(GenFramebuffers, 2, GLsizei, GLuint *)                                  \
    F(GenQueries, 2, GLsizei, GLuint *)                                       \
    F(GenRenderbuffers, 2, GLsizei, GLuint *)                                 \
    F(GenSamplers, 2, GLsizei, GLuint *)                                      \
    F(GenTextures, 2, GLsizei, GLuint *)                                      \
    F(GenVertexArrays, 2, GLsizei, GLuint *)                                  \
    F(GetFloatv, 2, GLenum, GLfloat *)                                        \
    F(GetIntegerv, 2, GLenum, GLint *)                                        \
    F(GetProgramInfoLog, 4, GLuint, GLsizei, GLsizei *, GLchar *)             \
    F(GetProgramiv, 3, GLuint, GLenum, GLint *)                               \
    F(GetQueryObjectui64v, 3, GLuint, GLenum, GLuint64 *)                     \
    F(GetShaderInfoLog, 4, GLuint, GLsizei, GLsizei *, GLchar *)              \
    F(GetShaderiv, 3, GLuint, GLenum, GLint *)                                \
    F(ReadPixels, 7, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)  \
    F(ShaderSource, 4, GLuint, GLsizei, const GLchar *const *, const GLint *) \
    F(TexImage2D, 9, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum,   \
      GLenum, const void *)

/* The same, after the type they return. */
#define ANSWERED(F)                                                           \
    F(GLenum, CheckFramebufferStatus, 1, GLenum)                              \
    F(GLenum, ClientWaitSync, 3, GLsync, GLbitfield, GLuint64)                \
    F(GLuint, CreateProgram, 0, )                                             \
    F(GLuint, CreateShader, 1, GLenum)                                        \
    F(GLsync, FenceSync, 2, GLenum, GLbitfield)                               \
    F(GLenum, GetError, 0, )                                                  \
    F(const GLubyte *, GetString, 1, GLenum)                                  \
    F(const GLubyte *, GetStringi, 2, GLenum, GLuint)                         \
    F(GLuint, GetUniformBlockIndex, 2, GLuint, const GLchar *)                \
    F(GLint, GetUniformLocation, 2, GLuint, const GLchar *)                   \
    F(void *, MapBufferRange, 4, GLenum, GLintptr, GLsizeiptr, GLbitfield)    \
    F(GLboolean, UnmapBuffer, 1, GLenum)

/* n parameters as struct members, as a parameter list, by name, and read back
 * from a struct s. */
#define FIELDS0(X)                            char none;
#define FIELDS1(A)                            A a;
#define FIELDS2(A, B)                         FIELDS1(A) B b;
#define FIELDS3(A, B, C)                      FIELDS2(A, B) C c;
#define FIELDS4(A, B, C, D)                   FIELDS3(A, B, C) D d;
#define FIELDS5(A, B, C, D, E)                FIELDS4(A, B, C, D) E e;
#define FIELDS6(A, B, C, D, E, F)             FIELDS5(A, B, C, D, E) F f;
#define FIELDS7(A, B, C, D, E, F, G)          FIELDS6(A, B, C, D, E, F) G g;
#define FIELDS9(A, B, C, D, E, F, G, H, I)    FIELDS7(A, B, C, D, E, F, G) H h; I i;
#define FIELDS10(A, B, C, D, E, F, G, H, I, J) FIELDS9(A, B, C, D, E, F, G, H, I) J j;
#define PARAMS0(X)                            void
#define PARAMS1(A)                            A a
#define PARAMS2(A, B)                         PARAMS1(A), B b
#define PARAMS3(A, B, C)                      PARAMS2(A, B), C c
#define PARAMS4(A, B, C, D)                   PARAMS3(A, B, C), D d
#define PARAMS5(A, B, C, D, E)                PARAMS4(A, B, C, D), E e
#define PARAMS6(A, B, C, D, E, F)             PARAMS5(A, B, C, D, E), F f
#define PARAMS7(A, B, C, D, E, F, G)          PARAMS6(A, B, C, D, E, F), G g
#define PARAMS9(A, B, C, D, E, F, G, H, I)    PARAMS7(A, B, C, D, E, F, G), H h, I i
#define PARAMS10(A, B, C, D, E, F, G, H, I, J) PARAMS9(A, B, C, D, E, F, G, H, I), J j
#define NAMES0  0
#define NAMES1  a
#define NAMES2  a, b
#define NAMES3  a, b, c
#define NAMES4  a, b, c, d
#define NAMES5  a, b, c, d, e
#define NAMES6  a, b, c, d, e, f
#define NAMES7  a, b, c, d, e, f, g
#define NAMES9  a, b, c, d, e, f, g, h, i
#define NAMES10 a, b, c, d, e, f, g, h, i, j
#define VALUES0
#define VALUES1  s.a
#define VALUES2  s.a, s.b
#define VALUES3  s.a, s.b, s.c
#define VALUES4  s.a, s.b, s.c, s.d
#define VALUES5  s.a, s.b, s.c, s.d, s.e
#define VALUES6  s.a, s.b, s.c, s.d, s.e, s.f
#define VALUES7  s.a, s.b, s.c, s.d, s.e, s.f, s.g
#define VALUES9  s.a, s.b, s.c, s.d, s.e, s.f, s.g, s.h, s.i
#define VALUES10 s.a, s.b, s.c, s.d, s.e, s.f, s.g, s.h, s.i, s.j

/* The driver's own functions, which only the GL thread calls. */
#define REAL(name, n, ...)           __typeof__(glad_gl##name) name;
#define REAL_ANSWERED(type, name, n, ...) __typeof__(glad_gl##name) name;
static struct { QUEUED(REAL) WAITED(REAL) ANSWERED(REAL_ANSWERED) } s_gl;

/* And what glad's pointers name once the thread runs. */
#define QUEUE(name, n, ...)                                                   \
    typedef struct { FIELDS##n(__VA_ARGS__) } name##Args;                     \
    enum { name##_words = 1 + (sizeof(name##Args) + 7) / 8 };                 \
    _Static_assert(name##_words <= PAST_END, "PAST_END is too small");        \
    static uint32_t run_##name(const uint64_t *p)                             \
    {                                                                         \
        name##Args s;                                                         \
        memcpy(&s, p + 1, sizeof s);                                          \
        s_gl.name(VALUES##n);                                                 \
        return name##_words;                                                  \
    }                                                                         \
    static void GLAD_API_PTR q_##name(PARAMS##n(__VA_ARGS__))                 \
    {                                                                         \
        name##Args s = { NAMES##n };                                          \
        if (t_gl)                                                             \
            s_gl.name(VALUES##n);                                             \
        else                                                                  \
            memcpy(put(run_##name, name##_words), &s, sizeof s);              \
    }
#define WAIT(name, n, ...)                                                    \
    typedef struct { FIELDS##n(__VA_ARGS__) } name##Args;                     \
    static void run_##name(void *v)                                           \
    {                                                                         \
        name##Args s = *(name##Args *)v;                                      \
        (void)s;                                                              \
        s_gl.name(VALUES##n);                                                 \
    }                                                                         \
    static void GLAD_API_PTR q_##name(PARAMS##n(__VA_ARGS__))                 \
    {                                                                         \
        name##Args s = { NAMES##n };                                          \
        if (t_gl)                                                             \
            run_##name(&s);                                                   \
        else                                                                  \
            call_and_wait(run_##name, &s);                                    \
    }
#define ANSWER(type, name, n, ...)                                            \
    typedef struct { FIELDS##n(__VA_ARGS__) type answer; } name##Args;        \
    static void run_##name(void *v)                                           \
    {                                                                         \
        name##Args s = *(name##Args *)v;                                      \
        ((name##Args *)v)->answer = s_gl.name(VALUES##n);                     \
        (void)s;                                                              \
    }                                                                         \
    static type GLAD_API_PTR q_##name(PARAMS##n(__VA_ARGS__))                 \
    {                                                                         \
        name##Args s = { NAMES##n, 0 };                                       \
        if (t_gl)                                                             \
            run_##name(&s);                                                   \
        else                                                                  \
            call_and_wait(run_##name, &s);                                    \
        return s.answer;                                                      \
    }
QUEUED(QUEUE)
WAITED(WAIT)
ANSWERED(ANSWER)

#define TAKE(name, n, ...)                s_gl.name = glad_gl##name;
#define TAKE_ANSWERED(type, name, n, ...) s_gl.name = glad_gl##name;
#define HOOK(name, n, ...)                glad_gl##name = q_##name;
#define HOOK_ANSWERED(type, name, n, ...) glad_gl##name = q_##name;

/* ---- the reader ----------------------------------------------------------- */

/* How far there is something to do, which is past `at`. */
static uint64_t work_after(uint64_t at)
{
    uint64_t head = __atomic_load_n(&s_head, __ATOMIC_ACQUIRE), t, t0;

    if (head != at)
        return head;
    t0 = now_ns();
    for (;;) {
        for (t = __rdtsc(); __rdtsc() - t < SPIN_TICKS; _mm_pause())
            if ((head = __atomic_load_n(&s_head, __ATOMIC_ACQUIRE)) != at)
                goto done;
        __atomic_store_n(&s_asleep, 1, __ATOMIC_SEQ_CST);
        head = __atomic_load_n(&s_head, __ATOMIC_SEQ_CST);
        if (head != at && __atomic_exchange_n(&s_asleep, 0, __ATOMIC_SEQ_CST))
            goto done;                    /* just in time, and no post is coming */
        SDL_SemWait(s_wake);
    }
done:
    __atomic_fetch_add(&s_idle_ns, now_ns() - t0, __ATOMIC_RELAXED);
    return head;
}

static int gl_thread(void *take)
{
    int ok = ((int (*)(void))take)();
    uint64_t at = 0, end;

    s_on = t_gl = ok;
    s_t0_ns = now_ns();
    SDL_SemPost(s_back);
    while (ok) {
        end = work_after(at);
        if (end - at > RING_WORDS / 16)   /* give the room back as it goes */
            end = at + RING_WORDS / 16;
        while (at < end) {
            const uint64_t *p = &s_ring[at & (RING_WORDS - 1)];
            at += ((Step)(uintptr_t)*p)(p);
        }
        __atomic_store_n(&s_tail, at, __ATOMIC_RELEASE);
    }
    return 0;
}

int glt_wanted(void)
{
    const char *e = getenv("THUG_GL_THREAD");

    return !(e && *e == '0');
}

int glt_start(int (*take)(void))
{
    SDL_Thread *t;

    if (s_on || !glt_wanted())
        return 0;
    QUEUED(TAKE)
    WAITED(TAKE)
    ANSWERED(TAKE_ANSWERED)
    if (!s_wake)
        s_wake = SDL_CreateSemaphore(0);
    if (!s_back)
        s_back = SDL_CreateSemaphore(0);
    t = s_wake && s_back ? SDL_CreateThread(gl_thread, "thug-gl", (void *)take) : NULL;
    if (!t) {
        fprintf(stderr, "[PBGL] no GL thread: %s\n", SDL_GetError());
        return 0;
    }
    SDL_DetachThread(t);                  /* it lives as long as the process */
    SDL_SemWait(s_back);
    if (s_on) {
        QUEUED(HOOK)
        WAITED(HOOK)
        ANSWERED(HOOK_ANSWERED)
    }
    return s_on;
}

static void run_timed(void *v)
{
    const Call *c = (const Call *)v;

    s_run_t0 = now_ns();
    c->fn(c->arg);
    __atomic_fetch_add(&s_run_ns, now_ns() - s_run_t0, __ATOMIC_RELAXED);
    s_run_t0 = 0;
}

void glt_run(void (*fn)(void *), void *arg)
{
    Call c = { fn, arg };

    if (!s_on || t_gl)
        fn(arg);
    else
        call_and_wait(run_timed, &c);
}

void glt_post(void (*fn)(void *), void *arg)
{
    Call c = { fn, arg };

    if (!s_on || t_gl) {
        fn(arg);
        return;
    }
    memcpy(put(run_post, CALL_WORDS), &c, sizeof c);
    show();
}

void glt_stats(uint64_t *busy_ns, uint64_t *waits)
{
    *busy_ns = !s_on ? 0 : (t_gl && s_run_t0 ? s_run_t0 : now_ns()) - s_t0_ns
             - __atomic_load_n(&s_idle_ns, __ATOMIC_RELAXED)
             - __atomic_load_n(&s_run_ns, __ATOMIC_RELAXED);
    *waits = s_waits;
}
