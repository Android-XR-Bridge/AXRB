// AudioTrack's player (src/hle/media/pcm_track.cpp) on a made-up sound device
// that plays only when the test says so. A track whose stream opens, starts and
// closes on its own thread must do what one does whose caller waits for all of
// that: the same samples heard, the same positions, the same answers, also for
// what the app asks before the stream is open. Then the ways that can go wrong:
// a device that is slow, gone or refused, and threads that release each
// other's tracks. Prints PCM_TRACK_PASS.
//   axrb-pcm-track-test [cases] [first seed]

#include "audio.h"
#include "hle/media/pcm_track.h"
#include "kernel.h"
#include "log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

using axrb::hle::PcmTrack;
using namespace std::chrono_literals;

namespace {

std::atomic<int> failures{0};
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        } \
    } while (0)

constexpr int kBurst = 48, kCapacity = 4 * kBurst;

struct Stream {
    int channels = 1;
    bool started = false, silent = false, busy = false;
    std::vector<float> waiting, heard;
    int64_t position = 0, waits = 0, writes = 0, starts = 0, ends = 0;
    int32_t room() const { return busy ? 0 : kCapacity - static_cast<int32_t>(waiting.size()) / channels; }
};
struct Device {
    std::mutex lock;
    std::condition_variable changed;
    std::map<int64_t, Stream> streams;
    std::vector<std::weak_ptr<PcmTrack>> made;
    int64_t last = 0, hurry = 0;
    std::thread::id tester;  // the thread that plays the app
    int opening = 0, most_opening = 0, wrong = 0, logged = 0;
    bool gate = true;       // false: opening takes until it is true
    bool refuses = false;   // audio_open gives an error
    bool busy = false;      // new streams have no room
    int slow_us = 0;        // opening takes up to this
};
// One for each thread that compares, by what its streams' rate leaves over 1000.
// They outlive the tracks' threads.
constexpr int kDevices = 33;
Device* const devices = new Device[kDevices];
thread_local Device* mine = devices;
#define device (*mine)
struct Use {  // what a function of audio.h does is for the device of its stream
    explicit Use(int64_t i) { mine = &devices[i]; }
    ~Use() { mine = before; }
    Device* const before = mine;
};

template <class F>
bool until(F&& condition) {
    std::unique_lock<std::mutex> held(device.lock);
    return device.changed.wait_for(held, 10s, condition);
}
void set(bool Device::*what, bool value) {
    std::lock_guard<std::mutex> held(device.lock);
    device.*what = value;
    device.changed.notify_all();
}

}  // namespace

