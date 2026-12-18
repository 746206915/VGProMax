#pragma once

#include "../../FDKRecon/include/ReconApi.h"
#include "../app/CudaVolume.h"
#include "../mpr/MprInteractionGeometry.h"

namespace vg::recon_geometry {

using Rotation = mpr::interaction::Geometry::ObjectRotation;
using Vec3 = mpr::interaction::Vec3;

struct OutputPose {
    Vec3 offsetMm;
    Vec3 rotationDegrees;
};

inline Rotation scanRotation(const ReconParam& parameters) noexcept {
    return Rotation::fromEulerDegrees({parameters.AxisRotateX, parameters.AxisRotateY, 0});
}

inline Rotation outputGridRotation(const ReconParam& parameters) noexcept {
    return Rotation::fromEulerDegrees(
        {parameters.VoxelxRotate, parameters.VoxelyRotate, parameters.VoxelzRotate}) * scanRotation(parameters);
}

inline Rotation objectRotationForGrid(const ReconParam& parameters, Rotation baseGridRotation) noexcept {
    return baseGridRotation * outputGridRotation(parameters).inverse();
}

inline Rotation gridRotationForDisplayedBody(Rotation displayRotation, Rotation baseGridRotation) noexcept {
    return displayRotation.inverse() * baseGridRotation;
}

inline Vec3 outputCenter(const ReconParam& parameters) noexcept {
    return {static_cast<double>(parameters.AxisOffsetH) + parameters.VoxelxOffset,
            parameters.VoxelyOffset, parameters.VoxelzOffset};
}

inline OutputPose poseForGrid(Vec3 centerMm, Rotation gridRotation, const ReconParam& parameters) noexcept {
    return {centerMm - Vec3{parameters.AxisOffsetH, 0, 0},
            (gridRotation * scanRotation(parameters).inverse()).toEulerDegrees()};
}

inline app::VolumeGeometry describeOutputGeometry(const ReconParam& parameters) noexcept {
    const auto rotation = outputGridRotation(parameters);
    const auto axis = [&rotation](Vec3 basis) {
        const auto value = rotation.apply(basis);
        return std::array<double, 3>{value.x, value.y, value.z};
    };
    const auto center = outputCenter(parameters);
    return {{parameters.Rxn, parameters.Ryn, parameters.Rzn},
            {parameters.RxStep, parameters.RyStep, parameters.RzStep},
            {center.x, center.y, center.z},
            axis({1, 0, 0}), axis({0, 1, 0}), axis({0, 0, 1})};
}

} // namespace vg::recon_geometry
