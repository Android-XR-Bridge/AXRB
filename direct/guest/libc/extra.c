// Rarely used functions of Android's libc and libm, as guest code. Together
// with the NDK's static bionic objects named in guest/CMakeLists.txt this is
// libaxrb_extra.so, which the loader searches after everything else: whatever
// the host tables (src/hle/libc_*.cpp), the companion or the game itself define
// comes first. `extra.map` lists what it exports.
//
// Written here is what bionic's own object could not do: anything that looks
// into a FILE (the runtime's streams are the host's), starts processes, or
// needs parts of bionic that the runtime replaces.

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fenv.h>
#include <limits.h>
#include <locale.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#define HIDDEN __attribute__((visibility("hidden")))

int __android_log_print(int priority, const char* tag, const char* format, ...);

// --- what the bionic objects expect from the rest of bionic -----------------

HIDDEN _Noreturn void __fortify_fatal(const char* format, ...) {
    char text[256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    __android_log_print(7, "libc", "FORTIFY: %s", text);
    abort();
}
HIDDEN int async_safe_format_log(int priority, const char* tag, const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    return __android_log_print(priority, tag, "%s", text);
}
HIDDEN void* axrb_new(size_t n) __asm__("_Znwm");
HIDDEN void* axrb_new(size_t n) { return malloc(n ? n : 1); }
HIDDEN void axrb_delete(void* p) __asm__("_ZdlPv");
HIDDEN void axrb_delete(void* p) { free(p); }
HIDDEN void axrb_delete_sized(void* p, size_t n) __asm__("_ZdlPvm");
HIDDEN void axrb_delete_sized(void* p, size_t n) { (void)n; free(p); }

HIDDEN void* memset_explicit(void* p, int c, size_t n) {
    memset(p, c, n);
    __asm__ volatile("" ::"r"(p) : "memory");
    return p;
}

// --- program name, err/warn/error ---------------------------------------------

const char* __progname = "app_process64";

__attribute__((constructor)) static void read_progname(void) {
    static char name[128];
    FILE* f = fopen("/proc/self/cmdline", "re");
    if (!f) return;
    const size_t n = fread(name, 1, sizeof name - 1, f);
    fclose(f);
    if (!n || !name[0]) return;
    const char* slash = strrchr(name, '/');
    __progname = slash ? slash + 1 : name;
}
const char* getprogname(void) { return __progname; }
void setprogname(const char* name) {
    const char* slash = strrchr(name, '/');
    __progname = slash ? slash + 1 : name;
}

static void complain(int with_error, int error, const char* format, va_list args) {
    fflush(stdout);
    fprintf(stderr, "%s: ", getprogname());
    if (format) {
        vfprintf(stderr, format, args);
        if (with_error) fputs(": ", stderr);
    }
    if (with_error) fputs(strerror(error), stderr);
    fputc('\n', stderr);
}
void vwarn(const char* f, va_list a) { complain(1, errno, f, a); }
void vwarnx(const char* f, va_list a) { complain(0, 0, f, a); }
_Noreturn void verr(int status, const char* f, va_list a) { complain(1, errno, f, a); exit(status); }
_Noreturn void verrx(int status, const char* f, va_list a) { complain(0, 0, f, a); exit(status); }
#define WITH_ARGS(call) do { va_list a; va_start(a, f); call; va_end(a); } while (0)
void warn(const char* f, ...) { WITH_ARGS(vwarn(f, a)); }
void warnx(const char* f, ...) { WITH_ARGS(vwarnx(f, a)); }
_Noreturn void err(int status, const char* f, ...) { WITH_ARGS(verr(status, f, a)); __builtin_unreachable(); }
_Noreturn void errx(int status, const char* f, ...) { WITH_ARGS(verrx(status, f, a)); __builtin_unreachable(); }

unsigned int error_message_count;
int error_one_per_line;
void (*error_print_progname)(void);
void error(int status, int error, const char* f, ...) {
    ++error_message_count;
    WITH_ARGS(complain(error != 0, error, f, a));
    if (status) exit(status);
}
void error_at_line(int status, int error, const char* file, unsigned int line, const char* f, ...) {
    if (error_one_per_line) {
        static const char* last_file;
        static unsigned int last_line;
        if (last_line == line && last_file && file && !strcmp(last_file, file)) return;
        last_file = file;
        last_line = line;
    }
    ++error_message_count;
    fprintf(stderr, "%s:%u: ", file, line);
    WITH_ARGS(complain(error != 0, error, f, a));
    if (status) exit(status);
}

// --- streams in memory --------------------------------------------------------

struct memory_file {
    char* data;
    size_t size, end, at;
    int append, owned, terminate;
};
static int memory_read(void* cookie, char* out, int n) {
    struct memory_file* m = cookie;
    if (m->at >= m->end) return 0;
    if ((size_t)n > m->end - m->at) n = (int)(m->end - m->at);
    memcpy(out, m->data + m->at, (size_t)n);
    m->at += (size_t)n;
    return n;
}
static int memory_write(void* cookie, const char* in, int n) {
    struct memory_file* m = cookie;
    if (m->append) m->at = m->end;
    if (m->at >= m->size) {
        errno = ENOSPC;
        return n ? -1 : 0;
    }
    if ((size_t)n > m->size - m->at) n = (int)(m->size - m->at);
    memcpy(m->data + m->at, in, (size_t)n);
    m->at += (size_t)n;
    if (m->at > m->end) {
        m->end = m->at;
        if (m->end < m->size) m->data[m->end] = 0;
        else if (m->terminate) m->data[m->size - 1] = 0;
    }
    return n;
}
static fpos_t memory_seek(void* cookie, fpos_t offset, int whence) {
    struct memory_file* m = cookie;
    const off_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (off_t)m->at : (off_t)m->end;
    if (base + offset < 0 || (size_t)(base + offset) > m->size) {
        errno = EINVAL;
        return -1;
    }
    m->at = (size_t)(base + offset);
    return (fpos_t)m->at;
}
static int memory_close(void* cookie) {
    struct memory_file* m = cookie;
    if (m->owned) free(m->data);
    free(m);
    return 0;
}
FILE* fmemopen(void* buffer, size_t size, const char* mode) {
    const int update = strchr(mode, '+') != 0;
    if (!strchr("rwa", mode[0]) || !mode[0]) {
        errno = EINVAL;
        return 0;
    }
    struct memory_file* m = calloc(1, sizeof *m);
    if (!m) return 0;
    m->owned = !buffer;
    m->data = buffer ? buffer : calloc(1, size ? size : 1);
    m->size = size;
    m->terminate = !strchr(mode, 'b') && mode[0] != 'r';
    if (mode[0] == 'r') m->end = buffer ? size : 0;
    else if (mode[0] == 'a') m->end = strnlen(m->data, size), m->at = m->end, m->append = 1;
    else if (size) m->data[0] = 0;
    const int reads = mode[0] == 'r' || update, writes = mode[0] != 'r' || update;
    FILE* f = m->data ? funopen(m, reads ? memory_read : 0, writes ? memory_write : 0, memory_seek, memory_close) : 0;
    if (!f) memory_close(m);
    return f;
}

struct grown_file {
    char** data;
    size_t* length;
    size_t capacity, end, at, unit;
    mbstate_t state;
};
static int grow(struct grown_file* g, size_t bytes) {
    if (bytes + g->unit <= g->capacity) return 1;
    size_t capacity = g->capacity ? g->capacity * 2 : 256;
    while (capacity < bytes + g->unit) capacity *= 2;
    char* p = realloc(*g->data, capacity);
    if (!p) return 0;
    memset(p + g->capacity, 0, capacity - g->capacity);
    *g->data = p;
    g->capacity = capacity;
    return 1;
}
static int put_grown(struct grown_file* g, const void* bytes, size_t n) {
    if (!grow(g, g->at + n)) return 0;
    memcpy(*g->data + g->at, bytes, n);
    g->at += n;
    if (g->at > g->end) {
        g->end = g->at;
        memset(*g->data + g->end, 0, g->unit);
    }
    *g->length = g->at / g->unit;
    return 1;
}
static int grown_write(void* cookie, const char* in, int n) {
    struct grown_file* g = cookie;
    if (g->unit == 1) return put_grown(g, in, (size_t)n) ? n : -1;
    for (int done = 0; done < n;) {  // the stream carries UTF-8
        wchar_t wide = 0;
        size_t used = mbrtowc(&wide, in + done, (size_t)(n - done), &g->state);
        if (used == (size_t)-2) break;
        if (used == (size_t)-1) return -1;
        if (!put_grown(g, &wide, sizeof wide)) return -1;
        done += used ? (int)used : 1;
    }
    return n;
}
static fpos_t grown_seek(void* cookie, fpos_t offset, int whence) {
    struct grown_file* g = cookie;
    const off_t base = whence == SEEK_SET ? 0 : (off_t)((whence == SEEK_CUR ? g->at : g->end) / g->unit);
    if (base + offset < 0 || !grow(g, (size_t)(base + offset) * g->unit)) {
        errno = EINVAL;
        return -1;
    }
    g->at = (size_t)(base + offset) * g->unit;
    *g->length = (g->at < g->end ? g->at : g->end) / g->unit;
    return base + offset;
}
static int grown_close(void* cookie) { free(cookie); return 0; }
static FILE* open_grown(char** data, size_t* length, size_t unit) {
    if (!data || !length) {
        errno = EINVAL;
        return 0;
    }
    struct grown_file* g = calloc(1, sizeof *g);
    if (!g) return 0;
    *data = 0;
    *length = 0;
    g->data = data;
    g->length = length;
    g->unit = unit;
    FILE* f = grow(g, 0) ? funopen(g, 0, grown_write, grown_seek, grown_close) : 0;
    if (!f) free(*data), free(g);
    return f;
}
FILE* open_memstream(char** data, size_t* length) { return open_grown(data, length, 1); }
FILE* open_wmemstream(wchar_t** data, size_t* length) { return open_grown((char**)data, length, sizeof(wchar_t)); }

char* fgetln(FILE* f, size_t* length) {
    static __thread char* line;
    static __thread size_t capacity;
    const ssize_t n = getline(&line, &capacity, f);
    *length = n > 0 ? (size_t)n : 0;
    return n > 0 ? line : 0;
}

// --- wide characters on streams (which hold UTF-8, as on Android) --------------

wint_t fgetwc(FILE* f) {
    mbstate_t state = {0};
    wchar_t wide;
    for (;;) {
        const int c = getc(f);
        if (c == EOF) return WEOF;
        const char byte = (char)c;
        const size_t r = mbrtowc(&wide, &byte, 1, &state);
        if (r == (size_t)-1) return WEOF;
        if (r != (size_t)-2) return (wint_t)wide;
    }
}
wint_t getwc(FILE* f) { return fgetwc(f); }
wint_t getwchar(void) { return fgetwc(stdin); }
wint_t fputwc(wchar_t c, FILE* f) {
    char bytes[MB_LEN_MAX];
    mbstate_t state = {0};
    const size_t n = wcrtomb(bytes, c, &state);
    if (n == (size_t)-1) return WEOF;
    return fwrite(bytes, 1, n, f) == n ? (wint_t)c : WEOF;
}
wint_t putwc(wchar_t c, FILE* f) { return fputwc(c, f); }
wint_t putwchar(wchar_t c) { return fputwc(c, stdout); }
wint_t ungetwc(wint_t c, FILE* f) {
    char bytes[MB_LEN_MAX];
    mbstate_t state = {0};
    if (c == WEOF) return WEOF;
    size_t n = wcrtomb(bytes, (wchar_t)c, &state);
    if (n == (size_t)-1) return WEOF;
    while (n) if (ungetc((unsigned char)bytes[--n], f) == EOF) return WEOF;
    return c;
}
wchar_t* fgetws(wchar_t* out, int n, FILE* f) {
    if (n <= 0) {
        errno = EINVAL;
        return 0;
    }
    int i = 0;
    while (i < n - 1) {
        const wint_t c = fgetwc(f);
        if (c == WEOF) break;
        out[i++] = (wchar_t)c;
        if (c == L'\n') break;
    }
    if (!i && n > 1) return 0;
    out[i] = 0;
    return out;
}
int fputws(const wchar_t* s, FILE* f) {
    for (; *s; ++s) if (fputwc(*s, f) == WEOF) return -1;
    return 0;
}

// The wide text as UTF-8, to be freed; null if it cannot be.
static char* narrow(const wchar_t* wide) {
    mbstate_t state = {0};
    const wchar_t* from = wide;
    const size_t n = wcsrtombs(0, &from, 0, &state);
    if (n == (size_t)-1) return 0;
    char* out = malloc(n + 1);
    if (!out) return 0;
    memset(&state, 0, sizeof state);
    from = wide;
    wcsrtombs(out, &from, n + 1, &state);
    return out;
}

// Conversions mean the same in both families (%s narrow, %ls wide), except that
// width and precision of strings count bytes here.
int vfwprintf(FILE* f, const wchar_t* format, va_list args) {
    char* text = 0;
    char* bytes = narrow(format);
    if (!bytes) return -1;
    int n = vasprintf(&text, bytes, args);
    free(bytes);
    if (n < 0) return -1;
    if (fwrite(text, 1, (size_t)n, f) != (size_t)n) n = -1;
    else {
        int characters = 0;
        for (int i = 0; i < n; ++i) characters += (text[i] & 0xc0) != 0x80;
        n = characters;
    }
    free(text);
    return n;
}
int vwprintf(const wchar_t* f, va_list a) { return vfwprintf(stdout, f, a); }
int fwprintf(FILE* s, const wchar_t* f, ...) { int r; WITH_ARGS(r = vfwprintf(s, f, a)); return r; }
int wprintf(const wchar_t* f, ...) { int r; WITH_ARGS(r = vfwprintf(stdout, f, a)); return r; }

int vswscanf(const wchar_t* text, const wchar_t* format, va_list args) {
    char* from = narrow(text);
    char* bytes = narrow(format);
    const int r = from && bytes ? vsscanf(from, bytes, args) : -1;
    free(from);
    free(bytes);
    return r;
}
int vfwscanf(FILE* f, const wchar_t* format, va_list args) {
    char* bytes = narrow(format);
    const int r = bytes ? vfscanf(f, bytes, args) : -1;
    free(bytes);
    return r;
}
int vwscanf(const wchar_t* f, va_list a) { return vfwscanf(stdin, f, a); }
int swscanf(const wchar_t* s, const wchar_t* f, ...) { int r; WITH_ARGS(r = vswscanf(s, f, a)); return r; }
int fwscanf(FILE* s, const wchar_t* f, ...) { int r; WITH_ARGS(r = vfwscanf(s, f, a)); return r; }
int wscanf(const wchar_t* f, ...) { int r; WITH_ARGS(r = vfwscanf(stdin, f, a)); return r; }
int vscanf(const char* f, va_list a) { return vfscanf(stdin, f, a); }

wctrans_t wctrans(const char* name) {
    static const char lower, upper;
    if (!strcmp(name, "tolower")) return (wctrans_t)&lower;
    if (!strcmp(name, "toupper")) return (wctrans_t)&upper;
    errno = EINVAL;
    return 0;
}
wint_t towctrans(wint_t c, wctrans_t t) {
    if (t == wctrans("tolower")) return towlower(c);
    if (t == wctrans("toupper")) return towupper(c);
    errno = EINVAL;
    return 0;
}

// --- locale variants: there is one locale's behaviour --------------------------

wctrans_t wctrans_l(const char* name, locale_t l) { (void)l; return wctrans(name); }
wint_t towctrans_l(wint_t c, wctrans_t t, locale_t l) { (void)l; return towctrans(c, t); }
wctype_t wctype_l(const char* name, locale_t l) { (void)l; return wctype(name); }
int iswctype_l(wint_t c, wctype_t t, locale_t l) { (void)l; return iswctype(c, t); }
// (The headers rename calls of these three to the plain functions.)
double axrb_wcstod_l(const wchar_t* s, wchar_t** e, locale_t l) __asm__("wcstod_l");
double axrb_wcstod_l(const wchar_t* s, wchar_t** e, locale_t l) { (void)l; return wcstod(s, e); }
float axrb_wcstof_l(const wchar_t* s, wchar_t** e, locale_t l) __asm__("wcstof_l");
float axrb_wcstof_l(const wchar_t* s, wchar_t** e, locale_t l) { (void)l; return wcstof(s, e); }
char* axrb_strerror_l(int error, locale_t l) __asm__("strerror_l");
char* axrb_strerror_l(int error, locale_t l) { (void)l; return strerror(error); }
long double wcstold_l(const wchar_t* s, wchar_t** e, locale_t l) { (void)l; return wcstold(s, e); }
char* axrb_strptime_l(const char* s, const char* f, struct tm* t, locale_t l) __asm__("strptime_l");
char* axrb_strptime_l(const char* s, const char* f, struct tm* t, locale_t l) { (void)l; return strptime(s, f, t); }

// --- directories, temporary files, processes ------------------------------------

int alphasort(const struct dirent** a, const struct dirent** b) { return strcoll((*a)->d_name, (*b)->d_name); }
int alphasort64(const struct dirent64** a, const struct dirent64** b) { return strcoll((*a)->d_name, (*b)->d_name); }

// An app cannot run programs here.
static int refuse(void) { errno = EACCES; return -1; }
int pclose(FILE* f) { if (f) fclose(f); return refuse(); }
int execvpe(const char* p, char* const* a, char* const* e) { (void)p; (void)a; (void)e; return refuse(); }
int fexecve(int f, char* const* a, char* const* e) { (void)f; (void)a; (void)e; return refuse(); }
int clone(int (*f)(void*), void* s, int flags, void* a, ...) { (void)f; (void)s; (void)flags; (void)a; errno = EPERM; return -1; }
int daemon(int a, int b) { (void)a; (void)b; return refuse(); }
int posix_spawn(pid_t* p, const char* x, const posix_spawn_file_actions_t* f, const posix_spawnattr_t* s, char* const a[], char* const e[]) {
    (void)p; (void)x; (void)f; (void)s; (void)a; (void)e;
    return EACCES;
}
int posix_spawnp(pid_t* p, const char* x, const posix_spawn_file_actions_t* f, const posix_spawnattr_t* s, char* const a[], char* const e[]) {
    return posix_spawn(p, x, f, s, a, e);
}
int posix_spawn_file_actions_init(posix_spawn_file_actions_t* f) { *f = 0; return 0; }
int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t* f) { (void)f; return 0; }
int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t* f, int fd, const char* p, int o, mode_t m) { (void)f; (void)fd; (void)p; (void)o; (void)m; return 0; }
int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t* f, int fd) { (void)f; (void)fd; return 0; }
int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t* f, int a, int b) { (void)f; (void)a; (void)b; return 0; }
int posix_spawnattr_init(posix_spawnattr_t* a) { *a = 0; return 0; }
int posix_spawnattr_destroy(posix_spawnattr_t* a) { (void)a; return 0; }
int posix_spawnattr_setflags(posix_spawnattr_t* a, short f) { (void)a; (void)f; return 0; }
int posix_spawnattr_setpgroup(posix_spawnattr_t* a, pid_t g) { (void)a; (void)g; return 0; }
int posix_spawnattr_setsigmask(posix_spawnattr_t* a, const sigset_t* s) { (void)a; (void)s; return 0; }
int posix_spawnattr_setsigdefault(posix_spawnattr_t* a, const sigset_t* s) { (void)a; (void)s; return 0; }
int posix_spawnattr_getflags(const posix_spawnattr_t* a, short* f) { (void)a; *f = 0; return 0; }
int posix_spawnattr_getpgroup(const posix_spawnattr_t* a, pid_t* g) { (void)a; *g = 0; return 0; }
int posix_spawnattr_getsigmask(const posix_spawnattr_t* a, sigset_t* s) { (void)a; sigemptyset(s); return 0; }
int posix_spawnattr_getsigdefault(const posix_spawnattr_t* a, sigset_t* s) { (void)a; sigemptyset(s); return 0; }
int at_quick_exit(void (*f)(void)) { (void)f; return 0; }

