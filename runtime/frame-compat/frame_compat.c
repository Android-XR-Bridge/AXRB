// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Feline Reintgen
//
// XR_APILAYER_AXRB_frame_compat: implicit OpenXR API layer that lets Quest
// games run on SteamVR's Android OpenXR runtime (Steam Frame). See
// docs/steam_frame.md, "OpenXR compatibility layer".
//
// Interventions (everything else is passed through untouched):
//  - xrCreateInstance: an apiVersion >= 1.1 refused with
//    XR_ERROR_API_VERSION_UNSUPPORTED is retried as 1.0 ("lowered" instance).
//    For lowered instances the extensions 1.1 promoted to core are enabled
//    when the runtime offers them (XR_EXT_palm_pose,
//    XR_META_touch_controller_plus, XR_FB_touch_controller_pro).
//  - xrLocateSpaces (1.1 core) on lowered instances, implemented with
//    xrLocateSpace.
//  - xrSuggestInteractionProfileBindings: on lowered instances the 1.1 core
//    profiles meta/touch_plus_controller and meta/touch_pro_controller are
//    mapped to the extension profiles (when the extension got enabled) and
//    .../input/grip_surface is mapped to .../input/palm_ext (or dropped);
//    before action sets are attached, a suggestion refused with
//    XR_ERROR_PATH_UNSUPPORTED/_PATH_INVALID keeps the bindings the runtime
//    accepts, and succeeds if it accepts none.
//  - xrGetCurrentInteractionProfile on lowered instances maps the extension
//    profile paths back to the 1.1 core paths.
//  - xrRequestDisplayRefreshRateFB refused with
//    XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB returns XR_SUCCESS.
//
// Plain C11 with no C++ runtime so the .so cannot clash with the game's
// libc++_shared.so.

#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/system_properties.h>
#endif

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#if defined(__GNUC__)
#define FC_EXPORT __attribute__((visibility("default")))
#else
#define FC_EXPORT
#endif

#define FC_LAYER_NAME "XR_APILAYER_AXRB_frame_compat"
#define FC_LOG_TAG "AXRB.FrameCompat"
#define FC_VERSION_STRING "1.0.0"

// ---------------------------------------------------------------------------
// Logging: once per kind of intervention (or always with verbose logging).

enum fc_log_kind {
    FC_LOG_LOADED,
    FC_LOG_LOWERED,
    FC_LOG_EXTRA_EXTENSIONS,
    FC_LOG_EXTRA_EXTENSIONS_REFUSED,
    FC_LOG_LOCATE_SPACES,
    FC_LOG_GRIP_SURFACE_MAPPED,
    FC_LOG_GRIP_SURFACE_DROPPED,
    FC_LOG_BINDINGS_DROPPED,
    FC_LOG_PROFILE_IGNORED,
    FC_LOG_PROFILE_MAPPED,
    FC_LOG_REFRESH_RATE,
    FC_LOG_TABLE_FULL,
    FC_LOG_UNKNOWN_HANDLE,
    FC_LOG_KIND_COUNT
};

static atomic_flag g_logged[FC_LOG_KIND_COUNT];
static int g_verbose;  // set once in negotiation
static int g_disabled; // pure pass-through (debug switch)

static void fc_vlog(const char *fmt, va_list ap) {
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, FC_LOG_TAG, fmt, ap);
#else
    fprintf(stderr, "[" FC_LOG_TAG "] ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
#endif
}

static void fc_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fc_vlog(fmt, ap);
    va_end(ap);
}

static void fc_log_kind(enum fc_log_kind kind, const char *fmt, ...) {
    if (atomic_flag_test_and_set_explicit(&g_logged[kind], memory_order_relaxed) && !g_verbose) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    fc_vlog(fmt, ap);
    va_end(ap);
}

static void fc_read_settings(void) {
    const char *value = NULL;
#ifdef __ANDROID__
    // Environment variables cannot be set for an Android app, and the
    // loader's disable_environment check is a stub there: use a property.
    static char prop[PROP_VALUE_MAX];
    if (__system_property_get("debug.axrb.frame_compat", prop) > 0) {
        value = prop;
    }
#else
    value = getenv("AXRB_FRAME_COMPAT");
#endif
    if (value != NULL) {
        if (strcmp(value, "0") == 0 || strcmp(value, "off") == 0) {
            g_disabled = 1;
        } else if (strcmp(value, "verbose") == 0) {
            g_verbose = 1;
        }
    }
}

// ---------------------------------------------------------------------------
// Per-instance and per-session state. Fixed tables (no allocations); slots
// are claimed under a mutex, lookups are lock-free (acquire loads).

#define FC_MAX_INSTANCES 8
#define FC_MAX_SESSIONS 64

