#include "xr_host.h"
#include "net.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <thread>

namespace axrb::linux_host {

const char* xr_result_name(XrResult result)
{
    switch (result) {
    case XR_SUCCESS: return "XR_SUCCESS";
    case XR_TIMEOUT_EXPIRED: return "XR_TIMEOUT_EXPIRED";
    case XR_SESSION_LOSS_PENDING: return "XR_SESSION_LOSS_PENDING";
    case XR_EVENT_UNAVAILABLE: return "XR_EVENT_UNAVAILABLE";
    case XR_SESSION_NOT_FOCUSED: return "XR_SESSION_NOT_FOCUSED";
    case XR_FRAME_DISCARDED: return "XR_FRAME_DISCARDED";
    case XR_ERROR_VALIDATION_FAILURE: return "XR_ERROR_VALIDATION_FAILURE";
    case XR_ERROR_RUNTIME_FAILURE: return "XR_ERROR_RUNTIME_FAILURE";
    case XR_ERROR_OUT_OF_MEMORY: return "XR_ERROR_OUT_OF_MEMORY";
    case XR_ERROR_API_VERSION_UNSUPPORTED: return "XR_ERROR_API_VERSION_UNSUPPORTED";
    case XR_ERROR_INITIALIZATION_FAILED: return "XR_ERROR_INITIALIZATION_FAILED";
    case XR_ERROR_FUNCTION_UNSUPPORTED: return "XR_ERROR_FUNCTION_UNSUPPORTED";
    case XR_ERROR_EXTENSION_NOT_PRESENT: return "XR_ERROR_EXTENSION_NOT_PRESENT";
    case XR_ERROR_INSTANCE_LOST: return "XR_ERROR_INSTANCE_LOST";
    case XR_ERROR_SESSION_RUNNING: return "XR_ERROR_SESSION_RUNNING";
    case XR_ERROR_SESSION_NOT_RUNNING: return "XR_ERROR_SESSION_NOT_RUNNING";
    case XR_ERROR_SESSION_LOST: return "XR_ERROR_SESSION_LOST";
    case XR_ERROR_HANDLE_INVALID: return "XR_ERROR_HANDLE_INVALID";
    case XR_ERROR_LAYER_INVALID: return "XR_ERROR_LAYER_INVALID";
    case XR_ERROR_LAYER_LIMIT_EXCEEDED: return "XR_ERROR_LAYER_LIMIT_EXCEEDED";
    case XR_ERROR_SWAPCHAIN_RECT_INVALID: return "XR_ERROR_SWAPCHAIN_RECT_INVALID";
    case XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED: return "XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED";
    case XR_ERROR_POSE_INVALID: return "XR_ERROR_POSE_INVALID";
    case XR_ERROR_CALL_ORDER_INVALID: return "XR_ERROR_CALL_ORDER_INVALID";
    case XR_ERROR_GRAPHICS_DEVICE_INVALID: return "XR_ERROR_GRAPHICS_DEVICE_INVALID";
    case XR_ERROR_FORM_FACTOR_UNSUPPORTED: return "XR_ERROR_FORM_FACTOR_UNSUPPORTED";
    case XR_ERROR_FORM_FACTOR_UNAVAILABLE: return "XR_ERROR_FORM_FACTOR_UNAVAILABLE";
    case XR_ERROR_RUNTIME_UNAVAILABLE: return "XR_ERROR_RUNTIME_UNAVAILABLE";
    case XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING: return "XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING";
    default: return "XR_RESULT_UNKNOWN";
    }
}

uint64_t monotonic_time_ns()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

XrHost::~XrHost()
{
    if (session_ && endSession_ && sessionRunning_) endSession_(session_);
    if (vulkan_.device) vkDeviceWaitIdle(vulkan_.device);
    for (auto& slot : slots_) destroy_slot(*slot);
    slots_.clear();
    for (auto tracker : handTrackers_)
        if (tracker && destroyHandTracker_) destroyHandTracker_(tracker);
    for (XrSpace space : handSpaces_)
        if (space && destroySpace_) destroySpace_(space);
    for (XrSpace space : aimSpaces_)
        if (space && destroySpace_) destroySpace_(space);
    for (XrAction action : inputActions_)
        if (action && destroyAction_) destroyAction_(action);
    if (aimPoseAction_ && destroyAction_) destroyAction_(aimPoseAction_);
    if (handPoseAction_ && destroyAction_) destroyAction_(handPoseAction_);
    if (actionSet_ && destroyActionSet_) destroyActionSet_(actionSet_);
    if (viewSpace_ && destroySpace_) destroySpace_(viewSpace_);
    if (localSpace_ && destroySpace_) destroySpace_(localSpace_);
    if (appLocalSpace_ && destroySpace_) destroySpace_(appLocalSpace_);
    if (session_ && destroySession_) destroySession_(session_);
    session_ = XR_NULL_HANDLE;
    // The Vulkan device must outlive the session; the XR instance outlives both.
    vulkan_.destroy();
    if (instance_ && destroyInstance_) destroyInstance_(instance_);
    instance_ = XR_NULL_HANDLE;
}

bool XrHost::initialize(const std::string& gameName)
{
    if (!loader_.load()) return false;

    bool enable2 = false, enable1 = false;
    PFN_xrVoidFunction enumerateRaw = nullptr;
    loader_.getInstanceProcAddr(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", &enumerateRaw);
    if (!enumerateRaw) {
        std::fprintf(stderr, "AXRB OpenXR: the loader cannot enumerate runtime extensions\n");
        return false;
    }
    auto enumerate = reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(enumerateRaw);
    uint32_t count = 0;
    XrResult result = enumerate(nullptr, 0, &count, nullptr);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: no OpenXR runtime is available: %s (%d). Start the runtime "
            "(SteamVR, Monado, WiVRn, ALVR) or set XR_RUNTIME_JSON\n", xr_result_name(result), result);
        return false;
    }
    std::vector<XrExtensionProperties> available(count, {XR_TYPE_EXTENSION_PROPERTIES});
    if (enumerate(nullptr, count, &count, available.data()) == XR_SUCCESS) {
        for (const auto& ext : available) {
            const std::string_view name(ext.extensionName);
            if (name == XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME) enable2 = true;
            else if (name == XR_KHR_VULKAN_ENABLE_EXTENSION_NAME) enable1 = true;
            else if (name == XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME) timespecEnabled_ = true;
            else if (name == XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME) equirectEnabled_ = true;
            else if (name == XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME) colorBiasEnabled_ = true;
            else if (name == XR_EXT_HAND_TRACKING_EXTENSION_NAME) handTrackingEnabled_ = true;
            else if (name == XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME) handDataSourceEnabled_ = true;
        }
    }
    if (std::getenv("AXRB_DISABLE_COLOR_BIAS_EXTENSION")) colorBiasEnabled_ = false;
    if (std::getenv("AXRB_DISABLE_EQUIRECT_EXTENSION")) equirectEnabled_ = false;
    if (std::getenv("AXRB_FORCE_VULKAN_ENABLE1") && enable1) enable2 = false;
    if (!enable2 && !enable1) {
        std::fprintf(stderr, "AXRB OpenXR: the runtime supports neither %s nor %s\n",
            XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME);
        return false;
    }
    binding_ = enable2 ? VulkanContext::Binding::Enable2 : VulkanContext::Binding::Enable1;

