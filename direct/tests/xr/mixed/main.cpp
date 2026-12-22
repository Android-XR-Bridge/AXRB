// A mixed-reality app: passthrough behind its picture, an anchor that a second
// run finds again, and the room of the scene. test_xr.py reads the results.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <jni.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define XR_USE_PLATFORM_ANDROID 1
#define XR_USE_GRAPHICS_API_OPENGL_ES 1
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "XrTest", "RESULT " __VA_ARGS__)
#define CHECK(x)                                                                            \
    do {                                                                                    \
        const auto r_ = (x);                                                                \
        if (r_ < 0) RESULT("failed=%s = %d (line %d)", #x, static_cast<int>(r_), __LINE__); \
    } while (0)
#define EXPECT(x)                                                 \
    do {                                                          \
        if (!(x)) RESULT("failed=%s (line %d)", #x, __LINE__);    \
    } while (0)

static PFN_xrGetInstanceProcAddr gipa;
static XrInstance instance;
static XrSession session;
static XrSpace stage;
template <class T>
static T fn(const char* name) {
    PFN_xrVoidFunction f = nullptr;
    if (XR_FAILED(gipa(instance, name, &f)) || !f) RESULT("failed=no %s", name);
    return reinterpret_cast<T>(f);
}
#define XR(name) (fn<PFN_##name>(#name))

template <class T>
static bool wait_event(XrStructureType type, T* out) {
    for (int i = 0; i < 100; ++i) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        if (XR(xrPollEvent)(instance, &event) != XR_SUCCESS || event.type != type) continue;
        memcpy(static_cast<void*>(out), &event, sizeof *out);
        return true;
    }
    RESULT("failed=no event %d", type);
    return false;
}
static std::string hex(const XrUuidEXT& id) {
    std::string out;
    char two[3];
    for (uint8_t b : id.data) snprintf(two, sizeof two, "%02x", b), out += two;
    return out;
}
static XrSpaceLocation where(XrSpace space) {
    XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
    CHECK(XR(xrLocateSpace)(space, stage, 1, &l));
    return l;
}
static bool near(const XrVector3f& a, float x, float y, float z) { return fabsf(a.x - x) + fabsf(a.y - y) + fabsf(a.z - z) < 0.01f; }

static std::vector<XrSpaceQueryResultFB> query(const XrSpaceFilterInfoBaseHeaderFB* filter) {
    XrSpaceQueryInfoFB info{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 50, 0, filter, nullptr};
    XrAsyncRequestIdFB id = 0;
    CHECK(XR(xrQuerySpacesFB)(session, reinterpret_cast<XrSpaceQueryInfoBaseHeaderFB*>(&info), &id));
    XrSpaceQueryResultsFB results{XR_TYPE_SPACE_QUERY_RESULTS_FB};
    CHECK(XR(xrRetrieveSpaceQueryResultsFB)(session, id, &results));
    std::vector<XrSpaceQueryResultFB> out(results.resultCountOutput);
    results.resultCapacityInput = out.size();
    results.results = out.data();
    if (!out.empty()) CHECK(XR(xrRetrieveSpaceQueryResultsFB)(session, id, &results));
    XrEventDataSpaceQueryCompleteFB done;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, &done) && done.requestId == id && done.result == XR_SUCCESS);
    return out;
}

