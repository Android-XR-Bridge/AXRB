// Meta's libraries as an unpatched app's native code uses them: an arm64
// library that the runtime loads with the XR module, on the headless OpenXR
// runtime (tools/nullxr). test_xr.py builds and runs it. The first argument
// of the entry point's caller is not used; AXRB_XR_CASE selects what the PC's
// runtime was set up to lack.
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <string>
#include <vector>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

static int failures = 0;
#define CHECK(x) \
    do { \
        if (!(x)) { \
            ++failures; \
            printf("FAIL %d: %s\n", __LINE__, #x); \
        } \
    } while (0)

static PFN_xrGetInstanceProcAddr gipa;
template <class T>
static T get(XrInstance instance, const char* name) {
    PFN_xrVoidFunction fn = nullptr;
    return XR_SUCCEEDED(gipa(instance, name, &fn)) ? reinterpret_cast<T>(fn) : nullptr;
}
#define XR(instance, name) get<PFN_##name>(instance, #name)

static void sleep_ms(int ms) {
    timespec t{ms / 1000, ms % 1000 * 1000000};
    nanosleep(&t, nullptr);
}

// The sonames resolve without a file, and a loader of the app's own can negotiate.
static void libraries() {
    for (const char* name : {"libopenxr_loader.so", "libopenxr_forwardloader.so", "libovrplatformloader.so", "libvrapi.so"}) {
        void* library = dlopen(name, RTLD_NOW);
        if (!library) printf("%s: %s\n", name, dlerror());
        CHECK(library);
    }
    void* runtime = dlopen("/system/lib64/libaxrb_openxr_runtime.so", RTLD_NOW);
    CHECK(runtime);
    auto negotiate = reinterpret_cast<PFN_xrNegotiateLoaderRuntimeInterface>(dlsym(runtime, "xrNegotiateLoaderRuntimeInterface"));
    CHECK(negotiate);
    if (!negotiate) return;
    XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(XrNegotiateLoaderInfo), 1, 1,
                                 XR_MAKE_VERSION(1, 0, 0), XR_MAKE_VERSION(1, 0, 0xffffffff)};
    XrNegotiateRuntimeRequest request{XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST, XR_RUNTIME_INFO_STRUCT_VERSION, sizeof(XrNegotiateRuntimeRequest)};
    CHECK(negotiate(&loader, &request) == XR_SUCCESS);
    CHECK(request.runtimeInterfaceVersion == 1 && XR_VERSION_MAJOR(request.runtimeApiVersion) == 1 && request.runtimeApiVersion <= loader.maxApiVersion);
    PFN_xrVoidFunction create = nullptr;
    CHECK(request.getInstanceProcAddr && request.getInstanceProcAddr(XR_NULL_HANDLE, "xrCreateInstance", &create) == XR_SUCCESS && create);
    loader.minInterfaceVersion = loader.maxInterfaceVersion = 2;
    CHECK(negotiate(&loader, &request) == XR_ERROR_INITIALIZATION_FAILED);
    CHECK(negotiate(nullptr, &request) == XR_ERROR_INITIALIZATION_FAILED);
}

