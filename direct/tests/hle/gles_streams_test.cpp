// Which buffers of OpenGL ES apps count as written anew for every batch
// (src/hle/gles_streams.h).
#include "hle/gles_streams.h"

#include <cstdio>
#include <thread>
#include <vector>

using axrb::hle::StreamBuffers;

namespace {

int g_failures = 0;
#define CHECK(condition)                                                                        \
    do {                                                                                        \
        if (!(condition)) std::printf("line %d: %s\n", __LINE__, #condition), ++g_failures;     \
    } while (0)

constexpr int64_t kFrame = 16'000'000, kAll = -1, kSize = 65536;
constexpr unsigned kWrite = StreamBuffers::kWrite, kRead = StreamBuffers::kRead;

struct App {
    StreamBuffers streams;
    int64_t now = 1'000'000'000'000;
    explicit App(bool watching = true) {
        streams.context_created(1, 0);
        for (int i = 0; watching && i < 2; ++i) streams.filled(1, 1000, kSize, now);
        CHECK(streams.any() == watching);
    }

    // One batch; whether the buffer was changed for it.
    bool batch(int name = 1, int64_t size = kSize, int64_t after = kFrame, uint64_t context = 1, unsigned access = kWrite) {
        now += after;
        const bool changed = streams.filled(context, name, size, now);
        CHECK(changed == streams.changed(context, name));
        if (streams.any()) streams.mapped(context, name, 0, kAll, access);  // as libgles.cpp does
        return changed;
    }
    int changed_of(int count, int name = 1, int64_t size = kSize, int64_t after = kFrame, uint64_t context = 1) {
        int n = 0;
        for (int i = 0; i < count; ++i) n += batch(name, size, after, context);
        return n;
    }
};
constexpr int kStart = StreamBuffers::kFills;  // batches before the first that is changed

void watching() {
    App a(false);
    for (int name = 1; name < 100; ++name) CHECK(!a.batch(name));  // meshes, loaded once
    CHECK(a.changed_of(100, 1, kSize, StreamBuffers::kSoon) == 0 && a.changed_of(100, 200, StreamBuffers::kMaxSize + 1) == 0);
    CHECK(!a.streams.any());
    a.now += StreamBuffers::kSoon;
    CHECK(!a.batch() && !a.streams.any());
    CHECK(!a.batch() && a.streams.any());
    CHECK(a.changed_of(kStart) == 1);  // the map after the first batch was not seen
}
void counts() {
    App a;
    CHECK(a.changed_of(kStart) == 0);
    CHECK(a.changed_of(1000) == 1000);
    CHECK(!a.batch(1, kSize, StreamBuffers::kSoon));  // a pause: may be the one that stays
    CHECK(a.changed_of(kStart) == 1);
}
void left_alone() {
    App a;
    CHECK(a.changed_of(100, 1, kSize, StreamBuffers::kSoon) == 0);     // slowly
    CHECK(a.changed_of(100, 2, StreamBuffers::kMaxSize + 1) == 0);     // large
    CHECK(a.changed_of(100, 3, StreamBuffers::kMaxSize) == 100 - kStart);
    CHECK(!a.batch(3, StreamBuffers::kMaxSize + 1));                   // grew
    a.streams.mapped(1, 9, 0, kAll, kWrite);                           // never filled here
    CHECK(!a.streams.changed(1, 9));
    for (int i = 0; i < 100; ++i) CHECK(!a.streams.filled(1, 4, kSize, a.now += kFrame));  // filled without a map
    CHECK(a.changed_of(50, 5) > 0);
    for (int i = 0; i < 3; ++i) a.streams.filled(1, 5, kSize, a.now += kFrame);
    CHECK(!a.streams.changed(1, 5));                                   // no longer mapped
    CHECK(a.changed_of(100, 1, kSize, kFrame, 7) == 0);                // a context nobody saw
    CHECK(a.changed_of(100, 0) == 0);                                  // no buffer
}
void unfit() {
    const struct { int64_t offset, length; unsigned access; bool fit; } second[] = {
        {0, kSize, kWrite, false},                                         // keeps what is there
        {0, 100, kWrite | StreamBuffers::kInvalidateRange, false},         // so does this, around it
        {0, 100, kRead, false},
        {0, 100, kRead | kWrite | StreamBuffers::kUnsynchronized, false},
        {0, 100, kWrite | StreamBuffers::kUnsynchronized, true},
        {0, 100, kWrite | StreamBuffers::kInvalidateBuffer, true},
    };
    for (const auto& s : second) {
        App a;
        CHECK(a.changed_of(20) == 20 - kStart);
        a.streams.mapped(1, 1, s.offset, s.length, s.access);
        CHECK(a.batch() == s.fit);
        CHECK(a.changed_of(100) == (s.fit ? 100 : 0));
        a.streams.replaced(1, 1);  // still the same app with the same buffer
        CHECK(a.changed_of(100) == (s.fit ? 100 - kStart : 0));
        a.streams.deleted(1, 1);
        CHECK(a.changed_of(100) == 100 - kStart);  // another buffer
    }
    const struct { int64_t offset, length; unsigned access; bool fit; } first[] = {
        {0, kSize, kWrite, true}, {0, kSize / 2, kWrite, false}, {1, kSize, kWrite, false},
        {64, 100, kWrite | StreamBuffers::kInvalidateRange, true}, {0, kSize, kRead, false},
    };
    for (const auto& f : first) {
        App a;
        int changed = 0;
        for (int i = 0; i < 100; ++i) {
            changed += a.streams.filled(1, 1, kSize, a.now += kFrame);
            a.streams.mapped(1, 1, f.offset, f.length, f.access);
        }
        CHECK(changed == (f.fit ? 100 - kStart : 0));
    }
}
void usage() {
    App a;
    CHECK(a.changed_of(20) > 0 && a.streams.changed(1, 1) && !a.streams.changed(1, 2));
    a.streams.replaced(1, 1);
    CHECK(!a.streams.changed(1, 1));
    CHECK(a.changed_of(20) > 0);
    a.streams.deleted(1, 1);
    CHECK(!a.streams.changed(1, 1));
}
void contexts() {
    App a;
    a.streams.context_created(2, 1);  // shares with 1
    a.streams.context_created(3, 0);  // its own names
    a.streams.context_created(4, 3);
    a.streams.context_created(5, 9);  // with one nobody saw
    CHECK(a.changed_of(20, 1, kSize, kFrame, 1) == 20 - kStart);
    CHECK(a.streams.changed(2, 1) && !a.streams.changed(3, 1) && !a.streams.changed(4, 1) && !a.streams.changed(5, 1));
    CHECK(a.batch(1, kSize, kFrame, 2));
    CHECK(a.changed_of(20, 1, kSize, kFrame, 3) == 20 - kStart);
    a.streams.deleted(4, 1);
    CHECK(!a.streams.changed(3, 1) && a.streams.changed(1, 1));
    CHECK(a.changed_of(20, 1, kSize, kFrame, 5) == 0);
    a.streams.context_created(1, 0);  // the handle of a destroyed one, used again
    CHECK(!a.streams.changed(1, 1) && a.streams.changed(2, 1));
}
void threads() {
    App a;
    a.streams.context_created(2, 1);
    std::vector<std::thread> all;
    std::atomic<int> wrong{0};
    for (int t = 0; t < 4; ++t)
        all.emplace_back([&, t] {
            int64_t now = 1'000'000'000'000;
            for (int round = 0; round < 200; ++round) {
                int changed = 0;
                for (int i = 0; i < 20; ++i) {
                    changed += a.streams.filled(1 + t % 2, 10 + t, kSize, now += kFrame);
                    a.streams.mapped(1 + t % 2, 10 + t, 0, kSize, kWrite);
                }
                a.streams.deleted(1 + t % 2, 10 + t);
                wrong += changed != 20 - kStart;
            }
        });
    for (auto& t : all) t.join();
    CHECK(wrong == 0);
}

}  // namespace

int main() {
    watching();
    counts();
    left_alone();
    unfit();
    usage();
    contexts();
    threads();
    std::printf(g_failures ? "%d failures\n" : "ok\n", g_failures);
    return g_failures != 0;
}
