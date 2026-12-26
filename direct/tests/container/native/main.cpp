// A NativeActivity without Java: the left half of the window is one colour,
// the right half another, and each tap moves on to the next pair. Drawn in
// software (APP_SOFTWARE), with OpenGL ES (APP_GLES) or Vulkan (APP_VULKAN).
#include <android/log.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <setjmp.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)

struct Color {
    float r, g, b;
};
static const Color kLeft[] = {{1, 0, 0}, {0, 0, 1}, {1, 1, 0}}, kRight[] = {{0, 1, 0}, {1, 0, 1}, {0, 1, 1}};

#if APP_SOFTWARE

struct Renderer {
    bool start(ANativeWindow* window) { return ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBA_8888) == 0; }
    void stop() {}
    bool draw(ANativeWindow* window, int step) {
        ANativeWindow_Buffer b;
        if (ANativeWindow_lock(window, &b, nullptr) != 0) return false;
        auto pack = [](Color c) {
            return 0xff000000u | static_cast<uint32_t>(c.b * 255) << 16 | static_cast<uint32_t>(c.g * 255) << 8 | static_cast<uint32_t>(c.r * 255);
        };
        for (int y = 0; y < b.height; ++y)
            for (int x = 0; x < b.width; ++x)
                static_cast<uint32_t*>(b.bits)[y * b.stride + x] = pack(x < b.width / 2 ? kLeft[step] : kRight[step]);
        return ANativeWindow_unlockAndPost(window) == 0;
    }
};

#elif APP_GLES

#include <EGL/egl.h>
#include <GLES3/gl3.h>

struct Renderer {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    GLuint program = 0, buffer = 0;

    static GLuint shader(GLenum type, const char* source) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &source, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[512];
            glGetShaderInfoLog(s, sizeof log, nullptr, log);
            RESULT("shader_error=%s", log);
        }
        return s;
    }
    bool start(ANativeWindow* window) {
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (!eglInitialize(display, nullptr, nullptr)) return false;
        const EGLint wanted[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_BLUE_SIZE, 8,
                                 EGL_GREEN_SIZE, 8, EGL_RED_SIZE, 8, EGL_NONE};
        EGLConfig config;
        EGLint count = 0, format = 0;
        if (!eglChooseConfig(display, wanted, &config, 1, &count) || !count) return false;
        eglGetConfigAttrib(display, config, EGL_NATIVE_VISUAL_ID, &format);
        ANativeWindow_setBuffersGeometry(window, 0, 0, format);
        surface = eglCreateWindowSurface(display, config, window, nullptr);
        const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        context = eglCreateContext(display, config, nullptr, version);
        if (!eglMakeCurrent(display, surface, surface, context)) {
            RESULT("egl_error=%x", eglGetError());
            return false;
        }
        RESULT("gl_version=%s", glGetString(GL_VERSION));
        program = glCreateProgram();
        glAttachShader(program, shader(GL_VERTEX_SHADER, "#version 300 es\nin vec2 at;\nvoid main() { gl_Position = vec4(at, 0.0, 1.0); }"));
        glAttachShader(program, shader(GL_FRAGMENT_SHADER,
            "#version 300 es\nprecision mediump float;\nuniform vec3 color;\nout vec4 result;\nvoid main() { result = vec4(color, 1.0); }"));
        glLinkProgram(program);
        // Loaded by address, as engines do.
        auto gen_buffers = reinterpret_cast<PFNGLGENBUFFERSPROC>(eglGetProcAddress("glGenBuffers"));
        if (!gen_buffers) return false;
        gen_buffers(1, &buffer);
        // Client memory the guest owns, uploaded through a mapped buffer.
        const float strip[] = {-1, -1, 0, -1, -1, 1, 0, 1, 0, -1, 1, -1, 0, 1, 1, 1};
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof strip, nullptr, GL_STATIC_DRAW);
        void* mapped = glMapBufferRange(GL_ARRAY_BUFFER, 0, sizeof strip, GL_MAP_WRITE_BIT);
        if (!mapped) return false;
        memcpy(mapped, strip, sizeof strip);
        glUnmapBuffer(GL_ARRAY_BUFFER);
        return glGetError() == GL_NO_ERROR;
    }
    void stop() {
        if (display == EGL_NO_DISPLAY) return;
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (context) eglDestroyContext(display, context);
        if (surface) eglDestroySurface(display, surface);
        eglTerminate(display);
        display = EGL_NO_DISPLAY;
    }
    bool draw(ANativeWindow*, int step) {
        EGLint width = 0, height = 0;
        eglQuerySurface(display, surface, EGL_WIDTH, &width);
        eglQuerySurface(display, surface, EGL_HEIGHT, &height);
        glViewport(0, 0, width, height);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(program);
        const GLint at = glGetAttribLocation(program, "at"), color = glGetUniformLocation(program, "color");
        glEnableVertexAttribArray(at);
        glVertexAttribPointer(at, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glUniform3f(color, kLeft[step].r, kLeft[step].g, kLeft[step].b);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glUniform3fv(color, 1, &kRight[step].r);
        glDrawArrays(GL_TRIANGLE_STRIP, 4, 4);
        return eglSwapBuffers(display, surface) == EGL_TRUE && glGetError() == GL_NO_ERROR;
    }
};

