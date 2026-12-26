#pragma once
// media_engine.h for hosts without a media engine yet (macOS, Linux): every
// media file is refused and there is no decoder, as on a device without the
// codec. Raw PCM needs none and plays.

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace axrb::media {

struct Mime {
    const char* mime;
    bool video;
};
inline const Mime kMimes[] = {{"audio/raw", false}};
inline const Mime* mime_named(const std::string& name) {
    for (const Mime& m : kMimes)
        if (name == m.mime) return &m;
    return nullptr;
}
inline bool is_pcm(const Mime&) { return true; }
inline bool decoder_exists(const Mime&) { return true; }
inline void prepare_thread() {}

class Extractor {
public:
    std::mutex calls;  // held by the dispatcher for each call
    struct Track {
        TrackInfo info{};
        std::vector<std::vector<uint8_t>> csd;
        bool selected = false;
        bool is_video() const { return false; }
    };
    int64_t open_file(const std::wstring&, uint64_t, uint64_t) { return refuse(); }
    int64_t open_source(std::shared_ptr<ByteSource>) { return refuse(); }
    int64_t open_url(const std::wstring&) { return refuse(); }
    size_t track_count() const { return 0; }
    const Track* track(uint64_t) const { return nullptr; }
    std::string file_format() const { return "application/octet-stream"; }
    int64_t select(uint64_t, bool) { return kErrorInvalidOperation; }
    enum SeekMode { kPreviousSync, kNextSync, kClosestSync };
    int64_t seek(int64_t, int = kPreviousSync) { return 0; }
    bool current() { return false; }
    bool advance() { return false; }
    int64_t time_us() const { return -1; }
    int32_t sample_track() const { return -1; }
    int32_t sample_flags() const { return 0; }
    const std::vector<uint8_t>& sample() const { return sample_; }

private:
    int64_t refuse() {
        LOGW("media", "media files cannot be read on this system yet");
        return kErrorUnsupported;
    }
    std::vector<uint8_t> sample_;
};

class Codec {
public:
    struct Frame {
        int64_t time_us = 0;
        uint64_t sequence = 0;
        std::vector<uint8_t> bytes;        // PCM
        std::shared_ptr<Picture> picture;  // video
    };
    explicit Codec(const Mime* mime) : mime_(mime) {}
    const char* mime() const { return mime_->mime; }
    void reuse_pictures() {}
    void keep_on_gpu(bool) {}
    int64_t configure(const CodecConfig&, int64_t) { return kErrorUnsupported; }
    int64_t start() { return kErrorInvalidOperation; }
    void stop() {}
    void flush() {}
    int64_t input(const uint8_t*, size_t, int64_t, int32_t) { return kErrorInvalidOperation; }
    bool take(Frame&) { return false; }
    void format(OutputFormat& out) const { out = {}; }
    uint32_t format_generation() const { return 1; }
    bool video() const { return mime_->video; }

private:
    const Mime* mime_;
};

}  // namespace axrb::media
