/*
 * Frame capture and replay for the pushbuffer executor.
 *
 * A capture holds what the executor needs to draw a few consecutive frames
 * again without the title: the GPU state at their start (as the methods that
 * rebuild it), the contiguous window, and, for each walk of the pushbuffer,
 * where it started and ended and which pages the title had changed since the
 * walk before. A replay puts the memory back and runs the same walks, so the
 * real walker, executor and render back end do exactly the work they did in
 * the title: the same frame every time, for timing a change or comparing its
 * picture, in seconds and with no boot.
 *
 *   RECOMP_PB_CAPTURE=<dir>          capture when <dir>/go appears (checked at
 *                                    each flip; the file is removed), into
 *                                    <dir>/frame_<flip>.pbc
 *   RECOMP_PB_CAPTURE_FRAMES=<n>     frames per capture (default 1)
 *
 * A capture contains the title's textures, meshes and pushbuffers: it is game
 * content, never to be committed or shared.
 *
 * Only the default walk (nv2a_pb_scan_to_put) is captured, and only the
 * contiguous window: an XDK D3D title keeps its pushbuffer, vertex buffers
 * and textures there.
 */
#ifndef NV2A_PB_CAPTURE_H
#define NV2A_PB_CAPTURE_H

#include <stdint.h>

/* Read the switches above and, if they ask for captures, follow the walks.
 * The runtime calls it when it starts the executor's thread. */
void nv2a_pb_capture_init(void);

/* Load a capture into guest memory (which must be mapped, with nothing else
 * driving the executor). 1 on success. */
int  nv2a_pb_replay_open(const char *path);
/* Run the captured frames once, from the state they started in. Returns the
 * frames drawn; *walk_ns gets the time spent in the walks alone (not in
 * putting memory and state back). */
int  nv2a_pb_replay_pass(uint64_t *walk_ns);

#endif /* NV2A_PB_CAPTURE_H */