// Extensions that OpenXR 1.1 promoted to core and whose paths a 1.1 app may
// use, with the 1.1 core profile path and the extension's own profile path.
enum { FC_EXT_PALM_POSE, FC_EXT_TOUCH_PLUS, FC_EXT_TOUCH_PRO, FC_PROMOTED_COUNT };
static const char *const k_promoted_extensions[FC_PROMOTED_COUNT] = {
    "XR_EXT_palm_pose",
    "XR_META_touch_controller_plus",
    "XR_FB_touch_controller_pro",
};
static const char *const k_core_profiles[FC_PROMOTED_COUNT] = {
    NULL,
    "/interaction_profiles/meta/touch_plus_controller",
    "/interaction_profiles/meta/touch_pro_controller",
};
static const char *const k_extension_profiles[FC_PROMOTED_COUNT] = {
    NULL,
    "/interaction_profiles/meta/touch_controller_plus",
    "/interaction_profiles/facebook/touch_controller_pro",
};

struct fc_instance {
    _Atomic uint64_t handle; // XrInstance, 0 = free slot
    int lowered;
    unsigned promoted;       // bit e: k_promoted_extensions[e] enabled on the instance
    XrPath core_profile[FC_PROMOTED_COUNT];      // lowered instances with the extension
    XrPath extension_profile[FC_PROMOTED_COUNT];
    _Atomic int attached;    // xrAttachSessionActionSets succeeded on a session
    PFN_xrGetInstanceProcAddr next_gipa;
    PFN_xrAttachSessionActionSets attach_action_sets;
    PFN_xrGetCurrentInteractionProfile get_current_profile;
    PFN_xrDestroyInstance destroy_instance;
    PFN_xrCreateSession create_session;
    PFN_xrDestroySession destroy_session;
    PFN_xrLocateSpace locate_space;
    PFN_xrSuggestInteractionProfileBindings suggest_bindings;
    PFN_xrPathToString path_to_string;
    PFN_xrStringToPath string_to_path;
    PFN_xrRequestDisplayRefreshRateFB request_refresh_rate;
};

struct fc_session {
    _Atomic uint64_t handle; // XrSession, 0 = free slot
    struct fc_instance *_Atomic instance;
};

static struct fc_instance g_instances[FC_MAX_INSTANCES];
static struct fc_session g_sessions[FC_MAX_SESSIONS];
static pthread_mutex_t g_table_lock = PTHREAD_MUTEX_INITIALIZER;
// Most recently created instance: fallback for handles missing from a full table.
static struct fc_instance *_Atomic g_last_instance;

static uint64_t fc_handle_bits_instance(XrInstance h) { return (uint64_t)(uintptr_t)h; }
static uint64_t fc_handle_bits_session(XrSession h) { return (uint64_t)(uintptr_t)h; }

static struct fc_instance *fc_find_instance(XrInstance instance) {
    const uint64_t key = fc_handle_bits_instance(instance);
    if (key == 0) {
        return NULL;
    }
    for (int i = 0; i < FC_MAX_INSTANCES; ++i) {
        if (atomic_load_explicit(&g_instances[i].handle, memory_order_acquire) == key) {
            return &g_instances[i];
        }
    }
    return NULL;
}

static struct fc_instance *fc_find_session_instance(XrSession session) {
    const uint64_t key = fc_handle_bits_session(session);
    if (key != 0) {
        for (int i = 0; i < FC_MAX_SESSIONS; ++i) {
            if (atomic_load_explicit(&g_sessions[i].handle, memory_order_acquire) == key) {
                struct fc_instance *inst = atomic_load_explicit(&g_sessions[i].instance, memory_order_relaxed);
                if (inst != NULL) {
                    return inst;
                }
            }
        }
    }
    fc_log_kind(FC_LOG_UNKNOWN_HANDLE, "session %p not tracked, using the latest instance", (void *)(uintptr_t)key);
    return atomic_load_explicit(&g_last_instance, memory_order_acquire);
}

