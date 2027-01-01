#pragma once
// When xrWaitFrame returns and which display time it promises, as arithmetic
// without a clock (tests/rincast/client_test.cpp).
//
// Frames start on a grid of the display's period; one that comes more than a
// period late starts the grid anew instead of running after it. It is the
// server's grid where that is known: the headset moves it so that frames arrive
// just before it needs them, and any fixed distance to it will do. The display
// time is a slot of the server's grid: the one a frame that is submitted a
// period after it began will be shown in. As the server's own answer jumps by
// a period somewhere in between, a slot once taken is kept until the server
// disagrees with it for some frames.

#include <algorithm>
#include <cstdint>

namespace axrb::hle::rincast {

class Pacer {
public:
    struct Frame {
        int64_t due = 0;      // begin then
        int64_t display = 0;  // for this time
        int64_t period = 0;
    };
    // `server_display`: RcaxTrackingState.predicted_display_time_ns as seen at
    // `seen`; 0: unknown.
    Frame next(int64_t now, int64_t period, int64_t server_display, int64_t seen) {
        period = std::max<int64_t>(period, 1);
        if (due_ < now - period) {
            due_ = now;
            display_ = 0;
        }
        due_ += period;
        if (server_display) due_ = slot(due_, server_display, period);  // by half a period at most
        const int64_t last = display_;
        if (server_display) {
            const int64_t submitted = std::max(due_, now) + period;
            const int64_t wanted = slot(submitted + (server_display - seen), server_display, period);
            display_ = last ? slot(last + period, server_display, period) : wanted;
            if (std::max(display_, wanted) - std::min(display_, wanted) >= period / 2) {
                if (++disagree_ >= kPatience || !last) display_ = wanted;
            } else {
                disagree_ = 0;
            }
            if (display_ == wanted) disagree_ = 0;
        } else {
            display_ = due_ + 2 * period;  // drawn for one, shown after the next
            disagree_ = 0;
        }
        if (last && display_ <= last) display_ = last + period;  // time goes on
        return {due_, display_, period};
    }

private:
    static constexpr int kPatience = 8;
    // The time of the grid through `origin` that is nearest to `time`.
    static int64_t slot(int64_t time, int64_t origin, int64_t period) {
        const int64_t d = time - origin;
        const int64_t n = d >= 0 ? (d + period / 2) / period : -((-d + period / 2) / period);
        return origin + n * period;
    }
    int64_t due_ = 0, display_ = 0;
    int disagree_ = 0;
};

}  // namespace axrb::hle::rincast
