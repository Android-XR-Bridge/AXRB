// inotify (src/file_watch.cpp) as an arm64 library that the runtime loads and
// runs. Linux is the measure: the same file is a program there,
//   g++ -std=c++17 -Wall -pthread inotify_test.cpp && ./a.out
// and has to pass. All changes here are made with system calls, whose events
// are there when the call returns; what others change is in tests/container
// (the app "watch").

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/looper.h>
#endif

namespace {

int failures = 0;

#define CHECK(condition)                                                            \
    do {                                                                            \
        if (!(condition)) {                                                         \
            ++failures;                                                             \
            printf("FAILED line %d: %s (errno %d)\n", __LINE__, #condition, errno); \
        }                                                                           \
    } while (0)

// One of the lists, in this order of events: Linux 6 reports an open file before
// it truncates it, the versions that Android runs on do it the other way round.
#define EVENTS(watcher, ...)                                                                     \
    do {                                                                                         \
        const std::string got = (watcher).text();                                                \
        const std::string wanted[] = {__VA_ARGS__};                                              \
        bool same = false;                                                                       \
        for (const std::string& text : wanted) same = same || got == text;                       \
        if (!same) {                                                                             \
            ++failures;                                                                          \
            printf("FAILED line %d: got  <%s>\n                 want <%s>\n", __LINE__, got.c_str(), wanted[0].c_str()); \
        }                                                                                        \
    } while (0)

std::string g_root;

std::string at(const std::string& name) { return g_root + "/" + name; }

int64_t now_ms() {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000ll + now.tv_nsec / 1000000;
}

std::string mask_text(uint32_t mask) {
    static const struct {
        uint32_t bit;
        const char* name;
    } names[] = {{IN_ACCESS, "ACCESS"}, {IN_MODIFY, "MODIFY"}, {IN_ATTRIB, "ATTRIB"}, {IN_CLOSE_WRITE, "CLOSE_WRITE"},
                 {IN_CLOSE_NOWRITE, "CLOSE_NOWRITE"}, {IN_OPEN, "OPEN"}, {IN_MOVED_FROM, "FROM"}, {IN_MOVED_TO, "TO"},
                 {IN_CREATE, "CREATE"}, {IN_DELETE, "DELETE"}, {IN_DELETE_SELF, "DELETE_SELF"}, {IN_MOVE_SELF, "MOVE_SELF"},
                 {IN_IGNORED, "IGNORED"}, {IN_Q_OVERFLOW, "OVERFLOW"}, {IN_ISDIR, "ISDIR"}};
    std::string out;
    for (const auto& n : names)
        if (mask & n.bit) {
            out += (out.empty() ? "" : "|") + std::string(n.name);
            mask &= ~n.bit;
        }
    if (mask) out += "|" + std::to_string(mask);
    return out;
}

// An inotify descriptor whose watches have a letter each.
struct Watcher {
    int fd;
    std::map<int, char> letters;
    std::map<uint32_t, int> cookies;

    explicit Watcher(int flags = IN_NONBLOCK | IN_CLOEXEC) : fd(inotify_init1(flags)) { CHECK(fd >= 0); }
    ~Watcher() { close(fd); }

    int add(char letter, const std::string& path, uint32_t mask) {
        const int wd = inotify_add_watch(fd, path.c_str(), mask);
        if (wd >= 0) letters[wd] = letter;
        return wd;
    }

    // What there is to read: "A CREATE name, A FROM old #1, ...".
    std::string text() {
        std::string out;
        alignas(inotify_event) char buffer[4096];
        for (;;) {
            const ssize_t got = read(fd, buffer, sizeof buffer);
            if (got <= 0) {
                if (got == 0 || errno != EAGAIN) out += " (read failed)";
                return out;
            }
            for (ssize_t i = 0; i < got;) {
                const auto* e = reinterpret_cast<const inotify_event*>(buffer + i);
                i += static_cast<ssize_t>(sizeof *e + e->len);
                out += out.empty() ? "" : ", ";
                out += (e->wd == -1 ? '-' : letters.count(e->wd) ? letters[e->wd] : '?');
                out += " " + mask_text(e->mask);
                if (e->len) out += std::string(" ") + e->name;
                if (e->cookie) {
                    if (!cookies.count(e->cookie)) {
                        const int number = static_cast<int>(cookies.size()) + 1;
                        cookies[e->cookie] = number;
                    }
                    out += " #" + std::to_string(cookies[e->cookie]);
                }
            }
        }
    }
};

void write_file(const std::string& name, const std::string& content = "text", int flags = O_WRONLY | O_CREAT | O_TRUNC) {
    const int fd = open(at(name).c_str(), flags | O_CLOEXEC, 0644);
    CHECK(fd >= 0);
    if (!content.empty()) CHECK(write(fd, content.data(), content.size()) == static_cast<ssize_t>(content.size()));
    close(fd);
}

void test_arguments() {
    CHECK(inotify_init1(0x10) == -1 && errno == EINVAL);
    int plain = inotify_init1(0), both = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    CHECK(plain >= 0 && both >= 0 && both != plain);
    CHECK((fcntl(plain, F_GETFD) & FD_CLOEXEC) == 0 && (fcntl(plain, F_GETFL) & O_NONBLOCK) == 0);
    CHECK((fcntl(both, F_GETFD) & FD_CLOEXEC) != 0 && (fcntl(both, F_GETFL) & O_NONBLOCK) != 0);
    char buffer[300];
    CHECK(read(both, buffer, sizeof buffer) == -1 && errno == EAGAIN);
    CHECK(write(both, "x", 1) == -1 && errno == EBADF);
    int waiting = -1;
    CHECK(ioctl(both, FIONREAD, &waiting) == 0 && waiting == 0);
    struct stat st;
    CHECK(fstat(both, &st) == 0);

    mkdir(at("args").c_str(), 0755);
    write_file("args/file");
    const std::string folder = at("args"), file = at("args/file");
    CHECK(inotify_add_watch(-1, folder.c_str(), IN_CREATE) == -1 && errno == EBADF);
    CHECK(inotify_add_watch(both, folder.c_str(), 0) == -1 && errno == EINVAL);
    CHECK(inotify_add_watch(both, at("args/none").c_str(), IN_CREATE) == -1 && errno == ENOENT);
    CHECK(inotify_add_watch(both, at("args/none/below").c_str(), IN_CREATE) == -1 && errno == ENOENT);
    CHECK(inotify_add_watch(both, "", IN_CREATE) == -1 && errno == ENOENT);
    CHECK(inotify_add_watch(both, reinterpret_cast<const char*>(16), IN_CREATE) == -1 && errno == EFAULT);
    CHECK(inotify_add_watch(both, file.c_str(), IN_MODIFY | IN_ONLYDIR) == -1 && errno == ENOTDIR);
    CHECK(inotify_add_watch(both, folder.c_str(), IN_MODIFY | IN_MASK_ADD | IN_MASK_CREATE) == -1 && errno == EINVAL);
    const int other = open(file.c_str(), O_RDONLY);
    CHECK(inotify_add_watch(other, folder.c_str(), IN_CREATE) == -1 && errno == EINVAL);
    CHECK(inotify_rm_watch(other, 1) == -1 && errno == EINVAL);
    close(other);
    CHECK(inotify_rm_watch(-1, 1) == -1 && errno == EBADF);
    CHECK(inotify_rm_watch(both, 1) == -1 && errno == EINVAL);

    const int first = inotify_add_watch(both, folder.c_str(), IN_CREATE | IN_ONLYDIR);
    const int second = inotify_add_watch(both, file.c_str(), IN_MODIFY);
    CHECK(first == 1 && second == 2);
    // The same place under other names is the same watch.
    CHECK(inotify_add_watch(both, (folder + "/").c_str(), IN_CREATE) == first);
    CHECK(inotify_add_watch(both, (folder + "/../args/.").c_str(), IN_CREATE) == first);
    CHECK(inotify_add_watch(both, folder.c_str(), IN_CREATE | IN_MASK_CREATE) == -1 && errno == EEXIST);
    // Another descriptor counts for itself.
    CHECK(inotify_add_watch(plain, folder.c_str(), IN_CREATE | IN_MASK_CREATE) == 1);
    // Numbers are not used again.
    CHECK(inotify_rm_watch(both, first) == 0 && inotify_rm_watch(both, first) == -1 && errno == EINVAL);
    CHECK(inotify_add_watch(both, folder.c_str(), IN_CREATE) == 3);
    // Relative to the current folder.
    char old[1000];
    CHECK(getcwd(old, sizeof old) && chdir(folder.c_str()) == 0);
    CHECK(inotify_add_watch(both, "file", IN_MODIFY) == second && inotify_add_watch(both, ".", IN_CREATE) == 3);
    CHECK(chdir(old) == 0);
    close(plain);
    close(both);
}

void test_folder() {
    mkdir(at("folder").c_str(), 0755);
    Watcher w;
    CHECK(w.add('A', at("folder"), IN_ALL_EVENTS) == 1);
    EVENTS(w, "");

    int fd = open(at("folder/a").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    EVENTS(w, "A CREATE a, A OPEN a");
    CHECK(write(fd, "one", 3) == 3 && write(fd, "two", 3) == 3);
    EVENTS(w, "A MODIFY a");  // equal events that follow each other are one
    CHECK(write(fd, "", 0) == 0);
    EVENTS(w, "");
    CHECK(fsync(fd) == 0);
    EVENTS(w, "");
    CHECK(pwrite(fd, "x", 1, 0) == 1 && ftruncate(fd, 5) == 0);
    EVENTS(w, "A MODIFY a");
    close(fd);
    EVENTS(w, "A CLOSE_WRITE a");

    fd = open(at("folder/a").c_str(), O_RDONLY);
    char buffer[100];
    CHECK(read(fd, buffer, sizeof buffer) == 5 && read(fd, buffer, sizeof buffer) == 0);
    CHECK(lseek(fd, 0, SEEK_SET) == 0 && pread(fd, buffer, 2, 1) == 2);
    const int copy = dup(fd);
    close(fd);
    EVENTS(w, "A OPEN a, A ACCESS a");
    close(copy);  // the file is closed with its last descriptor
    EVENTS(w, "A CLOSE_NOWRITE a");

    write_file("folder/a", "new");
    EVENTS(w, "A MODIFY a, A OPEN a, A MODIFY a, A CLOSE_WRITE a", "A OPEN a, A MODIFY a, A CLOSE_WRITE a");
    write_file("folder/a", "", O_WRONLY | O_APPEND);  // opened for writing, that is what counts
    EVENTS(w, "A OPEN a, A CLOSE_WRITE a");
    CHECK(truncate(at("folder/a").c_str(), 1) == 0);
    EVENTS(w, "A MODIFY a");
    CHECK(open(at("folder/none").c_str(), O_RDONLY) == -1 && open(at("folder/a").c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644) == -1);
    struct stat st;
    CHECK(stat(at("folder/a").c_str(), &st) == 0 && access(at("folder/a").c_str(), R_OK) == 0 && st.st_size == 1);
    EVENTS(w, "");
    CHECK(chmod(at("folder/a").c_str(), 0600) == 0);
    EVENTS(w, "A ATTRIB a");
    CHECK(utimensat(AT_FDCWD, at("folder/a").c_str(), nullptr, 0) == 0);
    EVENTS(w, "A ATTRIB a");

    // Open twice: what one descriptor wrote is no news when the other one is opened or closed.
    const int writer = open(at("folder/a").c_str(), O_RDWR);
    CHECK(write(writer, "1234", 4) == 4);
    EVENTS(w, "A OPEN a, A MODIFY a");
    fd = open(at("folder/a").c_str(), O_RDONLY);
    CHECK(read(fd, buffer, sizeof buffer) == 4);
    close(fd);
    usleep(50000);
    EVENTS(w, "A OPEN a, A ACCESS a, A CLOSE_NOWRITE a");
    CHECK(ftruncate(writer, 1) == 0);
    fd = open(at("folder/a").c_str(), O_WRONLY);
    close(fd);
    usleep(50000);
    EVENTS(w, "A MODIFY a, A OPEN a, A CLOSE_WRITE a");
    CHECK(read(writer, buffer, 1) == 0);
    close(writer);
    EVENTS(w, "A CLOSE_WRITE a");
    usleep(300000);
    EVENTS(w, "");

    // From one file to another in the kernel.
    const int in = open(at("folder/a").c_str(), O_RDONLY), out = open(at("folder/b").c_str(), O_WRONLY | O_CREAT, 0644);
    w.text();
    CHECK(sendfile(out, in, nullptr, 1) == 1);
    EVENTS(w, "A ACCESS a, A MODIFY b", "A MODIFY b, A ACCESS a");
    close(in);
    close(out);
    EVENTS(w, "A CLOSE_NOWRITE a, A CLOSE_WRITE b");

    CHECK(unlink(at("folder/b").c_str()) == 0);
    EVENTS(w, "A DELETE b");
    CHECK(mkdir(at("folder/sub").c_str(), 0755) == 0 && mkdir(at("folder/sub").c_str(), 0755) == -1);
    EVENTS(w, "A CREATE|ISDIR sub");
    write_file("folder/sub/inside");  // not in the folder itself
    EVENTS(w, "");
    CHECK(unlink(at("folder/sub/inside").c_str()) == 0);
    DIR* d = opendir(at("folder/sub").c_str());
    while (d && readdir(d)) {}
    closedir(d);
    EVENTS(w, "A OPEN|ISDIR sub, A ACCESS|ISDIR sub, A CLOSE_NOWRITE|ISDIR sub");
    d = opendir(at("folder").c_str());
    while (d && readdir(d)) {}
    closedir(d);
    EVENTS(w, "A OPEN|ISDIR, A ACCESS|ISDIR, A CLOSE_NOWRITE|ISDIR");
    CHECK(rmdir(at("folder/sub").c_str()) == 0);
    EVENTS(w, "A DELETE|ISDIR sub");

    // Names with any letters.
    const std::string name = std::string(40, 'n') + " \xc3\xa4 \xf0\x9f\x98\x80?*:";
    write_file("folder/" + name, "");
    unlink(at("folder/" + name).c_str());
    EVENTS(w, "A CREATE " + name + ", A OPEN " + name + ", A CLOSE_WRITE " + name + ", A DELETE " + name);
}

void test_file() {
    mkdir(at("file").c_str(), 0755);
    write_file("file/a");
    write_file("file/b");
    Watcher w;
    CHECK(w.add('F', at("file/a"), IN_ALL_EVENTS) == 1 && w.add('D', at("file"), IN_DELETE | IN_CREATE | IN_MOVE) == 2);
    write_file("file/a", "x", O_WRONLY);
    write_file("file/b", "x", O_WRONLY);
    EVENTS(w, "F OPEN, F MODIFY, F CLOSE_WRITE");
    // The watch goes with the file, not with the name.
    CHECK(rename(at("file/a").c_str(), at("file/c").c_str()) == 0);
    EVENTS(w, "D FROM a #1, D TO c #1, F MOVE_SELF");
    write_file("file/a", "x");
    EVENTS(w, "D CREATE a");
    write_file("file/c", "x", O_WRONLY);
    EVENTS(w, "F OPEN, F MODIFY, F CLOSE_WRITE");
    CHECK(unlink(at("file/c").c_str()) == 0);
    EVENTS(w, "F ATTRIB, D DELETE c, F DELETE_SELF, F IGNORED", "F ATTRIB, F DELETE_SELF, F IGNORED, D DELETE c");
    CHECK(inotify_rm_watch(w.fd, 1) == -1 && errno == EINVAL);
    // A file that another one replaces is gone too.
    CHECK(w.add('G', at("file/a"), IN_ALL_EVENTS) == 3);
    CHECK(rename(at("file/b").c_str(), at("file/a").c_str()) == 0);
    EVENTS(w, "D FROM b #2, D TO a #2, G ATTRIB, G DELETE_SELF, G IGNORED");
    write_file("file/a", "x");
    EVENTS(w, "");
    // Watched itself and in its folder: the folder's watch comes first.
    Watcher both;
    CHECK(both.add('F', at("file/a"), IN_MODIFY) == 1 && both.add('D', at("file"), IN_MODIFY) == 2);
    write_file("file/a", "x", O_WRONLY);
    EVENTS(both, "D MODIFY a, F MODIFY");
}

void test_moves() {
    for (const char* name : {"one", "two", "three", "one/sub", "one/sub/deep"}) mkdir(at(name).c_str(), 0755);
    Watcher w;
    CHECK(w.add('1', at("one"), IN_ALL_EVENTS & ~(IN_OPEN | IN_CLOSE | IN_ACCESS)) == 1 && w.add('2', at("two"), IN_MOVE | IN_CREATE | IN_DELETE | IN_MOVE_SELF) == 2);
    write_file("one/a", "");
    write_file("one/b", "");
    EVENTS(w, "1 CREATE a, 1 CREATE b");
    CHECK(rename(at("one/a").c_str(), at("one/b").c_str()) == 0);  // over another
    EVENTS(w, "1 FROM a #1, 1 TO b #1");
    CHECK(rename(at("one/b").c_str(), at("two/c").c_str()) == 0);
    EVENTS(w, "1 FROM b #2, 2 TO c #2");
    CHECK(rename(at("two/c").c_str(), at("three/c").c_str()) == 0);
    EVENTS(w, "2 FROM c #3");
    CHECK(rename(at("three/c").c_str(), at("two/d").c_str()) == 0);
    EVENTS(w, "2 TO d #4");
    CHECK(rename(at("two/d").c_str(), at("two/d").c_str()) == 0);
    CHECK(rename(at("two/none").c_str(), at("two/x").c_str()) == -1 && errno == ENOENT);
    EVENTS(w, "");
    // A folder, with a watch on it and one below: both stay with their folders.
    CHECK(w.add('S', at("one/sub"), IN_MOVE_SELF | IN_CREATE) == 3 && w.add('T', at("one/sub/deep"), IN_MOVE_SELF | IN_CREATE) == 4);
    CHECK(rename(at("one/sub").c_str(), at("two/moved").c_str()) == 0);
    EVENTS(w, "1 FROM|ISDIR sub #5, 2 TO|ISDIR moved #5, S MOVE_SELF");
    write_file("two/moved/x", "");
    write_file("two/moved/deep/y", "");
    EVENTS(w, "S CREATE x, T CREATE y");
    CHECK(inotify_add_watch(w.fd, at("two/moved/deep").c_str(), IN_CREATE) == 4);
    // Deleted folders.
    CHECK(w.add('T', at("two/moved/deep"), IN_ALL_EVENTS) == 4);
    unlink(at("two/moved/deep/y").c_str());
    CHECK(rmdir(at("two/moved/deep").c_str()) == 0);
    EVENTS(w, "T DELETE y, T DELETE_SELF, T IGNORED");
    CHECK(rmdir(at("two/moved").c_str()) == -1);  // not empty
    EVENTS(w, "");
}

void test_kinds() {
    mkdir(at("kinds").c_str(), 0755);
    write_file("kinds/a", "");
    Watcher w;
    // Only what was asked for.
    const int wd = w.add('A', at("kinds"), IN_CREATE);
    write_file("kinds/a");
    write_file("kinds/b");
    EVENTS(w, "A CREATE b");
    // A second call replaces the kinds, IN_MASK_ADD adds.
    CHECK(w.add('A', at("kinds"), IN_DELETE) == wd);
    write_file("kinds/c");
    unlink(at("kinds/c").c_str());
    EVENTS(w, "A DELETE c");
    CHECK(w.add('A', at("kinds"), IN_CREATE | IN_MASK_ADD) == wd);
    write_file("kinds/c");
    unlink(at("kinds/c").c_str());
    EVENTS(w, "A CREATE c, A DELETE c");
    // Removed: one last event, and no more.
    CHECK(inotify_rm_watch(w.fd, wd) == 0);
    write_file("kinds/d");
    EVENTS(w, "A IGNORED");
    // One event only.
    const int once = w.add('B', at("kinds"), IN_CREATE | IN_ONESHOT);
    CHECK(once == wd + 1);
    write_file("kinds/e");
    write_file("kinds/f");
    EVENTS(w, "B CREATE e, B IGNORED");
    CHECK(inotify_rm_watch(w.fd, once) == -1 && errno == EINVAL);
    // Two descriptors, each with all events.
    Watcher second;
    CHECK(w.add('C', at("kinds"), IN_CREATE) == once + 1 && second.add('D', at("kinds"), IN_CREATE | IN_DELETE) == 1);
    write_file("kinds/g");
    unlink(at("kinds/g").c_str());
    EVENTS(w, "C CREATE g");
    EVENTS(second, "D CREATE g, D DELETE g");
}

void test_reading() {
    mkdir(at("reading").c_str(), 0755);
    Watcher w;
    const int wd = w.add('A', at("reading"), IN_CREATE);
    write_file("reading/a", "");                     // 16 bytes of name
    write_file("reading/fifteen letters", "");       // 16
    write_file("reading/sixteen letters!", "");      // 32
    int waiting = 0;
    CHECK(ioctl(w.fd, FIONREAD, &waiting) == 0 && waiting == 3 * 16 + 16 + 16 + 32);
    alignas(inotify_event) char buffer[200];
    const auto* e = reinterpret_cast<const inotify_event*>(buffer);
    CHECK(read(w.fd, buffer, 31) == -1 && errno == EINVAL);
    memset(buffer, 1, sizeof buffer);
    CHECK(read(w.fd, buffer, 63) == 32);  // the second does not fit any more
    CHECK(e->wd == wd && e->mask == IN_CREATE && e->cookie == 0 && e->len == 16 && !strcmp(e->name, "a"));
    for (int i = 1; i < 16; ++i) CHECK(e->name[i] == 0);
    CHECK(buffer[32] == 1);
    CHECK(ioctl(w.fd, FIONREAD, &waiting) == 0 && waiting == 2 * 16 + 16 + 32);
    CHECK(read(w.fd, buffer, sizeof buffer) == 32 + 48 && !strcmp(e->name, "fifteen letters"));
    CHECK(reinterpret_cast<const inotify_event*>(buffer + 32)->len == 32);
    CHECK(read(w.fd, buffer, sizeof buffer) == -1 && errno == EAGAIN);
    write_file("reading/b", "");
    CHECK(read(w.fd, reinterpret_cast<void*>(16), 100) == -1 && errno == EFAULT);
}

void test_overflow() {
    int most = 16384;
    if (FILE* f = fopen("/proc/sys/fs/inotify/max_queued_events", "r")) {
        CHECK(fscanf(f, "%d", &most) == 1);
        fclose(f);
    }
    CHECK(most == 16384);
    mkdir(at("overflow").c_str(), 0755);
    write_file("overflow/a");
    write_file("overflow/b");
    Watcher w;
    w.add('A', at("overflow"), IN_MODIFY);
    const int a = open(at("overflow/a").c_str(), O_WRONLY), b = open(at("overflow/b").c_str(), O_WRONLY);
    for (int i = 0; i < most / 2 + 100; ++i) CHECK(write(a, "1", 1) == 1 && write(b, "1", 1) == 1);
    close(a);
    close(b);
    int events = 0, lost = 0, last = 0;
    alignas(inotify_event) char buffer[4096];
    for (ssize_t got; (got = read(w.fd, buffer, sizeof buffer)) > 0;)
        for (ssize_t i = 0; i < got;) {
            const auto* e = reinterpret_cast<const inotify_event*>(buffer + i);
            i += static_cast<ssize_t>(sizeof *e + e->len);
            ++events;
            if (e->mask == IN_Q_OVERFLOW && e->wd == -1 && e->len == 0) {
                ++lost;
                last = events;
            }
        }
    CHECK(events == most + 1 && lost == 1 && last == events);
    // It goes on afterwards.
    write_file("overflow/a", "x", O_WRONLY);
    EVENTS(w, "A MODIFY a");
}

void test_many() {
    mkdir(at("many").c_str(), 0755);
    Watcher w;
    std::vector<int> watches;
    for (int i = 0; i < 300; ++i) {
        const std::string name = "many/" + std::to_string(i);
        mkdir(at(name).c_str(), 0755);
        watches.push_back(w.add('m', at(name), IN_CREATE | IN_DELETE));
        CHECK(watches.back() == i + 1);
    }
    for (int i = 0; i < 300; i += 7) write_file("many/" + std::to_string(i) + "/" + std::to_string(i));
    alignas(inotify_event) char buffer[4096];
    int next = 0;
    for (ssize_t got; (got = read(w.fd, buffer, sizeof buffer)) > 0;)
        for (ssize_t i = 0; i < got;) {
            const auto* e = reinterpret_cast<const inotify_event*>(buffer + i);
            i += static_cast<ssize_t>(sizeof *e + e->len);
            CHECK(e->wd == watches[next] && e->mask == IN_CREATE && atoi(e->name) == next);
            next += 7;
        }
    CHECK(next >= 300);
}

struct Late {
    std::string name;
    pthread_t thread;
    explicit Late(const std::string& name) : name(name) {
        pthread_create(&thread, nullptr, [](void* p) -> void* {
            usleep(100 * 1000);
            write_file(static_cast<Late*>(p)->name, "");
            return nullptr;
        }, this);
    }
    ~Late() { pthread_join(thread, nullptr); }
};

void test_waiting() {
    mkdir(at("waiting").c_str(), 0755);
    Watcher w;
    w.add('A', at("waiting"), IN_CREATE);
    pollfd p{w.fd, POLLIN | POLLOUT, 0};
    CHECK(poll(&p, 1, 0) == 0);
    {
        Late late("waiting/poll");
        const int64_t start = now_ms();
        CHECK(poll(&p, 1, 5000) == 1 && p.revents == POLLIN);
        CHECK(now_ms() - start >= 90 && now_ms() - start < 3000);
        CHECK(poll(&p, 1, 5000) == 1);  // still there
    }
    EVENTS(w, "A CREATE poll");
    CHECK(poll(&p, 1, 0) == 0);

    fd_set set;
    FD_ZERO(&set);
    FD_SET(w.fd, &set);
    timeval limit{5, 0};
    {
        Late late("waiting/select");
        CHECK(select(w.fd + 1, &set, nullptr, nullptr, &limit) == 1 && FD_ISSET(w.fd, &set));
    }
    EVENTS(w, "A CREATE select");

    const int level = epoll_create1(0), edge = epoll_create1(0);
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.u64 = 7;
    CHECK(epoll_ctl(level, EPOLL_CTL_ADD, w.fd, &event) == 0);
    event.events = EPOLLIN | EPOLLET;
    CHECK(epoll_ctl(edge, EPOLL_CTL_ADD, w.fd, &event) == 0);
    epoll_event got[4];
    CHECK(epoll_wait(level, got, 4, 0) == 0 && epoll_wait(edge, got, 4, 0) == 0);
    {
        Late late("waiting/epoll");
        CHECK(epoll_wait(level, got, 4, 5000) == 1 && got[0].events == EPOLLIN && got[0].data.u64 == 7);
        CHECK(epoll_wait(edge, got, 4, 5000) == 1 && got[0].events == EPOLLIN);
    }
    CHECK(epoll_wait(level, got, 4, 0) == 1);  // nothing was read
#ifndef __ANDROID__  // the runtime's epoll reports it again for every kind of descriptor
    CHECK(epoll_wait(edge, got, 4, 50) == 0);  // nothing new
#endif
    EVENTS(w, "A CREATE epoll");
    CHECK(epoll_wait(level, got, 4, 0) == 0);
    {
        Late late("waiting/epoll again");
        CHECK(epoll_wait(edge, got, 4, 5000) == 1);
    }
    EVENTS(w, "A CREATE epoll again");
    close(level);
    close(edge);

#ifdef __ANDROID__
    ALooper* looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    std::string seen;
    struct Data {
        Watcher* watcher;
        std::string* seen;
    } data{&w, &seen};
    CHECK(ALooper_addFd(looper, w.fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, [](int, int, void* p) {
        auto* d = static_cast<Data*>(p);
        *d->seen += d->watcher->text();
        return 1;
    }, &data) == 1);
    CHECK(ALooper_pollOnce(0, nullptr, nullptr, nullptr) == ALOOPER_POLL_TIMEOUT);
    {
        Late late("waiting/looper");
        CHECK(ALooper_pollOnce(5000, nullptr, nullptr, nullptr) == ALOOPER_POLL_CALLBACK && seen == "A CREATE looper");
    }
    ALooper_removeFd(looper, w.fd);
#endif
}

struct Reader {
    int fd;
    ssize_t got = -2;
    int error = 0;
    std::atomic<bool> begun{false}, done{false};
    char buffer[300];
    pthread_t thread;
    explicit Reader(int fd) : fd(fd) {
        pthread_create(&thread, nullptr, [](void* p) -> void* {
            auto* r = static_cast<Reader*>(p);
            r->begun = true;
            r->got = read(r->fd, r->buffer, sizeof r->buffer);
            r->error = errno;
            r->done = true;
            return nullptr;
        }, this);
        while (!begun) usleep(1000);
        usleep(100 * 1000);
        CHECK(!done);
    }
};

void test_blocking() {
    mkdir(at("blocking").c_str(), 0755);
    const int fd = inotify_init();
    CHECK(inotify_add_watch(fd, at("blocking").c_str(), IN_CREATE) == 1);
    {
        Reader r(fd);
        write_file("blocking/a", "");
        pthread_join(r.thread, nullptr);
        CHECK(r.got == 32 && !strcmp(r.buffer + 16, "a"));
    }
    {
        // A signal ends the wait.
        struct sigaction action{};
        action.sa_handler = [](int) {};
        sigaction(SIGUSR1, &action, nullptr);
        Reader r(fd);
        pthread_kill(r.thread, SIGUSR1);
        pthread_join(r.thread, nullptr);
        CHECK(r.got == -1 && r.error == EINTR);
    }
    {
        // Closed meanwhile: who reads still has the file.
        Reader r(fd);
        close(fd);
        usleep(50 * 1000);
        CHECK(!r.done);
        write_file("blocking/b", "");
        pthread_join(r.thread, nullptr);
        CHECK(r.got == 32 && !strcmp(r.buffer + 16, "b"));
    }
}

// Several threads change files while others read and add and remove watches.
void test_threads() {
    mkdir(at("threads").c_str(), 0755);
    Watcher w;
    w.add('A', at("threads"), IN_CREATE | IN_DELETE | IN_CLOSE_WRITE);
    pthread_t threads[4];
    static std::atomic<int> number{0};
    number = 0;
    for (pthread_t& t : threads)
        pthread_create(&t, nullptr, [](void*) -> void* {
            const std::string name = "threads/" + std::to_string(number++);
            Watcher own;
            for (int i = 0; i < 100; ++i) {
                const int wd = own.add('B', at("threads"), IN_CREATE);
                write_file(name);
                unlink(at(name).c_str());
                inotify_rm_watch(own.fd, wd);
            }
            return nullptr;
        }, nullptr);
    std::map<std::string, int> seen;
    int64_t end = now_ms() + 20000;
    alignas(inotify_event) char buffer[4096];
    for (int total = 0; total < 4 * 100 * 3 && now_ms() < end;) {
        pollfd p{w.fd, POLLIN, 0};
        poll(&p, 1, 1000);
        const ssize_t got = read(w.fd, buffer, sizeof buffer);
        for (ssize_t i = 0; i < got;) {
            const auto* e = reinterpret_cast<const inotify_event*>(buffer + i);
            i += static_cast<ssize_t>(sizeof *e + e->len);
            ++seen[std::string(e->name) + " " + mask_text(e->mask)];
            ++total;
        }
    }
    for (pthread_t t : threads) pthread_join(t, nullptr);
    EVENTS(w, "");
    CHECK(seen.size() == 12);
    for (const auto& [what, times] : seen)
        if (times != 100) {
            ++failures;
            printf("FAILED: %s %d times\n", what.c_str(), times);
        }
}

void remove_all(const std::string& path) {
    if (DIR* d = opendir(path.c_str())) {
        while (const dirent* e = readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) remove_all(path + "/" + e->d_name);
        closedir(d);
    }
    if (unlink(path.c_str()) != 0) rmdir(path.c_str());
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_inotify_test() {
#ifdef __ANDROID__
    g_root = "/data/inotify-test";
#else
    g_root = "/tmp/inotify-test";
#endif
    remove_all(g_root);
    CHECK(mkdir(g_root.c_str(), 0755) == 0);
    test_arguments();
    test_folder();
    test_file();
    test_moves();
    test_kinds();
    test_reading();
    test_overflow();
    test_many();
    test_waiting();
    test_blocking();
    test_threads();
    remove_all(g_root);
    printf("inotify test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}

#ifndef __ANDROID__
int main() { return axrb_inotify_test(); }
#endif
