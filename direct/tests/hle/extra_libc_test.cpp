// The rarely used functions of the system libraries (guest/libc/extra.c, the
// bionic objects beside it, src/hle/libz.cpp and libandroid_more.cpp), as an
// arm64 library the runtime loads and runs. Expectations come from POSIX, C
// and the NDK's reference.

#include <android/choreographer.h>
#include <android/configuration.h>
#include <android/font.h>
#include <android/looper.h>
#include <android/sharedmem.h>
#include <android/system_fonts.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <fnmatch.h>
#include <ftw.h>
#include <getopt.h>
#include <glob.h>
#include <iconv.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <search.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/timerfd.h>
#include <time.h>
#include <uchar.h>
#include <unistd.h>
#include <wchar.h>
#include <zlib.h>

#include <atomic>
#include <string>

// <complex.h> and wcstoimax: libc++'s headers leave the C functions out.
extern "C" {
double _Complex csqrt(double _Complex);
double _Complex cexp(double _Complex);
float _Complex cpowf(float _Complex, float _Complex);
long double _Complex csqrtl(long double _Complex);
double creal(double _Complex);
double cimag(double _Complex);
float crealf(float _Complex);
long double cimagl(long double _Complex);
intmax_t wcstoimax(const wchar_t*, wchar_t**, int);
}

namespace {

int failures = 0;
#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            ++failures;                                                        \
            printf("FAILED line %d: %s\n", __LINE__, #condition);              \
        }                                                                      \
    } while (0)

bool near(double a, double b) { return fabs(a - b) < 1e-9; }

void test_text() {
    regex_t re;
    CHECK(regcomp(&re, "^([a-z]+)-([0-9]+)$", REG_EXTENDED) == 0);
    regmatch_t m[3];
    CHECK(regexec(&re, "level-42", 3, m, 0) == 0);
    CHECK(m[1].rm_so == 0 && m[1].rm_eo == 5 && m[2].rm_so == 6 && m[2].rm_eo == 8);
    CHECK(regexec(&re, "level42", 3, m, 0) == REG_NOMATCH);
    regfree(&re);

    char out[16] = {};
    char in[] = "\xc3\xa9!";  // é!
    char *from = in, *to = out;
    size_t left = 3, room = sizeof out;
    iconv_t cd = iconv_open("UTF-16LE", "UTF-8");
    CHECK(cd != reinterpret_cast<iconv_t>(-1));
    CHECK(iconv(cd, &from, &left, &to, &room) != static_cast<size_t>(-1) && left == 0);
    CHECK(to - out == 4 && !memcmp(out, "\xe9\0!\0", 4));
    iconv_close(cd);

    char32_t wide = 0;
    mbstate_t state = {};
    CHECK(mbrtoc32(&wide, "\xf0\x9f\x98\x80", 4, &state) == 4 && wide == 0x1f600);
    char bytes[MB_LEN_MAX];
    CHECK(c32rtomb(bytes, 0x20ac, &state) == 3 && !memcmp(bytes, "\xe2\x82\xac", 3));

    int number = 0;
    float real = 0;
    char word[16] = {};
    CHECK(swscanf(L"score 17 2.5", L"%15s %d %f", word, &number, &real) == 3);
    CHECK(!strcmp(word, "score") && number == 17 && real == 2.5f);
    CHECK(wcsncasecmp(L"HeLLo", L"hEllO!", 5) == 0);
    CHECK(wcstoimax(L"-123", nullptr, 10) == -123);
    CHECK(wcswidth(L"abc", 3) == 3);
    CHECK(htonl(0x01020304) == 0x04030201 && ntohs(0x0102) == 0x0201);
}

void test_options() {
    char a0[] = "game", a1[] = "-v", a2[] = "--level", a3[] = "7", a4[] = "map";
    char* args[] = {a0, a1, a4, a2, a3, nullptr};
    const option longs[] = {{"level", required_argument, nullptr, 'l'}, {}};
    int verbose = 0, level = 0;
    optind = 1;
    for (int c; (c = getopt_long(5, args, "vl:", longs, nullptr)) != -1;) {
        if (c == 'v') ++verbose;
        if (c == 'l') level = atoi(optarg);
    }
    CHECK(verbose == 1 && level == 7 && optind == 4 && !strcmp(args[optind], "map"));
}

