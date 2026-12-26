/**
 * Fragment shaders for one pixel-stage setup each. See ps_glsl.h.
 *
 * Every rule here is one of the general shader's (k_fs in gl_programs.c), with
 * the setup's words decided now instead of per pixel: keep the two in step.
 */
#include "ps_glsl.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void ps_key(PsKey *k, const Nv2aCombiner *rc, uint32_t clip_plane_mode,
            int textured, uint32_t alpha_func, int a2c)
{
    uint32_t i;

    memset(k, 0, sizeof *k);
    k->alpha_func = (uint16_t)(alpha_func == 0x207 ? 0 : alpha_func);
    k->a2c = (uint8_t)(k->alpha_func ? a2c : 0);
    if (!rc) {
        k->textured = textured != 0;
        return;
    }
    k->combine = 1;
    k->stages = (uint8_t)((rc->control & 0xFF) > 8 ? 8 : (rc->control & 0xFF));
    k->stage_program = rc->stage_program & 0xFFFFFu;
    k->final0 = rc->final0;
    k->final1 = rc->final1;
    for (i = 0; i < 4; i++)
        if (((k->stage_program >> (5 * i)) & 0x1F) == 5)
            k->clip_modes |= clip_plane_mode & (0xFu << (4 * i));
    for (i = 0; i < k->stages; i++) {
        k->color_ocw[i] = rc->color_ocw[i] & 0xFFFFFu;
        k->alpha_ocw[i] = rc->alpha_ocw[i] & 0x3CFFFu;
        if (k->color_ocw[i] & 0xFFF)
            k->color_icw[i] = rc->color_icw[i];
        else
            k->color_ocw[i] = 0;
        if (k->alpha_ocw[i] & 0xFFF)
            k->alpha_icw[i] = rc->alpha_icw[i];
        else
            k->alpha_ocw[i] = 0;
        if ((k->color_ocw[i] & 0xF00 && k->color_ocw[i] & 0x4000)
                || (k->alpha_ocw[i] & 0xF00 && k->alpha_ocw[i] & 0x4000))
            k->mux_alpha = (rc->control >> 8) & 1;
    }
}

