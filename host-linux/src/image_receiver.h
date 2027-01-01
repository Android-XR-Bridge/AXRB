#pragma once

#include "frame_store.h"
#include "net.h"

#include <atomic>
#include <mutex>
#include <thread>

namespace axrb::linux_host {

// TCP 38491: receives ImageFrameHeader pixel frames (projection v2, quads v4,
// equirect v10, legacy v1, empty v12 and ordered pixel layer parts),
// assembles layer stacks and publishes them to the FrameStore. The Windows
// GPU-sharing versions are drained and refused (acknowledged with
// UINT64_MAX), which makes the guest fall back to pixel transfer.
class ImageReceiver {
public:
    explicit ImageReceiver(FrameStore& store) : store_(store) {}
    ~ImageReceiver() { stop(); }

    bool listen(const std::string& address, uint16_t port, std::string* error);
    // runtimeColor: the OpenXR runtime applies layer color scale/bias.
    void start(bool runtimeColor);
    void stop();

    uint64_t received_frames() const { return receivedFrames_.load(); }
    uint64_t rejected_gpu_frames() const { return rejectedGpuFrames_.load(); }

private:
    void accept_loop();
    void serve(int fd);

    FrameStore& store_;
    TcpListener listener_;
    bool runtimeColor_ = false;
    std::thread acceptThread_;
    std::thread clientThread_;
    std::mutex clientMutex_;
    int clientFd_ = -1;
    std::atomic<uint64_t> receivedFrames_{0};
    std::atomic<uint64_t> rejectedGpuFrames_{0};
    std::atomic<uint64_t> nextLayerId_{1};
};

// Exposed for tests and the no-XR mode: applies layer-local color scale/bias
// on the CPU exactly as the Windows host does for pixel frames.
void apply_layer_colors(const protocol::ImageFrameHeader& header,
                        const protocol::ImageProjection& projection, std::vector<uint8_t>& pixels);

} // namespace axrb::linux_host
