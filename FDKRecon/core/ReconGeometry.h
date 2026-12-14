#pragma once
#include "ReconMath.h"
#include "ReconApi.h"
#include <array>

namespace recon {
// Internal derived geometry, not additional public input parameters.
struct Geometry {
    uint32_t width,height,fftLength;
    size_t rawPixels,voxels;
    std::vector<float> lutCol,lutRow,weight;
    std::vector<float> parkerWeights;
    bool parkerEnabled = false;
    // Only the remap/LUT builder operates on the original double geometry.
    // Both backprojection backends use these same Float32 values.
    float axisDistance,idealDistance,u0,v0,px,py,scale;
    std::vector<std::array<float,12>> coefficients;
    explicit Geometry(const ReconParam& p,bool enableParkerWeighting=false);
};
}