    std::vector<const char*> extensions{
        enable2 ? XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME : XR_KHR_VULKAN_ENABLE_EXTENSION_NAME};
    if (timespecEnabled_) extensions.push_back(XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
    if (equirectEnabled_) extensions.push_back(XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME);
    if (colorBiasEnabled_) extensions.push_back(XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
    if (handTrackingEnabled_) {
        extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
        if (handDataSourceEnabled_) extensions.push_back(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
    } else {
        handDataSourceEnabled_ = false;
    }
    if (const char* value = std::getenv("AXRB_FRESH_FRAME_WAIT_US")) {
        uint32_t parsed = 0;
        const auto end = value + std::strlen(value);
        const auto parse = std::from_chars(value, end, parsed);
        if (parse.ec == std::errc{} && parse.ptr == end && parsed <= 8000) {
            freshFrameWaitUs_ = parsed;
            fixedFreshFrameWait_ = true;
        }
    }
    if (const char* verify = std::getenv("AXRB_DEBUG_VERIFY_UPLOAD"); verify && *verify && std::strcmp(verify, "0") != 0)
        verifyUploads_ = std::strcmp(verify, "all") == 0 ? 2 : 1;
    std::fprintf(stderr, "AXRB frame pickup: mode=%s max_fresh_wait_us=%u clock_extension=%s\n",
        fixedFreshFrameWait_ ? "fixed" : "adaptive", fixedFreshFrameWait_ ? freshFrameWaitUs_ : 8000,
        timespecEnabled_ ? "available" : "unavailable");
    std::fprintf(stderr, "AXRB compositor: equirect2=%s color_scale_bias=%s graphics=%s\n",
        equirectEnabled_ ? "enabled" : "unavailable", colorBiasEnabled_ ? "enabled" : "unavailable (CPU fallback)",
        extensions[0]);

    XrInstanceCreateInfo instanceInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    std::string applicationName = gameName + " \xe2\x80\x93 AXRB";
    size_t nameLength = std::min(applicationName.size(), size_t(XR_MAX_APPLICATION_NAME_SIZE - 1));
    while (nameLength < applicationName.size() && nameLength &&
           (static_cast<unsigned char>(applicationName[nameLength]) & 0xc0) == 0x80) --nameLength;
    std::memcpy(instanceInfo.applicationInfo.applicationName, applicationName.data(), nameLength);
    instanceInfo.applicationInfo.applicationVersion = 1;
    std::strncpy(instanceInfo.applicationInfo.engineName, "AXRB", XR_MAX_ENGINE_NAME_SIZE - 1);
    instanceInfo.applicationInfo.engineVersion = 1;
    // OpenXR 1.0 is accepted by every runtime this host targets; everything
    // used beyond it is an extension.
    instanceInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    instanceInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    instanceInfo.enabledExtensionNames = extensions.data();
    result = loader_.createInstance(&instanceInfo, &instance_);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrCreateInstance failed: %s (%d). Required extension: %s. "
            "Is the OpenXR runtime (SteamVR, monado-service, WiVRn, ALVR) running?\n",
            xr_result_name(result), result, extensions[0]);
        return false;
    }
    if (!load_instance_functions()) {
        std::fprintf(stderr, "AXRB OpenXR: the runtime is missing required OpenXR 1.0 entry points\n");
        return false;
    }
    {
        PFN_xrGetInstanceProperties getInstanceProperties = nullptr;
        XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
        if (load_func("xrGetInstanceProperties", &getInstanceProperties, false) &&
            getInstanceProperties(instance_, &properties) == XR_SUCCESS) {
            std::fprintf(stderr, "AXRB OpenXR: runtime %s %u.%u.%u\n", properties.runtimeName,
                XR_VERSION_MAJOR(properties.runtimeVersion), XR_VERSION_MINOR(properties.runtimeVersion),
                XR_VERSION_PATCH(properties.runtimeVersion));
        }
    }

    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    result = getSystem_(instance_, &systemInfo, &systemId_);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrGetSystem failed: %s (%d)\n", xr_result_name(result), result);
        return false;
    }
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    result = getSystemProperties_(instance_, systemId_, &properties);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrGetSystemProperties failed: %s (%d)\n", xr_result_name(result), result);
        return false;
    }
    if (!properties.graphicsProperties.maxLayerCount) {
        std::fprintf(stderr, "AXRB OpenXR: the runtime reports no composition layers\n");
        return false;
    }
    maxLayerCount_ = properties.graphicsProperties.maxLayerCount;
    if (properties.graphicsProperties.maxSwapchainImageWidth)
        maxImageWidth_ = std::min(maxImageWidth_, properties.graphicsProperties.maxSwapchainImageWidth);
    if (properties.graphicsProperties.maxSwapchainImageHeight)
        maxImageHeight_ = std::min(maxImageHeight_, properties.graphicsProperties.maxSwapchainImageHeight);
    std::fprintf(stderr, "AXRB OpenXR: system \"%s\" native layer limit=%u max swapchain %ux%u\n",
        properties.systemName, maxLayerCount_, maxImageWidth_, maxImageHeight_);
    if (!query_view_configuration()) return false;

    if (!vulkan_.create(instance_, systemId_, loader_.getInstanceProcAddr, binding_)) {
        std::fprintf(stderr, "AXRB OpenXR: could not create the Vulkan device the runtime requires\n");
        return false;
    }
    XrGraphicsBindingVulkanKHR graphicsBinding = vulkan_.graphics_binding();
    XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
    sessionInfo.systemId = systemId_;
    sessionInfo.next = &graphicsBinding;
    result = createSession_(instance_, &sessionInfo, &session_);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrCreateSession failed: %s (%d)\n", xr_result_name(result), result);
        return false;
    }

    // Android games commonly request STAGE/floor tracking. Keep the shared
    // tracking world floor-relative when the runtime provides a stage space.
    const bool hasFloor = create_reference_space(XR_REFERENCE_SPACE_TYPE_STAGE, &localSpace_);
    trackingSpaceType_ = hasFloor ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
    std::fprintf(stderr, "AXRB OpenXR: tracking origin=%s\n", hasFloor ? "STAGE (floor)" : "LOCAL");
    if ((!hasFloor && !create_reference_space(XR_REFERENCE_SPACE_TYPE_LOCAL, &localSpace_)) ||
        !create_reference_space(XR_REFERENCE_SPACE_TYPE_VIEW, &viewSpace_) ||
        !create_reference_space(XR_REFERENCE_SPACE_TYPE_LOCAL, &appLocalSpace_)) {
        return false;
    }
    if (!choose_swapchain_format()) return false;
    initialize_controller_actions();
    initialize_hand_tracking();

    // Until the session runs, the pose stream still carries the render extent.
    lastPose_.render_width = projectionWidth_;
    lastPose_.render_height = projectionHeight_;
    poses_.publish(lastPose_);
    std::fprintf(stderr, "AXRB OpenXR: host tracking source initialized with %s\n", extensions[0]);
    return true;
}

