/*
 * rincast-axrb-bridge, protocol version 1.
 *
 * The direct connection between AXRB's OpenXR backend (the client: it renders)
 * and the RinCast streamer (the server: it encodes, streams and tracks) on one
 * machine. No SteamVR and no other OpenXR runtime is involved.
 *
 * This file is the contract. It is self-contained C99 (and C++), has no
 * dependencies and is meant to be copied unchanged into both projects.
 *
 *   direct/src/hle/xr/rincast_axrb_bridge.h   in AXRB (the original)
 *
 * TRANSPORT
 *   A Unix domain stream socket. The server listens on
 *   RCAX_DEFAULT_SOCKET_PATH, or on the path in the environment variable
 *   RCAX_SOCKET_ENV (which the client honours too), with mode 0600. Every
 *   message is an RcaxHeader followed by `length` bytes of payload. Integers
 *   and floats are little endian; both ends run on the same machine.
 *
 *   A receiver
 *     - closes the connection on a wrong magic, another version, or a payload
 *       longer than RCAX_MAX_PAYLOAD (after sending ERROR, if it can);
 *     - skips messages of a type it does not know;
 *     - treats a payload shorter than the message's structure as an error, and
 *       ignores bytes behind it (a later minor addition).
 *
 * TIME
 *   Every *_ns field is in nanoseconds of the clock mach_absolute_time counts,
 *   i.e. clock_gettime_nsec_np(CLOCK_UPTIME_RAW) on macOS, and CLOCK_MONOTONIC
 *   anywhere else (tests).
 *
 * SPACE
 *   Right-handed, +X right, +Y up, -Z forward, metres, quaternions as x y z w:
 *   OpenXR's conventions. All poses are in one "stage" space whose y = 0 is the
 *   floor. When the user recenters, the server changes that space and counts
 *   RcaxTrackingState.recenter_epoch up; poses of the new epoch are in the new
 *   space. FRAME_SUBMIT names the epoch its poses belong to.
 *
 * ORDER OF MESSAGES
 *   client                                server
 *     HELLO                        ->
 *                                  <-     CONFIG
 *     (Mach: the surfaces' ports)  ->
 *     SWAPCHAIN_REGISTER           ->
 *                                  <-     SWAPCHAIN_STATUS
 *                                  <-     TRACKING_STATE   (every sample, or in shared memory)
 *     SESSION_STATE (running)      ->
 *     FRAME_SUBMIT                 ->
 *                                  <-     FRAME_RELEASE    (exactly one per FRAME_SUBMIT)
 *     HAPTIC_EVENT                 ->
 *     SWAPCHAIN_UNREGISTER         ->
 *                                  <-     SWAPCHAIN_STATUS
 *     BYE                          ->
 *
 *   The server may send CONFIG again at any time: another headset, another
 *   refresh rate, the headset gone (RCAX_CONFIG_HEADSET_CONNECTED cleared).
 *   Registered swapchains stay valid.
 *
 * SURFACES
 *   Every swapchain image is one IOSurface with one 2D texture: one eye, or
 *   both side by side; FRAME_SUBMIT names the rectangle of each eye. (Metal
 *   has no array textures on an IOSurface: a client whose application renders
 *   both eyes into one array texture copies the layers out first.)
 *
 *   The surfaces travel in one of two ways, which RcaxSwapchainRegister.transfer
 *   names:
 *     - RCAX_TRANSFER_MACH_PORT: the server has checked in a Mach service
 *       (bootstrap_check_in) and named it in CONFIG. Before it sends
 *       SWAPCHAIN_REGISTER the client sends one RcaxMachSurfaceMessage per
 *       image to that service, with the right IOSurfaceCreateMachPort gave.
 *       The server receives `image_count` of them for the swapchain and calls
 *       IOSurfaceLookupFromMachPort. Mach ports cannot travel over a socket.
 *     - RCAX_TRANSFER_SURFACE_ID: the surfaces are global (kIOSurfaceIsGlobal)
 *       and the server calls IOSurfaceLookup(surface_id[i]). The fallback for
 *       a server without a Mach service, or when the look-up of it failed.
 *
 * WHO OWNS AN IMAGE
 *   FRAME_SUBMIT hands the images of both eyes to the server. The client's GPU
 *   work on them is complete by then: the server may read at once, without any
 *   further synchronisation. It must not write to them. FRAME_RELEASE hands
 *   them back: the server's GPU no longer reads them. A frame the server drops
 *   is released like any other. An image may be submitted again only after its
 *   release. When the connection closes every image is the client's again.
 */
