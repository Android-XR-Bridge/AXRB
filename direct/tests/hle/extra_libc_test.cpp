// The rarely used functions of the system libraries (guest/libc/extra.c, the
// bionic objects beside it, src/hle/libz.cpp and libandroid_more.cpp), as an
// arm64 library the runtime loads and runs. Expectations come from POSIX, C
// and the NDK's reference.

#include <android/configuration.h>
#include <android/font.h>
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
#include <pthread.h>
#include <regex.h>
#include <search.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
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

}  // namespace

// A function of the app's own that bionic has too: the app's must be called.
extern "C" __attribute__((visibility("default"))) int own_warnings = 0;
extern "C" __attribute__((visibility("default"), noinline)) void warnx(const char*, ...) { ++own_warnings; }

extern "C" __attribute__((visibility("default"))) int axrb_extra_libc_test() {
    test_text();
    test_options();
    test_streams();
    test_files();
    test_search();
    test_math();
    test_time();
    test_zlib();
    test_configuration();
    warnx("own");
    CHECK(own_warnings == 1);
    CHECK(getprogname() && *getprogname());
    printf("extra libc test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