// --- users, hosts, services: Android's databases have nothing to iterate ----------

struct passwd;
struct group;
struct passwd* getpwent(void) { return 0; }
void setpwent(void) {}
void endpwent(void) {}
struct group* getgrent(void) { return 0; }
void setgrent(void) {}
void endgrent(void) {}
struct hostent* gethostent(void) { return 0; }
void sethostent(int stay) { (void)stay; }
void endhostent(void) {}
struct servent* getservent(void) { return 0; }
void setservent(int stay) { (void)stay; }
void endservent(void) {}

int gethostbyname2_r(const char* name, int family, struct hostent* out, char* buffer, size_t size, struct hostent** result, int* error) {
    if (family == AF_INET) return gethostbyname_r(name, out, buffer, size, result, error);
    struct hostent* h = gethostbyname2(name, family);
    *result = 0;
    if (!h) {
        if (error) *error = HOST_NOT_FOUND;
        return 0;
    }
    *out = *h;
    *result = out;
    return 0;
}
void herror(const char* s) { fprintf(stderr, "%s%s%s\n", s && *s ? s : "", s && *s ? ": " : "", hstrerror(h_errno)); }

// DNS packets are not sent by hand: names are looked up with getaddrinfo.
static int no_answer(void) { h_errno = TRY_AGAIN; return -1; }
int __res_ninit(void* s) { (void)s; return 0; }
void __res_nclose(void* s) { (void)s; }
int __res_nquery(void* s, const char* n, int c, int t, unsigned char* a, int l) { (void)s; (void)n; (void)c; (void)t; (void)a; (void)l; return no_answer(); }
int __res_nsearch(void* s, const char* n, int c, int t, unsigned char* a, int l) { return __res_nquery(s, n, c, t, a, l); }
int res_init(void) { return 0; }
int res_query(const char* n, int c, int t, unsigned char* a, int l) { return __res_nquery(0, n, c, t, a, l); }
int res_search(const char* n, int c, int t, unsigned char* a, int l) { return __res_nquery(0, n, c, t, a, l); }
int res_mkquery(int o, const char* n, int c, int t, const unsigned char* d, int dl, const unsigned char* r, unsigned char* b, int bl) {
    (void)o; (void)n; (void)c; (void)t; (void)d; (void)dl; (void)r; (void)b; (void)bl;
    return no_answer();
}
int __res_send(const unsigned char* m, int l, unsigned char* a, int al) { (void)m; (void)l; (void)a; (void)al; return no_answer(); }

