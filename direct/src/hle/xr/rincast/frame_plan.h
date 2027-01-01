#pragma once
// What a frame's layers become for the server: nothing, the application's own
// images (zero copy), or a composed picture and what is drawn into it. No
// graphics here: compositor.cpp carries the plan out, tests/rincast/
// client_test.cpp checks it.
//
// The composed picture has the poses and fields of view of the largest
// projection layer, which is then copied texel by texel. Everything else is
// drawn as it looks from there: quads and the like where they are, another
// projection layer turned by the difference of the orientations (as the
// picture at infinity it is without depth).

#include "poses.h"

#include <functional>
#include <string>
#include <vector>

namespace axrb::hle::rincast {

// What a plan has to know of a swapchain.
struct ChainView {
    uint32_t width = 0, height = 0, layers = 1, faces = 1;
    bool color = false;      // not a depth format
    bool drawable = false;   // it has an image that was released
    uint32_t bits = 0;       // the RcaxPixelFormat its texels are, bit for bit; 0: none
    enum class Shared {
        No,        // the server cannot have its current image
        Waiting,   // it will, as soon as it has answered
        Yes,
    } shared = Shared::No;
};

struct FrameInput {
    const XrCompositionLayerBaseHeader* const* layers = nullptr;
    uint32_t count = 0;
    // Null: no such swapchain.
    std::function<const ChainView*(XrSwapchain)> chain;
    // Where a space is in the stage at the frame's display time. `head`, if not
    // null, is where the frame has the head; VIEW spaces follow it.
    std::function<bool(XrSpace, const XrPosef* head, XrPosef* out)> space;
    RcaxConfig config{};
    XrView predicted[2]{};  // the eyes in the stage at the display time
    XrPosef eye_in_head[2] = {kIdentity, kIdentity};
    uint32_t max_size = 8192;  // of an image, in texels
};

struct Plan {
    enum class Kind { Nothing, Direct, Compose } kind = Kind::Nothing;
    XrPosef head = kIdentity;  // all poses are in the stage
    struct Eye {
        XrPosef pose = kIdentity;
        XrFovf fov{};
        // Direct, and Compose with `copy`: the part of the application's image.
        const ChainView* chain = nullptr;
        uint32_t layer = 0;
        XrRect2Di rect{};
    } eyes[2];
    // Compose: the size of an eye, and its layers from the back to the front.
    uint32_t width = 0, height = 0;
    bool copy = false;  // no drawing: the eyes' rectangles as they are
    struct Draw {
        uint32_t eye;
        const ChainView* chain;
        xrlayers::ShaderLayer shader;
    };
    std::vector<Draw> draws;
    std::vector<std::string> notes;  // what was left out and why
};

Plan plan_frame(const FrameInput& in);

// The head whose eyes are at `views`.
XrPosef head_of(const XrPosef (&views)[2], const XrPosef (&eye_in_head)[2]);

}  // namespace axrb::hle::rincast
