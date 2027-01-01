#pragma once
// A RinCast server that streams nothing: it speaks the bridge's protocol,
// plays a headset, controllers and hands, and checks what the client does.
// Written against rincast_axrb_bridge.h only, not with the client's code.

#include "hle/xr/rincast_axrb_bridge.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct FakeOptions {
    std::string path;        // of the socket
    RcaxConfig config;       // default_config()
    std::string shm;         // the tracking file; empty: on the socket
    bool still = false;      // nothing moves
    bool present = true;     // the headset is worn
    float x = 0, z = 0;      // where in the room the head and the hands are
    double tracking_hz = 250;
    double release_ms = 6;   // how long a frame is encoded
    int drop_every = 0;      // each n-th frame is dropped
    uint32_t refuse = 0;     // the RcaxSwapchainResult for registrations by id, 0: accept
    bool verbose = false;    // messages on stdout

    static RcaxConfig default_config();
};

class FakeServer {
public:
    explicit FakeServer(FakeOptions options);
    ~FakeServer();
    bool start();  // false: no socket
    void stop();

    // What came, in order. Under lock(): look at it in wait_for()'s predicate or in look().
    struct Seen {
        std::vector<RcaxHello> hellos;
        std::vector<RcaxSwapchainRegister> registered;
        std::vector<uint32_t> unregistered;
        std::vector<RcaxFrameSubmit> frames;
        std::vector<int64_t> frame_times;
        std::vector<RcaxHapticEvent> haptics;
        std::vector<uint32_t> sessions;  // SESSION_STATE.running
        int byes = 0, lost = 0;          // ends of connections, with and without BYE
        std::vector<RcaxError> errors;
        std::vector<std::string> problems;  // what the client may not do
    };
    bool wait_for(const std::function<bool(const Seen&)>& what, std::chrono::milliseconds timeout = std::chrono::seconds(5));
    Seen look();
    void clear();  // frames, haptics and sessions seen so far

    void configure(const RcaxConfig& config);  // CONFIG again
    void close_connection();                   // without BYE
    void send_bytes(const void* bytes, size_t size);
    void send(uint16_t type, const void* payload, uint32_t size);
    // Changes every tracking sample from now on. Null: as it is.
    void change_tracking(std::function<void(RcaxTrackingState*)> change);
    void hold_frames(bool hold);  // releases nothing meanwhile

    static int64_t now_ns();  // the bridge's clock

private:
#if defined(_WIN32)
    using Socket = uintptr_t;
#else
    using Socket = int;
#endif
    static constexpr Socket kNone = static_cast<Socket>(-1);
    void put(const void* bytes, size_t size);  // send_lock_ held
    void serve();
    void play();
    bool take(const RcaxHeader& header, const std::vector<uint8_t>& payload);
    void submit(const RcaxFrameSubmit& frame);
    void problem(const std::string& what);  // lock_ held
    RcaxTrackingState sample(int64_t now);

    FakeOptions options_;
    Socket listener_ = kNone, client_ = kNone;
    std::atomic<bool> stop_{false};
    std::thread server_, player_;
    std::mutex send_lock_;
    uint32_t sequence_ = 0;

    std::mutex lock_;
    std::condition_variable changed_;
    Seen seen_;
    bool greeted_ = false, hold_ = false;
    struct Held {
        uint64_t frame;
        int64_t due;
        std::vector<std::pair<uint32_t, uint32_t>> images;
    };
    std::vector<Held> held_;
    std::map<uint32_t, RcaxSwapchainRegister> swapchains_;
    uint64_t last_frame_ = 0, total_ = 0;
    std::function<void(RcaxTrackingState*)> change_;
    uint64_t sample_id_ = 0;
    RcaxTrackingShm* shm_ = nullptr;
    void* shm_mapping_ = nullptr;
};
