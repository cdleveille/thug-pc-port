/**
 * The renderer's GL programs. See gl_programs.h.
 *
 * The plain vertex shader and the fragment shader come from the otogi1 fork's
 * back end by way of nv2a_pb_gl.c (its provenance note); what this project
 * changed in them is marked [thug].
 */
#include "gl_programs.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL.h>

#include "gl_thread.h"

int g_pb_sample_mask;

/* ---- The uniform blocks (UbDraw, UbRc) ------------------------------------ */

static const char *k_draw_block =
    "layout(std140) uniform PbDraw {\n"
    "    vec2 uSurf;\n"
    "    vec2 uOrigin;\n"
    "    float uInvZ;\n"
    "    float uAlphaRef;\n"
    "    vec2 uDrawPad;\n"
    "    int uAlphaTest;\n"
    "    int uAlphaFunc;\n"
    /* [thug] Samples per pixel when an alpha-tested draw should cover the
     * fraction of them its alpha says (multisampled, not blended), else 0. */
    "    int uA2C;\n"
    "    int uAlphaOne;\n"
    "    int uTextured;\n"
    "    int uRcOn;\n"
    "    int uFlat;\n"
    "    int uDepthViaW;\n"
    /* [thug] Per stage: 1/size for a linear (pitch) texture, whose coordinates
     * the NV2A takes in texels; 1 for a swizzled one (normalised). Logical
     * size, so a render target sampled at a higher internal resolution reads
     * the same place. */
    "    vec4 uTexScale[4];\n"
    "};\n";

static const char *k_rc_block =
    "layout(std140) uniform PbRc {\n"
    "    uvec4 uRcHead;\n"
    "    uvec4 uRcFinal;\n"
    "    uvec4 uRcCin[8];\n"
    "    uvec4 uRcAin[8];\n"
    "    uvec4 uRcOut[8];\n"
    "    uvec4 uRcClip[4];\n"
    "    vec4 uRcC0[8];\n"
    "    vec4 uRcC1[8];\n"
    "    vec4 uRcFC0;\n"
    "    vec4 uRcFC1;\n"
    "    vec4 uRcFog;\n"
    "    vec4 uRcBump[4];\n"           /* per stage: m00, m01, m10, m11 */
    "    vec4 uRcBumpSO[4];\n"         /* per stage: scale, offset */
    "};\n"
    "#define uRcStages int(uRcHead.x)\n"
    "#define uRcMuxAlpha int(uRcHead.y)\n"
    "#define uRcStPar uRcHead.z\n";

_Static_assert(sizeof(UbDraw) == 128, "UbDraw is not the std140 block");
_Static_assert(offsetof(UbDraw, tex_scale) == 64, "UbDraw is not the std140 block");
_Static_assert(offsetof(UbRc, out) == 288 && offsetof(UbRc, c0) == 480
               && offsetof(UbRc, bump) == 784 && sizeof(UbRc) == 912,
               "UbRc is not the std140 block");

void pb_rc_block(UbRc *u, const Nv2aCombiner *rc, uint32_t clip_plane_mode,
                 uint32_t fog_color)
{
    uint32_t ctl = rc->control, n = ctl & 0xFF;
    uint32_t per_stage_c0 = (ctl >> 8) & 0x10;    /* COMBINERCOUNT bit for c0 */
    uint32_t per_stage_c1 = (ctl >> 8) & 0x100;   /* ... and for c1 */
    float r;
    int i, j;

    memset(u, 0, sizeof *u);
    for (i = 0; i < 8; i++) {
        nv2a_rc_unpack(rc->factor0[per_stage_c0 ? i : 0], u->c0[i]);
        nv2a_rc_unpack(rc->factor1[per_stage_c1 ? i : 0], u->c1[i]);
        for (j = 0; j < 4; j++) {
            u->cin[i][j] = (rc->color_icw[i] >> (24 - 8 * j)) & 0xFF;
            u->ain[i][j] = (rc->alpha_icw[i] >> (24 - 8 * j)) & 0xFF;
        }
        u->out[i][0] = rc->color_ocw[i];
        u->out[i][1] = rc->alpha_ocw[i];
        u->out[i][2] = rc->color_ocw[i] >> 12;
        u->out[i][3] = rc->alpha_ocw[i] >> 12;
    }
    nv2a_rc_unpack(rc->final_c0, u->fc0);
    nv2a_rc_unpack(rc->final_c1, u->fc1);
    u->head[0] = n > 8 ? 8 : n;
    u->head[1] = (ctl >> 8) & 1;
    u->head[2] = rc->stage_program;
    u->final[0] = rc->final0;
    u->final[1] = rc->final1;
    for (i = 0; i < 4; i++) {
        /* SET_CLIP_PLANE_MODE: one bit per stage per coordinate channel. */
        for (j = 0; j < 4; j++)
            u->clip[i][j] = (clip_plane_mode >> (i * 4 + j)) & 1u;
        /* The bump-env matrix, or identity for a stage the title never
         * programmed: the shader always multiplies by it, and an all-zero
         * matrix would collapse the barycentric offsets a stage-6 sample
         * needs. Scale/offset only matter for BUMPENVMAP_LUMINANCE. */
        if (rc->bump_valid & (1u << i)) {
            memcpy(u->bump[i], rc->bump_mat[i], sizeof u->bump[i]);
            u->bump_so[i][0] = rc->bump_scale[i];
            u->bump_so[i][1] = rc->bump_offset[i];
        } else {
            u->bump[i][0] = u->bump[i][3] = 1.0f;
            u->bump_so[i][0] = 1.0f;
        }
    }
    /* FOG_COLOR is R in bits 0-7, the reverse of a D3DCOLOR. */
    nv2a_rc_unpack(fog_color, u->fog);
    r = u->fog[2];
    u->fog[2] = u->fog[0];
    u->fog[0] = r;
}

/* ---- The vertex stage --------------------------------------------------------- */

/* In front of every vertex shader. PRECISE: worked out as written, so that two
 * shaders, or a shader and the CPU, get the same bits. */
