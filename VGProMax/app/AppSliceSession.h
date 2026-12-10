#pragma once

#include <QByteArray>
#include <QString>

#include "CudaVolume.h"
#include "../../VolumeSlice/include/SliceApi.h"
#include "../imaging/ScalarType.h"

struct RawVolumeData;

namespace vg::app {

class AppSliceSession final {
public:
    AppSliceSession() = default;
    ~AppSliceSession() noexcept;

    AppSliceSession(const AppSliceSession&) = delete;
    AppSliceSession& operator=(const AppSliceSession&) = delete;
    AppSliceSession(AppSliceSession&& other) noexcept;
    AppSliceSession& operator=(AppSliceSession&& other) noexcept;

    // Host bytes are shared read-only; do not write through an
    // already acquired mutable pointer. Non-owning bytes are copied at install.
    // Keep the previous session if the candidate cannot be installed.
    bool install(const RawVolumeData& volume, QString* error = nullptr);
    // Bind the real CUDA source; failure never installs a Host substitute.
    bool install(const CudaVolume& volume, QString* error = nullptr);
    // Synchronous Float32 output. Leave output intact on failure.
    bool extract(const ::SliceRequest& request, vg::imaging::SliceBuffer* output,
                 QString* error = nullptr) const;
    bool hasVolume() const noexcept { return handle_ != nullptr; }
    void clear() noexcept;
    void swap(AppSliceSession& other) noexcept;

private:
    QByteArray bytes_;
    CudaVolume cudaVolume_;
    SliceHandle* handle_ = nullptr;
};

} // namespace vg::app