#ifndef RINCAST_AXRB_BRIDGE_H
#define RINCAST_AXRB_BRIDGE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RCAX_MAGIC 0x52434158u /* "RCAX", as a number: the bytes are 58 41 43 52 */
#define RCAX_VERSION 1u
#define RCAX_MAX_PAYLOAD 65536u
#define RCAX_MAX_SWAPCHAIN_IMAGES 8u
#define RCAX_HAND_JOINTS 26u /* XR_HAND_JOINT_COUNT_EXT, in OpenXR's order */
#define RCAX_NAME_BYTES 64u  /* NUL-terminated UTF-8 */
#define RCAX_PATH_BYTES 104u /* sizeof(sockaddr_un.sun_path) on macOS */

#define RCAX_DEFAULT_SOCKET_PATH "/tmp/rincast-axrb-bridge.sock"
#define RCAX_SOCKET_ENV "RINCAST_BRIDGE_SOCKET"
#define RCAX_DEFAULT_TRACKING_PATH "/tmp/rincast-axrb-tracking.shm"

/* The index of an eye, a hand and a controller. */
enum { RCAX_LEFT = 0, RCAX_RIGHT = 1 };

typedef enum RcaxMessageType {
    /* client -> server */
    RCAX_MSG_HELLO = 0x0001,                /* RcaxHello */
    RCAX_MSG_SWAPCHAIN_REGISTER = 0x0010,   /* RcaxSwapchainRegister */
    RCAX_MSG_SWAPCHAIN_UNREGISTER = 0x0011, /* RcaxSwapchainUnregister */
    RCAX_MSG_FRAME_SUBMIT = 0x0020,         /* RcaxFrameSubmit */
    RCAX_MSG_HAPTIC_EVENT = 0x0030,         /* RcaxHapticEvent */
    RCAX_MSG_SESSION_STATE = 0x0040,        /* RcaxSessionState */
    /* server -> client */
    RCAX_MSG_CONFIG = 0x0101,           /* RcaxConfig */
    RCAX_MSG_SWAPCHAIN_STATUS = 0x0110, /* RcaxSwapchainStatus */
    RCAX_MSG_FRAME_RELEASE = 0x0120,    /* RcaxFrameRelease */
    RCAX_MSG_TRACKING_STATE = 0x0130,   /* RcaxTrackingState */
    /* either way */
    RCAX_MSG_ERROR = 0x0201, /* RcaxError; the sender closes the connection */
    RCAX_MSG_BYE = 0x0202    /* no payload; an orderly end */
} RcaxMessageType;

/* In front of every message. */
typedef struct RcaxHeader {
    uint32_t magic;    /* RCAX_MAGIC */
    uint16_t version;  /* RCAX_VERSION */
    uint16_t type;     /* RcaxMessageType */
    uint32_t length;   /* bytes of payload behind this header */
    uint32_t sequence; /* the sender's messages, counted from 0; for logs */
} RcaxHeader;

typedef struct RcaxPose {
    float orientation[4]; /* x y z w */
    float position[3];
} RcaxPose;

/* Half angles in radians, as XrFovf: left and down are negative. */
typedef struct RcaxFov {
    float left, right, up, down;
} RcaxFov;

/* ---- HELLO ---- */

typedef struct RcaxHello {
    uint32_t protocol_version; /* the highest version the client speaks */
    uint32_t pid;
    char client_name[RCAX_NAME_BYTES];      /* "AXRB" */
    char client_version[RCAX_NAME_BYTES];
    char application_name[RCAX_NAME_BYTES]; /* XrApplicationInfo.applicationName, or the package */
    uint32_t transfers; /* RCAX_TRANSFER_* the client can use */
    uint32_t reserved[3];
} RcaxHello;

