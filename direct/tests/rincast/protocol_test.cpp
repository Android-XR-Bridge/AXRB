// The bridge's messages in a stream of bytes (rincast/framing.h) and the
// tracking file's sequence lock (rincast_axrb_bridge.h). No sockets, no GPU.

#include "check.h"
#include "hle/xr/rincast/framing.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

using namespace axrb::hle::rincast;

namespace {

using Bytes = std::vector<uint8_t>;
struct Got {
    uint16_t type;
    Bytes payload;
    bool operator==(const Got&) const = default;
};

template <class T>
void put(Bytes* out, uint16_t type, const T& message, uint32_t sequence = 0) {
    append_message(out, type, &message, sizeof message, sequence);
}

// Reads `stream` in pieces of `piece` bytes.
std::vector<Got> read(const Bytes& stream, size_t piece, MessageReader* reader, bool* ok = nullptr) {
    std::vector<Got> got;
    bool fine = true;
    for (size_t at = 0; at < stream.size() && fine; at += piece)
        fine = reader->push(stream.data() + at, std::min(piece, stream.size() - at), [&](uint16_t type, const uint8_t* payload, uint32_t size) {
            got.push_back({type, Bytes(payload, payload + size)});
            return true;
        });
    if (ok) *ok = fine;
    return got;
}

void whole_messages() {
    Bytes stream;
    RcaxHapticEvent haptic{RCAX_RIGHT, 0.5f, 160, 0, 20'000'000};
    RcaxFrameSubmit frame{};
    frame.frame_id = 7;
    frame.eye[1].width = 99;
    put(&stream, RCAX_MSG_HAPTIC_EVENT, haptic, 0);
    append_message(&stream, RCAX_MSG_BYE, nullptr, 0, 1);
    put(&stream, RCAX_MSG_FRAME_SUBMIT, frame, 2);

    RcaxHeader header;
    std::memcpy(&header, stream.data(), sizeof header);
    CHECK(header.magic == RCAX_MAGIC && header.version == 1 && header.type == RCAX_MSG_HAPTIC_EVENT && header.length == sizeof haptic && header.sequence == 0);
    CHECK(stream[0] == 0x58 && stream[1] == 0x41 && stream[2] == 0x43 && stream[3] == 0x52);  // as the contract writes them
    std::memcpy(&header, stream.data() + sizeof header + sizeof haptic, sizeof header);
    CHECK(header.type == RCAX_MSG_BYE && header.length == 0 && header.sequence == 1);

    MessageReader all;
    const std::vector<Got> expected = read(stream, stream.size(), &all);
    CHECK(expected.size() == 3);
    CHECK(expected.size() == 3 && expected[1].type == RCAX_MSG_BYE && expected[1].payload.empty());
    CHECK(expected.size() == 3 && std::memcmp(expected[2].payload.data(), &frame, sizeof frame) == 0);
    // However the reads cut them.
    for (size_t piece = 1; piece < stream.size(); ++piece) {
        MessageReader reader;
        bool ok = false;
        CHECK(read(stream, piece, &reader, &ok) == expected && ok);
    }
}

void unknown_and_longer() {
    // Unknown types are skipped, whatever is in them and wherever they are cut.
    Bytes stream;
    const Bytes noise(5000, 0xee);
    append_message(&stream, 0x7777, noise.data(), static_cast<uint32_t>(noise.size()), 0);
    append_message(&stream, 0x0999, nullptr, 0, 1);
    // A later minor version's CONFIG has more behind the structure.
    Bytes longer(sizeof(RcaxConfig) + 12, 3);
    append_message(&stream, RCAX_MSG_CONFIG, longer.data(), static_cast<uint32_t>(longer.size()), 2);
    append_message(&stream, 0x7777, noise.data(), 17, 3);
    append_message(&stream, RCAX_MSG_BYE, nullptr, 0, 4);
    for (const size_t piece : {size_t{1}, size_t{7}, size_t{16}, size_t{17}, size_t{1000}, size_t{5016}, stream.size()}) {
        MessageReader reader;
        bool ok = false;
        const auto got = read(stream, piece, &reader, &ok);
        CHECK(ok && got.size() == 2 && reader.skipped() == 3);
        CHECK(got.size() == 2 && got[0].payload == longer && got[1].type == RCAX_MSG_BYE);
    }
}

void errors() {
    const auto check = [](RcaxHeader header, RcaxHeaderCheck expected) {
        Bytes stream;
        append_message(&stream, RCAX_MSG_BYE, nullptr, 0, 0);
        const auto* h = reinterpret_cast<const uint8_t*>(&header);
        stream.insert(stream.end(), h, h + sizeof header);
        stream.resize(stream.size() + 64);
        for (const size_t piece : {size_t{1}, size_t{20}, stream.size()}) {
            MessageReader reader;
            bool ok = true;
            const auto got = read(stream, piece, &reader, &ok);
            CHECK(got.size() == 1);  // what came before it counts
            CHECK(!ok && reader.error() == expected);
            // Nothing is read behind an error, until a new connection.
            CHECK(!reader.push(stream.data(), 16, [](uint16_t, const uint8_t*, uint32_t) { return true; }));
            reader.reset();
            CHECK(reader.error() == RCAX_HEADER_OK && reader.push(stream.data(), 16, [](uint16_t, const uint8_t*, uint32_t) { return true; }));
        }
    };
    RcaxHeader h = rcax_header(RCAX_MSG_BYE, 0, 1);
    h.magic = 0x12345678;
    check(h, RCAX_HEADER_BAD_MAGIC);
    h = rcax_header(RCAX_MSG_BYE, 0, 1);
    h.version = 2;
    check(h, RCAX_HEADER_BAD_VERSION);
    check(rcax_header(RCAX_MSG_CONFIG, RCAX_MAX_PAYLOAD + 1, 1), RCAX_HEADER_TOO_LONG);
    check(rcax_header(0x7777, 0xffffffff, 1), RCAX_HEADER_TOO_LONG);
    check(rcax_header(RCAX_MSG_CONFIG, sizeof(RcaxConfig) - 1, 1), RCAX_HEADER_TOO_SHORT);
    check(rcax_header(RCAX_MSG_FRAME_RELEASE, 0, 1), RCAX_HEADER_TOO_SHORT);

    // The handler ends it.
    Bytes stream;
    append_message(&stream, RCAX_MSG_BYE, nullptr, 0, 0);
    append_message(&stream, RCAX_MSG_BYE, nullptr, 0, 1);
    MessageReader reader;
    int calls = 0;
    CHECK(!reader.push(stream.data(), stream.size(), [&](uint16_t, const uint8_t*, uint32_t) { return ++calls, false; }));
    CHECK(calls == 1 && reader.error() == RCAX_HEADER_OK);
}

void names() {
    for (const uint16_t type : {RCAX_MSG_HELLO, RCAX_MSG_CONFIG, RCAX_MSG_FRAME_SUBMIT, RCAX_MSG_BYE}) CHECK(std::string(message_name(type)) != message_name(0x7777));
    CHECK(std::string(header_error(RCAX_HEADER_BAD_MAGIC)) != header_error(RCAX_HEADER_TOO_LONG));
}

// A reader never sees half of a sample.
void tracking_file() {
    static RcaxTrackingShm shm{};
    RcaxTrackingState state{};
    CHECK(!rcax_tracking_read(&shm, &state));  // not one yet
    shm.magic = RCAX_MAGIC;
    shm.version = RCAX_VERSION;
    shm.size = sizeof shm;
    CHECK(!rcax_tracking_read(&shm, &state));  // nothing written
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        RcaxTrackingState s{};
        while (!stop) {
            ++s.sample_id;
            for (auto& hand : s.hand)
                for (auto& joint : hand.joints) joint.radius = static_cast<float>(s.sample_id % 1000);
            s.sample_time_ns = static_cast<int64_t>(s.sample_id);
            rcax_tracking_write(&shm, &s);
            if (s.sample_id % 8 == 0) std::this_thread::yield();
        }
    });
    int read = 0;
    bool whole = true;
    uint64_t last = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < end) {
        if (!rcax_tracking_read(&shm, &state)) continue;
        ++read;
        whole &= state.sample_time_ns == static_cast<int64_t>(state.sample_id) && state.sample_id >= last;
        last = state.sample_id;
        for (const auto& hand : state.hand)
            for (const auto& joint : hand.joints) whole &= joint.radius == static_cast<float>(state.sample_id % 1000);
    }
    stop = true;
    writer.join();
    CHECK(read > 100);
    CHECK(whole);
}

}  // namespace

int main() {
    whole_messages();
    unknown_and_longer();
    errors();
    names();
    tracking_file();
    return checks_done("rincast-bridge-protocol");
}