static const char *k_vs_head =
    "#version 330 core\n"
    "#extension GL_ARB_gpu_shader5 : enable\n"
    "#ifdef GL_ARB_gpu_shader5\n"
    "#define PRECISE precise\n"
    "#else\n"
    "#define PRECISE\n"
    "#endif\n";

/* After the draw block: a position on the surface, in GL's terms. One function
 * for all of them: the same position has to be the same depth to the last bit
 * whichever shader draws it, because the title draws decals and second passes
 * over surfaces with the depth test on equality or a unit or two of bias.
 *
 * [thug] No y flip: a target stores surface row 0 in GL row 0, so a render
 * target bound as a texture lines up with textures decoded from guest memory
 * (row 0 first), and only the present flips. uSurf is the surface's *logical*
 * size, so rendering at any internal resolution is just a bigger target and
 * viewport.
 *
 * [thug] Depth goes to NDC as 2z - 1, so window depth is the title's z itself:
 * the whole buffer's precision, the same units the clears use, and a
 * polygon-offset unit that is one of the title's (z alone used only half the
 * range and doubled the bias). */
static const char *k_ndc =
    "vec3 to_ndc(vec3 p) {\n"
    "    PRECISE vec3 r = vec3((p.xy - uOrigin) / uSurf * 2.0 - 1.0,\n"
    "                          clamp(p.z * uInvZ, 0.0, 1.0) * 2.0 - 1.0);\n"
    "    return r;\n"
    "}\n";

/* Vertices the executor transformed. */
static const char *k_vs =
    "layout(location=0) in vec4 aPos;\n"      /* x, y, z, 1/w */
    "layout(location=1) in uvec2 aCol;\n"     /* diffuse, specular */
    "layout(location=2) in vec4 aSt0;\n"      /* stage 0: s, t, q, - */
    "layout(location=3) in vec4 aSt1;\n"
    "layout(location=4) in vec4 aSt2;\n"
    "layout(location=5) in vec4 aSt3;\n"
    "layout(location=6) in float aFog;\n"     /* interpolated fog factor */
    /* [thug] Every attribute times 1/w, and 1/w itself: the fragment shader
     * divides them back (perspective-correct, as GL would with w). */
    "out vec4 pColor;\n"
    "out vec4 pSpec;\n"
    "out vec4 pSt0;\n"
    "out vec4 pSt1;\n"
    "out vec4 pSt2;\n"
    "out vec4 pSt3;\n"
    "out float pFog;\n"
    "out float pRhw;\n"
    "vec4 uncol(uint c) {\n"
    "    return vec4(float((c >> 16u) & 255u), float((c >> 8u) & 255u),\n"
    "                float(c & 255u), float((c >> 24u) & 255u)) / 255.0;\n"
    "}\n"
    "void main() {\n"
    "    float rhw = (aPos.w != 0.0) ? aPos.w : 1.0;\n"
    "    float w = 1.0 / rhw;\n"
    "    vec3 ndc = to_ndc(aPos.xyz);\n"
    /* [thug] The position goes out with w = 1, so that depth arrives exactly: the
     * NV2A's z is already in screen space, and carried as (2z - 1) * w it
     * came back from GL's divide by w and viewport transform a unit or two
     * off. Far away (THUG's distant buildings sit in the last 0.02% of the
     * range) that is as much as the depth bias the title gives its decals,
     * which then lost to the wall behind them in some frames and not others:
     * boarded windows and trim on the factory across New Jersey's river
     * flickered. The varyings keep their perspective correction by hand:
     * each is sent times 1/w, with 1/w, and divided back per fragment, which
     * is what GL's own perspective-correct interpolation computes.
     * THUG_GL_DEPTH_VIA_W=1 carries w in the position as before (A/B). */
    "    float k = 1.0;\n"
    "    if (uDepthViaW != 0) {\n"
    "        gl_Position = vec4(ndc * w, w);\n"
    "    } else {\n"
    "        gl_Position = vec4(ndc, 1.0);\n"
    "        k = rhw;\n"
    "    }\n"
    "    pColor = uncol(aCol.x) * k;\n"
    "    pSpec  = uncol(aCol.y) * k;\n"
    "    pSt0 = aSt0 * k; pSt1 = aSt1 * k; pSt2 = aSt2 * k; pSt3 = aSt3 * k;\n"
    "    pFog = aFog * k;\n"
    "    pRhw = k;\n"
    "}\n";

/* The title's own vertices, after nv2a_vs_glsl()'s text.
 *
 * A vertex in front of the near plane goes out divided by w, exactly
 * as k_vs sends it, so its depth is the title's to the bit; one behind it goes
 * out in clip space, x and y scaled back by w, and GL clips the triangle: to
 * w > 0, as any clip volume is, and to the near plane by gl_ClipDistance.
 *
 * A triangle may mix the two. A vertex's position, its varyings and its clip
 * distance all carry the same factor (1/w or 1), and a factor per vertex
 * changes nothing: the position is homogeneous, so the edges and where they
 * are cut stay put, and the fragment shader divides the varyings by pRhw,
 * which carries it too. That is what makes a geometry shader, which could
 * look at the whole triangle, unnecessary (NVIDIA takes three times as long to
 * compile a program with one, a third of it at the first draw).
 *
 * The colours go out in 8 bits a channel, as the executor packs them. */