bool XrHost::query_view_configuration()
{
    uint32_t viewCount = 0;
    if (enumerateViewConfigurationViews_(instance_, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
            0, &viewCount, nullptr) != XR_SUCCESS || viewCount != 2) {
        std::fprintf(stderr, "AXRB OpenXR: the runtime has no primary stereo view configuration\n");
        return false;
    }
    std::array<XrViewConfigurationView, 2> views{{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}}};
    if (enumerateViewConfigurationViews_(instance_, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
            2, &viewCount, views.data()) != XR_SUCCESS) return false;
    projectionWidth_ = projectionHeight_ = 0;
    // The stereo transport uses equal-size eyes. Accommodate both
    // recommendations if the runtime recommends asymmetric view sizes.
    for (const auto& view : views) {
        projectionWidth_ = std::max(projectionWidth_, view.recommendedImageRectWidth);
        projectionHeight_ = std::max(projectionHeight_, view.recommendedImageRectHeight);
        maxImageWidth_ = std::min(maxImageWidth_, std::max(view.maxImageRectWidth, view.recommendedImageRectWidth));
        maxImageHeight_ = std::min(maxImageHeight_, std::max(view.maxImageRectHeight, view.recommendedImageRectHeight));
    }
    if (const char* extent = std::getenv("AXRB_MIN_EYE_EXTENT")) {
        unsigned width = 0, height = 0;
        char trailing = 0;
        if (std::sscanf(extent, "%ux%u%c", &width, &height, &trailing) != 2 ||
            !protocol::valid_render_extent(width, height) || width > maxImageWidth_ || height > maxImageHeight_) {
            std::fprintf(stderr, "AXRB OpenXR: invalid AXRB_MIN_EYE_EXTENT %s\n", extent);
            return false;
        }
        projectionWidth_ = std::max(projectionWidth_, width);
        projectionHeight_ = std::max(projectionHeight_, height);
    }
    if (!protocol::valid_render_extent(projectionWidth_, projectionHeight_)) {
        std::fprintf(stderr, "AXRB OpenXR: unsupported recommended eye extent %ux%u\n", projectionWidth_, projectionHeight_);
        return false;
    }
    std::fprintf(stderr, "AXRB OpenXR: runtime recommended stereo extent %ux%u (max %ux%u)\n",
        projectionWidth_, projectionHeight_, maxImageWidth_, maxImageHeight_);
    return true;
}