namespace axrb {

void log_write(LogLevel, const char*, const char*, ...) {
    std::lock_guard<std::mutex> held(device.lock);
    ++device.logged;
}
int64_t monotonic_ns() { return std::chrono::steady_clock::now().time_since_epoch().count(); }

int64_t audio_open_silent(int32_t rate, int32_t channels, int32_t, int32_t*, int32_t*, int32_t*) {
    const Use use(rate % 1000);
    std::lock_guard<std::mutex> held(device.lock);
    Stream s;
    s.channels = channels;
    s.silent = true;
    device.streams[++device.last] = s;
    device.changed.notify_all();
    return device.last * kDevices + rate % 1000;
}
int64_t audio_open(int32_t rate, int32_t channels, int32_t, int32_t*, int32_t*, int32_t*, bool) {
    const Use use(rate % 1000);
    std::unique_lock<std::mutex> held(device.lock);
    device.most_opening = std::max(device.most_opening, ++device.opening);
    device.changed.notify_all();
    device.changed.wait(held, [] { return device.gate; });
    if (device.slow_us) {
        const int us = static_cast<int>(device.last * 7919 % device.slow_us);
        held.unlock();
        std::this_thread::sleep_for(std::chrono::microseconds(us));
        held.lock();
    }
    --device.opening;
    device.changed.notify_all();
    if (device.refuses) return -889;
    Stream s;
    s.channels = channels;
    s.busy = device.busy;
    device.streams[++device.last] = s;
    return device.last * kDevices + rate % 1000;
}
#define STREAM(result) \
    const auto found = device.streams.find(stream); \
    if (found == device.streams.end()) return result; \
    Stream& s = found->second
int32_t audio_start(int64_t stream) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::lock_guard<std::mutex> held(device.lock);
    STREAM(-892);
    s.started = true;
    ++s.starts;
    device.changed.notify_all();
    return 0;
}
int32_t audio_stop(int64_t stream) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::lock_guard<std::mutex> held(device.lock);
    STREAM(-892);
    s.started = false;
    device.changed.notify_all();
    return 0;
}
int32_t audio_flush(int64_t stream) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::lock_guard<std::mutex> held(device.lock);
    STREAM(-892);
    if (s.started) return 0;
    s.waiting.clear();
    s.position = 0;
    if (std::this_thread::get_id() != device.tester) ++s.ends;  // the track's thread: all was heard
    device.changed.notify_all();
    return 0;
}
int32_t audio_wait(int64_t stream, int64_t) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::unique_lock<std::mutex> held(device.lock);
    {
        STREAM(-892);
        ++s.waits;
        device.changed.notify_all();
        if (s.room() >= kBurst || !s.started) return s.room();
    }
    const int64_t hurry = device.hurry;
    device.changed.wait_for(held, 20ms, [&] { return device.hurry != hurry || !device.streams.count(stream) || device.streams[stream].room() >= kBurst; });
    STREAM(-892);
    return s.room();
}
int32_t audio_write(int64_t stream, const void* samples, int32_t frames) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::lock_guard<std::mutex> held(device.lock);
    STREAM((++device.wrong, -892));
    const int32_t n = std::min(frames, s.room());
    const auto* from = static_cast<const float*>(samples);
    s.waiting.insert(s.waiting.end(), from, from + n * s.channels);
    ++s.writes;
    device.changed.notify_all();
    return n;
}
int32_t audio_position(int64_t stream, int64_t* frames, int64_t* time_ns) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::lock_guard<std::mutex> held(device.lock);
    STREAM(-892);
    *frames = s.position;
    *time_ns = monotonic_ns();
    return 0;
}
void audio_close(int64_t stream) {
    const Use use(stream % kDevices);
    stream /= kDevices;
    std::lock_guard<std::mutex> held(device.lock);
    if (!stream) return;  // released before it was open
    const auto found = device.streams.find(stream);
    if (found == device.streams.end() || found->second.started) ++device.wrong;
    if (found != device.streams.end()) device.streams.erase(found);
    device.changed.notify_all();
}

}  // namespace axrb

namespace {

// Time passes for every stream that runs.
void play_on(int frames) {
    std::lock_guard<std::mutex> held(device.lock);
    for (auto& [id, s] : device.streams) {
        if (!s.started) continue;
        const auto n = std::min<ptrdiff_t>(static_cast<ptrdiff_t>(frames) * s.channels, static_cast<ptrdiff_t>(s.waiting.size()));
        s.heard.insert(s.heard.end(), s.waiting.begin(), s.waiting.begin() + n);
        s.waiting.erase(s.waiting.begin(), s.waiting.begin() + n);
        s.position += n / s.channels;
    }
    device.changed.notify_all();
}
int64_t last_stream() {
    std::lock_guard<std::mutex> held(device.lock);
    return device.last;
}

std::shared_ptr<PcmTrack> make(int rate, int channels, int encoding, size_t bytes, bool fixed, bool in_background) {
    auto track = PcmTrack::make(rate, channels, encoding, bytes, fixed, in_background);
    if (mine == devices) {
        std::lock_guard<std::mutex> held(device.lock);
        device.made.push_back(track);
    }
    return track;
}
// Each track was released: their threads end and leave no stream behind.
void all_ended() {
    const auto late = std::chrono::steady_clock::now() + 10s;
    const auto left = [] {
        std::lock_guard<std::mutex> held(device.lock);
        return std::any_of(device.made.begin(), device.made.end(), [](const auto& track) { return !track.expired(); });
    };
    while (left() && std::chrono::steady_clock::now() < late) std::this_thread::sleep_for(1ms);
    CHECK(!left());
    std::lock_guard<std::mutex> held(device.lock);
    CHECK(device.streams.empty() && device.opening == 0 && device.wrong == 0);
    device.made.clear();
}

// One track with what the test knows about it.
struct Player {
    std::shared_ptr<PcmTrack> track;
    int64_t stream = 0;
    int64_t ends = 0;
    bool runs = false;      // its thread has something to do
    bool draining = false;  // stopped, and not all was heard yet

