#pragma once
// Mixed reality on a PC runtime that lacks Meta's extensions for it: passthrough,
// anchors and the scene model. Only for apps whose manifest asks for them.
//
// Passthrough is the PC's own see-through picture where the runtime has the
// blend mode for it, otherwise a plain backdrop. Anchors are poses in the stage
// space, kept with the app's data. The scene is an empty room of the size of
// the play area.
//
// From the OpenXR specification (registry.khronos.org/OpenXR/specs/1.1):
// XR_FB_passthrough, XR_FB_triangle_mesh, XR_FB_passthrough_keyboard_hands,
// XR_META_passthrough_preferences, _color_lut and _layer_resumed_event;
// XR_FB_spatial_entity, _query, _storage, _storage_batch and _container,
// XR_FB_scene, XR_FB_scene_capture, XR_META_spatial_entity_discovery,
// _persistence and _mesh; and from Meta's list of labels
// (developers.meta.com, "Scene API Reference").

#include "xr_frame.h"

#include <openxr/openxr.h>

#include <functional>

namespace axrb::hle::xrmixed {

// What the running app's manifest asks for.
struct Wish {
    bool passthrough = false, passthrough_required = false;
    bool anchors = false, scene = false;
};
const Wish& wish();

using Command = uint64_t (*)(const uint64_t* a);
// The command as it is here; null: none of these extensions'.
Command command(const char* name);

// An instance with these extensions emulated; null when it ends.
void begin(XrInstance instance, bool resumed_events);
void session_ended();
void space_destroyed(XrSpace space);
// Fills in what the system answers about these features.
void report(XrInstance instance, XrSystemId system, void* chain, const xrframe::Emulation& emulation);
// Our own events, ahead of the PC runtime's.
bool poll(XrEventDataBuffer* out);
// Whether the PC's runtime can show the surroundings.
bool see_through(XrInstance instance, XrSystemId system);

// The frame without passthrough layers, which the PC's runtime does not know.
// `backdrop`: it wants one, as there is no see-through picture. The result is
// valid until this thread's next call.
const XrFrameEndInfo* prepare(const XrFrameEndInfo* info, bool* backdrop);
// AXRB_XR_PASSTHROUGH_COLOR=rrggbb: the backdrop, for headset software that
// shows its cameras in place of one colour.
XrColor4f backdrop_color();

}  // namespace axrb::hle::xrmixed