bool XrHost::load_instance_functions()
{
    if (timespecEnabled_ && !load_func("xrConvertTimespecTimeToTimeKHR", &convertTimespecTimeToTime_)) {
        timespecEnabled_ = false;
    }
    return load_func("xrDestroyInstance", &destroyInstance_) &&
        load_func("xrGetSystem", &getSystem_) &&
        load_func("xrGetSystemProperties", &getSystemProperties_) &&
        load_func("xrEnumerateViewConfigurationViews", &enumerateViewConfigurationViews_) &&
        load_func("xrCreateSession", &createSession_) &&
        load_func("xrDestroySession", &destroySession_) &&
        load_func("xrCreateReferenceSpace", &createReferenceSpace_) &&
        load_func("xrDestroySpace", &destroySpace_) &&
        load_func("xrPollEvent", &pollEvent_) &&
        load_func("xrBeginSession", &beginSession_) &&
        load_func("xrEndSession", &endSession_) &&
        load_func("xrRequestExitSession", &requestExitSession_) &&
        load_func("xrWaitFrame", &waitFrame_) &&
        load_func("xrBeginFrame", &beginFrame_) &&
        load_func("xrEndFrame", &endFrame_) &&
        load_func("xrLocateSpace", &locateSpace_) &&
        load_func("xrLocateViews", &locateViews_) &&
        load_func("xrStringToPath", &stringToPath_) &&
        load_func("xrCreateActionSet", &createActionSet_) &&
        load_func("xrDestroyActionSet", &destroyActionSet_) &&
        load_func("xrCreateAction", &createAction_) &&
        load_func("xrDestroyAction", &destroyAction_) &&
        load_func("xrSuggestInteractionProfileBindings", &suggestInteractionProfileBindings_) &&
        load_func("xrAttachSessionActionSets", &attachSessionActionSets_) &&
        load_func("xrCreateActionSpace", &createActionSpace_) &&
        load_func("xrSyncActions", &syncActions_) &&
        load_func("xrGetActionStatePose", &getActionStatePose_) &&
        load_func("xrGetActionStateBoolean", &getActionStateBoolean_) &&
        load_func("xrGetActionStateFloat", &getActionStateFloat_) &&
        load_func("xrGetActionStateVector2f", &getActionStateVector2f_) &&
        load_func("xrEnumerateSwapchainFormats", &enumerateSwapchainFormats_) &&
        load_func("xrCreateSwapchain", &createSwapchain_) &&
        load_func("xrDestroySwapchain", &destroySwapchain_) &&
        load_func("xrEnumerateSwapchainImages", &enumerateSwapchainImages_) &&
        load_func("xrAcquireSwapchainImage", &acquireSwapchainImage_) &&
        load_func("xrWaitSwapchainImage", &waitSwapchainImage_) &&
        load_func("xrReleaseSwapchainImage", &releaseSwapchainImage_);
}

