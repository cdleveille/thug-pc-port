/**
 * The renderer's GL programs: their GLSL, the uniform blocks they read, and
 * the variants compiled while the game runs.
 *
 * Every program draws the same way: a vertex stage that hands the fragment
 * shader the combiners' inputs, and a fragment shader that runs the register
 * combiners and the alpha test. The vertex stage is one of
 *
 *   - the plain one, for vertices the executor already transformed (GlVert in
 *     nv2a_pb_gl.c);
 *   - the title's own vertex program, or the fixed-function unit in one
 *     configuration, as GLSL (nv2a_vs_glsl.h), for the vertices as the title
 *     stored them. It writes gl_ClipDistance[0], the near plane, and wants
 *     GL_CLIP_DISTANCE0 and GL_DEPTH_CLAMP enabled.
 *
 * The fragment shader is the general one, which can run any setup, or one
 * made for the setup at hand (ps_glsl.h), which draws the same pixels about
 * four times faster.
 *
 * Only the plain vertex stage with the general fragment shader exists from the
 * start: it can draw everything. The others are made as they are met, and
 * until one is there the batch is drawn another way: with the general fragment
 * shader for a pixel setup's, by the CPU for a vertex stage's. A new shader
 * changes how fast a frame draws, not what it shows.
 *
 * The two stages are linked apart and joined in a pipeline object
 * (GL_ARB_separate_shader_objects), so that each is made once, not once per
 * combination: the heaviest view has 136 combinations of 39 vertex stages and
 * 74 pixel setups. Without the extension, or with THUG_GL_SEPARATE=0, every
 * pair is a linked program.
 *
 * A driver may do the work on the calling thread (NVIDIA's holds up every GL
 * call in the process meanwhile: 15 ms a vertex stage, 9 a pixel stage and 22
 * a linked pair the first time, 0.3 ms once its disk cache has it). So they
 * wait in a queue, and pb_programs_work() takes the most wanted from it at the
 * end of each frame, a few milliseconds' worth, or as many as fit before the
 * frame cap's deadline. If not even one fits, one is linked on the GL thread
 * while the executor's goes on: under a frame cap it takes the idle time and
 * runs a little into the next frame, which does not need GL until later.
 *
 * All on the executor's thread, except pb_programs_init, which runs on the
 * main thread before it exists, pb_programs_work, which runs in the flip, on
 * the GL thread while the executor's waits, and pb_programs_link
 * (gl_thread.h).
 */
#ifndef THUG_GL_PROGRAMS_H
#define THUG_GL_PROGRAMS_H

#include <stdint.h>
#include <glad/gl.h>

#include "nv2a_vs_glsl.h"
#include "ps_glsl.h"

/* Uniform buffer binding points. UB_XF holds Nv2aVsHead and the vertex
 * stage's constants (nv2a_vs_glsl.h); the other two are the structs below,
 * std140 images of the blocks in gl_programs.c. */
enum { UB_XF, UB_DRAW, UB_RC, UB_COUNT };

typedef struct {
    float   surf[2], origin[2];       /* the target's logical size; the XDK's offset */
    float   inv_z, alpha_ref, pad[2];
    int32_t alpha_test, alpha_func, a2c, alpha_one;
    int32_t textured, rc_on, flat, depth_via_w;
    float   tex_scale[4][4];          /* per stage, x and y */
} UbDraw;

typedef struct {
    uint32_t head[4];                 /* stages, mux on r0.a's top bit, stage programs */
    uint32_t final[4];                /* final0, final1 */
    uint32_t cin[8][4], ain[8][4];    /* the ICWs' bytes, A first */
    uint32_t out[8][4];               /* colour and alpha OCW, their flag halves */
    uint32_t clip[4][4];
    float    c0[8][4], c1[8][4], fc0[4], fc1[4], fog[4];
    float    bump[4][4], bump_so[4][4];
} UbRc;

/* The combiner setup as the block above has it. clip_plane_mode is
 * SET_CLIP_PLANE_MODE, fog_color SET_COMBINER_FOG_COLOR's register. */
void pb_rc_block(UbRc *u, const Nv2aCombiner *rc, uint32_t clip_plane_mode,
                 uint32_t fog_color);

/* Whether fragment shaders write their own coverage for alpha-tested draws
 * under multisampling (GL_ARB_sample_shading's gl_SampleMask). */
extern int g_pb_sample_mask;

/* A GL context must be current. 0 on failure, reported. */
int pb_programs_init(void);

/* A vertex stage of the title's: a handle for pb_program, or 0 if there is no
 * making one. vs_hash is nv2a_vs_key_hash(vs). The key is copied. */
#define PB_VERTEX_PLAIN 1
int pb_vertex(const Nv2aVsKey *vs, uint64_t vs_hash);

/* A pixel setup, or 0: the general fragment shader (always, when the special
 * ones are switched off with THUG_GL_SPECIALIZE=0). The key is copied. */
int pb_pixel(const PsKey *k);

/* What to give pb_use() for both. What is not there yet goes into the queue:
 * `want` is how much this batch would gain, in vertices the CPU would not have
 * to transform, and adds up over the frame (0: do not queue it). Meanwhile the
 * general fragment shader stands in for the pixel setup's; 0 if the vertex
 * stage is what is missing, which PB_VERTEX_PLAIN never is. (Linked pairs have
 * a stand-in for PB_VERTEX_PLAIN only: 0 for any other pair not there yet.) */
GLuint pb_program(int vertex, int pixel, unsigned want);

/* Draw with it: glUseProgram or glBindProgramPipeline, unless it is the one in
 * use. Whatever else puts a program in use (the overlay, a present) is
 * followed by pb_use_lost(). */
void pb_use(GLuint prog);
void pb_use_lost(void);

/* Once a frame, after its last draw: make some of what is waited for.
 * idle_ms: time to spare before the next frame, 0 or less if there is none or
 * no telling. 1 if it leaves one that takes longer to pb_programs_link(). */
int pb_programs_work(double idle_ms);

/* Link the one pb_programs_work() left. It makes GL calls and touches
 * nothing the functions above do, except pb_programs_work(), which takes up the
 * result: so it may run on the GL thread next to the frame that follows. */
void pb_programs_link(void *unused);

/* How many are ready, waited for, and failed, for the statistics: stages, or
 * pairs if those are what is linked. */
void pb_programs_count(unsigned *ready, unsigned *pending, unsigned *failed);

/* A shader object from source, or 0, reported. */
GLuint pb_compile(GLenum type, const char *src);

#endif
