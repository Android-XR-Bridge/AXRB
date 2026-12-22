#include "actions.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace axrb::hle::rincast {

namespace {

enum class Kind : uint8_t {
    Press, Touch,                               // bit of buttons / touches
    Trigger, Squeeze, TrackpadForce,            // 0..1
    Stick, StickX, StickY, Pad, PadX, PadY,
    Grip, Aim,
    Haptic,
};
struct Component {
    const char* path;  // behind /user/hand/left
    Kind kind;
    uint32_t bit;
    const char* name;
};
// Every path with one meaning on these controllers, whatever profile it is of.
constexpr Component kComponents[] = {
    {"/input/trigger/value", Kind::Trigger, 0, "Trigger"},
    {"/input/trigger/click", Kind::Press, RCAX_BUTTON_TRIGGER, "Trigger"},
    {"/input/trigger/touch", Kind::Touch, RCAX_BUTTON_TRIGGER, "Trigger"},
    {"/input/trigger/proximity", Kind::Touch, RCAX_BUTTON_TRIGGER_PROXIMITY, "Trigger"},
    {"/input/trigger/proximity_fb", Kind::Touch, RCAX_BUTTON_TRIGGER_PROXIMITY, "Trigger"},
    {"/input/trigger/proximity_meta", Kind::Touch, RCAX_BUTTON_TRIGGER_PROXIMITY, "Trigger"},
    {"/input/select/click", Kind::Press, RCAX_BUTTON_TRIGGER, "Trigger"},
    {"/input/select/value", Kind::Trigger, 0, "Trigger"},
    {"/input/squeeze/value", Kind::Squeeze, 0, "Grip"},
    {"/input/squeeze/force", Kind::Squeeze, 0, "Grip"},
    {"/input/squeeze/click", Kind::Press, RCAX_BUTTON_SQUEEZE, "Grip"},
    {"/input/thumbstick", Kind::Stick, 0, "Thumbstick"},
    {"/input/thumbstick/x", Kind::StickX, 0, "Thumbstick"},
    {"/input/thumbstick/y", Kind::StickY, 0, "Thumbstick"},
    {"/input/thumbstick/click", Kind::Press, RCAX_BUTTON_THUMBSTICK, "Thumbstick"},
    {"/input/thumbstick/touch", Kind::Touch, RCAX_BUTTON_THUMBSTICK, "Thumbstick"},
    {"/input/trackpad", Kind::Pad, 0, "Touchpad"},
    {"/input/trackpad/x", Kind::PadX, 0, "Touchpad"},
    {"/input/trackpad/y", Kind::PadY, 0, "Touchpad"},
    {"/input/trackpad/force", Kind::TrackpadForce, 0, "Touchpad"},
    {"/input/trackpad/click", Kind::Press, RCAX_BUTTON_TRACKPAD, "Touchpad"},
    {"/input/trackpad/touch", Kind::Touch, RCAX_BUTTON_TRACKPAD, "Touchpad"},
    {"/input/x/click", Kind::Press, RCAX_BUTTON_PRIMARY, "X"},
    {"/input/x/touch", Kind::Touch, RCAX_BUTTON_PRIMARY, "X"},
    {"/input/a/click", Kind::Press, RCAX_BUTTON_PRIMARY, "A"},
    {"/input/a/touch", Kind::Touch, RCAX_BUTTON_PRIMARY, "A"},
    {"/input/y/click", Kind::Press, RCAX_BUTTON_SECONDARY, "Y"},
    {"/input/y/touch", Kind::Touch, RCAX_BUTTON_SECONDARY, "Y"},
    {"/input/b/click", Kind::Press, RCAX_BUTTON_SECONDARY, "B"},
    {"/input/b/touch", Kind::Touch, RCAX_BUTTON_SECONDARY, "B"},
    {"/input/menu/click", Kind::Press, RCAX_BUTTON_MENU, "Menu"},
    {"/input/system/click", Kind::Press, RCAX_BUTTON_SYSTEM, "System"},
    {"/input/home/click", Kind::Press, RCAX_BUTTON_SYSTEM, "Home"},
    {"/input/thumbrest/touch", Kind::Touch, RCAX_BUTTON_THUMBREST, "Thumb rest"},
    {"/input/thumb_fb/proximity_fb", Kind::Touch, RCAX_BUTTON_THUMB_PROXIMITY, "Thumb"},
    {"/input/thumb_meta/proximity_meta", Kind::Touch, RCAX_BUTTON_THUMB_PROXIMITY, "Thumb"},
    {"/input/thumb_resting_surfaces/proximity", Kind::Touch, RCAX_BUTTON_THUMB_PROXIMITY, "Thumb"},
    {"/input/grip/pose", Kind::Grip, 0, "Grip pose"},
    {"/input/palm_ext/pose", Kind::Grip, 0, "Palm pose"},
    {"/input/grip_surface/pose", Kind::Grip, 0, "Palm pose"},
    {"/input/aim/pose", Kind::Aim, 0, "Aim pose"},
    {"/output/haptic", Kind::Haptic, 0, "Vibration"},
};

// A path without a component means the one that fits the action.
int component_of(std::string path, XrActionType type) {
    const auto find = [](const std::string& p) {
        for (size_t i = 0; i < std::size(kComponents); ++i)
            if (p == kComponents[i].path) return static_cast<int>(i);
        return -1;
    };
    int found = find(path);
    const bool stick = found >= 0 && (kComponents[found].kind == Kind::Stick || kComponents[found].kind == Kind::Pad);
    if (found >= 0 && !(stick && type != XR_ACTION_TYPE_VECTOR2F_INPUT)) return found;
    if (stick) return find(path + "/click");  // a stick as a button
    const char* const guesses[] = {type == XR_ACTION_TYPE_POSE_INPUT ? "/pose" : type == XR_ACTION_TYPE_FLOAT_INPUT ? "/value" : "/click", "/value", "/click"};
    for (const char* g : guesses)
        if ((found = find(path + g)) >= 0) return found;
    return -1;
}

bool fits(Kind kind, XrActionType type) {
    switch (type) {
    case XR_ACTION_TYPE_POSE_INPUT: return kind == Kind::Grip || kind == Kind::Aim;
    case XR_ACTION_TYPE_VIBRATION_OUTPUT: return kind == Kind::Haptic;
    case XR_ACTION_TYPE_VECTOR2F_INPUT: return kind == Kind::Stick || kind == Kind::Pad;
    default: return kind != Kind::Grip && kind != Kind::Aim && kind != Kind::Haptic && kind != Kind::Stick && kind != Kind::Pad;
    }
}

XrVector2f value_of(const Component& c, const RcaxController& state) {
    const auto bit = [&](uint32_t mask) { return (mask & c.bit) != 0 ? 1.0f : 0.0f; };
    const auto axis = [](float v) { return std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f; };
    const auto amount = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    switch (c.kind) {
    case Kind::Press: return {bit(state.buttons), 0};
    case Kind::Touch: return {bit(state.touches), 0};
    case Kind::Trigger: return {amount(state.trigger), 0};
    case Kind::Squeeze: return {amount(state.squeeze), 0};
    case Kind::TrackpadForce: return {amount(state.trackpad_force), 0};
    case Kind::Stick: return {axis(state.thumbstick[0]), axis(state.thumbstick[1])};
    case Kind::StickX: return {axis(state.thumbstick[0]), 0};
    case Kind::StickY: return {axis(state.thumbstick[1]), 0};
    case Kind::Pad: return {axis(state.trackpad[0]), axis(state.trackpad[1])};
    case Kind::PadX: return {axis(state.trackpad[0]), 0};
    case Kind::PadY: return {axis(state.trackpad[1]), 0};
    default: return {};
    }
}

// "/input/trigger" of "/input/trigger/value": what action sets of different
// priorities compete for.
std::string_view source_of(const Component& c) {
    const std::string_view path = c.path;
    const size_t end = path.find('/', path.find('/', 1) + 1);
    return path.substr(0, end);
}

// The profiles of a headset's own controllers, best first.
std::vector<const char*> preferred_profiles(uint32_t model) {
    constexpr const char *touch = "/interaction_profiles/oculus/touch_controller", *simple = "/interaction_profiles/khr/simple_controller";
    constexpr const char *pro = "/interaction_profiles/facebook/touch_controller_pro", *pro_core = "/interaction_profiles/meta/touch_pro_controller";
    constexpr const char *plus = "/interaction_profiles/meta/touch_controller_plus", *plus_core = "/interaction_profiles/meta/touch_plus_controller";
    constexpr const char *quest_2 = "/interaction_profiles/meta/touch_controller_quest_2";
    constexpr const char *neo3 = "/interaction_profiles/bytedance/pico_neo3_controller", *pico4 = "/interaction_profiles/bytedance/pico4_controller";
    constexpr const char *ultra = "/interaction_profiles/bytedance/pico_ultra_controller_bd";
    switch (model) {
    case RCAX_HEADSET_QUEST_PRO: return {pro, pro_core, touch, plus, plus_core, simple};
    case RCAX_HEADSET_QUEST_3:
    case RCAX_HEADSET_QUEST_3S: return {plus, plus_core, touch, pro, pro_core, simple};
    case RCAX_HEADSET_PICO_NEO3: return {neo3, touch, pico4, simple};
    case RCAX_HEADSET_PICO_4: return {pico4, touch, neo3, simple};
    case RCAX_HEADSET_PICO_4_ULTRA: return {ultra, pico4, touch, neo3, simple};
    default: return {touch, quest_2, plus, plus_core, pro, pro_core, pico4, neo3, simple};
    }
}

}  // namespace

