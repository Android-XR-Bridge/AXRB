#pragma once
// A decoder as Android's MediaCodec presents it: numbered input and output
// buffers, a thread of its own that decodes, and end of stream, flush and
// format changes in the order MediaCodec's documentation gives them. The Java
// class (media_natives.cpp) and libmediandk.so (libmediandk.cpp) are both
// views of this.

#include "../../media_engine.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace axrb::hle {

struct CodecSettings {
    int32_t width = 0, height = 0, sample_rate = 0, channels = 0, max_input_size = 0;
    bool adts = false;
    std::vector<std::vector<uint8_t>> csd;
    uint64_t surface = 0;  // android.view.Surface.mNativeObject; 0: frames come as bytes
    bool async = false;    // events (next_event) instead of dequeue_*
};

class CodecSession {
public:
    static constexpr int kTryAgain = -1, kFormatChanged = -2;  // MediaCodec.INFO_*
    static constexpr int32_t kKeyFrame = 1, kCodecConfig = 2, kEndOfStream = 4;
    struct BufferInfo {
        int32_t offset = 0, size = 0;
        int64_t time_us = 0;
        int32_t flags = 0;
    };
    struct Event {
        enum Kind { kNone, kInput, kOutput, kFormat, kError, kClosed } kind = kNone;
        int index = -1;
        BufferInfo info;
    };

    // Null when there is no decoder for the type.
    static std::shared_ptr<CodecSession> create(const std::string& mime);
    ~CodecSession();

    // Each false where MediaCodec throws IllegalStateException.
    bool configure(const CodecSettings& settings);
    bool start();
    bool stop();
    bool flush();
    void release();

    // `timeout_us` < 0: no limit.
    int dequeue_input(int64_t timeout_us);
    uint8_t* input_buffer(int index, size_t* capacity);
    bool queue_input(int index, size_t offset, size_t size, int64_t time_us, int32_t flags);
    int dequeue_output(BufferInfo* info, int64_t timeout_us);
    // The bytes of a decoded buffer; null with a surface.
    uint8_t* output_buffer(int index, size_t* size);
    media::PicturePtr output_picture(int index);
    // `show_at_ns` (CLOCK_MONOTONIC) 0: at once.
    bool release_output(int index, bool render, int64_t show_at_ns);
    bool set_surface(uint64_t surface);
    // The next event of an asynchronous codec; blocks.
    Event next_event();

    media::OutputFormat output_format();
    const std::string& mime() const { return mime_name_; }
    bool video() const { return mime_->video; }
    bool failed() const { return failed_; }

private:
    explicit CodecSession(const media::Mime* mime, std::string name) : mime_(mime), mime_name_(std::move(name)) {}

    struct Input {
        std::vector<uint8_t> bytes;
        bool owned_by_app = false;
    };
    struct Work {
        int index;
        size_t offset, size;
        int64_t time_us;
        int32_t flags;
    };
    struct Output {
        bool used = false, taken = false;
        BufferInfo info;
        std::vector<uint8_t> bytes;
        std::shared_ptr<media::Picture> picture;
    };
    enum class State { kIdle, kConfigured, kRunning, kFlushed, kReleased };

    void work();
    bool emit(uint32_t generation, media::Codec::Frame&& frame, int32_t flags);
    void reset_buffers();     // lock_ held
    void stop_thread();
    template <class Ready>
    bool wait(std::unique_lock<std::mutex>& held, int64_t timeout_us, Ready ready);

    const media::Mime* mime_;
    const std::string mime_name_;
    CodecSettings settings_;
    std::unique_ptr<media::Codec> codec_;  // null: PCM, passed on as it is
    std::mutex codec_lock_;                // decoding; taken before lock_

    std::mutex lock_;  // everything below
    std::condition_variable changed_;
    State state_ = State::kIdle;
    std::thread thread_;
    bool quit_ = false;
    uint32_t generation_ = 0;  // changes with each flush: work of before is void
    std::vector<Input> inputs_;
    std::deque<int> free_inputs_;
    std::deque<Work> queued_;
    std::vector<Output> outputs_;
    std::deque<int> ready_outputs_;    // kFormatChanged between buffers
    uint32_t seen_format_ = 0;
    media::OutputFormat format_{};
    uint64_t surface_ = 0;
    std::atomic<bool> failed_{false};
    bool error_told_ = false;
};

}  // namespace axrb::hle
