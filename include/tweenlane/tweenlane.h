#ifndef TWEENLANE_TWEENLANE_H
#define TWEENLANE_TWEENLANE_H

#include <stdint.h>

#define TWEENLANE_VERSION_MAJOR 0
#define TWEENLANE_VERSION_MINOR 1
#define TWEENLANE_VERSION_PATCH 0
#define TWEENLANE_VERSION_STRING "0.1.0"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Rules that hold for the whole API:
 *  - Every struct starts with `size`; set it to sizeof the struct. Other sizes are refused.
 *  - Null arguments are refused, except where a comment says otherwise.
 *  - A session is NOT thread safe: the host makes one call at a time.
 *  - Every time is in nanoseconds of one clock chosen by the host. The library reads no clock to
 *    decide about pictures.
 *  - No call waits for the GPU on the CPU, except tw_close.
 *  - When the device is removed, every call returns TW_DEVICE_LOST from then on. tw_close works. With
 *    TW_ENGINE_AMF it leaks what the engine had, with a reference to the device: the host may then not
 *    be able to create the device again in this process.
 */

typedef struct ID3D12Device ID3D12Device;
typedef struct ID3D12Fence ID3D12Fence;
typedef struct ID3D12Resource ID3D12Resource;

typedef struct tw_session tw_session;

typedef enum tw_status {
  TW_OK = 0,
  TW_NOT_READY = 1, /* tw_take: the GPU still works on the next result */
  TW_HOLD = 2,      /* tw_take: nothing will be shown for that slot, see tw_tween.reason */
  TW_EMPTY = 3,     /* tw_take: no result is pending */

  TW_BAD_ARGUMENT = -1,
  TW_UNSUPPORTED = -2,
  TW_BAD_ORDER = -3,   /* tw_feed: the time is not greater than the last one */
  TW_FULL = -4,        /* tw_feed: no room; the picture was not used */
  TW_NO_MEMORY = -5,   /* over the session limit or over the video memory budget */
  TW_OUTPUT_HELD = -6, /* tw_close: the host still has outputs; the session stays open */
  TW_TIMEOUT = -7,     /* tw_close: the GPU work did not end; its objects were leaked */
  TW_DEVICE_LOST = -8,
  TW_FAILED = -9 /* unexpected failure; the session only accepts tw_close from then on */
} tw_status;

/* Zero is never a valid value in these three. */
typedef enum tw_format { TW_FORMAT_RGBA8 = 1, TW_FORMAT_NV12 = 2 } tw_format;
typedef enum tw_color { TW_COLOR_SDR_BT709 = 1, TW_COLOR_HDR10 = 2 } tw_color;
typedef enum tw_engine {
  TW_ENGINE_HOLD = 1,
  TW_ENGINE_BLEND = 2,
  TW_ENGINE_AMF = 3,
  TW_ENGINE_FLOW = 4,
  TW_ENGINE_NEURAL = 5
} tw_engine;

typedef enum tw_reason {
  TW_REASON_NONE = 0,
  TW_REASON_FIRST = 1,         /* first picture: there is no pair */
  TW_REASON_DISCONTINUITY = 2, /* the host marked the picture */
  TW_REASON_GAP = 3,           /* the pair is longer than 1.5x the nominal interval */
  TW_REASON_BUSY = 4,          /* previous pair not finished, or the host has every output */
  TW_REASON_LATE = 5,          /* not ready, or not taken, by the target time plus the margin */
  TW_REASON_ENGINE = 6,        /* the engine decided not to generate */
  TW_REASON_COUNT = 7
} tw_reason;

typedef struct tw_setup {
  uint32_t size;
  uint32_t width; /* 1 to 16384; even for NV12, like the height */
  uint32_t height;
  uint32_t format; /* tw_format */
  uint32_t color;  /* tw_color; HDR10 is refused with TW_UNSUPPORTED for now */
  uint32_t engine; /* tw_engine */
  ID3D12Device* device;
  int64_t interval_ns;    /* nominal time between source pictures, > 0 */
  int64_t delay_ns;       /* presentation delay, >= 0: picture B always arrives after the middle
                             of its pair, so without a delay every tween would be late */
  int64_t late_margin_ns; /* >= 0; 0 means the default, 2 ms */
} tw_setup;

#define TW_PICTURE_DISCONTINUITY 1u /* do not pair this picture with the previous one */
#define TW_PICTURE_REPEAT 2u        /* same content as the previous one: ignored and counted */

typedef struct tw_picture {
  uint32_t size;
  uint32_t flags;          /* TW_PICTURE_*; the two flags together are refused */
  ID3D12Resource* texture; /* size and format of the session, one mip, in the COMMON state */
  ID3D12Fence* ready_fence;
  uint64_t ready_value; /* the host signals it when the picture is ready; the GPU waits on it */
  int64_t time_ns;
  uint64_t id; /* chosen by the host; comes back in tw_tween */
} tw_picture;

