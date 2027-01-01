#pragma once
// The media engine: a demuxer (Extractor) and decoders (Codec) on Media
// Foundation. A Source Reader demuxes compressed samples and decoder MFTs turn
// them into PCM or frames. Used by the HLE runtime's media classes
// (hle/media/) and by the ART-based mode's libmediandk (media_codec.cpp).
//
// None of this knows about guests or Java: bytes in, bytes and frames out.

#include "log.h"
#include "media_picture.h"
#include "media_types.h"

#ifndef _WIN32
#include "media_engine_none.h"
#else

#include "mp4_edits.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <shlwapi.h>
#include <wmcodecdsp.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "d3d11.lib")

namespace axrb::media {

template <typename T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { reset(); }
    void reset() {
        if (p) p->Release();
        p = nullptr;
    }
    T** put() {
        reset();
        return &p;
    }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

inline bool media_foundation() {
    static const bool ready = [] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        return SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    }();
    return ready;
}

inline std::vector<uint8_t> buffer_bytes(IMFSample* sample) {
    std::vector<uint8_t> bytes;
    Com<IMFMediaBuffer> buffer;
    if (!sample || FAILED(sample->ConvertToContiguousBuffer(buffer.put()))) return bytes;
    BYTE* data = nullptr;
    DWORD length = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &length))) return bytes;
    bytes.assign(data, data + length);
    buffer->Unlock();
    return bytes;
}

inline std::vector<uint8_t> blob(IMFAttributes* attributes, const GUID& key) {
    UINT32 size = 0;
    std::vector<uint8_t> bytes;
    if (FAILED(attributes->GetBlobSize(key, &size)) || !size) return bytes;
    bytes.resize(size);
    if (FAILED(attributes->GetBlob(key, bytes.data(), size, nullptr))) bytes.clear();
    return bytes;
}

// --- H.264/HEVC bitstream helpers ---------------------------------------------------------

inline constexpr uint8_t kStartCode[4] = {0, 0, 0, 1};

inline bool has_start_code(const std::vector<uint8_t>& b) {
    return (b.size() >= 4 && b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1) ||
           (b.size() >= 3 && b[0] == 0 && b[1] == 0 && b[2] == 1);
}

// 4-byte length-prefixed NAL units (MP4 sample layout) to Annex B, which
// Android extractors produce and decoders accept. Annex B input is unchanged.
inline std::vector<uint8_t> to_annex_b(std::vector<uint8_t> bytes) {
    if (has_start_code(bytes)) return bytes;
    std::vector<uint8_t> out;
    size_t at = 0;
    while (at + 4 <= bytes.size()) {
        const uint32_t n = (uint32_t(bytes[at]) << 24) | (uint32_t(bytes[at + 1]) << 16) | (uint32_t(bytes[at + 2]) << 8) | bytes[at + 3];
        at += 4;
        if (n == 0 || n > bytes.size() - at) return bytes;
        out.insert(out.end(), kStartCode, kStartCode + 4);
        out.insert(out.end(), bytes.begin() + at, bytes.begin() + at + n);
        at += n;
    }
    return at == bytes.size() ? out : bytes;
}

// Annex B NAL units of a byte string, without start codes.
inline std::vector<std::pair<size_t, size_t>> nal_units(const std::vector<uint8_t>& b) {
    std::vector<std::pair<size_t, size_t>> units;
    size_t i = 0, begin = std::string::npos;
    while (i + 3 <= b.size()) {
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
            if (begin != std::string::npos) {
                size_t end = i;
                while (end > begin && b[end - 1] == 0) --end;
                units.push_back({begin, end - begin});
            }
            i += 3;
            begin = i;
        } else {
            ++i;
        }
    }
    if (begin != std::string::npos && begin < b.size()) units.push_back({begin, b.size() - begin});
    return units;
}

// avcC / hvcC configuration records to Annex B parameter sets.
inline std::vector<uint8_t> avcc_to_annex_b(const std::vector<uint8_t>& c) {
    std::vector<uint8_t> out;
    if (c.size() < 7 || c[0] != 1) return out;
    size_t at = 5;
    for (int list = 0; list < 2 && at < c.size(); ++list) {
        int count = list == 0 ? (c[at] & 0x1f) : c[at];
        ++at;
        for (int i = 0; i < count && at + 2 <= c.size(); ++i) {
            const size_t n = (size_t(c[at]) << 8) | c[at + 1];
            at += 2;
            if (at + n > c.size()) return {};
            out.insert(out.end(), kStartCode, kStartCode + 4);
            out.insert(out.end(), c.begin() + at, c.begin() + at + n);
            at += n;
        }
    }
    return out;
}
inline std::vector<uint8_t> hvcc_to_annex_b(const std::vector<uint8_t>& c) {
    std::vector<uint8_t> out;
    if (c.size() < 23 || c[0] != 1) return out;
    size_t at = 22;
    const int arrays = c[at++];
    for (int a = 0; a < arrays && at + 3 <= c.size(); ++a) {
        at += 1;
        const int count = (c[at] << 8) | c[at + 1];
        at += 2;
        for (int i = 0; i < count && at + 2 <= c.size(); ++i) {
            const size_t n = (size_t(c[at]) << 8) | c[at + 1];
            at += 2;
            if (at + n > c.size()) return {};
            out.insert(out.end(), kStartCode, kStartCode + 4);
            out.insert(out.end(), c.begin() + at, c.begin() + at + n);
            at += n;
        }
    }
    return out;
}

// MPEG-4 AudioSpecificConfig for AAC-LC.
inline std::vector<uint8_t> aac_config(uint32_t rate, uint32_t channels) {
    static const uint32_t rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    uint8_t index = 4;
    for (uint8_t i = 0; i < 13; ++i)
        if (rates[i] == rate) index = i;
    return {static_cast<uint8_t>((2 << 3) | (index >> 1)), static_cast<uint8_t>(((index & 1) << 7) | ((channels & 0xf) << 3))};
}

