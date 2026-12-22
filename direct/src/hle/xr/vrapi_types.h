#pragma once
// The binary interface of VrApi (libvrapi.so), Meta's mobile VR API before
// OpenXR: structures and constants as Meta's public reference documents them
// (developer.oculus.com/reference/mobile, versions 1.16, 1.23 and v14; layouts
// for 64-bit apps). Only what libvrapi.cpp uses has a name here.

#include <cstddef>
#include <cstdint>

namespace axrb::hle::vrapi {

struct Java {
    void* vm;
    void* env;
    void* activity;
};

enum Result : int32_t {
    kSuccess = 0,
    kSuccessBoundaryInvalid = 1001,
    kErrorMemory = -1000,
    kErrorNotInitialized = -1004,
    kErrorInvalidParameter = -1005,
    kErrorDeviceUnavailable = -1010,
    kErrorInvalidOperation = -1015,
    kErrorNoDevice = -1051,
    kErrorNotImplemented = -1052,
};

struct Vector2 { float x, y; };
struct Vector3 { float x, y, z; };
struct Vector4 { float x, y, z, w; };
struct Quat { float x, y, z, w; };
struct Matrix4 { float m[4][4]; };  // rows first
struct Pose {
    Quat orientation;
    Vector3 position;
};
struct Rect { float x, y, width, height; };

// --- initialization ---------------------------------------------------------------

enum StructureType : int32_t { kInitParms = 1, kModeParms = 2, kFrameParms = 3, kModeParmsVulkan = 5 };
enum GraphicsApi : int32_t { kApiEs = 0x10000, kApiOpenGl = 0x20000, kApiVulkan = 0x40000 };
enum InitializeStatus : int32_t { kInitialized = 0, kInitializeUnknownError = -1, kAlreadyInitialized = -3 };
enum DeviceType : int32_t { kDeviceGo = 64, kDeviceQuest = 259 };
enum HeadsetType : int32_t { kHeadsetGo = 64, kHeadsetQuest = 256 };

struct InitParms {
    int32_t type, product, major, minor, patch, graphics;
    Java java;
};
static_assert(sizeof(InitParms) == 48);
struct ModeParms {
    int32_t type;
    uint32_t flags;
    Java java;
    uint64_t display, window, share_context;
};
static_assert(sizeof(ModeParms) == 56);
struct ModeParmsVulkan {
    ModeParms mode;
    uint64_t queue;
};
struct SystemVulkan { uint64_t instance, physical, device; };

enum SystemProperty : int32_t {
    kPropDeviceType = 0, kPropMaxSamples = 1, kPropPixelsWide = 2, kPropPixelsHigh = 3, kPropRefreshRate = 4,
    kPropEyeWidth = 5, kPropEyeHeight = 6, kPropFovX = 7, kPropFovY = 8, kPropSdcardPath = 9, kPropRegion = 10,
    kPropVideoDecoderLimit = 11, kPropHeadsetType = 12, kPropDominantHand = 15, kPropRefreshRateCount = 64,
    kPropRefreshRates = 65, kPropFormatCount = 66, kPropFormats = 67, kPropMultiview = 128, kPropSrgbLayers = 129,
    kPropFoveation = 130,
};
enum Property : int32_t { kFoveationLevel = 15, kActiveInputDevice = 24 };
enum SystemStatus : int32_t {
    kStatusDocked = 0, kStatusMounted = 1, kStatusThrottled = 2, kStatusRenderLatency = 5, kStatusWarpLatency = 6,
    kStatusScanoutLatency = 7, kStatusFramesPerSecond = 8, kStatusRecenterCount = 13, kStatusSystemUx = 14, kStatusFrontBufferSrgb = 130,
};

// --- tracking -----------------------------------------------------------------------

struct RigidBodyPose {
    Pose pose;
    Vector3 angular_velocity, linear_velocity, angular_acceleration, linear_acceleration;
    uint32_t pad;
    double time, prediction;
};
static_assert(sizeof(RigidBodyPose) == 96);
enum TrackingStatus : uint32_t { kOrientationTracked = 1, kPositionTracked = 2, kOrientationValid = 4, kPositionValid = 8, kHmdConnected = 128 };
struct Tracking {
    uint32_t status, pad;
    RigidBodyPose head;
};
static_assert(sizeof(Tracking) == 104);
struct Tracking2 {
    uint32_t status, pad;
    RigidBodyPose head;
    struct { Matrix4 projection, view; } eye[2];
};
static_assert(sizeof(Tracking2) == 360);
enum TrackingTransform : int32_t { kTransformIdentity, kTransformCurrent, kTransformEyeLevel, kTransformFloorLevel };
enum TrackingSpace : int32_t { kSpaceLocal = 0, kSpaceLocalFloor = 1, kSpaceLocalTilted = 2, kSpaceStage = 3, kSpaceLocalFixedYaw = 7 };
struct BoundaryTrigger {
    Vector3 closest, normal;
    float distance;
    bool triggering;
};
static_assert(sizeof(BoundaryTrigger) == 32);

// --- textures and layers ----------------------------------------------------------------

enum TextureType : int32_t { kTexture2D = 0, kTextureArray = 2, kTextureCube = 3 };
enum TextureFormat : int32_t { kFormat565 = 1, kFormat5551, kFormat4444, kFormat8888, kFormatSrgb, kFormat16F, kFormatDepth16, kFormatDepth24, kFormatDepth24Stencil8 };
// Swapchains that every app has: a black (white, times the layer's colour) image and the loading icon.
constexpr uint64_t kDefaultSwapchain = 1, kLoadingIconSwapchain = 2;

enum FrameFlag : uint32_t { kFrameFlush = 2, kFrameFinal = 4 };
enum LayerFlag : uint32_t { kLayerFixedToView = 1 << 2, kLayerSpin = 1 << 3, kLayerClipToRect = 1 << 4 };
enum Blend : int32_t { kBlendZero = 0, kBlendOne = 1, kBlendSrcAlpha = 2, kBlendOneMinusSrcAlpha = 5 };

struct FrameLayerTexture {
    uint64_t colour, depth;
    int32_t index;
    Matrix4 tex_from_tan;
    Rect rect;
    uint32_t pad;
    RigidBodyPose head;
    uint64_t fence;
};
static_assert(sizeof(FrameLayerTexture) == 208);
struct FrameLayer {
    FrameLayerTexture textures[2];
    float spin_speed, spin_scale, colour_scale;
    uint32_t pad;
    int32_t src_blend, dst_blend;
    uint32_t flags;
    uint32_t pad2;
};
static_assert(sizeof(FrameLayer) == 448);
struct FrameParms {
    int32_t type;
    uint32_t pad;
    FrameLayer layers[4];
    int32_t layer_count;
    uint32_t flags;
    int64_t frame_index;
    int32_t swap_interval, extra_latency;
    Matrix4 external_velocity;
    void* surface_texture;
    struct { int32_t cpu, gpu, main_thread, render_thread; } performance;
    Java java;
};
static_assert(sizeof(FrameParms) == 1936);

enum LayerType : int32_t { kLayerProjection = 1, kLayerCylinder = 3, kLayerCube = 4, kLayerEquirect = 5, kLayerLoadingIcon = 6 };
struct LayerHeader {
    int32_t type;
    uint32_t flags;
    Vector4 colour_scale;
    int32_t src_blend, dst_blend;
    void* reserved;
};
static_assert(sizeof(LayerHeader) == 40);
struct LayerProjection {
    LayerHeader header;
    RigidBodyPose head;
    struct { uint64_t colour; int32_t index; Matrix4 tex_from_tan; Rect rect; } textures[2];
};
static_assert(sizeof(LayerProjection) == 328);
struct LayerCylinder {
    LayerHeader header;
    RigidBodyPose head;
    struct { uint64_t colour; int32_t index; Matrix4 tex_from_tan; Rect rect; Matrix4 matrix; } textures[2];
};
static_assert(sizeof(LayerCylinder) == 456);
struct LayerCube {
    LayerHeader header;
    RigidBodyPose head;
    Matrix4 tex_from_tan;
    Vector3 offset;
    struct { uint64_t colour; int32_t index; } textures[2];
};
static_assert(sizeof(LayerCube) == 248);
struct LayerEquirect {
    LayerHeader header;
    RigidBodyPose head;
    Matrix4 tex_from_tan;
    struct { uint64_t colour; int32_t index; Rect rect; Matrix4 matrix; } textures[2];
};
static_assert(sizeof(LayerEquirect) == 392);
struct LayerLoadingIcon {
    LayerHeader header;
    float spin_speed, spin_scale;
    uint64_t colour;
    int32_t index;
};
static_assert(sizeof(LayerLoadingIcon) == 64);
struct SubmitFrameDescription {
    uint32_t flags, swap_interval;
    uint64_t frame_index;
    double display_time;
    uint64_t fence;
    uint32_t layer_count;
    const LayerHeader* const* layers;
};
static_assert(sizeof(SubmitFrameDescription) == 48);

// --- input --------------------------------------------------------------------------------

enum Button : uint32_t {
    kButtonA = 1, kButtonB = 2, kButtonRThumb = 4, kButtonX = 0x100, kButtonY = 0x200, kButtonLThumb = 0x400,
    kButtonEnter = 0x100000, kButtonBack = 0x200000, kButtonGrip = 0x04000000, kButtonTrigger = 0x20000000, kButtonJoystick = 0x80000000,
};
enum Touch : uint32_t {
    kTouchA = 1, kTouchB = 2, kTouchX = 4, kTouchY = 8, kTouchTrackpad = 0x10, kTouchJoystick = 0x20, kTouchTrigger = 0x40,
    kTouchThumbUp = 0x100, kTouchPointing = 0x200, kTouchLThumb = 0x400, kTouchRThumb = 0x800, kTouchThumbRest = 0x1000,
};
enum ControllerType : int32_t { kControllerRemote = 4, kControllerGamepad = 16, kControllerHand = 32, kControllerRemoteCurrent = 1 << 29 };
enum ControllerCaps : uint32_t {
    kCapsOrientation = 1, kCapsPosition = 2, kCapsLeft = 4, kCapsRight = 8, kCapsGo = 0x10, kCapsAnalogTrigger = 0x40, kCapsAnalogGrip = 0x80,
    kCapsSimpleHaptics = 0x200, kCapsBufferedHaptics = 0x400, kCapsTrackpad = 0x1000, kCapsJoystick = 0x2000, kCapsTouch = 0x4000,
};
struct CapabilityHeader { int32_t type; uint32_t device; };
struct RemoteCapabilities {
    CapabilityHeader header;
    uint32_t caps, buttons;
    uint16_t trackpad_max_x, trackpad_max_y;
    float trackpad_size_x, trackpad_size_y;
    uint32_t haptic_samples_max, haptic_sample_ms;  // from here on since 1.13
    uint32_t touches, reserved4, reserved5;
};
struct HandCapabilities {
    CapabilityHeader header;
    uint32_t hand, state;
};
struct StateHeader {
    int32_t type;
    double time;
};
struct RemoteState {
    StateHeader header;
    uint32_t buttons, trackpad_status;
    Vector2 trackpad;
    uint8_t battery, recenter_count;
    uint16_t reserved;
    float trigger, grip;  // since 1.13
    uint32_t touches, reserved5;  // from here on since 1.15
    Vector2 joystick, joystick_raw;
};
static_assert(offsetof(RemoteState, trigger) == 36 && sizeof(RemoteState) == 72);
struct HapticBuffer {
    double time;
    uint32_t samples;
    bool terminated;
    const uint8_t* data;
};

// --- hands ------------------------------------------------------------------------------------

enum HandBone : int32_t { kWristRoot, kForearm, kThumb0, kThumb1, kThumb2, kThumb3, kIndex1, kIndex2, kIndex3, kMiddle1, kMiddle2, kMiddle3,
                          kRing1, kRing2, kRing3, kPinky0, kPinky1, kPinky2, kPinky3, kSkinnable, kThumbTip = kSkinnable, kIndexTip, kMiddleTip,
                          kRingTip, kPinkyTip, kBones };
enum HandStatus : uint32_t { kPointerValid = 2, kIndexPinching = 4 };
constexpr uint32_t kHandVersion1 = 0xdf000001;
constexpr int32_t kConfidenceLow = 0, kConfidenceHigh = 0x3f800000;
constexpr uint32_t kMaxVertices = 3000, kMaxIndices = kMaxVertices * 6, kMaxCapsules = 19;
struct HandState {
    StateHeader header;
    float pinch[4];
    Pose pointer;
    uint32_t status;
};
static_assert(sizeof(HandState) == 64);
struct HandPose {
    uint32_t version;
    double reserved;
    int32_t status;
    Pose root;
    Quat bones[kBones];
    double requested_time, sample_time;
    int32_t confidence;
    float scale;
    int32_t fingers[5];
};
struct BoneCapsule {
    int16_t bone;
    Vector3 points[2];
    float radius;
};
struct HandSkeleton {
    uint32_t version, bone_count, capsule_count, reserved[5];
    Pose bones[kBones];
    int16_t parents[kBones];
    BoneCapsule capsules[kMaxCapsules];
};
struct HandMesh {
    uint32_t version, vertex_count, index_count, reserved[13];
    Vector3 positions[kMaxVertices];
    int16_t indices[kMaxIndices];
    Vector3 normals[kMaxVertices];
    Vector2 uv[kMaxVertices];
    struct { int16_t x, y, z, w; } blend_indices[kMaxVertices];
    Vector4 blend_weights[kMaxVertices];
};

}  // namespace axrb::hle::vrapi