#elif APP_VULKAN

#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#define VK(call)                                                       \
    if (VkResult r = call; r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { \
        RESULT("vulkan_error=%s %d", #call, r);                         \
        return false;                                                  \
    }

struct Renderer {
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> images;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE, drawn = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;  // of the last frame, see clear_left
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkExtent2D extent{};

    bool start(ANativeWindow* window) {
        const char* instance_extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "container test", 1, nullptr, 0, VK_API_VERSION_1_1};
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 2, instance_extensions};
        VK(vkCreateInstance(&ici, nullptr, &instance));
        VkAndroidSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, nullptr, 0, window};
        VK(vkCreateAndroidSurfaceKHR(instance, &sci, nullptr, &surface));
        uint32_t count = 1;
        vkEnumeratePhysicalDevices(instance, &count, &gpu);
        if (!count) return false;
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(gpu, &properties);
        RESULT("vulkan_version=%u.%u", VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion));
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
        uint32_t family = count;
        for (uint32_t i = 0; i < count && family == count; ++i) {
            VkBool32 presents = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, surface, &presents);
            if (presents && families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) family = i;
        }
        if (family == count) return false;
        const float priority = 1;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
        const char* device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qci, 0, nullptr, 1, device_extensions, nullptr};
        VK(vkCreateDevice(gpu, &dci, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
        VK(vkCreateCommandPool(device, &pci, nullptr, &pool));
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK(vkAllocateCommandBuffers(device, &cai, &commands));
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, nullptr, 0};
        VK(vkCreateSemaphore(device, &semaphore, nullptr, &acquired));
        VK(vkCreateSemaphore(device, &semaphore, nullptr, &drawn));
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        VK(vkCreateFence(device, &fence, nullptr, &done));
        return make_swapchain();
    }
    bool make_swapchain() {
        VkSurfaceCapabilitiesKHR caps;
        VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
        uint32_t count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data());
        if (!count) return false;
        VkSurfaceFormatKHR format = formats[0];
        for (const auto& f : formats)
            if (f.format == VK_FORMAT_R8G8B8A8_UNORM) format = f;
        extent = caps.currentExtent;
        const uint32_t wanted = caps.maxImageCount ? std::min(caps.maxImageCount, caps.minImageCount + 1) : caps.minImageCount + 1;
        VkSwapchainKHR old = swapchain;
        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, nullptr, 0, surface, wanted, format.format, format.colorSpace,
                                     extent, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                     VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, caps.currentTransform, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                     VK_PRESENT_MODE_FIFO_KHR, VK_TRUE, old};
        if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)) sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        VK(vkCreateSwapchainKHR(device, &sci, nullptr, &swapchain));
        if (old) vkDestroySwapchainKHR(device, old, nullptr);
        vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr);
        images.resize(count);
        VK(vkGetSwapchainImagesKHR(device, swapchain, &count, images.data()));
        RESULT("swapchain=%ux%u", extent.width, extent.height);
        return true;
    }
    void stop() {
        if (!instance) return;
        if (device) {
            vkDeviceWaitIdle(device);
            drop_last_frame();
            if (swapchain) vkDestroySwapchainKHR(device, swapchain, nullptr);
            vkDestroyFence(device, done, nullptr);
            vkDestroySemaphore(device, acquired, nullptr);
            vkDestroySemaphore(device, drawn, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
        vkDestroyInstance(instance, nullptr);
        *this = Renderer();
    }
    bool draw(ANativeWindow*, int step) {
        uint32_t index = 0;
        VkResult r = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) return make_swapchain();
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        VK(vkBeginCommandBuffer(commands, &begin));
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                     VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, images[index],
                                     {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        const VkClearColorValue left{{kLeft[step].r, kLeft[step].g, kLeft[step].b, 1}}, right{{kRight[step].r, kRight[step].g, kRight[step].b, 1}};
        vkCmdClearColorImage(commands, images[index], VK_IMAGE_LAYOUT_GENERAL, &right, 1, &barrier.subresourceRange);
        barrier.srcAccessMask = barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        clear_left(images[index], left);
        barrier.dstAccessMask = 0;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        VK(vkEndCommandBuffer(commands));
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &acquired, &stage, 1, &commands, 1, &drawn};
        VK(vkQueueSubmit(queue, 1, &submit, done));
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &drawn, 1, &swapchain, &index, nullptr};
        r = vkQueuePresentKHR(queue, &present);
        VK(vkWaitForFences(device, 1, &done, VK_TRUE, UINT64_MAX));
        VK(vkResetFences(device, 1, &done));
        return r == VK_ERROR_OUT_OF_DATE_KHR ? make_swapchain() : r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    }
    void drop_last_frame() {
        vkDestroyFramebuffer(device, framebuffer, nullptr);
        vkDestroyImageView(device, view, nullptr);
        vkDestroyRenderPass(device, pass, nullptr);
        framebuffer = VK_NULL_HANDLE;
        view = VK_NULL_HANDLE;
        pass = VK_NULL_HANDLE;
    }
    // One colour over the left half: a render pass whose clear is limited to it.
    void clear_left(VkImage image, const VkClearColorValue& color) {
        drop_last_frame();
        VkSurfaceFormatKHR formats[64];
        uint32_t count = 64;
        vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats);
        VkFormat format = formats[0].format;
        for (uint32_t i = 0; i < count; ++i)
            if (formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) format = formats[i].format;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, image, VK_IMAGE_VIEW_TYPE_2D, format, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCreateImageView(device, &vci, nullptr, &view);
        VkAttachmentDescription attachment{0, format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_GENERAL};
        VkSubpassDescription subpass{};
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        VkSubpassDependency dependencies[2] = {
            {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0}};
        VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0, 1, &attachment, 1, &subpass, 2, dependencies};
        vkCreateRenderPass(device, &rci, nullptr, &pass);
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, pass, 1, &view, extent.width, extent.height, 1};
        vkCreateFramebuffer(device, &fci, nullptr, &framebuffer);
        const VkRect2D area{{0, 0}, extent};
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, pass, framebuffer, area, 0, nullptr};
        vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
        VkClearAttachment clear{VK_IMAGE_ASPECT_COLOR_BIT, 0, {color}};
        VkClearRect rect{{{0, 0}, {extent.width / 2, extent.height}}, 0, 1};
        vkCmdClearAttachments(commands, 1, &clear, 1, &rect);
        vkCmdEndRenderPass(commands);
    }
};