static const char *k_raw_main =
    "out vec4 pColor;\n"
    "out vec4 pSpec;\n"
    "out vec4 pSt0;\n"
    "out vec4 pSt1;\n"
    "out vec4 pSt2;\n"
    "out vec4 pSt3;\n"
    "out float pFog;\n"
    "out float pRhw;\n"
    "void main() {\n"
    "    vec4 P, D0, D1, T0, T1, T2, T3;\n"
    "    float F, k = 1.0;\n"
    "    nv2a_vertex_stage(P, D0, D1, F, T0, T1, T2, T3);\n"
    "    vec3 ndc = to_ndc(P.xyz);\n"
    "    float front = P.z * P.w - uAa.z * P.w;\n"     /* of the near plane */
    "    if (P.w >= 1e-3 && front >= 0.0) {\n"
    "        k = nv_inv(P.w);\n"
    "        gl_Position = vec4(ndc, 1.0);\n"
    "    } else {\n"                /* and a NaN comes here, and draws nothing */
    "        gl_Position = vec4(ndc.xy * P.w, (P.z * uInvZ * 2.0 - 1.0) * P.w, P.w);\n"
    "    }\n"
    "    gl_ClipDistance[0] = front * k;\n"
    "    pColor = floor(D0 * 255.0 + 0.5) / 255.0 * k;\n"
    "    pSpec  = floor(D1 * 255.0 + 0.5) / 255.0 * k;\n"
    "    pSt0 = T0 * k; pSt1 = T1 * k; pSt2 = T2 * k; pSt3 = T3 * k;\n"
    "    pFog = F * k;\n"
    "    pRhw = k;\n"
    "}\n";

/* ---- The pixel stage -------------------------------------------------------- */

/* In front of both kinds of fragment shader. */
static const char *k_fs_common =
    "in vec4 pColor;\n"
    "in vec4 pSpec;\n"
    "in vec4 pSt0;\n"
    "in vec4 pSt1;\n"
    "in vec4 pSt2;\n"
    "in vec4 pSt3;\n"
    "in float pFog;\n"
    "in float pRhw;\n"
    "uniform sampler2D uTex;\n"        /* stage 0 */
    "uniform sampler2D uTex1;\n"
    "uniform sampler2D uTex2;\n"
    "uniform sampler2D uTex3;\n"
    "out vec4 frag;\n"
    /* xemu psh.c's sign3(): an unsigned channel read as a signed bump value. */
    "float sign3(float x) {\n"
    "    float v = x * 255.0;\n"
    "    return v >= 128.0 ? (v - 256.0) / 127.0 : v / 127.0;\n"
    "}\n"
    "vec2 rc_bump_dir(uint st, vec4 cin) {\n"
    "    vec2 d = vec2(sign3(cin.b), sign3(cin.g));\n"
    "    vec4 m = uRcBump[st];\n"
    "    return mat2(m.x, m.z, m.y, m.w) * d;\n"
    "}\n";

/* The general one: the combiner, and the alpha test that reads its result.
 * Register numbers, input mappings and the final combiner are
 * nv2a_combiner.h's. ps_glsl.c writes the same operations out for one setup:
 * keep the two in step. */