// --- descriptors' owners: not checked ------------------------------------------

int android_fdsan_close_with_tag(int fd, uint64_t tag) { (void)tag; return close(fd); }
uint64_t android_fdsan_create_owner_tag(int type, uint64_t tag) { return (uint64_t)type << 56 | (tag & 0xffffffffffffffull); }
void android_fdsan_exchange_owner_tag(int fd, uint64_t expected, uint64_t tag) { (void)fd; (void)expected; (void)tag; }
uint64_t android_fdsan_get_owner_tag(int fd) { (void)fd; return 0; }
const char* android_fdsan_get_tag_type(uint64_t tag) { (void)tag; return "native object of unknown type"; }
uint64_t android_fdsan_get_tag_value(uint64_t tag) { return tag & 0xffffffffffffffull; }
int android_fdsan_get_error_level(void) { return 0; }
int android_fdsan_set_error_level(int level) { (void)level; return 0; }

// --- system properties ------------------------------------------------------------

struct prop_info;
const struct prop_info* __system_property_find_nth(unsigned n) { (void)n; return 0; }
uint32_t __system_property_area_serial(void) { return 1; }
uint32_t __system_property_wait_any(uint32_t old) {
    while (old == 1) sleep(3600);  // they do not change
    return 1;
}

// --- _FORTIFY_SOURCE entry points --------------------------------------------------

