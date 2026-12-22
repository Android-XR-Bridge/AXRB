#pragma once

namespace axrb::hle {

// Where an app's windows go.
enum class DisplayKind {
    kAuto,      // the module's or profile's choice; a window without one
    kWindow,    // a desktop window with mouse and keyboard
    kHeadless,  // drawn off screen; input from a script, screenshots to files
    kNone,      // laid out but not drawn: the app shows itself elsewhere (a headset)
};

const char* display_kind_name(DisplayKind kind);
bool parse_display_kind(const char* text, DisplayKind& kind);

}  // namespace axrb::hle
