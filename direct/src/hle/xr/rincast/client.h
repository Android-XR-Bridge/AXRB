#pragma once
// The client's side of the bridge as a state machine: what is sent when, whose
// an image is, and what a lost connection changes. It knows neither sockets
// nor OpenXR nor a clock of its own, so tests/rincast/client_test.cpp can run
// all of it alone; link.h connects it to a socket.
//
//   Disconnected --connected()--> Greeting (HELLO sent) --CONFIG--> Running
//        ^                            |                               |
//        +------- disconnected(): ERROR, BYE or the end of the stream-+
//
// A swapchain is registered as soon as the client is Running, and again on
// every later connection, always under the same id.

#include "../rincast_axrb_bridge.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace axrb::hle::rincast {

enum class Level { Error, Warn, Info, Debug };
using Log = std::function<void(Level, const std::string&)>;

enum class Phase { Disconnected, Greeting, Running };
enum class Registration {
    Waiting,     // not connected, or no SWAPCHAIN_STATUS yet
    Registered,  // frames may use it
    Refused,     // the server cannot take it; until the next connection
};

// The images of one swapchain, for the server.
struct Surfaces {
    uint32_t format = 0;  // RcaxPixelFormat
    uint32_t width = 0, height = 0;
    struct One {
        uint32_t id = 0;                // IOSurfaceGetID
        std::shared_ptr<void> surface;  // keeps it alive while its port travels; null in tests
    };
    std::vector<One> images;
};

// What the client needs of the outside.
struct Outside {
    // Queues one message for the server. Called with the client's lock held:
    // it must neither wait nor call the client.
    std::function<void(uint16_t type, const void* payload, uint32_t size)> send;
    // Sends the surfaces' ports to the Mach service (RCAX_TRANSFER_MACH_PORT);
    // false if that did not work. Null: the client can only name ids.
    std::function<bool(const Surfaces&, const std::string& service, const RcaxSurfaceTag& first)> send_ports;
    // Every CONFIG and every TRACKING_STATE, without the lock.
    std::function<void(const RcaxConfig&)> configured;
    std::function<void(const RcaxTrackingState&)> tracked;
    Log log;
};

// CONFIG with everything usable: a server that has no headset yet may leave
// values open.
RcaxConfig sensible(RcaxConfig config);

class Client {
public:
    Client(Outside outside, const RcaxHello& hello);

    // --- the connection's thread
    void connected();
    // False: the connection is to be closed. What is to be sent before that is queued.
    bool handle(uint16_t type, const uint8_t* payload, uint32_t size);
    // The stream breaks the protocol: tells the server why.
    void complain(uint32_t code, const std::string& what);
    void disconnected();

    // --- state
    Phase phase() const;
    bool headset() const;  // Running, and CONFIG says a headset is there
    // The last CONFIG, also after the connection is lost; false: never one.
    bool config(RcaxConfig* out) const;
    uint64_t connections() const;  // counts the CONFIGs that began a connection
    bool wait_for_headset(std::chrono::nanoseconds timeout) const;
    // Set for the code of an ERROR the server sent on the last connection, 0 otherwise.
    uint32_t refused_with() const;

    // --- swapchains
    uint32_t add_swapchain(Surfaces surfaces);
    void remove_swapchain(uint32_t id);
    Registration registration(uint32_t id) const;

    // --- images: one is taken for a frame that is being made, stays taken
    // while the server has it, and is free again after its release.
    struct ImageName {
        uint32_t swapchain = 0, index = 0;
        bool operator==(const ImageName&) const = default;
    };
    void take(ImageName image);
    void give_back(ImageName image);
    bool taken(ImageName image) const;
    // False after the timeout.
    bool wait_free(ImageName image, std::chrono::nanoseconds timeout) const;

    // Sends FRAME_SUBMIT with the next frame_id and takes over the hold that
    // take() put on each image of the frame (once per different image). 0, and
    // the images are free again, if there is nobody to send it to.
    uint64_t submit(RcaxFrameSubmit frame);
    uint32_t frames_out() const;  // submitted and not released

    void haptic(const RcaxHapticEvent& event);
    // SESSION_STATE, also told to every later server.
    void running(bool running);
    // BYE, if there is a connection.
    void bye();

    struct Counts {
        uint64_t submitted = 0, encoded = 0, dropped = 0, invalid = 0;
    };
    Counts counts() const;

private:
    struct Swapchain {
        Surfaces surfaces;
        Registration state = Registration::Waiting;
        bool sent = false;    // SWAPCHAIN_REGISTER went out on this connection
        bool handing = false; // its ports are on their way
        uint32_t transfer = 0, tried = 0;
    };
    struct Frame {
        ImageName images[2];
        uint32_t count = 0;
    };
    void configure(const RcaxConfig& config);
    void status(const RcaxSwapchainStatus& status);
    void release(const RcaxFrameRelease& release);
    void drop(ImageName image);  // lock_ held
    void register_all();         // lock_ not held
    void log(Level level, const std::string& text) const;

    const Outside outside_;
    const RcaxHello hello_;
    mutable std::mutex lock_;
    mutable std::condition_variable changed_;
    Phase phase_ = Phase::Disconnected;
    RcaxConfig config_{};
    bool has_config_ = false;
    bool running_ = false;
    uint64_t connection_ = 0;   // counts connected()
    uint64_t configured_ = 0;
    uint32_t error_ = 0;
    uint32_t next_swapchain_ = 1;
    std::map<uint32_t, Swapchain> swapchains_;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> holds_;  // image -> frames that have it
    std::map<uint64_t, Frame> frames_;
    uint64_t next_frame_ = 1;
    Counts counts_;
};

}  // namespace axrb::hle::rincast