#endif

struct State {
    int width = 0, height = 0;  // the window's
    Renderer renderer;
    bool ready = false;
    int step = 0, frames = 0;
    double started = 0;
};

static double seconds() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void on_command(android_app* app, int32_t command) {
    auto* s = static_cast<State*>(app->userData);
    switch (command) {
        case APP_CMD_INIT_WINDOW:
        case APP_CMD_WINDOW_RESIZED:
            if (command == APP_CMD_WINDOW_RESIZED) {
                if (s->width == ANativeWindow_getWidth(app->window) && s->height == ANativeWindow_getHeight(app->window)) break;
                on_command(app, APP_CMD_TERM_WINDOW);
            }
            s->width = ANativeWindow_getWidth(app->window);
            s->height = ANativeWindow_getHeight(app->window);
            RESULT("window=%dx%d", ANativeWindow_getWidth(app->window), ANativeWindow_getHeight(app->window));
            s->ready = s->renderer.start(app->window);
            s->started = seconds();
            s->frames = 0;
            RESULT("renderer=%s", s->ready ? "ok" : "failed");
            break;
        case APP_CMD_TERM_WINDOW:
            if (s->ready) RESULT("fps=%.0f", s->frames / (seconds() - s->started));
            s->ready = false;
            s->renderer.stop();
            break;
        case APP_CMD_CONFIG_CHANGED: RESULT("config=%dx%d", AConfiguration_getScreenWidthDp(app->config), AConfiguration_getScreenHeightDp(app->config)); break;
        case APP_CMD_GAINED_FOCUS: RESULT("focus=1"); break;
        case APP_CMD_DESTROY: RESULT("destroy=1"); break;
        default: break;
    }
}

