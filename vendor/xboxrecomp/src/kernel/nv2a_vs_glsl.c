/**
 * The NV2A's vertex stage as GLSL. See nv2a_vs_glsl.h for the contract.
 *
 * Two generators: a vertex program instruction by instruction (the encoding is
 * at the top of nv2a_vsh_interp.c, whose run_mac and run_ilu this mirrors),
 * and the fixed-function unit for one configuration (ffp_vertex, lit_color and
 * ffp_texcoords in nv2a_pb_exec.c). When one of those changes, change the
 * same thing here: a title's picture must not depend on where its vertices
 * were transformed.
 */
#include "nv2a_vs_glsl.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define CONSTANTS 192u

typedef struct {
    char  *p;
    size_t cap, n;
    int    full;
} Out;

static void put(Out *o, const char *fmt, ...)
{
    va_list ap;
    int k;

    if (o->full)
        return;
    va_start(ap, fmt);
    k = vsnprintf(o->p + o->n, o->cap - o->n, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= o->cap - o->n)
        o->full = 1;
    else
        o->n += (size_t)k;
}

static uint32_t field(const uint32_t *ins, int dw, int lo, int width)
{
    return (ins[dw] >> lo) & ((1u << width) - 1u);
}

/* ---- sources ------------------------------------------------------------- */

enum { MUX_TEMP = 1, MUX_INPUT = 2 };        /* anything else reads c[] */

typedef struct { uint32_t neg, swz, mux, reg; } Src;

static Src source(const uint32_t *ins, int which)
{
    Src s;

    if (which == 0) {
        s.neg = field(ins, 1, 8, 1); s.swz = field(ins, 1, 0, 8);
        s.mux = field(ins, 2, 26, 2); s.reg = field(ins, 2, 28, 4);
    } else if (which == 1) {
        s.neg = field(ins, 2, 25, 1); s.swz = field(ins, 2, 17, 8);
        s.mux = field(ins, 2, 11, 2); s.reg = field(ins, 2, 13, 4);
    } else {
        s.neg = field(ins, 2, 10, 1); s.swz = field(ins, 2, 2, 8);
        s.mux = field(ins, 3, 28, 2);
        s.reg = (field(ins, 2, 0, 2) << 2) | field(ins, 3, 30, 2);
    }
    return s;
}

/* Which sources an operation pair reads: bit k is source k (A, B, C). */
static uint32_t reads(uint32_t mac, uint32_t ilu)
{
    uint32_t r = 0;

    if (mac)
        r |= 1;
    if (mac == 2 || (mac >= 4 && mac <= 12))
        r |= 2;
    if (mac == 3 || mac == 4 || ilu)
        r |= 4;
    return r;
}

/* A source as a vec4 expression in parentheses. */
static const char *src_text(const uint32_t *ins, int which, char b[64])
{
    static const char xyzw[] = "xyzw";
    Src s = source(ins, which);
    char name[32], sw[8] = "";

    if (s.mux == MUX_TEMP) {
        snprintf(name, sizeof name, "r%u", s.reg <= 12 ? (unsigned)s.reg : 0u);
    } else if (s.mux == MUX_INPUT) {
        snprintf(name, sizeof name, "v%u", (unsigned)field(ins, 1, 9, 4));
    } else {
        uint32_t k = field(ins, 1, 13, 8);
        if (field(ins, 3, 1, 1))
            snprintf(name, sizeof name, "c[nv_ci(a0 + %u)]", (unsigned)k);
        else
            snprintf(name, sizeof name, "c[%u]", k < CONSTANTS ? (unsigned)k : 0u);
    }
    if (s.swz != 0x1B)                       /* not .xyzw */
        snprintf(sw, sizeof sw, ".%c%c%c%c", xyzw[(s.swz >> 6) & 3],
                 xyzw[(s.swz >> 4) & 3], xyzw[(s.swz >> 2) & 3], xyzw[s.swz & 3]);
    snprintf(b, 64, "(%s%s%s)", s.neg ? "-" : "", name, sw);
    return b;
}

