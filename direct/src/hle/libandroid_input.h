#pragma once
// AInputQueue: input for native code (NativeActivity), filled by
// android.view.InputQueue on the main thread and read by the looper thread it
// is attached to.

#include <cstdint>
#include <functional>

namespace axrb::hle {

struct InputQueueHle;

struct NativeInputEvent {
    int32_t type = 0;  // AINPUT_EVENT_TYPE_KEY 1, _MOTION 2
    int32_t device = 0, source = 0, action = 0, flags = 0, meta = 0;
    int32_t key_code = 0, scan_code = 0, repeat = 0, unicode = 0;
    float x = 0, y = 0, raw_x = 0, raw_y = 0, vscroll = 0;
    int64_t down_time = 0, event_time = 0;  // ns
};

InputQueueHle* input_queue_new();
void input_queue_delete(InputQueueHle* queue);
void input_queue_send(InputQueueHle* queue, const NativeInputEvent& event);
// Called with key events the app finished without handling (any thread): the
// framework does what Android does with them, such as going back.
void set_unhandled_key_handler(std::function<void(const NativeInputEvent&)> handler);

}  // namespace axrb::hle
