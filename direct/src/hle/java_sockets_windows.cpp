// Socket.shutdownInput() and shutdownOutput(), and SocketChannel's, wake the
// threads that wait on the socket. On Linux, and so on Android, the kernel does
// that; the JDK's Windows natives leave a thread in read() until data comes and
// one in write() until the peer reads. So the runtime puts itself before the
// natives a thread waits in, which stay what does the work, and before
// Net.shutdown.

#include "java_sockets.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <iterator>
#include <mutex>

namespace axrb::hle {
namespace {

// A thread in one of the JDK's natives below.
struct Waiter {
    SOCKET socket;
    bool writes;
    OVERLAPPED* wait;         // what poll() waits with; null: a call that blocks
    bool shut = false;        // its direction was shut down meanwhile
    bool cancelled = false;   // the call was ended for another thread
    Waiter* previous = nullptr;
    Waiter* next = nullptr;
};

struct Bucket {
    std::mutex lock;
    Waiter* first = nullptr;
};
Bucket g_buckets[64];

jfieldID g_descriptor = nullptr;  // FileDescriptor.fd

// Ends the calls that block on `socket`, all of them: Windows cannot tell them
// apart. A read() that is cancelled has taken nothing and starts again, but
// what became of a write() is not known. (The bucket is locked.)
void cancel_calls(Bucket& bucket, SOCKET socket) {
    bool wanted = false;
    for (Waiter* w = bucket.first; w; w = w->next) {
        if (w->socket != socket || w->wait) continue;
        if (w->shut) wanted = true;
        else if (w->writes) return;  // when it is through (~Waiting)
    }
    if (!wanted) return;
    for (Waiter* w = bucket.first; w; w = w->next)
        if (w->socket == socket && !w->wait) w->cancelled = true;
    CancelIoEx(reinterpret_cast<HANDLE>(socket), nullptr);
}

class Waiting {
public:
    Waiting(SOCKET socket, bool writes, OVERLAPPED* wait = nullptr) : bucket_(g_buckets[(socket >> 2) % std::size(g_buckets)]), waiter_{socket, writes, wait} {
        std::lock_guard<std::mutex> held(bucket_.lock);
        waiter_.next = bucket_.first;
        if (bucket_.first) bucket_.first->previous = &waiter_;
        bucket_.first = &waiter_;
    }
    ~Waiting() {
        std::lock_guard<std::mutex> held(bucket_.lock);
        (waiter_.previous ? waiter_.previous->next : bucket_.first) = waiter_.next;
        if (waiter_.next) waiter_.next->previous = waiter_.previous;
        if (waiter_.writes) cancel_calls(bucket_, waiter_.socket);
    }
    Waiting(const Waiting&) = delete;
    Waiting& operator=(const Waiting&) = delete;
    bool shut() {
        std::lock_guard<std::mutex> held(bucket_.lock);
        return waiter_.shut;
    }
    // Whether the call that failed was only cancelled for another's sake.
    bool again() {
        std::lock_guard<std::mutex> held(bucket_.lock);
        const bool cancelled = waiter_.cancelled && !waiter_.shut;
        waiter_.cancelled = false;
        return cancelled;
    }

private:
    Bucket& bucket_;
    Waiter waiter_;
};

void wake(SOCKET socket, bool readers, bool writers) {
    Bucket& bucket = g_buckets[(socket >> 2) % std::size(g_buckets)];
    std::lock_guard<std::mutex> held(bucket.lock);
    for (Waiter* w = bucket.first; w; w = w->next) {
        if (w->socket != socket || !(w->writes ? writers : readers)) continue;
        w->shut = true;
        if (w->wait) CancelIoEx(reinterpret_cast<HANDLE>(socket), w->wait);
    }
    cancel_calls(bucket, socket);
}

// The JDK's own native method.
template <class F>
F* original(const char* name) {
    static const HMODULE nio = GetModuleHandleW(L"nio.dll");
    return nio ? reinterpret_cast<F*>(GetProcAddress(nio, name)) : nullptr;
}

SOCKET socket_of(JNIEnv* env, jobject descriptor) { return static_cast<SOCKET>(env->GetIntField(descriptor, g_descriptor)); }

struct Event {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Event() {
        if (handle) CloseHandle(handle);
    }
};

// A receive of nothing that is under way until there is something to read. It
// takes nothing, neither data nor an error.
int start_waiting(SOCKET socket, OVERLAPPED& wait, HANDLE event) {
    wait = {};
    wait.hEvent = event;
    WSABUF nothing{0, nullptr};
    DWORD flags = 0;
    return WSARecv(socket, &nothing, 1, nullptr, &flags, &wait, nullptr) == 0 ? 0 : WSAGetLastError();
}

bool input_is_shut(SOCKET socket) {
    thread_local Event event;
    OVERLAPPED wait;
    const int error = start_waiting(socket, wait, event.handle);
    if (error == WSA_IO_PENDING) {
        CancelIoEx(reinterpret_cast<HANDLE>(socket), &wait);
        WaitForSingleObject(event.handle, INFINITE);
    }
    return error == WSAESHUTDOWN;
}

constexpr jint kEnd = -1;                       // IOStatus.EOF
constexpr jint kPollIn = 0x0300, kPollOut = 0x0010;  // Net.POLLIN, Net.POLLOUT: Winsock's

template <class R, class... A>
R read_with(const char* name, JNIEnv* env, jclass cls, jobject descriptor, A... arguments) {
    static const auto read = original<R JNICALL(JNIEnv*, jclass, jobject, A...)>(name);
    const SOCKET socket = socket_of(env, descriptor);
    Waiting waiting(socket, false);
    for (;;) {
        const R result = read(env, cls, descriptor, arguments...);
        if (!env->ExceptionCheck()) return result;
        const jthrowable failure = env->ExceptionOccurred();
        env->ExceptionClear();
        if (waiting.shut() || input_is_shut(socket)) return kEnd;
        if (waiting.again()) continue;
        env->Throw(failure);
        return result;
    }
}

jint JNICALL read(JNIEnv* env, jclass cls, jobject descriptor, jlong address, jint length) {
    return read_with<jint>("Java_sun_nio_ch_SocketDispatcher_read0", env, cls, descriptor, address, length);
}
jlong JNICALL readv(JNIEnv* env, jclass cls, jobject descriptor, jlong address, jint count) {
    return read_with<jlong>("Java_sun_nio_ch_SocketDispatcher_readv0", env, cls, descriptor, address, count);
}
jint JNICALL write(JNIEnv* env, jclass cls, jobject descriptor, jlong address, jint length) {
    static const auto next = original<jint JNICALL(JNIEnv*, jclass, jobject, jlong, jint)>("Java_sun_nio_ch_SocketDispatcher_write0");
    Waiting waiting(socket_of(env, descriptor), true);
    return next(env, cls, descriptor, address, length);
}
jlong JNICALL writev(JNIEnv* env, jclass cls, jobject descriptor, jlong address, jint count) {
    static const auto next = original<jlong JNICALL(JNIEnv*, jclass, jobject, jlong, jint)>("Java_sun_nio_ch_SocketDispatcher_writev0");
    Waiting waiting(socket_of(env, descriptor), true);
    return next(env, cls, descriptor, address, count);
}

bool is_connected_stream(SOCKET socket) {
    int type = 0, size = sizeof type;
    sockaddr_storage peer;
    int length = sizeof peer;
    return getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &size) == 0 && type == SOCK_STREAM &&
           getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &length) == 0;
}