static void fc_add_session(XrSession session, struct fc_instance *inst) {
    pthread_mutex_lock(&g_table_lock);
    int added = 0;
    for (int i = 0; i < FC_MAX_SESSIONS; ++i) {
        if (atomic_load_explicit(&g_sessions[i].handle, memory_order_relaxed) == 0) {
            atomic_store_explicit(&g_sessions[i].instance, inst, memory_order_relaxed);
            atomic_store_explicit(&g_sessions[i].handle, fc_handle_bits_session(session), memory_order_release);
            added = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_table_lock);
    if (!added) {
        fc_log_kind(FC_LOG_TABLE_FULL, "session table full; untracked sessions use the latest instance");
    }
}

static void fc_remove_session(XrSession session) {
    const uint64_t key = fc_handle_bits_session(session);
    pthread_mutex_lock(&g_table_lock);
    for (int i = 0; i < FC_MAX_SESSIONS; ++i) {
        if (atomic_load_explicit(&g_sessions[i].handle, memory_order_relaxed) == key) {
            atomic_store_explicit(&g_sessions[i].handle, 0, memory_order_release);
            break;
        }
    }
    pthread_mutex_unlock(&g_table_lock);
}

// ---------------------------------------------------------------------------
// Intercepted functions.

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrGetInstanceProcAddr(XrInstance instance, const char *name,
                                                               PFN_xrVoidFunction *function);

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrDestroyInstance(XrInstance instance) {
    struct fc_instance *inst = fc_find_instance(instance);
    if (inst == NULL) {
        inst = atomic_load_explicit(&g_last_instance, memory_order_acquire);
        if (inst == NULL) {
            return XR_ERROR_HANDLE_INVALID;
        }
    }
    const XrResult result = inst->destroy_instance(instance);
    if (XR_SUCCEEDED(result) && atomic_load_explicit(&inst->handle, memory_order_relaxed) == fc_handle_bits_instance(instance)) {
        pthread_mutex_lock(&g_table_lock);
        // Destroying an instance destroys its sessions.
        for (int i = 0; i < FC_MAX_SESSIONS; ++i) {
            if (atomic_load_explicit(&g_sessions[i].instance, memory_order_relaxed) == inst) {
                atomic_store_explicit(&g_sessions[i].handle, 0, memory_order_release);
            }
        }
        atomic_store_explicit(&inst->handle, 0, memory_order_release);
        struct fc_instance *expected = inst;
        atomic_compare_exchange_strong(&g_last_instance, &expected, NULL);
        pthread_mutex_unlock(&g_table_lock);
    }
    return result;
}

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrCreateSession(XrInstance instance, const XrSessionCreateInfo *info,
                                                         XrSession *session) {
    struct fc_instance *inst = fc_find_instance(instance);
    if (inst == NULL) {
        inst = atomic_load_explicit(&g_last_instance, memory_order_acquire);
        if (inst == NULL) {
            return XR_ERROR_HANDLE_INVALID;
        }
    }
    const XrResult result = inst->create_session(instance, info, session);
    if (XR_SUCCEEDED(result)) {
        fc_add_session(*session, inst);
    }
    return result;
}

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrDestroySession(XrSession session) {
    struct fc_instance *inst = fc_find_session_instance(session);
    if (inst == NULL) {
        return XR_ERROR_HANDLE_INVALID;
    }
    const XrResult result = inst->destroy_session(session);
    if (XR_SUCCEEDED(result)) {
        fc_remove_session(session);
    }
    return result;
}

// OpenXR 1.1 xrLocateSpaces for instances the runtime created as 1.0.
static XRAPI_ATTR XrResult XRAPI_CALL fc_xrLocateSpaces(XrSession session, const XrSpacesLocateInfo *locateInfo,
                                                        XrSpaceLocations *spaceLocations) {
    if (locateInfo == NULL || spaceLocations == NULL || locateInfo->type != XR_TYPE_SPACES_LOCATE_INFO ||
        spaceLocations->type != XR_TYPE_SPACE_LOCATIONS || locateInfo->spaceCount == 0 || locateInfo->spaces == NULL ||
        spaceLocations->locationCount != locateInfo->spaceCount || spaceLocations->locations == NULL) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    XrSpaceVelocities *velocities = NULL;
    for (XrBaseOutStructure *s = (XrBaseOutStructure *)spaceLocations->next; s != NULL; s = s->next) {
        if (s->type == XR_TYPE_SPACE_VELOCITIES) {
            velocities = (XrSpaceVelocities *)s;
            break;
        }
    }
    if (velocities != NULL &&
        (velocities->velocityCount != locateInfo->spaceCount || velocities->velocities == NULL)) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    struct fc_instance *inst = fc_find_session_instance(session);
    if (inst == NULL) {
        return XR_ERROR_HANDLE_INVALID;
    }
    fc_log_kind(FC_LOG_LOCATE_SPACES, "xrLocateSpaces emulated with xrLocateSpace (%u spaces%s)",
                locateInfo->spaceCount, velocities != NULL ? ", with velocities" : "");

    for (uint32_t i = 0; i < locateInfo->spaceCount; ++i) {
        XrSpaceVelocity velocity = {.type = XR_TYPE_SPACE_VELOCITY};
        XrSpaceLocation location = {.type = XR_TYPE_SPACE_LOCATION};
        if (velocities != NULL) {
            location.next = &velocity;
        }
        const XrResult result = inst->locate_space(locateInfo->spaces[i], locateInfo->baseSpace, locateInfo->time, &location);
        if (XR_FAILED(result)) {
            return result;
        }
        spaceLocations->locations[i].locationFlags = location.locationFlags;
        spaceLocations->locations[i].pose = location.pose;
        if (velocities != NULL) {
            velocities->velocities[i].velocityFlags = velocity.velocityFlags;
            velocities->velocities[i].linearVelocity = velocity.linearVelocity;
            velocities->velocities[i].angularVelocity = velocity.angularVelocity;
        }
    }
    return XR_SUCCESS;
}

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrRequestDisplayRefreshRateFB(XrSession session, float displayRefreshRate) {
    struct fc_instance *inst = fc_find_session_instance(session);
    if (inst == NULL || inst->request_refresh_rate == NULL) {
        return XR_ERROR_HANDLE_INVALID;
    }
    const XrResult result = inst->request_refresh_rate(session, displayRefreshRate);
    if (result == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB) {
        fc_log_kind(FC_LOG_REFRESH_RATE, "refresh rate %.2f Hz refused by the runtime; keeping the current rate",
                    (double)displayRefreshRate);
        return XR_SUCCESS;
    }
    return result;
}

static int fc_is_path_error(XrResult r) { return r == XR_ERROR_PATH_UNSUPPORTED || r == XR_ERROR_PATH_INVALID; }

static void fc_path_string(struct fc_instance *inst, XrInstance instance, XrPath path, char *buf, uint32_t size) {
    uint32_t count = 0;
    if (inst->path_to_string == NULL || XR_FAILED(inst->path_to_string(instance, path, size, &count, buf))) {
        snprintf(buf, size, "<path 0x%llx>", (unsigned long long)path);
    }
}

// Replaces ".../input/grip_surface..." by ".../input/palm_ext..." in place
// (palm_ext is shorter). Returns 1 if the path contained grip_surface.
static int fc_map_grip_surface(char *path) {
    static const char from[] = "/input/grip_surface";
    static const char to[] = "/input/palm_ext";
    char *at = strstr(path, from);
    if (at == NULL) {
        return 0;
    }
    const size_t tail = strlen(at + sizeof(from) - 1);
    memcpy(at, to, sizeof(to) - 1);
    memmove(at + sizeof(to) - 1, at + sizeof(from) - 1, tail + 1);
    return 1;
}

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrAttachSessionActionSets(XrSession session,
                                                                   const XrSessionActionSetsAttachInfo *attachInfo) {
    struct fc_instance *inst = fc_find_session_instance(session);
    if (inst == NULL) {
        return XR_ERROR_HANDLE_INVALID;
    }
    const XrResult result = inst->attach_action_sets(session, attachInfo);
    if (XR_SUCCEEDED(result)) {
        atomic_store_explicit(&inst->attached, 1, memory_order_relaxed);
    }
    return result;
}

// Lowered instances: report the 1.1 core profile path the app suggested, not
// the extension's path the runtime knows it by.
static XRAPI_ATTR XrResult XRAPI_CALL fc_xrGetCurrentInteractionProfile(XrSession session, XrPath topLevelUserPath,
                                                                        XrInteractionProfileState *interactionProfile) {
    struct fc_instance *inst = fc_find_session_instance(session);
    if (inst == NULL) {
        return XR_ERROR_HANDLE_INVALID;
    }
    const XrResult result = inst->get_current_profile(session, topLevelUserPath, interactionProfile);
    if (XR_SUCCEEDED(result) && interactionProfile != NULL) {
        for (unsigned e = 0; e < FC_PROMOTED_COUNT; ++e) {
            if (inst->extension_profile[e] != XR_NULL_PATH &&
                interactionProfile->interactionProfile == inst->extension_profile[e]) {
                interactionProfile->interactionProfile = inst->core_profile[e];
            }
        }
    }
    return result;
}

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrSuggestInteractionProfileBindings(
    XrInstance instance, const XrInteractionProfileSuggestedBinding *suggestedBindings) {
    struct fc_instance *inst = fc_find_instance(instance);
    if (inst == NULL) {
        inst = atomic_load_explicit(&g_last_instance, memory_order_acquire);
        if (inst == NULL) {
            return XR_ERROR_HANDLE_INVALID;
        }
    }
    if (suggestedBindings == NULL || suggestedBindings->suggestedBindings == NULL ||
        suggestedBindings->countSuggestedBindings == 0) {
        return inst->suggest_bindings(instance, suggestedBindings);
    }

    const uint32_t count = suggestedBindings->countSuggestedBindings;
    XrInteractionProfileSuggestedBinding work = *suggestedBindings;
    XrActionSuggestedBinding *copy = NULL; // owned working copy, when modified
    char path[XR_MAX_PATH_LENGTH + 16];
    char profile[XR_MAX_PATH_LENGTH + 16];

    // 1. Lowered instances: 1.1 core profile paths -> the promoted extension's
    // profile path; 1.1 grip_surface -> XR_EXT_palm_pose palm_ext.
    if (inst->lowered) {
        for (unsigned e = 0; e < FC_PROMOTED_COUNT; ++e) {
            if (inst->core_profile[e] != XR_NULL_PATH && work.interactionProfile == inst->core_profile[e]) {
                work.interactionProfile = inst->extension_profile[e];
                fc_log_kind(FC_LOG_PROFILE_MAPPED, "mapped 1.1 profile %s to %s (%s)", k_core_profiles[e],
                            k_extension_profiles[e], k_promoted_extensions[e]);
            }
        }
        for (uint32_t i = 0; i < work.countSuggestedBindings; ++i) {
            const XrActionSuggestedBinding *b = &work.suggestedBindings[i];
            fc_path_string(inst, instance, b->binding, path, XR_MAX_PATH_LENGTH);
            if (strstr(path, "/input/grip_surface") == NULL) {
                continue;
            }
            if (copy == NULL) {
                copy = (XrActionSuggestedBinding *)malloc(sizeof(*copy) * count);
                if (copy == NULL) {
                    return XR_ERROR_OUT_OF_MEMORY;
                }
                memcpy(copy, suggestedBindings->suggestedBindings, sizeof(*copy) * count);
                work.suggestedBindings = copy;
            }
            XrPath mapped = XR_NULL_PATH;
            if ((inst->promoted & (1u << FC_EXT_PALM_POSE)) && fc_map_grip_surface(path) && inst->string_to_path != NULL &&
                XR_SUCCEEDED(inst->string_to_path(instance, path, &mapped))) {
                copy[i].binding = mapped;
                fc_log_kind(FC_LOG_GRIP_SURFACE_MAPPED, "mapped 1.1 grip_surface binding to %s", path);
            } else {
                fc_log_kind(FC_LOG_GRIP_SURFACE_DROPPED, "dropped 1.1 grip_surface binding %s (no XR_EXT_palm_pose)",
                            path);
                memmove(&copy[i], &copy[i + 1], sizeof(*copy) * (work.countSuggestedBindings - i - 1));
                --work.countSuggestedBindings;
                --i;
            }
        }
    }

    XrResult result = XR_SUCCESS;
    if (work.countSuggestedBindings > 0) {
        result = inst->suggest_bindings(instance, &work);
    }
    // After xrAttachSessionActionSets suggestions have no effect and the
    // app must see the runtime's error (normally ACTIONSETS_ALREADY_ATTACHED).
    if (work.countSuggestedBindings > 0 && atomic_load_explicit(&inst->attached, memory_order_relaxed)) {
        free(copy);
        return result;
    }
    if (work.countSuggestedBindings == 0 || !fc_is_path_error(result)) {
        if (work.countSuggestedBindings == 0) {
            fc_path_string(inst, instance, work.interactionProfile, profile, XR_MAX_PATH_LENGTH);
            fc_log_kind(FC_LOG_PROFILE_IGNORED, "no usable bindings left for %s; suggestion ignored", profile);
        }
        free(copy);
        return result;
    }

    // 2. The runtime refused a path: keep the bindings it accepts one by one.
    // (A suggestion replaces the previous one for the profile, so the final
    // call below leaves exactly the accepted set.)
    if (copy == NULL) {
        copy = (XrActionSuggestedBinding *)malloc(sizeof(*copy) * count);
        if (copy == NULL) {
            return XR_ERROR_OUT_OF_MEMORY;
        }
        memcpy(copy, suggestedBindings->suggestedBindings, sizeof(*copy) * count);
        work.suggestedBindings = copy;
    }
    const XrResult refused = result;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < work.countSuggestedBindings; ++i) {
        XrInteractionProfileSuggestedBinding single = work;
        single.countSuggestedBindings = 1;
        single.suggestedBindings = &copy[i];
        const XrResult r = inst->suggest_bindings(instance, &single);
        if (XR_SUCCEEDED(r)) {
            copy[kept++] = copy[i];
        } else if (fc_is_path_error(r)) {
            if (g_verbose) {
                fc_path_string(inst, instance, copy[i].binding, path, XR_MAX_PATH_LENGTH);
                fc_log("  refused binding %s (%d)", path, (int)r);
            }
        } else {
            free(copy);
            return r; // not a path problem: report it as the runtime did
        }
    }
    fc_path_string(inst, instance, work.interactionProfile, profile, XR_MAX_PATH_LENGTH);
    if (kept == 0) {
        fc_log_kind(FC_LOG_PROFILE_IGNORED, "interaction profile %s refused by the runtime (%d); suggestion ignored",
                    profile, (int)refused);
        result = XR_SUCCESS;
    } else {
        const uint32_t dropped = work.countSuggestedBindings - kept;
        work.countSuggestedBindings = kept;
        result = inst->suggest_bindings(instance, &work);
        fc_log_kind(FC_LOG_BINDINGS_DROPPED, "%s: dropped %u binding(s) the runtime refused, kept %u (%d)", profile,
                    dropped, kept, (int)result);
        if (fc_is_path_error(result)) {
            result = XR_SUCCESS;
        }
    }
    free(copy);
    return result;
}