uint64_t ps_key_hash(const PsKey *k)
{
    uint64_t h = 0xcbf29ce484222325ull, v;
    size_t i;

    _Static_assert(sizeof(PsKey) % 8 == 0, "PsKey is hashed in words of 8");
    for (i = 0; i < sizeof *k; i += 8) {
        memcpy(&v, (const char *)k + i, 8);
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h;
}

/* ---- The text ----------------------------------------------------------------- */

typedef struct {
    char  *p;
    size_t n, cap;
    int    full;
} Out;

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void put(Out *o, const char *f, ...)
{
    va_list a;
    int n;

    if (o->full)
        return;
    va_start(a, f);
    n = vsnprintf(o->p + o->n, o->cap - o->n, f, a);
    va_end(a);
    if (n < 0 || (size_t)n >= o->cap - o->n)
        o->full = 1;
    else
        o->n += (size_t)n;
}

/* One mapped combiner input, PS_INPUTMAPPING in the byte's top three bits. */
static void mapped(Out *o, uint32_t byte, const char *x)
{
    switch ((byte >> 5) & 7) {
    case 0:  put(o, "max(%s, 0.0)", x); break;
    case 1:  put(o, "(1.0 - clamp(%s, 0.0, 1.0))", x); break;
    case 2:  put(o, "(2.0 * max(%s, 0.0) - 1.0)", x); break;
    case 3:  put(o, "(-2.0 * max(%s, 0.0) + 1.0)", x); break;
    case 4:  put(o, "(max(%s, 0.0) - 0.5)", x); break;
    case 5:  put(o, "(-max(%s, 0.0) + 0.5)", x); break;
    case 6:  put(o, "%s", x); break;
    default: put(o, "(-%s)", x); break;
    }
}

static void in_rgb(Out *o, uint32_t byte)
{
    char x[24];

    /* Register 0 always reads zero, and so does what is mapped from it. */
    if (byte & 0xF)
        snprintf(x, sizeof x, "R%u.%s", byte & 0xF, byte & 0x10 ? "aaa" : "rgb");
    else
        snprintf(x, sizeof x, "vec3(0.0)");
    mapped(o, byte, x);
}

static void in_a(Out *o, uint32_t byte)
{
    char x[24];

    if (byte & 0xF)
        snprintf(x, sizeof x, "R%u.%s", byte & 0xF, byte & 0x10 ? "a" : "b");
    else
        snprintf(x, sizeof x, "0.0");
    mapped(o, byte, x);
}

/* `x` through a stage's output scale and bias, and its clamp. */
static void scaled(Out *o, const char *x, uint32_t flags)
{
    switch (flags & 0x38) {
    case 0x08: put(o, "clamp(%s - 0.5, -1.0, 1.0)", x); break;
    case 0x10: put(o, "clamp(%s * 2.0, -1.0, 1.0)", x); break;
    case 0x18: put(o, "clamp((%s - 0.5) * 2.0, -1.0, 1.0)", x); break;
    case 0x20: put(o, "clamp(%s * 4.0, -1.0, 1.0)", x); break;
    case 0x30: put(o, "clamp(%s * 0.5, -1.0, 1.0)", x); break;
    default:   put(o, "clamp(%s, -1.0, 1.0)", x); break;
    }
}

/* One half of a stage, colour or alpha: its products and their sum, into
 * temporaries, since every input is read before any output is written. */
static void half_stage(Out *o, uint32_t icw, uint32_t ocw, int alpha)
{
    const char *type = alpha ? "float" : "vec3", *t = alpha ? "a" : "c";
    uint32_t fl = ocw >> 12;
    int ab = (ocw & 0xF0) != 0, cd = (ocw & 0xF) != 0, ms = (ocw & 0xF00) != 0, i;
    char x[16];

    for (i = 0; i < 2; i++) {
        uint32_t p = icw >> (i ? 0 : 16);
        if (!(i ? cd : ab) && !ms)
            continue;
        put(o, "    %s %sp%d = ", type, t, i);
        if (!alpha && (fl & (i ? 1u : 2u))) {
            put(o, "vec3(dot(");
            in_rgb(o, p >> 8);
            put(o, ", ");
            in_rgb(o, p);
            put(o, "));\n");
        } else {
            (alpha ? in_a : in_rgb)(o, p >> 8);
            put(o, " * ");
            (alpha ? in_a : in_rgb)(o, p);
            put(o, ";\n");
        }
    }
    if (ms) {
        put(o, "    %s %so2 = ", type, t);
        snprintf(x, sizeof x, "%ss", t);
        if (fl & 4)
            put(o, "mux ? %sp1 : %sp0;\n", t, t);
        else
            put(o, "%sp0 + %sp1;\n", t, t);
        snprintf(x, sizeof x, "%so2", t);
        put(o, "    %s = ", x);
        scaled(o, x, fl);
        put(o, ";\n");
    }
    for (i = 0; i < 2; i++) {
        if (!(i ? cd : ab))
            continue;
        snprintf(x, sizeof x, "%sp%d", t, i);
        put(o, "    %s %so%d = ", type, t, i);
        scaled(o, x, fl);
        put(o, ";\n");
    }
}

static void general_stage(Out *o, const PsKey *k, uint32_t s)
{
    uint32_t c = k->color_ocw[s], a = k->alpha_ocw[s], d;

    put(o, "    {\n    R1 = uRcC0[%u]; R2 = uRcC1[%u];\n", s, s);
    if ((c & 0xF00 && c & 0x4000) || (a & 0xF00 && a & 0x4000))
        put(o, "    bool mux = %s;\n", k->mux_alpha ? "R12.a >= 0.5"
                                       : "(int(R12.a * 255.0) & 1) != 0");
    if (c)
        half_stage(o, k->color_icw[s], c, 0);
    if (a)
        half_stage(o, k->alpha_icw[s], a, 1);
    if ((d = (c >> 4) & 0xF) != 0)
        put(o, "    R%u%s\n", d, c & 0x80000 ? " = co0.rgbb;" : ".rgb = co0;");
    if ((d = c & 0xF) != 0)
        put(o, "    R%u%s\n", d, c & 0x40000 ? " = co1.rgbb;" : ".rgb = co1;");
    if ((d = (c >> 8) & 0xF) != 0)
        put(o, "    R%u.rgb = co2;\n", d);
    if ((d = (a >> 4) & 0xF) != 0)
        put(o, "    R%u.a = ao0;\n", d);
    if ((d = a & 0xF) != 0)
        put(o, "    R%u.a = ao1;\n", d);
    if ((d = (a >> 8) & 0xF) != 0)
        put(o, "    R%u.a = ao2;\n", d);
    put(o, "    }\n");
}

static void final_stage(Out *o, const PsKey *k)
{
    uint32_t f0 = k->final0, f1 = k->final1;

    if (!f0 && !f1) {
        put(o, "    vec4 c = clamp(R12, 0.0, 1.0);\n");
        return;
    }
    put(o, "    R1 = uRcFC0; R2 = uRcFC1;\n");
    put(o, "    R14 = vec4(");
    if (f1 & 0x80)
        put(o, "clamp(");
    put(o, "%s + %s", f1 & 0x40 ? "(1.0 - R5.rgb)" : "R5.rgb",
        f1 & 0x20 ? "(1.0 - R12.rgb)" : "R12.rgb");
    if (f1 & 0x80)
        put(o, ", 0.0, 1.0)");
    put(o, ", 0.0);\n    R15 = vec4(");
    in_rgb(o, f1 >> 24);
    put(o, " * ");
    in_rgb(o, f1 >> 16);
    put(o, ", 0.0);\n    vec3 fa = ");
    in_rgb(o, f0 >> 24);
    put(o, ";\n    vec4 c = clamp(vec4(");
    in_rgb(o, f0);
    put(o, " + ");
    in_rgb(o, f0 >> 8);
    put(o, " * (1.0 - fa) + ");
    in_rgb(o, f0 >> 16);
    put(o, " * fa, ");
    in_a(o, f1 >> 8);
    put(o, "), 0.0, 1.0);\n");
}

/* What a texture stage gives the combiners (rc_stage in the general shader). */
static void texture_stage(Out *o, const PsKey *k, uint32_t st)
{
    static const char *const tex[4] = { "uTex", "uTex1", "uTex2", "uTex3" };
    static const char *const before[4] = { "vec4(0.0)", "R8", "R9", "R10" };
    uint32_t mode = (k->stage_program >> (5 * st)) & 0x1F, j;
    uint32_t reg = 8 + st;

    if (mode == 0) {
        put(o, "    vec4 R%u = vec4(0.0, 0.0, 0.0, 1.0);\n", reg);
        return;
    }
    if (mode >= 8) {
        put(o, "    vec4 R%u = vec4(0.0);\n", reg);
        return;
    }
    put(o, "    vec4 s%u = pSt%u * iw;\n", st, st);
    if (mode == 4) {
        put(o, "    vec4 R%u = clamp(s%u, 0.0, 1.0);\n", reg, st);
        return;
    }
    if (mode == 5) {
        for (j = 0; j < 4; j++)
            put(o, "    if (s%u.%c %s 0.0) discard;\n", st, "xyzw"[j],
                (k->clip_modes >> (4 * st + j)) & 1 ? ">=" : "<");
        put(o, "    vec4 R%u = vec4(0.0);\n", reg);
        return;
    }
    put(o, "    float q%u = s%u.w != 0.0 ? s%u.w : 1.0;\n", st, st, st);
    if (mode == 6 || mode == 7) {
        put(o, "    vec4 R%u = texture(%s, (s%u.xy / q%u + rc_bump_dir(%uu, %s))"
               " * uTexScale[%u].xy);\n", reg, tex[st], st, st, st, before[st], st);
        if (mode == 7)
            put(o, "    R%u *= uRcBumpSO[%u].x * (sign3(%s.r) * 0.5 + 0.5)"
                   " + uRcBumpSO[%u].y;\n", reg, st, before[st], st);
        return;
    }
    put(o, "    vec4 R%u = texture(%s, s%u.xy * uTexScale[%u].xy / q%u);\n",
        reg, tex[st], st, st, st);
}

static void alpha_test(Out *o, const PsKey *k)
{
    static const char *const fail[8] = {
        "true", "!(c.a < uAlphaRef)", "!(c.a == uAlphaRef)", "!(c.a <= uAlphaRef)",
        "!(c.a > uAlphaRef)", "!(c.a != uAlphaRef)", "!(c.a >= uAlphaRef)", "false" };
    uint32_t f = k->alpha_func;

    if (!f)
        return;
    if (k->a2c > 1 && (f == 0x204 || f == 0x206)) {
        put(o,
            "    float w = fwidth(c.a);\n"
            "    if (w > 1.0 / 1024.0) {\n"
            "        int n = int(clamp((c.a - uAlphaRef) / w + 0.5, 0.0, 1.0)"
                                " * %u.0 + 0.5);\n"
            "        if (n <= 0) discard;\n"
            "        gl_SampleMask[0] = (1 << n) - 1;\n"
            "        frag = c;\n"
            "        return;\n"
            "    }\n", (unsigned)k->a2c);
    }
    if (f >= 0x200 && f < 0x207)
        put(o, "    if (%s) discard;\n", fail[f - 0x200]);
}

size_t ps_glsl(const PsKey *k, char *out, size_t cap)
{
    Out o = { out, 0, cap, 0 };
    uint32_t s;

    put(&o, "void main() {\n    float iw = 1.0 / pRhw;\n");
    /* A shader that writes gl_SampleMask anywhere must write it on every path. */
    if (k->a2c > 1)
        put(&o, "    gl_SampleMask[0] = -1;\n");
    if (k->combine) {
        for (s = 0; s < 4; s++)
            texture_stage(&o, k, s);
        put(&o, "    vec4 R1 = vec4(0.0), R2 = vec4(0.0), R3 = vec4(uRcFog.rgb, pFog * iw);\n"
                "    vec4 R4 = pColor * iw, R5 = pSpec * iw, R6 = vec4(0.0), R7 = vec4(0.0);\n"
                "    vec4 R12 = vec4(0.0, 0.0, 0.0, %s), R13 = vec4(0.0);\n"
                "    vec4 R14 = vec4(0.0), R15 = vec4(0.0);\n",
            k->stage_program & 0x1F ? "R8.a" : "1.0");
        for (s = 0; s < k->stages; s++)
            general_stage(&o, k, s);
        final_stage(&o, k);
    } else {
        put(&o, "    vec4 c = pColor * iw;\n");
        if (k->textured)
            put(&o, "    c *= texture(uTex, pSt0.xy * iw * uTexScale[0].xy);\n");
    }
    alpha_test(&o, k);
    put(&o, "    frag = c;\n}\n");
    return o.full ? 0 : o.n;
}