static void check(const char* function, size_t wanted, size_t have) {
    if (wanted > have) __fortify_fatal("%s: prevented %zu-byte access of a %zu-byte buffer", function, wanted, have);
}
size_t __strlcpy_chk(char* d, const char* s, size_t n, size_t have) { check("strlcpy", n, have); return strlcpy(d, s, n); }
size_t __strlcat_chk(char* d, const char* s, size_t n, size_t have) { check("strlcat", n, have); return strlcat(d, s, n); }
char* __stpcpy_chk(char* d, const char* s, size_t have) { check("stpcpy", strlen(s) + 1, have); return stpcpy(d, s); }
char* __stpncpy_chk(char* d, const char* s, size_t n, size_t have) { check("stpncpy", n, have); return stpncpy(d, s, n); }
char* __stpncpy_chk2(char* d, const char* s, size_t n, size_t have, size_t from) { (void)from; return __stpncpy_chk(d, s, n, have); }
ssize_t __readlink_chk(const char* p, char* b, size_t n, size_t have) { check("readlink", n, have); return readlink(p, b, n); }
ssize_t __readlinkat_chk(int f, const char* p, char* b, size_t n, size_t have) { check("readlinkat", n, have); return readlinkat(f, p, b, n); }
char* __getcwd_chk(char* b, size_t n, size_t have) { check("getcwd", n, have); return getcwd(b, n); }
ssize_t __sendto_chk(int f, const void* b, size_t n, size_t have, int flags, const struct sockaddr* a, socklen_t l) {
    check("sendto", n, have);
    return sendto(f, b, n, flags, a, l);
}
int __ppoll_chk(struct pollfd* f, nfds_t n, const struct timespec* t, const sigset_t* m, size_t have) {
    check("ppoll", n * sizeof *f, have);
    return ppoll(f, n, t, m);
}
int __ppoll64_chk(struct pollfd* f, nfds_t n, const struct timespec* t, const sigset64_t* m, size_t have) {
    return __ppoll_chk(f, n, t, (const sigset_t*)m, have);
}