// JNI's FatalError, which ends the app: at once, or after a handler for SIGABRT
// that gets away the first time.
static sigjmp_buf s_back;
static pid_t s_thread;
static int s_aborts = 0;

static void on_abort(int) {
    ++s_aborts;
    RESULT("abort=%d/%d", s_aborts, gettid() == s_thread);
    if (s_aborts == 1) siglongjmp(s_back, 1);
}

static void fatal_error(android_app* app, bool handled) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    if (handled) {
        s_thread = gettid();
        signal(SIGABRT, on_abort);
        if (!sigsetjmp(s_back, 1)) env->FatalError("message");
        RESULT("after_error=1");
    }
    env->FatalError("message");
    RESULT("after_error=2");
}

static int32_t on_input(android_app* app, AInputEvent* event) {
    auto* s = static_cast<State*>(app->userData);
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
        if ((AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
        s->step = (s->step + 1) % 3;
        RESULT("touch=%d,%d", static_cast<int>(AMotionEvent_getX(event, 0)), static_cast<int>(AMotionEvent_getY(event, 0)));
        return 1;
    }
    const int code = AKeyEvent_getKeyCode(event);
    RESULT("key=%d/%d", code, AKeyEvent_getAction(event));
    if (code == AKEYCODE_F) ANativeActivity_finish(app->activity);
    if (code == AKEYCODE_E || code == AKEYCODE_G) fatal_error(app, code == AKEYCODE_E);
    return code == AKEYCODE_BACK ? 0 : 1;  // Android then leaves the activity
}

#if APP_SOFTWARE
// Android's NativeActivity does not call it, so its failure must not matter.
extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM*, void*) { return JNI_ERR; }
#endif

void android_main(android_app* app) {
    State state;
    app->userData = &state;
    ANativeActivity_setWindowFormat(app->activity, WINDOW_FORMAT_RGBA_8888);
    ANativeActivity_setWindowFlags(app->activity, AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);
    app->onAppCmd = on_command;
    app->onInputEvent = on_input;
    for (;;) {
        int events;
        android_poll_source* source;
        int ident;
        while ((ident = ALooper_pollOnce(state.ready ? 0 : -1, nullptr, &events, reinterpret_cast<void**>(&source))) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) {
                state.renderer.stop();
                return;
            }
        }
        if (state.ready) {
            if (state.renderer.draw(app->window, state.step)) ++state.frames;
            else {
                RESULT("draw=failed");
                state.ready = false;
            }
        }
    }
}