    // Until the track's thread has seen the last command and has nothing left
    // to write: two more rounds without a write, or it found the end.
    void settle() {
        std::unique_lock<std::mutex> held(device.lock);
        const auto ended = [&](Stream& s) {
            if (s.ends == ends) return false;
            ends = s.ends;
            runs = draining = false;
            return true;
        };
        while (runs) {
            Stream& s = device.streams.at(stream);
            if (ended(s)) return;
            const int64_t waits = s.waits, writes = s.writes;
            const auto late = std::chrono::steady_clock::now() + 5s;
            while (s.waits < waits + 2 && s.writes == writes && s.ends == ends) {
                ++device.hurry;  // ends the wait of a track's thread
                device.changed.notify_all();
                if (device.changed.wait_until(held, late) == std::cv_status::timeout) {
                    std::printf("the track's thread is stuck\n");
                    ++failures;
                    return;
                }
            }
            if (ended(s)) return;
            if (s.writes == writes) return;
        }
    }
};

struct Command {
    enum Kind { kPlay, kPause, kStop, kFlush, kWrite, kVolume, kRate, kLoop, kSeek, kTime, kKinds } kind;
    int a, b, c;
};

// The same commands for a track of each way. `early`: how many of them come
// before the stream is open; for the other track the device has no room then.
void compare(uint64_t seed, int rate) {
    std::mt19937_64 random(seed);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<uint64_t>(n)); };
    static const int encodings[] = {PcmTrack::k16, PcmTrack::k8, PcmTrack::kFloat, PcmTrack::k24, PcmTrack::k32};
    const int channels = 1 + pick(2), encoding = encodings[pick(5)];
    const bool fixed = pick(2);
    const size_t frame = static_cast<size_t>(PcmTrack::sample_bytes(encoding) * channels), frames = static_cast<size_t>(1 + pick(pick(2) ? 100 : 1000));
    const int early = pick(2) ? pick(8) : 0;
    std::vector<Command> commands;
    // Before the stream is open the old way's thread already saw a stop() with
    // nothing to play, so what follows one differs, as it does by chance there.
    bool stopping = false;
    for (int i = 0, n = 5 + pick(40); i < n; ++i) {
        Command c{static_cast<Command::Kind>(pick(Command::kKinds)), pick(1 << 20), pick(1 << 20), pick(1 << 20)};
        if (pick(3) == 0) c.kind = pick(2) ? Command::kPlay : Command::kWrite;
        if (i < early) {
            if (c.kind == Command::kTime || (stopping && c.kind != Command::kPlay)) c.kind = Command::kVolume;
            stopping = c.kind == Command::kStop || (stopping && c.kind != Command::kPlay);
        }
        commands.push_back(c);
    }
    std::vector<uint8_t> samples(frames * frame * 2);
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<uint8_t>(random());
    if (encoding == PcmTrack::kFloat)
        for (size_t i = 0; i + 4 <= samples.size(); i += 4) {
            const float v = static_cast<float>(static_cast<int>(random() % 2001) - 1000) / 1000;
            std::memcpy(&samples[i], &v, 4);
        }

    std::vector<std::vector<int64_t>> answers(2);
    std::vector<std::vector<float>> heard(2);
    for (const int way : {0, 1}) {
        if (early) set(way ? &Device::gate : &Device::busy, way ? false : true);
        Player p;
        p.track = make(rate, channels, encoding, frames * frame, fixed, way != 0);
        CHECK(p.track);
        if (!p.track) return;
        CHECK(p.track->buffer_frames() == frames);
        if (!early && way) CHECK(until([&] { return device.opening == 0; }));
        const auto opened = [&] {
            if (early) {
                std::lock_guard<std::mutex> held(device.lock);
                device.gate = true;
                device.busy = false;
                for (auto& [id, s] : device.streams) s.busy = false;
                device.changed.notify_all();
            }
            CHECK(until([] { return device.streams.size() == 1; }));
            p.stream = last_stream();
        };
        size_t written = 0;
        for (size_t i = 0; i < commands.size(); ++i) {
            if (i == static_cast<size_t>(early)) {
                opened();
                p.settle();
            }
            const Command& c = commands[i];
            int64_t answer = 0;
            switch (c.kind) {
                case Command::kPlay:
                    p.track->play();
                    p.runs = true;
                    p.draining = false;
                    break;
                case Command::kPause:
                    p.track->pause();
                    p.runs = p.draining = false;
                    break;
                case Command::kStop:
                    p.track->stop();
                    p.draining = p.runs;
                    break;
                case Command::kFlush:
                    p.track->flush();
                    if (p.draining) p.runs = p.draining = false;
                    break;
                case Command::kWrite: {
                    const size_t size = static_cast<size_t>(c.a) % (frames * frame + 1), at = written % (samples.size() - size + 1) / frame * frame;
                    answer = static_cast<int64_t>(p.track->write(&samples[at], size, false));
                    written += static_cast<size_t>(answer);
                    break;
                }
                case Command::kVolume: p.track->set_volume(static_cast<float>(c.a % 11) / 10, static_cast<float>(c.b % 11) / 10); break;
                case Command::kRate: p.track->set_rate(c.a % 3 ? 1 : 0.5 + c.b % 20 / 10.0); break;
                case Command::kLoop: {
                    const int64_t start = c.a % static_cast<int>(frames), end = start + 1 + c.b % static_cast<int>(frames - start);
                    p.track->set_loop(start, end, c.c % 4 - 1);
                    break;
                }
                case Command::kSeek: answer = p.track->set_position(c.a % static_cast<int>(frames + 2)); break;
                case Command::kTime:
                    for (int k = c.a % 8; k >= 0; --k) {
                        play_on(c.b % (2 * kBurst));
                        p.settle();
                    }
                    break;
                default: break;
            }
            if (i >= static_cast<size_t>(early)) p.settle();
            answers[way].push_back(answer);
            answers[way].push_back(p.track->position());
        }
        if (commands.size() <= static_cast<size_t>(early)) opened();
        p.settle();
        {
            std::lock_guard<std::mutex> held(device.lock);
            heard[way] = device.streams.at(p.stream).heard;
        }
        p.track->release();
        CHECK(until([] { return device.streams.empty(); }));
    }
    if (answers[0] != answers[1] || heard[0] != heard[1]) {
        if (++failures <= 20) std::printf("FAIL seed %llu: %zu and %zu samples heard, answers %s\n", static_cast<unsigned long long>(seed), heard[0].size(), heard[1].size(), answers[0] == answers[1] ? "the same" : "differ");
    }
}

