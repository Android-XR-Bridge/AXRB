// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Feline Reintgen
//
// Test app for XR_APILAYER_AXRB_frame_compat against Monado (headless
// session). Requests OpenXR 1.1 and exercises xrLocateSpaces,
// xrSuggestInteractionProfileBindings and xrRequestDisplayRefreshRateFB.
//
// Usage: frame_compat_test [--report-only] [--expect-layer] [--expect-no-layer]
//   --report-only   print results, do not fail on non-success (baseline run)
//   --expect-layer  fail unless XR_APILAYER_AXRB_frame_compat is active

#define XR_USE_TIMESPEC
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

static int g_report_only;
static int g_failures;
static XrInstance g_instance;

static const char *res_str(XrResult r) {
    static char buf[XR_MAX_RESULT_STRING_SIZE];
    if (g_instance == XR_NULL_HANDLE || XR_FAILED(xrResultToString(g_instance, r, buf))) {
        snprintf(buf, sizeof(buf), "XrResult(%d)", (int)r);
    }
    return buf;
}

static void check(const char *what, XrResult r, XrResult expected) {
    const int ok = r == expected;
    printf("%s %-58s -> %s\n", ok ? "ok:  " : (g_report_only ? "info:" : "FAIL:"), what, res_str(r));
    if (!ok && !g_report_only) {
        ++g_failures;
    }
}

static void expect(const char *what, int condition) {
    printf("%s %s\n", condition ? "ok:  " : (g_report_only ? "info:" : "FAIL:"), what);
    if (!condition && !g_report_only) {
        ++g_failures;
    }
}

static XrPath path(const char *s) {
    XrPath p = XR_NULL_PATH;
    XrResult r = xrStringToPath(g_instance, s, &p);
    if (XR_FAILED(r)) {
        printf("FAIL: xrStringToPath(%s) -> %s\n", s, res_str(r));
        ++g_failures;
    }
    return p;
}