// The identification header of an Opus stream (RFC 7845, 5.1).
inline std::vector<uint8_t> opus_head(uint32_t rate, uint32_t channels) {
    std::vector<uint8_t> head{'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, static_cast<uint8_t>(channels), 0, 0};
    for (int i = 0; i < 4; ++i) head.push_back(static_cast<uint8_t>(rate >> (8 * i)));
    head.insert(head.end(), {0, 0, 0});  // output gain, channel mapping family
    return head;
}

struct Mime {
    const GUID* subtype;
    const char* mime;
    bool video;
};
inline const Mime kMimes[] = {
    {&MFVideoFormat_H264, "video/avc", true},        {&MFVideoFormat_HEVC, "video/hevc", true},
    {&MFVideoFormat_VP90, "video/x-vnd.on2.vp9", true}, {&MFVideoFormat_VP80, "video/x-vnd.on2.vp8", true},
    {&MFVideoFormat_AV1, "video/av01", true},        {&MFVideoFormat_MP4V, "video/mp4v-es", true},
    {&MFVideoFormat_M4S2, "video/mp4v-es", true},    {&MFAudioFormat_AAC, "audio/mp4a-latm", false},
    {&MFAudioFormat_MP3, "audio/mpeg", false},       {&MFAudioFormat_MPEG, "audio/mpeg", false},
    {&MFAudioFormat_FLAC, "audio/flac", false},      {&MFAudioFormat_Opus, "audio/opus", false},
    {&MFAudioFormat_ALAC, "audio/alac", false},      {&MFAudioFormat_PCM, "audio/raw", false},
    {&MFAudioFormat_Vorbis, "audio/vorbis", false},  {&MFAudioFormat_Dolby_AC3, "audio/ac3", false},
    {&MFAudioFormat_Dolby_DDPlus, "audio/eac3", false}, {&MFVideoFormat_H264_ES, "video/avc", true},
    {&MFVideoFormat_HEVC_ES, "video/hevc", true},    {&MFVideoFormat_H263, "video/3gpp", true},
};
inline const Mime* mime_for(const GUID& subtype) {
    for (auto& m : kMimes)
        if (*m.subtype == subtype) return &m;
    return nullptr;
}
inline bool is_pcm(const Mime& mime) { return *mime.subtype == MFAudioFormat_PCM; }  // nothing to decode
inline const Mime* mime_named(const std::string& name) {
    for (auto& m : kMimes)
        if (name == m.mime && *m.subtype != MFVideoFormat_M4S2 && *m.subtype != MFAudioFormat_MPEG) return &m;  // the first of a name
    return nullptr;
}


// --- Extractor ------------------------------------------------------------------------------

// A part of a file as a read-only stream: media files are read as they play,
// not loaded into memory. Owns the handle.
class FileStream final : public IStream {
public:
    FileStream(HANDLE file, uint64_t offset, uint64_t length) : file_(file), offset_(offset), length_(length) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id != __uuidof(IUnknown) && id != __uuidof(ISequentialStream) && id != __uuidof(IStream)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        *out = static_cast<IStream*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = InterlockedDecrement(&refs_);
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Read(void* to, ULONG size, ULONG* read) override {
        std::lock_guard<std::mutex> held(lock_);
        const ULONG n = static_cast<ULONG>(std::min<uint64_t>(size, position_ < length_ ? length_ - position_ : 0));
        DWORD got = 0;
        if (n) {
            const uint64_t at = offset_ + position_;
            OVERLAPPED o{};
            o.Offset = static_cast<DWORD>(at);
            o.OffsetHigh = static_cast<DWORD>(at >> 32);
            if (!ReadFile(file_, to, n, &got, &o) && GetLastError() != ERROR_HANDLE_EOF) return STG_E_READFAULT;
        }
        position_ += got;
        if (read) *read = got;
        return got == size ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* now) override {
        std::lock_guard<std::mutex> held(lock_);
        const int64_t base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? static_cast<int64_t>(position_) : static_cast<int64_t>(length_);
        if (origin > STREAM_SEEK_END || base + move.QuadPart < 0) return STG_E_INVALIDFUNCTION;
        position_ = static_cast<uint64_t>(base + move.QuadPart);
        if (now) now->QuadPart = position_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* out, DWORD) override {
        *out = {};
        out->type = STGTY_STREAM;
        out->cbSize.QuadPart = length_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    ~FileStream() { CloseHandle(file_); }
    volatile ULONG refs_ = 1;
    HANDLE file_;
    const uint64_t offset_, length_;
    std::mutex lock_;
    uint64_t position_ = 0;
};

// A ByteSource as a stream; Media Foundation reads on threads of its own.
class SourceStream final : public IStream {
public:
    explicit SourceStream(std::shared_ptr<ByteSource> source) : source_(std::move(source)), size_(source_->size()) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id != __uuidof(IUnknown) && id != __uuidof(ISequentialStream) && id != __uuidof(IStream)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        *out = static_cast<IStream*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = InterlockedDecrement(&refs_);
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Read(void* to, ULONG size, ULONG* read) override {
        std::lock_guard<std::mutex> held(lock_);
        const int64_t got = position_ < size_ ? source_->read(position_, to, std::min<uint64_t>(size, size_ - position_)) : 0;
        if (got > 0) position_ += static_cast<uint64_t>(got);
        if (read) *read = got > 0 ? static_cast<ULONG>(got) : 0;
        return got < 0 ? E_FAIL : static_cast<uint64_t>(got) == size ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* now) override {
        std::lock_guard<std::mutex> held(lock_);
        const int64_t base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? static_cast<int64_t>(position_) : static_cast<int64_t>(size_);
        if (origin > STREAM_SEEK_END || base + move.QuadPart < 0) return STG_E_INVALIDFUNCTION;
        position_ = static_cast<uint64_t>(base + move.QuadPart);
        if (now) now->QuadPart = position_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* out, DWORD) override {
        *out = {};
        out->type = STGTY_STREAM;
        out->cbSize.QuadPart = size_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    ~SourceStream() = default;
    volatile ULONG refs_ = 1;
    const std::shared_ptr<ByteSource> source_;
    const uint64_t size_;
    std::mutex lock_;
    uint64_t position_ = 0;
};

class Extractor {
public:
    std::mutex calls;  // held by the dispatcher for each call
    struct Track {
        DWORD stream;
        TrackInfo info{};
        std::vector<std::vector<uint8_t>> csd;
        bool selected = false, ended = false, annex_b = false;
        int64_t start_us = 0;  // of an MP4 track's edit list
        bool is_video() const { return std::strncmp(info.mime, "video/", 6) == 0; }
    };

    int64_t open(std::vector<uint8_t> bytes) {
        source_ = std::move(bytes);
        Com<IStream> stream;
        stream.p = SHCreateMemStream(source_.data(), static_cast<UINT>(source_.size()));
        return stream ? open(stream.p) : kErrorUnknown;
    }
    // `length` bytes of a file (0: to its end) from `offset`. Takes the handle.
    int64_t open(HANDLE file, uint64_t offset, uint64_t length) {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size) || offset >= static_cast<uint64_t>(size.QuadPart)) {
            CloseHandle(file);
            return kErrorMalformed;
        }
        const uint64_t rest = static_cast<uint64_t>(size.QuadPart) - offset;
        Com<IStream> stream;
        stream.p = new FileStream(file, offset, length && length < rest ? length : rest);
        return open(stream.p);
    }
    int64_t open_file(const std::wstring& path, uint64_t offset, uint64_t length) {
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        return file == INVALID_HANDLE_VALUE ? kErrorIo : open(file, offset, length);
    }
    int64_t open_source(std::shared_ptr<ByteSource> source) {
        Com<IStream> stream;
        stream.p = new SourceStream(std::move(source));
        return open(stream.p);
    }
    int64_t open_url(const std::wstring& url) {
        if (!media_foundation()) return kErrorUnknown;
        const HRESULT hr = MFCreateSourceReaderFromURL(url.c_str(), nullptr, reader_.put());
        if (FAILED(hr)) {
            LOGW("media", "extractor: cannot open the address (0x%08lx)", static_cast<unsigned long>(hr));
            return kErrorUnsupported;
        }
        return find_tracks();
    }
    int64_t open(IStream* stream) {
        if (!media_foundation()) return kErrorUnknown;
        head_.resize(512);
        ULONG got = 0;
        stream->Read(head_.data(), static_cast<ULONG>(head_.size()), &got);
        head_.resize(got);
        stream->Seek({}, STREAM_SEEK_SET, nullptr);
        Com<IMFByteStream> byte_stream;
        if (FAILED(MFCreateMFByteStreamOnStream(stream, byte_stream.put()))) return kErrorUnknown;
        // The scheme resolver picks a byte-stream handler by content type.
        const wchar_t* type = sniff();
        Com<IMFAttributes> stream_attributes;
        if (type && SUCCEEDED(byte_stream->QueryInterface(IID_PPV_ARGS(stream_attributes.put()))))
            stream_attributes->SetString(MF_BYTESTREAM_CONTENT_TYPE, type);
        if (format_ == "video/mp4") {
            STATSTG stat{};
            stream->Stat(&stat, STATFLAG_NONAME);
            edits_ = Mp4Edits::tracks([&](uint64_t offset, uint8_t* to, size_t size) {
                LARGE_INTEGER at;
                at.QuadPart = static_cast<LONGLONG>(offset);
                ULONG read = 0;
                return SUCCEEDED(stream->Seek(at, STREAM_SEEK_SET, nullptr)) && SUCCEEDED(stream->Read(to, static_cast<ULONG>(size), &read)) && read == size;
            }, stat.cbSize.QuadPart);
            stream->Seek({}, STREAM_SEEK_SET, nullptr);
        }
        const HRESULT hr = MFCreateSourceReaderFromByteStream(byte_stream.p, nullptr, reader_.put());
        if (FAILED(hr)) {
            LOGW("media", "AMediaExtractor: unsupported container (0x%08lx)", static_cast<unsigned long>(hr));
            return kErrorUnsupported;
        }
        return find_tracks();
    }

    size_t track_count() const { return tracks_.size(); }
    const Track* track(uint64_t index) const { return index < tracks_.size() ? &tracks_[index] : nullptr; }
    std::string file_format() const { return format_; }

    int64_t select(uint64_t index, bool on) {
        if (index >= tracks_.size()) return kErrorInvalidOperation;
        auto& t = tracks_[index];
        if (t.selected == on) return 0;
        t.selected = on;
        t.ended = false;
        reader_->SetStreamSelection(t.stream, on);
        if (!on && has_sample_ && sample_track_ == static_cast<int32_t>(index)) has_sample_ = false;
        if (on && !has_sample_ && !ended_) loaded_ = false;
        if (on) ended_ = false;
        return 0;
    }

    // To the last key frame up to a time, the first one from it on, or the
    // closer of the two (MediaExtractor.SEEK_TO_*). Takes effect with the next
    // sample: Media Foundation has no position while no track is selected.
    enum SeekMode { kPreviousSync, kNextSync, kClosestSync };
    int64_t seek(int64_t time_us, int mode = kPreviousSync) {
        seek_us_ = std::max<int64_t>(time_us, 0);
        seek_mode_ = mode;
        for (auto& t : tracks_) t.ended = false;
        ended_ = false;
        has_sample_ = false;
        loaded_ = false;
        return 0;
    }

    // The current sample of the selected tracks, reading it on first use.
    bool current() {
        if (!loaded_) load();
        return has_sample_;
    }
    bool advance() {
        if (!current()) return false;
        has_sample_ = false;
        loaded_ = false;
        return current();
    }
    int64_t time_us() const { return sample_time_us_; }
    int32_t sample_track() const { return sample_track_; }
    int32_t sample_flags() const { return sample_flags_; }
    const std::vector<uint8_t>& sample() const { return sample_; }

private:
    int64_t find_tracks() {
        int64_t duration_us = 0;
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(reader_->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &value)) &&
            value.vt == VT_UI8)
            duration_us = static_cast<int64_t>(value.uhVal.QuadPart / 10);
        PropVariantClear(&value);
        for (DWORD i = 0;; ++i) {
            Com<IMFMediaType> native;
            const HRESULT hr = reader_->GetNativeMediaType(i, 0, native.put());
            if (hr == MF_E_INVALIDSTREAMNUMBER) break;
            reader_->SetStreamSelection(i, FALSE);
            if (FAILED(hr)) continue;
            Track track;
            track.stream = i;
            if (!describe(native.p, track)) continue;
            track.info.duration_us = duration_us;
            // The nth video track is the nth here as well, and so is sound's.
            if (const auto edit = std::find_if(edits_.begin(), edits_.end(), [&](const Mp4Track& e) { return track.is_video() ? e.video : e.audio; }); edit != edits_.end()) {
                track.start_us = edit->start_us;
                *edit = {};
            }
            tracks_.push_back(std::move(track));
        }
        LOGI("media", "AMediaExtractor: %s, %zu track(s), %lld ms", format_.c_str(), tracks_.size(), static_cast<long long>(duration_us / 1000));
        for (auto& t : tracks_)
            LOGI("media", "AMediaExtractor: track %s %dx%d %d Hz %d ch", t.info.mime, t.info.width, t.info.height,
                 t.info.sample_rate, t.info.channels);
        return tracks_.empty() ? kErrorUnsupported : 0;
    }

    const wchar_t* sniff() {
        const auto& b = head_;
        auto at = [&](size_t i, const char* text) { return b.size() >= i + std::strlen(text) && !std::memcmp(&b[i], text, std::strlen(text)); };
        if (at(4, "ftyp")) { format_ = "video/mp4"; return L"video/mp4"; }
        if (b.size() >= 4 && b[0] == 0x1a && b[1] == 0x45 && b[2] == 0xdf && b[3] == 0xa3) { format_ = "video/webm"; return L"video/webm"; }
        if (at(0, "RIFF") && at(8, "WAVE")) { format_ = "audio/wav"; return L"audio/wav"; }
        if (at(0, "ID3") || (b.size() >= 2 && b[0] == 0xff && (b[1] & 0xe0) == 0xe0)) {
            const bool adts = b.size() >= 2 && b[0] == 0xff && (b[1] & 0xf6) == 0xf0;
            format_ = adts ? "audio/aac-adts" : "audio/mpeg";
            return adts ? L"audio/aac" : L"audio/mpeg";
        }
        if (at(0, "OggS")) { format_ = "audio/ogg"; return L"audio/ogg"; }
        if (at(0, "fLaC")) { format_ = "audio/flac"; return L"audio/flac"; }
        if (b.size() >= 4 && b[0] == 0x47 && b.size() > 188 && b[188] == 0x47) { format_ = "video/mp2ts"; return L"video/mp2t"; }
        return nullptr;
    }

    bool describe(IMFMediaType* type, Track& track) {
        GUID major{}, subtype{};
        type->GetGUID(MF_MT_MAJOR_TYPE, &major);
        type->GetGUID(MF_MT_SUBTYPE, &subtype);
        const Mime* mime = mime_for(subtype);
        if (!mime) return false;
        auto& info = track.info;
        copy_string(info.mime, mime->mime);
        if (major == MFMediaType_Video) {
            UINT32 w = 0, h = 0, num = 0, den = 0;
            MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h);
            MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &num, &den);
            info.width = static_cast<int32_t>(w);
            info.height = static_cast<int32_t>(h);
            info.frame_rate = den ? static_cast<int32_t>((num + den / 2) / den) : 0;
            info.bit_rate = static_cast<int32_t>(MFGetAttributeUINT32(type, MF_MT_AVG_BITRATE, 0));
            info.rotation = static_cast<int32_t>(MFGetAttributeUINT32(type, MF_MT_VIDEO_ROTATION, 0));
            info.max_input_size = std::max<int32_t>(1 << 20, info.width * info.height * 3 / 2);
            auto header = blob(type, MF_MT_MPEG_SEQUENCE_HEADER);
            if (subtype == MFVideoFormat_H264) {
                track.annex_b = true;
                if (!header.empty() && header[0] == 1) header = avcc_to_annex_b(header);
                std::vector<uint8_t> sps, pps;
                for (auto [at, n] : nal_units(header)) {
                    auto& into = (header[at] & 0x1f) == 7 ? sps : pps;
                    into.insert(into.end(), kStartCode, kStartCode + 4);
                    into.insert(into.end(), header.begin() + at, header.begin() + at + n);
                }
                if (!sps.empty()) track.csd.push_back(sps);
                if (!pps.empty()) track.csd.push_back(pps);
            } else if (subtype == MFVideoFormat_HEVC) {
                track.annex_b = true;
                if (!header.empty() && header[0] == 1) header = hvcc_to_annex_b(header);
                if (!header.empty()) track.csd.push_back(header);
            } else if (!header.empty()) {
                track.csd.push_back(header);
            }
        } else if (major == MFMediaType_Audio) {
            info.sample_rate = static_cast<int32_t>(MFGetAttributeUINT32(type, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0));
            info.channels = static_cast<int32_t>(MFGetAttributeUINT32(type, MF_MT_AUDIO_NUM_CHANNELS, 0));
            info.bit_rate = static_cast<int32_t>(MFGetAttributeUINT32(type, MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0) * 8);
            info.max_input_size = 64 * 1024;
            if (subtype == MFAudioFormat_AAC) {
                info.is_adts = MFGetAttributeUINT32(type, MF_MT_AAC_PAYLOAD_TYPE, 0) == 1;
                // MF_MT_USER_DATA is HEAACWAVEINFO after WAVEFORMATEX: 12 bytes, then the AudioSpecificConfig.
                auto user = blob(type, MF_MT_USER_DATA);
                if (user.size() > 12)
                    track.csd.push_back(std::vector<uint8_t>(user.begin() + 12, user.end()));
                else if (!info.is_adts)
                    track.csd.push_back(aac_config(info.sample_rate, info.channels));
            } else if (subtype == MFAudioFormat_Opus) {
                // OpusHead; then the pre-skip and the seek pre-roll in ns.
                auto head = blob(type, MF_MT_USER_DATA);
                if (head.size() < 19) head = opus_head(info.sample_rate, info.channels);
                const uint64_t skip = (head[10] | uint64_t{head[11]} << 8) * 1000000000ull / 48000, preroll = 80000000;
                track.csd.push_back(head);
                for (const uint64_t* v : {&skip, &preroll}) track.csd.emplace_back(reinterpret_cast<const uint8_t*>(v), reinterpret_cast<const uint8_t*>(v) + 8);
            } else if (subtype == MFAudioFormat_Vorbis) {
                // Channels, rate, bits and the three headers' sizes, then the
                // headers; Android has the first and the last.
                const auto user = blob(type, MF_MT_USER_DATA);
                uint32_t v[6] = {};
                if (user.size() >= sizeof v) std::memcpy(v, user.data(), sizeof v);
                const uint64_t first = v[3], second = v[4], third = v[5];
                if (first && third && sizeof v + first + second + third <= user.size()) {
                    const auto headers = user.begin() + sizeof v;
                    track.csd.emplace_back(headers, headers + first);
                    track.csd.emplace_back(headers + first + second, headers + first + second + third);
                }
            }
        } else {
            return false;
        }
        info.csd_count = static_cast<int32_t>(track.csd.size());
        return true;
    }

    void load() {
        loaded_ = true;
        has_sample_ = false;
        if (ended_) return;
        if (std::none_of(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.selected && !t.ended; })) return;
        if (seek_us_ >= 0) {
            PROPVARIANT at;
            PropVariantInit(&at);
            at.vt = VT_I8;
            const auto reference = std::find_if(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.selected && t.is_video(); });
            at.hVal.QuadPart = (seek_us_ + (reference == tracks_.end() ? 0 : reference->start_us)) * 10;
            const HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, at);
            if (FAILED(hr)) LOGW("media", "AMediaExtractor: cannot seek (0x%08lx)", static_cast<unsigned long>(hr));
            const int64_t wanted = std::exchange(seek_us_, -1);
            const int mode = std::exchange(seek_mode_, int{kPreviousSync});
            if (mode != kPreviousSync) return load_near(wanted, mode);
        }
        for (int guard = 0; guard < 100000; ++guard) {
            DWORD stream = 0, flags = 0;
            LONGLONG time = 0;
            Com<IMFSample> sample;
            const HRESULT hr = reader_->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &stream, &flags, &time, sample.put());
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
                LOGW("media", "AMediaExtractor: read failed 0x%08lx", static_cast<unsigned long>(hr));
                ended_ = true;
                return;
            }
            auto it = std::find_if(tracks_.begin(), tracks_.end(), [&](const Track& t) { return t.stream == stream; });
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) && it != tracks_.end()) it->ended = true;
            if (!sample || it == tracks_.end() || !it->selected) {
                if (std::none_of(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.selected && !t.ended; })) {
                    ended_ = true;
                    return;
                }
                continue;
            }
            sample_ = buffer_bytes(sample.p);
            if (it->annex_b) sample_ = to_annex_b(std::move(sample_));
            sample_time_us_ = time / 10 - it->start_us;
            sample_track_ = static_cast<int32_t>(it - tracks_.begin());
            const bool video = std::strncmp(it->info.mime, "video/", 6) == 0;
            sample_flags_ = !video || MFGetAttributeUINT32(sample.p, MFSampleExtension_CleanPoint, 0) ? 1 : 0;
            has_sample_ = true;
            return;
        }
        ended_ = true;
    }

    // The rest of a seek: the reader is at the key frame before `wanted`.
    void load_near(int64_t wanted, int mode) {
        const bool has_video = std::any_of(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.selected && t.is_video(); });
        const auto at_key = [&] { return (sample_flags_ & 1) && (!has_video || tracks_[sample_track_].is_video()); };
        load();
        while (has_sample_ && !at_key()) load();
        if (!has_sample_ || sample_time_us_ >= wanted) return;
        const int64_t before = sample_time_us_;
        while (has_sample_ && !(at_key() && sample_time_us_ >= wanted)) load();
        if (mode == kClosestSync && (!has_sample_ || wanted - before <= sample_time_us_ - wanted)) {
            seek(before);
            load();
        }
    }

    std::vector<uint8_t> source_, head_;
    std::string format_ = "application/octet-stream";
    std::vector<Mp4Track> edits_;
    Com<IMFSourceReader> reader_;
    std::vector<Track> tracks_;
    bool loaded_ = false, has_sample_ = false, ended_ = false;
    std::vector<uint8_t> sample_;
    int64_t sample_time_us_ = 0, seek_us_ = -1;
    int seek_mode_ = kPreviousSync;
    int32_t sample_track_ = -1, sample_flags_ = 0;
};