// ---------------------------------------------------------------------------
// Instance creation.

static int fc_has_extension(const XrInstanceCreateInfo *info, const char *name) {
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        if (info->enabledExtensionNames[i] != NULL && strcmp(info->enabledExtensionNames[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

// Which promoted extensions a create info enables (bit e = k_promoted_extensions[e]).
static unsigned fc_promoted_mask(const XrInstanceCreateInfo *info) {
    unsigned mask = 0;
    for (unsigned e = 0; e < FC_PROMOTED_COUNT; ++e) {
        if (fc_has_extension(info, k_promoted_extensions[e])) {
            mask |= 1u << e;
        }
    }
    return mask;
}

// Which promoted extensions the runtime offers (bit e = k_promoted_extensions[e]).
static unsigned fc_runtime_promoted_extensions(PFN_xrGetInstanceProcAddr next_gipa) {
    PFN_xrEnumerateInstanceExtensionProperties enumerate = NULL;
    if (XR_FAILED(next_gipa(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction *)&enumerate)) ||
        enumerate == NULL) {
        return 0;
    }
    uint32_t count = 0;
    if (XR_FAILED(enumerate(NULL, 0, &count, NULL)) || count == 0) {
        return 0;
    }
    XrExtensionProperties *props = (XrExtensionProperties *)calloc(count, sizeof(*props));
    if (props == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i) {
        props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
    }
    unsigned mask = 0;
    if (XR_SUCCEEDED(enumerate(NULL, count, &count, props))) {
        for (uint32_t i = 0; i < count; ++i) {
            for (unsigned e = 0; e < FC_PROMOTED_COUNT; ++e) {
                if (strcmp(props[i].extensionName, k_promoted_extensions[e]) == 0) {
                    mask |= 1u << e;
                }
            }
        }
    }
    free(props);
    return mask;
}

static XrResult fc_create_lowered(const XrInstanceCreateInfo *info, const XrApiLayerCreateInfo *next_layer_info,
                                  PFN_xrCreateApiLayerInstance next_create, PFN_xrGetInstanceProcAddr next_gipa,
                                  XrInstance *instance, unsigned *promoted) {
    XrInstanceCreateInfo lowered = *info;
    lowered.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);

    const unsigned offered = fc_runtime_promoted_extensions(next_gipa);
    const char **names = NULL;
    unsigned added = 0;
    if (offered != 0) {
        names = (const char **)malloc(sizeof(*names) * (info->enabledExtensionCount + FC_PROMOTED_COUNT));
    }
    if (names != NULL) {
        for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
            names[i] = info->enabledExtensionNames[i];
        }
        for (unsigned e = 0; e < FC_PROMOTED_COUNT; ++e) {
            if ((offered & (1u << e)) && !fc_has_extension(info, k_promoted_extensions[e])) {
                names[info->enabledExtensionCount + added++] = k_promoted_extensions[e];
            }
        }
    }
    XrResult result;
    if (added > 0) {
        lowered.enabledExtensionCount = info->enabledExtensionCount + added;
        lowered.enabledExtensionNames = names;
        result = next_create(&lowered, next_layer_info, instance);
        if (XR_SUCCEEDED(result)) {
            *promoted = fc_promoted_mask(&lowered);
            char list[256] = "";
            for (unsigned i = 0; i < added; ++i) {
                strncat(list, i ? ", " : "", sizeof(list) - strlen(list) - 1);
                strncat(list, names[info->enabledExtensionCount + i], sizeof(list) - strlen(list) - 1);
            }
            fc_log_kind(FC_LOG_EXTRA_EXTENSIONS, "enabled 1.1-promoted extensions on the 1.0 instance: %s", list);
            free(names);
            return result;
        }
        fc_log_kind(FC_LOG_EXTRA_EXTENSIONS_REFUSED, "1.0 instance with promoted extensions failed (%d); retrying without",
                    (int)result);
        lowered.enabledExtensionCount = info->enabledExtensionCount;
        lowered.enabledExtensionNames = info->enabledExtensionNames;
    }
    free(names);
    result = next_create(&lowered, next_layer_info, instance);
    if (XR_SUCCEEDED(result)) {
        *promoted = fc_promoted_mask(&lowered);
    }
    return result;
}

static void fc_resolve(struct fc_instance *inst, XrInstance instance, const char *name, PFN_xrVoidFunction *out) {
    *out = NULL;
    if (XR_FAILED(inst->next_gipa(instance, name, out))) {
        *out = NULL;
    }
}

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrCreateApiLayerInstance(const XrInstanceCreateInfo *info,
                                                                  const XrApiLayerCreateInfo *layerInfo,
                                                                  XrInstance *instance) {
    if (info == NULL || instance == NULL || layerInfo == NULL ||
        layerInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO || layerInfo->nextInfo == NULL ||
        layerInfo->nextInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO ||
        strcmp(layerInfo->nextInfo->layerName, FC_LAYER_NAME) != 0 ||
        layerInfo->nextInfo->nextGetInstanceProcAddr == NULL || layerInfo->nextInfo->nextCreateApiLayerInstance == NULL) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    PFN_xrGetInstanceProcAddr next_gipa = layerInfo->nextInfo->nextGetInstanceProcAddr;
    PFN_xrCreateApiLayerInstance next_create = layerInfo->nextInfo->nextCreateApiLayerInstance;
    XrApiLayerCreateInfo next_layer_info = *layerInfo;
    next_layer_info.nextInfo = layerInfo->nextInfo->next;

    XrResult result = next_create(info, &next_layer_info, instance);
    int lowered = 0;
    unsigned promoted = 0;
    const XrVersion requested = info->applicationInfo.apiVersion;
    if (result == XR_ERROR_API_VERSION_UNSUPPORTED && !g_disabled && XR_VERSION_MAJOR(requested) == 1 &&
        XR_VERSION_MINOR(requested) >= 1) {
        result = fc_create_lowered(info, &next_layer_info, next_create, next_gipa, instance, &promoted);
        if (XR_SUCCEEDED(result)) {
            lowered = 1;
            fc_log_kind(FC_LOG_LOWERED, "runtime refused OpenXR %u.%u; instance created as OpenXR 1.0 (app '%s')",
                        (unsigned)XR_VERSION_MAJOR(requested), (unsigned)XR_VERSION_MINOR(requested),
                        info->applicationInfo.applicationName);
        } else {
            fc_log("OpenXR 1.0 retry failed too (%d)", (int)result);
        }
    } else if (XR_SUCCEEDED(result)) {
        promoted = fc_promoted_mask(info);
    }
    if (XR_FAILED(result)) {
        return result;
    }

    pthread_mutex_lock(&g_table_lock);
    struct fc_instance *inst = NULL;
    for (int i = 0; i < FC_MAX_INSTANCES; ++i) {
        if (atomic_load_explicit(&g_instances[i].handle, memory_order_relaxed) == 0) {
            inst = &g_instances[i];
            break;
        }
    }
    if (inst == NULL) {
        // Table full (the loaders allow one instance at a time, so this is
        // not expected): reuse the oldest slot rather than failing the app.
        fc_log_kind(FC_LOG_TABLE_FULL, "instance table full; reusing a slot");
        inst = &g_instances[0];
    }
    inst->lowered = lowered;
    inst->promoted = promoted;
    atomic_store_explicit(&inst->attached, 0, memory_order_relaxed);
    inst->next_gipa = next_gipa;
    fc_resolve(inst, *instance, "xrAttachSessionActionSets", (PFN_xrVoidFunction *)&inst->attach_action_sets);
    fc_resolve(inst, *instance, "xrGetCurrentInteractionProfile", (PFN_xrVoidFunction *)&inst->get_current_profile);
    fc_resolve(inst, *instance, "xrDestroyInstance", (PFN_xrVoidFunction *)&inst->destroy_instance);
    fc_resolve(inst, *instance, "xrCreateSession", (PFN_xrVoidFunction *)&inst->create_session);
    fc_resolve(inst, *instance, "xrDestroySession", (PFN_xrVoidFunction *)&inst->destroy_session);
    fc_resolve(inst, *instance, "xrLocateSpace", (PFN_xrVoidFunction *)&inst->locate_space);
    fc_resolve(inst, *instance, "xrSuggestInteractionProfileBindings", (PFN_xrVoidFunction *)&inst->suggest_bindings);
    fc_resolve(inst, *instance, "xrPathToString", (PFN_xrVoidFunction *)&inst->path_to_string);
    fc_resolve(inst, *instance, "xrStringToPath", (PFN_xrVoidFunction *)&inst->string_to_path);
    inst->request_refresh_rate = NULL;
    if (fc_has_extension(info, "XR_FB_display_refresh_rate")) {
        fc_resolve(inst, *instance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction *)&inst->request_refresh_rate);
    }
    for (unsigned e = 0; e < FC_PROMOTED_COUNT; ++e) {
        inst->core_profile[e] = XR_NULL_PATH;
        inst->extension_profile[e] = XR_NULL_PATH;
        if (lowered && (promoted & (1u << e)) && k_core_profiles[e] != NULL && inst->string_to_path != NULL &&
            (XR_FAILED(inst->string_to_path(*instance, k_core_profiles[e], &inst->core_profile[e])) ||
             XR_FAILED(inst->string_to_path(*instance, k_extension_profiles[e], &inst->extension_profile[e])))) {
            inst->core_profile[e] = XR_NULL_PATH;
            inst->extension_profile[e] = XR_NULL_PATH;
        }
    }
    atomic_store_explicit(&inst->handle, fc_handle_bits_instance(*instance), memory_order_release);
    atomic_store_explicit(&g_last_instance, inst, memory_order_release);
    pthread_mutex_unlock(&g_table_lock);
    return XR_SUCCESS;
}

