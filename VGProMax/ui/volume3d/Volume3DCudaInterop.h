#pragma once

#include "../../app/CudaVolume.h"

#include <array>
#include <cstdint>
#include <memory>
#include <stop_token>

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
namespace vg::volume3d::cuda {

struct DeviceId {
    std::array<char, 16> uuid{};
    std::array<char, 8> luid{};
    unsigned nodeMask = 0;
};

bool deviceId(int ordinal, DeviceId& id) noexcept;

// The caller owns the three NT handles. The imported image is never backed by
// Host staging. Retain this transfer (and its CUDA owner) until drain succeeds.
class Transfer {
public:
    virtual ~Transfer() = default;
    enum class Result { Ready, Cancelled, Failed };
    virtual Result copy(std::stop_token stop) noexcept = 0;
    virtual bool drain() noexcept = 0;
};

std::unique_ptr<Transfer> importImage(const app::CudaVolume& volume,
    void* memory, void* released, void* ready, std::uint64_t allocationBytes);

} // namespace vg::volume3d::cuda
#endif