// The app's thread waits for nothing that the device does.
void app_does_not_wait() {
    std::vector<uint8_t> samples(2 * 500, 1);
    const auto first = make(2000, 1, PcmTrack::k16, samples.size(), true, true);
    CHECK(first && last_stream() > 0);
    {
        std::lock_guard<std::mutex> held(device.lock);
        device.most_opening = 0;
        device.gate = false;
    }
    const int64_t before = last_stream();
    std::vector<std::shared_ptr<PcmTrack>> tracks;
    for (int i = 0; i < 16; ++i) {
        for (size_t k = 0; k < samples.size(); k += 2) samples[k] = 0, samples[k + 1] = static_cast<uint8_t>(i + 1);
        tracks.push_back(make(2000, 1, PcmTrack::k16, samples.size(), true, true));
        CHECK(tracks.back()->write(samples.data(), samples.size(), true) == samples.size());
        tracks.back()->play();
        CHECK(tracks.back()->position() == 0);
    }
    first->play();
    CHECK(until([&] { return !device.streams.empty() && device.streams.begin()->second.started; }));
    first->release();  // asked for after the 16, so it ends after them
    tracks[5]->release();
    tracks[15]->release();
    std::this_thread::sleep_for(5ms);
    {
        std::lock_guard<std::mutex> held(device.lock);
        CHECK(device.last == before);
        CHECK(device.streams.size() == 1 && device.streams.begin()->second.started);
    }
    set(&Device::gate, true);
    // Opened one after another in their order, and heard.
    CHECK(until([&] {
        int running = 0;
        for (const auto& [id, s] : device.streams) running += s.started && !s.waiting.empty();
        return running == 14;
    }));
    {
        std::lock_guard<std::mutex> held(device.lock);
        CHECK(device.most_opening == 1);
        CHECK(device.last == before + 14);
        float last = 0;
        for (const auto& [id, s] : device.streams)
            if (s.started && !s.waiting.empty()) {
                CHECK(s.waiting[0] > last && s.starts == 1);
                last = s.waiting[0];
            }
    }
    for (int i = 0; i < 15; ++i)
        if (i != 5) tracks[static_cast<size_t>(i)]->release();
}