static const char *k_fs =
    /* [thug] The varyings, perspective-corrected (k_vs): set first in main. */
    "vec4 vColor;\n"
    "vec4 vSpec;\n"
    "vec4 vSt0;\n"
    "vec4 vSt1;\n"
    "vec4 vSt2;\n"
    "vec4 vSt3;\n"
    "float vFog;\n"
    /* PS_INPUTMAPPING (nv2a_combiner.c map_in). */
    "float rc_in(float x, uint byte) {\n"
    "    float p = max(x, 0.0);\n"
    "    switch ((byte >> 5) & 7u) {\n"
    "    case 0u: return p;\n"
    "    case 1u: return 1.0 - clamp(x, 0.0, 1.0);\n"
    "    case 2u: return 2.0 * p - 1.0;\n"
    "    case 3u: return -2.0 * p + 1.0;\n"
    "    case 4u: return p - 0.5;\n"
    "    case 5u: return -p + 0.5;\n"
    "    case 6u: return x;\n"
    "    default: return -x;\n"
    "    }\n"
    "}\n"
    "float rc_out(float x, uint m) {\n"
    "    if (m == 0x08u) return x - 0.5;\n"
    "    if (m == 0x10u) return x * 2.0;\n"
    "    if (m == 0x18u) return (x - 0.5) * 2.0;\n"
    "    if (m == 0x20u) return x * 4.0;\n"
    "    if (m == 0x30u) return x * 0.5;\n"
    "    return x;\n"
    "}\n"
    "vec3 rc_rgb(vec4 R[16], uint byte) {\n"
    "    vec4 r = R[byte & 0xFu];\n"
    "    vec3 s = ((byte & 0x10u) != 0u) ? r.aaa : r.rgb;\n"
    "    return vec3(rc_in(s.x, byte), rc_in(s.y, byte), rc_in(s.z, byte));\n"
    "}\n"
    "float rc_a(vec4 R[16], uint byte) {\n"
    "    vec4 r = R[byte & 0xFu];\n"
    "    return rc_in(((byte & 0x10u) != 0u) ? r.a : r.b, byte);\n"
    "}\n"
    /* One stage result, by its SHADER_STAGE_PROGRAM mode, and the same table
     * the CPU rasteriser's rc_stage_fetch() works from (nv2a_pb_exec.c):
     * 0 none, 1/2 a projected 2D sample, 3 a cubemap, 4 the coordinate
     * itself, 5 a clip plane, everything else the bump-env and dot-product
     * modes, which read zero until something depends on one.
     *
     * The clip-plane stage does not shade: it kills the pixel, which is why
     * this can discard from inside a function. A batch using one of these
     * modes used to be refused outright -- uRcOn stayed 0 and the whole
     * batch fell back to "diffuse times stage 0" -- and the title's player
     * model and bamboo are exactly such batches: they came out black, and
     * RECOMP_GL_FLAT showed every one of their triangles arriving and passing
     * every raster gate. Matching the CPU table here is what paints them. */
    "vec4 rc_stage(uint st, uint mode, vec4 c, sampler2D tx, vec4 cin) {\n"
    "    if (mode == 0u) return vec4(0.0, 0.0, 0.0, 1.0);\n"
    "    if (mode == 4u) return clamp(c, 0.0, 1.0);\n"
    "    if (mode == 5u) {\n"
    "        for (int j = 0; j < 4; j++) {\n"
    "            bool ge = uRcClip[st][j] != 0u;\n"
    "            if (ge ? c[j] >= 0.0 : c[j] < 0.0) discard;\n"
    "        }\n"
    "        return vec4(0.0);\n"
    "    }\n"
    /* [thug] The bump offset is in the coordinate's own units -- texels for
     * a linear texture -- so it is added before uTexScale normalises them,
     * as on the NV2A (and xemu's psh.c: texScale * (pT + dsdt)). Added after,
     * an offset of a few texels became several whole textures: THUG's water
     * and rain screen effects (a linear copy of the frame, refracted through
     * a ripple map) drew repeated strips of the screen. */
    "    if (mode == 6u) {\n"            /* BUMPENVMAP */
    "        float q = (c.w != 0.0) ? c.w : 1.0;\n"
    "        return texture(tx, (c.xy / q + rc_bump_dir(st, cin)) * uTexScale[st].xy);\n"
    "    }\n"
    "    if (mode == 7u) {\n"            /* BUMPENVMAP_LUMINANCE */
    "        float q = (c.w != 0.0) ? c.w : 1.0;\n"
    "        float lum = sign3(cin.r) * 0.5 + 0.5;\n"
    "        vec4 t = texture(tx, (c.xy / q + rc_bump_dir(st, cin)) * uTexScale[st].xy);\n"
    "        return t * (uRcBumpSO[st].x * lum + uRcBumpSO[st].y);\n"
    "    }\n"
    "    if (mode >= 8u) return vec4(0.0);\n"
    "    float q = (c.w != 0.0) ? c.w : 1.0;\n"
    "    return texture(tx, c.xy * uTexScale[st].xy / q);\n"
    "}\n"
    "vec4 rc_eval(vec4 t0, vec4 t1, vec4 t2, vec4 t3) {\n"
    "    vec4 R[16];\n"
    "    for (int i = 0; i < 16; i++) R[i] = vec4(0.0);\n"
    "    R[3] = vec4(uRcFog.rgb, vFog);\n"
    "    R[4] = vColor;\n"
    "    R[5] = vSpec;\n"
    "    R[8] = t0; R[9] = t1; R[10] = t2; R[11] = t3;\n"
    "    R[12] = vec4(0.0, 0.0, 0.0, ((uRcStPar & 0x1Fu) != 0u) ? t0.a : 1.0);\n"
    "    for (int s = 0; s < uRcStages; s++) {\n"
    "        uint fl = uRcOut[s].z, afl = uRcOut[s].w;\n"
    "        vec3 A, B, C, D, ab, cd, ms;\n"
    "        float aA, aB, aC, aD, aab, acd, ams;\n"
    "        bool mux = uRcMuxAlpha != 0 ? (R[12].a >= 0.5)\n"
        "                                   : ((int(R[12].a * 255.0) & 1) != 0);\n"
    "        R[1] = uRcC0[s];\n"
    "        R[2] = uRcC1[s];\n"
    "        A = rc_rgb(R, uRcCin[s].x); B = rc_rgb(R, uRcCin[s].y);\n"
    "        C = rc_rgb(R, uRcCin[s].z); D = rc_rgb(R, uRcCin[s].w);\n"
    "        aA = rc_a(R, uRcAin[s].x); aB = rc_a(R, uRcAin[s].y);\n"
    "        aC = rc_a(R, uRcAin[s].z); aD = rc_a(R, uRcAin[s].w);\n"
    "        for (int i = 0; i < 3; i++) {\n"
    "            float dab = dot(A, B), dcd = dot(C, D);\n"
    "            float pab = ((fl & 2u) != 0u) ? dab : A[i] * B[i];\n"
    "            float pcd = ((fl & 1u) != 0u) ? dcd : C[i] * D[i];\n"
    "            float sum = ((fl & 4u) != 0u) ? (mux ? pcd : pab) : pab + pcd;\n"
    "            ab[i] = clamp(rc_out(pab, fl & 0x38u), -1.0, 1.0);\n"
    "            cd[i] = clamp(rc_out(pcd, fl & 0x38u), -1.0, 1.0);\n"
    "            ms[i] = clamp(rc_out(sum, fl & 0x38u), -1.0, 1.0);\n"
    "        }\n"
    "        {\n"
    "            float pab = aA * aB, pcd = aC * aD;\n"
    "            float sum = ((afl & 4u) != 0u) ? (mux ? pcd : pab) : pab + pcd;\n"
    "            aab = clamp(rc_out(pab, afl & 0x38u), -1.0, 1.0);\n"
    "            acd = clamp(rc_out(pcd, afl & 0x38u), -1.0, 1.0);\n"
    "            ams = clamp(rc_out(sum, afl & 0x38u), -1.0, 1.0);\n"
    "        }\n"
    "        {\n"
    "            uint d = (uRcOut[s].x >> 4) & 0xFu;\n"
    "            if (d != 0u)\n"
    "                R[d] = vec4(ab, ((fl & 0x80u) != 0u) ? ab.z : R[d].a);\n"
    "            d = uRcOut[s].x & 0xFu;\n"
    "            if (d != 0u)\n"
    "                R[d] = vec4(cd, ((fl & 0x40u) != 0u) ? cd.z : R[d].a);\n"
    "            d = (uRcOut[s].x >> 8) & 0xFu;\n"
    "            if (d != 0u)\n"
    "                R[d] = vec4(ms, R[d].a);\n"
    "            d = (uRcOut[s].y >> 4) & 0xFu;\n"
    "            if (d != 0u) R[d].a = aab;\n"
    "            d = uRcOut[s].y & 0xFu;\n"
    "            if (d != 0u) R[d].a = acd;\n"
    "            d = (uRcOut[s].y >> 8) & 0xFu;\n"
    "            if (d != 0u) R[d].a = ams;\n"
    "        }\n"
    "        R[0] = vec4(0.0);\n"
    "    }\n"
    "    vec4 out4;\n"
    "    if (uRcFinal.x != 0u || uRcFinal.y != 0u) {\n"
    "        uint f1 = uRcFinal.y, fflags = f1 & 0xFFu;\n"
    "        R[1] = uRcFC0;\n"
    "        R[2] = uRcFC1;\n"
    "        for (int i = 0; i < 3; i++) {\n"
    "            float a = ((fflags & 0x40u) != 0u) ? 1.0 - R[5][i] : R[5][i];\n"
    "            float b = ((fflags & 0x20u) != 0u) ? 1.0 - R[12][i] : R[12][i];\n"
    "            R[14][i] = ((fflags & 0x80u) != 0u) ? clamp(a + b, 0.0, 1.0)\n"
    "                                               : a + b;\n"
    "        }\n"
    "        R[14].a = 0.0;\n"
    "        R[15] = vec4(rc_rgb(R, f1 >> 24) * rc_rgb(R, f1 >> 16), 0.0);\n"
    "        vec3 A = rc_rgb(R, uRcFinal.x >> 24);\n"
    "        vec3 B = rc_rgb(R, uRcFinal.x >> 16);\n"
    "        vec3 C = rc_rgb(R, uRcFinal.x >> 8);\n"
    "        vec3 D = rc_rgb(R, uRcFinal.x);\n"
    "        out4 = vec4(D + C * (1.0 - A) + B * A, rc_a(R, f1 >> 8));\n"
    "    } else {\n"
    "        out4 = R[12];\n"
    "    }\n"
    "    return clamp(out4, 0.0, 1.0);\n"
    "}\n"
    "void main() {\n"
    "    float iw = 1.0 / pRhw;\n"
    "    vColor = pColor * iw; vSpec = pSpec * iw;\n"
    "    vSt0 = pSt0 * iw; vSt1 = pSt1 * iw; vSt2 = pSt2 * iw; vSt3 = pSt3 * iw;\n"
    "    vFog = pFog * iw;\n"
    /* A shader that writes gl_SampleMask anywhere must write it on every
     * path, or the coverage is undefined (NVIDIA: nothing drawn). */
    "#ifdef HAVE_SAMPLE_MASK\n"
    "    gl_SampleMask[0] = -1;\n"
    "#endif\n"
    "    if (uFlat == 1) { frag = vec4(1.0, 0.0, 1.0, 1.0); return; }\n"
    "    vec4 c;\n"
    "    if (uRcOn == 1) {\n"
    "        vec4 t0 = rc_stage(0u, (uRcStPar >> 0) & 0x1Fu, vSt0, uTex,\n"
    "                          vec4(0.0));\n"
    "        vec4 t1 = rc_stage(1u, (uRcStPar >> 5) & 0x1Fu, vSt1, uTex1, t0);\n"
    "        vec4 t2 = rc_stage(2u, (uRcStPar >> 10) & 0x1Fu, vSt2, uTex2, t1);\n"
    "        vec4 t3 = rc_stage(3u, (uRcStPar >> 15) & 0x1Fu, vSt3, uTex3, t2);\n"
    "        c = rc_eval(t0, t1, t2, t3);\n"
    "    } else {\n"
    "        c = vColor;\n"
    "        if (uTextured == 1)\n"
    "            c *= texture(uTex, vSt0.xy * uTexScale[0].xy);\n"
    "    }\n"
    /* RECOMP_GL_ALPHA_ONE: the ground is invisible in normal rendering yet
     * survives FLAT's alpha test and NO_BLEND's, which is what a fragment
     * alpha of ~0 looks like under SRC_ALPHA blending: it blends away to the
     * backdrop. Forcing alpha to 1 here answers whether the combiner's alpha
     * output is the gate -- colours are untouched, so a correct scene barely
     * changes. */
    "    if (uAlphaOne == 1) c.a = 1.0;\n"
    "    if (uAlphaTest == 1) {\n"
    "        float a = c.a;\n"
    "        int f = uAlphaFunc;\n"
    /* [thug] Alpha-tested edges under multisampling: the test's cut, put
     * where it falls inside the pixel. (a - ref) over alpha's change across
     * one pixel is how far the threshold is from this pixel's centre, so the
     * covered fraction is that plus a half; the colour keeps its alpha. A
     * hard cutout (fence, foliage, hair) then gets the same smooth edge as a
     * polygon's, and keeps its shape. GREATER and GEQUAL only: the tests
     * that keep the opaque side. */
    "#ifdef HAVE_SAMPLE_MASK\n"
    "        float w = fwidth(a);\n"   /* alpha flat across the pixel: no edge */
    "        if (uA2C > 1 && (f == 0x204 || f == 0x206) && w > 1.0 / 1024.0) {\n"
    "            float cov = clamp((a - uAlphaRef) / w + 0.5, 0.0, 1.0);\n"
    "            int n = int(cov * float(uA2C) + 0.5);\n"
    "            if (n <= 0) discard;\n"
    "            gl_SampleMask[0] = (1 << n) - 1;\n"
    "            frag = c;\n"
    "            return;\n"
    "        }\n"
    "#endif\n"
    "        bool pass = (f == 0x200) ? false :\n"
    "                    (f == 0x201) ? a <  uAlphaRef :\n"
    "                    (f == 0x202) ? a == uAlphaRef :\n"
    "                    (f == 0x203) ? a <= uAlphaRef :\n"
    "                    (f == 0x204) ? a >  uAlphaRef :\n"
    "                    (f == 0x205) ? a != uAlphaRef :\n"
    "                    (f == 0x206) ? a >= uAlphaRef : true;\n"
    "        if (!pass) discard;\n"
    "    }\n"
    "    frag = c;\n"
    "}\n";

