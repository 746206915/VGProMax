#pragma once

#include "../imaging/RawData.h"

#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace vg::app {

class AppVolumeLoadJob;

// One immutable, native-endian, tightly packed stack used by preview and FDK.
// Keep its Owner alive while using any borrowed span. No mutable QByteArray escapes.
class AppProjectionInput final {
public:
    // Borrowed view used by pages and controllers. MainWindow owns the object
    // through Owner and must keep it alive until every borrower has detached.
    using Ptr = const AppProjectionInput*;
    using Owner = std::unique_ptr<const AppProjectionInput>;
    using Range = std::pair<double, double>;

    // Type-erased owner for a file mapping. The projection owns this object;
    // callers only borrow the mapped span returned by bytes()/frame().
    struct Mapping {
        virtual ~Mapping() = default;
    };

    // Transfer an application-owned QByteArray without copying pixels. Do not
    // retain a pointer acquired through data() before transferring ownership.
    // In particular a fromRawData() buffer does not own its bytes and is rejected.
    static Owner fromOwned(RawVolumeData&& data, QString* error = nullptr) {
        if (!IsSupportedImportScalarType(data.type)) {
            if (error) *error = QStringLiteral("投影数据类型不受支持。32 位数据仅支持 Float32。");
            return {};
        }
        const auto size = static_cast<std::size_t>(data.bytes.size());
        if (!size || data.bytes.capacity() <= 0 || payloadBytes(data) != size) {
            if (error) *error = QStringLiteral("投影必须持有尺寸匹配的连续数据，不能引用外部缓冲区。");
            return {};
        }
        if (error) error->clear();
        return Owner(new AppProjectionInput(std::move(data)));
    }

    std::uint32_t width() const noexcept { return data_.width; }
    std::uint32_t height() const noexcept { return data_.height; }
    std::uint32_t depth() const noexcept { return data_.depth; }
    RawScalarType type() const noexcept { return data_.type; }
    const QString& sourcePath() const noexcept { return data_.sourcePath; }
    bool sourceBigEndian() const noexcept { return data_.sourceBigEndian; }
    // Preview aspect-ratio inputs, not FDK calibration. For uncalibrated RAW
    // projections (1,1) is a unitless square-pixel ratio, not a millimetre pitch.
    double pixelSpacingX() const noexcept { return data_.spacingX; }
    double pixelSpacingY() const noexcept { return data_.spacingY; }
    std::optional<Range> mappedRange() const noexcept { return mappedRange_; }

    std::span<const char> bytes() const noexcept {
        return mapping_ ? mapped_ : std::span<const char>(data_.bytes.constData(),
                                                         static_cast<std::size_t>(data_.bytes.size()));
    }

    std::span<const char> frame(std::size_t index) const noexcept {
        if (index >= depth()) return {};
        const auto stack = bytes();
        const std::size_t stride = stack.size() / depth();
        return stack.subspan(index * stride, stride);
    }

    std::span<const std::uint16_t> uint16Pixels() const noexcept {
        const auto data = bytes();
        if (type() != RawScalarType::UInt16 ||
            reinterpret_cast<std::uintptr_t>(data.data()) % alignof(std::uint16_t)) return {};
        return {reinterpret_cast<const std::uint16_t*>(data.data()), data.size() / sizeof(std::uint16_t)};
    }

private:
    friend class AppVolumeLoadJob;

    static std::size_t payloadBytes(const RawVolumeData& data) noexcept {
        const std::size_t scalar = vg::imaging::ScalarTypeSize(data.type);
        const std::size_t max = (std::numeric_limits<std::size_t>::max)();
        if (!scalar || !data.width || !data.height || !data.depth ||
            data.width > max / scalar / data.height / data.depth) return 0;
        return scalar * data.width * data.height * data.depth;
    }

    explicit AppProjectionInput(RawVolumeData&& data) : data_(std::move(data)) {}

    AppProjectionInput(RawVolumeData&& data, std::unique_ptr<const Mapping> mapping,
                       std::span<const char> mapped, Range range)
        : data_(std::move(data)), mapping_(std::move(mapping)), mapped_(mapped), mappedRange_(range) {}

    RawVolumeData data_;
    std::unique_ptr<const Mapping> mapping_;
    std::span<const char> mapped_;
    std::optional<Range> mappedRange_;
};

} // namespace vg::app
