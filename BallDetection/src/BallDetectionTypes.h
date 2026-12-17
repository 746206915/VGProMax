#pragma once

#include <cstdint>
#include <functional>
#include <span>

namespace vg::balldetection {

struct FrameView {
    std::span<const std::uint16_t> pixels;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct Candidate {
    double x = 0.0;
    double y = 0.0;
    double radius = 0.0;
    double score = 0.0;
    double edgeRmsPx = 0.0;
    double edgeCoverage = 0.0;
    bool edgeRefined = false;
};

using Cancel = std::function<bool()>;
using Progress = std::function<void(float)>;

} // namespace vg::balldetection