uint16_t nv2a_vs_program_inputs(const uint32_t (*code)[4], uint32_t count,
                                int *relative, uint32_t *top_constant,
                                int *writes_constants)
{
    uint16_t in = 0;
    uint32_t i, top = 0;
    int k, rel = 0, wr = 0;

    for (i = 0; i < count; i++) {
        const uint32_t *ins = code[i];
        uint32_t r = reads(field(ins, 1, 21, 4), field(ins, 1, 25, 3));

        for (k = 0; k < 3; k++) {
            Src s;
            if (!(r & (1u << k)))
                continue;
            s = source(ins, k);
            if (s.mux == MUX_INPUT) {
                in |= (uint16_t)(1u << field(ins, 1, 9, 4));
            } else if (s.mux != MUX_TEMP) {
                uint32_t c = field(ins, 1, 13, 8);
                if (field(ins, 3, 1, 1))
                    rel = 1;
                else if (c < CONSTANTS && c > top)
                    top = c;
            }
        }
        if (field(ins, 3, 12, 4) && !field(ins, 3, 11, 1))
            wr = 1;
    }
    if (relative)
        *relative = rel;
    if (top_constant)
        *top_constant = top;
    if (writes_constants)
        *writes_constants = wr;
    return in;
}

/* ---- the key ------------------------------------------------------------- */

static int ffp_texgen_any(const Nv2aVsKey *k)
{
    int s, j;

    for (s = 0; s < 4; s++)
        for (j = 0; j < 4; j++)
            if (k->texgen[s][j])
                return 1;
    return 0;
}

void nv2a_vs_key_finish(Nv2aVsKey *k)
{
    if (k->program) {
        int rel;
        uint32_t top;
        nv2a_vs_program_inputs((const uint32_t (*)[4])k->code, k->count, &rel, &top, NULL);
        k->constants = (uint16_t)(rel ? CONSTANTS : top + 1);
        return;
    }
    if (k->texmat)
        k->constants = NV2A_FFP_C_COUNT;
    else if (ffp_texgen_any(k))
        k->constants = NV2A_FFP_C_TEXMAT;
    else if (k->lit)
        k->constants = NV2A_FFP_C_PLANE;
    else
        k->constants = NV2A_FFP_C_MODELVIEW;
}

#define KEY_HEAD offsetof(Nv2aVsKey, code)

