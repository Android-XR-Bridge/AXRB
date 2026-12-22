#pragma once
// The messages of the bridge (rincast_axrb_bridge.h) in a stream of bytes:
// taken out of it however the reads cut them, and put into it.

#include "../rincast_axrb_bridge.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace axrb::hle::rincast {

class MessageReader {
public:
    // One whole message of a known type, its payload at least as long as the
    // type's structure. False: read no further (the connection ends).
    using Handler = std::function<bool(uint16_t type, const uint8_t* payload, uint32_t size)>;

    // The next bytes of the stream. False once the stream is not to be read
    // any more: a bad header (then error() is set) or the handler's word.
    bool push(const uint8_t* bytes, size_t size, const Handler& handler);
    RcaxHeaderCheck error() const { return error_; }
    uint64_t skipped() const { return skipped_; }  // messages of unknown types
    // For a new connection.
    void reset();

private:
    std::vector<uint8_t> kept_;   // the start of a message that is not whole yet
    uint64_t skip_ = 0;           // what is left of the payload of an unknown message
    uint64_t skipped_ = 0;
    RcaxHeaderCheck error_ = RCAX_HEADER_OK;
    bool ended_ = false;
};

// Appends one message to `out`.
void append_message(std::vector<uint8_t>* out, uint16_t type, const void* payload, uint32_t size, uint32_t sequence);

const char* message_name(uint16_t type);
const char* header_error(RcaxHeaderCheck check);

}  // namespace axrb::hle::rincast