XrTime XrHost::current_xr_time()
{
    if (!convertTimespecTimeToTime_) return 0;
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    XrTime xrTime = 0;
    return convertTimespecTimeToTime_(instance_, &now, &xrTime) == XR_SUCCESS ? xrTime : 0;
}

void XrHost::pump_events()
{
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (pollEvent_(instance_, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            handle_session_state(reinterpret_cast<const XrEventDataSessionStateChanged*>(&event)->state);
        } else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            std::fprintf(stderr, "AXRB OpenXR: the runtime is going away (instance loss pending)\n");
            exiting_ = true;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void XrHost::handle_session_state(XrSessionState state)
{
    std::fprintf(stderr, "AXRB OpenXR: session state=%d\n", static_cast<int>(state));
    sessionState_ = state;
    sessionVisible_ = state == XR_SESSION_STATE_VISIBLE || state == XR_SESSION_STATE_FOCUSED;
    if (state == XR_SESSION_STATE_READY && !sessionRunning_) {
        XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
        beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        const XrResult result = beginSession_(session_, &beginInfo);
        if (result == XR_SUCCESS) {
            sessionRunning_ = true;
            useFrameLoop_ = true;
            std::fprintf(stderr, "AXRB OpenXR: host session running\n");
        } else {
            std::fprintf(stderr, "AXRB OpenXR: xrBeginSession failed: %s (%d)\n", xr_result_name(result), result);
        }
    } else if (state == XR_SESSION_STATE_STOPPING && sessionRunning_) {
        endSession_(session_);
        sessionRunning_ = false;
        std::fprintf(stderr, "AXRB OpenXR: host session stopped\n");
    } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
        // Without a desktop window to keep open, the bridge ends with the
        // session; the launcher stops the game when the host exits.
        sessionRunning_ = false;
        exiting_ = true;
        std::fprintf(stderr, "AXRB OpenXR: the runtime ended the session (%s)\n",
            state == XR_SESSION_STATE_EXITING ? "exiting" : "loss pending");
    }
}

bool XrHost::create_reference_space(XrReferenceSpaceType type, XrSpace* space)
{
    XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    spaceInfo.referenceSpaceType = type;
    spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
    const XrResult result = createReferenceSpace_(session_, &spaceInfo, space);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrCreateReferenceSpace(%d) failed: %s (%d)\n", static_cast<int>(type),
            xr_result_name(result), result);
        return false;
    }
    return true;
}