// --- Codec ----------------------------------------------------------------------------------

// The device decoders share: the default adapter's.
struct DecoderGpu {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IMFDXGIDeviceManager* manager = nullptr;  // null: no hardware decoding
};
inline const DecoderGpu& decoder_gpu() {
    static const DecoderGpu gpu = [] {
        DecoderGpu g;
        const char* setting = std::getenv("AXRB_MEDIA_HARDWARE");
        if (setting && setting[0] == '0') return g;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                     &g.device, nullptr, &g.context)))
            return g;
        Com<ID3D11Multithread> threads;
        if (SUCCEEDED(g.context->QueryInterface(IID_PPV_ARGS(threads.put())))) threads->SetMultithreadProtected(TRUE);
        UINT token = 0;
        IMFDXGIDeviceManager* manager = nullptr;
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager)) && SUCCEEDED(manager->ResetDevice(g.device, token))) g.manager = manager;
        return g;
    }();
    return gpu;
}

// 8 bits of each sample, from planes `pitch` bytes apart to tightly packed ones.
inline void copy_planes(const uint8_t* luma, ptrdiff_t pitch, const uint8_t* chroma, bool ten_bit, Picture& out) {
    const auto copy = [&](uint8_t* to, const uint8_t* from, UINT32 rows) {
        for (UINT32 y = 0; y < rows; ++y, to += out.width, from += pitch) {
            if (ten_bit) {  // the 8 high bits of each 16-bit sample
                for (UINT32 x = 0; x < out.width; ++x) to[x] = from[size_t{x} * 2 + 1];
            } else {
                std::memcpy(to, from, out.width);
            }
        }
    };
    copy(out.bytes.data(), luma, out.height);
    copy(out.bytes.data() + size_t(out.width) * out.height, chroma, out.height / 2);
}