jint JNICALL poll(JNIEnv* env, jclass cls, jobject descriptor, jint events, jlong timeout) {
    static const auto next = original<jint JNICALL(JNIEnv*, jclass, jobject, jint, jlong)>("Java_sun_nio_ch_Net_poll");
    const SOCKET socket = socket_of(env, descriptor);
    if (timeout == 0 || (events != kPollIn && events != kPollOut) || !is_connected_stream(socket)) return next(env, cls, descriptor, events, timeout);
    if (events == kPollOut) {
        // A shutdown() just before this is not seen: who waits for room for
        // good tries again now and then.
        Waiting waiting(socket, true);
        const jint ready = next(env, cls, descriptor, events, timeout < 0 ? 500 : timeout);
        if (!waiting.shut()) return ready;
        env->ExceptionClear();
        return events;  // the write() that follows fails
    }
    thread_local Event event;
    if (!event.handle) return next(env, cls, descriptor, events, timeout);
    OVERLAPPED wait;
    Waiting waiting(socket, false, &wait);
    const int error = start_waiting(socket, wait, event.handle);
    if (error == 0 || error == WSAESHUTDOWN || error == WSAECONNRESET || error == WSAECONNABORTED) return events;  // read() has it, too
    if (error != WSA_IO_PENDING) return next(env, cls, descriptor, events, timeout);
    if (WaitForSingleObject(event.handle, timeout < 0 ? INFINITE : static_cast<DWORD>(std::min<jlong>(timeout, INFINITE - 1))) == WAIT_OBJECT_0) return events;
    CancelIoEx(reinterpret_cast<HANDLE>(socket), &wait);
    WaitForSingleObject(event.handle, INFINITE);
    return wait.Internal == static_cast<ULONG_PTR>(0xC0000120) ? 0 : events;  // STATUS_CANCELLED
}

void JNICALL shutdown(JNIEnv* env, jclass cls, jobject descriptor, jint how) {
    static const auto next = original<void JNICALL(JNIEnv*, jclass, jobject, jint)>("Java_sun_nio_ch_Net_shutdown");
    next(env, cls, descriptor, how);
    if (env->ExceptionCheck()) return;
    const SOCKET socket = socket_of(env, descriptor);
    wake(socket, how != SD_SEND, how != SD_RECEIVE);
    tell_selectors(env, static_cast<jlong>(socket), how != SD_SEND, how != SD_RECEIVE);
}

}  // namespace

bool register_socket_natives(JNIEnv* env) {
    const jclass descriptor = env->FindClass("java/io/FileDescriptor");
    const jclass net = env->FindClass("sun/nio/ch/Net");
    const jclass sockets = env->FindClass("sun/nio/ch/SocketDispatcher");
    if (descriptor) g_descriptor = env->GetFieldID(descriptor, "fd", "I");
    const auto method = [](const char* name, const char* signature, void* function) {
        return JNINativeMethod{const_cast<char*>(name), const_cast<char*>(signature), function};
    };
    const JNINativeMethod of_net[] = {
        method("shutdown", "(Ljava/io/FileDescriptor;I)V", (void*)&shutdown),
        method("poll", "(Ljava/io/FileDescriptor;IJ)I", (void*)&poll),
    };
    const JNINativeMethod of_sockets[] = {
        method("read0", "(Ljava/io/FileDescriptor;JI)I", (void*)&read),
        method("readv0", "(Ljava/io/FileDescriptor;JI)J", (void*)&readv),
        method("write0", "(Ljava/io/FileDescriptor;JI)I", (void*)&write),
        method("writev0", "(Ljava/io/FileDescriptor;JI)J", (void*)&writev),
    };
    if (g_descriptor && net && sockets && env->RegisterNatives(sockets, of_sockets, static_cast<jint>(std::size(of_sockets))) == JNI_OK &&
        env->RegisterNatives(net, of_net, static_cast<jint>(std::size(of_net))) == JNI_OK)
        return true;
    env->ExceptionClear();
    return false;
}

}  // namespace axrb::hle
