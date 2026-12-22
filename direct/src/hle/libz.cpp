// libz.so on the host's zlib.
//
// zlib's z_stream contains uLong fields, 64 bits on Android and 32 on
// Windows, so the guest's structure is not the host's. Each guest stream has
// a host stream (zlib's state points back at it, so its address must not
// change); calls copy the public fields in and out. The guest's zalloc/zfree
// are not used: the host allocates the state.

#include "hle.h"

#include "../log.h"

#include <zlib.h>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace axrb::hle {

namespace {

struct GuestStream {
    uint64_t next_in;
    uint32_t avail_in, pad0;
    uint64_t total_in;
    uint64_t next_out;
    uint32_t avail_out, pad1;
    uint64_t total_out;
    uint64_t msg;
    uint64_t state;
    uint64_t zalloc, zfree, opaque;
    int32_t data_type, pad2;
    uint64_t adler;
    uint64_t reserved;
};
static_assert(sizeof(GuestStream) == 112);

std::mutex g_streams_lock;
std::unordered_map<GuestStream*, z_stream*> g_streams;

z_stream* host_of(GuestStream* g, bool create) {
    std::lock_guard<std::mutex> held(g_streams_lock);
    auto it = g_streams.find(g);
    if (it != g_streams.end()) return it->second;
    if (!create) return nullptr;
    auto* h = new z_stream{};
    g_streams[g] = h;
    return h;
}
// gzip headers being written or read, which zlib refers to until it is done.
struct Header {
    gz_header host;
    void* guest;  // where inflate's findings go, null if nowhere
};
std::unordered_map<z_stream*, Header> g_headers;
std::atomic<int> g_reading_headers{0};
void header_out(z_stream* h);

void forget(GuestStream* g) {
    std::lock_guard<std::mutex> held(g_streams_lock);
    auto it = g_streams.find(g);
    if (it == g_streams.end()) return;
    if (auto header = g_headers.find(it->second); header != g_headers.end()) {
        if (header->second.guest) g_reading_headers.fetch_sub(1);
        g_headers.erase(header);
    }
    delete it->second;
    g_streams.erase(it);
}

void in(GuestStream* g, z_stream* h) {
    h->next_in = reinterpret_cast<Bytef*>(g->next_in);
    h->avail_in = g->avail_in;
    h->total_in = static_cast<uLong>(g->total_in);
    h->next_out = reinterpret_cast<Bytef*>(g->next_out);
    h->avail_out = g->avail_out;
    h->total_out = static_cast<uLong>(g->total_out);
    h->data_type = g->data_type;
}
void out(GuestStream* g, z_stream* h) {
    g->next_in = reinterpret_cast<uint64_t>(h->next_in);
    g->avail_in = h->avail_in;
    g->total_in = h->total_in;
    g->next_out = reinterpret_cast<uint64_t>(h->next_out);
    g->avail_out = h->avail_out;
    g->total_out = h->total_out;
    g->msg = reinterpret_cast<uint64_t>(h->msg);
    g->state = reinterpret_cast<uint64_t>(h->state);
    g->data_type = h->data_type;
    g->adler = h->adler;
}

template <class F>
int call(GuestStream* g, bool create, F f) {
    if (!g) return Z_STREAM_ERROR;
    z_stream* h = host_of(g, create);
    if (!h) return Z_STREAM_ERROR;
    in(g, h);
    const int r = f(h);
    out(g, h);
    return r;
}

int inflateInit_(GuestStream* g, const char* version, int size) {
    forget(g);
    return call(g, true, [&](z_stream* h) { return ::inflateInit_(h, version, static_cast<int>(sizeof(z_stream))); });
    (void)size;
}
int inflateInit2_(GuestStream* g, int bits, const char* version, int) {
    forget(g);
    return call(g, true, [&](z_stream* h) { return ::inflateInit2_(h, bits, version, static_cast<int>(sizeof(z_stream))); });
}
int inflate_(GuestStream* g, int flush) {
    return call(g, false, [&](z_stream* h) {
        const int r = ::inflate(h, flush);
        if (g_reading_headers.load(std::memory_order_relaxed)) header_out(h);
        return r;
    });
}
int inflateEnd_(GuestStream* g) {
    const int r = call(g, false, [](z_stream* h) { return ::inflateEnd(h); });
    forget(g);
    g->state = 0;
    return r;
}
int inflateReset_(GuestStream* g) { return call(g, false, [](z_stream* h) { return ::inflateReset(h); }); }
int inflateReset2_(GuestStream* g, int bits) { return call(g, false, [&](z_stream* h) { return ::inflateReset2(h, bits); }); }
int inflateSetDictionary_(GuestStream* g, const Bytef* dict, uint32_t n) {
    return call(g, false, [&](z_stream* h) { return ::inflateSetDictionary(h, dict, n); });
}
int inflateSync_(GuestStream* g) { return call(g, false, [](z_stream* h) { return ::inflateSync(h); }); }

int deflateInit_(GuestStream* g, int level, const char* version, int) {
    forget(g);
    return call(g, true, [&](z_stream* h) { return ::deflateInit_(h, level, version, static_cast<int>(sizeof(z_stream))); });
}
int deflateInit2_(GuestStream* g, int level, int method, int bits, int mem, int strategy, const char* version, int) {
    forget(g);
    return call(g, true, [&](z_stream* h) {
        return ::deflateInit2_(h, level, method, bits, mem, strategy, version, static_cast<int>(sizeof(z_stream)));
    });
}
int deflate_(GuestStream* g, int flush) { return call(g, false, [&](z_stream* h) { return ::deflate(h, flush); }); }
int deflateEnd_(GuestStream* g) {
    const int r = call(g, false, [](z_stream* h) { return ::deflateEnd(h); });
    forget(g);
    g->state = 0;
    return r;
}
int deflateReset_(GuestStream* g) { return call(g, false, [](z_stream* h) { return ::deflateReset(h); }); }
int deflateParams_(GuestStream* g, int level, int strategy) {
    return call(g, false, [&](z_stream* h) { return ::deflateParams(h, level, strategy); });
}
int deflateSetDictionary_(GuestStream* g, const Bytef* dict, uint32_t n) {
    return call(g, false, [&](z_stream* h) { return ::deflateSetDictionary(h, dict, n); });
}
uint64_t deflateBound_(GuestStream* g, uint64_t n) {
    z_stream* h = g ? host_of(g, false) : nullptr;
    return h ? ::deflateBound(h, static_cast<uLong>(n)) : ::compressBound(static_cast<uLong>(n));
}

int compress2_(Bytef* dst, uint64_t* dst_len, const Bytef* src, uint64_t src_len, int level) {
    uLongf n = static_cast<uLongf>(*dst_len);
    const int r = ::compress2(dst, &n, src, static_cast<uLong>(src_len), level);
    *dst_len = n;
    return r;
}
int compress_(Bytef* dst, uint64_t* dst_len, const Bytef* src, uint64_t src_len) {
    return compress2_(dst, dst_len, src, src_len, Z_DEFAULT_COMPRESSION);
}
uint64_t compressBound_(uint64_t n) { return ::compressBound(static_cast<uLong>(n)); }
int uncompress_(Bytef* dst, uint64_t* dst_len, const Bytef* src, uint64_t src_len) {
    uLongf n = static_cast<uLongf>(*dst_len);
    const int r = ::uncompress(dst, &n, src, static_cast<uLong>(src_len));
    *dst_len = n;
    return r;
}
int uncompress2_(Bytef* dst, uint64_t* dst_len, const Bytef* src, uint64_t* src_len) {
    uLongf n = static_cast<uLongf>(*dst_len);
    uLong s = static_cast<uLong>(*src_len);
    const int r = ::uncompress2(dst, &n, src, &s);
    *dst_len = n;
    *src_len = s;
    return r;
}
uint64_t crc32_(uint64_t crc, const Bytef* buf, uint32_t n) { return ::crc32(static_cast<uLong>(crc), buf, n); }
uint64_t crc32_z_(uint64_t crc, const Bytef* buf, uint64_t n) { return ::crc32_z(static_cast<uLong>(crc), buf, n); }
uint64_t adler32_(uint64_t adler, const Bytef* buf, uint32_t n) { return ::adler32(static_cast<uLong>(adler), buf, n); }
uint64_t adler32_z_(uint64_t adler, const Bytef* buf, uint64_t n) { return ::adler32_z(static_cast<uLong>(adler), buf, n); }
uint64_t crc32_combine_(uint64_t a, uint64_t b, int64_t len) { return ::crc32_combine(static_cast<uLong>(a), static_cast<uLong>(b), static_cast<z_off_t>(len)); }
uint64_t adler32_combine_(uint64_t a, uint64_t b, int64_t len) { return ::adler32_combine(static_cast<uLong>(a), static_cast<uLong>(b), static_cast<z_off_t>(len)); }

// Both streams must have host streams; the copy's is new.
template <class F>
int copy_stream(GuestStream* to, GuestStream* from, F f) {
    if (!to || !from) return Z_STREAM_ERROR;
    z_stream* source = host_of(from, false);
    if (!source) return Z_STREAM_ERROR;
    in(from, source);
    forget(to);
    *to = *from;
    z_stream* copy = host_of(to, true);
    const int r = f(copy, source);
    if (r != Z_OK) {
        forget(to);
        return r;
    }
    out(to, copy);
    return r;
}
int deflateCopy_(GuestStream* to, GuestStream* from) {
    return copy_stream(to, from, [](z_stream* t, z_stream* f) { return ::deflateCopy(t, f); });
}
int inflateCopy_(GuestStream* to, GuestStream* from) {
    return copy_stream(to, from, [](z_stream* t, z_stream* f) { return ::inflateCopy(t, f); });
}
int deflatePrime_(GuestStream* g, int bits, int value) { return call(g, false, [&](z_stream* h) { return ::deflatePrime(h, bits, value); }); }
int inflatePrime_(GuestStream* g, int bits, int value) { return call(g, false, [&](z_stream* h) { return ::inflatePrime(h, bits, value); }); }
int deflatePending_(GuestStream* g, uint32_t* pending, int* bits) {
    return call(g, false, [&](z_stream* h) { return ::deflatePending(h, pending, bits); });
}
int deflateTune_(GuestStream* g, int good, int lazy, int nice, int chain) {
    return call(g, false, [&](z_stream* h) { return ::deflateTune(h, good, lazy, nice, chain); });
}
int deflateGetDictionary_(GuestStream* g, Bytef* dict, uint32_t* n) {
    return call(g, false, [&](z_stream* h) { return ::deflateGetDictionary(h, dict, n); });
}
int inflateGetDictionary_(GuestStream* g, Bytef* dict, uint32_t* n) {
    return call(g, false, [&](z_stream* h) { return ::inflateGetDictionary(h, dict, n); });
}
int deflateResetKeep_(GuestStream* g) { return call(g, false, [](z_stream* h) { return ::deflateResetKeep(h); }); }
int inflateResetKeep_(GuestStream* g) { return call(g, false, [](z_stream* h) { return ::inflateResetKeep(h); }); }
int inflateSyncPoint_(GuestStream* g) { return call(g, false, [](z_stream* h) { return ::inflateSyncPoint(h); }); }
int inflateUndermine_(GuestStream* g, int on) { return call(g, false, [&](z_stream* h) { return ::inflateUndermine(h, on); }); }
int inflateValidate_(GuestStream* g, int on) { return call(g, false, [&](z_stream* h) { return ::inflateValidate(h, on); }); }
int64_t inflateMark_(GuestStream* g) {
    z_stream* h = g ? host_of(g, false) : nullptr;
    return h ? ::inflateMark(h) : -65536;
}
uint64_t inflateCodesUsed_(GuestStream* g) {
    z_stream* h = g ? host_of(g, false) : nullptr;
    return h ? ::inflateCodesUsed(h) : ~0ull;
}

// gz_header, whose `time` is 64 bits wide on Android.
struct GuestHeader {
    int32_t text, pad0;
    uint64_t time;
    int32_t xflags, os;
    Bytef* extra;
    uint32_t extra_len, extra_max;
    Bytef* name;
    uint32_t name_max, pad1;
    Bytef* comment;
    uint32_t comm_max;
    int32_t hcrc, done, pad2;
};
static_assert(sizeof(GuestHeader) == 80);
gz_header host_header(const GuestHeader& g) {
    gz_header h{};
    h.text = g.text;
    h.time = static_cast<uLong>(g.time);
    h.xflags = g.xflags;
    h.os = g.os;
    h.extra = g.extra;
    h.extra_len = g.extra_len;
    h.extra_max = g.extra_max;
    h.name = g.name;
    h.name_max = g.name_max;
    h.comment = g.comment;
    h.comm_max = g.comm_max;
    h.hcrc = g.hcrc;
    h.done = g.done;
    return h;
}
int deflateSetHeader_(GuestStream* g, const GuestHeader* header) {
    z_stream* h = g ? host_of(g, false) : nullptr;
    if (!h) return Z_STREAM_ERROR;
    gz_header* kept = nullptr;
    if (header) {
        std::lock_guard<std::mutex> held(g_streams_lock);
        kept = &(g_headers[h].host = host_header(*header));
        g_headers[h].guest = nullptr;
    }
    return ::deflateSetHeader(h, kept);
}
int inflateGetHeader_(GuestStream* g, GuestHeader* header) {
    z_stream* h = g ? host_of(g, false) : nullptr;
    if (!h || !header) return Z_STREAM_ERROR;
    gz_header* kept;
    {
        std::lock_guard<std::mutex> held(g_streams_lock);
        kept = &(g_headers[h].host = host_header(*header));
        g_headers[h].guest = header;
        g_reading_headers.fetch_add(1);
    }
    const int r = ::inflateGetHeader(h, kept);
    header->done = kept->done;
    return r;
}
void header_out(z_stream* h) {
    std::lock_guard<std::mutex> held(g_streams_lock);
    auto it = g_headers.find(h);
    if (it == g_headers.end() || !it->second.guest) return;
    const gz_header& from = it->second.host;
    GuestHeader& to = *static_cast<GuestHeader*>(it->second.guest);
    to.text = from.text;
    to.time = from.time;
    to.xflags = from.xflags;
    to.os = from.os;
    to.extra = from.extra;
    to.extra_len = from.extra_len;
    to.name = from.name;
    to.comment = from.comment;
    to.hcrc = from.hcrc;
    to.done = from.done;
    if (from.done) {
        it->second.guest = nullptr;
        g_reading_headers.fetch_sub(1);
    }
}

// The bytes of uInt, uLong, void* and z_off_t (4, 8, 8, 8) as Android's says.
uint64_t zlibCompileFlags_() { return 1 | 2 << 2 | 2 << 4 | 2 << 6; }
uint64_t get_crc_table_() {
    static const uint64_t table = [] {
        const uint64_t at = guest_static(256 * 4, 16);
        std::memcpy(reinterpret_cast<void*>(at), ::get_crc_table(), 256 * 4);
        return at;
    }();
    return table;
}
uint64_t zlib_version_() {
    static uint64_t text = [] {
        const char* v = ::zlibVersion();
        const uint64_t at = guest_static(std::strlen(v) + 1, 1);
        std::memcpy(reinterpret_cast<void*>(at), v, std::strlen(v) + 1);
        return at;
    }();
    return text;
}
const char* z_error_(int code) { return ::zError(code); }

}  // namespace