// --- paths ---------------------------------------------------------------------------

XrPath Paths::of(const std::string& text) {
    const auto it = ids_.find(text);
    if (it != ids_.end()) return it->second;
    texts_.push_back(text);
    return ids_[text] = texts_.size() - 1;
}
XrResult Paths::from_string(const char* text, XrPath* out) {
    if (!text || !out) return XR_ERROR_VALIDATION_FAILURE;
    const size_t n = strnlen(text, XR_MAX_PATH_LENGTH);
    if (n < 2 || n == XR_MAX_PATH_LENGTH || text[0] != '/' || text[n - 1] == '/') return XR_ERROR_PATH_FORMAT_INVALID;
    for (size_t i = 0; i < n; ++i) {
        const char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '/')) return XR_ERROR_PATH_FORMAT_INVALID;
        if (c == '/' && text[i + 1] == '/') return XR_ERROR_PATH_FORMAT_INVALID;
    }
    *out = of(text);
    return XR_SUCCESS;
}
const std::string* Paths::text(XrPath path) const { return path != XR_NULL_PATH && path < texts_.size() ? &texts_[path] : nullptr; }

int hand_of(const std::string& path) {
    const auto below = [&](std::string_view top) { return path.compare(0, top.size(), top) == 0 && (path.size() == top.size() || path[top.size()] == '/'); };
    return below("/user/hand/left") ? 0 : below("/user/hand/right") ? 1 : -1;
}

