#pragma once

#include "frame_store.h"
#include "pose_hub.h"
#include "vk_device.h"
#include "xr_common.h"

#include "adaptive_pickup_budget.h"   // host/src, header-only
#include "frame_delivery_counter.h"   // host/src, header-only
#include "menu_shortcut.h"            // host/src, header-only

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace axrb::linux_host {

// Linux counterpart of host/src OpenXrSession: owns the OpenXR instance and
// session on a Vulkan binding, samples tracking for the pose stream and
// presents received pixel frames as native composition layers.
class XrHost {
public:
    XrHost(FrameStore& frames, PoseHub& poses) : frames_(frames), poses_(poses) {}
    ~XrHost();
    XrHost(const XrHost&) = delete;
    XrHost& operator=(const XrHost&) = delete;

    bool initialize(const std::string& gameName);
    // Runs the frame loop until the runtime ends the session or a stop is
    // requested (then asks the runtime to exit the session first).
    int run(uint64_t maxFrames);

    bool runtime_color_bias() const { return colorBiasEnabled_; }
    uint32_t render_width() const { return projectionWidth_; }
    uint32_t render_height() const { return projectionHeight_; }

private:
    template <typename T>
    bool load_func(const char* name, T* out, bool required = true)
    {
        PFN_xrVoidFunction function = nullptr;
        const XrResult result = loader_.getInstanceProcAddr(instance_, name, &function);
        if (result != XR_SUCCESS || function == nullptr) {
            if (required) std::fprintf(stderr, "AXRB OpenXR: failed to load %s: %s (%d)\n", name, xr_result_name(result), result);
            return false;
        }
        *out = reinterpret_cast<T>(function);
        return true;
    }
    bool load_instance_functions();
    bool query_view_configuration();
    XrTime current_xr_time();
    void pump_events();
    void handle_session_state(XrSessionState state);
    bool drives_frame_loop() const { return sessionRunning_ && useFrameLoop_; }
    bool create_reference_space(XrReferenceSpaceType type, XrSpace* space);
    bool string_to_path(const char* text, XrPath* path);

    // Tracking (xr_tracking.cpp), ported from host/src/tracking.cpp.
    protocol::PoseFrame make_frame(uint64_t sequence);
    enum InputAction { Trigger, Squeeze, Stick, Primary, Secondary, Menu, StickPress,
                       PrimaryContact, SecondaryContact, TriggerContact, StickContact, ThumbrestContact, InputCount };
    void initialize_controller_actions();
    void suggest_pose_bindings(const char* interactionProfilePath, const char* poseInputSuffix);
    void locate_controller_spaces(protocol::PoseFrame& frame, XrTime locateTime, uint64_t sequence);
    void initialize_hand_tracking();
    void locate_hand_joints(protocol::PoseFrame& frame, XrTime time, uint64_t sequence);

    // Presentation (xr_presentation.cpp).
    struct LayerSlot {
        XrSwapchain swapchain = XR_NULL_HANDLE;
        uint32_t width = 0, height = 0;
        std::vector<XrSwapchainImageVulkanKHR> images;
        StagingBuffer staging, readback;
        uint64_t uploadedId = 0;   // Content of the most recently released image.
        uint64_t uploads = 0;
        bool acquired = false;
        uint32_t acquiredIndex = 0;
        uint64_t pendingId = 0;
        uint32_t pendingSlices = 0, pendingWidth = 0, pendingHeight = 0;
        bool pendingVerify = false;
    };
    struct Submission {
        std::vector<std::array<XrCompositionLayerProjectionView, 2>> projectionViews;
        std::vector<XrCompositionLayerProjection> projections;
        std::vector<XrCompositionLayerQuad> quads;
        std::vector<XrCompositionLayerEquirect2KHR> spheres;
        std::vector<XrCompositionLayerColorScaleBiasKHR> colors;
        std::vector<const XrCompositionLayerBaseHeader*> layers;
        bool hasGameLayer = false;
        uint64_t gameSequence = 0;
        uint32_t gameWidth = 0, gameHeight = 0;
        std::shared_ptr<const Composition> composition; // Pins pixels/metadata until xrEndFrame.
    };
    bool choose_swapchain_format();
    bool ensure_slot(uint32_t index, uint32_t width, uint32_t height);
    void destroy_slot(LayerSlot& slot);
    bool build_layers(XrTime displayTime, XrDuration displayPeriod, Submission& submission);
    bool stage_layer(LayerSlot& slot, const ReceivedLayer& layer, VkCommandBuffer cmd, bool verify);
    void report_verification(uint32_t index, LayerSlot& slot, const ReceivedLayer& layer);

    FrameStore& frames_;
    PoseHub& poses_;
    OpenXrLoader loader_;
    VulkanContext vulkan_;
    XrInstance instance_ = XR_NULL_HANDLE;
    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    XrSession session_ = XR_NULL_HANDLE;
    XrSpace localSpace_ = XR_NULL_HANDLE;
    XrSpace appLocalSpace_ = XR_NULL_HANDLE;
    XrSpace viewSpace_ = XR_NULL_HANDLE;
    XrReferenceSpaceType trackingSpaceType_ = XR_REFERENCE_SPACE_TYPE_LOCAL;
    bool reportedLocalOrigin_ = false, localOriginInitialized_ = false;

    VulkanContext::Binding binding_ = VulkanContext::Binding::None;
    bool timespecEnabled_ = false, equirectEnabled_ = false, colorBiasEnabled_ = false;
    bool handTrackingEnabled_ = false, handDataSourceEnabled_ = false;

    bool sessionRunning_ = false, sessionVisible_ = false, useFrameLoop_ = true;
    bool exiting_ = false, exitRequested_ = false;
    XrSessionState sessionState_ = XR_SESSION_STATE_UNKNOWN;

    // Controllers and hands.
    XrActionSet actionSet_ = XR_NULL_HANDLE;
    XrAction handPoseAction_ = XR_NULL_HANDLE, aimPoseAction_ = XR_NULL_HANDLE;
    std::array<XrAction, InputCount> inputActions_{};
    std::array<XrPath, 2> handSubactionPaths_{XR_NULL_PATH, XR_NULL_PATH};
    std::array<XrSpace, 2> handSpaces_{XR_NULL_HANDLE, XR_NULL_HANDLE};
    std::array<XrSpace, 2> aimSpaces_{XR_NULL_HANDLE, XR_NULL_HANDLE};
    bool controllerActionsReady_ = false, reportedSyncFailure_ = false;
    struct ControllerDiagnostics {
        uint64_t samples = 0, aimInactive = 0, gripInactive = 0, aimInvalid = 0, gripInvalid = 0;
    };
    std::array<ControllerDiagnostics, 2> controllerDiagnostics_{};
    uint64_t controllerSyncSamples_ = 0, controllerUnfocusedSamples_ = 0, controllerSyncFailures_ = 0;
    host::MenuShortcut menuShortcut_;
    PFN_xrCreateHandTrackerEXT createHandTracker_ = nullptr;
    PFN_xrDestroyHandTrackerEXT destroyHandTracker_ = nullptr;
    PFN_xrLocateHandJointsEXT locateHandJoints_ = nullptr;
    std::array<XrHandTrackerEXT, 2> handTrackers_{};
    protocol::PoseFrame lastPose_{};

    // Presentation state.
    int64_t swapchainFormat_ = 0;
    bool swizzleBgra_ = false;
    uint32_t projectionWidth_ = protocol::kTransportEyeDimension;
    uint32_t projectionHeight_ = protocol::kTransportEyeDimension;
    uint32_t maxImageWidth_ = protocol::kMaxEyeDimension, maxImageHeight_ = protocol::kMaxEyeDimension;
    uint32_t maxLayerCount_ = 16;
    std::vector<std::unique_ptr<LayerSlot>> slots_;
    Submission submission_;
    host::detail::FrameDeliveryCounter submittedGameFrames_;
    uint64_t frameStream_ = 0;
    host::detail::AdaptivePickupBudget pickupBudget_;
    uint32_t freshFrameWaitUs_ = 0;
    bool fixedFreshFrameWait_ = false;
    int verifyUploads_ = 0; // AXRB_DEBUG_VERIFY_UPLOAD: 1 sampled, "all" every upload.
    bool reportedProjectionSubmit_ = false, reportedImageSubmit_ = false, reportedStereo_ = false;
    bool reportedEquirectSkip_ = false, reportedLayerLimit_ = false, reportedOversize_ = false;

    // Entry points.
    PFN_xrDestroyInstance destroyInstance_ = nullptr;
    PFN_xrGetSystem getSystem_ = nullptr;
    PFN_xrGetSystemProperties getSystemProperties_ = nullptr;
    PFN_xrEnumerateViewConfigurationViews enumerateViewConfigurationViews_ = nullptr;
    PFN_xrCreateSession createSession_ = nullptr;
    PFN_xrDestroySession destroySession_ = nullptr;
    PFN_xrCreateReferenceSpace createReferenceSpace_ = nullptr;
    PFN_xrDestroySpace destroySpace_ = nullptr;
    PFN_xrPollEvent pollEvent_ = nullptr;
    PFN_xrBeginSession beginSession_ = nullptr;
    PFN_xrEndSession endSession_ = nullptr;
    PFN_xrRequestExitSession requestExitSession_ = nullptr;
    PFN_xrWaitFrame waitFrame_ = nullptr;
    PFN_xrBeginFrame beginFrame_ = nullptr;
    PFN_xrEndFrame endFrame_ = nullptr;
    PFN_xrLocateSpace locateSpace_ = nullptr;
    PFN_xrLocateViews locateViews_ = nullptr;
    PFN_xrStringToPath stringToPath_ = nullptr;
    PFN_xrCreateActionSet createActionSet_ = nullptr;
    PFN_xrDestroyActionSet destroyActionSet_ = nullptr;
    PFN_xrCreateAction createAction_ = nullptr;
    PFN_xrDestroyAction destroyAction_ = nullptr;
    PFN_xrSuggestInteractionProfileBindings suggestInteractionProfileBindings_ = nullptr;
    PFN_xrAttachSessionActionSets attachSessionActionSets_ = nullptr;
    PFN_xrCreateActionSpace createActionSpace_ = nullptr;
    PFN_xrSyncActions syncActions_ = nullptr;
    PFN_xrGetActionStatePose getActionStatePose_ = nullptr;
    PFN_xrGetActionStateBoolean getActionStateBoolean_ = nullptr;
    PFN_xrGetActionStateFloat getActionStateFloat_ = nullptr;
    PFN_xrGetActionStateVector2f getActionStateVector2f_ = nullptr;
    PFN_xrEnumerateSwapchainFormats enumerateSwapchainFormats_ = nullptr;
    PFN_xrCreateSwapchain createSwapchain_ = nullptr;
    PFN_xrDestroySwapchain destroySwapchain_ = nullptr;
    PFN_xrEnumerateSwapchainImages enumerateSwapchainImages_ = nullptr;
    PFN_xrAcquireSwapchainImage acquireSwapchainImage_ = nullptr;
    PFN_xrWaitSwapchainImage waitSwapchainImage_ = nullptr;
    PFN_xrReleaseSwapchainImage releaseSwapchainImage_ = nullptr;
    PFN_xrConvertTimespecTimeToTimeKHR convertTimespecTimeToTime_ = nullptr;
};

} // namespace axrb::linux_host
