#include "pose_server.h"

#include <cstdio>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

namespace axrb::linux_host {

bool PoseServer::listen(const std::string& address, uint16_t port, std::string* error)
{
    return listener_.open(address, port, error);
}

void PoseServer::start()
{
    acceptThread_ = std::thread([this] { accept_loop(); });
}

void PoseServer::stop()
{
    if (acceptThread_.joinable()) acceptThread_.join();
    listener_.close();
    poses_.wake_all();
    reap(true);
}

void PoseServer::accept_loop()
{
    while (!stop_requested().load()) {
        const int fd = listener_.accept_client();
        reap(false);
        if (fd < 0) continue;
        int noDelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
        std::fprintf(stderr, "AXRB TCP: client connected\n");
        auto client = std::make_unique<Client>();
        client->fd = fd;
        Client* raw = client.get();
        std::lock_guard lock(clientsMutex_);
        clients_.push_back(std::move(client));
        raw->thread = std::thread([this, raw] { serve(*raw); });
    }
}

void PoseServer::serve(Client& client)
{
    uint64_t generation = 0;
    while (!stop_requested().load()) {
        const protocol::PoseFrame frame = poses_.wait(generation);
        if (!send_exact(client.fd, &frame, sizeof(frame))) {
            if (!stop_requested().load()) std::fprintf(stderr, "AXRB TCP: client disconnected\n");
            break;
        }
    }
    shutdown(client.fd, SHUT_RDWR);
    client.done = true;
}

void PoseServer::reap(bool all)
{
    std::list<std::unique_ptr<Client>> finished;
    {
        std::lock_guard lock(clientsMutex_);
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (all || (*it)->done.load()) {
                if (all) shutdown((*it)->fd, SHUT_RDWR);
                finished.push_back(std::move(*it));
                it = clients_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& client : finished) {
        if (client->thread.joinable()) client->thread.join();
        close_fd(client->fd);
    }
}

} // namespace axrb::linux_host