// --- 64-bit variants: the same types on arm64 --------------------------------------

int pselect64(int n, fd_set* r, fd_set* w, fd_set* e, const struct timespec* t, const sigset64_t* m) { return pselect(n, r, w, e, t, (const sigset_t*)m); }
int epoll_pwait64(int fd, struct epoll_event* e, int n, int t, const sigset64_t* m) { return epoll_pwait(fd, e, n, t, (const sigset_t*)m); }

// --- time ---------------------------------------------------------------------------

time_t timelocal(struct tm* t) { return mktime(t); }

// POSIX timers. As in bionic (posix_timers.cpp) a SIGEV_THREAD timer has a
// thread of its own that calls the function, and the others need none: one
// thread stands in for the kernel and sends the signals of all of them.
struct timer_wait {
    pthread_mutex_t lock;
    pthread_cond_t changed;
};
struct axrb_timer {
    struct timer_wait* wait;  // `own`, or that of all timers without a thread
    struct timer_wait own;
    struct axrb_timer* next;  // in signal_timers
    struct sigevent event;
    clockid_t clock;
    struct timespec due;  // CLOCK_MONOTONIC; tv_sec < 0: not armed
    struct timespec interval;
    int stop, overrun;
};
static struct timespec add(struct timespec a, struct timespec b) {
    struct timespec r = {a.tv_sec + b.tv_sec, a.tv_nsec + b.tv_nsec};
    if (r.tv_nsec >= 1000000000) ++r.tv_sec, r.tv_nsec -= 1000000000;
    return r;
}
static struct timespec subtract(struct timespec a, struct timespec b) {
    struct timespec r = {a.tv_sec - b.tv_sec, a.tv_nsec - b.tv_nsec};
    if (r.tv_nsec < 0) --r.tv_sec, r.tv_nsec += 1000000000;
    return r;
}
static int before(struct timespec a, struct timespec b) { return a.tv_sec != b.tv_sec ? a.tv_sec < b.tv_sec : a.tv_nsec < b.tv_nsec; }
static void start_waiting(struct timer_wait* w) {
    pthread_condattr_t monotonic;
    pthread_condattr_init(&monotonic);
    pthread_condattr_setclock(&monotonic, CLOCK_MONOTONIC);
    pthread_cond_init(&w->changed, &monotonic);
    pthread_mutex_init(&w->lock, 0);
}
// True if the timer has expired; it is then set to its next time.
static int expired(struct axrb_timer* t) {
    struct timespec now;
    if (t->due.tv_sec < 0) return 0;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (before(now, t->due)) return 0;
    t->overrun = 0;
    if (t->interval.tv_sec || t->interval.tv_nsec) {
        t->due = add(t->due, t->interval);
        while (before(t->due, now) && t->overrun < INT_MAX) {
            t->due = add(t->due, t->interval);
            ++t->overrun;
        }
    } else {
        t->due.tv_sec = -1;
    }
    return 1;
}
static void wait_until(struct timer_wait* w, const struct timespec* due) {
    if (due->tv_sec < 0) pthread_cond_wait(&w->changed, &w->lock);
    else pthread_cond_timedwait(&w->changed, &w->lock, due);
}
static void* run_timer(void* p) {
    struct axrb_timer* t = p;
    pthread_mutex_lock(&t->own.lock);
    while (!t->stop) {
        if (!expired(t)) {
            wait_until(&t->own, &t->due);
            continue;
        }
        pthread_mutex_unlock(&t->own.lock);
        t->event.sigev_notify_function(t->event.sigev_value);
        pthread_mutex_lock(&t->own.lock);
    }
    pthread_mutex_unlock(&t->own.lock);
    pthread_mutex_destroy(&t->own.lock);
    pthread_cond_destroy(&t->own.changed);
    free(t);
    return 0;
}
static struct timer_wait shared_wait;
static struct axrb_timer* signal_timers;
static int signal_thread;  // what pthread_create returned for it, -1: not started
// The runtime's own (libc_misc.cpp); tid 0: to the process.
__attribute__((weak)) void __axrb_timer_signal(int tid, int signal, void* value, int overrun);
static void* run_signal_timers(void* p) {
    (void)p;
    pthread_mutex_lock(&shared_wait.lock);
    for (;;) {
        struct timespec due = {-1, 0};
        for (struct axrb_timer* t = signal_timers; t; t = t->next) {
            if (expired(t))
                __axrb_timer_signal(t->event.sigev_notify == SIGEV_THREAD_ID ? t->event.sigev_notify_thread_id : 0,
                                    t->event.sigev_signo, t->event.sigev_value.sival_ptr, t->overrun);
            if (t->due.tv_sec >= 0 && (due.tv_sec < 0 || before(t->due, due))) due = t->due;
        }
        wait_until(&shared_wait, &due);
    }
    return 0;
}
static void start_shared_wait(void) {
    start_waiting(&shared_wait);
    signal_thread = -1;
}
// Signals stay out while the lock is held: a handler may set timers too.
static void lock_timer(struct timer_wait* w, sigset_t* old) {
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, old);
    pthread_mutex_lock(&w->lock);
}
static void unlock_timer(struct timer_wait* w, const sigset_t* old) {
    pthread_mutex_unlock(&w->lock);
    pthread_sigmask(SIG_SETMASK, old, 0);
}
int timer_create(clockid_t clock, struct sigevent* event, timer_t* out) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (event && event->sigev_notify == SIGEV_THREAD && !event->sigev_notify_function) return errno = EINVAL, -1;
    struct axrb_timer* t = calloc(1, sizeof *t);
    if (!t) return -1;
    if (event) t->event = *event;
    else t->event.sigev_notify = SIGEV_SIGNAL, t->event.sigev_signo = SIGALRM, t->event.sigev_value.sival_ptr = t;
    t->clock = clock;
    t->due.tv_sec = -1;
    int r = 0;
    if (t->event.sigev_notify == SIGEV_THREAD) {
        pthread_t thread;
        start_waiting(t->wait = &t->own);
        r = pthread_create(&thread, event->sigev_notify_attributes, run_timer, t);
        if (!r) pthread_detach(thread);
    } else {
        pthread_once(&once, start_shared_wait);
        t->wait = &shared_wait;
        if (t->event.sigev_notify != SIGEV_NONE) {
            pthread_t thread;
            sigset_t old;
            lock_timer(&shared_wait, &old);
            // It inherits the mask: signals are for the app's own threads.
            if (signal_thread && !(signal_thread = pthread_create(&thread, 0, run_signal_timers, 0))) pthread_detach(thread);
            r = signal_thread;
            if (!r) t->next = signal_timers, signal_timers = t;
            unlock_timer(&shared_wait, &old);
        }
    }
    if (r) {
        free(t);
        errno = r;
        return -1;
    }
    *out = t;
    return 0;
}
static void left_of(struct axrb_timer* t, struct itimerspec* out) {
    struct timespec now;
    if (t->event.sigev_notify == SIGEV_NONE) expired(t);  // no thread looks after it
    clock_gettime(CLOCK_MONOTONIC, &now);
    out->it_interval = t->interval;
    out->it_value.tv_sec = out->it_value.tv_nsec = 0;
    if (t->due.tv_sec >= 0 && before(now, t->due)) out->it_value = subtract(t->due, now);
}
int timer_settime(timer_t id, int flags, const struct itimerspec* to, struct itimerspec* old) {
    struct axrb_timer* t = id;
    struct timespec now;
    sigset_t mask;
    lock_timer(t->wait, &mask);
    if (old) left_of(t, old);
    t->interval = to->it_interval;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!to->it_value.tv_sec && !to->it_value.tv_nsec) {
        t->due.tv_sec = -1;
    } else if (flags & TIMER_ABSTIME) {
        struct timespec there;
        clock_gettime(t->clock, &there);
        t->due = before(there, to->it_value) ? add(now, subtract(to->it_value, there)) : now;
    } else {
        t->due = add(now, to->it_value);
    }
    pthread_cond_signal(&t->wait->changed);
    unlock_timer(t->wait, &mask);
    return 0;
}
int timer_gettime(timer_t id, struct itimerspec* out) {
    struct axrb_timer* t = id;
    sigset_t mask;
    lock_timer(t->wait, &mask);
    left_of(t, out);
    unlock_timer(t->wait, &mask);
    return 0;
}
int timer_getoverrun(timer_t id) { return ((struct axrb_timer*)id)->overrun; }
int timer_delete(timer_t id) {
    struct axrb_timer* t = id;
    struct timer_wait* w = t->wait;
    sigset_t mask;
    lock_timer(w, &mask);
    if (w == &t->own) {
        t->stop = 1;  // its thread frees it
        pthread_cond_signal(&w->changed);
    } else {
        for (struct axrb_timer** at = &signal_timers; *at; at = &(*at)->next)
            if (*at == t) {
                *at = t->next;
                break;
            }
        free(t);
    }
    unlock_timer(w, &mask);
    return 0;
}

