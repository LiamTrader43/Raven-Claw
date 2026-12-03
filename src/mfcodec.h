#pragma once
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* H.264 through Windows Media Foundation (mfcodec.cpp). Frames are NV12,
 * w x h (even sizes); the bitstream is Annex B (start codes), with SPS/PPS
 * in front of every keyframe. Each object is used from one thread. */

typedef struct mf_encoder mf_encoder;
/* Prefers a hardware encoder (GPU), falls back to Windows' software one. */
mf_encoder *mf_encoder_create(int w, int h, int fps, int bitrate);
void mf_encoder_destroy(mf_encoder *e);
const char *mf_encoder_name(mf_encoder *e);
/* Encode one frame. `out` receives the encoded access unit(s) for it (may be
 * empty while the encoder is still filling its pipeline): called with
 * (data, size, keyframe). Returns false on a fatal error. */
typedef void (*mf_packet_fn)(void *ctx, const uint8_t *data, size_t size, bool key);
bool mf_encoder_encode(mf_encoder *e, const uint8_t *nv12, bool force_key, mf_packet_fn out, void *ctx);

typedef struct mf_decoder mf_decoder;
mf_decoder *mf_decoder_create(void);
void mf_decoder_destroy(mf_decoder *d);
/* Decode one access unit. When a picture comes out, `frame` is called with
 * the NV12 planes (Y and interleaved UV, `pitch` bytes per row). */
typedef void (*mf_frame_fn)(void *ctx, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h);
bool mf_decoder_decode(mf_decoder *d, const uint8_t *data, size_t size, mf_frame_fn frame, void *ctx);

#ifdef __cplusplus
}
#endif
