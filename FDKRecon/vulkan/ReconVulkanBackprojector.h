#pragma once

#include "ReconApi.h"

#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace recon {

struct Geometry;

struct VulkanFailure : std::runtime_error {
    VulkanFailure(ReconResult result, const std::string& message)
        : std::runtime_error(message), result(result) {}
    ReconResult result;
};

class VulkanBackprojector {
public:
    explicit VulkanBackprojector(int physicalDeviceIndex);
    ~VulkanBackprojector();

    std::string_view deviceName() const noexcept;
    void configure(const ReconParam& parameters, const Geometry& geometry, bool subvoxelSupersampling = false);
    void begin();
    bool accumulate(std::span<const float> filtered, const std::array<float, 12>& coefficients,
                    const std::atomic<bool>& cancelled);
    bool read(float* output, float scale, const std::atomic<bool>& cancelled);
    void reset() noexcept;

private:
    struct Impl;
    const std::unique_ptr<Impl> impl_;
};

} // namespace recon
