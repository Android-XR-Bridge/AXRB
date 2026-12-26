// A Selector notices when a channel's own input or output was shut down, before
// select() or while it waits. On Linux, and so on Android, the channel is ready
// from then on, for reading (the end) or for writing (an error); Windows says
// nothing. So the runtime puts itself before the natives of the JDK's selector,
// notes what each one watches, and adds such channels to what select() finds.

#include "java_sockets.h"

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <mutex>
#include <unordered_map>

namespace axrb::hle {
namespace {

// The numbers in sun.nio.ch.WEPoll, and its struct epoll_event.
constexpr jint kAdd = 1, kModify = 2, kDelete = 3;
constexpr jint kIn = 1, kOut = 4, kOneShot = static_cast<jint>(1u << 31);
struct Event {
    jint events;
    jlong socket;
};
static_assert(sizeof(Event) == 16 && offsetof(Event, socket) == 8);

struct Selector {
    std::unordered_map<jlong, jint> watched;  // by socket: what it is asked about
    std::unordered_map<jlong, jint> shut;     // ... and what it is ready for since a shutdown
    bool called = false;                      // g_caller is among its sockets
};

std::mutex g_lock;  // for all of these, also while g_caller is added
auto& g_selectors = *new std::unordered_map<jlong, Selector>;  // (threads may still wait at exit)
std::atomic<bool> g_used{false};  // a channel was shut down; until then nothing is looked up
jlong g_caller = 0;               // a UDP socket: always ready for writing, so it wakes who watches it

using Control = jint JNICALL(JNIEnv*, jclass, jlong, jint, jlong, jint);
using Wait = jint JNICALL(JNIEnv*, jclass, jlong, jlong, jint, jint);
using Close = void JNICALL(JNIEnv*, jclass, jlong);
Control* g_control = nullptr;
Wait* g_wait = nullptr;
Close* g_close = nullptr;

// Whether a receive or send of nothing says that this direction was shut down.
// It neither waits nor takes anything.
bool is_shut(SOCKET socket, bool output, HANDLE event) {
    OVERLAPPED call{};
    call.hEvent = event;
    WSABUF nothing{0, nullptr};
    DWORD flags = 0;
    if ((output ? WSASend(socket, &nothing, 1, nullptr, 0, &call, nullptr) : WSARecv(socket, &nothing, 1, nullptr, &flags, &call, nullptr)) == 0) return false;
    const int error = WSAGetLastError();
    if (error == WSA_IO_PENDING) {
        CancelIoEx(reinterpret_cast<HANDLE>(socket), &call);
        WaitForSingleObject(event, INFINITE);
    }
    return error == WSAESHUTDOWN;
}

// What a socket that is only now watched is ready for.
jint already_shut(SOCKET socket) {
    int type = 0, size = sizeof type;
    if (getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &size) != 0 || type != SOCK_STREAM) return 0;
    static const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // (g_lock is held)
    if (!event) return 0;
    return (is_shut(socket, false, event) ? kIn : 0) | (is_shut(socket, true, event) ? kOut : 0);
}

// What the selector finds because of a shutdown, beside the `found` events, of
// which g_caller's is taken out. (g_lock is held.)
jint add_shut(JNIEnv* env, jclass cls, jlong handle, Selector& selector, Event* events, jint found, jint room) {
    if (selector.called) {
        for (jint i = 0; i < found; ++i) {
            if (events[i].socket != g_caller) continue;
            events[i] = events[--found];
            g_control(env, cls, handle, kDelete, g_caller, 0);
            selector.called = false;
            break;
        }
    }
    for (const auto& [socket, shut] : selector.shut) {
        const jint ready = shut & selector.watched[socket];
        if (!ready) continue;
        jint i = 0;
        while (i < found && events[i].socket != socket) ++i;
        if (i == room) break;  // the next select() has it
        if (i == found) events[found++] = {0, socket};
        events[i].events |= ready;
    }
    return found;
}

bool has_ready(const Selector& selector) {
    for (const auto& [socket, shut] : selector.shut)
        if (shut & selector.watched.at(socket)) return true;
    return false;
}

jint JNICALL control(JNIEnv* env, jclass cls, jlong handle, jint operation, jlong socket, jint events) {
    const jint error = g_control(env, cls, handle, operation, socket, events);
    if (events & kOneShot) return error;  // not a Selector's
    std::lock_guard<std::mutex> held(g_lock);
    if (operation == kDelete || error) {
        if (const auto s = g_selectors.find(handle); s != g_selectors.end() && operation == kDelete) {
            s->second.watched.erase(socket);
            s->second.shut.erase(socket);
        }
        return error;
    }
    Selector& selector = g_selectors[handle];
    selector.watched[socket] = events;
    if (operation == kAdd && g_used)  // it may have been shut down before
        if (const jint shut = already_shut(static_cast<SOCKET>(socket))) selector.shut[socket] = shut;
    return error;
}

jint JNICALL wait(JNIEnv* env, jclass cls, jlong handle, jlong events, jint room, jint timeout) {
    const ULONGLONG start = GetTickCount64();
    for (jint left = timeout;;) {
        if (g_used) {
            std::lock_guard<std::mutex> held(g_lock);
            const auto s = g_selectors.find(handle);
            if (s != g_selectors.end() && has_ready(s->second)) left = 0;
        }
        jint found = g_wait(env, cls, handle, events, room, left);
        if (found < 0 || !g_used) return found;
        const jint without = found;
        {
            std::lock_guard<std::mutex> held(g_lock);
            const auto s = g_selectors.find(handle);
            if (s != g_selectors.end()) found = add_shut(env, cls, handle, s->second, reinterpret_cast<Event*>(events), found, room);
        }
        if (found || !without || timeout == 0) return found;
        // It was called for a channel that it no longer watches.
        if (timeout > 0) left = static_cast<jint>(timeout - std::min<ULONGLONG>(GetTickCount64() - start, timeout));
        else left = timeout;
    }
}

void JNICALL close(JNIEnv* env, jclass cls, jlong handle) {
    {
        std::lock_guard<std::mutex> held(g_lock);
        g_selectors.erase(handle);
    }
    g_close(env, cls, handle);
}

}  // namespace