static void anchors(XrSpace head) {
    // Those of the run before.
    XrSpaceComponentFilterInfoFB storable{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB, nullptr, XR_SPACE_COMPONENT_TYPE_STORABLE_FB};
    XrSpaceStorageLocationFilterInfoFB local{XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB, &storable, XR_SPACE_STORAGE_LOCATION_LOCAL_FB};
    for (const auto& r : query(reinterpret_cast<XrSpaceFilterInfoBaseHeaderFB*>(&local))) {
        const XrSpaceLocation l = where(r.space);
        RESULT("known=%s %.2f %.2f %.2f", hex(r.uuid).c_str(), l.pose.position.x, l.pose.position.y, l.pose.position.z);
    }
    XrSpatialAnchorCreateInfoFB info{XR_TYPE_SPATIAL_ANCHOR_CREATE_INFO_FB, nullptr, head, {{0, 0, 0, 1}, {0, 0, -1}}, 1};
    XrAsyncRequestIdFB id = 0;
    CHECK(XR(xrCreateSpatialAnchorFB)(session, &info, &id));
    XrEventDataSpatialAnchorCreateCompleteFB made{};
    if (!wait_event(XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB, &made)) return;
    EXPECT(made.requestId == id && made.result == XR_SUCCESS && made.space);
    const XrSpaceLocation l = where(made.space);
    XrUuidEXT uuid{};
    CHECK(XR(xrGetSpaceUuidFB)(made.space, &uuid));
    RESULT("made=%s %.2f %.2f %.2f", hex(uuid).c_str(), l.pose.position.x, l.pose.position.y, l.pose.position.z);
    XrSpaceComponentTypeFB types[8];
    uint32_t n = 0;
    CHECK(XR(xrEnumerateSpaceSupportedComponentsFB)(made.space, 8, &n, types));
    EXPECT(n == 2);
    XrSpaceComponentStatusSetInfoFB set{XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB, nullptr, XR_SPACE_COMPONENT_TYPE_STORABLE_FB, XR_TRUE, 0};
    CHECK(XR(xrSetSpaceComponentStatusFB)(made.space, &set, &id));
    XrEventDataSpaceSetStatusCompleteFB status;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB, &status) && status.requestId == id && status.enabled);
    EXPECT(XR(xrSetSpaceComponentStatusFB)(made.space, &set, &id) == XR_ERROR_SPACE_COMPONENT_STATUS_ALREADY_SET_FB);
    XrSpaceSaveInfoFB save{XR_TYPE_SPACE_SAVE_INFO_FB, nullptr, made.space, XR_SPACE_STORAGE_LOCATION_LOCAL_FB, XR_SPACE_PERSISTENCE_MODE_INDEFINITE_FB};
    CHECK(XR(xrSaveSpaceFB)(session, &save, &id));
    XrEventDataSpaceSaveCompleteFB saved;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB, &saved) && saved.result == XR_SUCCESS);
    CHECK(XR(xrDestroySpace)(made.space));
    EXPECT(XR(xrGetSpaceUuidFB)(made.space, &uuid) == XR_ERROR_HANDLE_INVALID);
    // One that is saved and erased is not found again.
    CHECK(XR(xrCreateSpatialAnchorFB)(session, &info, &id));
    if (!wait_event(XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB, &made)) return;
    XrSpacesSaveInfoMETA all{XR_TYPE_SPACES_SAVE_INFO_META, nullptr, 1, &made.space};
    CHECK(XR(xrSaveSpacesMETA)(session, &all, &id));
    XrSpacesEraseInfoMETA erase{XR_TYPE_SPACES_ERASE_INFO_META, nullptr, 0, nullptr, 1, &made.uuid};
    CHECK(XR(xrEraseSpacesMETA)(session, &erase, &id));
    XrEventDataSpacesEraseResultMETA erased;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_SPACES_ERASE_RESULT_META, &erased) && erased.result == XR_SUCCESS && erased.requestId == id);
}