/* ---- Compiling -------------------------------------------------------------- */

GLuint pb_compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;

    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "[PBGL] shader compile failed: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}


/* A shader object from `n` pieces, compiled but not asked about: the answer
 * may take the driver a while, and program_finish() looks at the program. */
static GLuint shader_start(GLenum type, const char *const *src, GLsizei n)
{
    GLuint s = glCreateShader(type);

    glShaderSource(s, n, src, NULL);
    glCompileShader(s);
    return s;
}

/* ---- Linking ---------------------------------------------------------------- */

/* What the driver links: a whole program, or one stage of one. With
 * GL_ARB_separate_shader_objects a stage is linked by itself, and a pipeline
 * object, which costs next to nothing, joins two of them. One heavy view of
 * the title's has some 40 vertex stages and 75 pixel stages in 140 pairs. */
typedef struct {
    GLuint   vs, fs;                  /* the shaders in it, 0: none of the kind */
    GLuint   prog;
    unsigned want;                    /* this frame's requests (pb_program) */
    int      state;
} Link;

enum { L_NEW, L_WANTED, L_LINKING, L_READY, L_FAILED };

/* The extension (GL 4.1) is not among what vendor/glad loads. All of these are
 * called where the context is, never through gl_thread.c's list. */
#define PROGRAM_SEPARABLE 0x8258
#define STAGE_VERTEX      1u
#define STAGE_FRAGMENT    2u
static void (GLAD_API_PTR *s_program_parameter)(GLuint, GLenum, GLint);
static void (GLAD_API_PTR *s_gen_pipelines)(GLsizei, GLuint *);
static void (GLAD_API_PTR *s_use_stages)(GLuint, GLbitfield, GLuint);
static void (GLAD_API_PTR *s_bind_pipeline)(GLuint);
static int s_separate;                /* it is there and wanted: stages are linked */