void tell_selectors(JNIEnv* env, jlong socket, bool input, bool output) {
    if (!g_control) return;
    const jint shut = (input ? kIn : 0) | (output ? kOut : 0);
    std::lock_guard<std::mutex> held(g_lock);
    g_used = true;
    for (auto& [handle, selector] : g_selectors) {
        const auto w = selector.watched.find(socket);
        if (w == selector.watched.end()) continue;
        selector.shut[socket] |= shut;
        if (!(w->second & shut) || selector.called) continue;
        if (!g_caller) {
            const SOCKET caller = ::socket(AF_INET, SOCK_DGRAM, 0);
            if (caller == INVALID_SOCKET) return;  // the next select() has it
            g_caller = static_cast<jlong>(caller);
        }
        selector.called = g_control(env, nullptr, handle, kAdd, g_caller, kOut | kOneShot) == 0;
    }
}

bool register_selector_natives(JNIEnv* env) {
    const jclass poll = env->FindClass("sun/nio/ch/WEPoll");
    const HMODULE nio = GetModuleHandleW(L"nio.dll");  // (the class has loaded it)
    if (!nio || !poll) {
        env->ExceptionClear();
        return false;
    }
    // The layout that this file relies on, from the JDK itself.
    const auto number = [&](const char* name) {
        const auto get = reinterpret_cast<jint(JNICALL*)(JNIEnv*, jclass)>(GetProcAddress(nio, name));
        return get ? get(env, poll) : -1;
    };
    const auto original_control = reinterpret_cast<Control*>(GetProcAddress(nio, "Java_sun_nio_ch_WEPoll_ctl"));
    g_wait = reinterpret_cast<Wait*>(GetProcAddress(nio, "Java_sun_nio_ch_WEPoll_wait"));
    g_close = reinterpret_cast<Close*>(GetProcAddress(nio, "Java_sun_nio_ch_WEPoll_close"));
    if (!original_control || !g_wait || !g_close || number("Java_sun_nio_ch_WEPoll_eventSize") != sizeof(Event) ||
        number("Java_sun_nio_ch_WEPoll_eventsOffset") != 0 || number("Java_sun_nio_ch_WEPoll_dataOffset") != offsetof(Event, socket))
        return false;
    const auto method = [](const char* name, const char* signature, void* function) {
        return JNINativeMethod{const_cast<char*>(name), const_cast<char*>(signature), function};
    };
    const JNINativeMethod methods[] = {
        method("ctl", "(JIJI)I", (void*)&control),
        method("wait", "(JJII)I", (void*)&wait),
        method("close", "(J)V", (void*)&close),
    };
    g_control = original_control;
    if (env->RegisterNatives(poll, methods, static_cast<jint>(std::size(methods))) == JNI_OK) return true;
    g_control = nullptr;
    env->ExceptionClear();
    return false;
}

}  // namespace axrb::hle