// ---------------------------------------------------------------------------
// Dispatch.

static XRAPI_ATTR XrResult XRAPI_CALL fc_xrGetInstanceProcAddr(XrInstance instance, const char *name,
                                                               PFN_xrVoidFunction *function) {
    if (name == NULL || function == NULL) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (strcmp(name, "xrGetInstanceProcAddr") == 0) {
        *function = (PFN_xrVoidFunction)fc_xrGetInstanceProcAddr;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrCreateApiLayerInstance") == 0) {
        *function = (PFN_xrVoidFunction)fc_xrCreateApiLayerInstance;
        return XR_SUCCESS;
    }
    struct fc_instance *inst = fc_find_instance(instance);
    if (inst == NULL) {
        // XR_NULL_HANDLE (e.g. xrInitializeLoaderKHR forwarding) or an unknown
        // instance: ask the layer below if we know it, else decline.
        struct fc_instance *last = atomic_load_explicit(&g_last_instance, memory_order_acquire);
        if (last != NULL) {
            return last->next_gipa(instance, name, function);
        }
        *function = NULL;
        return instance == XR_NULL_HANDLE ? XR_ERROR_FUNCTION_UNSUPPORTED : XR_ERROR_HANDLE_INVALID;
    }

    const XrResult result = inst->next_gipa(instance, name, function);
    if (strncmp(name, "xr", 2) != 0) {
        return result;
    }
    const char *n = name + 2;
    if (g_disabled) {
        // Pass-through, but keep the instance table tidy.
        if (XR_SUCCEEDED(result) && *function != NULL && strcmp(n, "DestroyInstance") == 0 &&
            inst->destroy_instance != NULL) {
            *function = (PFN_xrVoidFunction)fc_xrDestroyInstance;
        }
        return result;
    }
    if (strcmp(n, "LocateSpaces") == 0) {
        if (inst->lowered) {
            *function = (PFN_xrVoidFunction)fc_xrLocateSpaces;
            return XR_SUCCESS;
        }
        return result;
    }
    if (XR_FAILED(result) || *function == NULL) {
        return result;
    }
    if (strcmp(n, "DestroyInstance") == 0 && inst->destroy_instance != NULL) {
        *function = (PFN_xrVoidFunction)fc_xrDestroyInstance;
    } else if (strcmp(n, "CreateSession") == 0 && inst->create_session != NULL) {
        *function = (PFN_xrVoidFunction)fc_xrCreateSession;
    } else if (strcmp(n, "DestroySession") == 0 && inst->destroy_session != NULL) {
        *function = (PFN_xrVoidFunction)fc_xrDestroySession;
    } else if (strcmp(n, "SuggestInteractionProfileBindings") == 0 && inst->suggest_bindings != NULL) {
        *function = (PFN_xrVoidFunction)fc_xrSuggestInteractionProfileBindings;
    } else if (strcmp(n, "AttachSessionActionSets") == 0 && inst->attach_action_sets != NULL) {
        *function = (PFN_xrVoidFunction)fc_xrAttachSessionActionSets;
    } else if (strcmp(n, "GetCurrentInteractionProfile") == 0 && inst->get_current_profile != NULL &&
               inst->lowered) {
        *function = (PFN_xrVoidFunction)fc_xrGetCurrentInteractionProfile;
    } else if (strcmp(n, "RequestDisplayRefreshRateFB") == 0) {
        if (inst->request_refresh_rate == NULL) {
            inst->request_refresh_rate = (PFN_xrRequestDisplayRefreshRateFB)*function;
        }
        *function = (PFN_xrVoidFunction)fc_xrRequestDisplayRefreshRateFB;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Loader negotiation (the only exported symbol).

FC_EXPORT XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo *loaderInfo,
                                                                            const char *layerName,
                                                                            XrNegotiateApiLayerRequest *apiLayerRequest) {
    if (loaderInfo == NULL || apiLayerRequest == NULL || loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION || loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo) ||
        apiLayerRequest->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
        apiLayerRequest->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
        apiLayerRequest->structSize != sizeof(XrNegotiateApiLayerRequest)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (layerName != NULL && strcmp(layerName, FC_LAYER_NAME) != 0) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
        loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION ||
        XR_VERSION_MAJOR(loaderInfo->maxApiVersion) < 1 || XR_VERSION_MAJOR(loaderInfo->minApiVersion) > 1) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    XrVersion api = XR_CURRENT_API_VERSION;
    if (api > loaderInfo->maxApiVersion) {
        api = loaderInfo->maxApiVersion;
    }
    fc_read_settings();
    apiLayerRequest->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    apiLayerRequest->layerApiVersion = api;
    apiLayerRequest->getInstanceProcAddr = fc_xrGetInstanceProcAddr;
    apiLayerRequest->createApiLayerInstance = fc_xrCreateApiLayerInstance;
    fc_log_kind(FC_LOG_LOADED, FC_LAYER_NAME " " FC_VERSION_STRING " loaded%s%s", g_disabled ? " (disabled: pass-through)" : "",
                g_verbose ? " (verbose)" : "");
    return XR_SUCCESS;
}
