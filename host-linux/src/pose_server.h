#pragma once

#include "net.h"
#include "pose_hub.h"

#include <list>
#include <memory>
#include <mutex>
#include <thread>

namespace axrb::linux_host {

// TCP 38490: streams PoseFrame records (protocol/pose_frame.h) to every
// connected guest. Each client has its own sender thread, so a stalled or
// half-open connection never delays a reconnecting game.
class PoseServer {
public:
    explicit PoseServer(PoseHub& poses) : poses_(poses) {}
    ~PoseServer() { stop(); }

    bool listen(const std::string& address, uint16_t port, std::string* error);
    void start();
    void stop();

private:
    struct Client {
        int fd = -1;
        std::thread thread;
        std::atomic<bool> done{false};
    };
    void accept_loop();
    void serve(Client& client);
    void reap(bool all);

    PoseHub& poses_;
    TcpListener listener_;
    std::thread acceptThread_;
    std::mutex clientsMutex_;
    std::list<std::unique_ptr<Client>> clients_;
};

} // namespace axrb::linux_host