static GLuint link_start(GLuint vs, GLuint fs)
{
    GLuint p = glCreateProgram();

    if (!vs || !fs)
        s_program_parameter(p, PROGRAM_SEPARABLE, GL_TRUE);
    if (vs)
        glAttachShader(p, vs);
    if (fs)
        glAttachShader(p, fs);
    glLinkProgram(p);
    return p;
}

static GLuint s_in_use;

static void bind_pipeline(void *pipe) { s_bind_pipeline((GLuint)(uintptr_t)pipe); }

void pb_use(GLuint prog)
{
    if (prog == s_in_use)
        return;
    if (!s_separate) {
        glUseProgram(prog);
    } else {
        if (!s_in_use)
            glUseProgram(0);          /* a program in use goes before a pipeline */
        glt_post(bind_pipeline, (void *)(uintptr_t)prog);
    }
    s_in_use = prog;
}

void pb_use_lost(void) { s_in_use = 0; }

/* A linked program's fixed settings: which buffer each block reads and which
 * unit each stage samples. 0 if it did not link. */
static int link_finish(GLuint p)
{
    static const char *const block[UB_COUNT] = { "Nv2aXf", "PbDraw", "PbRc" };
    static const char *const tex[4] = { "uTex", "uTex1", "uTex2", "uTex3" };
    GLint ok = 0;
    int i;

    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        fprintf(stderr, "[PBGL] program link failed: %s\n", log);
        return 0;
    }
    for (i = 0; i < UB_COUNT; i++) {
        GLuint at = glGetUniformBlockIndex(p, block[i]);
        if (at != GL_INVALID_INDEX)
            glUniformBlockBinding(p, at, (GLuint)i);
    }
    glUseProgram(p);
    for (i = 0; i < 4; i++)
        glUniform1i(glGetUniformLocation(p, tex[i]), i);
    pb_use_lost();
    return 1;
}

static const char *const k_version = "#version 330 core\n";
/* In a vertex shader linked by itself, after k_vs_head. */
static const char *const k_per_vertex =
    "#extension GL_ARB_separate_shader_objects : require\n"
    "out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[1]; };\n";
/* [thug] With GL_ARB_sample_shading the fragment shader writes its own
 * coverage (gl_SampleMask) for alpha-tested draws under multisampling. */
static const char *const k_mask = "#extension GL_ARB_sample_shading : require\n"
                                  "#define HAVE_SAMPLE_MASK 1\n";

static GLuint fragment_shader(void)
{
    GLuint fs = 0;
    int m;

    g_pb_sample_mask = GLAD_GL_ARB_sample_shading && !getenv("THUG_GL_NO_A2C");
    for (m = g_pb_sample_mask; m >= 0 && !fs; m--) {
        const char *src[6] = { k_version, m ? k_mask : "", k_draw_block, k_rc_block,
                               k_fs_common, k_fs };
        GLint ok = 0;
        fs = shader_start(GL_FRAGMENT_SHADER, src, 6);
        glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048] = "";
            glGetShaderInfoLog(fs, sizeof log, NULL, log);
            fprintf(stderr, "[PBGL] fragment shader: %s\n", log);
            glDeleteShader(fs);
            fs = 0;
            if (m) {
                fprintf(stderr, "[PBGL] alpha-tested edges will not be smoothed\n");
                g_pb_sample_mask = 0;
            }
        }
    }
    return fs;
}

/* ---- The programs ------------------------------------------------------------ */

#define MAX_STAGES   2048             /* a title that makes them without end */
#define MAX_PROGRAMS 6000u
#define PROGRAM_SLOTS 16384u          /* a power of two, over twice that */
#define BUCKETS      256u
#define SPARES       64u

typedef struct {                      /* a vertex stage of the title's */
    int       next;                   /* in the same bucket, 0: none */
    uint64_t  hash;
    Link      link;                   /* its shader is 0 if there is no making one */
    Nv2aVsKey key;
} VertexStage;

typedef struct {                      /* a pixel setup */
    int       next;
    uint64_t  hash;
    Link      link;                   /* 0: its text did not fit */
    PsKey     key;
} PixelSetup;

typedef struct {                      /* one of each */
    uint32_t key;                     /* vertex handle << 16 | pixel handle, 0: free */
    GLuint   prog;                    /* what pb_use takes, 0: not there yet */
    Link     link;                    /* the pair's own, */
    GLuint   stage[2];                /* or, separate, the two programs joined */
} Program;

/* Handles index these. Vertex 1 is the plain stage, pixel 0 the general shader. */
static VertexStage *s_vertex[MAX_STAGES];
static PixelSetup  *s_pixel[MAX_STAGES];
static Link     s_plain, s_general;
static int      s_vertices = 2, s_pixels = 1;
static int      s_vbucket[BUCKETS], s_pbucket[BUCKETS];
static Program  s_program[PROGRAM_SLOTS];
static unsigned s_programs;
static Link    *s_queue[MAX_PROGRAMS];/* those neither ready nor failed */
static unsigned s_queued, s_ready, s_failed;
static GLuint   s_spare[SPARES];      /* pipeline names to give out */
static unsigned s_spares;