// --- bindings ------------------------------------------------------------------------

XrResult Actions::suggest(XrPath profile, const XrActionSuggestedBinding* bindings, uint32_t count) {
    if (attached_) return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
    const std::string* name = paths_.text(profile);
    if (!name) return XR_ERROR_PATH_INVALID;
    if (!count || !bindings) return XR_ERROR_VALIDATION_FAILURE;
    if (name->rfind("/interaction_profiles/", 0) != 0) return XR_ERROR_PATH_UNSUPPORTED;
    Suggestion s{profile, {}};
    for (uint32_t i = 0; i < count; ++i) {
        if (!paths_.text(bindings[i].binding)) return XR_ERROR_PATH_INVALID;
        s.bindings.emplace_back(bindings[i].action, bindings[i].binding);
    }
    const auto same = std::find_if(suggestions_.begin(), suggestions_.end(), [&](const Suggestion& o) { return o.profile == profile; });
    if (same != suggestions_.end()) *same = std::move(s);
    else suggestions_.push_back(std::move(s));
    return XR_SUCCESS;
}

XrResult Actions::attach(const std::vector<std::shared_ptr<ActionSet>>& sets, uint32_t headset_model) {
    if (attached_) return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
    sets_ = sets;
    attached_ = true;
    for (const auto& set : sets_) set->attached = true;
    const Suggestion* chosen = nullptr;
    for (const char* name : preferred_profiles(headset_model)) {
        for (const Suggestion& s : suggestions_)
            if (!chosen && *paths_.text(s.profile) == name) chosen = &s;
        if (chosen) break;
    }
    // Another controller's bindings, if they are for components there are.
    for (const Suggestion& s : suggestions_)
        for (const auto& [action, path] : s.bindings)
            if (!chosen && hand_of(*paths_.text(path)) >= 0) chosen = &s;
    profile_ = chosen ? chosen->profile : XR_NULL_PATH;
    for (const auto& set : sets_)
        for (const auto& action : set->actions) {
            action->bindings.clear();
            for (auto& s : action->states) s = {};
            if (!chosen) continue;
            for (const auto& [handle, path] : chosen->bindings) {
                if (reinterpret_cast<Action*>(handle) != action.get()) continue;
                const std::string& text = *paths_.text(path);
                const int hand = hand_of(text);
                if (hand < 0) continue;
                const int component = component_of(text.substr(hand ? sizeof "/user/hand/right" - 1 : sizeof "/user/hand/left" - 1), action->type);
                if (component < 0 || !fits(kComponents[component].kind, action->type)) continue;
                action->bindings.push_back({hand, component, path});
            }
        }
    return XR_SUCCESS;
}

