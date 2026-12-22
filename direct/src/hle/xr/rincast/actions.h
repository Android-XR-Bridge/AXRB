#pragma once
// OpenXR's action system on the controllers of TRACKING_STATE. No locks and no
// session here: runtime.cpp holds its lock around every call.
//
// Every interaction profile whose components are in the table of actions.cpp
// works. Which one is "the current" one is the headset's own if the app has
// bindings for it, then Quest's Touch, then what else the app suggested.

#include "../rincast_axrb_bridge.h"

#include <openxr/openxr.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace axrb::hle::rincast {

class Paths {
public:
    XrResult from_string(const char* text, XrPath* out);
    XrPath of(const std::string& text);
    const std::string* text(XrPath path) const;  // null: no such path

private:
    std::vector<std::string> texts_{""};  // 0 is XR_NULL_PATH
    std::unordered_map<std::string, XrPath> ids_;
};

// Which hand a path is of: 0 left, 1 right, -1 neither.
int hand_of(const std::string& path);

struct ActionSet;
struct Action {
    XrActionType type = XR_ACTION_TYPE_BOOLEAN_INPUT;
    std::string name;
    ActionSet* set = nullptr;
    std::vector<XrPath> subaction_paths;
    bool hands[2] = {false, false};  // subaction paths it has

    // What it is bound to in the session's profile.
    struct Binding {
        int hand;
        int component;  // of actions.cpp's table
        XrPath path;
    };
    std::vector<Binding> bindings;
    // Its values at the last sync: of both hands together, of the left, of the right.
    struct State {
        bool active = false, changed = false;
        XrVector2f value{};  // x: also bool and float
        XrTime since = 0;
    };
    State states[3];
};
struct ActionSet {
    std::string name;
    uint32_t priority = 0;
    bool attached = false;
    std::vector<std::shared_ptr<Action>> actions;
};

// Where a pose action's space is.
struct PoseSource {
    int hand = -1;  // -1: nothing is bound
    bool aim = false;
};

class Actions {
public:
    explicit Actions(Paths& paths) : paths_(paths) {}

    XrResult suggest(XrPath profile, const XrActionSuggestedBinding* bindings, uint32_t count);
    // For a session: resolves the bindings of `sets`. Once per session.
    XrResult attach(const std::vector<std::shared_ptr<ActionSet>>& sets, uint32_t headset_model);
    void detach();
    bool attached() const { return attached_; }

    // `state` null: no input (the session is not focused, or nobody tracks).
    // True if a hand's current interaction profile changed.
    bool sync(const XrActiveActionSet* active, uint32_t count, const RcaxTrackingState* state, XrTime time);
    // Nothing is active until the next sync.
    void clear();

    // `subaction` null: both hands.
    XrResult state(const Action& action, XrActionType type, XrPath subaction, Action::State* out) const;
    XrResult pose_source(const Action& action, XrPath subaction, PoseSource* out) const;
    // Bit 0: left, bit 1: right.
    XrResult haptic_hands(const Action& action, XrPath subaction, uint32_t* out) const;
    std::vector<XrPath> bound_sources(const Action& action) const;
    XrResult current_profile(XrPath top_level, XrPath* out) const;
    std::string localized_name(XrPath source, XrInputSourceLocalizedNameFlags which) const;

private:
    XrResult slot(const Action& action, XrPath subaction, int* out) const;

    Paths& paths_;
    struct Suggestion {
        XrPath profile;
        std::vector<std::pair<XrAction, XrPath>> bindings;
    };
    std::vector<Suggestion> suggestions_;  // in the order the app made them
    std::vector<std::shared_ptr<ActionSet>> sets_;
    bool attached_ = false;
    XrPath profile_ = XR_NULL_PATH;  // that the bindings are of
    XrPath current_[2] = {XR_NULL_PATH, XR_NULL_PATH};
};

}  // namespace axrb::hle::rincast
