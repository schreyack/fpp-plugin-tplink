#pragma once

#include <cstdint>

namespace tplink {

// The state a light sender carries: the newest colour the sequence wants.
struct LightColour {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;

    bool operator==(LightColour const& other) const noexcept {
        return r == other.r && g == other.g && b == other.b;
    }
    bool operator!=(LightColour const& other) const noexcept {
        return !(*this == other);
    }
};

}  // namespace tplink
