#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rb2::video {
inline std::atomic<bool> frame_generation{false};
inline std::atomic<bool> menu_open{false};
inline std::atomic<uint64_t> generated_frames{0};

// Scanout is RGBA8 or BGRA8. Average each channel independently. Retain
// the real frame in ordinary memory before Vulkan can reuse its image.
inline void blend_and_remember(uint8_t* middle, std::vector<uint8_t>& previous,
                               const uint8_t* current, size_t bytes) {
    if (middle && previous.size() == bytes) {
        for (size_t i = 0; i < bytes; ++i) {
            middle[i] = (unsigned(previous[i]) + unsigned(current[i]) + 1) >> 1;
        }
    }
    previous.resize(bytes);
    std::memcpy(previous.data(), current, bytes);
}
}