static int has_ext(const XrExtensionProperties *props, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; ++i) {
        if (strcmp(props[i].extensionName, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int pose_close(XrPosef a, XrPosef b) {
    const float e = 1e-4f;
    return fabsf(a.position.x - b.position.x) < e && fabsf(a.position.y - b.position.y) < e &&
           fabsf(a.position.z - b.position.z) < e && fabsf(a.orientation.x - b.orientation.x) < e &&
           fabsf(a.orientation.y - b.orientation.y) < e && fabsf(a.orientation.z - b.orientation.z) < e &&
           fabsf(a.orientation.w - b.orientation.w) < e;
}

int main(int argc, char **argv) {
    int expect_layer = 0, expect_no_layer = 0, strict_locate = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--report-only") == 0) g_report_only = 1;
        else if (strcmp(argv[i], "--expect-layer") == 0) expect_layer = 1;
        else if (strcmp(argv[i], "--expect-no-layer") == 0) expect_no_layer = 1;
        else if (strcmp(argv[i], "--strict-locate") == 0) strict_locate = 1;
    }

    // --- API layers -------------------------------------------------------
    uint32_t layer_count = 0;
    xrEnumerateApiLayerProperties(0, &layer_count, NULL);
    XrApiLayerProperties layers[16];
    for (uint32_t i = 0; i < 16; ++i) layers[i] = (XrApiLayerProperties){.type = XR_TYPE_API_LAYER_PROPERTIES};
    if (layer_count > 16) layer_count = 16;
    xrEnumerateApiLayerProperties(layer_count, &layer_count, layers);
    int layer_listed = 0;
    for (uint32_t i = 0; i < layer_count; ++i) {
        printf("layer: %s (spec %u.%u, impl %u)\n", layers[i].layerName, XR_VERSION_MAJOR(layers[i].specVersion),
               XR_VERSION_MINOR(layers[i].specVersion), layers[i].layerVersion);
        if (strcmp(layers[i].layerName, "XR_APILAYER_AXRB_frame_compat") == 0) layer_listed = 1;
    }
    if (expect_layer) expect("frame_compat layer listed", layer_listed);
    if (expect_no_layer) expect("frame_compat layer not listed (disabled)", !layer_listed);

    // --- Instance (OpenXR 1.1) -------------------------------------------
    uint32_t ext_count = 0;
    xrEnumerateInstanceExtensionProperties(NULL, 0, &ext_count, NULL);
    XrExtensionProperties *exts = calloc(ext_count, sizeof(*exts));
    for (uint32_t i = 0; i < ext_count; ++i) exts[i].type = XR_TYPE_EXTENSION_PROPERTIES;
    xrEnumerateInstanceExtensionProperties(NULL, ext_count, &ext_count, exts);
    const char *enable[4];
    uint32_t enable_count = 0;
    const int headless = has_ext(exts, ext_count, "XR_MND_headless");
    const int has_refresh = has_ext(exts, ext_count, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    const int has_timespec = has_ext(exts, ext_count, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
    if (headless) enable[enable_count++] = "XR_MND_headless";
    if (has_refresh) enable[enable_count++] = XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME;
    if (has_timespec) enable[enable_count++] = XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME;
    printf("extensions: XR_MND_headless=%d XR_FB_display_refresh_rate=%d XR_KHR_convert_timespec_time=%d "
           "XR_EXT_palm_pose=%d XR_META_touch_controller_plus=%d\n",
           headless, has_refresh, has_timespec, has_ext(exts, ext_count, "XR_EXT_palm_pose"),
           has_ext(exts, ext_count, "XR_META_touch_controller_plus"));
    if (!headless) {
        printf("FAIL: runtime lacks XR_MND_headless\n");
        return 1;
    }

    XrInstanceCreateInfo ici = {.type = XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy(ici.applicationInfo.applicationName, "frame_compat_test");
    strcpy(ici.applicationInfo.engineName, "none");
    ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 1, 47);
    ici.enabledExtensionCount = enable_count;
    ici.enabledExtensionNames = enable;
    XrResult r = xrCreateInstance(&ici, &g_instance);
    check("xrCreateInstance(apiVersion 1.1.47)", r, XR_SUCCESS);
    if (XR_FAILED(r)) return 1;
    XrInstanceProperties iprops = {.type = XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(g_instance, &iprops);
    printf("runtime: %s %u.%u.%u\n", iprops.runtimeName, XR_VERSION_MAJOR(iprops.runtimeVersion),
           XR_VERSION_MINOR(iprops.runtimeVersion), XR_VERSION_PATCH(iprops.runtimeVersion));

    // 1.1 lookups.
    PFN_xrLocateSpaces locate_spaces = NULL;
    r = xrGetInstanceProcAddr(g_instance, "xrLocateSpaces", (PFN_xrVoidFunction *)&locate_spaces);
    check("xrGetInstanceProcAddr(xrLocateSpaces)", r, XR_SUCCESS);
    PFN_xrVoidFunction unknown = NULL;
    r = xrGetInstanceProcAddr(g_instance, "xrDefinitelyNotAFunctionAXRB", &unknown);
    check("xrGetInstanceProcAddr(unknown function)", r, XR_ERROR_FUNCTION_UNSUPPORTED);

    // --- System / headless session --------------------------------------
    XrSystemGetInfo sgi = {.type = XR_TYPE_SYSTEM_GET_INFO, .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId system = XR_NULL_SYSTEM_ID;
    check("xrGetSystem", xrGetSystem(g_instance, &sgi, &system), XR_SUCCESS);
    XrSessionCreateInfo sci = {.type = XR_TYPE_SESSION_CREATE_INFO, .systemId = system};
    XrSession session = XR_NULL_HANDLE;
    r = xrCreateSession(g_instance, &sci, &session);
    check("xrCreateSession (headless)", r, XR_SUCCESS);
    if (XR_FAILED(r)) return 1;

    // --- Actions and interaction profiles -------------------------------
    XrActionSetCreateInfo asci = {.type = XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(asci.actionSetName, "test");
    strcpy(asci.localizedActionSetName, "Test");
    XrActionSet action_set;
    check("xrCreateActionSet", xrCreateActionSet(g_instance, &asci, &action_set), XR_SUCCESS);
    XrPath hands[2] = {path("/user/hand/left"), path("/user/hand/right")};
    XrAction aim, grip, trigger, select;
    struct { XrAction *out; const char *name; XrActionType type; } defs[] = {
        {&aim, "aim", XR_ACTION_TYPE_POSE_INPUT},
        {&grip, "grip", XR_ACTION_TYPE_POSE_INPUT},
        {&trigger, "trigger", XR_ACTION_TYPE_FLOAT_INPUT},
        {&select, "select", XR_ACTION_TYPE_BOOLEAN_INPUT},
    };
    for (unsigned i = 0; i < sizeof(defs) / sizeof(defs[0]); ++i) {
        XrActionCreateInfo aci = {.type = XR_TYPE_ACTION_CREATE_INFO, .actionType = defs[i].type,
                                  .countSubactionPaths = 2, .subactionPaths = hands};
        strcpy(aci.actionName, defs[i].name);
        strcpy(aci.localizedActionName, defs[i].name);
        check("xrCreateAction", xrCreateAction(action_set, &aci, defs[i].out), XR_SUCCESS);
    }

    XrActionSuggestedBinding plus[] = {
        {aim, path("/user/hand/left/input/aim/pose")},
        {aim, path("/user/hand/right/input/aim/pose")},
        {grip, path("/user/hand/left/input/grip/pose")},
        {grip, path("/user/hand/right/input/grip/pose")},
        {trigger, path("/user/hand/left/input/trigger/value")},
        {trigger, path("/user/hand/right/input/trigger/value")},
        {trigger, path("/user/hand/right/input/trigger/curl_meta")},
    };
    XrInteractionProfileSuggestedBinding sb = {.type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path("/interaction_profiles/meta/touch_plus_controller");
    sb.countSuggestedBindings = sizeof(plus) / sizeof(plus[0]);
    sb.suggestedBindings = plus;
    check("suggest /interaction_profiles/meta/touch_plus_controller", xrSuggestInteractionProfileBindings(g_instance, &sb),
          XR_SUCCESS);

    XrActionSuggestedBinding pro[] = {
        {aim, path("/user/hand/left/input/aim/pose")},
        {trigger, path("/user/hand/left/input/trigger/value")},
    };
    sb.interactionProfile = path("/interaction_profiles/meta/touch_pro_controller");
    sb.countSuggestedBindings = 2;
    sb.suggestedBindings = pro;
    check("suggest /interaction_profiles/meta/touch_pro_controller", xrSuggestInteractionProfileBindings(g_instance, &sb),
          XR_SUCCESS);

    XrActionSuggestedBinding touch[] = {
        {aim, path("/user/hand/left/input/aim/pose")},
        {aim, path("/user/hand/right/input/aim/pose")},
        {grip, path("/user/hand/left/input/grip_surface/pose")}, // OpenXR 1.1 only
        {grip, path("/user/hand/right/input/grip_surface/pose")},
        {trigger, path("/user/hand/left/input/trigger/value")},
        {trigger, path("/user/hand/right/input/trigger/value")},
        {select, path("/user/hand/right/input/a/click")},
    };
    sb.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    sb.countSuggestedBindings = sizeof(touch) / sizeof(touch[0]);
    sb.suggestedBindings = touch;
    check("suggest oculus/touch_controller (with 1.1 grip_surface)", xrSuggestInteractionProfileBindings(g_instance, &sb),
          XR_SUCCESS);

    XrActionSuggestedBinding simple[] = {
        {select, path("/user/hand/left/input/select/click")},
        {select, path("/user/hand/left/input/bogus_component/click")}, // unknown component
        {aim, path("/user/hand/left/input/aim/pose")},
    };
    sb.interactionProfile = path("/interaction_profiles/khr/simple_controller");
    sb.countSuggestedBindings = 3;
    sb.suggestedBindings = simple;
    check("suggest khr/simple_controller (with a bogus component)", xrSuggestInteractionProfileBindings(g_instance, &sb),
          XR_SUCCESS);

    XrSessionActionSetsAttachInfo attach = {.type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, .countActionSets = 1,
                                            .actionSets = &action_set};
    check("xrAttachSessionActionSets", xrAttachSessionActionSets(session, &attach), XR_SUCCESS);
    sb.interactionProfile = path("/interaction_profiles/meta/touch_plus_controller");
    sb.countSuggestedBindings = 2;
    sb.suggestedBindings = plus;
    // After attach the runtime's error must reach the app (Monado checks the
    // attach state first; the Frame simulation refuses the profile first).
    r = xrSuggestInteractionProfileBindings(g_instance, &sb);
    printf("      suggest after attach -> %s\n", res_str(r));
    expect("suggest after attach returns the runtime's error, not XR_SUCCESS",
           r == XR_ERROR_ACTIONSETS_ALREADY_ATTACHED || r == XR_ERROR_PATH_UNSUPPORTED);

    // --- Begin the session if the runtime gets it ready ------------------
    for (int tries = 0; tries < 100; ++tries) {
        XrEventDataBuffer ev = {.type = XR_TYPE_EVENT_DATA_BUFFER};
        if (xrPollEvent(g_instance, &ev) == XR_SUCCESS) {
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
                ((XrEventDataSessionStateChanged *)&ev)->state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo sbi = {.type = XR_TYPE_SESSION_BEGIN_INFO,
                                          .primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
                check("xrBeginSession", xrBeginSession(session, &sbi), XR_SUCCESS);
                break;
            }
            continue;
        }
        struct timespec ts = {0, 20 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }

    // --- Spaces ---------------------------------------------------------
    XrSpace spaces[4];
    uint32_t space_count = 0;
    const XrReferenceSpaceType ref_types[] = {XR_REFERENCE_SPACE_TYPE_VIEW, XR_REFERENCE_SPACE_TYPE_LOCAL};
    for (unsigned i = 0; i < 2; ++i) {
        XrReferenceSpaceCreateInfo rsci = {.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO, .referenceSpaceType = ref_types[i],
                                           .poseInReferenceSpace = {.orientation = {0, 0, 0, 1}}};
        check("xrCreateReferenceSpace", xrCreateReferenceSpace(session, &rsci, &spaces[space_count++]), XR_SUCCESS);
    }
    XrActionSpaceCreateInfo asi = {.type = XR_TYPE_ACTION_SPACE_CREATE_INFO, .action = aim, .subactionPath = hands[0],
                                   .poseInActionSpace = {.orientation = {0, 0, 0, 1}}};
    check("xrCreateActionSpace(aim, left)", xrCreateActionSpace(session, &asi, &spaces[space_count++]), XR_SUCCESS);
    XrReferenceSpaceCreateInfo base_ci = {.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO,
                                          .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE,
                                          .poseInReferenceSpace = {.orientation = {0, 0, 0, 1}}};
    XrSpace base;
    if (XR_FAILED(xrCreateReferenceSpace(session, &base_ci, &base))) {
        base_ci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        xrCreateReferenceSpace(session, &base_ci, &base);
    }

    XrTime time = 0;
    if (has_timespec) {
        PFN_xrConvertTimespecTimeToTimeKHR convert = NULL;
        xrGetInstanceProcAddr(g_instance, "xrConvertTimespecTimeToTimeKHR", (PFN_xrVoidFunction *)&convert);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (convert) convert(g_instance, &now, &time);
    }
    if (time == 0) time = 1;

    if (locate_spaces != NULL) {
        XrSpaceLocationData data[4];
        XrSpaceVelocityData vel[4];
        memset(data, 0x5a, sizeof(data));
        memset(vel, 0x5a, sizeof(vel));
        XrSpaceVelocities velocities = {.type = XR_TYPE_SPACE_VELOCITIES, .velocityCount = space_count, .velocities = vel};
        XrSpaceLocations locs = {.type = XR_TYPE_SPACE_LOCATIONS, .next = &velocities, .locationCount = space_count,
                                 .locations = data};
        XrSpacesLocateInfo li = {.type = XR_TYPE_SPACES_LOCATE_INFO, .baseSpace = base, .time = time,
                                 .spaceCount = space_count, .spaces = spaces};
        check("xrLocateSpaces(VIEW, LOCAL, aim/left) with velocities", locate_spaces(session, &li, &locs), XR_SUCCESS);
        int same = 1;
        for (uint32_t i = 0; i < space_count; ++i) {
            XrSpaceVelocity v = {.type = XR_TYPE_SPACE_VELOCITY};
            XrSpaceLocation l = {.type = XR_TYPE_SPACE_LOCATION, .next = &v};
            xrLocateSpace(spaces[i], base, time, &l);
            printf("      space %u: xrLocateSpaces flags 0x%llx pos (%.3f %.3f %.3f) rot (%.3f %.3f %.3f %.3f) vflags 0x%llx\n",
                   i, (unsigned long long)data[i].locationFlags, data[i].pose.position.x, data[i].pose.position.y,
                   data[i].pose.position.z, data[i].pose.orientation.x, data[i].pose.orientation.y,
                   data[i].pose.orientation.z, data[i].pose.orientation.w, (unsigned long long)vel[i].velocityFlags);
            printf("      space %u: xrLocateSpace  flags 0x%llx pos (%.3f %.3f %.3f) rot (%.3f %.3f %.3f %.3f) vflags 0x%llx\n",
                   i, (unsigned long long)l.locationFlags, l.pose.position.x, l.pose.position.y, l.pose.position.z,
                   l.pose.orientation.x, l.pose.orientation.y, l.pose.orientation.z, l.pose.orientation.w,
                   (unsigned long long)v.velocityFlags);
            if (l.locationFlags != data[i].locationFlags || v.velocityFlags != vel[i].velocityFlags ||
                ((l.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && !pose_close(l.pose, data[i].pose))) {
                same = 0;
            }
        }
        // Only strict when the layer emulates xrLocateSpaces: Monado 25's own
        // xrLocateSpaces reports VIEW unlocated where xrLocateSpace locates it.
        const int saved = g_report_only;
        if (!strict_locate) g_report_only = 1;
        expect("xrLocateSpaces matches xrLocateSpace per space (flags, poses, velocity flags)", same);
        expect("VIEW space located (orientation valid)",
               (data[0].locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0);
        g_report_only = saved;

        XrSpaceLocations no_vel = {.type = XR_TYPE_SPACE_LOCATIONS, .locationCount = space_count, .locations = data};
        check("xrLocateSpaces without velocities", locate_spaces(session, &li, &no_vel), XR_SUCCESS);
        XrSpaceLocations bad = {.type = XR_TYPE_SPACE_LOCATIONS, .locationCount = space_count - 1, .locations = data};
        check("xrLocateSpaces with locationCount != spaceCount", locate_spaces(session, &li, &bad),
              XR_ERROR_VALIDATION_FAILURE);
    }

    // --- Refresh rate ---------------------------------------------------
    if (has_refresh) {
        PFN_xrEnumerateDisplayRefreshRatesFB enum_rates = NULL;
        PFN_xrGetDisplayRefreshRateFB get_rate = NULL;
        PFN_xrRequestDisplayRefreshRateFB request_rate = NULL;
        xrGetInstanceProcAddr(g_instance, "xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction *)&enum_rates);
        xrGetInstanceProcAddr(g_instance, "xrGetDisplayRefreshRateFB", (PFN_xrVoidFunction *)&get_rate);
        xrGetInstanceProcAddr(g_instance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction *)&request_rate);
        float rates[16];
        uint32_t nrates = 0;
        enum_rates(session, 16, &nrates, rates);
        printf("      refresh rates:");
        for (uint32_t i = 0; i < nrates; ++i) printf(" %.2f", rates[i]);
        float before = 0, after = 0;
        get_rate(session, &before);
        printf("; current %.2f\n", before);
        check("xrRequestDisplayRefreshRateFB(120 Hz)", request_rate(session, 120.0f), XR_SUCCESS);
        check("xrRequestDisplayRefreshRateFB(current rate)", request_rate(session, before), XR_SUCCESS);
        get_rate(session, &after);
        expect("refresh rate unchanged after refused request", fabsf(after - before) < 0.01f);
    }

    for (uint32_t i = 0; i < space_count; ++i) xrDestroySpace(spaces[i]);
    xrDestroySpace(base);
    check("xrDestroySession", xrDestroySession(session), XR_SUCCESS);
    check("xrDestroyInstance", xrDestroyInstance(g_instance), XR_SUCCESS);
    g_instance = XR_NULL_HANDLE;
    free(exts);
    printf("%s (%d failure(s))\n", g_failures ? "TEST FAILED" : "TEST PASSED", g_failures);
    return g_failures ? 1 : 0;
}
