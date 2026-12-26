#pragma once
// The texture code here runs in three places: the emulator's Vulkan layer, the
// ART-based direct mode and the HLE runtime. What is meant for the HLE runtime
// alone asks hle_textures(). It is off until that runtime turns it on, once,
// before its first Vulkan call (hle_main in direct/src/hle/runtime.cpp).
#include <atomic>

namespace axrb::texture {

inline std::atomic<bool> hle_textures_on{false};
inline void configure_hle_textures(bool on = true) { hle_textures_on.store(on); }
inline bool hle_textures() { return hle_textures_on.load(std::memory_order_relaxed); }

} // namespace axrb::texture
