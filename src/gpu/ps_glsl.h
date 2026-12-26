/**
 * Fragment shaders for one pixel-stage setup each.
 *
 * gl_programs.c has one fragment shader that can run any setup: it interprets
 * the register-combiner words for every pixel, loops, branches and all, which
 * is most of the GPU's work in a level (at 4K, 13 ms of a 17 ms frame on an
 * RTX 4080). A setup's words do not change while a batch draws, though, and a
 * level uses a few dozen of them, so each gets a shader with the words already
 * worked in: nothing left but the arithmetic the title asked for. An opaque
 * setup's shader also neither discards nor writes coverage, which lets the GPU
 * reject hidden pixels before shading them.
 *
 * The picture is the same: both do the same operations in the same order
 * (tests/ps_glsl_test.c compares them, and the toolkit's CPU combiner, over
 * random setups). Colours, matrices and other values stay uniforms, so a
 * fading light does not make a new shader.
 *
 * The encoding is nv2a_combiner.h's. No GL here.
 */
#ifndef THUG_PS_GLSL_H
#define THUG_PS_GLSL_H

#include <stddef.h>
#include <stdint.h>

#include "nv2a_combiner.h"

/* What the code depends on, and nothing else: words the setup does not use are
 * 0, so two setups that need the same shader have the same key. */
typedef struct {
    uint32_t color_icw[8], alpha_icw[8];
    uint32_t color_ocw[8], alpha_ocw[8];
    uint32_t final0, final1;
    uint32_t stage_program;           /* texture stage modes, 5 bits each */
    uint32_t clip_modes;              /* SET_CLIP_PLANE_MODE, of mode 5 stages */
    uint16_t alpha_func;              /* 0x200..0x207; 0: no alpha test */
    uint8_t  a2c;                     /* samples when the test sets coverage, or 0 */
    uint8_t  combine;                 /* 0: vertex colour, times stage 0's texel */
    uint8_t  textured;                /* ... if it has one */
    uint8_t  stages;                  /* general combiner stages */
    uint8_t  mux_alpha;               /* the mux tests r0.a >= 0.5, not its low bit */
    uint8_t  pad;
} PsKey;

/* rc NULL: no combiner. alpha_func 0: no test. */
void ps_key(PsKey *k, const Nv2aCombiner *rc, uint32_t clip_plane_mode,
            int textured, uint32_t alpha_func, int a2c);
uint64_t ps_key_hash(const PsKey *k);

/* The shader's text after gl_programs.c's declarations (the uniform blocks,
 * varyings, samplers, `frag` and the texture stage helpers): main(). Returns
 * its length, or 0 if it does not fit. */
size_t ps_glsl(const PsKey *k, char *out, size_t cap);

#endif