// Whether decoded pictures may stay on the GPU. After a failure of Direct3D they
// go through the CPU for the rest of the session: `work` is false.
struct GpuPictures {
    std::atomic<bool> work{true};
    // Tests: the `fail`-th call fails, all of them from there on, or every
    // `fail`-th, after which the GPU is tried again soon.
    std::atomic<int> fail{0};
    enum { kOnce, kFromThere, kEvery } how = kOnce;
    std::atomic<int> calls{0};

    // Passes on what a call returned.
    HRESULT called(HRESULT hr) {
        const int n = fail.load(std::memory_order_relaxed);
        if (!n) return hr;
        const int call = ++calls;
        return call == n || (call > n && how == kFromThere) || (how == kEvery && call % n == 0) ? DXGI_ERROR_DEVICE_REMOVED : hr;
    }
    // False, for the caller to return.
    bool failed(const char* what, HRESULT hr) {
        if (work.exchange(false)) LOGW("display", "video goes through the CPU: %s (0x%08lx)", what, static_cast<unsigned long>(hr));
        return false;
    }
};
inline GpuPictures& gpu_pictures() {
    static GpuPictures g;
    return g;
}

// A decoded picture that stays on the GPU: a copy of the decoder's texture,
// which has few and needs them back.
class GpuPicture final : public PictureMemory {
public:
    Com<ID3D11Texture2D> texture;  // NV12, or P010 with ten_bit
    Com<ID3D11ShaderResourceView> luma, chroma;
    bool ten_bit = false;