/* When the host may write to, or free, the texture it fed. A null fence means now. The fence
 * belongs to the session: it is valid until tw_close unless the host adds a reference. */
typedef struct tw_release {
  uint32_t size;
  ID3D12Fence* fence;
  uint64_t value;
} tw_release;

typedef struct tw_tween {
  uint32_t size;
  uint32_t reason; /* tw_reason; not NONE only with TW_HOLD */
  uint64_t a_id;   /* 0 with the reason FIRST */
  uint64_t b_id;
  int64_t target_ns; /* middle of the pair plus the delay; 0 with the reason FIRST */
  /* Only with TW_OK. Owned by the session; COMMON state, and it must come back in COMMON. */
  ID3D12Resource* texture;
  /* With TW_OK, and with a late TW_HOLD: reached when the GPU work of the pair ends. A late one has
   * nothing to show, but a measurement needs to know how long it took. */
  ID3D12Fence* ready_fence;
  uint64_t ready_value;
  uint64_t token; /* only with TW_OK; identifies the output in tw_give_back */
  /* GPU time of the engine's work for this pair, by timestamps on the queue of the session. The
   * copy of the picture is not in it. 0 when not available: a hold, except a late one whose work
   * had already ended. Always 0 with TW_ENGINE_AMF, which works on a queue of its own. */
  uint64_t gpu_ns;
} tw_tween;

typedef struct tw_stats {
  uint32_t size;
  uint32_t waiting;   /* results not taken yet */
  uint64_t accepted;  /* pictures used; each one gives exactly one TW_OK or TW_HOLD */
  uint64_t repeats;   /* pictures ignored because of the repeat flag */
  uint64_t bad_order; /* pictures refused with TW_BAD_ORDER */
  uint64_t full;      /* pictures refused with TW_FULL */
  uint64_t pairs;     /* pairs given to the GPU */
  uint64_t delivered; /* TW_OK results */
  uint64_t holds[TW_REASON_COUNT];
  uint64_t vram_bytes; /* textures of the session */
} tw_stats;

/* The version of the library that was built, as "major.minor.patch". The string is static. */
const char* tw_version(void);

/* TW_ENGINE_HOLD, _BLEND and _AMF exist so far: the other engines answer TW_UNSUPPORTED. AMF is the
 * frame rate conversion of the AMD runtime that comes with the driver. It answers TW_UNSUPPORTED
 * when the adapter is not AMD's, and when the runtime is missing or too old. After the
 * first picture, a discontinuity, a gap or a busy skip, at least one more pair is held with it (ENGINE).
 * Blend needs typed UAV stores in R8G8B8A8_UINT (RGBA8), or R8_UINT and R8G8_UINT (NV12), and
 * answers TW_UNSUPPORTED when the device has none. The session takes at most 1.0 GB, and at
 * most 90 % of what is left of the DXGI budget. */
tw_status tw_open(const tw_setup* setup, tw_session** session);

/* Copies the picture into the session after the GPU waited on its fence. The host may use the
 * texture again after `release`, which is filled whenever the copy was given to the GPU. Returns
 *  TW_OK         accepted, or ignored because of the repeat flag (null release fence);
 *  TW_BAD_ORDER  not used: the time is not greater than the last one (discontinuity included);
 *  TW_FULL       not used: the GPU is too far behind, or 64 results wait to be taken.
 * A refused picture leaves the history as it is, but with these two answers its discontinuity
 * flag is remembered for the next picture. */
tw_status tw_feed(tw_session* session, const tw_picture* picture, tw_release* release);

/* Takes the next result, in the order of the pairs. `now_ns` is the current time. A tween that is
 * not ready or not taken by target + margin is dropped and answered with TW_HOLD. */
tw_status tw_take(tw_session* session, int64_t now_ns, tw_tween* out);

/* Gives an output back. Its texture is written again only after the GPU waited on the fence of
 * the consumer; a null fence means it is free now. The fence must be signaled sooner or later,
 * without needing a later call to this session: the queue may wait on it. A token that is not
 * taken, or was already given back, is refused with TW_BAD_ARGUMENT. */
tw_status tw_give_back(tw_session* session, const tw_tween* tween, ID3D12Fence* fence,
                       uint64_t value);

tw_status tw_stats_read(tw_session* session, tw_stats* stats);

/* Waits at most 2 s for the work of the session and for the consumer fences. Every output must
 * have been given back (TW_OUTPUT_HELD otherwise; not asked for after a lost device). On
 * TW_TIMEOUT or TW_FAILED the GPU objects are leaked on purpose, rather than freed in use. With
 * any answer other than TW_OUTPUT_HELD and TW_BAD_ARGUMENT the session pointer is gone. */
tw_status tw_close(tw_session* session);

#ifdef __cplusplus
}
#endif

#endif /* TWEENLANE_TWEENLANE_H */