uint64_t nv2a_vs_key_hash(const Nv2aVsKey *k)
{
    const uint8_t *p = (const uint8_t *)k;
    size_t n = KEY_HEAD + (size_t)k->count * 16u, i;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n, v;

    for (i = 0; i + 8 <= n; i += 8) {
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    for (v = 0; i < n; i++)
        v = v << 8 | p[i];
    h = (h ^ v) * 0xC4CEB9FE1A85EC53ull;
    return h ^ (h >> 33);
}

int nv2a_vs_key_equal(const Nv2aVsKey *a, const Nv2aVsKey *b)
{
    return a->count == b->count
        && memcmp(a, b, KEY_HEAD + (size_t)a->count * 16u) == 0;
}

/* ---- what every shader starts with --------------------------------------- */

static void prologue(Out *o, const Nv2aVsKey *k)
{
    int a;

    for (a = 0; a < 16; a++)
        if (k->arrays & (1u << a))
            put(o, "layout(location = %d) in %s nvA%d;\n", a,
                (k->packed & (1u << a)) ? "int" : "vec4", a);
    put(o, "layout(std140) uniform Nv2aXf {\n"
           "    vec4 uAa;\n"
           "    vec4 uFog;\n"
           "    vec4 c[%u];\n"
           "%s};\n", (unsigned)k->constants, k->current ? "    vec4 uCur[16];\n" : "");
    /* The sums are written out so their order is the interpreter's. */
    put(o, "%s",
        "float nv_dp3(vec4 a, vec4 b) {\n"
        "    PRECISE float r = a.x * b.x + a.y * b.y + a.z * b.z;\n"
        "    return r;\n"
        "}\n"
        "float nv_dph(vec4 a, vec4 b) {\n"
        "    PRECISE float r = a.x * b.x + a.y * b.y + a.z * b.z + b.w;\n"
        "    return r;\n"
        "}\n"
        "float nv_dp4(vec4 a, vec4 b) {\n"
        "    PRECISE float r = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;\n"
        "    return r;\n"
        "}\n"
        /* A GPU's own division is a unit or two in the last place off, which
         * far from the camera is as much as the depth bias between a decal and
         * its wall. One Newton step with a fused multiply-add rounds it as the
         * CPU does. */
        "#ifdef GL_ARB_gpu_shader5\n"
        "float nv_inv(float x) {\n"
        "    PRECISE float r = 1.0 / x, a = abs(x);\n"
        "    if (a > 1e-30 && a < 1e30) {\n"
        "        PRECISE float e = fma(-x, r, 1.0);\n"
        "        r = fma(e, r, r);\n"
        "    }\n"
        "    return r;\n"
        "}\n"
        "float nv_div(float a, float b) {\n"
        "    PRECISE float r = nv_inv(b), q = a * r, e = abs(q);\n"
        "    if (e > 1e-30 && e < 1e30) {\n"
        "        e = fma(-b, q, a);\n"
        "        q = fma(e, r, q);\n"
        "    }\n"
        "    return q;\n"
        "}\n"
        "#else\n"
        "float nv_inv(float x) { return 1.0 / x; }\n"
        "float nv_div(float a, float b) { return a / b; }\n"
        "#endif\n"
        /* fetch_attr()'s formats that GL's own fetch does not have, or not with
         * its rounding: skin weights come in both. */
        "vec4 nv_cmp(int p) {\n"
        "    return vec4(nv_div(float((p << 21) >> 21), 1023.0),\n"
        "                nv_div(float((p << 10) >> 21), 1023.0),\n"
        "                nv_div(float(p >> 22), 511.0), 1.0);\n"
        "}\n"
        "vec4 nv_s16(vec4 v, float w) {\n"
        "    return vec4(nv_div(v.x, 32767.0), nv_div(v.y, 32767.0),\n"
        "                nv_div(v.z, 32767.0), nv_div(v.w, w));\n"
        "}\n"
        /* fog_factor(): the fog unit, from the program's oFog.x. */
        "float nv_fog(float d) {\n"
        "    float f;\n"
        "    if (uFog.x == 0.0) return 1.0;\n"
        "    if (uFog.x == 1.0) f = uFog.y + exp2(d * uFog.z * 16.0) - 1.5;\n"
        "    else if (uFog.x == 2.0) f = uFog.y + exp2(-d * d * uFog.z * uFog.z * 32.0) - 1.5;\n"
        "    else f = uFog.y + d * uFog.z - 1.0;\n"
        "    if (uFog.w != 0.0) f = abs(f);\n"
        "    if (isnan(f)) f = 1.0;\n"
        "    return clamp(f, 0.0, 1.0);\n"
        "}\n");
}

/* `vec4 v<a>`, wherever its value comes from. */
static void input(Out *o, const Nv2aVsKey *k, int a)
{
    uint32_t bit = 1u << a;

    if (!(k->arrays & bit)) {
        if (k->current & bit)
            put(o, "    vec4 v%d = uCur[%d];\n", a, a);
        else
            put(o, "    vec4 v%d = vec4(0.0, 0.0, 0.0, 1.0);\n", a);
    } else if (k->packed & bit) {
        put(o, "    vec4 v%d = nv_cmp(nvA%d);\n", a, a);
    } else if (k->snorm16 & bit) {
        /* A w the array does not have is GL's 1, not a short to scale. */
        put(o, "    vec4 v%d = nv_s16(nvA%d, %s);\n",
            a, a, (k->snorm16_w & bit) ? "32767.0" : "1.0");
    } else {
        put(o, "    vec4 v%d = nvA%d;\n", a, a);
    }
}

/* ---- vertex programs ------------------------------------------------------ */

static const char *mask_text(uint32_t m, char b[8])
{
    int n = 0;

    b[n++] = '.';
    if (m & 8) b[n++] = 'x';
    if (m & 4) b[n++] = 'y';
    if (m & 2) b[n++] = 'z';
    if (m & 1) b[n++] = 'w';
    b[n] = 0;
    return b;
}

static void emit_mac(Out *o, const uint32_t *ins, uint32_t op)
{
    char a[64], b[64], c[64];

    src_text(ins, 0, a);
    src_text(ins, 1, b);
    src_text(ins, 2, c);
    switch (op) {
    case 2:  put(o, "m = %s * %s;", a, b); break;
    case 3:  put(o, "m = %s + %s;", a, c); break;
    case 4:  put(o, "m = %s * %s + %s;", a, b, c); break;
    case 5:  put(o, "m = vec4(nv_dp3(%s, %s));", a, b); break;
    case 6:  put(o, "m = vec4(nv_dph(%s, %s));", a, b); break;
    case 7:  put(o, "m = vec4(nv_dp4(%s, %s));", a, b); break;
    case 8:  put(o, "m = vec4(1.0, %s.y * %s.y, %s.z, %s.w);", a, b, a, b); break;
    case 9:  put(o, "m = min(%s, %s);", a, b); break;
    case 10: put(o, "m = max(%s, %s);", a, b); break;
    case 11: put(o, "m = vec4(lessThan(%s, %s));", a, b); break;
    case 12: put(o, "m = vec4(greaterThanEqual(%s, %s));", a, b); break;
    case 13: put(o, "m = %s; na = int(floor(m.x + 0.001));", a); break;
    default: put(o, "m = %s;", a); break;     /* mov, and anything unknown */
    }
}

static void emit_ilu(Out *o, const uint32_t *ins, uint32_t op)
{
    static const char *const fn[8] = { "", "", "nv_rcp", "nv_rcc", "nv_rsq",
                                       "nv_exp", "nv_log", "nv_lit" };
    char c[64];

    src_text(ins, 2, c);
    if (op <= 1)
        put(o, " i = %s;", c);
    else if (op == 7)
        put(o, " i = nv_lit(%s);", c);
    else
        put(o, " i = %s(%s.x);", fn[op], c);
}

static int program_body(Out *o, const Nv2aVsKey *k)
{
    uint32_t n;
    uint16_t in;
    int a, wr, final = 0;

    in = nv2a_vs_program_inputs((const uint32_t (*)[4])k->code, k->count, NULL, NULL, &wr);
    if (wr || !k->count || k->count > NV2A_VS_MAX_CODE)
        return 0;
    put(o, "%s",
        "int nv_ci(int i) { return (i < 0 || i > 191) ? 0 : i; }\n"
        "vec4 nv_rcp(float x) {\n"
        "    return vec4(x == 0.0 ? uintBitsToFloat(0x7F800000u) : nv_inv(x));\n"
        "}\n"
        "vec4 nv_rcc(float x) {\n"
        "    float f = x == 0.0 ? uintBitsToFloat((floatBitsToUint(x) & 0x80000000u)\n"
        "                                         | 0x7F800000u) : nv_inv(x);\n"
        "    if (abs(f) < 5.42101e-20) f = f < 0.0 ? -5.42101e-20 : 5.42101e-20;\n"
        "    if (abs(f) > 1.884467e19) f = f < 0.0 ? -1.884467e19 : 1.884467e19;\n"
        "    return vec4(f);\n"
        "}\n"
        "vec4 nv_rsq(float x) {\n"
        "    return vec4(x == 0.0 ? uintBitsToFloat(0x7F800000u) : 1.0 / sqrt(abs(x)));\n"
        "}\n"
        "vec4 nv_exp(float x) {\n"
        "    float f = floor(x);\n"
        "    return vec4(exp2(f), x - f, exp2(x), 1.0);\n"
        "}\n"
        "vec4 nv_log(float x) {\n"
        "    float y = abs(x), e;\n"
        "    if (y == 0.0) return vec4(uintBitsToFloat(0xFF800000u), 1.0,\n"
        "                              uintBitsToFloat(0xFF800000u), 1.0);\n"
        "    e = floor(log2(y));\n"
        "    return vec4(e, y / exp2(e), log2(y), 1.0);\n"
        "}\n"
        "vec4 nv_lit(vec4 s) {\n"
        "    float p = clamp(s.w, -127.9961, 127.9961);\n"
        "    float y = max(s.y, 0.0);\n"
        "    float z = y > 0.0 ? pow(y, p) : p > 0.0 ? 0.0 : p == 0.0 ? 1.0\n"
        "              : uintBitsToFloat(0x7F800000u);\n"
        "    if (!(s.x > 0.0)) z = 0.0;\n"
        "    return vec4(1.0, max(s.x, 0.0), z, 1.0);\n"
        "}\n"
        "void nv2a_vertex_stage(out vec4 P, out vec4 D0, out vec4 D1, out float F,\n"
        "                       out vec4 T0, out vec4 T1, out vec4 T2, out vec4 T3) {\n");
    for (a = 0; a < 16; a++)
        if (in & (1u << a))
            input(o, k, a);
    put(o, "%s",
        "    PRECISE vec4 r0 = vec4(0.0), r1 = r0, r2 = r0, r3 = r0, r4 = r0, r5 = r0,\n"
        "                 r6 = r0, r7 = r0, r8 = r0, r9 = r0, r10 = r0, r11 = r0, r12 = r0;\n"
        "    vec4 o3 = vec4(0.0, 0.0, 0.0, 1.0), o4 = o3, o5 = vec4(0.0);\n"
        "    vec4 o9 = o3, o10 = o3, o11 = o3, o12 = o3;\n"
        "    PRECISE vec4 m, i;\n"
        "    int a0 = 0, na = 0;\n");

    for (n = 0; n < k->count; n++) {
        const uint32_t *ins = k->code[n];
        uint32_t mac = field(ins, 1, 21, 4), ilu = field(ins, 1, 25, 3);
        uint32_t mm = field(ins, 3, 24, 4), im = field(ins, 3, 16, 4);
        uint32_t dst = field(ins, 3, 20, 4), it;
        uint32_t om = field(ins, 3, 12, 4), oa = field(ins, 3, 3, 8);
        int from_ilu = (int)field(ins, 3, 2, 1);
        char b[8];

        it = mac ? 1u : dst;                  /* paired, the ILU writes R1 */
        if (!mac || mac == 13)                /* ARL writes only a0 */
            mm = 0;
        if (!ilu)
            im = 0;
        /* Both units read their sources before either writes. */
        put(o, "    ");
        if (mac)
            emit_mac(o, ins, mac);
        else if (om && !from_ilu)
            put(o, "m = vec4(0.0);");
        if (ilu)
            emit_ilu(o, ins, ilu);
        else if (om && from_ilu)
            put(o, " i = vec4(0.0);");
        if (mac == 13)
            put(o, " a0 = na;");
        if (mm && dst <= 12) {
            mask_text(mm, b);
            put(o, " r%u%s = m%s;", (unsigned)dst, b, b);
        }
        if (im && it <= 12) {
            mask_text(im, b);
            put(o, " r%u%s = i%s;", (unsigned)it, b, b);
        }
        if (om) {
            mask_text(om, b);
            if (oa == 0)
                put(o, " r12%s = %c%s;", b, from_ilu ? 'i' : 'm', b);
            else if ((oa >= 3 && oa <= 5) || (oa >= 9 && oa <= 12))
                put(o, " o%u%s = %c%s;", (unsigned)oa, b, from_ilu ? 'i' : 'm', b);
        }
        put(o, "\n");
        if (field(ins, 3, 0, 1)) {
            final = 1;
            break;
        }
    }
    if (!final)
        return 0;
    /* xf_post(): an oPos.w of +0 or +inf means a position already in surface
     * units (the program never divided by w), drawn as if w were 1. */
    put(o, "%s",
        "    if ((r12.w == 0.0 || isinf(r12.w)) && (floatBitsToUint(r12.w) & 0x80000000u) == 0u)\n"
        "        r12.w = 1.0;\n"
        "    PRECISE vec4 p = vec4(r12.x * uAa.x, r12.y * uAa.y, r12.z, r12.w);\n"
        "    P = p;\n"
        "    D0 = clamp(o3, 0.0, 1.0); D1 = clamp(o4, 0.0, 1.0);\n"
        "    F = nv_fog(o5.x);\n"
        "    T0 = o9; T1 = o10; T2 = o11; T3 = o12;\n"
        "}\n");
    return 1;
}

/* ---- the fixed-function unit ---------------------------------------------- */

static void lighting(Out *o, const Nv2aVsKey *k)
{
    uint32_t emi = k->color_material & 3u, amb = (k->color_material >> 2) & 3u,
             dif = (k->color_material >> 4) & 3u;
    static const char *const src[4] = { "sa", "vc", "vs", "sa" };
    int i;

    /* color_material: 1 names the diffuse colour, 2 the specular one; without
     * a diffuse array that colour is white. */
    if (k->color_slot != NV2A_VS_NO_SLOT)
        put(o, "    vec4 vc = v%u;\n", (unsigned)k->color_slot);
    else
        put(o, "    vec4 vc = vec4(1.0);\n");
    if (emi == 2 || amb == 2 || dif == 2)
        put(o, "    vec4 vs = v4;\n");
    put(o, "    vec4 sa = vec4(c[%d].rgb, 1.0);\n"
           "    vec3 e = vec3(nv_dp3(c[%d], v0) + c[%d].w, nv_dp3(c[%d], v0) + c[%d].w,\n"
           "                  nv_dp3(c[%d], v0) + c[%d].w);\n",
        NV2A_FFP_C_AMBIENT, NV2A_FFP_C_MODELVIEW, NV2A_FFP_C_MODELVIEW,
        NV2A_FFP_C_MODELVIEW + 1, NV2A_FFP_C_MODELVIEW + 1,
        NV2A_FFP_C_MODELVIEW + 2, NV2A_FFP_C_MODELVIEW + 2);
    put(o, "    vec3 lc = %s.rgb * c[%d].rgb + %s.rgb;\n",
        src[amb], NV2A_FFP_C_EMISSION, src[emi]);
    for (i = 0; i < 8; i++) {
        uint32_t kind = (k->light_mask >> (2 * i)) & 3u;
        int l = NV2A_FFP_C_LIGHT + 4 * i;

        if (!kind)
            continue;
        put(o, "    {\n");
        if (kind == 1) {                       /* infinite */
            put(o, "        vec3 l = c[%d].xyz;\n        float att = 1.0;\n", l + 2);
        } else {                               /* local, spot: no cone */
            put(o, "        vec3 l = c[%d].xyz - e;\n"
                   "        float d = length(l);\n"
                   "        float att = c[%d].x + c[%d].y * d + c[%d].z * d * d;\n"
                   "        att = att > 1e-8 ? 1.0 / att : 1.0;\n"
                   "        if (d > c[%d].w && c[%d].w > 0.0) att = 0.0;\n"
                   "        if (d > 1e-8) l /= d;\n",
                l + 2, l + 3, l + 3, l + 3, l + 3, l + 3);
        }
        put(o, "        lc += att * (c[%d].rgb%s%s + c[%d].rgb%s%s * max(dot(n, l), 0.0));\n"
               "    }\n", l,
            amb == 1 || amb == 2 ? " * " : "", amb == 1 ? "vc.rgb" : amb == 2 ? "vs.rgb" : "",
            l + 1,
            dif == 1 || dif == 2 ? " * " : "", dif == 1 ? "vc.rgb" : dif == 2 ? "vs.rgb" : "");
    }
    if (dif == 1 || dif == 2)
        put(o, "    D0 = clamp(vec4(lc, %s.a), 0.0, 1.0);\n", dif == 1 ? "vc" : "vs");
    else
        put(o, "    D0 = clamp(vec4(lc, c[%d].w), 0.0, 1.0);\n", NV2A_FFP_C_AMBIENT);
}

static void texcoords(Out *o, const Nv2aVsKey *k)
{
    static const char xyzw[] = "xyzw";
    int s, j;

    for (s = 0; s < 4; s++) {
        for (j = 0; j < 4; j++) {
            int pl = NV2A_FFP_C_PLANE + 4 * s + j;
            switch (k->texgen[s][j]) {
            case NV2A_TEXGEN_EYE:
                put(o, "    T%d.%c = nv_dp4(c[%d], eye);\n", s, xyzw[j], pl);
                break;
            case NV2A_TEXGEN_OBJECT:
                put(o, "    T%d.%c = nv_dp4(c[%d], v0);\n", s, xyzw[j], pl);
                break;
            case NV2A_TEXGEN_SPHERE:
                put(o, "    T%d.%c = %s%c;\n", s, xyzw[j], j < 2 ? "sphere." : "0.",
                    j < 2 ? xyzw[j] : '0');
                break;
            case NV2A_TEXGEN_NORMAL:
                put(o, "    T%d.%c = %s%c;\n", s, xyzw[j], j < 3 ? "n." : "1.",
                    j < 3 ? xyzw[j] : '0');
                break;
            case NV2A_TEXGEN_REFLECTION:
                put(o, "    T%d.%c = %s%c;\n", s, xyzw[j], j < 3 ? "refl." : "1.",
                    j < 3 ? xyzw[j] : '0');
                break;
            default:
                break;
            }
        }
        if (k->texmat & (1u << s)) {
            int m = NV2A_FFP_C_TEXMAT + 4 * s;
            put(o, "    T%d = vec4(nv_dp4(c[%d], T%d), nv_dp4(c[%d], T%d),"
                   " nv_dp4(c[%d], T%d), nv_dp4(c[%d], T%d));\n",
                s, m, s, m + 1, s, m + 2, s, m + 3, s);
        }
    }
}

static int ffp_body(Out *o, const Nv2aVsKey *k)
{
    uint32_t used = 1u;                       /* the position */
    int s, j, dirs = 0, eye = 0, normal;

    if (k->color_slot != NV2A_VS_NO_SLOT)
        used |= 1u << k->color_slot;
    for (s = 0; s < 4; s++) {
        if (k->tex_slot[s] != NV2A_VS_NO_SLOT)
            used |= 1u << k->tex_slot[s];
        for (j = 0; j < 4; j++) {
            if (k->texgen[s][j] >= NV2A_TEXGEN_SPHERE)
                dirs = 1;
            if (k->texgen[s][j] == NV2A_TEXGEN_EYE)
                eye = 1;
        }
    }
    normal = k->normal && (dirs || k->lit);
    if (normal)
        used |= 1u << 2;
    if (k->lit && ((k->color_material & 3) == 2 || ((k->color_material >> 2) & 3) == 2
                   || ((k->color_material >> 4) & 3) == 2))
        used |= 1u << 4;                      /* a source is the specular colour */

    put(o, "void nv2a_vertex_stage(out vec4 P, out vec4 D0, out vec4 D1, out float F,\n"
           "                       out vec4 T0, out vec4 T1, out vec4 T2, out vec4 T3) {\n");
    for (s = 0; s < 16; s++)
        if (used & (1u << s))
            input(o, k, s);
    put(o, "    PRECISE vec4 q = vec4(nv_dp4(c[%d], v0), nv_dp4(c[%d], v0),\n"
           "                          nv_dp4(c[%d], v0), nv_dp4(c[%d], v0));\n"
           "    PRECISE vec4 p = vec4((nv_div(q.x, q.w) + c[%d].x) * uAa.x,\n"
           "                          (nv_div(q.y, q.w) + c[%d].y) * uAa.y,\n"
           "                          nv_div(q.z, q.w) + c[%d].z, q.w);\n"
           "    P = p;\n",
        NV2A_FFP_C_COMPOSITE, NV2A_FFP_C_COMPOSITE + 1, NV2A_FFP_C_COMPOSITE + 2,
        NV2A_FFP_C_COMPOSITE + 3, NV2A_FFP_C_OFFSET, NV2A_FFP_C_OFFSET, NV2A_FFP_C_OFFSET);

    if (normal || dirs) {
        put(o, "    vec3 n = vec3(0.0, 0.0, 1.0);\n");
        if (normal)
            put(o, "    n = vec3(nv_dp3(c[%d], v2), nv_dp3(c[%d], v2), nv_dp3(c[%d], v2));\n"
                   "    { float l = length(n); if (l > 1e-8) n /= l; }\n",
                NV2A_FFP_C_MODELVIEW, NV2A_FFP_C_MODELVIEW + 1, NV2A_FFP_C_MODELVIEW + 2);
    }
    if (k->lit)
        lighting(o, k);
    else if (k->color_slot != NV2A_VS_NO_SLOT)
        put(o, "    D0 = clamp(v%u, 0.0, 1.0);\n", (unsigned)k->color_slot);
    else
        put(o, "    D0 = vec4(1.0);\n");
    /* As ffp_vertex: no specular, and a fog coordinate of 0. */
    put(o, "    D1 = vec4(0.0);\n    F = nv_fog(0.0);\n");

    for (s = 0; s < 4; s++) {
        if (k->tex_slot[s] != NV2A_VS_NO_SLOT)
            put(o, "    T%d = v%u;\n", s, (unsigned)k->tex_slot[s]);
        else
            put(o, "    T%d = vec4(0.0, 0.0, 0.0, 1.0);\n", s);
    }
    if (eye || dirs)
        put(o, "    vec4 eye = vec4(nv_dp4(c[%d], v0), nv_dp4(c[%d], v0),"
               " nv_dp4(c[%d], v0), nv_dp4(c[%d], v0));\n",
            NV2A_FFP_C_MODELVIEW, NV2A_FFP_C_MODELVIEW + 1,
            NV2A_FFP_C_MODELVIEW + 2, NV2A_FFP_C_MODELVIEW + 3);
    if (dirs)
        put(o, "%s",
            "    vec3 u = vec3(0.0);\n"
            "    { float l = length(eye.xyz); if (l > 1e-8) u = eye.xyz / l; }\n"
            "    vec3 refl = u - 2.0 * dot(n, u) * n;\n"
            "    vec2 sphere = vec2(0.5);\n"
            "    { float d = 2.0 * length(vec3(refl.xy, refl.z + 1.0));\n"
            "      if (d > 1e-8) sphere = refl.xy / d + 0.5; }\n");
    texcoords(o, k);
    put(o, "}\n");
    return 1;
}

size_t nv2a_vs_glsl(const Nv2aVsKey *k, char *out, size_t cap)
{
    Out o = { out, cap, 0, 0 };

    if (!cap)
        return 0;
    prologue(&o, k);
    if (!(k->program ? program_body(&o, k) : ffp_body(&o, k)) || o.full)
        return 0;
    return o.n;
}
