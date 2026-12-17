#pragma once

#include "../../mpr/MprInteractionGeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace vg::reconstruction_roi {

using mpr::interaction::Cross;
using mpr::interaction::Dot;
using mpr::interaction::Vec2;
using mpr::interaction::Vec3;
using mpr::interaction::VolumeGrid;

struct VolumePose {
    Vec3 centerMm;
    std::array<Vec3, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    std::optional<std::array<double, 3>> halfLengthsMm;
};

struct SliceImage {
    Vec3 centerOffsetMm;
    Vec3 columnAxis;
    Vec3 rowAxis;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    double spacingUmm = 0;
    double spacingVmm = 0;
};

struct SliceOutline {
    std::array<Vec2, 6> displayUv{};
    std::size_t count = 0;
};

inline constexpr std::array<std::array<std::size_t, 2>, 12> BoxEdges{{
    {0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}
}};

[[nodiscard]] inline std::array<Vec3, 8> boxCorners(const std::array<Vec3, 3>& halfAxes) noexcept {
    std::array<Vec3, 8> result{};
    for (std::size_t index = 0; index < result.size(); ++index)
        for (std::size_t axis = 0; axis < halfAxes.size(); ++axis)
            result[index] = result[index] + halfAxes[axis] * (index & (std::size_t{1} << axis) ? 1.0 : -1.0);
    return result;
}

[[nodiscard]] inline bool validPose(const VolumePose& pose) noexcept {
    constexpr double tolerance = 1e-5;
    if (!mpr::interaction::detail::finite(pose.centerMm)) return false;
    for (std::size_t axis = 0; axis < pose.axes.size(); ++axis) {
        const auto direction = pose.axes[axis];
        if (!mpr::interaction::detail::finite(direction) || std::abs(Dot(direction, direction) - 1.0) > tolerance)
            return false;
        for (std::size_t previous = 0; previous < axis; ++previous)
            if (std::abs(Dot(direction, pose.axes[previous])) > tolerance) return false;
    }
    if (pose.halfLengthsMm)
        for (const double halfLength : *pose.halfLengthsMm)
            if (!(halfLength > 0.0) || !std::isfinite(halfLength)) return false;
    return Dot(Cross(pose.axes[0], pose.axes[1]), pose.axes[2]) > 0.0;
}

[[nodiscard]] inline std::optional<SliceOutline> makeSliceOutline(const VolumeGrid& grid,
                                                                  const SliceImage& slice) noexcept {
    const double imageWidthMm = slice.width * slice.spacingUmm;
    const double imageHeightMm = slice.height * slice.spacingVmm;
    const Vec3 normal = Cross(slice.columnAxis, slice.rowAxis);
    if (!(imageWidthMm > 0 && imageHeightMm > 0) ||
        !std::isfinite(imageWidthMm) || !std::isfinite(imageHeightMm) ||
        !validPose({grid.center, grid.axes}) ||
        !validPose({slice.centerOffsetMm, {slice.columnAxis, slice.rowAxis, normal}}))
        return std::nullopt;

    std::array<Vec3, 3> halfAxes;
    double longest = 0;
    for (std::size_t axis = 0; axis < halfAxes.size(); ++axis) {
        const double halfLength = 0.5 * grid.sizeXYZ[axis] * grid.spacingMm[axis];
        if (!(halfLength > 0) || !std::isfinite(halfLength)) return std::nullopt;
        halfAxes[axis] = grid.axes[axis] * halfLength;
        longest = std::max(longest, halfLength);
    }
    const auto corners = boxCorners(halfAxes);
    const double epsilon = 64.0 * std::numeric_limits<double>::epsilon() * longest;
    const double planeOffset = Dot(slice.centerOffsetMm, normal);
    std::array<double, 8> distances{};
    for (std::size_t corner = 0; corner < corners.size(); ++corner) {
        const double distance = Dot(corners[corner], normal) - planeOffset;
        if (!std::isfinite(distance)) return std::nullopt;
        distances[corner] = std::abs(distance) <= epsilon ? 0.0 : distance;
    }

    std::array<Vec3, 8> crossings{};
    std::size_t count = 0;
    const auto add = [&](Vec3 point) {
        for (std::size_t index = 0; index < count; ++index) {
            const auto delta = crossings[index] - point;
            if (std::max({std::abs(delta.x), std::abs(delta.y), std::abs(delta.z)}) <= epsilon) return;
        }
        if (count < crossings.size()) crossings[count++] = point;
    };
    for (const auto& [first, second] : BoxEdges) {
        const double fromDistance = distances[first], toDistance = distances[second];
        if (fromDistance == 0.0) add(corners[first]);
        if (toDistance == 0.0) add(corners[second]);
        if ((fromDistance < 0.0 && toDistance > 0.0) || (fromDistance > 0.0 && toDistance < 0.0)) {
            const double fraction = fromDistance / (fromDistance - toDistance);
            add(corners[first] + (corners[second] - corners[first]) * fraction);
        }
    }

    SliceOutline result;
    if (count < 2 || count > result.displayUv.size()) return std::nullopt;
    Vec3 centroid{};
    const double weight = 1.0 / static_cast<double>(count);
    for (std::size_t index = 0; index < count; ++index)
        centroid = centroid + crossings[index] * weight;
    const auto angle = [&](Vec3 point) {
        const auto relative = point - centroid;
        return std::atan2(Dot(relative, slice.rowAxis), Dot(relative, slice.columnAxis));
    };
    std::sort(crossings.begin(), crossings.begin() + count,
              [&](Vec3 first, Vec3 second) { return angle(first) < angle(second); });
    for (std::size_t index = 0; index < count; ++index) {
        const auto relative = crossings[index] - slice.centerOffsetMm;
        const double displayU = 0.5 + Dot(relative, slice.columnAxis) / imageWidthMm;
        const double displayV = 0.5 - Dot(relative, slice.rowAxis) / imageHeightMm;
        if (!std::isfinite(displayU) || !std::isfinite(displayV)) return std::nullopt;
        result.displayUv[index] = {displayU, displayV};
    }
    result.count = count;
    return result;
}

} // namespace vg::reconstruction_roi