bool XrHost::string_to_path(const char* text, XrPath* path)
{
    const XrResult result = stringToPath_(instance_, text, path);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrStringToPath(%s) failed: %s (%d)\n", text, xr_result_name(result), result);
        return false;
    }
    return true;
}

int XrHost::run(uint64_t maxFrames)
{
    auto exitDeadline = std::chrono::steady_clock::time_point::max();
    uint64_t sequence = 0;
    for (;;) {
        if (stop_requested().load() && !exitRequested_) {
            exitRequested_ = true;
            if (!sessionRunning_) break;
            // Let the runtime walk the session through STOPPING/EXITING so it
            // removes the application cleanly instead of seeing a crash.
            const XrResult result = requestExitSession_(session_);
            std::fprintf(stderr, "AXRB OpenXR: stop requested; xrRequestExitSession: %s\n", xr_result_name(result));
            if (result != XR_SUCCESS) break;
            exitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        }
        if (exitRequested_ && (!sessionRunning_ || std::chrono::steady_clock::now() > exitDeadline)) break;
        if (exiting_) break;
        make_frame(sequence++);
        if (exiting_) break;
        // OpenXR paces an active frame loop; otherwise poll at ~90 Hz.
        if (!drives_frame_loop()) std::this_thread::sleep_for(std::chrono::milliseconds(11));
        if (maxFrames && sequence >= maxFrames) stop_requested() = true;
    }
    if (session_ && sessionRunning_) {
        endSession_(session_);
        sessionRunning_ = false;
    }
    std::fprintf(stderr, "AXRB OpenXR: frame loop ended after %llu iterations (unique frames submitted=%llu)\n",
        static_cast<unsigned long long>(sequence), static_cast<unsigned long long>(submittedGameFrames_.unique));
    return 0;
}

} // namespace axrb::linux_host