// sendfile into what can only be written to, not just into a file.
unsigned char sent_byte(long at) { return static_cast<unsigned char>(at * 7 + at / 251); }

// The two ends of a pipe (0), a local socket (1) or a TCP connection (2).
void open_ends(int kind, int* to, int* from) {
    int ends[2] = {-1, -1};
    if (kind == 2) {
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof address;
        const int listener = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(bind(listener, reinterpret_cast<sockaddr*>(&address), length) == 0 && listen(listener, 1) == 0);
        CHECK(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        ends[1] = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(connect(ends[1], reinterpret_cast<sockaddr*>(&address), length) == 0);
        ends[0] = accept(listener, nullptr, nullptr);
        close(listener);
    } else {
        CHECK((kind ? socketpair(AF_UNIX, SOCK_STREAM, 0, ends) : pipe(ends)) == 0);
    }
    *to = ends[1];
    *from = ends[0];
}

// How many bytes arrive that are the file's from `at` on; waits 5 s at most.
long arrives(int from, long at, long wanted) {
    static unsigned char bytes[8192];
    long count = 0;
    pollfd ready = {from, POLLIN, 0};
    while (count < wanted && poll(&ready, 1, 5000) == 1) {
        const long got = read(from, bytes, wanted - count < 8192 ? static_cast<size_t>(wanted - count) : sizeof bytes);
        if (got <= 0) break;
        for (long i = 0; i < got; ++i)
            if (bytes[i] != sent_byte(at + count + i)) return -1;
        count += got;
    }
    return count;
}

void test_sendfile() {
    constexpr long kSize = 300000;
    const char* path = "/data/local/tmp/extra-sendfile.bin";
    std::string content;
    for (long i = 0; i < kSize; ++i) content += static_cast<char>(sent_byte(i));
    const int file = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(write(file, content.data(), content.size()) == kSize);
    auto before = signal(SIGPIPE, SIG_IGN);
    for (int kind = 0; kind < 3; ++kind) {
        int to, from;
        open_ends(kind, &to, &from);
        // From the position, from an offset, and at the end.
        lseek(file, 0, SEEK_SET);
        CHECK(sendfile(to, file, nullptr, 100) == 100 && lseek(file, 0, SEEK_CUR) == 100 && arrives(from, 0, 100) == 100);
        off_t offset = kSize - 10;
        CHECK(sendfile(to, file, &offset, 100) == 10 && offset == kSize && lseek(file, 0, SEEK_CUR) == 100);
        CHECK(arrives(from, kSize - 10, 10) == 10);
        CHECK(sendfile(to, file, &offset, 100) == 0 && offset == kSize);

        // More than fits, while somebody reads.
        lseek(file, 0, SEEK_SET);
        std::atomic<long> arrived{0};
        struct Reader { int from; std::atomic<long>* arrived; } reader = {from, &arrived};
        pthread_t thread;
        pthread_create(&thread, nullptr, [](void* p) -> void* {
            *static_cast<Reader*>(p)->arrived = arrives(static_cast<Reader*>(p)->from, 0, kSize);
            return nullptr;
        }, &reader);
        long sent = 0;
        for (ssize_t n; (n = sendfile(to, file, nullptr, kSize)) > 0;) sent += n;
        if (sent < kSize) close(to), to = -1;  // or the reader waits
        pthread_join(thread, nullptr);
        CHECK(sent == kSize && arrived == kSize);
        close(to);
        close(from);

        // Nobody reads: what is not sent stays in the file.
        open_ends(kind, &to, &from);
        CHECK(fcntl(to, F_SETFL, O_NONBLOCK) == 0);
        ssize_t last = 0;
        off_t at = 0;
        long total = 0;
        for (int i = 0; i < 1000 && (last = sendfile(to, file, &at, kSize)) > 0; ++i) {
            total += last;
            CHECK(at == (total - 1) % kSize + 1);
            if (at == kSize) at = 0;
        }
        const off_t stopped = at;
        CHECK(last == -1 && errno == EAGAIN && total > 0);
        CHECK(sendfile(to, file, &at, 10) == -1 && errno == EAGAIN && at == stopped);
        close(to);
        close(from);

        // Nobody is left to read (TCP needs longer to know).
        open_ends(kind, &to, &from);
        close(from);
        at = 0;
        if (kind < 2) CHECK(sendfile(to, file, &at, 10) == -1 && errno == EPIPE && at == 0);
        close(to);
    }

    // A pipe takes what fits and does not wait for the rest.
    int to, from;
    open_ends(0, &to, &from);
    lseek(file, 0, SEEK_SET);
    fcntl(to, F_SETFL, O_NONBLOCK);  // so that a failure cannot hang
    const ssize_t fits = sendfile(to, file, nullptr, kSize);
    CHECK(fits > 0 && fits < kSize && lseek(file, 0, SEEK_CUR) == fits && arrives(from, 0, fits) == fits);
    // What cannot be read at a position, or written to at one.
    CHECK(write(to, "abc", 3) == 3 && sendfile(file, from, nullptr, 3) == -1 && errno == EINVAL);
    fcntl(file, F_SETFL, O_APPEND);
    off_t start = 0;
    CHECK(sendfile(file, file, &start, 3) == -1 && errno == EINVAL && start == 0);
    close(to);
    close(from);
    signal(SIGPIPE, before);
    close(file);
    unlink(path);
}

void test_streams() {
    char* grown = nullptr;
    size_t length = 0;
    FILE* f = open_memstream(&grown, &length);
    CHECK(f);
    for (int i = 0; i < 1000; ++i) fprintf(f, "%d,", i);
    fclose(f);
    CHECK(length == 3890 && grown && strlen(grown) == length && !strncmp(grown, "0,1,2,", 6));
    f = fmemopen(grown, length, "r");
    int a = 0, b = 0, c = -1;
    CHECK(fscanf(f, "%d,%d,%d", &a, &b, &c) == 3 && a == 0 && b == 1 && c == 2);
    CHECK(fseek(f, -4, SEEK_END) == 0 && fgetc(f) == '9');
    fclose(f);
    free(grown);

    char fixed[8];
    f = fmemopen(fixed, sizeof fixed, "w");
    fputs("abc", f);
    fclose(f);
    CHECK(!strcmp(fixed, "abc"));

    f = fopen("/data/local/tmp/extra-wide.txt", "w+");
    CHECK(f);
    CHECK(fputws(L"h\u00e9llo\n", f) >= 0);
    CHECK(fwprintf(f, L"%d %ls\n", 5, L"\u20ac") == 4);
    rewind(f);
    wchar_t line[32];
    CHECK(fgetws(line, 32, f) && !wcscmp(line, L"h\u00e9llo\n"));
    CHECK(fgetwc(f) == L'5' && fgetwc(f) == L' ' && fgetwc(f) == 0x20ac);
    CHECK(ungetwc(0x20ac, f) == 0x20ac && fgetwc(f) == 0x20ac);
    fclose(f);
    unlink("/data/local/tmp/extra-wide.txt");
}

int visited = 0;
int visit(const char*, const struct stat*, int, struct FTW*) { return ++visited, 0; }
void test_files() {
    mkdir("/data/local/tmp/extra", 0700);
    for (const char* name : {"b.txt", "a.txt", "c.bin"}) {
        char path[64];
        snprintf(path, sizeof path, "/data/local/tmp/extra/%s", name);
        close(open(path, O_CREAT | O_WRONLY, 0600));
    }
    dirent** entries = nullptr;
    const int n = scandir("/data/local/tmp/extra", &entries, [](const dirent* e) { return e->d_name[0] != '.' ? 1 : 0; }, alphasort);
    CHECK(n == 3 && !strcmp(entries[0]->d_name, "a.txt") && !strcmp(entries[2]->d_name, "c.bin"));
    for (int i = 0; i < n; ++i) free(entries[i]);
    free(entries);
    glob_t found;
    CHECK(glob("/data/local/tmp/extra/*.txt", 0, nullptr, &found) == 0 && found.gl_pathc == 2);
    globfree(&found);
    CHECK(nftw("/data/local/tmp/extra", visit, 8, FTW_PHYS) == 0 && visited == 4);
    for (const char* name : {"a.txt", "b.txt", "c.bin"}) unlink((std::string("/data/local/tmp/extra/") + name).c_str());
    rmdir("/data/local/tmp/extra");

    const int fd = ASharedMemory_create("shared", 8192);
    CHECK(fd >= 0 && ASharedMemory_getSize(fd) == 8192);
    auto* p = static_cast<char*>(mmap(nullptr, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    CHECK(p != MAP_FAILED);
    if (p != MAP_FAILED) {
        p[8191] = 1;
        munmap(p, 8192);
    }
    close(fd);

    ASystemFontIterator* fonts = ASystemFontIterator_open();
    AFont* font = fonts ? ASystemFontIterator_next(fonts) : nullptr;
    CHECK(font);
    if (font) {
        unsigned char head[4] = {};
        FILE* f = fopen(AFont_getFontFilePath(font), "rb");
        CHECK(f && fread(head, 1, 4, f) == 4 && head[1] == 1);  // TrueType: 00 01 00 00
        if (f) fclose(f);
        AFont_close(font);
    }
    ASystemFontIterator_close(fonts);
    FILE* f = fopen("/system/etc/fonts.xml", "r");
    char line[64] = {};
    CHECK(f && fgets(line, sizeof line, f) && !strncmp(line, "<?xml", 5));
    if (f) fclose(f);
}

int compare(const void* a, const void* b) { return *static_cast<const int*>(a) - *static_cast<const int*>(b); }
void test_search() {
    static int keys[] = {5, 1, 9};
    void* root = nullptr;
    for (int& k : keys) CHECK(tsearch(&k, &root, compare));
    int wanted = 9;
    void* node = tfind(&wanted, &root, compare);
    CHECK(node && **static_cast<int**>(node) == 9);
    for (int& k : keys) tdelete(&k, &root, compare);
    CHECK(!root);
    size_t count = 3;
    CHECK(lfind(&wanted, keys, &count, sizeof(int), compare) == &keys[2]);
}

void test_math() {
    // Through volatile, so the compiler cannot answer.
    volatile double re = 3, im = -4;
    const double _Complex z = __builtin_complex(+re, +im);
    const double _Complex root = csqrt(z);
    CHECK(near(creal(root), 2) && near(cimag(root), -1));
    const double _Complex turn = cexp(__builtin_complex(0.0, M_PI * re / 3));
    CHECK(near(creal(turn), -1) && near(cimag(turn), 0));
    const float _Complex power = cpowf(__builtin_complex(0.0f, 1.0f), __builtin_complex(2.0f, 0.0f));
    CHECK(fabsf(crealf(power) + 1) < 1e-6f);
    const long double _Complex wide = csqrtl(__builtin_complex(-1.0L, 0.0L));
    CHECK(fabsl(cimagl(wide) - 1) < 1e-15L);
    (void)lgamma(-0.5 * re / 3);
    CHECK(signgam == -1);
    (void)lgamma(re);
    CHECK(signgam == 1);
    auto classify = reinterpret_cast<int (*)(double)>(dlsym(RTLD_DEFAULT, "__fpclassifyd"));
    CHECK(classify && classify(0.0) == FP_ZERO && classify(INFINITY) == FP_INFINITE);
    auto scale = reinterpret_cast<double (*)(double, int)>(dlsym(RTLD_DEFAULT, "ldexp"));
    CHECK(scale && scale(0.75, 4) == 12);
}

std::atomic<int> ticks{0};
void test_time() {
    sigevent event = {};
    event.sigev_notify = SIGEV_THREAD;
    event.sigev_value.sival_int = 3;
    event.sigev_notify_function = [](sigval v) { ticks += v.sival_int; };
    timer_t timer;
    CHECK(timer_create(CLOCK_MONOTONIC, &event, &timer) == 0);
    itimerspec spec = {};
    spec.it_value.tv_nsec = 5000000;
    spec.it_interval.tv_nsec = 5000000;
    CHECK(timer_settime(timer, 0, &spec, nullptr) == 0);
    for (int i = 0; i < 400 && ticks < 9; ++i) usleep(5000);
    CHECK(ticks >= 9);
    itimerspec left = {};
    CHECK(timer_gettime(timer, &left) == 0 && left.it_interval.tv_nsec == 5000000);
    CHECK(timer_delete(timer) == 0);
    CHECK(get_nprocs() >= 1 && get_nprocs_conf() >= get_nprocs() && get_phys_pages() > 0);
}

void test_zlib() {
    gzFile g = gzopen("/data/local/tmp/extra.gz", "wb9");
    CHECK(g);
    for (int i = 0; i < 5000; ++i) gzprintf(g, "line %d\n", i);
    CHECK(gzclose(g) == Z_OK);
    g = gzopen("/data/local/tmp/extra.gz", "rb");
    char line[32];
    int lines = 0, last = -1;
    while (gzgets(g, line, sizeof line)) {
        ++lines;
        last = atoi(line + 5);
    }
    CHECK(lines == 5000 && last == 4999 && gzeof(g));
    CHECK(gzseek(g, 7, SEEK_SET) == 7 && gzgetc(g) == 'l');
    gzclose(g);

    // A gzip header written and read, and a stream copied halfway.
    unsigned char packed[4096], text[2000], unpacked[2000] = {}, again[2000] = {};
    for (size_t i = 0; i < sizeof text; ++i) text[i] = static_cast<unsigned char>(i * i >> 5);
    z_stream d = {};
    CHECK(deflateInit2(&d, 6, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    gz_header header = {};
    char name[] = "save.dat";
    header.name = reinterpret_cast<Bytef*>(name);
    header.time = 1234567890;
    CHECK(deflateSetHeader(&d, &header) == Z_OK);
    d.next_in = text;
    d.avail_in = sizeof text;
    d.next_out = packed;
    d.avail_out = sizeof packed;
    CHECK(deflate(&d, Z_FINISH) == Z_STREAM_END);
    const size_t size = d.total_out;
    deflateEnd(&d);
    z_stream i = {};
    CHECK(inflateInit2(&i, 31) == Z_OK);
    gz_header read = {};
    char read_name[32] = {};
    read.name = reinterpret_cast<Bytef*>(read_name);
    read.name_max = sizeof read_name;
    CHECK(inflateGetHeader(&i, &read) == Z_OK);
    i.next_in = packed;
    i.avail_in = static_cast<uInt>(size);
    i.next_out = unpacked;
    i.avail_out = 1000;
    CHECK(inflate(&i, Z_SYNC_FLUSH) == Z_OK && read.done == 1 && !strcmp(read_name, name) && read.time == 1234567890);
    z_stream copy = {};
    CHECK(inflateCopy(&copy, &i) == Z_OK);
    i.avail_out = 1000;
    CHECK(inflate(&i, Z_FINISH) == Z_STREAM_END && !memcmp(unpacked, text, sizeof text));
    copy.next_out = again + 1000;
    copy.avail_out = 1000;
    CHECK(inflate(&copy, Z_FINISH) == Z_STREAM_END && !memcmp(again + 1000, text + 1000, 1000));
    inflateEnd(&i);
    inflateEnd(&copy);
    CHECK(get_crc_table()[1] == 0x77073096);
    unlink("/data/local/tmp/extra.gz");
}

void test_configuration() {
    AConfiguration *a = AConfiguration_new(), *b = AConfiguration_new();
    AConfiguration_setDensity(b, AConfiguration_getDensity(a) + 40);
    AConfiguration_setLanguage(b, "de");
    CHECK(AConfiguration_diff(a, b) == (ACONFIGURATION_DENSITY | ACONFIGURATION_LOCALE));
    char language[2];
    AConfiguration_getLanguage(b, language);
    CHECK(!memcmp(language, "de", 2) && AConfiguration_match(a, a) && !AConfiguration_match(b, a));
    AConfiguration_delete(a);
    AConfiguration_delete(b);
}

// A descriptor another thread adds while epoll_wait sleeps counts at once.
// Unity 6 adds its choreographer's pipe so and waits for the answer.
void test_epoll_grows() {
    struct State {
        int epoll = epoll_create1(0);
        int result = -1;
        epoll_event event = {};
    } state;
    int early[2], late[2];
    CHECK(!pipe(early) && !pipe(late));
    epoll_event interest = {};
    interest.events = EPOLLIN;
    interest.data.u64 = 1;
    CHECK(!epoll_ctl(state.epoll, EPOLL_CTL_ADD, early[0], &interest));
    pthread_t thread;
    pthread_create(&thread, nullptr, [](void* p) -> void* {
        auto* s = static_cast<State*>(p);
        s->result = epoll_wait(s->epoll, &s->event, 1, 5000);
        return nullptr;
    }, &state);
    usleep(200000);  // asleep by now
    interest.data.u64 = 2;
    CHECK(!epoll_ctl(state.epoll, EPOLL_CTL_ADD, late[0], &interest));
    usleep(50000);  // and again
    CHECK(write(late[1], "x", 1) == 1);
    timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    pthread_join(thread, nullptr);
    clock_gettime(CLOCK_MONOTONIC, &to);
    CHECK(state.result == 1 && state.event.data.u64 == 2);
    CHECK(to.tv_sec - from.tv_sec <= 2);  // woken, not timed out
    for (int fd : {early[0], early[1], late[0], late[1], state.epoll}) close(fd);
}

// A timer ends a wait without a timeout of its own, and nothing else does.
void test_timer_wakes() {
    const int timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK), epoll = epoll_create1(0);
    const itimerspec soon = {{0, 0}, {0, 50000000}};
    uint64_t count = 0;
    epoll_event interest = {}, event = {};
    interest.events = EPOLLIN;
    interest.data.u64 = 7;
    CHECK(!epoll_ctl(epoll, EPOLL_CTL_ADD, timer, &interest));
    CHECK(!timerfd_settime(timer, 0, &soon, nullptr) && epoll_wait(epoll, &event, 1, -1) == 1 && event.data.u64 == 7);
    CHECK(read(timer, &count, 8) == 8 && count == 1);
    pollfd waits[2] = {{timer, POLLIN, 0}, {epoll, POLLIN, 0}};
    CHECK(!timerfd_settime(timer, 0, &soon, nullptr) && poll(waits, 1, -1) == 1 && read(timer, &count, 8) == 8);
    CHECK(!timerfd_settime(timer, 0, &soon, nullptr) && poll(waits + 1, 1, -1) == 1 && read(timer, &count, 8) == 8);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(timer, &set);
    CHECK(!timerfd_settime(timer, 0, &soon, nullptr) && select(timer + 1, &set, nullptr, nullptr, nullptr) == 1 && read(timer, &count, 8) == 8);
    close(epoll);
    close(timer);

    // The same as a looper's frame callback.
    pthread_t thread;
    int frames = 0;
    pthread_create(&thread, nullptr, [](void* p) -> void* {
        ALooper_prepare(0);
        AChoreographer_postFrameCallback64(AChoreographer_getInstance(), [](int64_t, void* data) { ++*static_cast<int*>(data); }, p);
        ALooper_pollOnce(-1, nullptr, nullptr, nullptr);
        return nullptr;
    }, &frames);
    pthread_join(thread, nullptr);
    CHECK(frames == 1);
}

}  // namespace

// A function of the app's own that bionic has too: the app's must be called.
extern "C" __attribute__((visibility("default"))) int own_warnings = 0;
extern "C" __attribute__((visibility("default"), noinline)) void warnx(const char*, ...) { ++own_warnings; }

extern "C" __attribute__((visibility("default"))) int axrb_extra_libc_test() {
    test_text();
    test_options();
    test_sendfile();
    test_streams();
    test_files();
    test_search();
    test_math();
    test_time();
    test_zlib();
    test_configuration();
    test_epoll_grows();
    test_timer_wakes();
    warnx("own");
    CHECK(own_warnings == 1);
    CHECK(getprogname() && *getprogname());
    printf("extra libc test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