    bool store(ID3D11Texture2D* from, UINT index) {
        D3D11_TEXTURE2D_DESC want{}, have{};
        from->GetDesc(&want);
        if (texture) texture->GetDesc(&have);
        if (have.Width != want.Width || have.Height != want.Height || have.Format != want.Format) {
            ten_bit = want.Format == DXGI_FORMAT_P010;
            if (!ten_bit && want.Format != DXGI_FORMAT_NV12) return false;
            want.MipLevels = want.ArraySize = 1;
            want.Usage = D3D11_USAGE_DEFAULT;
            want.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            want.CPUAccessFlags = want.MiscFlags = 0;
            ID3D11Device* const device = decoder_gpu().device;
            const CD3D11_SHADER_RESOURCE_VIEW_DESC y(D3D11_SRV_DIMENSION_TEXTURE2D, ten_bit ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM, 0, 1);
            const CD3D11_SHADER_RESOURCE_VIEW_DESC uv(D3D11_SRV_DIMENSION_TEXTURE2D, ten_bit ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM, 0, 1);
            HRESULT hr = gpu_pictures().called(device->CreateTexture2D(&want, nullptr, texture.put()));
            if (SUCCEEDED(hr)) hr = gpu_pictures().called(device->CreateShaderResourceView(texture.p, &y, luma.put()));
            if (SUCCEEDED(hr)) hr = gpu_pictures().called(device->CreateShaderResourceView(texture.p, &uv, chroma.put()));
            if (FAILED(hr)) {
                texture.reset();
                return gpu_pictures().failed("no texture", hr);
            }
        }
        decoder_gpu().context->CopySubresourceRegion(texture.p, 0, 0, 0, 0, from, index, nullptr);
        return true;
    }

    bool read(Picture& out) const override {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Com<ID3D11Texture2D> staging;
        HRESULT hr = gpu_pictures().called(decoder_gpu().device->CreateTexture2D(&desc, nullptr, staging.put()));
        if (FAILED(hr)) return gpu_pictures().failed("a picture cannot be read", hr);
        ID3D11DeviceContext* const context = decoder_gpu().context;
        context->CopyResource(staging.p, texture.p);
        D3D11_MAPPED_SUBRESOURCE map{};
        hr = gpu_pictures().called(context->Map(staging.p, 0, D3D11_MAP_READ, 0, &map));
        if (FAILED(hr)) return gpu_pictures().failed("a picture cannot be read", hr);
        const auto* data = static_cast<const uint8_t*>(map.pData);
        copy_planes(data, map.RowPitch, data + size_t{map.RowPitch} * desc.Height, ten_bit, out);
        context->Unmap(staging.p, 0);
        return true;
    }
};

// Whether Windows has a decoder for the type (some come from the Store).
inline bool decoder_exists(const Mime& mime) {
    if (*mime.subtype == MFAudioFormat_PCM) return true;
    if (!media_foundation()) return false;
    MFT_REGISTER_TYPE_INFO input{mime.video ? MFMediaType_Video : MFMediaType_Audio, *mime.subtype};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(mime.video ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT, &input, nullptr, &activates, &count)))
        return false;
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    return count != 0;
}

// Media Foundation is COM: for each thread that uses a Codec.
inline void prepare_thread() {
    thread_local const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)initialized;
}

class Codec {
public:
    std::mutex calls;  // held by the dispatcher for each call
    using Show = std::function<void(int64_t surface, PicturePtr picture)>;
    // `show`: where rendered frames go when there is a surface.
    explicit Codec(const Mime* mime, Show show = {}) : mime_(mime), show_(std::move(show)) {}
    ~Codec() { shutdown(); }

    const char* mime() const { return mime_->mime; }
    // Pictures come from a pool instead of new memory. Before the first one.
    void reuse_pictures() { pool_ = std::make_shared<Pool<Picture>>(3); }
    // Pictures the GPU decodes from now on have their pixels there only
    // (Picture::gpu), where it can.
    void keep_on_gpu(bool on) { on_gpu_ = on; }