/* ---- CONFIG ---- */

typedef enum RcaxHeadsetModel {
    RCAX_HEADSET_UNKNOWN = 0,
    RCAX_HEADSET_QUEST_2 = 1,
    RCAX_HEADSET_QUEST_PRO = 2,
    RCAX_HEADSET_QUEST_3 = 3,
    RCAX_HEADSET_QUEST_3S = 4,
    RCAX_HEADSET_PICO_NEO3 = 16,
    RCAX_HEADSET_PICO_4 = 17,
    RCAX_HEADSET_PICO_4_ULTRA = 18
} RcaxHeadsetModel;

/* RcaxConfig.formats is a mask of (1 << format); every server takes the first two. */
typedef enum RcaxPixelFormat {
    RCAX_FORMAT_BGRA8_UNORM = 1,  /* MTLPixelFormatBGRA8Unorm, IOSurface 'BGRA': sRGB-encoded values */
    RCAX_FORMAT_RGBA16_FLOAT = 2, /* MTLPixelFormatRGBA16Float, IOSurface 'RGhA': linear, Rec. 709 primaries */
    RCAX_FORMAT_RGBA8_UNORM = 3   /* MTLPixelFormatRGBA8Unorm, IOSurface 'RGBA': sRGB-encoded values; optional */
} RcaxPixelFormat;

enum { /* RcaxConfig.flags */
    RCAX_CONFIG_HEADSET_CONNECTED = 1u << 0, /* without it the other values are the last or default ones */
    RCAX_CONFIG_TRACKING_SHM = 1u << 1,      /* TRACKING_STATE is in tracking_path, not on the socket */
    RCAX_CONFIG_HAND_TRACKING = 1u << 2      /* the headset can track hands */
};

typedef struct RcaxConfig {
    uint32_t protocol_version; /* the version the server chose: 1 */
    uint32_t flags;            /* RCAX_CONFIG_* */
    uint32_t headset_model;    /* RcaxHeadsetModel */
    uint32_t eye_width;        /* recommended pixels per eye */
    uint32_t eye_height;
    uint32_t max_eye_width; /* the largest the server takes; 0: no limit but the GPU's */
    uint32_t max_eye_height;
    uint32_t preferred_format; /* RcaxPixelFormat */
    uint32_t formats;          /* mask of (1 << RcaxPixelFormat) */
    uint32_t image_count;      /* suggested images per swapchain, 2 to RCAX_MAX_SWAPCHAIN_IMAGES */
    float refresh_rate;        /* Hz */
    float ipd;                 /* metres; the live value is in the tracking state */
    RcaxFov fov[2];
    RcaxPose eye_in_head[2]; /* each eye relative to the head pose */
    uint64_t session_token;  /* random per connection; the Mach messages repeat it */
    char headset_name[RCAX_NAME_BYTES]; /* for people: "Meta Quest 3" */
    char mach_service[RCAX_NAME_BYTES * 2]; /* bootstrap name for the surfaces' ports; empty: none */
    char tracking_path[RCAX_PATH_BYTES];    /* with RCAX_CONFIG_TRACKING_SHM; empty: the default path */
} RcaxConfig;

/* ---- swapchains ---- */

enum { /* RcaxHello.transfers (mask), RcaxSwapchainRegister.transfer (one of them) */
    RCAX_TRANSFER_MACH_PORT = 1u << 0,
    RCAX_TRANSFER_SURFACE_ID = 1u << 1
};

typedef struct RcaxSwapchainRegister {
    uint32_t swapchain_id; /* chosen by the client, not 0, unique while registered */
    uint32_t transfer;     /* RCAX_TRANSFER_* */
    uint32_t format;       /* RcaxPixelFormat */
    uint32_t width;        /* of a whole surface */
    uint32_t height;
    uint32_t image_count;
    uint32_t surface_id[RCAX_MAX_SWAPCHAIN_IMAGES]; /* IOSurfaceGetID; always filled in */
} RcaxSwapchainRegister;

