#pragma once

#include "../imaging/ScalarType.h"

#include <array>
#include <cstdint>
#include <memory>
#include <utility>

class ReconTask;

namespace vg::app {

struct VolumeGeometry {
    std::array<std::uint32_t, 3> sizeXYZ{};
    std::array<double, 3> spacingMm{};
    std::array<double, 3> centerMm{};
    std::array<double, 3> axisX{};
    std::array<double, 3> axisY{};
    std::array<double, 3> axisZ{};
};

struct CudaVolumeView {
    VolumeGeometry geometry;
    vg::imaging::ScalarType scalarType = vg::imaging::ScalarType::Float32;
    std::uint64_t deviceAddress = 0; // Borrowed linear CUDA allocation, X fastest.
    std::uint64_t byteLength = 0;
    int deviceOrdinal = -1;
    void* context = nullptr; // The actual allocation's borrowed CUcontext.
};

// An ownership token, not a host volume. Successful publication means the
// producer stream has completed. A consumer must keep a token until after its
// last GPU read completes AND its SliceHandle / interop borrow is destroyed.
// Neither the device address nor context may be freed, reset, or used alone.
class CudaVolume final {
public:
    CudaVolume() noexcept = default;
    explicit operator bool() const noexcept { return view_ != nullptr; }
    const CudaVolumeView* view() const & noexcept { return view_.get(); }
    const CudaVolumeView* view() const && = delete;
    void reset() noexcept { view_.reset(); }

private:
    friend class ::ReconTask;
    explicit CudaVolume(std::shared_ptr<const CudaVolumeView> view) noexcept : view_(std::move(view)) {}
    std::shared_ptr<const CudaVolumeView> view_;
};

} // namespace vg::app
