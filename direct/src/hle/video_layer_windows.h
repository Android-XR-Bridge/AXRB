#pragma once
// Shows decoded pictures the GPU still has (media::GpuPicture) in a window of
// their own beneath the views: no pixel of them passes through the CPU.
// Colours and scaling are those of the CPU's way (compose_rows in display.cpp),
// so that it does not show which of the two made a picture.

#include "../media_picture.h"

#include <windows.h>

struct ID3D11Texture2D;

#include <vector>

namespace axrb::hle {

// Whether pictures can be shown like that; false for good once anything failed.
bool video_layers_work();
// And in this window, whose monitor may have another GPU.
bool video_layers_work_at(HWND window);
void video_layers_monitors_changed();
// `ok`, and without it no more pictures are shown like that: for the windows they need.
bool video_layers_need(const char* what, bool ok);
// Draws the picture `width` x `height` pixels large into `window`, which nobody
// else draws in. False: not possible (any more). Not on the window's own thread.
bool video_layer_show(HWND window, const media::Picture& picture, int width, int height);
// Draws it into a texture of the decoders' device.
bool video_layer_draw(const media::Picture& picture, ID3D11Texture2D* target, int width, int height);
// Lets go of a window, before it is destroyed. Null: of all.
void video_layer_close(HWND window);

// What video_layer_show draws, as pixels (tests).
bool video_layer_render(const media::Picture& picture, int width, int height, std::vector<uint32_t>& pixels);

}  // namespace axrb::hle