typedef struct RcaxSwapchainUnregister {
    uint32_t swapchain_id; /* frames that use it are released first */
    uint32_t reserved;
} RcaxSwapchainUnregister;

typedef enum RcaxSwapchainResult {
    RCAX_SWAPCHAIN_REGISTERED = 0,
    RCAX_SWAPCHAIN_UNREGISTERED = 1,
    RCAX_SWAPCHAIN_BAD_SURFACE = 2, /* a surface was not found: register again with the other transfer */
    RCAX_SWAPCHAIN_BAD_FORMAT = 3,
    RCAX_SWAPCHAIN_BAD_ARGUMENT = 4
} RcaxSwapchainResult;

typedef struct RcaxSwapchainStatus {
    uint32_t swapchain_id;
    uint32_t result; /* RcaxSwapchainResult */
} RcaxSwapchainStatus;

/* The payload of the Mach message that carries one surface's port. */
typedef struct RcaxSurfaceTag {
    uint32_t magic; /* RCAX_MAGIC */
    uint32_t version;
    uint64_t session_token;
    uint32_t swapchain_id;
    uint32_t image_index;
} RcaxSurfaceTag;

#define RCAX_MACH_MESSAGE_ID 0x52434158 /* mach_msg_header_t.msgh_id */

/* ---- frames ---- */

typedef struct RcaxFrameEye {
    uint32_t swapchain_id;
    uint32_t image_index;
    int32_t x, y; /* the eye's rectangle in the surface, in pixels; y = 0 is the top row */
    uint32_t width, height;
    RcaxPose pose; /* the eye the image was rendered for, in stage space */
    RcaxFov fov;
} RcaxFrameEye;

typedef struct RcaxFrameSubmit {
    uint64_t frame_id;                 /* counted up from 1 */
    int64_t predicted_display_time_ns; /* the time the poses were predicted for */
    int64_t submit_time_ns;
    uint64_t tracking_sample_id; /* the RcaxTrackingState the head pose came from; 0: unknown */
    uint32_t recenter_epoch;     /* of the poses below */
    uint32_t flags;              /* 0 */
    RcaxPose head;               /* the head pose predicted for that time, in stage space */
    uint32_t reserved;
    RcaxFrameEye eye[2];
} RcaxFrameSubmit;

typedef enum RcaxFrameResult {
    RCAX_FRAME_ENCODED = 0,
    RCAX_FRAME_DROPPED = 1, /* a newer frame replaced it, or no headset is there */
    RCAX_FRAME_INVALID = 2  /* names a swapchain, an image or a rectangle that does not exist */
} RcaxFrameResult;

typedef struct RcaxFrameRelease {
    uint64_t frame_id;
    int64_t release_time_ns;
    uint32_t result; /* RcaxFrameResult */
    uint32_t reserved;
} RcaxFrameRelease;

/* ---- the application's session ---- */

typedef struct RcaxSessionState {
    uint32_t running; /* 1: frames will come; 0: paused or over. The server may show its own picture */
    uint32_t reserved;
} RcaxSessionState;

/* ---- tracking ---- */

enum { /* RcaxMotion.flags */
    RCAX_POSE_ORIENTATION_VALID = 1u << 0,
    RCAX_POSE_POSITION_VALID = 1u << 1,
    RCAX_POSE_ORIENTATION_TRACKED = 1u << 2, /* measured, not inferred */
    RCAX_POSE_POSITION_TRACKED = 1u << 3,
    RCAX_POSE_LINEAR_VELOCITY_VALID = 1u << 4,
    RCAX_POSE_ANGULAR_VELOCITY_VALID = 1u << 5
};

typedef struct RcaxMotion {
    RcaxPose pose;
    float linear_velocity[3];  /* m/s in stage space */
    float angular_velocity[3]; /* rad/s around the axes of stage space */
    uint32_t flags;            /* RCAX_POSE_* */
} RcaxMotion;

