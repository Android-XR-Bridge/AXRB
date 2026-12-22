#pragma once
// The connection to the RinCast server: a Unix domain socket and the thread
// that connects it, reads it for the client (client.h) and connects it again
// when it is lost.

#include "client.h"
#include "framing.h"

#include <atomic>
#include <string>
#include <thread>

namespace axrb::hle::rincast {

// The path of RINCAST_BRIDGE_SOCKET, or the default one.
std::string socket_path();

class Link {
public:
    Link(std::string path, Log log);
    ~Link();  // stops
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // `client` gets send() as its Outside::send and must live until stop().
    void start(Client& client);
    // Sends BYE and ends the connection.
    void stop();

    // Queues a message, from any thread. What the socket does not take at once
    // is sent by the link's thread: the caller never waits for the server.
    void send(uint16_t type, const void* payload, uint32_t size);

private:
#if defined(_WIN32)
    using Socket = uintptr_t;
#else
    using Socket = int;
#endif
    static constexpr Socket kNone = static_cast<Socket>(-1);
    // A server that reads nothing for so long is as good as gone.
    static constexpr size_t kMostWaiting = 4 << 20;

    void run();
    bool open();
    void serve();
    bool flush();         // out_lock_ held
    void close_socket();  // the link's thread

    const std::string path_;
    const Log log_;
    Client* client_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stop_{false};

    std::mutex out_lock_;  // socket_ and what follows
    std::condition_variable wake_;
    Socket socket_ = kNone;
    std::vector<uint8_t> waiting_;
    size_t sent_ = 0;  // of waiting_
    uint32_t sequence_ = 0;
    bool broken_ = false;
};

}  // namespace axrb::hle::rincast