static void openxr(bool hands) {
    gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(dlopen("libopenxr_loader.so", RTLD_NOW), "xrGetInstanceProcAddr"));
    CHECK(gipa);
    if (!gipa) return;
    uint32_t n = 0;
    auto enumerate = XR(XR_NULL_HANDLE, xrEnumerateInstanceExtensionProperties);
    CHECK(enumerate(nullptr, 0, &n, nullptr) == XR_SUCCESS);
    std::vector<XrExtensionProperties> list(n, {XR_TYPE_EXTENSION_PROPERTIES});
    CHECK(enumerate(nullptr, n, &n, list.data()) == XR_SUCCESS);
    auto has = [&](const char* name) {
        int found = 0;
        for (auto& e : list) found += !strcmp(e.extensionName, name);
        return found;
    };
    std::vector<const char*> wanted = {"XR_FB_haptic_pcm", "XR_FB_haptic_amplitude_envelope", "XR_FB_color_space", "XR_FB_display_refresh_rate",
                                       "XR_EXT_performance_settings", "XR_EXT_hand_tracking", "XR_FB_passthrough", "XR_FB_foveation"};
    if (hands)
        for (const char* name : {"XR_FB_hand_tracking_aim", "XR_FB_hand_tracking_mesh", "XR_FB_hand_tracking_capsules", "XR_EXT_hand_tracking_data_source"})
            wanted.push_back(name);
    else CHECK(has("XR_FB_hand_tracking_aim") == 0);
    for (const char* name : wanted) {
        if (has(name) != 1) printf("%s: listed %d times\n", name, has(name));
        CHECK(has(name) == 1);
    }

    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy(info.applicationInfo.applicationName, "meta libraries test");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    info.enabledExtensionCount = wanted.size();
    info.enabledExtensionNames = wanted.data();
    XrInstance instance = XR_NULL_HANDLE;
    CHECK(XR(XR_NULL_HANDLE, xrCreateInstance)(&info, &instance) == XR_SUCCESS);
    if (!instance) return;

    XrSystemGetInfo want{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId system = 0;
    CHECK(XR(instance, xrGetSystem)(instance, &want, &system) == XR_SUCCESS);
    // The answers start as garbage, as in apps that do not clear them.
    XrSystemBodyTrackingPropertiesFB body{XR_TYPE_SYSTEM_BODY_TRACKING_PROPERTIES_FB, nullptr, 0xdeadbeef};
    XrSystemPassthroughPropertiesFB passthrough{XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB, &body, 0xdeadbeef};
    XrSystemColorSpacePropertiesFB color{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB, &passthrough, XR_COLOR_SPACE_MAX_ENUM_FB};
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &color};
    CHECK(XR(instance, xrGetSystemProperties)(instance, system, &properties) == XR_SUCCESS);
    CHECK(!body.supportsBodyTracking && !passthrough.supportsPassthrough && color.colorSpace == XR_COLOR_SPACE_REC709_FB);
    CHECK(properties.next == &color && color.next == &passthrough && passthrough.next == &body);

    // No session: that takes a graphics device, and these commands do not look at it.
    const XrSession session = XR_NULL_HANDLE;
    XrPassthroughCreateInfoFB pass{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
    XrPassthroughFB no_pass = XR_NULL_HANDLE;
    auto create_passthrough = XR(instance, xrCreatePassthroughFB);
    CHECK(create_passthrough && create_passthrough(session, &pass, &no_pass) == XR_ERROR_FEATURE_UNSUPPORTED);
    CHECK(XR(instance, xrPassthroughStartFB)(no_pass) == XR_ERROR_HANDLE_INVALID);
    CHECK(!XR(instance, xrCreateBodyTrackerFB));  // not offered: no command

    float rate = 0;
    CHECK(XR(instance, xrGetDisplayRefreshRateFB)(session, &rate) == XR_SUCCESS && rate == 90.0f);
    CHECK(XR(instance, xrEnumerateDisplayRefreshRatesFB)(session, 0, &n, nullptr) == XR_SUCCESS && n == 1);
    CHECK(XR(instance, xrRequestDisplayRefreshRateFB)(session, 90.0f) == XR_SUCCESS);
    CHECK(XR(instance, xrRequestDisplayRefreshRateFB)(session, 120.0f) == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    XrColorSpaceFB spaces[8];
    CHECK(XR(instance, xrEnumerateColorSpacesFB)(session, 8, &n, spaces) == XR_SUCCESS && n == 2);
    CHECK(XR(instance, xrSetColorSpaceFB)(session, spaces[0]) == XR_SUCCESS);
    CHECK(XR(instance, xrSetColorSpaceFB)(session, XR_COLOR_SPACE_P3_FB) == XR_ERROR_COLOR_SPACE_UNSUPPORTED_FB);
    auto performance = XR(instance, xrPerfSettingsSetPerformanceLevelEXT);
    CHECK(performance(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_BOOST_EXT) == XR_SUCCESS);
    CHECK(performance(session, static_cast<XrPerfSettingsDomainEXT>(9), XR_PERF_SETTINGS_LEVEL_BOOST_EXT) == XR_ERROR_VALIDATION_FAILURE);

    XrHandTrackerCreateInfoEXT hand{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr, XR_HAND_RIGHT_EXT, XR_HAND_JOINT_SET_DEFAULT_EXT};
    XrHandTrackerEXT tracker = XR_NULL_HANDLE;
    const XrResult made = XR(instance, xrCreateHandTrackerEXT)(session, &hand, &tracker);
    if (!hands) {
        CHECK(made == XR_ERROR_FEATURE_UNSUPPORTED);
    } else {
        CHECK(made == XR_SUCCESS);
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
        XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
        XrHandTrackingScaleFB scale{XR_TYPE_HAND_TRACKING_SCALE_FB, &aim};
        XrHandTrackingCapsulesStateFB capsules{XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB, &scale};
        XrHandTrackingDataSourceStateEXT source{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT, &capsules};
        XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &source, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, joints};
        XrHandJointsLocateInfoEXT locate{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        CHECK(XR(instance, xrLocateHandJointsEXT)(tracker, &locate, &locations) == XR_SUCCESS);
        CHECK(locations.next == &source && source.next == &capsules && capsules.next == &scale && scale.next == &aim);
        CHECK(source.isActive && source.dataSource == XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT && scale.sensorOutput == 1);
        CHECK(capsules.capsules[0].radius > 0.01f && capsules.capsules[0].points[0].y > 1.2f && capsules.capsules[11].joint == XR_HAND_JOINT_MIDDLE_INTERMEDIATE_EXT);
        XrHandTrackingMeshFB mesh{XR_TYPE_HAND_TRACKING_MESH_FB};
        auto get_mesh = XR(instance, xrGetHandMeshFB);
        CHECK(get_mesh(tracker, &mesh) == XR_SUCCESS && mesh.jointCountOutput == XR_HAND_JOINT_COUNT_EXT && mesh.vertexCountOutput && mesh.indexCountOutput % 3 == 0);
        std::vector<XrPosef> bind(mesh.jointCountOutput);
        std::vector<float> radii(mesh.jointCountOutput);
        std::vector<XrHandJointEXT> parents(mesh.jointCountOutput);
        std::vector<XrVector3f> positions(mesh.vertexCountOutput), normals(mesh.vertexCountOutput);
        std::vector<XrVector2f> uvs(mesh.vertexCountOutput);
        std::vector<XrVector4sFB> blend(mesh.vertexCountOutput);
        std::vector<XrVector4f> weights(mesh.vertexCountOutput);
        std::vector<int16_t> indices(mesh.indexCountOutput);
        mesh.jointCapacityInput = bind.size(), mesh.vertexCapacityInput = positions.size(), mesh.indexCapacityInput = indices.size() - 1;
        mesh.jointBindPoses = bind.data(), mesh.jointRadii = radii.data(), mesh.jointParents = parents.data();
        mesh.vertexPositions = positions.data(), mesh.vertexNormals = normals.data(), mesh.vertexUVs = uvs.data();
        mesh.vertexBlendIndices = blend.data(), mesh.vertexBlendWeights = weights.data(), mesh.indices = indices.data();
        CHECK(get_mesh(tracker, &mesh) == XR_ERROR_SIZE_INSUFFICIENT);
        mesh.indexCapacityInput = indices.size();
        CHECK(get_mesh(tracker, &mesh) == XR_SUCCESS);
        // A right hand, palm down and pointing ahead: the thumb is on the left. Every vertex is near its joint.
        CHECK(bind[XR_HAND_JOINT_THUMB_TIP_EXT].position.x < -0.03f && bind[XR_HAND_JOINT_MIDDLE_TIP_EXT].position.z < -0.15f);
        CHECK(parents[XR_HAND_JOINT_INDEX_TIP_EXT] == XR_HAND_JOINT_INDEX_DISTAL_EXT && parents[XR_HAND_JOINT_LITTLE_METACARPAL_EXT] == XR_HAND_JOINT_WRIST_EXT);
        bool attached = true;
        for (size_t i = 0; i < positions.size(); ++i) {
            const XrVector3f j = bind[blend[i].x].position;
            const float dx = positions[i].x - j.x, dy = positions[i].y - j.y, dz = positions[i].z - j.z;
            attached &= dx * dx + dy * dy + dz * dz < 0.14f * 0.14f && weights[i].x == 1;
        }
        for (int16_t i : indices) attached &= i >= 0 && static_cast<size_t>(i) < positions.size();
        CHECK(attached);
        CHECK((aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) && (aim.status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB));
        CHECK(!(aim.status & XR_HAND_TRACKING_AIM_RING_PINCHING_BIT_FB) && aim.pinchStrengthIndex == 1.0f && aim.aimPose.position.x > 0.1f);
    }

    XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(set_info.actionSetName, "test");
    strcpy(set_info.localizedActionSetName, "test");
    XrActionSet set = XR_NULL_HANDLE;
    CHECK(XR(instance, xrCreateActionSet)(instance, &set_info, &set) == XR_SUCCESS);
    XrActionCreateInfo action_info{XR_TYPE_ACTION_CREATE_INFO};
    strcpy(action_info.actionName, "buzz");
    strcpy(action_info.localizedActionName, "buzz");
    action_info.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
    XrAction action = XR_NULL_HANDLE;
    CHECK(XR(instance, xrCreateAction)(set, &action_info, &action) == XR_SUCCESS);
    XrHapticActionInfo target{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, action, XR_NULL_PATH};
    XrDevicePcmSampleRateStateFB state{XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB};
    CHECK(XR(instance, xrGetDeviceSampleRateFB)(session, &target, &state) == XR_SUCCESS && state.sampleRate > 0);
    auto apply = XR(instance, xrApplyHapticFeedback);
    // test_xr.py looks for these strengths among what reached the PC's runtime.
    const float envelope[] = {1.0f, 0.25f};
    XrHapticAmplitudeEnvelopeVibrationFB shaped{XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB, nullptr, 80000000, 2, envelope};
    CHECK(apply(session, &target, reinterpret_cast<XrHapticBaseHeader*>(&shaped)) == XR_SUCCESS);
    sleep_ms(200);
    std::vector<float> wave(5000);
    for (size_t i = 0; i < wave.size(); ++i) wave[i] = i % 2 ? 0.5f : -0.5f;
    uint32_t consumed = 0;
    XrHapticPcmVibrationFB pcm{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, 5000, wave.data(), 2000.0f, XR_FALSE, &consumed};
    CHECK(apply(session, &target, reinterpret_cast<XrHapticBaseHeader*>(&pcm)) == XR_SUCCESS && consumed == XR_MAX_HAPTIC_PCM_BUFFER_SIZE_FB);
    pcm.append = XR_TRUE;
    CHECK(apply(session, &target, reinterpret_cast<XrHapticBaseHeader*>(&pcm)) == XR_SUCCESS && consumed < 1000);  // full
    CHECK(XR(instance, xrStopHapticFeedback)(session, &target) == XR_SUCCESS);
    CHECK(XR(instance, xrDestroyAction)(action) == XR_SUCCESS);
    CHECK(XR(instance, xrDestroyActionSet)(set) == XR_SUCCESS);
    CHECK(XR(instance, xrDestroyInstance)(instance) == XR_SUCCESS);
}

// Meta's documented loop: a request, then messages until there are none
// (developers.meta.com, "Requests and Messages").
static void platform() {
    void* library = dlopen("libovrplatformloader.so", RTLD_NOW);
    auto request = reinterpret_cast<uint64_t (*)()>(dlsym(library, "ovr_User_GetLoggedInUserFriends"));
    auto pop = reinterpret_cast<void* (*)()>(dlsym(library, "ovr_PopMessage"));
    auto is_error = reinterpret_cast<bool (*)(void*)>(dlsym(library, "ovr_Message_IsError"));
    auto id_of = reinterpret_cast<uint64_t (*)(void*)>(dlsym(library, "ovr_Message_GetRequestID"));
    auto release = reinterpret_cast<void (*)(void*)>(dlsym(library, "ovr_FreeMessage"));
    CHECK(request && pop && is_error && id_of && release);
    if (!request || !pop || !is_error || !id_of || !release) return;
    const uint64_t id = request();
    void* message = pop();
    CHECK(id && message && id_of(message) == id && is_error(message));
    if (message) release(message);
    CHECK(!pop());
}

extern "C" __attribute__((visibility("default"))) int axrb_meta_libraries_test(int, char**) {
    const char* mode = getenv("AXRB_XR_CASE");
    libraries();
    openxr(mode && !strcmp(mode, "hands"));
    platform();
    printf("meta libraries test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
