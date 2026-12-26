/**
 * The NV2A's vertex stage as GLSL: the title's vertex program, or the
 * fixed-function unit in one configuration, as a function a back end's vertex
 * shader calls.
 *
 * The executor transforms every vertex itself (nv2a_vsh_interp.c and the
 * ffp_* functions of nv2a_pb_exec.c), which is most of a busy frame's CPU
 * time. A back end that draws on a GPU can take a batch before that
 * (Nv2aBackend.draw_raw, nv2a_backend.h) and run the same arithmetic there.
 * The generated code follows the interpreter operation by operation, in the
 * same order, and where GL_ARB_gpu_shader5 gives it a fused multiply-add it
 * divides as exactly as the CPU does: positions, colours and coordinates then
 * agree to the last bit, but for what goes through a square root, a power or
 * an exponential. That matters where a title draws the same surface twice, or a
 * decal over it, and one of the two is transformed here and the other there.
 * tests/nv2a_vs_glsl holds the two to it.
 *
 * What nv2a_vs_glsl() writes, for a "#version 330 core" shader:
 *
 *   layout(location = N) in vec4 nvA<N>;      one per attribute in `arrays`
 *                                             (int for one in `packed`)
 *   layout(std140) uniform Nv2aXf {
 *       vec4 uAa;                             x, y: the surface's AA factors;
 *                                             z: the near plane's depth
 *       vec4 uFog;                            Nv2aVsHead.fog
 *       vec4 c[constants];                    the constant file, or NV2A_FFP_C_*
 *       vec4 uCur[16];                        only when `current` is not 0
 *   };
 *   void nv2a_vertex_stage(out vec4 P, out vec4 D0, out vec4 D1, out float F,
 *                          out vec4 T0, out vec4 T1, out vec4 T2, out vec4 T3);
 *
 * P is x, y, z in surface pixels and depth units, divided by w as the title's
 * epilogue leaves them, and the clip-space w; D0 and D1 are clamped to 0..1;
 * F is the fog factor; T0-T3 the stages' coordinates. PRECISE must be defined
 * before it: `precise` where GL_ARB_gpu_shader5 (or GLSL 4.00) allows it, else
 * nothing. It keeps the compiler from fusing or reordering what the position
 * is computed from, so passes that repeat a position get the same depth.
 */
#ifndef NV2A_VS_GLSL_H
#define NV2A_VS_GLSL_H

#include <stddef.h>
#include <stdint.h>

#define NV2A_VS_MAX_CODE 136
#define NV2A_VS_NO_SLOT  0xFFu

/* Where the fixed-function unit's state sits in c[] (vec4s). */
enum {
    NV2A_FFP_C_COMPOSITE = 0,    /* 4: the composite matrix, a row each */
    NV2A_FFP_C_OFFSET    = 4,    /* the viewport offset */
    NV2A_FFP_C_MODELVIEW = 5,    /* 4 */
    NV2A_FFP_C_AMBIENT   = 9,    /* scene ambient colour; w material alpha */
    NV2A_FFP_C_EMISSION  = 10,   /* material emission */
    NV2A_FFP_C_LIGHT     = 11,   /* 8 x 4: ambient, diffuse, direction (or
                                  * position), attenuation 0-2 with w range */
    NV2A_FFP_C_PLANE     = 43,   /* 16: texgen planes, stage by component */
    NV2A_FFP_C_TEXMAT    = 59,   /* 16: texture matrices, a row each */
    NV2A_FFP_C_COUNT     = 75
};

/* One vertex shader's identity. Zero the whole struct before filling it (it
 * is hashed and compared as bytes, code[] up to `count`). */
typedef struct {
    uint16_t arrays;             /* attributes a vertex array feeds */
    uint16_t packed;             /* of those: 11:11:10 normals, given as an int */
    uint16_t snorm16;            /* of those: shorts given as integers, to be
                                  * divided by 32767 ... */
    uint16_t snorm16_w;          /* ... and the ones among them with 4 components */
    uint16_t current;            /* attributes read from their current value */
    uint16_t constants;          /* vec4s of c[]; nv2a_vs_key_finish sets it */
    uint8_t  program;            /* 1: code[]; 0: the fields below */

    /* Fixed function. Slots are attribute numbers, NV2A_VS_NO_SLOT for none. */
    uint8_t  color_slot;         /* diffuse; none: white */
    uint8_t  tex_slot[4];        /* coordinates; none: 0, 0, 0, 1 */
    uint8_t  lit;                /* lighting on, and attribute 2 has an array */
    uint8_t  color_material;     /* SET_COLOR_MATERIAL bits 0-5 */
    uint16_t light_mask;         /* SET_LIGHT_ENABLE_MASK: 2 bits a light */
    uint8_t  texmat;             /* SET_TEXTURE_MATRIX_ENABLE, a bit a stage */
    uint8_t  normal;             /* attribute 2 has an array */
    uint8_t  texgen[4][4];       /* NV2A_TEXGEN_*, stage by component */

    uint16_t count;              /* instructions in code[], FINAL included */
    uint32_t code[NV2A_VS_MAX_CODE][4];
} Nv2aVsKey;

enum { NV2A_TEXGEN_NONE, NV2A_TEXGEN_EYE, NV2A_TEXGEN_OBJECT, NV2A_TEXGEN_SPHERE,
       NV2A_TEXGEN_NORMAL, NV2A_TEXGEN_REFLECTION };

/* The uniform block's head, before c[]. */
typedef struct {
    float aa[4];                 /* x, y, the near plane's depth, unused */
    float fog[4];                /* kind (0 none, 1 exp, 2 exp2, 3 linear),
                                  * the two fog parameters, 1 to take |f| */
} Nv2aVsHead;

/* Attributes a program reads, by the sources its operations use; and, through
 * the pointers that are not NULL, whether it reads c[] relative to a0, the
 * highest constant it names, and whether it writes c[]. `count` instructions. */
uint16_t nv2a_vs_program_inputs(const uint32_t (*code)[4], uint32_t count,
                                int *relative, uint32_t *top_constant,
                                int *writes_constants);

/* The last step of filling a key: `constants` from what the shader reads. */
void nv2a_vs_key_finish(Nv2aVsKey *k);

/* 64 bits over what the key says; and whether two keys say the same. */
uint64_t nv2a_vs_key_hash(const Nv2aVsKey *k);
int nv2a_vs_key_equal(const Nv2aVsKey *a, const Nv2aVsKey *b);

/* The GLSL described above into out[cap]. Returns its length, or 0 if it does
 * not fit or the program cannot be expressed (it writes c[], or has no FINAL
 * instruction). 64 KB is enough for any program. */
size_t nv2a_vs_glsl(const Nv2aVsKey *k, char *out, size_t cap);

#endif /* NV2A_VS_GLSL_H */
