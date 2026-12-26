/**
 * gl_thread_test.c -- the GL thread's queue (src/gpu/gl_thread.c), with
 * made-up functions behind glad's pointers.
 *
 * Each made-up function works its number and its arguments into a running sum
 * on the GL thread, and the test does the same before it calls one, so the two
 * sums agree only while every call arrives once, in order and unchanged. The
 * sums are compared after each call that has to be complete when it returns.
 * The rounds are chosen for the queue's edges: its end many times over, a
 * reader so slow that it fills up, a writer so slow that the reader sleeps.
 */
#define SDL_MAIN_HANDLED
#include "gl_thread.c"                    /* for its lists of functions, too */

static uint64_t s_want, s_made;           /* the sums: asked for, and made */
static uint64_t s_answer;                 /* what the last one returned */
static unsigned s_n_made, s_slow;         /* the reader sleeps every s_slow calls */
static uint64_t s_n_waits;
static SDL_threadID s_gl_id;
static int s_bad;

static void check(int ok, const char *what)
{
    if (!ok && ++s_bad <= 20)
        printf("FAIL: %s\n", what);
}

static uint64_t rnd(void)
{
    static uint64_t x = 88172645463325252ull;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

static void fill(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    while (n--)
        *b++ = (uint8_t)(rnd() >> 24);
}

static void mix(uint64_t *sum, const void *v, size_t n)
{
    uint64_t w = 0;
    memcpy(&w, v, n);
    *sum = (*sum ^ w) * 0x9E3779B97F4A7C15ull;
    *sum ^= *sum >> 29;
}

/* A call's parameters, from its struct s. */
#define MIX0(sum)
#define MIX1(sum)  mix(sum, &s.a, sizeof s.a);
#define MIX2(sum)  MIX1(sum) mix(sum, &s.b, sizeof s.b);
#define MIX3(sum)  MIX2(sum) mix(sum, &s.c, sizeof s.c);
#define MIX4(sum)  MIX3(sum) mix(sum, &s.d, sizeof s.d);
#define MIX5(sum)  MIX4(sum) mix(sum, &s.e, sizeof s.e);
#define MIX6(sum)  MIX5(sum) mix(sum, &s.f, sizeof s.f);
#define MIX7(sum)  MIX6(sum) mix(sum, &s.g, sizeof s.g);
#define MIX9(sum)  MIX7(sum) mix(sum, &s.h, sizeof s.h); mix(sum, &s.i, sizeof s.i);
#define MIX10(sum) MIX9(sum) mix(sum, &s.j, sizeof s.j);

#define NUMBER(name, n, ...)                id_##name,
#define NUMBER_ANSWERED(type, name, n, ...) id_##name,
enum { QUEUED(NUMBER) N_QUEUED, WAITED(NUMBER) ANSWERED(NUMBER_ANSWERED) N_ALL };

/* ---- behind glad's pointers ----------------------------------------------- */

static void made(int id)
{
    check(SDL_ThreadID() == s_gl_id, "a GL call was made on another thread");
    if (s_slow && ++s_n_made % s_slow == 0)
        SDL_Delay(1);
    mix(&s_made, &id, sizeof id);
}

#define FAKE(name, n, ...)                                                    \
    static void GLAD_API_PTR fake_##name(PARAMS##n(__VA_ARGS__))              \
    {                                                                         \
        name##Args s = { NAMES##n };                                          \
        (void)s;                                                              \
        made(id_##name);                                                      \
        MIX##n(&s_made)                                                       \
    }
#define FAKE_ANSWERED(type, name, n, ...)                                     \
    static type GLAD_API_PTR fake_##name(PARAMS##n(__VA_ARGS__))              \
    {                                                                         \
        name##Args s = { NAMES##n, 0 };                                       \
        (void)s;                                                              \
        made(id_##name);                                                      \
        MIX##n(&s_made)                                                       \
        s_answer = s_made;                                                    \
        return (type)(uintptr_t)s_answer;                                     \
    }
QUEUED(FAKE)
WAITED(FAKE)
ANSWERED(FAKE_ANSWERED)

/* ---- in the renderer's place ---------------------------------------------- */

#define ASK(name, n, ...)                                                     \
    static void ask_##name(void)                                              \
    {                                                                         \
        int id = id_##name;                                                   \
        name##Args s;                                                         \
        fill(&s, sizeof s);                                                   \
        mix(&s_want, &id, sizeof id);                                         \
        MIX##n(&s_want)                                                       \
        glad_gl##name(VALUES##n);                                             \
    }
#define ASK_WAITED(name, n, ...)                                              \
    ASK(name, n, __VA_ARGS__)                                                 \
    static void wait_##name(void)                                             \
    {                                                                         \
        ask_##name();                                                         \
        check(s_made == s_want, "gl" #name " returned before it was made");   \
    }
#define ASK_ANSWERED(type, name, n, ...)                                      \
    static void wait_##name(void)                                             \
    {                                                                         \
        int id = id_##name;                                                   \
        name##Args s;                                                         \
        type got;                                                             \
        fill(&s, sizeof s);                                                   \
        mix(&s_want, &id, sizeof id);                                         \
        MIX##n(&s_want)                                                       \
        got = glad_gl##name(VALUES##n);                                       \
        check(s_made == s_want, "gl" #name " returned before it was made");   \
        check(got == (type)(uintptr_t)s_answer, "gl" #name "'s answer");      \
    }
QUEUED(ASK)
WAITED(ASK_WAITED)
ANSWERED(ASK_ANSWERED)

#define ROW(name, n, ...)                { "gl" #name, ask_##name },
#define ROW_WAITED(name, n, ...)         { "gl" #name, wait_##name },
#define ROW_ANSWERED(type, name, n, ...) { "gl" #name, wait_##name },
static const struct {
    const char *name;
    void (*ask)(void);
} k_all[] = { QUEUED(ROW) { NULL, NULL }, WAITED(ROW_WAITED) ANSWERED(ROW_ANSWERED) };

static void ask_queued(void)
{
    k_all[rnd() % N_QUEUED].ask();
}

static void ask_waited(void)
{
    s_n_waits++;
    k_all[N_QUEUED + 1 + rnd() % (N_ALL - N_QUEUED - 1)].ask();
}

/* For glt_run: everything asked for before it has been made, and what it asks
 * for itself is made at once, on the same thread. */
static void run_inside(void *again)
{
    int i;

    check(SDL_ThreadID() == s_gl_id, "glt_run ran its function on another thread");
    check(s_made == s_want, "glt_run came before calls queued earlier");
    for (i = 0; i < 4; i++) {
        k_all[rnd() % N_QUEUED].ask();
        check(s_made == s_want, "a call inside glt_run was put off or changed");
    }
    if (again)
        glt_run(run_inside, NULL);
}

static void run(void)
{
    s_n_waits++;
    glt_run(run_inside, rnd() & 1 ? &s_bad : NULL);
    check(s_made == s_want, "glt_run returned before its function");
}

/* For glt_post: it runs in its turn, next to what the test does meanwhile, so
 * the test has added up what it does before. */
static void posted(void *number)
{
    uint64_t before;

    made(N_ALL);
    mix(&s_made, &number, sizeof number);
    before = s_made;
    glad_glFlush();
    check(s_made != before, "a call inside glt_post was put off");
}

static void post(void)
{
    void *number = (void *)(uintptr_t)rnd();
    int id = N_ALL, flush = id_Flush;

    mix(&s_want, &id, sizeof id);
    mix(&s_want, &number, sizeof number);
    mix(&s_want, &flush, sizeof flush);
    glt_post(posted, number);
}

static void round_of(const char *what, unsigned calls, unsigned wait_every, unsigned pause_us)
{
    int before = s_bad;
    unsigned i;

    for (i = 0; i < calls; i++) {
        uint64_t r = rnd();
        if (r % 50 == 0)
            post();
        else if (r % wait_every)
            ask_queued();
        else if (r & 0x100000)
            run();
        else
            ask_waited();
        if (pause_us && r >> 32 & 1) {
            uint64_t until = now_ns() + (r >> 33) % pause_us * 1000u;
            while (now_ns() < until)
                _mm_pause();
        }
    }
    run();
    printf("%-46s %s\n", what, s_bad == before ? "ok" : "FAILED");
}

static int take(void)
{
    s_gl_id = SDL_ThreadID();
    return 1;
}

static int refuse(void)
{
    return 0;
}

#define SET(name, n, ...)                glad_gl##name = fake_##name;
#define SET_ANSWERED(type, name, n, ...) glad_gl##name = fake_##name;

int main(void)
{
    static char off[] = "THUG_GL_THREAD=0", on[] = "THUG_GL_THREAD=1";
    uint64_t busy, waits;
    unsigned i;

    QUEUED(SET)
    WAITED(SET)
    ANSWERED(SET_ANSWERED)

    /* Without the thread: calls go straight to the driver from this one. */
    s_gl_id = SDL_ThreadID();
    putenv(off);
    check(!glt_start(take), "THUG_GL_THREAD=0 still started a thread");
    putenv(on);
    check(!glt_start(refuse), "a thread without a context was taken for one");
    check(glad_glFlush == fake_Flush, "functions replaced without a thread");
    post();
    check(s_made == s_want, "glt_post put its function off without a thread");
    run();
    glt_stats(&busy, &waits);
    check(!busy && !waits, "statistics without a thread");
    s_n_waits = 0;
    printf("%-46s %s\n", "no thread", s_bad ? "FAILED" : "ok");

    check(glt_start(take), "the thread did not start");
    check(s_gl_id != SDL_ThreadID(), "take() ran on the calling thread");
    for (i = 0; i < sizeof k_all / sizeof k_all[0]; i++) {
        if (!k_all[i].ask)
            continue;
        s_n_waits += i > N_QUEUED;
        k_all[i].ask();
        run();
        if (s_made != s_want) {
            printf("FAIL: %s\n", k_all[i].name);
            s_made = s_want;
        }
    }
    printf("%-46s %s\n", "each function", s_bad ? "FAILED" : "ok");

    round_of("many times round the ring", 2000000, 2000, 0);
    round_of("waiting often", 200000, 3, 0);
    s_slow = 2000;
    round_of("a slow reader, the ring full", 300000, 100000, 0);
    s_slow = 0;
    round_of("a slow writer, the reader asleep", 4000, 20, 150);
    s_slow = 7;
    round_of("both asleep", 1500, 3, 150);

    glt_stats(&busy, &waits);
    check(waits == s_n_waits, "the number of waits");
    check(busy > 0, "the GL thread's time");
    printf("%s\n", s_bad ? "FAILED" : "all passed");
    return s_bad ? 1 : 0;
}
