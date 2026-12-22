// The frame grid of xrWaitFrame in the headless runtime (nullxr.cpp), as
// arithmetic on performance counter ticks without a clock: which tick a frame
// is due at, when the grid starts over, and whether a frame seen from outside
// the runtime is one the grid allows. nullxr_test.cpp holds the runtime to it.
#pragma once

#include <algorithm>
#include <cstdint>

namespace frame_pacing {

// Ticks between two frames at a refresh rate.
inline int64_t period_ticks(int64_t frequency, float refresh) {
    return std::max<int64_t>(static_cast<int64_t>(static_cast<double>(frequency) / refresh), 1);
}

struct Slot {
    int64_t due;   // the tick the frame waits for
    bool rebased;  // the grid started over at now
};
// The next frame of a grid whose last frame was due at next_frame. A caller
// up to one period late stays on the grid and catches up; one later than that
// missed a frame, and the grid starts over at now rather than hand out frames
// that are already past.
inline Slot next_slot(int64_t& next_frame, int64_t now, int64_t period) {
    const bool rebased = next_frame < now - period;
    if (rebased) next_frame = now;
    next_frame += period;
    return {next_frame, rebased};
}

// One frame as its caller saw it: the tick it and the frame before it were due
// at, and the counter right before and right after the call that waited for it.
struct Observed {
    int64_t previous_due, due, entered, returned;
};
enum class Step {
    on_grid,  // one period after the frame before
    rebased,  // the grid started over, and the call came late enough for that
    wrong,    // nothing next_slot would do for a now within the call
};
// slack is what the ticks of an observation may be off by, from the caller's
// conversion of display times.
inline Step classify(const Observed& o, int64_t period, int64_t slack = 0) {
    const int64_t step = o.due - o.previous_due;
    if (step >= period - slack && step <= period + slack)
        // Staying on the grid takes a now no more than one period past the last frame.
        return o.previous_due + slack >= o.entered - period ? Step::on_grid : Step::wrong;
    const int64_t origin = o.due - period;  // the now the grid started over at
    if (origin + slack < o.entered || origin - slack > o.returned) return Step::wrong;
    if (o.previous_due - slack >= origin - period) return Step::wrong;  // it was not late
    return Step::rebased;
}

}  // namespace frame_pacing