void register_libz() {
    HostLibrary& lib = host_library("libz.so");
    lib.fn<&inflateInit_>("inflateInit_");
    lib.fn<&inflateInit2_>("inflateInit2_");
    lib.fn<&inflate_>("inflate");
    lib.fn<&inflateEnd_>("inflateEnd");
    lib.fn<&inflateReset_>("inflateReset");
    lib.fn<&inflateReset2_>("inflateReset2");
    lib.fn<&inflateSetDictionary_>("inflateSetDictionary");
    lib.fn<&inflateSync_>("inflateSync");
    lib.fn<&deflateInit_>("deflateInit_");
    lib.fn<&deflateInit2_>("deflateInit2_");
    lib.fn<&deflate_>("deflate");
    lib.fn<&deflateEnd_>("deflateEnd");
    lib.fn<&deflateReset_>("deflateReset");
    lib.fn<&deflateParams_>("deflateParams");
    lib.fn<&deflateSetDictionary_>("deflateSetDictionary");
    lib.fn<&deflateBound_>("deflateBound");
    lib.fn<&compress_>("compress");
    lib.fn<&compress2_>("compress2");
    lib.fn<&compressBound_>("compressBound");
    lib.fn<&uncompress_>("uncompress");
    lib.fn<&uncompress2_>("uncompress2");
    lib.fn<&crc32_>("crc32");
    lib.fn<&crc32_z_>("crc32_z");
    lib.fn<&adler32_>("adler32");
    lib.fn<&adler32_z_>("adler32_z");
    lib.fn<&crc32_combine_>("crc32_combine");
    lib.fn<&adler32_combine_>("adler32_combine");
    lib.fn<&crc32_combine_>("crc32_combine64");
    lib.fn<&adler32_combine_>("adler32_combine64");
    lib.fn<&deflateCopy_>("deflateCopy");
    lib.fn<&inflateCopy_>("inflateCopy");
    lib.fn<&deflatePrime_>("deflatePrime");
    lib.fn<&inflatePrime_>("inflatePrime");
    lib.fn<&deflatePending_>("deflatePending");
    lib.fn<&deflateTune_>("deflateTune");
    lib.fn<&deflateGetDictionary_>("deflateGetDictionary");
    lib.fn<&inflateGetDictionary_>("inflateGetDictionary");
    lib.fn<&deflateResetKeep_>("deflateResetKeep");
    lib.fn<&inflateResetKeep_>("inflateResetKeep");
    lib.fn<&inflateSyncPoint_>("inflateSyncPoint");
    lib.fn<&inflateUndermine_>("inflateUndermine");
    lib.fn<&inflateValidate_>("inflateValidate");
    lib.fn<&inflateMark_>("inflateMark");
    lib.fn<&inflateCodesUsed_>("inflateCodesUsed");
    lib.fn<&deflateSetHeader_>("deflateSetHeader");
    lib.fn<&inflateGetHeader_>("inflateGetHeader");
    lib.fn<&zlibCompileFlags_>("zlibCompileFlags");
    lib.fn<&get_crc_table_>("get_crc_table");
    // gz* and inflateBack* are guest code (guest/libc: libaxrb_extra.so).
    lib.fn<&zlib_version_>("zlibVersion");
    lib.fn<&z_error_>("zError");
}

}  // namespace axrb::hle
