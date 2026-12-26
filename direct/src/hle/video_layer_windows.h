#pragma once
// Shows decoded pictures the GPU still has (media::GpuPicture) in a window of
// their own beneath the views: no pixel of them passes through the CPU.
// Colours and scaling are those of the CPU's way (compose_rows in display.cpp),
// so that it does not show which of the two made a picture.

#include "../media_picture.h"

#include <windows.h>

#include <vector>

namespace axrb::hle {

// Whether pictures can be shown like that; false for good once it failed.
bool video_layers_work();
// Draws the picture `width` x `height` pixels large into `window`, which nobody
// else draws in. False: not possible (any more). Not on the window's own thread.
bool video_layer_show(HWND window, const media::Picture& picture, int width, int height);
// Lets go of a window, before it is destroyed. Null: of all.
void video_layer_close(HWND window);

// What video_layer_show draws, as pixels (tests).
bool video_layer_render(const media::Picture& picture, int width, int height, std::vector<uint32_t>& pixels);

}  // namespace axrb::hle
