/**
 * replay.h -- THUG_REPLAY=<file>: draw a captured frame instead of booting.
 *
 * A capture (RECOMP_PB_CAPTURE, vendor/xboxrecomp/src/kernel/
 * nv2a_pb_capture.h) goes through the same walker, executor and renderer as
 * the game's own frames, with no game behind it: the same picture every time,
 * so two builds or two switches can be timed and compared pixel for pixel in
 * seconds. The renderer's own switches (THUG_RES_SCALE, THUG_GL_DUMP,
 * RECOMP_EXEC_PROFILE, ...) work as in a game.
 *
 *   THUG_REPLAY=<file>[,<file>...]   one after another
 *   THUG_REPLAY_SECONDS=<s>          how long to time each (default 3)
 *   THUG_REPLAY_DUMP=<dir>           also write each capture's frame there,
 *                                    <capture's name>.ppm
 *
 * It prints a [REPLAY] line per capture: the time in the pushbuffer walks per
 * frame (what the game waits for) and the frame rate they alone allow.
 */
#ifndef THUG_REPLAY_H
#define THUG_REPLAY_H

#ifdef __cplusplus
extern "C" {
#endif

/* Whether this run is a replay. */
int thug_replay_wanted(void);

/* With guest memory mapped: replay every capture named, then return (the
 * process's exit code). */
int thug_replay_run(void);

#ifdef __cplusplus
}
#endif

#endif /* THUG_REPLAY_H */
