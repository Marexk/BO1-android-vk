#pragma once

#include <array>
#include <algorithm>

namespace bo1::vk {
// Ordered exactly as GraphicsSettings. Only scale and bloom allocation
// change the render targets. Other changes are read at the frame boundary.
struct GraphicsOptions {
    enum Key {
        Scale, Lights, FrameCap, Fov, Particles, Normal, Specular, Reflection, Scroll, Baked, Models, Direct, Sky, Emissive, Fog, Bloom, Threshold, Spread, Rays, Film, Exposure, Saturation, Contrast, Vignette, Sharp, Debug, Cull, Count
    };
    std::array<int, Count> values{75, 6, 0, 59, 1, 1, 70, 55, 1, 85, 120, 85, 100, 100, 95, 50, 80, 140, 65, 1, 105, 80, 100, 20, 0, 0, 1};
    int operator[](Key key) const { return values[key]; }
    float gain(Key key) const { return values[key] * 0.01f; }
    bool rebuild(const GraphicsOptions& next) const {
        return values[Scale] != next[Scale] || bool(values[Bloom]) != bool(next[Bloom]);
    }
    void validate() {
        constexpr int lo[] = {35, 0, 0, 45, 0, 0, 0, 0, 0, 25, 30, 0, 0, 0, 0, 0, 20, 50, 0, 0, 40, 0, 60, 0, 0, 0, 0};
        constexpr int hi[] = {100, 12, 4, 90, 1, 1, 150, 150, 1, 180, 220, 200, 200, 200, 250, 150, 180, 250, 150, 1, 200, 170, 140, 100, 100, 5, 1};
        for (int i=0; i<Count; ++i) values[i]=std::max(lo[i],std::min(hi[i],values[i]));
    }
};
} // namespace bo1::vk