static void scene() {
    XrSceneCaptureRequestInfoFB capture{XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB};
    XrAsyncRequestIdFB id = 0;
    CHECK(XR(xrRequestSceneCaptureFB)(session, &capture, &id));
    XrEventDataSceneCaptureCompleteFB captured;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB, &captured) && captured.result == XR_SUCCESS);
    XrSpaceComponentFilterInfoFB rooms{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB, nullptr, XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB};
    const auto found = query(reinterpret_cast<XrSpaceFilterInfoBaseHeaderFB*>(&rooms));
    EXPECT(found.size() == 1);
    if (found.empty()) return;
    XrRoomLayoutFB layout{XR_TYPE_ROOM_LAYOUT_FB};
    CHECK(XR(xrGetSpaceRoomLayoutFB)(session, found[0].space, &layout));
    EXPECT(layout.wallUuidCountOutput == 4);
    XrUuidEXT walls[4];
    layout.wallUuidCapacityInput = 4;
    layout.wallUuids = walls;
    CHECK(XR(xrGetSpaceRoomLayoutFB)(session, found[0].space, &layout));
    XrUuidEXT parts[16];
    XrSpaceContainerFB container{XR_TYPE_SPACE_CONTAINER_FB, nullptr, 16, 0, parts};
    CHECK(XR(xrGetSpaceContainerFB)(session, found[0].space, &container));
    // Everything in the room, the way of the newer extension.
    XrSpaceFilterUuidMETA filter{XR_TYPE_SPACE_FILTER_UUID_META, nullptr, container.uuidCountOutput, parts};
    const XrSpaceFilterBaseHeaderMETA* filters[] = {reinterpret_cast<XrSpaceFilterBaseHeaderMETA*>(&filter)};
    XrSpaceDiscoveryInfoMETA info{XR_TYPE_SPACE_DISCOVERY_INFO_META, nullptr, 1, filters};
    CHECK(XR(xrDiscoverSpacesMETA)(session, &info, &id));
    XrEventDataSpaceDiscoveryResultsAvailableMETA available;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META, &available) && available.requestId == id);
    XrSpaceDiscoveryResultMETA things[16];
    XrSpaceDiscoveryResultsMETA results{XR_TYPE_SPACE_DISCOVERY_RESULTS_META, nullptr, 16, 0, things};
    CHECK(XR(xrRetrieveSpaceDiscoveryResultsMETA)(session, id, &results));
    for (uint32_t i = 0; i < results.resultCountOutput; ++i) {
        const XrSpace space = things[i].space;
        char label[64] = "";
        XrSemanticLabelsFB labels{XR_TYPE_SEMANTIC_LABELS_FB, nullptr, 63, 0, label};
        CHECK(XR(xrGetSpaceSemanticLabelsFB)(session, space, &labels));
        label[labels.bufferCountOutput] = 0;
        const XrVector3f at = where(space).pose.position;
        XrSpaceComponentStatusFB mesh{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
        if (XR(xrGetSpaceComponentStatusFB)(space, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META, &mesh) == XR_SUCCESS && mesh.enabled) {
            XrSpaceTriangleMeshGetInfoMETA get{XR_TYPE_SPACE_TRIANGLE_MESH_GET_INFO_META};
            XrVector3f vertices[64];
            uint32_t indices[128];
            XrSpaceTriangleMeshMETA triangles{XR_TYPE_SPACE_TRIANGLE_MESH_META, nullptr, 64, 0, vertices, 128, 0, indices};
            CHECK(XR(xrGetSpaceTriangleMeshMETA)(space, &get, &triangles));
            RESULT("part=%s %u %u", label, triangles.vertexCountOutput, triangles.indexCountOutput);
            continue;
        }
        XrRect2Df box{};
        CHECK(XR(xrGetSpaceBoundingBox2DFB)(session, space, &box));
        XrVector2f corners[4];
        XrBoundary2DFB boundary{XR_TYPE_BOUNDARY_2D_FB, nullptr, 4, 0, corners};
        CHECK(XR(xrGetSpaceBoundary2DFB)(session, space, &boundary));
        EXPECT(boundary.vertexCountOutput == 4 && corners[0].x == box.offset.x);
        RESULT("part=%s %.1fx%.1f at %.1f %.1f %.1f", label, box.extent.width, box.extent.height, at.x, at.y, at.z);
    }
}

