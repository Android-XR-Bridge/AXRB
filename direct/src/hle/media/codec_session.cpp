#include "codec_session.h"

#include "surface_queue.h"

#include "../display.h"

#include <chrono>

namespace axrb::hle {

using namespace media;

namespace {
constexpr size_t kInputs = 8;
// Decoded buffers an app may hold back: a renderer keeps a few frames ready.
constexpr size_t kVideoOutputs = 12, kAudioOutputs = 16;
}  // namespace

std::shared_ptr<CodecSession> CodecSession::create(const std::string& name) {
    const Mime* mime = mime_named(name);
    if (!mime) return nullptr;
    return std::shared_ptr<CodecSession>(new CodecSession(mime, name));
}

CodecSession::~CodecSession() { release(); }

template <class Ready>
bool CodecSession::wait(std::unique_lock<std::mutex>& held, int64_t timeout_us, Ready ready) {
    if (timeout_us < 0) {
        changed_.wait(held, ready);
        return true;
    }
    return changed_.wait_for(held, std::chrono::microseconds(std::min<int64_t>(timeout_us, 3600ll * 1000000)), ready);
}

void CodecSession::reset_buffers() {
    ++generation_;
    queued_.clear();
    free_inputs_.clear();
    for (size_t i = 0; i < inputs_.size(); ++i) {
        inputs_[i].owned_by_app = false;
        free_inputs_.push_back(static_cast<int>(i));
    }
    for (Output& o : outputs_) o = {};
    ready_outputs_.clear();
    changed_.notify_all();
}

bool CodecSession::configure(const CodecSettings& settings) {
    prepare_thread();
    std::lock_guard<std::mutex> decoding(codec_lock_);
    {
        std::lock_guard<std::mutex> held(lock_);
        if (state_ != State::kIdle) return false;
    }
    settings_ = settings;
    failed_ = false;
    error_told_ = false;
    if (!is_pcm(*mime_)) {
        codec_ = std::make_unique<Codec>(mime_);
        if (surfaces_keep_pictures()) codec_->reuse_pictures();
        CodecConfig config{settings.width, settings.height, settings.sample_rate, settings.channels, settings.adts ? 1 : 0};
        std::vector<uint8_t> joined[2];
        // The engine takes two; what follows belongs to neither Opus nor the
        // decoder's needs, and parameter sets can be joined.
        for (size_t i = 0; i < settings.csd.size(); ++i) {
            if (i >= 2 && !mime_->video) break;
            auto& to = joined[std::min<size_t>(i, 1)];
            to.insert(to.end(), settings.csd[i].begin(), settings.csd[i].end());
        }
        for (int i = 0; i < 2; ++i) config.csd[i] = reinterpret_cast<uint64_t>(joined[i].data()), config.csd_size[i] = static_cast<int32_t>(joined[i].size());
        if (codec_->configure(config, 0) != 0) {
            codec_.reset();
            return false;
        }
    }
    std::lock_guard<std::mutex> held(lock_);
    size_t capacity = settings.max_input_size > 0 ? static_cast<size_t>(settings.max_input_size) : 0;
    if (mime_->video) capacity = std::max({capacity, size_t{1} << 20, size_t{static_cast<uint32_t>(std::max(settings.width, 0))} * static_cast<uint32_t>(std::max(settings.height, 0)) * 3 / 4});
    else capacity = std::max(capacity, size_t{64} << 10);
    inputs_.resize(kInputs);
    for (Input& i : inputs_) i.bytes.resize(capacity);
    outputs_.resize(mime_->video ? kVideoOutputs : kAudioOutputs);
    surface_ = mime_->video ? settings.surface : 0;
    seen_format_ = 0;
    format_ = {};
    if (codec_) {
        codec_->format(format_);
    } else {
        copy_string(format_.mime, "audio/raw");
        format_.sample_rate = settings.sample_rate;
        format_.channels = settings.channels;
        format_.pcm_encoding = 2;
    }
    reset_buffers();
    state_ = State::kConfigured;
    return true;
}

bool CodecSession::start() {
    prepare_thread();
    {
        std::lock_guard<std::mutex> held(lock_);
        if (state_ == State::kFlushed) {  // an asynchronous codec goes on after flush()
            state_ = State::kRunning;
            changed_.notify_all();
            return true;
        }
        if (state_ != State::kConfigured) return false;
    }
    if (codec_ && codec_->start() != 0) return false;
    std::lock_guard<std::mutex> held(lock_);
    state_ = State::kRunning;
    quit_ = false;
    thread_ = std::thread([this] { work(); });
    changed_.notify_all();
    return true;
}

void CodecSession::stop_thread() {
    std::thread thread;
    {
        std::lock_guard<std::mutex> held(lock_);
        quit_ = true;
        ++generation_;
        changed_.notify_all();
        thread.swap(thread_);
    }
    if (thread.joinable()) thread.join();
}

bool CodecSession::stop() {
    prepare_thread();
    {
        std::lock_guard<std::mutex> held(lock_);
        if (state_ == State::kReleased) return false;
    }
    stop_thread();
    std::lock_guard<std::mutex> decoding(codec_lock_);
    codec_.reset();
    std::lock_guard<std::mutex> held(lock_);
    reset_buffers();
    state_ = State::kIdle;
    changed_.notify_all();
    return true;
}

void CodecSession::release() {
    if (!stop()) return;
    std::lock_guard<std::mutex> held(lock_);
    state_ = State::kReleased;
    inputs_.clear();
    outputs_.clear();
    free_inputs_.clear();
    changed_.notify_all();
}

bool CodecSession::flush() {
    prepare_thread();
    {
        std::lock_guard<std::mutex> held(lock_);
        if (state_ != State::kRunning && state_ != State::kFlushed) return false;
        reset_buffers();  // ends the thread's wait for a free output
        if (settings_.async) state_ = State::kFlushed;
    }
    std::lock_guard<std::mutex> decoding(codec_lock_);
    if (codec_) codec_->flush();
    return true;
}

void CodecSession::work() {
    prepare_thread();
    std::unique_lock<std::mutex> held(lock_);
    for (;;) {
        changed_.wait(held, [&] { return quit_ || !queued_.empty(); });
        if (quit_) return;
        const Work item = queued_.front();
        queued_.pop_front();
        const uint32_t generation = generation_;
        held.unlock();
        {
            std::unique_lock<std::mutex> decoding(codec_lock_);
            held.lock();
            const bool valid = generation == generation_ && !quit_;
            const uint64_t surface = surface_;
            held.unlock();
            if (valid && !codec_) {
                Codec::Frame frame;
                frame.time_us = item.time_us;
                const uint8_t* data = inputs_[item.index].bytes.data() + item.offset;
                if (!(item.flags & kCodecConfig)) frame.bytes.assign(data, data + item.size);
                if (!frame.bytes.empty() || (item.flags & kEndOfStream)) emit(generation, std::move(frame), item.flags & kEndOfStream);
            } else if (valid) {
                codec_->keep_on_gpu(surface && surface_shows_gpu_pictures(surface));
                const int64_t status = codec_->input(inputs_[item.index].bytes.data() + item.offset, item.size, item.time_us, item.flags);
                if (status != 0 && status != kErrorMalformed) {  // a damaged frame is skipped, as devices do
                    failed_ = true;
                    LOGW("media", "MediaCodec %s failed (%lld)", mime_name_.c_str(), static_cast<long long>(status));
                }
                Codec::Frame frame;
                bool going = true;
                while (going && codec_->take(frame)) going = emit(generation, std::move(frame), 0);
                if (going && (item.flags & kEndOfStream)) {
                    Codec::Frame end;
                    end.time_us = item.time_us;
                    emit(generation, std::move(end), kEndOfStream);
                }
            }
        }
        held.lock();
        if (generation == generation_) {
            free_inputs_.push_back(item.index);
            changed_.notify_all();
        }
    }
}

// Hands a decoded buffer to the app once an output is free. False when a
// flush or stop came first. codec_lock_ held.
bool CodecSession::emit(uint32_t generation, Codec::Frame&& frame, int32_t flags) {
    std::unique_lock<std::mutex> held(lock_);
    const auto unused = [&] { return std::find_if(outputs_.begin(), outputs_.end(), [](const Output& o) { return !o.used; }); };
    changed_.wait(held, [&] { return quit_ || generation != generation_ || unused() != outputs_.end(); });
    if (quit_ || generation != generation_) return false;
    const bool data = frame.picture || !frame.bytes.empty();
    if (const uint32_t now = codec_ ? codec_->format_generation() : 1; now != seen_format_ && data) {
        seen_format_ = now;
        if (codec_) codec_->format(format_);
        ready_outputs_.push_back(kFormatChanged);
    }
    const auto slot = unused();
    slot->used = true;
    slot->taken = false;
    slot->info = {0, static_cast<int32_t>(frame.picture ? frame.picture->stored_size() : frame.bytes.size()), frame.time_us, flags};
    slot->picture = std::move(frame.picture);
    slot->bytes = std::move(frame.bytes);
    ready_outputs_.push_back(static_cast<int>(slot - outputs_.begin()));
    changed_.notify_all();
    return true;
}

int CodecSession::dequeue_input(int64_t timeout_us) {
    std::unique_lock<std::mutex> held(lock_);
    wait(held, timeout_us, [&] { return state_ != State::kRunning || failed_ || !free_inputs_.empty(); });
    if (state_ != State::kRunning || failed_ || free_inputs_.empty()) return kTryAgain;
    const int index = free_inputs_.front();
    free_inputs_.pop_front();
    inputs_[index].owned_by_app = true;
    return index;
}

uint8_t* CodecSession::input_buffer(int index, size_t* capacity) {
    std::lock_guard<std::mutex> held(lock_);
    if (index < 0 || index >= static_cast<int>(inputs_.size()) || !inputs_[index].owned_by_app) return nullptr;
    if (capacity) *capacity = inputs_[index].bytes.size();
    return inputs_[index].bytes.data();
}

bool CodecSession::queue_input(int index, size_t offset, size_t size, int64_t time_us, int32_t flags) {
    std::lock_guard<std::mutex> held(lock_);
    if (state_ != State::kRunning || index < 0 || index >= static_cast<int>(inputs_.size()) || !inputs_[index].owned_by_app) return false;
    if (offset > inputs_[index].bytes.size() || size > inputs_[index].bytes.size() - offset) return false;
    inputs_[index].owned_by_app = false;
    queued_.push_back({index, offset, size, time_us, flags});
    changed_.notify_all();
    return true;
}

int CodecSession::dequeue_output(BufferInfo* info, int64_t timeout_us) {
    std::unique_lock<std::mutex> held(lock_);
    wait(held, timeout_us, [&] { return state_ != State::kRunning || failed_ || !ready_outputs_.empty(); });
    if (state_ != State::kRunning || ready_outputs_.empty()) return kTryAgain;
    const int index = ready_outputs_.front();
    ready_outputs_.pop_front();
    if (index < 0) return index;
    outputs_[index].taken = true;
    if (info) *info = outputs_[index].info;
    return index;
}

uint8_t* CodecSession::output_buffer(int index, size_t* size) {
    std::lock_guard<std::mutex> held(lock_);
    if (index < 0 || index >= static_cast<int>(outputs_.size()) || !outputs_[index].taken || surface_) return nullptr;
    Output& o = outputs_[index];
    auto& bytes = o.picture ? o.picture->bytes : o.bytes;
    if (size) *size = bytes.size();
    static uint8_t none[16];
    return bytes.empty() ? none : bytes.data();
}

PicturePtr CodecSession::output_picture(int index) {
    PicturePtr picture;
    {
        std::lock_guard<std::mutex> held(lock_);
        if (index < 0 || index >= static_cast<int>(outputs_.size()) || !outputs_[index].taken) return nullptr;
        picture = outputs_[index].picture;
    }
    return picture_in_memory(std::move(picture));
}

bool CodecSession::release_output(int index, bool render, int64_t show_at_ns) {
    std::shared_ptr<Picture> picture;
    uint64_t surface = 0;
    {
        std::lock_guard<std::mutex> held(lock_);
        if (index < 0 || index >= static_cast<int>(outputs_.size()) || !outputs_[index].taken) return false;
        surface = surface_;
        picture = std::move(outputs_[index].picture);
        outputs_[index] = {};
        changed_.notify_all();
    }
    if (render && surface && picture) {
        picture->show_at_ns = show_at_ns;
        surface_present(surface, std::move(picture));  // may wait for the consumer
    }
    return true;
}

bool CodecSession::set_surface(uint64_t surface) {
    std::lock_guard<std::mutex> held(lock_);
    if (state_ == State::kReleased || !surface_ || !surface) return false;
    surface_ = surface;
    return true;
}

CodecSession::Event CodecSession::next_event() {
    std::unique_lock<std::mutex> held(lock_);
    for (;;) {
        changed_.wait(held, [&] {
            return state_ == State::kReleased || state_ == State::kIdle ||
                   (state_ == State::kRunning && ((failed_ && !error_told_) || !ready_outputs_.empty() || !free_inputs_.empty()));
        });
        Event e;
        if (state_ != State::kRunning) {
            e.kind = Event::kClosed;
            return e;
        }
        if (failed_ && !error_told_) {
            error_told_ = true;
            e.kind = Event::kError;
            return e;
        }
        if (!ready_outputs_.empty()) {
            e.index = ready_outputs_.front();
            ready_outputs_.pop_front();
            if (e.index == kFormatChanged) {
                e.kind = Event::kFormat;
            } else {
                e.kind = Event::kOutput;
                outputs_[e.index].taken = true;
                e.info = outputs_[e.index].info;
            }
            return e;
        }
        if (!free_inputs_.empty() && !failed_) {
            e.kind = Event::kInput;
            e.index = free_inputs_.front();
            free_inputs_.pop_front();
            inputs_[e.index].owned_by_app = true;
            return e;
        }
        if (failed_) changed_.wait(held);  // nothing but the end follows an error
    }
}

OutputFormat CodecSession::output_format() {
    std::lock_guard<std::mutex> held(lock_);
    return format_;
}

}  // namespace axrb::hle