// What the app is told when the device refuses.
void refused() {
    {
        std::lock_guard<std::mutex> held(device.lock);
        device.logged = 0;
        device.refuses = true;
    }
    CHECK(!make(3000, 2, PcmTrack::k16, 400, false, true));  // the first of its kind: told at once
    CHECK(!make(3000, 2, PcmTrack::k16, 400, false, true));
    CHECK(!make(3000, 2, PcmTrack::k16, 400, false, false));
    set(&Device::refuses, false);
    const auto good = make(3000, 2, PcmTrack::k16, 400, false, true);
    CHECK(good);
    set(&Device::refuses, true);
    // The device went away since: this one plays to nowhere and never holds up the app.
    const auto silent = make(3000, 2, PcmTrack::k16, 400, false, true);
    CHECK(silent);
    silent->play();
    CHECK(until([] { return std::any_of(device.streams.begin(), device.streams.end(), [](const auto& s) { return s.second.silent && s.second.started; }); }));
    std::vector<uint8_t> samples(4000);
    std::atomic<bool> done{false};
    std::thread app([&] {
        CHECK(silent->write(samples.data(), samples.size(), true) == samples.size());
        done = true;
    });
    while (!done) {
        play_on(kBurst);
        std::this_thread::sleep_for(100us);
    }
    app.join();
    CHECK(silent->position() > 0);
    {
        std::lock_guard<std::mutex> held(device.lock);
        CHECK(device.logged == 1);
    }
    CHECK(!make(3000, 2, PcmTrack::k16, 400, false, true));  // the next one is told
    set(&Device::refuses, false);
    good->release();
    silent->release();
}

// release() while the stream opens, and with a thread that waits in write().
void released_early() {
    make(4000, 1, PcmTrack::k8, 100, false, true)->release();
    CHECK(until([] { return device.streams.empty(); }));
    set(&Device::gate, false);
    const auto track = make(4000, 1, PcmTrack::k8, 100, false, true);
    CHECK(until([] { return device.opening == 1; }));
    std::vector<uint8_t> samples(1000, 200);
    track->play();
    std::atomic<size_t> taken{1};
    std::thread app([&] { taken = track->write(samples.data(), samples.size(), true); });
    std::this_thread::sleep_for(2ms);
    track->release();
    app.join();
    CHECK(taken <= 100);
    track->play();  // too late
    set(&Device::gate, true);
    CHECK(until([] { return device.opening == 0 && device.streams.empty(); }));
    // Nothing opens: the sound ends before release() returns.
    const auto playing = make(4000, 1, PcmTrack::k8, 100, false, true);
    playing->play();
    playing->write(samples.data(), 100, false);
    CHECK(until([] { return !device.streams.empty() && device.streams.begin()->second.started; }));
    std::this_thread::sleep_for(1ms);
    playing->release();
    std::lock_guard<std::mutex> held(device.lock);
    CHECK(device.streams.empty() || !device.streams.begin()->second.started);
}

