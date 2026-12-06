#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Checkpoints (snapshot.c): F5 copies the game's whole state into memory,
 * F9 puts it back. */
enum { SNAP_SAVE = 1, SNAP_LOAD = 2 };

bool snapshot_exists(void);          /* a checkpoint has been saved */
void snapshot_request(int op);       /* SNAP_SAVE / SNAP_LOAD, from any thread; done at the end of the frame */
void snapshot_frame(void);           /* the game thread, after each frame it presents (sdl.c) */
const char *snapshot_message(unsigned *age_ms);  /* the last result to show, or NULL */

/* Game callbacks from FMOD's own threads run inside this (shared); a
 * checkpoint holds it exclusively, so no other thread runs game code then. */
void snapshot_gate_enter(void);
void snapshot_gate_leave(void);

/* What the game holds outside its own memory, kept in step by the shims:
 * called on the game thread after a save / after a load. */
void gl_snapshot_saved(void);
void gl_snapshot_loaded(void);
void fmod_snapshot_saved(void);
void fmod_snapshot_loaded(void);
void fs_maps_each(void (*fn)(void *ctx, uint8_t *addr, size_t len), void *ctx);  /* the game's mmap()s */
void fs_maps_saved(void);
void fs_maps_loaded(void);
/* open files (stdio.c streams, fs.c descriptors): _save/_load run while the
 * game's threads are stopped, _saved on the game thread after a save */
void stdio_snapshot_save(void);
void stdio_snapshot_saved(void);
void stdio_snapshot_load(void);
void fs_snapshot_save(void);
void fs_snapshot_saved(void);
void fs_snapshot_load(void);

#ifdef __cplusplus
}
#endif