int pthread_sigqueue(pthread_t thread, int signal, const union sigval value) {
    if (!signal) return pthread_kill(thread, 0);
    const int old = errno;
    siginfo_t info = {.si_signo = signal, .si_code = SI_QUEUE};
    info.si_pid = getpid();
    info.si_uid = getuid();
    info.si_value = value;
    const pid_t tid = pthread_gettid_np(thread);
    const int result = tid < 0 ? ESRCH : syscall(SYS_rt_tgsigqueueinfo, getpid(), tid, signal, &info) ? errno : 0;
    errno = old;
    return result;
}
char* ctermid(char* out) {
    static char name[L_ctermid];
    return strcpy(out ? out : name, "/dev/tty");
}

// The process's timer for real time, which sends SIGALRM. Those for processor
// time (ITIMER_VIRTUAL, ITIMER_PROF) are missing.
static timer_t real_timer;
static int real_timer_error;
static void make_real_timer(void) {
    struct sigevent event = {.sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGALRM};
    real_timer_error = timer_create(CLOCK_MONOTONIC, &event, &real_timer) ? errno : 0;
}
static struct timeval to_timeval(struct timespec t) {  // what is left is never told as nothing
    struct timespec r = add(t, (struct timespec){0, 999});
    return (struct timeval){r.tv_sec, r.tv_nsec / 1000};
}
static int real_timer_call(const struct itimerval* to, struct itimerval* old) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    struct itimerspec next = {}, before = {};
    pthread_once(&once, make_real_timer);
    if (real_timer_error) return errno = real_timer_error, -1;
    if (to) {
        TIMEVAL_TO_TIMESPEC(&to->it_interval, &next.it_interval);
        TIMEVAL_TO_TIMESPEC(&to->it_value, &next.it_value);
        timer_settime(real_timer, 0, &next, &before);
    } else {
        timer_gettime(real_timer, &before);
    }
    if (old) *old = (struct itimerval){to_timeval(before.it_interval), to_timeval(before.it_value)};
    return 0;
}
static int valid_timeval(struct timeval t) { return t.tv_sec >= 0 && t.tv_usec >= 0 && t.tv_usec < 1000000; }
int getitimer(int which, struct itimerval* now) {
    if (which != ITIMER_REAL) return errno = which == ITIMER_VIRTUAL || which == ITIMER_PROF ? ENOSYS : EINVAL, -1;
    return real_timer_call(0, now);
}
int setitimer(int which, const struct itimerval* to, struct itimerval* old) {
    const struct itimerval none = {};
    if (which != ITIMER_REAL) return errno = which == ITIMER_VIRTUAL || which == ITIMER_PROF ? ENOSYS : EINVAL, -1;
    if (!to) to = &none;
    if (!valid_timeval(to->it_interval) || !valid_timeval(to->it_value)) return errno = EINVAL, -1;
    return real_timer_call(to, old);
}
unsigned alarm(unsigned seconds) {
    const struct itimerval next = {.it_value = {.tv_sec = seconds}};
    struct itimerval old = {};
    setitimer(ITIMER_REAL, &next, &old);
    return (unsigned)old.it_value.tv_sec + (old.it_value.tv_usec ? 1 : 0);
}

// --- data ----------------------------------------------------------------------------

void* (*volatile __malloc_hook)(size_t, const void*);
void* (*volatile __realloc_hook)(void*, size_t, const void*);
void (*volatile __free_hook)(void*, const void*);
void* (*volatile __memalign_hook)(size_t, size_t, const void*);
int malloc_info(int options, FILE* f) {
    if (options) return errno = EINVAL, -1;
    fputs("<malloc version=\"scudo-1\">\n</malloc>\n", f);
    return 0;
}

// The Control Flow Integrity checks of libraries built with -fsanitize=cfi:
// "nothing known about this library" (an empty shadow) lets the call go on.
size_t __cfi_shadow_size(void) { return 0; }
void __cfi_slowpath(uint64_t type, void* p) { (void)type; (void)p; }
void __cfi_slowpath_diag(uint64_t type, void* p, void* data) { (void)type; (void)p; (void)data; }