    int64_t configure(const CodecConfig& config, int64_t surface) {
        shutdown();
        config_ = config;
        surface_ = surface;
        csd_.clear();
        for (int i = 0; i < 2; ++i)
            if (config.csd[i] && config.csd_size[i] > 0)
                csd_.push_back(std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(config.csd[i]),
                                                    reinterpret_cast<const uint8_t*>(config.csd[i]) + config.csd_size[i]));
        if (!create()) return kErrorUnsupported;
        return 0;
    }

    int64_t start() {
        if (!transform_) return kErrorInvalidOperation;
        transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        prefix_pending_ = true;
        return 0;
    }
    void stop() {
        if (transform_) {
            transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        }
        reset_state();
    }
    void flush() {
        if (transform_) transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        reset_state();
        prefix_pending_ = true;
    }
    void set_surface(int64_t surface) { surface_ = surface; }

    int64_t input(const uint8_t* data, size_t size, int64_t time_us, int32_t flags) {
        if (!transform_) return kErrorInvalidOperation;
        if (flags & kFlagCodecConfig) {
            // Codec-specific data sent in band: keep it for the next frame.
            if (video()) {
                extra_.insert(extra_.end(), data, data + size);
            } else if (std::string(mime_->mime) == "audio/mp4a-latm") {
                csd_.assign(1, std::vector<uint8_t>(data, data + size));
                if (!create()) return kErrorUnsupported;
                start();
            }
            return 0;
        }
        std::vector<uint8_t> bytes;
        if (video()) {
            if (prefix_pending_) {
                for (auto& c : csd_) bytes.insert(bytes.end(), c.begin(), c.end());
                prefix_pending_ = false;
            }
            bytes.insert(bytes.end(), extra_.begin(), extra_.end());
            extra_.clear();
            std::vector<uint8_t> frame(data, data + size);
            if (annex_b()) frame = to_annex_b(std::move(frame));
            bytes.insert(bytes.end(), frame.begin(), frame.end());
        } else {
            bytes.assign(data, data + size);
        }
        if (!bytes.empty()) {
            Com<IMFSample> sample;
            Com<IMFMediaBuffer> buffer;
            if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(bytes.size()), buffer.put())) || FAILED(MFCreateSample(sample.put())))
                return kErrorUnknown;
            BYTE* target = nullptr;
            buffer->Lock(&target, nullptr, nullptr);
            std::memcpy(target, bytes.data(), bytes.size());
            buffer->Unlock();
            buffer->SetCurrentLength(static_cast<DWORD>(bytes.size()));
            sample->AddBuffer(buffer.p);
            sample->SetSampleTime(time_us * 10);
            if (*mime_->subtype == MFAudioFormat_Vorbis) sample->SetSampleDuration(0);  // its decoder wants one
            last_input_us_ = time_us;
            for (int attempt = 0;; ++attempt) {
                const HRESULT hr = transform_->ProcessInput(0, sample.p, 0);
                if (hr == MF_E_NOTACCEPTING) {
                    // Decoded output must be collected first; never drop input.
                    if (!pull() && attempt >= 8) {
                        LOGW("media", "AMediaCodec %s: decoder accepts no input", mime_->mime);
                        return kErrorUnknown;
                    }
                    continue;
                }
                if (FAILED(hr)) {
                    LOGW("media", "AMediaCodec %s: input rejected 0x%08lx", mime_->mime, static_cast<unsigned long>(hr));
                    return kErrorMalformed;
                }
                break;
            }
        }
        if (flags & kFlagEndOfStream) {
            transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            transform_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
            draining_ = true;
        }
        return 0;
    }

    // 1: output format changed; 0: a buffer is described in info (and copied
    // to dst when it fits); -1: nothing yet; -3: dst is smaller than info->size.
    int64_t output(OutputInfo& info, uint8_t* dst, size_t capacity) {
        if (!transform_) return kErrorInvalidOperation;
        if (frames_.empty()) pull();
        if (format_pending_ && (!frames_.empty() || format_ready_)) {
            format_pending_ = false;
            return 1;
        }
        if (frames_.empty()) {
            if (draining_ && !eos_sent_) {
                eos_sent_ = true;
                info = {last_output_us_, ++sequence_, 0, kFlagEndOfStream};
                return 0;
            }
            return -1;
        }
        Frame& frame = frames_.front();
        info = {frame.time_us, frame.sequence, static_cast<int32_t>(frame.picture ? frame.picture->bytes.size() : frame.bytes.size()), 0};
        if (draining_ && frames_.size() == 1 && !more_output()) {
            info.flags |= kFlagEndOfStream;
            eos_sent_ = true;
        }
        if (!surface_ && frame.picture) {
            if (!dst || capacity < frame.picture->bytes.size()) return -3;
            std::memcpy(dst, frame.picture->bytes.data(), frame.picture->bytes.size());
        } else if (!surface_ && !frame.bytes.empty()) {
            if (!dst || capacity < frame.bytes.size()) return -3;
            std::memcpy(dst, frame.bytes.data(), frame.bytes.size());
        }
        if (surface_ && video()) held_[frame.sequence] = std::move(frame);
        frames_.pop_front();
        return 0;
    }

    void release(uint64_t sequence, bool render) {
        auto it = held_.find(sequence);
        if (it == held_.end()) return;
        if (render && surface_ && show_ && it->second.picture) show_(surface_, it->second.picture);
        held_.erase(it);
        // A Surface keeps only the newest frame: drop older unreleased ones.
        while (held_.size() > 8) held_.erase(held_.begin());
    }

    void format(OutputFormat& out) const {
        std::memset(&out, 0, sizeof out);
        if (video()) {
            copy_string(out.mime, "video/raw");
            out.width = static_cast<int32_t>(width_);
            out.height = static_cast<int32_t>(height_);
            out.stride = static_cast<int32_t>(width_);
            out.slice_height = static_cast<int32_t>(height_);
            out.color_format = kColorYuv420SemiPlanar;
            out.crop_left = crop_.left;
            out.crop_top = crop_.top;
            out.crop_right = crop_.right - 1;
            out.crop_bottom = crop_.bottom - 1;
        } else {
            copy_string(out.mime, "audio/raw");
            out.sample_rate = static_cast<int32_t>(rate_);
            out.channels = static_cast<int32_t>(channels_);
            out.pcm_encoding = 2;  // ENCODING_PCM_16BIT
        }
    }

    // --- without the buffer protocol above (hle/media) ---

    struct Frame {
        int64_t time_us = 0;
        uint64_t sequence = 0;
        std::vector<uint8_t> bytes;                 // PCM
        std::shared_ptr<Picture> picture;           // video
    };
    // The next decoded frame. False: the decoder needs more input, or after
    // the end of the stream was sent there is none left.
    bool take(Frame& out) {
        if (!transform_) return false;
        if (frames_.empty()) pull();
        if (frames_.empty()) return false;
        out = std::move(frames_.front());
        frames_.pop_front();
        return true;
    }
    bool draining() const { return draining_; }
    // Changes when the output format does.
    uint32_t format_generation() const { return generation_; }
    bool video() const { return mime_->video; }

