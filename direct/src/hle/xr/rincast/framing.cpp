#include "framing.h"

#include <algorithm>
#include <cstring>

namespace axrb::hle::rincast {

void MessageReader::reset() {
    kept_.clear();
    skip_ = 0;
    error_ = RCAX_HEADER_OK;
    ended_ = false;
}

bool MessageReader::push(const uint8_t* bytes, size_t size, const Handler& handler) {
    if (ended_) return false;
    // Whole messages are handled where they are; only a cut one is copied.
    const uint8_t* at = bytes;
    size_t left = size;
    if (skip_) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(skip_, left));
        skip_ -= n;
        at += n;
        left -= n;
    }
    if (!kept_.empty()) {
        kept_.insert(kept_.end(), at, at + left);
        at = kept_.data();
        left = kept_.size();
    }
    while (left >= sizeof(RcaxHeader)) {
        RcaxHeader header;
        std::memcpy(&header, at, sizeof header);
        const RcaxHeaderCheck check = rcax_check_header(&header);
        if (check == RCAX_HEADER_UNKNOWN_TYPE) {
            ++skipped_;
            const uint64_t whole = sizeof header + uint64_t{header.length};
            const size_t n = static_cast<size_t>(std::min<uint64_t>(whole, left));
            skip_ = whole - n;
            at += n;
            left -= n;
            continue;
        }
        if (check != RCAX_HEADER_OK) {
            error_ = check;
            ended_ = true;
            return false;
        }
        if (left < sizeof header + header.length) break;
        if (!handler(header.type, at + sizeof header, header.length)) {
            ended_ = true;
            return false;
        }
        at += sizeof header + header.length;
        left -= sizeof header + header.length;
    }
    if (kept_.empty()) kept_.assign(at, at + left);
    else kept_.erase(kept_.begin(), kept_.end() - static_cast<std::ptrdiff_t>(left));
    return true;
}

void append_message(std::vector<uint8_t>* out, uint16_t type, const void* payload, uint32_t size, uint32_t sequence) {
    const RcaxHeader header = rcax_header(type, size, sequence);
    const auto* h = reinterpret_cast<const uint8_t*>(&header);
    out->insert(out->end(), h, h + sizeof header);
    if (size) {
        const auto* p = static_cast<const uint8_t*>(payload);
        out->insert(out->end(), p, p + size);
    }
}

const char* message_name(uint16_t type) {
    switch (type) {
    case RCAX_MSG_HELLO: return "HELLO";
    case RCAX_MSG_SWAPCHAIN_REGISTER: return "SWAPCHAIN_REGISTER";
    case RCAX_MSG_SWAPCHAIN_UNREGISTER: return "SWAPCHAIN_UNREGISTER";
    case RCAX_MSG_FRAME_SUBMIT: return "FRAME_SUBMIT";
    case RCAX_MSG_HAPTIC_EVENT: return "HAPTIC_EVENT";
    case RCAX_MSG_SESSION_STATE: return "SESSION_STATE";
    case RCAX_MSG_CONFIG: return "CONFIG";
    case RCAX_MSG_SWAPCHAIN_STATUS: return "SWAPCHAIN_STATUS";
    case RCAX_MSG_FRAME_RELEASE: return "FRAME_RELEASE";
    case RCAX_MSG_TRACKING_STATE: return "TRACKING_STATE";
    case RCAX_MSG_ERROR: return "ERROR";
    case RCAX_MSG_BYE: return "BYE";
    default: return "an unknown message";
    }
}

const char* header_error(RcaxHeaderCheck check) {
    switch (check) {
    case RCAX_HEADER_OK: return "no error";
    case RCAX_HEADER_BAD_MAGIC: return "a wrong magic number";
    case RCAX_HEADER_BAD_VERSION: return "another protocol version";
    case RCAX_HEADER_TOO_LONG: return "a payload that is too long";
    case RCAX_HEADER_TOO_SHORT: return "a payload shorter than its structure";
    case RCAX_HEADER_UNKNOWN_TYPE: return "an unknown type";
    }
    return "?";
}

}  // namespace axrb::hle::rincast