// Several threads use and release each other's tracks on a device that is slow,
// refuses now and then and plays by itself.
void threads(uint64_t seed, int rounds) {
    for (const int rate : {5000, 6000}) make(rate, 1, PcmTrack::k16, 200, false, true)->release();
    CHECK(until([] { return device.streams.empty(); }));
    {
        std::lock_guard<std::mutex> held(device.lock);
        device.slow_us = 1500;
    }
    std::atomic<bool> stop{false};
    std::thread clock([&] {
        while (!stop) {
            play_on(kBurst);
            std::this_thread::sleep_for(200us);
        }
    });
    std::mutex lock;
    std::vector<std::shared_ptr<PcmTrack>> tracks(6);
    std::vector<std::thread> apps;
    for (uint64_t t = 0; t < 4; ++t)
        apps.emplace_back([&, t] {
            std::mt19937_64 random(seed * 4 + t);
            std::vector<uint8_t> samples(1000, 3);
            for (int i = 0; i < rounds; ++i) {
                const size_t at = random() % tracks.size();
                std::shared_ptr<PcmTrack> track;
                {
                    std::lock_guard<std::mutex> held(lock);
                    track = tracks[at];
                }
                if (random() % 200 == 0) set(&Device::refuses, random() % 2);
                switch (track ? random() % 9 : 9) {
                    case 0: track->play(); break;
                    case 1: track->pause(); break;
                    case 2: track->stop(); break;
                    case 3: track->flush(); break;
                    case 4:
                    case 5: track->write(samples.data(), random() % samples.size(), false); break;
                    case 6:
                        track->play();
                        track->write(samples.data(), random() % 600, true);
                        break;
                    case 7: CHECK(track->position() >= 0); break;
                    default: {
                        std::shared_ptr<PcmTrack> next = random() % 4 ? make(random() % 2 ? 5000 : 6000, 1, PcmTrack::k16, 200, random() % 2, true) : nullptr;
                        if (next && random() % 2) next->play();
                        {
                            std::lock_guard<std::mutex> held(lock);
                            std::swap(tracks[at], next);
                        }
                        if (next) next->release();
                    }
                }
            }
        });
    // A blocking write ends when the track is paused, stopped or released; the
    // last threads may wait for nobody but this one.
    std::atomic<bool> joined{false};
    std::thread rescue([&] {
        while (!joined) {
            std::this_thread::sleep_for(20ms);
            std::lock_guard<std::mutex> held(lock);
            for (const auto& track : tracks)
                if (track) track->flush(), track->pause();
        }
    });
    for (auto& app : apps) app.join();
    joined = true;
    rescue.join();
    set(&Device::refuses, false);
    for (auto& track : tracks)
        if (track) track->release();
    stop = true;
    clock.join();
    tracks.clear();
    all_ended();
    std::lock_guard<std::mutex> held(device.lock);
    device.slow_us = 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const int cases = argc > 1 ? std::atoi(argv[1]) : 500;
    const uint64_t first = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
    std::atomic<int> next{0};
    std::vector<std::thread> workers;
    for (int w = 1; w < kDevices; ++w)
        workers.emplace_back([&, w] {
            mine = &devices[w];
            device.tester = std::this_thread::get_id();
            // The first of a kind opens at once; the comparison is about the others.
            for (const int channels : {1, 2}) make(1000 + w, channels, PcmTrack::k16, 100, false, true)->release();
            CHECK(until([] { return device.streams.empty(); }));
            for (int i = next++; i < cases && !failures; i = next++) compare(first + static_cast<uint64_t>(i), 1000 + w);
        });
    for (auto& worker : workers) worker.join();
    std::printf("%d cases compared, %d failures\n", cases, failures.load());
    released_early();
    all_ended();
    refused();
    all_ended();
    app_does_not_wait();
    all_ended();
    threads(first, 1500);
    std::printf("%s\n", failures.load() ? "PCM_TRACK_FAIL" : "PCM_TRACK_PASS");
    std::fflush(stdout);
    std::_Exit(failures != 0);
}