enum { /* RcaxController.buttons and .touches */
    RCAX_BUTTON_TRIGGER = 1u << 0,
    RCAX_BUTTON_SQUEEZE = 1u << 1,
    RCAX_BUTTON_THUMBSTICK = 1u << 2,
    RCAX_BUTTON_PRIMARY = 1u << 3,   /* X on the left, A on the right */
    RCAX_BUTTON_SECONDARY = 1u << 4, /* Y on the left, B on the right */
    RCAX_BUTTON_MENU = 1u << 5,
    RCAX_BUTTON_SYSTEM = 1u << 6,
    RCAX_BUTTON_TRACKPAD = 1u << 7,
    RCAX_BUTTON_THUMBREST = 1u << 8,         /* touch only */
    RCAX_BUTTON_THUMB_PROXIMITY = 1u << 9,   /* touch only: the thumb is near its controls */
    RCAX_BUTTON_TRIGGER_PROXIMITY = 1u << 10 /* touch only */
};

enum { /* RcaxController.flags */
    RCAX_CONTROLLER_ACTIVE = 1u << 0, /* in use; without it everything below is ignored */
    RCAX_CONTROLLER_CHARGING = 1u << 1
};

typedef struct RcaxController {
    uint32_t flags;
    uint32_t buttons; /* pressed */
    uint32_t touches;
    float trigger; /* 0 to 1 */
    float squeeze;
    float thumbstick[2]; /* -1 to 1; right and up are positive */
    float trackpad[2];
    float trackpad_force;
    float battery; /* 0 to 1; negative: unknown */
    uint32_t reserved;
    RcaxMotion grip; /* OpenXR's grip pose */
    RcaxMotion aim;  /* OpenXR's aim pose */
} RcaxController;

typedef struct RcaxHandJoint {
    RcaxPose pose;
    float radius;
} RcaxHandJoint;

enum { RCAX_HAND_ACTIVE = 1u << 0 };

typedef struct RcaxHand {
    uint32_t flags; /* RCAX_HAND_ACTIVE; without it the joints are ignored */
    uint32_t reserved;
    RcaxHandJoint joints[RCAX_HAND_JOINTS];
} RcaxHand;

enum { /* RcaxTrackingState.flags */
    RCAX_TRACKING_USER_PRESENT = 1u << 0, /* the headset is worn */
    RCAX_TRACKING_HMD_CHARGING = 1u << 1
};

typedef struct RcaxTrackingState {
    uint64_t sample_id;     /* counted up from 1 */
    int64_t sample_time_ns; /* when the poses were true, on this machine's clock */
    /* The display's rhythm as the server knows it: a coming display time of a
     * frame that would be submitted now, and the time between two. 0: unknown,
     * the client paces by CONFIG's refresh rate. */
    int64_t predicted_display_time_ns;
    int64_t display_period_ns;
    uint32_t recenter_epoch;
    uint32_t flags; /* RCAX_TRACKING_* */
    float ipd;      /* metres; 0: as CONFIG says */
    float battery;  /* of the headset, 0 to 1; negative: unknown */
    RcaxMotion hmd;
    RcaxController controller[2];
    RcaxHand hand[2];
} RcaxTrackingState;

/* The file CONFIG's tracking_path names, mapped by both sides (mode 0600, the
 * server creates and writes it). `sequence` is odd while the server writes:
 * use rcax_tracking_write and rcax_tracking_read. */
typedef struct RcaxTrackingShm {
    uint32_t magic;
    uint32_t version;
    uint32_t size; /* sizeof(RcaxTrackingShm) */
    uint32_t writer_pid;
    uint32_t sequence;
    uint32_t reserved[3];
    RcaxTrackingState state;
} RcaxTrackingShm;

/* ---- haptics ---- */

typedef struct RcaxHapticEvent {
    uint32_t hand;       /* RCAX_LEFT or RCAX_RIGHT */
    float amplitude;     /* 0 to 1; 0 stops the current pulse */
    float frequency;     /* Hz; 0: the controller's own */
    uint32_t reserved;
    int64_t duration_ns; /* 0: the shortest pulse the controller can make */
} RcaxHapticEvent;

/* ---- errors ---- */