static int s_parallel;                /* the driver says when a link is done */
static int s_sync;                    /* THUG_GL_SYNC_PROGRAMS=1: made when met */
static int s_special = 1;             /* THUG_GL_SPECIALIZE=0: the general one only */

#define COMPLETION_STATUS 0x91B1      /* GL_KHR/ARB_parallel_shader_compile */

static int has_extension(const char *name)
{
    GLint i, n = 0;

    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (i = 0; i < n; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strcmp(e, name) == 0)
            return 1;
    }
    return 0;
}

int pb_vertex(const Nv2aVsKey *vs, uint64_t h)
{
    int *b = &s_vbucket[(h ^ (h >> 32)) % BUCKETS], i;
    static char text[65536];
    const char *src[6] = { k_vs_head, s_separate ? k_per_vertex : "", k_draw_block,
                           k_ndc, text, k_raw_main };
    VertexStage *v;

    for (i = *b; i; i = s_vertex[i]->next)
        if (s_vertex[i]->hash == h && nv2a_vs_key_equal(&s_vertex[i]->key, vs))
            return s_vertex[i]->link.vs ? i : 0;
    if (s_vertices >= MAX_STAGES || !(v = (VertexStage *)calloc(1, sizeof *v)))
        return 0;
    v->hash = h;
    memcpy(&v->key, vs, sizeof v->key);
    v->next = *b;
    s_vertex[*b = s_vertices] = v;
    if (nv2a_vs_glsl(vs, text, sizeof text))
        v->link.vs = shader_start(GL_VERTEX_SHADER, src, 6);
    s_vertices++;
    return v->link.vs ? s_vertices - 1 : 0;
}

int pb_pixel(const PsKey *k)
{
    static int last;                  /* neighbouring batches differ in colours */
    uint64_t h;
    int *b, i;
    static char text[32768];
    const char *src[6] = { k_version, k->a2c > 1 ? k_mask : "", k_draw_block, k_rc_block,
                           k_fs_common, text };
    PixelSetup *p;

    if (!s_special)
        return 0;
    if (last && memcmp(&s_pixel[last]->key, k, sizeof *k) == 0)
        return s_pixel[last]->link.fs ? last : 0;
    h = ps_key_hash(k);
    b = &s_pbucket[(h ^ (h >> 32)) % BUCKETS];
    for (i = *b; i; i = s_pixel[i]->next)
        if (s_pixel[i]->hash == h && memcmp(&s_pixel[i]->key, k, sizeof *k) == 0) {
            last = i;
            return s_pixel[i]->link.fs ? i : 0;
        }
    if (s_pixels >= MAX_STAGES || !(p = (PixelSetup *)calloc(1, sizeof *p)))
        return 0;
    p->hash = h;
    p->key = *k;
    p->next = *b;
    s_pixel[*b = s_pixels] = p;
    if (ps_glsl(k, text, sizeof text))
        p->link.fs = shader_start(GL_FRAGMENT_SHADER, src, 6);
    last = s_pixels++;
    return p->link.fs ? last : 0;
}

static Program *program_slot(uint32_t key)
{
    uint32_t i = (key * 2654435761u) >> 18;

    while (s_program[i].key && s_program[i].key != key)
        i = (i + 1) & (PROGRAM_SLOTS - 1);
    return &s_program[i];
}

/* Ask the driver for it. It may do the work here and now. */
static void link_begin(Link *l)
{
    l->prog = link_start(l->vs, l->fs);
    l->state = L_LINKING;
}

static void link_end(Link *l)
{
    if (link_finish(l->prog)) {
        l->state = L_READY;
        s_ready++;
    } else {
        glDeleteProgram(l->prog);
        l->prog = 0;
        l->state = L_FAILED;
        s_failed++;
    }
}

/* Whether a link that was begun can be finished without waiting for it. */
static int link_done(const Link *l)
{
    GLint done = 1;

    if (s_parallel)
        glGetProgramiv(l->prog, COMPLETION_STATUS, &done);
    return done;
}

static void link_now(void *l)
{
    link_begin((Link *)l);
    link_end((Link *)l);
}

/* Whether it is there. If not, `want` puts it in the queue and adds up. */
static int link_ready(Link *l, unsigned want)
{
    if (l->state == L_READY)
        return 1;
    if (l->state == L_NEW && want && s_queued < MAX_PROGRAMS) {
        l->state = L_WANTED;
        if (s_sync)
            glt_run(link_now, l);
        else
            s_queue[s_queued++] = l;
    }
    l->want += want;
    return l->state == L_READY;
}

static void spares_fill(void *unused)
{
    (void)unused;
    if (s_separate && s_spares < SPARES) {
        s_gen_pipelines((GLsizei)(SPARES - s_spares), s_spare + s_spares);
        s_spares = SPARES;
    }
}

static void join(void *program)
{
    const Program *p = (const Program *)program;

    s_use_stages(p->prog, STAGE_VERTEX, p->stage[0]);
    s_use_stages(p->prog, STAGE_FRAGMENT, p->stage[1]);
}

GLuint pb_program(int vertex, int pixel, unsigned want)
{
    uint32_t key = (uint32_t)vertex << 16 | (uint32_t)pixel;
    Program *p = program_slot(key);

    if (p->prog)
        return p->prog;
    if (!p->key && s_programs < MAX_PROGRAMS) {
        s_programs++;
        p->key = key;
    }
    if (p->key) {
        Link *v = vertex == PB_VERTEX_PLAIN ? &s_plain : &s_vertex[vertex]->link;
        Link *f = pixel ? &s_pixel[pixel]->link : &s_general;
        if (s_separate) {
            /* Without waiting for the GL thread, which may be at a link. */
            if (link_ready(v, want) & link_ready(f, want)) {
                if (!s_spares)
                    glt_run(spares_fill, NULL);
                p->stage[0] = v->prog;
                p->stage[1] = f->prog;
                p->prog = s_spare[--s_spares];
                glt_post(join, p);
            }
        } else if (pixel || vertex == PB_VERTEX_PLAIN || (s_sync && !s_special)) {
            if (p->link.state == L_NEW) {   /* later the GL thread may be at it */
                p->link.vs = v->vs;
                p->link.fs = f->fs;
            }
            if (link_ready(&p->link, want))
                p->prog = p->link.prog;
        }                             /* the general one takes a quarter of a
                                       * second to link with another vertex stage:
                                       * only when asked for by name */
        if (p->prog)
            return p->prog;
    }
    /* Until then the general fragment shader, where there is one. */
    return pixel && (s_separate || vertex == PB_VERTEX_PLAIN) ? pb_program(vertex, 0, 0) : 0;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec * 1e-6;
}

