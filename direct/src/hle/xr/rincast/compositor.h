#pragma once
// The runtime's work on the application's Vulkan device: the swapchains'
// images, the pictures that are composed for the server, and the thread that
// waits for the GPU and only then submits a frame. The application's thread
// never waits for the GPU here unless it is several frames ahead of it.
//
// The application's queue is used in acquire() and present() only, which the
// runtime calls inside xrAcquireSwapchainImage and xrEndFrame.

#include "client.h"
#include "frame_plan.h"
#include "runtime.h"
#include "surfaces.h"
#include "vulkan.h"

#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace axrb::hle::rincast {

class Compositor;

// A swapchain. Frames that the GPU works on keep it alive.
struct Chain : ChainView {
    Chain(const Vulkan& device, Client& server) : vk(device), client(server) {}
    ~Chain();  // unregisters it
    Chain(const Chain&) = delete;
    Chain& operator=(const Chain&) = delete;

    const Vulkan& vk;  // the compositor's, which lives longer
    Client& client;
    int64_t format = 0;
    bool is_static = false;
    struct Image {
        SharedImage shared;
        VkImageView view = VK_NULL_HANDLE;  // of all layers, when it was first drawn from
        bool ready = false;                 // out of VK_IMAGE_LAYOUT_UNDEFINED
        uint64_t released = 0;              // when, counted in releases
    };
    std::vector<Image> images;
    uint32_t id = 0;  // the client's name of it; 0: the server does not know it
    // The application's calls.
    std::deque<uint32_t> acquired;
    bool waited = false;
    int current = -1;  // the image of the last release
    uint64_t releases = 0;
};

class Compositor {
public:
    // Null: not a device this can work with (the log says why).
    static std::unique_ptr<Compositor> make(PFN_vkGetInstanceProcAddr gipa, const Vulkan& binding, uint32_t queue_index, Client& client, SurfaceExport& surfaces, Log log);
    ~Compositor();  // when the application's and its own work is done

    const std::vector<int64_t>& formats() const { return formats_; }
    uint32_t max_size() const { return vk_.properties.limits.maxImageDimension2D; }

    XrResult create_chain(const XrSwapchainCreateInfo& info, const RcaxConfig& config, std::shared_ptr<Chain>* out);
    XrResult acquire(Chain& chain, uint32_t* index);
    XrResult wait(Chain& chain, XrDuration timeout);
    XrResult release(Chain& chain);
    // The application is done with a swapchain. Its images go when the queue has
    // done all that was in it at the next submission: not every application
    // waits for its last commands, as it should.
    void retire(std::shared_ptr<Chain> chain);
    // Brings `shared` of the chain's current image up to date for a plan.
    void look_at(Chain& chain);

    // Carries out the plan of a frame; FRAME_SUBMIT is sent when the GPU has
    // done it. `frame` has everything but the eyes. `chains`: those the plan names.
    void present(const Plan& plan, const RcaxFrameSubmit& frame, const RcaxConfig& config, std::vector<std::shared_ptr<Chain>> chains);
    // Gets each frame's left eye (runtime.h). Before the first frame.
    void set_mirror(std::function<void(const MirrorFrame&)> mirror) { mirror_ = std::move(mirror); }
    // Until the GPU has at most `frames` of them to do; false after the timeout.
    bool wait_behind(size_t frames, std::chrono::nanoseconds timeout);

private:
    explicit Compositor(Client& client, SurfaceExport& surfaces, Log log) : client_(client), surfaces_(surfaces), log_(std::move(log)) {}

    // Pictures the runtime owns, both eyes side by side.
    struct Ring {
        Ring(const Vulkan& device, Client& server) : vk(device), client(server) {}
        ~Ring();
        const Vulkan& vk;
        Client& client;
        uint32_t width = 0, height = 0, format = 0;  // RcaxPixelFormat; the size is of a whole image
        VkFormat vk_format = VK_FORMAT_UNDEFINED;
        struct Image {
            SharedImage shared;
            VkImageView view = VK_NULL_HANDLE;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
        };
        std::vector<Image> images;
        uint32_t id = 0, next = 0;
    };
    // A command buffer with what its commands need until they are done.
    struct Work {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorPool descriptors = VK_NULL_HANDLE;
        std::vector<std::shared_ptr<void>> holds;
        bool has_frame = false;
        RcaxFrameSubmit frame{};
        MirrorFrame mirror;
        std::vector<Client::ImageName> taken;
        // The probe's texels.
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        const uint8_t* texels = nullptr;
        uint32_t probe_format = 0;  // 0: nothing to read
    };
    struct Pipeline {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    bool start(PFN_vkGetInstanceProcAddr gipa, uint32_t queue_index);
    bool shared_objects();
    const Pipeline* pipeline_for(VkFormat format);
    std::shared_ptr<Ring> ring_for(uint32_t format, uint32_t width, uint32_t height, const RcaxConfig& config);
    // With lock_ held:
    Work* begin(std::unique_lock<std::mutex>& held);
    bool submit(Work* work, bool commands);
    bool draw(Work& work, const Pipeline& pipeline, const Ring::Image& target, const Ring& ring, const Plan& plan);
    void copy(Work& work, const Ring::Image& target, const Plan& plan);
    void probe(Work& work, const VkImage (&images)[2], uint32_t format);
    void barrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) const;

    void wait_for_gpu();  // the waiter's thread
    void read_probe(const Work& work);
    void once(const std::string& text);  // a warning that would come every frame

    Client& client_;
    SurfaceExport& surfaces_;
    const Log log_;
    Vulkan vk_;
    std::vector<int64_t> formats_;
    std::vector<std::pair<float, float>> points_;  // AXRB_RINCAST_PROBE
    std::string last_probe_;
    std::function<void(const MirrorFrame&)> mirror_;

    std::mutex said_lock_;
    std::set<std::string> said_;

    std::mutex lock_;  // everything below, and the chains' state
    std::condition_variable changed_;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    static constexpr size_t kWorks = 8;
    static constexpr uint32_t kMaxImages = 32;  // different ones drawn at once
    Work works_[kWorks];
    std::vector<Work*> free_;
    std::deque<Work*> pending_;  // in the order the GPU does them
    bool stop_ = false;
    std::shared_ptr<Ring> ring_;
    std::vector<std::shared_ptr<Chain>> retired_;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule vertex_ = VK_NULL_HANDLE, fragment_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::vector<std::pair<VkFormat, Pipeline>> pipelines_;
    std::thread waiter_;
};

}  // namespace axrb::hle::rincast