typedef enum RcaxErrorCode {
    RCAX_ERROR_BAD_MESSAGE = 1,
    RCAX_ERROR_VERSION = 2,
    RCAX_ERROR_BUSY = 3, /* another client is connected */
    RCAX_ERROR_STATE = 4, /* a message that is not allowed yet, e.g. a frame before HELLO */
    RCAX_ERROR_INTERNAL = 5
} RcaxErrorCode;

typedef struct RcaxError {
    uint32_t code; /* RcaxErrorCode */
    uint32_t reserved;
    char message[120]; /* for the log */
} RcaxError;

/* The layout is part of the contract. */
#if defined(__cplusplus)
#define RCAX_ASSERT_SIZE(type, bytes) static_assert(sizeof(type) == (bytes), #type " has another size")
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define RCAX_ASSERT_SIZE(type, bytes) _Static_assert(sizeof(type) == (bytes), #type " has another size")
#else
#define RCAX_ASSERT_SIZE(type, bytes) typedef char rcax_size_of_##type[sizeof(type) == (bytes) ? 1 : -1]
#endif
RCAX_ASSERT_SIZE(RcaxHeader, 16);
RCAX_ASSERT_SIZE(RcaxPose, 28);
RCAX_ASSERT_SIZE(RcaxFov, 16);
RCAX_ASSERT_SIZE(RcaxHello, 216);
RCAX_ASSERT_SIZE(RcaxConfig, 440);
RCAX_ASSERT_SIZE(RcaxSwapchainRegister, 56);
RCAX_ASSERT_SIZE(RcaxSwapchainUnregister, 8);
RCAX_ASSERT_SIZE(RcaxSwapchainStatus, 8);
RCAX_ASSERT_SIZE(RcaxSurfaceTag, 24);
RCAX_ASSERT_SIZE(RcaxFrameEye, 68);
RCAX_ASSERT_SIZE(RcaxFrameSubmit, 208);
RCAX_ASSERT_SIZE(RcaxFrameRelease, 24);
RCAX_ASSERT_SIZE(RcaxSessionState, 8);
RCAX_ASSERT_SIZE(RcaxMotion, 56);
RCAX_ASSERT_SIZE(RcaxController, 160);
RCAX_ASSERT_SIZE(RcaxHand, 840);
RCAX_ASSERT_SIZE(RcaxTrackingState, 2104);
RCAX_ASSERT_SIZE(RcaxTrackingShm, 2136);
RCAX_ASSERT_SIZE(RcaxHapticEvent, 24);
RCAX_ASSERT_SIZE(RcaxError, 128);

/* ---- helpers, the same for both sides ---- */

typedef enum RcaxHeaderCheck {
    RCAX_HEADER_OK = 0,
    RCAX_HEADER_BAD_MAGIC = 1,
    RCAX_HEADER_BAD_VERSION = 2,
    RCAX_HEADER_TOO_LONG = 3,
    RCAX_HEADER_TOO_SHORT = 4, /* less payload than the message's structure */
    RCAX_HEADER_UNKNOWN_TYPE = 5 /* well-formed: skip `length` bytes and go on */
} RcaxHeaderCheck;

/* The bytes a message's payload has at least; -1 for a type this version does not know. */
static inline int32_t rcax_payload_size(uint16_t type) {
    switch (type) {
    case RCAX_MSG_HELLO: return (int32_t)sizeof(RcaxHello);
    case RCAX_MSG_SWAPCHAIN_REGISTER: return (int32_t)sizeof(RcaxSwapchainRegister);
    case RCAX_MSG_SWAPCHAIN_UNREGISTER: return (int32_t)sizeof(RcaxSwapchainUnregister);
    case RCAX_MSG_FRAME_SUBMIT: return (int32_t)sizeof(RcaxFrameSubmit);
    case RCAX_MSG_HAPTIC_EVENT: return (int32_t)sizeof(RcaxHapticEvent);
    case RCAX_MSG_SESSION_STATE: return (int32_t)sizeof(RcaxSessionState);
    case RCAX_MSG_CONFIG: return (int32_t)sizeof(RcaxConfig);
    case RCAX_MSG_SWAPCHAIN_STATUS: return (int32_t)sizeof(RcaxSwapchainStatus);
    case RCAX_MSG_FRAME_RELEASE: return (int32_t)sizeof(RcaxFrameRelease);
    case RCAX_MSG_TRACKING_STATE: return (int32_t)sizeof(RcaxTrackingState);
    case RCAX_MSG_ERROR: return (int32_t)sizeof(RcaxError);
    case RCAX_MSG_BYE: return 0;
    default: return -1;
    }
}

static inline RcaxHeader rcax_header(uint16_t type, uint32_t length, uint32_t sequence) {
    RcaxHeader header;
    header.magic = RCAX_MAGIC;
    header.version = (uint16_t)RCAX_VERSION;
    header.type = type;
    header.length = length;
    header.sequence = sequence;
    return header;
}

static inline RcaxHeaderCheck rcax_check_header(const RcaxHeader* header) {
    int32_t least;
    if (header->magic != RCAX_MAGIC) return RCAX_HEADER_BAD_MAGIC;
    if (header->version != RCAX_VERSION) return RCAX_HEADER_BAD_VERSION;
    if (header->length > RCAX_MAX_PAYLOAD) return RCAX_HEADER_TOO_LONG;
    least = rcax_payload_size(header->type);
    if (least < 0) return RCAX_HEADER_UNKNOWN_TYPE;
    return header->length < (uint32_t)least ? RCAX_HEADER_TOO_SHORT : RCAX_HEADER_OK;
}

/* The sequence lock of the tracking file. One writer, any number of readers. */
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define RCAX_LOAD_ACQUIRE(p) ((uint32_t)_InterlockedOr((volatile long*)(p), 0))
#define RCAX_STORE_RELEASE(p, v) ((void)_InterlockedExchange((volatile long*)(p), (long)(v)))
#define RCAX_FENCE() _ReadWriteBarrier()
#else
#define RCAX_LOAD_ACQUIRE(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define RCAX_STORE_RELEASE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define RCAX_FENCE() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

static inline void rcax_tracking_write(RcaxTrackingShm* shm, const RcaxTrackingState* state) {
    const uint32_t sequence = shm->sequence | 1u; /* odd also after a writer that died in here */
    RCAX_STORE_RELEASE(&shm->sequence, sequence);
    RCAX_FENCE();
    memcpy(&shm->state, state, sizeof *state);
    RCAX_STORE_RELEASE(&shm->sequence, sequence + 1u);
}

/* 1 with the newest state; 0 when there is none yet or the file is not one of this version. */
static inline int rcax_tracking_read(const RcaxTrackingShm* shm, RcaxTrackingState* state) {
    int attempt;
    if (shm->magic != RCAX_MAGIC || shm->version != RCAX_VERSION || shm->size < sizeof(RcaxTrackingShm)) return 0;
    for (attempt = 0; attempt < 1000; ++attempt) {
        const uint32_t before = RCAX_LOAD_ACQUIRE((uint32_t*)&shm->sequence);
        if (before == 0) return 0;
        if (before & 1u) continue;
        memcpy(state, &shm->state, sizeof *state);
        RCAX_FENCE();
        if (RCAX_LOAD_ACQUIRE((uint32_t*)&shm->sequence) == before) return state->sample_id != 0;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

/* The Mach message of one surface (RCAX_TRANSFER_MACH_PORT). */
#if defined(__APPLE__)
#include <mach/mach.h>
typedef struct RcaxMachSurfaceMessage {
    mach_msg_header_t header; /* MACH_MSGH_BITS_COMPLEX, COPY_SEND to the service; msgh_id RCAX_MACH_MESSAGE_ID */
    mach_msg_body_t body;     /* one descriptor */
    mach_msg_port_descriptor_t surface; /* MOVE_SEND of IOSurfaceCreateMachPort's right */
    RcaxSurfaceTag tag;
} RcaxMachSurfaceMessage;
/* What the server's mach_msg(MACH_RCV_MSG) needs room for. */
typedef struct RcaxMachSurfaceReceive {
    RcaxMachSurfaceMessage message;
    mach_msg_trailer_t trailer;
} RcaxMachSurfaceReceive;
#endif

#endif /* RINCAST_AXRB_BRIDGE_H */
