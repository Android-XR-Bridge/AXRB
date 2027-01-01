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
#include <malloc.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <search.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/timerfd.h>
#include <sys/vfs.h>
#include <time.h>
#include <uchar.h>
#include <unistd.h>
#include <wchar.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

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

// One descriptor used by several threads, and files that grow or are gone.
void test_descriptors() {
    const char* path = "/data/local/tmp/extra-shared.bin";
    constexpr int kBlocks = 1500, kInts = 1024;  // 4 KB blocks, full of their number
    const auto block = [](int number) { return std::vector<int>(kInts, number); };
    const auto whole = [](const std::vector<int>& b, int number) { return b.front() == number && b.back() == number; };
    for (const bool gone : {false, true}) {
        int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
        CHECK(fd >= 0);
        for (int i = 0; i < kBlocks; ++i) CHECK(write(fd, block(i).data(), 4096) == 4096);
        if (gone) CHECK(unlink(path) == 0 && access(path, F_OK) != 0);
        CHECK(lseek(fd, 0, SEEK_SET) == 0);
        // read() hands every block to one of the threads, whatever the others do.
        std::vector<std::atomic<int>> seen(kBlocks);
        std::vector<std::thread> threads;
        const int again = dup(fd);
        for (int t = 0; t < 3; ++t)
            threads.emplace_back([&, t] {
                std::vector<int> b(kInts);
                while (read(t ? fd : again, b.data(), 4096) == 4096) {
                    CHECK(b[0] >= 0 && b[0] < kBlocks && whole(b, b[0]));
                    if (b[0] >= 0 && b[0] < kBlocks) ++seen[b[0]];
                }
            });
        for (int t = 0; t < 2; ++t)
            threads.emplace_back([&, t] {
                std::vector<int> b(kInts);
                for (int i = 0; i < kBlocks; ++i) {
                    const int number = t ? i : i * 787 % kBlocks;
                    CHECK(pread(fd, b.data(), 4096, off_t(number) * 4096) == 4096 && whole(b, number));
                }
            });
        threads.emplace_back([&] {  // the same content again, and the size never changes
            struct stat st;
            for (int i = 0; i < kBlocks; i += 3) {
                CHECK(pwrite(fd, block(i).data(), 4096, off_t(i) * 4096) == 4096);
                CHECK(fstat(fd, &st) == 0 && st.st_size == off_t(kBlocks) * 4096);
                const off_t at = lseek(fd, 0, SEEK_CUR);
                CHECK(at >= 0 && at <= st.st_size && at % 4096 == 0);
            }
        });
        for (std::thread& t : threads) t.join();
        for (const std::atomic<int>& count : seen) CHECK(count == 1);
        CHECK(lseek(again, 0, SEEK_CUR) == off_t(kBlocks) * 4096 && lseek(fd, -4096, SEEK_END) == off_t(kBlocks - 1) * 4096);
        std::vector<int> last(kInts);
        CHECK(read(again, last.data(), 4096) == 4096 && whole(last, kBlocks - 1) && read(fd, last.data(), 4096) == 0);
        close(again);
        close(fd);
    }

    // Appended to by two threads while a third reads what is there so far.
    unlink(path);
    const int out = open(path, O_CREAT | O_WRONLY | O_APPEND, 0600), in = open(path, O_RDONLY);
    CHECK(out >= 0 && in >= 0);
    std::vector<std::thread> writers;
    for (int t = 0; t < 2; ++t)
        writers.emplace_back([&, t] {
            char line[16];
            for (int i = t; i < 2000; i += 2) {
                snprintf(line, sizeof line, "%07d\n", i);
                CHECK(write(out, line, 8) == 8);
            }
        });
    std::vector<int> found(2000);
    size_t have = 0;
    char lines[104];
    while (have < 2000 * 8) {
        const ssize_t n = read(in, lines + have % 8, sizeof lines - 8);
        CHECK(n >= 0);
        if (n < 0) break;
        const size_t end = have % 8 + static_cast<size_t>(n);
        for (size_t at = 0; at + 8 <= end; at += 8) {
            const int number = atoi(std::string(lines + at, 7).c_str());
            CHECK(lines[at + 7] == '\n' && number >= 0 && number < 2000);
            if (number >= 0 && number < 2000) ++found[number];
        }
        memmove(lines, lines + end / 8 * 8, end % 8);
        have += static_cast<size_t>(n);
        if (!n) usleep(200);
    }
    for (std::thread& t : writers) t.join();
    for (int count : found) CHECK(count == 1);
    CHECK(read(in, lines, sizeof lines) == 0);
    close(in);
    close(out);
    unlink(path);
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
    // Android's init makes this one; Environment.getDownloadCacheDirectory() names it.
    struct stat cache = {};
    CHECK(!stat("/data/cache", &cache) && S_ISDIR(cache.st_mode));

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

// printf with numbered arguments, through each way its functions take them. The
// arguments after the registers are on the stack, where their order counts.
#define NUMBERED "%2$s %1$d %12$s %11$.1f %2$s %10$lx %3$*13$d|"
#define ARGUMENTS -1, "two", 3, 4, 5, 6, 7L, 8, 9, 0x100000000al, 11.5, "twelve", 4
const std::string kNumbered = "two -1 twelve 11.5 two 100000000a    3|";
template <class F>
std::string with_list(F print, const char* format, ...) {
    char text[128] = {};
    va_list list;
    va_start(list, format);
    print(text, format, list);
    va_end(list);
    return text;
}
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-extra-args"  // the ones left out
void test_numbered_arguments() {
    char text[128];
    wchar_t wide[128];
    char* made = nullptr;
    CHECK(snprintf(text, sizeof text, NUMBERED, ARGUMENTS) == static_cast<int>(kNumbered.size()) && text == kNumbered);
    CHECK(sprintf(text, NUMBERED, ARGUMENTS) > 0 && text == kNumbered);
    CHECK(__builtin___snprintf_chk(text, sizeof text, 0, sizeof text, NUMBERED, ARGUMENTS) > 0 && text == kNumbered);
    CHECK(asprintf(&made, NUMBERED, ARGUMENTS) > 0 && made == kNumbered);
    free(made);
    CHECK(with_list([](char* out, const char* f, va_list l) { return vsnprintf(out, 128, f, l); }, NUMBERED, ARGUMENTS) == kNumbered);
    CHECK(swprintf(wide, 128, L"%3$d %1$ls %2$.2f", L"one", 2.25, 3) == 10 && !wcscmp(wide, L"3 one 2.25"));
    CHECK(swprintf(wide, 128, L"" NUMBERED, ARGUMENTS) == static_cast<int>(kNumbered.size()));
    FILE* f = tmpfile();
    CHECK(f && fprintf(f, NUMBERED "\n", ARGUMENTS) > 0 && dprintf(fileno(f), "%2$s", 1, "") == 0);
    rewind(f);
    CHECK(fgets(text, sizeof text, f) && text == kNumbered + "\n");
    fclose(f);
}
#pragma clang diagnostic pop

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

void test_patterns() {
    const auto matches = [](const char* pattern, const char* text, int flags = 0) { return fnmatch(pattern, text, flags) == 0; };
    CHECK(matches("*.t[xy]t", "a.txt") && !matches("*.t[!xy]t", "a.txt") && matches("a?c*", "abc") && !matches("a?c", "a"));
    CHECK(matches("[a-c-]x", "-x") && matches("[[:digit:]]*", "7a") && !matches("[[:digit:]]*", "a7") && matches("[a", "[a") && matches("[\\]]", "]"));
    CHECK(matches("\\*", "*") && !matches("\\*", "a") && matches("\\*", "\\a", FNM_NOESCAPE));
    CHECK(matches("*", "a/b") && !matches("*", "a/b", FNM_PATHNAME) && matches("*/?", "a/b", FNM_PATHNAME));
    CHECK(matches("*", ".a") && !matches("*", ".a", FNM_PERIOD) && !matches("a/*", "a/.b", FNM_PATHNAME | FNM_PERIOD));
    CHECK(!matches("a", "a/b") && matches("a", "a/b", FNM_LEADING_DIR) && !matches("a*", "ABC") && matches("a*", "ABC", FNM_CASEFOLD));
    // Trying every place for every star would take longer than the test may.
    const std::string text(4000, 'a');
    CHECK(!matches("a*a*a*a*a*a*a*a*a*a*b", text.c_str()) && matches("a*a*a*a*a*a*a*a*a*a*a", text.c_str()));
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

// Free space is that of a path or a descriptor that is there.
void test_free_space() {
    const std::string folder = "/data/local/tmp/space";
    mkdir(folder.c_str(), 0700);
    const std::string file = folder + "/file", link = folder + "/link", dangling = folder + "/dangling";
    close(open(file.c_str(), O_CREAT | O_WRONLY, 0600));
    const bool links = !symlink(file.c_str(), link.c_str());  // the runtime has none
    if (links) CHECK(!symlink((folder + "/none").c_str(), dangling.c_str()));
    // 0 or errno, the same from both functions and from the system call.
    auto ask = [](const char* path) {
        struct statfs a = {}, c = {};
        struct statvfs b = {};
        errno = 0;
        const int first = statfs(path, &a) ? errno : 0;
        errno = 0;
        const int second = statvfs(path, &b) ? errno : 0;
        errno = 0;
        const int third = syscall(__NR_statfs, path, &c) ? errno : 0;
        CHECK(first == second && first == third && a.f_blocks == c.f_blocks);
        CHECK(first || (a.f_bsize > 0 && b.f_frsize > 0 && a.f_blocks == b.f_blocks));
        return first;
    };
    for (const std::string& path : {folder, folder + "/", file, links ? link : file, std::string("/data"), std::string("/"), std::string("/proc")})
        CHECK(!ask(path.c_str()));
    for (const std::string& path : {folder + "/none", folder + "/none/none", dangling, std::string("/none"), std::string("none"), std::string()})
        CHECK(ask(path.c_str()) == ENOENT);
    CHECK(ask(nullptr) == EFAULT);
    for (const char* path : {"/system/bin", "/vendor", "/mnt"}) CHECK(!ask(path));  // also where the runtime has no such folder

    auto ask_open = [](int fd) {
        struct statfs a = {}, c = {};
        struct statvfs b = {};
        errno = 0;
        const int first = fstatfs(fd, &a) ? errno : 0;
        errno = 0;
        const int second = fstatvfs(fd, &b) ? errno : 0;
        errno = 0;
        const int third = syscall(__NR_fstatfs, fd, &c) ? errno : 0;
        CHECK(first == second && first == third && a.f_blocks == c.f_blocks);
        return first;
    };
    const int open_file = open(file.c_str(), O_RDONLY), open_folder = open(folder.c_str(), O_RDONLY | O_DIRECTORY);
    int ends[2];
    CHECK(!pipe(ends) && !ask_open(ends[0]) && !ask_open(open_file) && !ask_open(open_folder));
    for (int fd : {ends[0], ends[1], open_file, open_folder}) close(fd);
    CHECK(ask_open(open_file) == EBADF && ask_open(-1) == EBADF);
    for (const std::string& path : {file, link, dangling}) unlink(path.c_str());
    rmdir(folder.c_str());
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
    event.sigev_notify_function = nullptr;
    errno = 0;
    CHECK(timer_create(CLOCK_MONOTONIC, &event, &timer) == -1 && errno == EINVAL);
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

// /proc/self/status keeps the blank before the number, where Unreal Engine's
// GameActivity cuts the line, and tells of no more than the device has. With
// `large` the process has more than that in use. This takes 10 GB of the
// computer's memory, so only axrb_resident_size_test does it, run by hand.
void test_resident_size(bool large) {
    constexpr size_t kSize = 64 << 20;
    const int file = memfd_create("resident", MFD_CLOEXEC);
    CHECK(file >= 0 && ftruncate(file, kSize) == 0);
    static char* views[164];  // 10.25 GB
    const int count = large ? 164 : 1;
    long sum = 0;
    for (int k = 0; k < count; ++k) {
        char* view = views[k] = static_cast<char*>(mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
        CHECK(view != MAP_FAILED);
        for (size_t i = 0; view != MAP_FAILED && i < kSize; i += 4096) sum += view[i];
    }
    CHECK(sum == 0);
    struct sysinfo info {};
    CHECK(sysinfo(&info) == 0);
    int found = 0;
    char line[256];
    FILE* f = fopen("/proc/self/status", "re");
    CHECK(f);
    while (f && fgets(line, sizeof line, f)) {
        if (strncmp(line, "VmHWM:", 6) && strncmp(line, "VmRSS:", 6) && strncmp(line, "RssAnon:", 8)) continue;
        ++found;
        char* unit = strrchr(line, ' ');
        CHECK(unit && !strcmp(unit, " kB\n"));
        if (unit) *unit = 0;
        const char* number = strrchr(line, ' ');
        CHECK(number && atoll(number) > (large ? 1 << 20 : 0) && atoll(number) * 1024 <= static_cast<long long>(info.totalram));
    }
    CHECK(found == 3);
    if (f) fclose(f);
    for (int k = 0; k < count; ++k) munmap(views[k], kSize);
    close(file);
}

void test_mincore() {
    const size_t page = static_cast<size_t>(getpagesize());
    auto* p = static_cast<char*>(mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(p != MAP_FAILED);
    p[page] = 1;
    unsigned char present[3] = {7, 0, 7};
    CHECK(mincore(p, 2 * page, present) == 0 && (present[1] & 1) && present[2] == 7);
    present[0] = 7;
    CHECK(mincore(p + page + 8, page - 8, present) == -1 && errno == EINVAL && present[0] == 7);
    munmap(p, 2 * page);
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
// Streams with "a". Android's own libc gives the same answers.
void test_appending() {
    const char* path = "/data/local/tmp/extra-append.txt";
    const auto digits = [&] {
        FILE* f = fopen(path, "w");
        fputs("0123456789", f);
        fclose(f);
    };
    const auto text = [&] {
        char all[64];
        FILE* f = fopen(path, "r");
        const size_t n = fread(all, 1, sizeof all, f);
        fclose(f);
        return std::string(all, n);
    };
    char two[3] = {};

    // fdopen makes the descriptor append, and leaves its position alone.
    for (const char* mode : {"a", "a+"}) {
        digits();
        const int fd = open(path, O_RDWR);
        FILE* f = fdopen(fd, mode);
        CHECK(f && ftell(f) == 0 && (fcntl(fd, F_GETFL) & O_APPEND));
        if (mode[1]) CHECK(fread(two, 1, 2, f) == 2 && !strcmp(two, "01") && ftell(f) == 2 && !fseek(f, 0, SEEK_CUR));
        fputs("ab", f);
        CHECK(ftell(f) == 12);
        rewind(f);
        fputc('c', f);
        CHECK(fclose(f) == 0 && text() == "0123456789abc");
    }
    // Two of them, and one without a buffer.
    digits();
    FILE *f = fdopen(open(path, O_WRONLY), "a"), *g = fopen(path, "a");
    setvbuf(g, nullptr, _IONBF, 0);
    fputs("f1", f);
    fputs("g1", g);
    CHECK(ftell(f) == 14 && ftell(g) == 12);
    fputs("g2", g);
    fputs("f2", f);
    fclose(f);
    fclose(g);
    CHECK(text() == "0123456789g1f1g2f2");
    // An open descriptor or none at all.
    CHECK(!fdopen(-1, "a") && errno == EBADF && !fdopen(-1, "r") && errno == EBADF);
    // The mode has to fit the descriptor, which stays open and as it is if it does not.
    for (const int access : {O_RDONLY, O_WRONLY, O_RDWR}) {
        for (const char* mode : {"r", "w", "a", "r+", "w+", "a+", "re", "wb"}) {
            const int fd = open(path, access);
            const bool fits = access == O_RDWR || (!strchr(mode, '+') && (mode[0] == 'r') == (access == O_RDONLY));
            errno = 0;
            FILE* opened = fdopen(fd, mode);
            CHECK(fits ? opened != nullptr : !opened && errno == EINVAL);
            CHECK(!opened || (fgetc(opened) == '0') == (mode[0] == 'r' || (access == O_RDWR && strchr(mode, '+'))));
            CHECK(opened ? !fclose(opened) : (fcntl(fd, F_GETFL) & (O_ACCMODE | O_APPEND)) == access && !close(fd));
        }
    }
    for (const char* mode : {"r", "w", "a", "r+"}) {
        f = fdopen(dup(1), mode);
        CHECK(f && !fclose(f));
    }

    // fopen starts at the end, for reading too.
    digits();
    f = fopen(path, "a+");
    CHECK(ftell(f) == 10 && fgetc(f) == EOF && !fseek(f, 3, SEEK_SET) && fgetc(f) == '3');
    fseek(f, 0, SEEK_CUR);
    fputs("ab", f);
    CHECK(ftell(f) == 12);
    // freopen as well. Without a path it opens the same file again.
    for (const char* again : {path, static_cast<const char*>(nullptr)}) {
        f = freopen(again, "r+", f);
        CHECK(f && fread(two, 1, 2, f) == 2 && !strcmp(two, "01"));
        f = freopen(again, "a", f);
        const long end = ftell(f);
        fputc('c', f);
        CHECK(end >= 12 && ftell(f) == end + 1);
    }
    CHECK(text() == "0123456789abcc");
    f = freopen(nullptr, "w", f);
    fputs("new", f);
    fclose(f);
    CHECK(text() == "new");
    // What cannot be opened again goes on.
    int ends[2];
    pipe(ends);
    f = fdopen(ends[1], "a");
    CHECK(f && fputs("ab", f) >= 0 && fflush(f) == 0 && read(ends[0], two, 2) == 2 && !strcmp(two, "ab"));
    fclose(f);
    close(ends[0]);
    CHECK(freopen(nullptr, "w", stdout) == stdout);
    unlink(path);
}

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

// Every byte of a stream has a value of its own place.
uint8_t pipe_byte(size_t at) { return static_cast<uint8_t>(at * 167 + (at >> 8) * 13 + (at >> 16)); }

// Pieces of all sizes through pipes and socket pairs, while the writer waits
// for room and the reader for bytes.
void test_pipes() {
    struct Stream {
        int fd;
        size_t total;
        uint32_t random;
        bool ok = true;
        size_t piece() {
            random ^= random << 13, random ^= random >> 17, random ^= random << 5;
            return 1 + (random >> 8) % (size_t{1} << (random >> 4) % 18);
        }
    };
    const auto write_all = [](void* p) -> void* {
        auto& s = *static_cast<Stream*>(p);
        std::vector<uint8_t> data(1 << 17);
        for (size_t at = 0; at < s.total && s.ok;) {
            const size_t n = std::min(s.piece(), s.total - at);
            for (size_t i = 0; i < n; ++i) data[i] = pipe_byte(at + i);
            s.ok = write(s.fd, data.data(), n) == static_cast<ssize_t>(n);  // waits until all of it is in
            at += n;
        }
        return nullptr;
    };
    const auto read_all = [](void* p) -> void* {
        auto& s = *static_cast<Stream*>(p);
        std::vector<uint8_t> data(1 << 17);
        for (size_t at = 0; at < s.total && s.ok;) {
            int waiting = -1;
            s.ok = !ioctl(s.fd, FIONREAD, &waiting) && waiting >= 0 && waiting <= 65536;
            const size_t n = s.piece();
            const ssize_t got = read(s.fd, data.data(), n);
            s.ok = s.ok && got > 0 && got <= static_cast<ssize_t>(n) && got >= std::min<ssize_t>(waiting, n);
            for (ssize_t i = 0; s.ok && i < got; ++i) s.ok = data[i] == pipe_byte(at + i);
            at += got;
        }
        return nullptr;
    };
    int fds[4][2];
    CHECK(!pipe(fds[0]) && !pipe(fds[1]) && !socketpair(AF_UNIX, SOCK_STREAM, 0, fds[2]));
    fds[3][0] = fds[2][1], fds[3][1] = fds[2][0];  // the other way
    std::vector<Stream> streams;
    for (uint32_t i = 0; i < 4; ++i) {
        streams.push_back({fds[i][1], 3000000, 2 * i + 1});
        streams.push_back({fds[i][0], 3000000, 2 * i + 2});
    }
    pthread_t threads[8];
    for (int i = 0; i < 8; ++i) pthread_create(&threads[i], nullptr, i % 2 ? +read_all : +write_all, &streams[i]);
    for (int i = 0; i < 8; ++i) {
        pthread_join(threads[i], nullptr);
        CHECK(streams[i].ok);
    }

    // A full one, one with bytes whose writer has gone, and one nobody reads.
    const int to = fds[0][1], from = fds[0][0];
    std::vector<uint8_t> data(100000);
    for (size_t i = 0; i < data.size(); ++i) data[i] = pipe_byte(i);
    fcntl(to, F_SETFL, O_NONBLOCK);
    CHECK(write(to, data.data(), 70) == 70 && read(from, data.data(), 60) == 60);
    CHECK(write(to, data.data() + 70, 99930) == 65526);
    errno = 0;
    CHECK(write(to, "x", 1) == -1 && errno == EAGAIN);
    pollfd ready[2] = {{to, POLLOUT, 0}, {from, POLLIN, 0}};
    CHECK(poll(ready, 2, 0) == 1 && !ready[0].revents && ready[1].revents == POLLIN);
    errno = 0;
    CHECK(read(from, reinterpret_cast<void*>(8), 100) == -1 && errno == EFAULT);  // takes nothing out
    close(to);
    std::vector<uint8_t> got(100000);
    CHECK(read(from, got.data(), 1) == 1 && read(from, got.data() + 1, 100000) == 65535);
    CHECK(!memcmp(got.data(), data.data() + 60, 65536) && read(from, got.data(), 1) == 0);
    signal(SIGPIPE, SIG_IGN);
    close(fds[1][0]);
    errno = 0;
    CHECK(write(fds[1][1], "x", 1) == -1 && errno == EPIPE);
    signal(SIGPIPE, SIG_DFL);
    for (int fd : {from, fds[1][1], fds[2][0], fds[2][1]}) close(fd);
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

// Android's hosts file has 127.0.0.1 alone for "localhost": a client that takes
// the first address must reach a server there.
void test_localhost() {
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at = {};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof at;
    CHECK(!bind(server, reinterpret_cast<sockaddr*>(&at), sizeof at) && !listen(server, 4) &&
          !getsockname(server, reinterpret_cast<sockaddr*>(&at), &length));
    for (const char* name : {"localhost", "LocalHost"}) {
        addrinfo hints = {}, *list = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        char port[8];
        snprintf(port, sizeof port, "%d", ntohs(at.sin_port));
        CHECK(getaddrinfo(name, port, &hints, &list) == 0);
        if (!list) continue;
        const auto* first = reinterpret_cast<const sockaddr_in*>(list->ai_addr);
        CHECK(list->ai_family == AF_INET && first->sin_addr.s_addr == htonl(INADDR_LOOPBACK) && first->sin_port == at.sin_port);
        const int client = socket(list->ai_family, list->ai_socktype, list->ai_protocol);
        CHECK(!connect(client, list->ai_addr, list->ai_addrlen));
        close(client);
        freeaddrinfo(list);
    }
    // Refused, twice, where nobody listens; then the same socket gets through.
    const int silent = socket(AF_INET, SOCK_STREAM, 0), again = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in nobody = at;
    nobody.sin_port = 0;
    length = sizeof nobody;
    CHECK(!bind(silent, reinterpret_cast<sockaddr*>(&nobody), sizeof nobody) && !getsockname(silent, reinterpret_cast<sockaddr*>(&nobody), &length));
    for (int i = 0; i < 2; ++i) CHECK(connect(again, reinterpret_cast<sockaddr*>(&nobody), sizeof nobody) == -1 && errno == ECONNREFUSED);
    CHECK(!connect(again, reinterpret_cast<sockaddr*>(&at), sizeof at));
    close(again);
    close(silent);
    // More clients than its queue holds: they wait until it has time for them.
    CHECK(!listen(server, 1));
    pollfd clients[8];
    for (pollfd& p : clients) {
        p = {socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), POLLOUT, 0};
        CHECK(connect(p.fd, reinterpret_cast<sockaddr*>(&at), sizeof at) == -1 && errno == EINPROGRESS);
    }
    int accepted[8], count = 0;
    usleep(50000);
    fcntl(server, F_SETFL, O_NONBLOCK);
    for (pollfd& p : clients) {
        int error = -1;
        length = sizeof error;
        CHECK(!getsockopt(p.fd, SOL_SOCKET, SO_ERROR, &error, &length) && error == 0);
    }
    for (pollfd& p : clients) {
        for (int i = 0; i < 1000 && poll(&p, 1, 10) == 0; ++i) {
            const int fd = accept(server, nullptr, nullptr);
            if (fd >= 0 && count < 8) accepted[count++] = fd;
        }
        CHECK(p.revents == POLLOUT);
        int error = -1;
        length = sizeof error;
        CHECK(!getsockopt(p.fd, SOL_SOCKET, SO_ERROR, &error, &length) && error == 0);
        close(p.fd);
    }
    while (count) close(accepted[--count]);
    close(server);
    // Whatever the hints say. (::1 when it is asked for, if the PC has it.)
    for (const int family : {AF_UNSPEC, AF_INET, AF_INET6})
        for (const int type : {0, SOCK_STREAM, SOCK_DGRAM})
            for (const int flags : {0, AI_ADDRCONFIG, AI_CANONNAME, AI_ADDRCONFIG | AI_CANONNAME, AI_PASSIVE, AI_NUMERICHOST}) {
                addrinfo hints = {}, *list = nullptr;
                hints.ai_family = family;
                hints.ai_socktype = type;
                hints.ai_flags = flags;
                const int error = getaddrinfo("localhost", "80", &hints, &list);
                if (flags == AI_NUMERICHOST) {
                    CHECK(error == EAI_NONAME);
                    continue;
                }
                CHECK(error == 0 || family == AF_INET6);
                if (error) continue;
                CHECK(list->ai_family == (family == AF_INET6 ? AF_INET6 : AF_INET));
                CHECK(list->ai_socktype == type || !type);
                CHECK((flags & AI_CANONNAME) ? list->ai_canonname && !strcmp(list->ai_canonname, "localhost") : !list->ai_canonname);
                int found = 0;
                for (const addrinfo* a = list; a; a = a->ai_next) {
                    const uint8_t loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
                    if (a->ai_family == AF_INET) {
                        const auto* to = reinterpret_cast<const sockaddr_in*>(a->ai_addr);
                        CHECK(to->sin_addr.s_addr == htonl(INADDR_LOOPBACK) && to->sin_port == htons(80));
                        ++found;
                    } else {
                        const auto* to = reinterpret_cast<const sockaddr_in6*>(a->ai_addr);
                        CHECK(!memcmp(&to->sin6_addr, loopback, 16) && to->sin6_port == htons(80));
                    }
                }
                CHECK(found || family == AF_INET6);
                freeaddrinfo(list);
            }
}
// The auxiliary vector as a program finds it without getauxval: behind envp,
// which is behind argv, and in /proc/self/auxv. Go's runtime reads the page
// size there and gives up without it.
void test_auxiliary_vector(int argc, char** argv) {
    CHECK(argc >= 0 && argv && !argv[argc]);
    char** env = argv + argc + 1;
    int same = 0;
    for (; *env; ++env) {
        char* const equals = strchr(*env, '=');
        const char* value = equals ? getenv(std::string(*env, equals).c_str()) : nullptr;
        if (value && !strcmp(value, equals + 1)) ++same;
    }
    CHECK(same >= 1);
    const auto* vector = reinterpret_cast<const unsigned long*>(env + 1);
    size_t pairs = 0;
    bool page_size = false, random = false;
    for (; vector[2 * pairs] != AT_NULL && pairs < 64; ++pairs) {
        const unsigned long type = vector[2 * pairs], value = vector[2 * pairs + 1];
        if (type == AT_PAGESZ) page_size = value == static_cast<unsigned long>(getpagesize());
        if (type == AT_RANDOM) random = value != 0;
        CHECK(getauxval(type) == value);
    }
    CHECK(page_size && random && pairs < 64);
    unsigned long file[128];
    const int fd = open("/proc/self/auxv", O_RDONLY | O_CLOEXEC);
    const ssize_t size = read(fd, file, sizeof file);
    CHECK(size == static_cast<ssize_t>((pairs + 1) * 16) && !memcmp(file, vector, pairs * 16));
    close(fd);
    // Its other way to find the size, where the file cannot be read.
    unsigned char there = 0;
    char* p = static_cast<char*>(mmap(nullptr, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(mincore(p + 4096, 1, &there) == 0);
    munmap(p, 16384);
}
// The value in kilobytes after a name at the start of a line, -1 without one.
long long proc_kb(const char* path, const char* name) {
    long long value = -1;
    char line[256];
    FILE* f = fopen(path, "re");
    while (f && value < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, name, strlen(name))) sscanf(line + strlen(name), "%lld", &value);
    if (f) fclose(f);
    return value;
}

// What a program is told about memory (to choose its quality, or to give up):
// every way to ask says the same, and address space that is only reserved
// does not count as memory in use.
void test_memory_numbers() {
    constexpr long long kMb = 1 << 20;
    void* reserved = mmap(nullptr, 64ll << 30, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(reserved != MAP_FAILED);
    struct sysinfo info {};
    CHECK(sysinfo(&info) == 0);
    const long long total = static_cast<long long>(info.totalram) * info.mem_unit;
    const long long unused = static_cast<long long>(info.freeram) * info.mem_unit;
    const auto close_to = [&](long long a, long long b) { return llabs(a - b) < total / 16; };
    const long long available = proc_kb("/proc/meminfo", "MemAvailable:") * 1024;
    CHECK(total > 1024 * kMb && unused > 16 * kMb && unused < total);
    CHECK(proc_kb("/proc/meminfo", "MemTotal:") * 1024 == total);
    CHECK(close_to(proc_kb("/proc/meminfo", "MemFree:") * 1024, unused));
    CHECK(available >= unused - total / 16 && available < total);
    CHECK(close_to(proc_kb("/proc/meminfo", "Cached:") * 1024 + unused, available));
    CHECK(sysconf(_SC_PHYS_PAGES) * 4096ll == total && close_to(sysconf(_SC_AVPHYS_PAGES) * 4096ll, unused));

    const auto resident = [] {
        long long pages = -1;
        FILE* f = fopen("/proc/self/statm", "re");
        CHECK(f && fscanf(f, "%*d %lld", &pages) == 1);
        if (f) fclose(f);
        return pages * 4096;
    };
    const auto same = [&](long long a, long long b) { return llabs(a - b) < 16 * kMb; };
    const long long before = resident(), heap = static_cast<long long>(mallinfo().uordblks);
    CHECK(before > 0 && before < 2048 * kMb);
    CHECK(same(proc_kb("/proc/self/status", "VmRSS:") * 1024, before));
    CHECK(same(proc_kb("/proc/self/smaps_rollup", "Rss:") * 1024, before));
    CHECK(same(proc_kb("/proc/self/smaps_rollup", "Pss:") * 1024, before));
    constexpr size_t kSize = 128 * kMb;
    void* volatile block = malloc(kSize);
    memset(block, 1, kSize);
    CHECK(same(resident() - before, kSize) && same(proc_kb("/proc/self/status", "VmRSS:") * 1024 - before, kSize));
    CHECK(same(static_cast<long long>(mallinfo().uordblks) - heap, kSize));
    free(block);
    munmap(reserved, 64ll << 30);
}
int thread_count() {
    int count = 0;
    DIR* tasks = opendir("/proc/self/task");
    while (tasks && readdir(tasks)) ++count;
    if (tasks) closedir(tasks);
    return count - 2;  // . and ..
}

// Timers that send a signal, or nothing: on Android they need no thread.
timer_t alarm_timer;
std::atomic<int> alarms{0}, wrong_alarms{0};
void test_signal_timers() {
    struct sigaction action = {}, before = {};
    action.sa_flags = SA_SIGINFO;
    action.sa_sigaction = [](int number, siginfo_t* info, void*) {
        if (number != SIGUSR2 || info->si_signo != SIGUSR2 || info->si_code != SI_TIMER || info->si_value.sival_int != 77) ++wrong_alarms;
        // Set again from the handler, which POSIX allows.
        itimerspec again = {};
        again.it_value.tv_nsec = 1000000;
        if (++alarms < 200) timer_settime(alarm_timer, 0, &again, nullptr);
    };
    CHECK(sigaction(SIGUSR2, &action, &before) == 0);
    const int threads = thread_count();
    sigevent event = {};
    event.sigev_notify = SIGEV_SIGNAL;
    event.sigev_signo = SIGUSR2;
    event.sigev_value.sival_int = 77;
    CHECK(timer_create(CLOCK_MONOTONIC, &event, &alarm_timer) == 0);
    std::vector<timer_t> many(600);
    int made = 0;
    for (timer_t& timer : many) {
        event.sigev_notify = ++made % 6 ? SIGEV_NONE : SIGEV_SIGNAL;
        if (timer_create(CLOCK_MONOTONIC, &event, &timer) != 0) break;
    }
    CHECK(made == 600);
    CHECK(thread_count() <= threads + 1);
    itimerspec spec = {}, left = {};
    spec.it_value.tv_nsec = 1000000;
    CHECK(timer_settime(alarm_timer, 0, &spec, nullptr) == 0);
    spec.it_value.tv_sec = 3600;
    // The handler interrupts these, and sets its timer in the middle of them.
    for (int i = 0; i < 2000000 && alarms < 200; ++i)
        CHECK(timer_settime(many[static_cast<size_t>(i) % 600], 0, &spec, nullptr) == 0);
    CHECK(alarms == 200 && wrong_alarms == 0);
    CHECK(timer_gettime(many[0], &left) == 0 && left.it_value.tv_sec >= 3500 && left.it_value.tv_sec <= 3600);
    for (timer_t timer : many) CHECK(timer_delete(timer) == 0);
    // To one thread, and without anybody to look after it.
    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_notify_thread_id = gettid();
    timer_t timer;
    alarms = 199;
    CHECK(timer_create(CLOCK_MONOTONIC, &event, &timer) == 0);
    spec = {};
    spec.it_value.tv_nsec = 1000000;
    CHECK(timer_settime(timer, 0, &spec, nullptr) == 0);
    for (int i = 0; i < 400 && alarms < 200; ++i) usleep(5000);
    CHECK(alarms == 200 && wrong_alarms == 0 && timer_delete(timer) == 0 && timer_delete(alarm_timer) == 0);
    event.sigev_notify = SIGEV_NONE;
    CHECK(timer_create(CLOCK_MONOTONIC, &event, &timer) == 0);
    spec.it_interval.tv_sec = 100;
    CHECK(timer_settime(timer, 0, &spec, nullptr) == 0);
    usleep(20000);
    CHECK(timer_gettime(timer, &left) == 0 && left.it_value.tv_sec >= 90 && left.it_interval.tv_sec == 100);
    CHECK(timer_delete(timer) == 0);
    CHECK(sigaction(SIGUSR2, &before, nullptr) == 0);
}

// alarm() and setitimer() are one timer of the process.
void test_alarm() {
    struct sigaction action = {}, before = {};
    action.sa_handler = [](int) { ++alarms; };
    CHECK(sigaction(SIGALRM, &action, &before) == 0);
    alarms = 0;
    itimerval spec = {}, left = {};
    CHECK(getitimer(ITIMER_REAL, &left) == 0 && !left.it_value.tv_sec && !left.it_value.tv_usec);
    CHECK(alarm(100) == 0);
    CHECK(getitimer(ITIMER_REAL, &left) == 0 && left.it_value.tv_sec >= 90 && left.it_value.tv_sec <= 100 && !left.it_interval.tv_sec);
    spec.it_value.tv_usec = 20000;
    spec.it_interval.tv_usec = 10000;
    CHECK(setitimer(ITIMER_REAL, &spec, &left) == 0 && left.it_value.tv_sec >= 90 && left.it_value.tv_sec <= 100);
    for (int i = 0; i < 2000 && alarms < 5; ++i) usleep(5000);
    CHECK(alarms >= 5);
    CHECK(getitimer(ITIMER_REAL, &left) == 0 && left.it_interval.tv_usec == 10000 && !left.it_value.tv_sec && left.it_value.tv_usec <= 10000);
    const unsigned rest = alarm(1);  // ends the interval too
    CHECK(rest <= 1);
    alarms = 0;
    const time_t start = time(nullptr);
    for (int i = 0; i < 2000 && !alarms; ++i) usleep(5000);
    CHECK(alarms == 1 && time(nullptr) - start <= 5);
    usleep(50000);
    CHECK(alarms == 1 && alarm(50) == 0);
    CHECK(alarm(0) >= 45 && alarm(0) == 0);
    spec.it_value.tv_usec = 1000000;
    CHECK(setitimer(ITIMER_REAL, &spec, nullptr) == -1 && errno == EINVAL);
    CHECK(setitimer(7, &left, nullptr) == -1 && errno == EINVAL);
    CHECK(sigaction(SIGALRM, &before, nullptr) == 0);
}

// More threads than can run: pthread_create says so, and works again once some
// have ended. The test runs with AXRB_DIRECT_THREAD_LIMIT=40.
void test_thread_limit() {
    static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&gate);
    std::vector<pthread_t> threads;
    int error = 0;
    for (int round = 0; round < 2; ++round) {
        while (threads.size() < 600) {
            pthread_t thread;
            error = pthread_create(&thread, nullptr, [](void*) -> void* {
                pthread_mutex_lock(&gate);
                pthread_mutex_unlock(&gate);
                return nullptr;
            }, nullptr);
            if (error) break;
            threads.push_back(thread);
        }
        CHECK(error == EAGAIN && threads.size() >= 30 && threads.size() < 40);
        // A timer with a thread of its own fails the same way.
        sigevent event = {};
        event.sigev_notify = SIGEV_THREAD;
        event.sigev_notify_function = [](sigval) {};
        timer_t timer;
        errno = 0;
        CHECK(timer_create(CLOCK_MONOTONIC, &event, &timer) == -1 && errno == EAGAIN);
        pthread_mutex_unlock(&gate);
        for (pthread_t thread : threads) CHECK(pthread_join(thread, nullptr) == 0);
        threads.clear();
        pthread_mutex_lock(&gate);
    }
    pthread_mutex_unlock(&gate);
}

}  // namespace

// A function of the app's own that bionic has too: the app's must be called.
extern "C" __attribute__((visibility("default"))) int own_warnings = 0;
extern "C" __attribute__((visibility("default"), noinline)) void warnx(const char*, ...) { ++own_warnings; }

extern "C" __attribute__((visibility("default"))) int axrb_extra_libc_test(int argc, char** argv) {
    test_auxiliary_vector(argc, argv);
    test_text();
    test_options();
    test_sendfile();
    test_streams();
    test_numbered_arguments();
    test_files();
    test_descriptors();
    test_search();
    test_patterns();
    test_math();
    test_free_space();
    test_time();
    test_appending();
    test_zlib();
    test_configuration();
    test_resident_size(false);
    test_mincore();
    test_epoll_grows();
    test_pipes();
    test_timer_wakes();
    test_localhost();
    test_memory_numbers();
    test_signal_timers();
    test_alarm();
    test_thread_limit();
    warnx("own");
    CHECK(own_warnings == 1);
    CHECK(getprogname() && *getprogname());
    printf("extra libc test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}

extern "C" __attribute__((visibility("default"))) int axrb_resident_size_test() {
    test_resident_size(true);
    printf("resident size test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