void Actions::detach() {
    for (const auto& set : sets_) set->attached = false;
    sets_.clear();
    attached_ = false;
    profile_ = current_[0] = current_[1] = XR_NULL_PATH;
}

// --- values --------------------------------------------------------------------------

void Actions::clear() {
    for (const auto& set : sets_)
        for (const auto& action : set->actions)
            for (auto& s : action->states) s.active = s.changed = false, s.value = {};
}

bool Actions::sync(const XrActiveActionSet* active, uint32_t count, const RcaxTrackingState* state, XrTime time) {
    bool changed = false;
    bool present[2];
    for (int hand = 0; hand < 2; ++hand) {
        present[hand] = state && (state->controller[hand].flags & RCAX_CONTROLLER_ACTIVE);
        const XrPath now = present[hand] ? profile_ : XR_NULL_PATH;
        changed |= now != current_[hand];
        current_[hand] = now;
    }
    // Which hands each attached set is active for: a set may be named twice,
    // for one hand each.
    struct Use {
        const ActionSet* set;
        bool hands[2], both;
    };
    std::vector<Use> uses;
    for (const auto& set : sets_) {
        Use use{set.get(), {false, false}, false};
        for (uint32_t i = 0; i < count; ++i) {
            if (reinterpret_cast<ActionSet*>(active[i].actionSet) != set.get()) continue;
            const std::string* path = paths_.text(active[i].subactionPath);
            const int hand = path ? hand_of(*path) : -1;
            if (active[i].subactionPath == XR_NULL_PATH) use.hands[0] = use.hands[1] = use.both = true;
            else if (hand >= 0) use.hands[hand] = true;
        }
        uses.push_back(use);
    }
    // The highest priority that wants each source, where several sets do.
    struct Claim {
        int hand;
        std::string_view source;
        uint32_t priority;
    };
    std::vector<Claim> claims;
    if (std::any_of(sets_.begin(), sets_.end(), [&](const auto& s) { return s->priority != sets_.front()->priority; }))
        for (const Use& use : uses)
            for (const auto& action : use.set->actions)
                for (const Action::Binding& b : action->bindings) {
                    if (!use.hands[b.hand]) continue;
                    const std::string_view source = source_of(kComponents[b.component]);
                    const auto it = std::find_if(claims.begin(), claims.end(), [&](const Claim& c) { return c.hand == b.hand && c.source == source; });
                    if (it == claims.end()) claims.push_back({b.hand, source, use.set->priority});
                    else it->priority = std::max(it->priority, use.set->priority);
                }
    for (const Use& use : uses)
        for (const auto& action : use.set->actions) {
            Action::State next[3];
            for (const Action::Binding& b : action->bindings) {
                if (!use.hands[b.hand] || !present[b.hand]) continue;
                const Component& c = kComponents[b.component];
                if (std::any_of(claims.begin(), claims.end(), [&](const Claim& k) { return k.hand == b.hand && k.source == source_of(c) && k.priority > use.set->priority; })) continue;
                XrVector2f v = value_of(c, state->controller[b.hand]);
                for (int slot : {0, 1 + b.hand}) {
                    Action::State& s = next[slot];
                    // An analogue value as a button: with two thresholds, so
                    // that it does not flicker around one.
                    XrVector2f at = v;
                    if (action->type == XR_ACTION_TYPE_BOOLEAN_INPUT) at = {v.x >= (action->states[slot].value.x > 0 ? 0.45f : 0.55f) ? 1.0f : 0.0f, 0};
                    // Of several sources the one that is moved most.
                    if (!s.active || at.x * at.x + at.y * at.y > s.value.x * s.value.x + s.value.y * s.value.y) s.value = at;
                    s.active = true;
                }
            }
            for (int slot = 0; slot < 3; ++slot) {
                Action::State& s = action->states[slot];
                Action::State& n = next[slot];
                n.changed = n.active && s.active && (n.value.x != s.value.x || n.value.y != s.value.y);
                n.since = !n.active ? 0 : n.changed || !s.active ? time : s.since;
                s = n;
            }
        }
    return changed;
}