private:
    bool annex_b() const { return *mime_->subtype == MFVideoFormat_H264 || *mime_->subtype == MFVideoFormat_HEVC; }

    void reset_state() {
        frames_.clear();
        held_.clear();
        extra_.clear();
        draining_ = eos_sent_ = false;
    }
    void shutdown() {
        reset_state();
        transform_.reset();
        if (!textures_) return;
        // The driver keeps the memory of textures that are gone, more with every video.
        textures_.reset();
        copied_.reset();
        Com<IDXGIDevice3> device;
        decoder_gpu().context->Flush();
        if (SUCCEEDED(decoder_gpu().device->QueryInterface(IID_PPV_ARGS(device.put())))) device->Trim();
    }

    bool create() {
        if (!media_foundation()) return false;
        transform_.reset();
        MFT_REGISTER_TYPE_INFO input{video() ? MFMediaType_Video : MFMediaType_Audio, *mime_->subtype};
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        const UINT32 flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;
        HRESULT hr = MFTEnumEx(video() ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER, flags, &input, nullptr, &activates, &count);
        for (UINT32 i = 0; i < count; ++i) {
            if (!transform_ && SUCCEEDED(hr)) {
                IMFTransform* t = nullptr;
                if (SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&t)))) {
                    transform_.p = t;
                    const bool hardware = use_hardware();
                    if (!set_types()) {
                        // Not every stream a decoder takes is one the GPU decodes.
                        if (hardware) transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
                        if (!hardware || !set_types()) transform_.reset();
                    }
                }
            }
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
        if (!transform_) {
            LOGW("media", "AMediaCodec: no Windows decoder for %s", mime_->mime);
            return false;
        }
        LOGI("media", "AMediaCodec: %s decoder on Media Foundation", mime_->mime);
        return true;
    }

    // Lets the GPU decode, where the decoder can (AXRB_MEDIA_HARDWARE=0: never).
    bool use_hardware() {
        if (!video() || !decoder_gpu().manager) return false;
        Com<IMFAttributes> attributes;
        if (FAILED(transform_->GetAttributes(attributes.put())) || !MFGetAttributeUINT32(attributes.p, MF_SA_D3D11_AWARE, FALSE)) return false;
        return SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(decoder_gpu().manager)));
    }

    bool set_types() {
        Com<IMFAttributes> attributes;
        if (SUCCEEDED(transform_->GetAttributes(attributes.put())) && attributes) attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        Com<IMFMediaType> in;
        if (FAILED(MFCreateMediaType(in.put()))) return false;
        if (video()) {
            in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            in->SetGUID(MF_MT_SUBTYPE, *mime_->subtype);
            in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (config_.width > 0 && config_.height > 0) MFSetAttributeSize(in.p, MF_MT_FRAME_SIZE, config_.width, config_.height);
        } else {
            in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            in->SetGUID(MF_MT_SUBTYPE, *mime_->subtype);
            if (config_.sample_rate > 0) in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, config_.sample_rate);
            if (config_.channels > 0) in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, config_.channels);
            if (*mime_->subtype == MFAudioFormat_AAC) {
                const bool adts = config_.is_adts != 0;
                std::vector<uint8_t> user(12, 0);
                user[0] = adts ? 1 : 0;  // wPayloadType
                user[2] = 0xfe;          // wAudioProfileLevelIndication: unknown
                if (!adts) {
                    auto asc = !csd_.empty() ? csd_[0] : aac_config(config_.sample_rate, config_.channels);
                    user.insert(user.end(), asc.begin(), asc.end());
                }
                in->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, adts ? 1 : 0);
                in->SetBlob(MF_MT_USER_DATA, user.data(), static_cast<UINT32>(user.size()));
            } else if (*mime_->subtype == MFAudioFormat_Opus) {
                const auto head = !csd_.empty() && csd_[0].size() >= 19 ? csd_[0] : opus_head(config_.sample_rate, config_.channels);
                in->SetBlob(MF_MT_USER_DATA, head.data(), static_cast<UINT32>(head.size()));
            } else if (*mime_->subtype == MFAudioFormat_Vorbis && csd_.size() >= 2) {
                static const uint8_t comments[] = {3, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, 0, 0, 0, 0, 1};  // none
                const uint32_t v[6] = {static_cast<uint32_t>(config_.channels), static_cast<uint32_t>(config_.sample_rate), 32,
                                       static_cast<uint32_t>(csd_[0].size()), sizeof comments, static_cast<uint32_t>(csd_[1].size())};
                std::vector<uint8_t> user(reinterpret_cast<const uint8_t*>(v), reinterpret_cast<const uint8_t*>(v) + sizeof v);
                user.insert(user.end(), csd_[0].begin(), csd_[0].end());
                user.insert(user.end(), comments, comments + sizeof comments);
                user.insert(user.end(), csd_[1].begin(), csd_[1].end());
                in->SetBlob(MF_MT_USER_DATA, user.data(), static_cast<UINT32>(user.size()));
            }
        }
        HRESULT hr = transform_->SetInputType(0, in.p, 0);
        if (FAILED(hr)) {
            LOGW("media", "AMediaCodec %s: input type rejected 0x%08lx", mime_->mime, static_cast<unsigned long>(hr));
            return false;
        }
        return set_output_type();
    }

    bool set_output_type() {
        // 10-bit streams may come as P010 only.
        if (video() && set_output_type(MFVideoFormat_P010, true)) return true;
        if (set_output_type(video() ? MFVideoFormat_NV12 : MFAudioFormat_PCM, false)) return true;
        if (!video() && set_output_type(MFAudioFormat_Float, false)) return true;
        // Video decoders offer output types only once they have parsed a frame.
        if (video()) {
            format_ready_ = false;
            return true;
        }
        return false;
    }

    // `only`: when the decoder offers nothing in 8 bits.
    bool set_output_type(const GUID& format, bool only) {
        if (only) {
            bool offered = false;
            for (DWORD i = 0;; ++i) {
                Com<IMFMediaType> type;
                if (FAILED(transform_->GetOutputAvailableType(0, i, type.put()))) break;
                GUID subtype{};
                type->GetGUID(MF_MT_SUBTYPE, &subtype);
                if (subtype == MFVideoFormat_NV12) return false;
                offered |= subtype == format;
            }
            if (!offered) return false;
        }
        for (DWORD i = 0;; ++i) {
            Com<IMFMediaType> type;
            const HRESULT hr = transform_->GetOutputAvailableType(0, i, type.put());
            if (FAILED(hr)) break;
            GUID subtype{};
            type->GetGUID(MF_MT_SUBTYPE, &subtype);
            const bool wanted = subtype == format && (format != MFAudioFormat_PCM || MFGetAttributeUINT32(type.p, MF_MT_AUDIO_BITS_PER_SAMPLE, 16) == 16);
            if (!wanted) continue;
            if (FAILED(transform_->SetOutputType(0, type.p, 0))) continue;
            Com<IMFMediaType> actual;
            if (FAILED(transform_->GetOutputCurrentType(0, actual.put()))) return false;
            if (video()) {
                UINT32 w = 0, h = 0;
                MFGetAttributeSize(actual.p, MF_MT_FRAME_SIZE, &w, &h);
                width_ = w;
                height_ = h;
                ten_bit_ = format == MFVideoFormat_P010;
                const UINT32 matrix = MFGetAttributeUINT32(actual.p, MF_MT_YUV_MATRIX, 0);
                matrix_ = matrix == MFVideoTransferMatrix_BT709 ? 709 : matrix == MFVideoTransferMatrix_BT601 ? 601
                        : matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12 ? 2020 : 0;
                full_range_ = MFGetAttributeUINT32(actual.p, MF_MT_VIDEO_NOMINAL_RANGE, 0) == MFNominalRange_0_255;
                MFVideoArea area{};
                if (SUCCEEDED(actual->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof area, nullptr)) &&
                    area.Area.cx > 0 && area.Area.cy > 0)
                    crop_ = {area.OffsetX.value, area.OffsetY.value, area.OffsetX.value + area.Area.cx, area.OffsetY.value + area.Area.cy};
                else if (config_.width > 0 && config_.height > 0 && static_cast<UINT32>(config_.width) <= w && static_cast<UINT32>(config_.height) <= h)
                    crop_ = {0, 0, config_.width, config_.height};
                else
                    crop_ = {0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
            } else {
                float_ = format == MFAudioFormat_Float;
                rate_ = MFGetAttributeUINT32(actual.p, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
                channels_ = MFGetAttributeUINT32(actual.p, MF_MT_AUDIO_NUM_CHANNELS, 0);
            }
            format_pending_ = true;
            ++generation_;
            format_ready_ = !video() || (width_ && height_);
            return true;
        }
        return false;
    }

    bool more_output() {
        pull();
        return !frames_.empty();
    }

    // Collects every frame the decoder can produce now. False if none.
    bool pull() {
        bool any = false;
        for (int guard = 0; guard < 256; ++guard) {
            MFT_OUTPUT_STREAM_INFO stream{};
            if (FAILED(transform_->GetOutputStreamInfo(0, &stream))) return any;
            Com<IMFSample> own;
            if (!(stream.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                Com<IMFMediaBuffer> buffer;
                const DWORD size = std::max<DWORD>(stream.cbSize, video() ? width_ * height_ * 2 + 4096 : 64 * 1024);
                if (FAILED(MFCreateMemoryBuffer(size, buffer.put())) || FAILED(MFCreateSample(own.put()))) return any;
                own->AddBuffer(buffer.p);
            }
            MFT_OUTPUT_DATA_BUFFER out{};
            out.pSample = own.p;
            DWORD status = 0;
            const HRESULT hr = transform_->ProcessOutput(0, 1, &out, &status);
            if (out.pEvents) out.pEvents->Release();
            Com<IMFSample> produced;
            if (out.pSample && out.pSample != own.p) produced.p = out.pSample;
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return any;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!set_output_type()) return any;
                format_pending_ = true;
                continue;
            }
            if (FAILED(hr)) {
                LOGW("media", "AMediaCodec %s: decode failed 0x%08lx", mime_->mime, static_cast<unsigned long>(hr));
                return any;
            }
            IMFSample* sample = produced ? produced.p : own.p;
            Frame frame;
            LONGLONG time = 0;
            frame.time_us = SUCCEEDED(sample->GetSampleTime(&time)) ? time / 10 : last_input_us_;
            frame.sequence = ++sequence_;
            if (video()) frame.picture = picture(sample, frame.time_us);
            else frame.bytes = float_ ? to_16_bit(buffer_bytes(sample)) : buffer_bytes(sample);
            if (!frame.picture && frame.bytes.empty()) continue;
            last_output_us_ = frame.time_us;
            frames_.push_back(std::move(frame));
            any = true;
        }
        return any;
    }

    static std::vector<uint8_t> to_16_bit(const std::vector<uint8_t>& samples) {
        std::vector<uint8_t> out(samples.size() / 4 * 2);
        for (size_t i = 0; i < out.size() / 2; ++i) {
            float f;
            std::memcpy(&f, &samples[i * 4], 4);
            const auto v = static_cast<int16_t>(std::clamp(f, -1.0f, 1.0f) * 32767.0f);
            std::memcpy(&out[i * 2], &v, 2);
        }
        return out;
    }

    void describe(Picture& out, int64_t time_us) const {
        out.width = width_;
        out.height = height_;
        out.crop_x = static_cast<uint32_t>(crop_.left);
        out.crop_y = static_cast<uint32_t>(crop_.top);
        out.crop_width = static_cast<uint32_t>(crop_.right - crop_.left);
        out.crop_height = static_cast<uint32_t>(crop_.bottom - crop_.top);
        out.matrix = matrix_;
        out.full_range = full_range_;
        out.time_us = time_us;
    }

    // The picture without its pixels, which stay in a texture; null when they cannot.
    std::shared_ptr<Picture> picture_on_gpu(IMFSample* sample, int64_t time_us) {
        Com<IMFMediaBuffer> buffer;
        Com<IMFDXGIBuffer> dxgi;
        Com<ID3D11Texture2D> texture;
        UINT index = 0;
        if (FAILED(sample->GetBufferByIndex(0, buffer.put())) || FAILED(buffer->QueryInterface(IID_PPV_ARGS(dxgi.put()))) ||
            FAILED(dxgi->GetResource(IID_PPV_ARGS(texture.put()))) || FAILED(dxgi->GetSubresourceIndex(&index)))
            return nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.Width < width_ || desc.Height < height_) return nullptr;
        if (!textures_) textures_ = std::make_shared<Pool<GpuPicture>>(1);
        ID3D11DeviceContext* const context = decoder_gpu().context;
        if (copied_) {
            // One picture ahead of the GPU, no more: with many the decoder finds the
            // hardware busy. While a video plays, the last one is long finished.
            const ULONGLONG start = GetTickCount64();
            for (int i = 0; context->GetData(copied_.p, nullptr, 0, 0) == S_FALSE && GetTickCount64() - start < 1000; ++i)
                i < 200 ? static_cast<void>(SwitchToThread()) : Sleep(1);
        } else {
            const D3D11_QUERY_DESC event{D3D11_QUERY_EVENT, 0};
            const HRESULT hr = gpu_pictures().called(decoder_gpu().device->CreateQuery(&event, copied_.put()));
            if (FAILED(hr)) {
                copied_.reset();
                gpu_pictures().failed("no query", hr);
                return nullptr;
            }
        }
        auto kept = textures_->take();
        if (!kept->store(texture.p, index)) return nullptr;
        context->End(copied_.p);
        auto out = std::make_shared<Picture>();
        describe(*out, time_us);
        out->gpu = std::move(kept);
        return out;
    }

    // Tightly packed NV12 (stride = width, slice height = height).
    std::shared_ptr<Picture> picture(IMFSample* sample, int64_t time_us) {
        if (!width_ || !height_) return nullptr;
        if (on_gpu_ && gpu_pictures().work)
            if (auto out = picture_on_gpu(sample, time_us)) return out;
        auto out = pool_ ? pool_->take() : std::make_shared<Picture>();
        describe(*out, time_us);
        out->show_at_ns = 0;
        out->bytes.resize(out->stored_size());
        Com<IMFMediaBuffer> buffer;
        if (FAILED(sample->GetBufferByIndex(0, buffer.put()))) return nullptr;
        Com<IMFDXGIBuffer> dxgi;
        if (SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(dxgi.put())))) return read_texture(dxgi.p, *out) ? out : nullptr;
        Com<IMF2DBuffer> two;
        BYTE* scan = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(two.put()))) && SUCCEEDED(two->Lock2D(&scan, &pitch))) {
            copy_planes(scan, pitch, scan + ptrdiff_t(pitch) * height_, ten_bit_, *out);
            two->Unlock2D();
            return out;
        }
        BYTE* data = nullptr;
        DWORD length = 0;
        if (FAILED(buffer->Lock(&data, nullptr, &length))) return nullptr;
        const ptrdiff_t row = ptrdiff_t(width_) * (ten_bit_ ? 2 : 1);
        const bool whole = length >= size_t(row) * height_ * 3 / 2;
        if (whole) copy_planes(data, row, data + row * height_, ten_bit_, *out);
        buffer->Unlock();
        return whole ? out : nullptr;
    }

    // A frame the GPU decoded, through a texture the CPU can read.
    bool read_texture(IMFDXGIBuffer* buffer, Picture& out) {
        Com<ID3D11Texture2D> texture;
        UINT index = 0;
        if (FAILED(buffer->GetResource(IID_PPV_ARGS(texture.put()))) || FAILED(buffer->GetSubresourceIndex(&index))) return false;
        D3D11_TEXTURE2D_DESC desc{}, have{};
        texture->GetDesc(&desc);
        if (desc.Width < width_ || desc.Height < height_) return false;
        if (staging_) staging_->GetDesc(&have);
        if (have.Width != desc.Width || have.Height != desc.Height || have.Format != desc.Format) {
            D3D11_TEXTURE2D_DESC want = desc;
            want.ArraySize = 1;
            want.Usage = D3D11_USAGE_STAGING;
            want.BindFlags = want.MiscFlags = 0;
            want.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(decoder_gpu().device->CreateTexture2D(&want, nullptr, staging_.put()))) return false;
        }
        ID3D11DeviceContext* context = decoder_gpu().context;
        context->CopySubresourceRegion(staging_.p, 0, 0, 0, 0, texture.p, index, nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context->Map(staging_.p, 0, D3D11_MAP_READ, 0, &map))) return false;
        const auto* data = static_cast<const uint8_t*>(map.pData);
        copy_planes(data, map.RowPitch, data + size_t{map.RowPitch} * desc.Height, ten_bit_, out);
        context->Unmap(staging_.p, 0);
        return true;
    }

    const Mime* mime_;
    CodecConfig config_{};
    Show show_;
    std::shared_ptr<Pool<Picture>> pool_;  // null: new memory for each picture
    std::shared_ptr<Pool<GpuPicture>> textures_;
    Com<ID3D11Query> copied_;  // the last picture into its texture
    bool on_gpu_ = false;
    int64_t surface_ = 0;
    Com<IMFTransform> transform_;
    std::vector<std::vector<uint8_t>> csd_;
    std::vector<uint8_t> extra_;
    std::deque<Frame> frames_;
    std::map<uint64_t, Frame> held_;
    bool prefix_pending_ = true, draining_ = false, eos_sent_ = false, format_pending_ = false, format_ready_ = false;
    uint64_t sequence_ = 0;
    uint32_t generation_ = 0;
    bool float_ = false, ten_bit_ = false, full_range_ = false;
    int matrix_ = 0;
    Com<ID3D11Texture2D> staging_;
    int64_t last_input_us_ = 0, last_output_us_ = 0;
    UINT32 width_ = 0, height_ = 0, rate_ = 0, channels_ = 0;
    RECT crop_{};
};


}  // namespace axrb::media

#endif  // _WIN32
