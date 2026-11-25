#pragma once
#include "ReconMath.h"
#include "ReconApi.h"
#include <array>

namespace recon {
// Internal derived geometry, not additional public input parameters.
struct Geometry {
    V3 source,axisPoint,axis,u,v,ray,origin,ex,ey,ez;
    double axisDistance,idealDistance,u0,v0,scale;
    uint32_t width,height,fftLength;
    size_t rawPixels,voxels;
    std::vector<float> lutCol,lutRow,weight;
    std::vector<std::array<double,12>> coefficients;
    explicit Geometry(const ReconParam& p);
};
}