XrResult Actions::slot(const Action& action, XrPath subaction, int* out) const {
    if (!action.set || !action.set->attached) return XR_ERROR_ACTIONSET_NOT_ATTACHED;
    *out = 0;
    if (subaction == XR_NULL_PATH) return XR_SUCCESS;
    const std::string* text = paths_.text(subaction);
    if (!text) return XR_ERROR_PATH_INVALID;
    if (std::find(action.subaction_paths.begin(), action.subaction_paths.end(), subaction) == action.subaction_paths.end()) return XR_ERROR_PATH_UNSUPPORTED;
    const int hand = hand_of(*text);
    *out = hand < 0 ? 3 : 1 + hand;  // 3: a head or gamepad, which has nothing here
    return XR_SUCCESS;
}

XrResult Actions::state(const Action& action, XrActionType type, XrPath subaction, Action::State* out) const {
    int at;
    if (const XrResult r = slot(action, subaction, &at); r != XR_SUCCESS) return r;
    if (action.type != type) return XR_ERROR_ACTION_TYPE_MISMATCH;
    *out = at < 3 ? action.states[at] : Action::State{};
    return XR_SUCCESS;
}

XrResult Actions::pose_source(const Action& action, XrPath subaction, PoseSource* out) const {
    int at;
    if (const XrResult r = slot(action, subaction, &at); r != XR_SUCCESS) return r;
    if (action.type != XR_ACTION_TYPE_POSE_INPUT) return XR_ERROR_ACTION_TYPE_MISMATCH;
    *out = {};
    const Action::Binding* first = nullptr;
    for (const Action::Binding& b : action.bindings) {
        if (at && at != 1 + b.hand) continue;
        // One that is there before one that is not.
        if (!first || (!action.states[1 + first->hand].active && action.states[1 + b.hand].active)) first = &b;
    }
    if (first) *out = {first->hand, kComponents[first->component].kind == Kind::Aim};
    return XR_SUCCESS;
}

XrResult Actions::haptic_hands(const Action& action, XrPath subaction, uint32_t* out) const {
    int at;
    if (const XrResult r = slot(action, subaction, &at); r != XR_SUCCESS) return r;
    if (action.type != XR_ACTION_TYPE_VIBRATION_OUTPUT) return XR_ERROR_ACTION_TYPE_MISMATCH;
    *out = 0;
    for (const Action::Binding& b : action.bindings)
        if (!at || at == 1 + b.hand) *out |= 1u << b.hand;
    return XR_SUCCESS;
}

std::vector<XrPath> Actions::bound_sources(const Action& action) const {
    std::vector<XrPath> out;
    for (const Action::Binding& b : action.bindings)
        if (current_[b.hand] != XR_NULL_PATH || action.type == XR_ACTION_TYPE_VIBRATION_OUTPUT) out.push_back(b.path);
    return out;
}

XrResult Actions::current_profile(XrPath top_level, XrPath* out) const {
    const std::string* text = paths_.text(top_level);
    if (!text) return XR_ERROR_PATH_INVALID;
    if (!attached_) return XR_ERROR_ACTIONSET_NOT_ATTACHED;
    const int hand = hand_of(*text);
    if (hand < 0 && text->rfind("/user/", 0) != 0) return XR_ERROR_PATH_UNSUPPORTED;
    *out = hand < 0 ? XR_NULL_PATH : current_[hand];
    return XR_SUCCESS;
}

std::string Actions::localized_name(XrPath source, XrInputSourceLocalizedNameFlags which) const {
    const std::string* text = paths_.text(source);
    const int hand = text ? hand_of(*text) : -1;
    if (hand < 0) return {};
    std::string out;
    const auto part = [&](const std::string& p) { out += (out.empty() ? "" : " ") + p; };
    if (which & XR_INPUT_SOURCE_LOCALIZED_NAME_USER_PATH_BIT) part(hand ? "Right Hand" : "Left Hand");
    if (which & XR_INPUT_SOURCE_LOCALIZED_NAME_INTERACTION_PROFILE_BIT) part("Touch Controller");
    const size_t top = hand ? sizeof "/user/hand/right" - 1 : sizeof "/user/hand/left" - 1;
    if (which & XR_INPUT_SOURCE_LOCALIZED_NAME_COMPONENT_BIT)
        for (const Component& c : kComponents)
            if (text->compare(top, std::string::npos, c.path) == 0) part(c.name);
    return out;
}

}  // namespace axrb::hle::rincast