static void run(android_app* app) {
    gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(dlopen("libopenxr_loader.so", RTLD_NOW), "xrGetInstanceProcAddr"));
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint count = 0;
    eglInitialize(display, nullptr, nullptr);
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config = nullptr;
    eglChooseConfig(display, wanted, &config, 1, &count);
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    const EGLint tiny[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    const EGLSurface surface = eglCreatePbufferSurface(display, config, tiny);
    if (!eglMakeCurrent(display, surface, surface, context)) RESULT("failed=eglMakeCurrent 0x%x", eglGetError());

    const char* extensions[] = {"XR_KHR_android_create_instance", "XR_KHR_opengl_es_enable", "XR_FB_passthrough", "XR_FB_triangle_mesh",
                                "XR_META_passthrough_preferences", "XR_META_passthrough_color_lut", "XR_META_passthrough_layer_resumed_event",
                                "XR_FB_spatial_entity", "XR_FB_spatial_entity_query", "XR_FB_spatial_entity_storage", "XR_FB_spatial_entity_container",
                                "XR_FB_scene", "XR_FB_scene_capture", "XR_META_spatial_entity_discovery", "XR_META_spatial_entity_persistence",
                                "XR_META_spatial_entity_mesh"};
    uint32_t n = 0;
    CHECK(XR(xrEnumerateInstanceExtensionProperties)(nullptr, 0, &n, nullptr));
    std::vector<XrExtensionProperties> list(n, {XR_TYPE_EXTENSION_PROPERTIES});
    CHECK(XR(xrEnumerateInstanceExtensionProperties)(nullptr, n, &n, list.data()));
    for (const char* e : extensions) {
        int listed = 0;
        for (const auto& l : list) listed += !strcmp(l.extensionName, e);
        if (listed != 1) RESULT("failed=%s is listed %d times", e, listed);
    }
    XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, app->activity->vm, app->activity->clazz};
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO, &android};
    strcpy(info.applicationInfo.applicationName, "mixed");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    info.enabledExtensionCount = sizeof extensions / sizeof extensions[0];
    info.enabledExtensionNames = extensions;
    CHECK(XR(xrCreateInstance)(&info, &instance));
    if (!instance) return;
    XrSystemGetInfo get{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId system = 0;
    CHECK(XR(xrGetSystem)(instance, &get, &system));
    XrSystemPassthroughProperties2FB sees{XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES2_FB};
    XrSystemSpatialEntityPropertiesFB entities{XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB, &sees};
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &entities};
    CHECK(XR(xrGetSystemProperties)(instance, system, &properties));
    RESULT("supported=%d %d", static_cast<int>(sees.capabilities), entities.supportsSpatialEntity);
    XrGraphicsRequirementsOpenGLESKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    CHECK(XR(xrGetOpenGLESGraphicsRequirementsKHR)(instance, system, &requirements));
    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, display, config, context};
    XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
    CHECK(XR(xrCreateSession)(instance, &si, &session));
    if (!session) return;
    XrEventDataSessionStateChanged state{};
    while (state.state != XR_SESSION_STATE_READY)
        if (!wait_event(XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED, &state)) return;
    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
    CHECK(XR(xrBeginSession)(session, &bi));
    XrSpace head = XR_NULL_HANDLE;
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_STAGE, {{0, 0, 0, 1}, {0, 0, 0}}};
    CHECK(XR(xrCreateReferenceSpace)(session, &rs, &stage));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    CHECK(XR(xrCreateReferenceSpace)(session, &rs, &head));
    const XrVector3f eyes = where(head).pose.position;
    EXPECT(!near(eyes, 0, 0, 0));
    RESULT("head=%.2f %.2f %.2f", eyes.x, eyes.y, eyes.z);

    XrPassthroughCreateInfoFB pi{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB, nullptr, 0};
    XrPassthroughFB passthrough = XR_NULL_HANDLE;
    CHECK(XR(xrCreatePassthroughFB)(session, &pi, &passthrough));
    XrPassthroughLayerCreateInfoFB li{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB, nullptr, passthrough, XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB,
                                      XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB};
    XrPassthroughLayerFB layer = XR_NULL_HANDLE;
    CHECK(XR(xrCreatePassthroughLayerFB)(session, &li, &layer));
    XrEventDataPassthroughLayerResumedMETA resumed;
    EXPECT(wait_event(XR_TYPE_EVENT_DATA_PASSTHROUGH_LAYER_RESUMED_META, &resumed) && resumed.layer == layer);
    XrPassthroughStyleFB style{XR_TYPE_PASSTHROUGH_STYLE_FB, nullptr, 0.5f, {0, 0, 0, 0}};
    CHECK(XR(xrPassthroughLayerSetStyleFB)(layer, &style));
    XrTriangleMeshCreateInfoFB mi{XR_TYPE_TRIANGLE_MESH_CREATE_INFO_FB, nullptr, XR_TRIANGLE_MESH_MUTABLE_BIT_FB, XR_WINDING_ORDER_CCW_FB, 3, nullptr, 1, nullptr};
    XrTriangleMeshFB mesh = XR_NULL_HANDLE;
    CHECK(XR(xrCreateTriangleMeshFB)(session, &mi, &mesh));
    CHECK(XR(xrTriangleMeshBeginUpdateFB)(mesh));
    XrVector3f* vertices = nullptr;
    CHECK(XR(xrTriangleMeshGetVertexBufferFB)(mesh, &vertices));
    EXPECT(vertices);
    if (vertices) vertices[2] = {1, 2, 3};
    CHECK(XR(xrTriangleMeshEndUpdateFB)(mesh, 3, 1));
    XrGeometryInstanceCreateInfoFB gi{XR_TYPE_GEOMETRY_INSTANCE_CREATE_INFO_FB, nullptr, layer, mesh, stage, {{0, 0, 0, 1}, {0, 0, 0}}, {1, 1, 1}};
    XrGeometryInstanceFB geometry = XR_NULL_HANDLE;
    CHECK(XR(xrCreateGeometryInstanceFB)(session, &gi, &geometry));
    CHECK(XR(xrDestroyGeometryInstanceFB)(geometry));
    CHECK(XR(xrDestroyTriangleMeshFB)(mesh));

    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO, nullptr, 0, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT, GL_SRGB8_ALPHA8, 1, 64, 64, 1, 1, 1};
    XrSwapchain chain = XR_NULL_HANDLE;
    CHECK(XR(xrCreateSwapchain)(session, &ci, &chain));
    XrSwapchainImageOpenGLESKHR images[8];
    for (auto& i : images) i = {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR};
    CHECK(XR(xrEnumerateSwapchainImages)(chain, 8, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images)));
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    for (int frame = 0; frame < 9; ++frame) {
        if (frame == 0) RESULT("case=paused");
        if (frame == 3) {
            CHECK(XR(xrPassthroughStartFB)(passthrough));
            RESULT("case=running");
        }
        if (frame == 6) {
            CHECK(XR(xrPassthroughLayerPauseFB)(layer));
            RESULT("case=layer_paused");
        }
        XrFrameState fs{XR_TYPE_FRAME_STATE};
        CHECK(XR(xrWaitFrame)(session, nullptr, &fs));
        CHECK(XR(xrBeginFrame)(session, nullptr));
        uint32_t index = 0;
        CHECK(XR(xrAcquireSwapchainImage)(chain, nullptr, &index));
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
        CHECK(XR(xrWaitSwapchainImage)(chain, &wait));
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[index].image, 0);
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        CHECK(XR(xrReleaseSwapchainImage)(chain, nullptr));
        XrCompositionLayerPassthroughFB behind{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB, nullptr, 0, XR_NULL_HANDLE, layer};
        XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, stage, XR_EYE_VISIBILITY_BOTH,
                                    {chain, {{0, 0}, {64, 64}}, 0}, {{0, 0, 0, 1}, {0, 1, -2}}, {1, 1}};
        const void* layers[] = {&behind, &quad};
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, fs.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
        end.layerCount = 2;
        end.layers = reinterpret_cast<const XrCompositionLayerBaseHeader* const*>(layers);
        CHECK(XR(xrEndFrame)(session, &end));
    }
    CHECK(XR(xrDestroyPassthroughLayerFB)(layer));
    CHECK(XR(xrDestroyPassthroughFB)(passthrough));
    anchors(head);
    scene();
    CHECK(XR(xrDestroySwapchain)(chain));
    CHECK(XR(xrDestroySession)(session));
    CHECK(XR(xrDestroyInstance)(instance));
    RESULT("done=true");
}

void android_main(android_app* app) {
    run(app);
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events;
        android_poll_source* source;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