/* The one pb_programs_link() makes, and what came of it. */
static struct { Link *link; GLuint prog; double ms; } s_ahead;

void pb_programs_link(void *unused)
{
    double t0 = now_ms();
    GLint ok;

    (void)unused;
    s_ahead.prog = link_start(s_ahead.link->vs, s_ahead.link->fs);
    glGetProgramiv(s_ahead.prog, GL_LINK_STATUS, &ok);   /* the work happens here */
    s_ahead.ms = now_ms() - t0;
}

/* Which to make first: what this frame's batches asked for. Of separate
 * stages the vertex stages: while one is missing the CPU does its work, while
 * the general fragment shader stands in for any pixel stage. */
static int before(const Link *a, const Link *b)
{
    if (!a->want != !b->want)
        return a->want != 0;
    if (s_separate && !a->vs != !b->vs)
        return a->vs != 0;
    return a->want > b->want;
}

int pb_programs_work(double idle_ms)
{
    static double cost[2] = { 2.0, 2.0 };   /* of one, lately: with a vertex
                                             * stage, and without */
    static int put_off;
    double t0, spent = 0.0, allowed = idle_ms > 4.0 ? idle_ms : 4.0, t, *c;
    unsigned i, n;

    spares_fill(NULL);
    if (!s_queued)
        return 0;
    if (s_ahead.link) {
        s_ahead.link->prog = s_ahead.prog;
        c = &cost[!s_ahead.link->vs];
        *c += (s_ahead.ms - *c) * 0.3;
        s_ahead.link = NULL;
    }
    t0 = now_ms();
    for (i = 0; i < s_queued;) {      /* those the driver has finished */
        Link *l = s_queue[i];
        if (l->state == L_LINKING && link_done(l)) {
            link_end(l);
            s_queue[i] = s_queue[--s_queued];
        } else {
            i++;
        }
    }
    for (n = 0;; n++) {
        Link *best = NULL;
        unsigned at = 0;
        for (i = 0; i < s_queued; i++)
            if (s_queue[i]->state == L_WANTED && (!best || before(s_queue[i], best)))
                best = s_queue[at = i];
        if (!best)
            break;
        c = &cost[!best->vs];
        /* As many as fit. What no batch asked for in this frame can wait for
         * one with time to spare. */
        if ((n && spent + *c > allowed) || (!best->want && *c > idle_ms))
            break;
        /* If not even one fits, one all the same, next to the coming frame, or
         * a slow frame would stay slow. A frame that keeps to its cap can make
         * up for a few milliseconds of that; for more, wait for a frame with
         * more to spare, but not for ever. */
        if (*c > allowed) {
            if (idle_ms > 0.0 && *c > idle_ms + 4.0 && ++put_off < 3)
                break;
            put_off = 0;
            s_ahead.link = best;
            best->state = L_LINKING;
            break;
        }
        link_begin(best);
        if (link_done(best)) {
            link_end(best);
            s_queue[at] = s_queue[--s_queued];
        }
        t = now_ms() - t0;
        *c += (t - spent - *c) * 0.3;
        spent = t;
    }
    for (i = 0; i < s_queued; i++)
        s_queue[i]->want = 0;
    return s_ahead.link != NULL;
}

void pb_programs_count(unsigned *ready, unsigned *pending, unsigned *failed)
{
    *ready = s_ready;
    *pending = s_queued;
    *failed = s_failed;
}

static int separate_stages(void)
{
    const char *e = getenv("THUG_GL_SEPARATE");

    if ((e && *e == '0') || !has_extension("GL_ARB_separate_shader_objects"))
        return 0;
    *(void **)&s_program_parameter = SDL_GL_GetProcAddress("glProgramParameteri");
    *(void **)&s_gen_pipelines = SDL_GL_GetProcAddress("glGenProgramPipelines");
    *(void **)&s_use_stages = SDL_GL_GetProcAddress("glUseProgramStages");
    *(void **)&s_bind_pipeline = SDL_GL_GetProcAddress("glBindProgramPipeline");
    return s_program_parameter && s_gen_pipelines && s_use_stages && s_bind_pipeline;
}

int pb_programs_init(void)
{
    const char *vsrc[5] = { k_vs_head, "", k_draw_block, k_ndc, k_vs };
    const char *e = getenv("THUG_GL_SPECIALIZE");

    s_special = !(e && *e == '0');
    s_general.fs = fragment_shader();
    if (!s_general.fs)
        return 0;
    s_separate = separate_stages();
    if (s_separate)
        vsrc[1] = k_per_vertex;
    s_plain.vs = shader_start(GL_VERTEX_SHADER, vsrc, 5);
    s_sync = 1;                       /* the first one here and now */
    while (!pb_program(PB_VERTEX_PLAIN, 0, 1)) {
        if (!s_separate)
            return 0;
        fprintf(stderr, "[PBGL] no separate shader stages with this driver\n");
        s_separate = 0;
        vsrc[1] = "";                 /* which may be what it objected to */
        s_plain.vs = shader_start(GL_VERTEX_SHADER, vsrc, 5);
    }
    e = getenv("THUG_GL_SYNC_PROGRAMS");
    s_sync = e && *e && *e != '0';
    s_parallel = has_extension("GL_KHR_parallel_shader_compile")
              || has_extension("GL_ARB_parallel_shader_compile");
    if (!s_special)
        fprintf(stderr, "[PBGL] every pixel setup runs the general fragment shader"
                " (THUG_GL_SPECIALIZE=0)\n");
    return 1;
}
