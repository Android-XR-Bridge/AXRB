// Input for native code: AInputQueue, AInputEvent, AKeyEvent, AMotionEvent.

#include "libandroid_input.h"

#include "libandroid.h"
#include "libc.h"

#include "../log.h"

#include <deque>
#include <memory>
#include <mutex>

namespace axrb::hle {
using namespace linux_abi;
using libc::sys_raw;
using libc::u64;

struct InputQueueHle {
    std::mutex lock;
    std::deque<std::unique_ptr<NativeInputEvent>> waiting;
    std::vector<std::unique_ptr<NativeInputEvent>> given;  // to the app, until it finishes them
    int event_fd = -1;  // readable while events wait
    Looper* looper = nullptr;
};

namespace {

std::function<void(const NativeInputEvent&)> g_unhandled;

void AInputQueue_detachLooper_(InputQueueHle* q) {
    if (!q || !q->looper) return;
    looper_remove_fd(q->looper, q->event_fd);
    q->looper = nullptr;
}
void AInputQueue_attachLooper_(InputQueueHle* q, Looper* looper, int ident, uint64_t callback, uint64_t data) {
    if (!q || !looper) return;
    AInputQueue_detachLooper_(q);
    if (looper_add_fd(looper, q->event_fd, ident, 1 /* ALOOPER_EVENT_INPUT */, callback, data)) q->looper = looper;
}
int AInputQueue_hasEvents_(InputQueueHle* q) {
    if (!q) return -1;
    std::lock_guard<std::mutex> held(q->lock);
    return q->waiting.empty() ? 0 : 1;
}
int AInputQueue_getEvent_(InputQueueHle* q, uint64_t* out) {
    if (out) *out = 0;
    if (!q || !out) return -1;
    std::lock_guard<std::mutex> held(q->lock);
    if (q->waiting.empty()) return -11;  // -EAGAIN
    q->given.push_back(std::move(q->waiting.front()));
    q->waiting.pop_front();
    if (q->waiting.empty()) {
        uint64_t count;
        sys_raw(63, static_cast<u64>(q->event_fd), reinterpret_cast<u64>(&count), 8);
    }
    *out = reinterpret_cast<uint64_t>(q->given.back().get());
    return 0;
}
int AInputQueue_preDispatchEvent_(InputQueueHle*, NativeInputEvent*) { return 0; }  // no input method takes it first
void AInputQueue_finishEvent_(InputQueueHle* q, NativeInputEvent* event, int handled) {
    if (!q || !event) return;
    std::unique_ptr<NativeInputEvent> done;
    {
        std::lock_guard<std::mutex> held(q->lock);
        for (auto it = q->given.begin(); it != q->given.end(); ++it)
            if (it->get() == event) {
                done = std::move(*it);
                q->given.erase(it);
                break;
            }
    }
    if (done && !handled && done->type == 1 && g_unhandled) g_unhandled(*done);
}

#define EVENT_GETTER(type, name, value) \
    type name##_(const NativeInputEvent* e) { return e ? static_cast<type>(value) : type{}; }
EVENT_GETTER(int32_t, AInputEvent_getType, e->type)
EVENT_GETTER(int32_t, AInputEvent_getDeviceId, e->device)
EVENT_GETTER(int32_t, AInputEvent_getSource, e->source)
EVENT_GETTER(int32_t, AKeyEvent_getAction, e->action)
EVENT_GETTER(int32_t, AKeyEvent_getFlags, e->flags)
EVENT_GETTER(int32_t, AKeyEvent_getKeyCode, e->key_code)
EVENT_GETTER(int32_t, AKeyEvent_getScanCode, e->scan_code)
EVENT_GETTER(int32_t, AKeyEvent_getMetaState, e->meta)
EVENT_GETTER(int32_t, AKeyEvent_getRepeatCount, e->repeat)
EVENT_GETTER(int64_t, AKeyEvent_getDownTime, e->down_time)
EVENT_GETTER(int64_t, AKeyEvent_getEventTime, e->event_time)
EVENT_GETTER(int32_t, AMotionEvent_getAction, e->action)
EVENT_GETTER(int32_t, AMotionEvent_getFlags, e->flags)
EVENT_GETTER(int32_t, AMotionEvent_getMetaState, e->meta)
EVENT_GETTER(int32_t, AMotionEvent_getButtonState, 0)
EVENT_GETTER(int32_t, AMotionEvent_getEdgeFlags, 0)
EVENT_GETTER(int64_t, AMotionEvent_getDownTime, e->down_time)
EVENT_GETTER(int64_t, AMotionEvent_getEventTime, e->event_time)
EVENT_GETTER(uint64_t, AMotionEvent_getPointerCount, 1)
EVENT_GETTER(uint64_t, AMotionEvent_getHistorySize, 0)
EVENT_GETTER(float, AMotionEvent_getXOffset, e->x - e->raw_x)
EVENT_GETTER(float, AMotionEvent_getYOffset, e->y - e->raw_y)
EVENT_GETTER(float, AMotionEvent_getXPrecision, 1)
EVENT_GETTER(float, AMotionEvent_getYPrecision, 1)
#undef EVENT_GETTER

#define POINTER_GETTER(type, name, value) \
    type name##_(const NativeInputEvent* e, uint64_t pointer) { return e && pointer == 0 ? static_cast<type>(value) : type{}; }
POINTER_GETTER(int32_t, AMotionEvent_getPointerId, 0)
POINTER_GETTER(int32_t, AMotionEvent_getToolType, 1)  // a finger
POINTER_GETTER(float, AMotionEvent_getX, e->x)
POINTER_GETTER(float, AMotionEvent_getY, e->y)
POINTER_GETTER(float, AMotionEvent_getRawX, e->raw_x)
POINTER_GETTER(float, AMotionEvent_getRawY, e->raw_y)
POINTER_GETTER(float, AMotionEvent_getPressure, 1)
POINTER_GETTER(float, AMotionEvent_getSize, 0)
POINTER_GETTER(float, AMotionEvent_getTouchMajor, 0)
POINTER_GETTER(float, AMotionEvent_getTouchMinor, 0)
POINTER_GETTER(float, AMotionEvent_getToolMajor, 0)
POINTER_GETTER(float, AMotionEvent_getToolMinor, 0)
POINTER_GETTER(float, AMotionEvent_getOrientation, 0)
#undef POINTER_GETTER

// Events carry no history (getHistorySize is 0).
float no_history_(const NativeInputEvent*, uint64_t, uint64_t) { return 0; }
float no_axis_history_(const NativeInputEvent*, int32_t, uint64_t, uint64_t) { return 0; }
int64_t AMotionEvent_getHistoricalEventTime_(const NativeInputEvent* e, uint64_t) { return e ? e->event_time : 0; }

float AMotionEvent_getAxisValue_(const NativeInputEvent* e, int32_t axis, uint64_t pointer) {
    if (!e || pointer) return 0;
    switch (axis) {
        case 0: return e->x;
        case 1: return e->y;
        case 2: return 1;            // pressure
        case 9: return e->vscroll;
        default: return 0;
    }
}

}  // namespace

InputQueueHle* input_queue_new() {
    auto* q = new InputQueueHle();
    q->event_fd = static_cast<int>(sys_raw(19, 0, O_NONBLOCK_ | O_CLOEXEC_));
    return q;
}
void input_queue_delete(InputQueueHle* q) {
    if (!q) return;
    AInputQueue_detachLooper_(q);
    sys_raw(57, static_cast<u64>(q->event_fd));
    delete q;
}
void input_queue_send(InputQueueHle* q, const NativeInputEvent& event) {
    if (!q) return;
    std::lock_guard<std::mutex> held(q->lock);
    // A move replaces the one before it that nobody has read yet.
    if (event.type == 2 && event.action == 2 && !q->waiting.empty() && q->waiting.back()->type == 2 && q->waiting.back()->action == 2) {
        *q->waiting.back() = event;
        return;
    }
    q->waiting.push_back(std::make_unique<NativeInputEvent>(event));
    if (q->waiting.size() == 1) {
        const uint64_t one = 1;
        sys_raw(64, static_cast<u64>(q->event_fd), reinterpret_cast<u64>(&one), 8);
    }
}
void set_unhandled_key_handler(std::function<void(const NativeInputEvent&)> handler) { g_unhandled = std::move(handler); }

void register_libandroid_input(HostLibrary& lib) {
#define EXPORT(name) lib.fn<&name##_>(#name);
    EXPORT(AInputQueue_attachLooper)
    EXPORT(AInputQueue_detachLooper)
    EXPORT(AInputQueue_hasEvents)
    EXPORT(AInputQueue_getEvent)
    EXPORT(AInputQueue_preDispatchEvent)
    EXPORT(AInputQueue_finishEvent)
    EXPORT(AInputEvent_getType)
    EXPORT(AInputEvent_getDeviceId)
    EXPORT(AInputEvent_getSource)
    EXPORT(AKeyEvent_getAction)
    EXPORT(AKeyEvent_getFlags)
    EXPORT(AKeyEvent_getKeyCode)
    EXPORT(AKeyEvent_getScanCode)
    EXPORT(AKeyEvent_getMetaState)
    EXPORT(AKeyEvent_getRepeatCount)
    EXPORT(AKeyEvent_getDownTime)
    EXPORT(AKeyEvent_getEventTime)
    EXPORT(AMotionEvent_getAction)
    EXPORT(AMotionEvent_getFlags)
    EXPORT(AMotionEvent_getMetaState)
    EXPORT(AMotionEvent_getButtonState)
    EXPORT(AMotionEvent_getEdgeFlags)
    EXPORT(AMotionEvent_getDownTime)
    EXPORT(AMotionEvent_getEventTime)
    EXPORT(AMotionEvent_getPointerCount)
    EXPORT(AMotionEvent_getHistorySize)
    EXPORT(AMotionEvent_getXOffset)
    EXPORT(AMotionEvent_getYOffset)
    EXPORT(AMotionEvent_getXPrecision)
    EXPORT(AMotionEvent_getYPrecision)
    EXPORT(AMotionEvent_getPointerId)
    EXPORT(AMotionEvent_getToolType)
    EXPORT(AMotionEvent_getX)
    EXPORT(AMotionEvent_getY)
    EXPORT(AMotionEvent_getRawX)
    EXPORT(AMotionEvent_getRawY)
    EXPORT(AMotionEvent_getPressure)
    EXPORT(AMotionEvent_getSize)
    EXPORT(AMotionEvent_getTouchMajor)
    EXPORT(AMotionEvent_getTouchMinor)
    EXPORT(AMotionEvent_getToolMajor)
    EXPORT(AMotionEvent_getToolMinor)
    EXPORT(AMotionEvent_getOrientation)
    EXPORT(AMotionEvent_getAxisValue)
    EXPORT(AMotionEvent_getHistoricalEventTime)
    for (const char* name : {"X", "Y", "RawX", "RawY", "Pressure", "Size", "TouchMajor", "TouchMinor", "ToolMajor", "ToolMinor", "Orientation"})
        lib.fn<&no_history_>((std::string("AMotionEvent_getHistorical") + name).c_str());
    lib.fn<&no_axis_history_>("AMotionEvent_getHistoricalAxisValue");
#undef EXPORT
}

}  // namespace axrb::hle
