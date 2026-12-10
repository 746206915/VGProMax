#pragma once

#include <cstddef>
#include <cstdint>
#include <bit>
#include <limits>
#include <utility>
#include <vector>

namespace vg {
namespace imaging {

enum class ScalarType : std::uint32_t {
    UInt8,
    Int8,
    UInt16,
    Int16,
    UInt32,
    Int32,
    Float32,
    Float16
};

inline constexpr std::size_t ScalarTypeSize(ScalarType type) noexcept {
    switch (type) {
    case ScalarType::UInt8: return sizeof(std::uint8_t);
    case ScalarType::Int8: return sizeof(std::int8_t);
    case ScalarType::UInt16: return sizeof(std::uint16_t);
    case ScalarType::Int16: return sizeof(std::int16_t);
    case ScalarType::UInt32: return sizeof(std::uint32_t);
    case ScalarType::Int32: return sizeof(std::int32_t);
    case ScalarType::Float32: return sizeof(float);
    case ScalarType::Float16: return sizeof(std::uint16_t);
    }
    return 0;
}

inline constexpr bool IsValidScalarType(ScalarType type) noexcept {
    return ScalarTypeSize(type) != 0;
}

inline constexpr bool IsSliceBufferScalarType(ScalarType type) noexcept {
    return type == ScalarType::UInt16 || type == ScalarType::Float32;
}

inline float Float16ToFloat(std::uint16_t bits) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(bits & 0x8000u) << 16;
    const std::uint32_t exponent = (bits >> 10) & 0x1fu;
    const std::uint32_t fraction = bits & 0x03ffu;
    std::uint32_t valueBits = 0;
    if (exponent == 0) {
        if (fraction == 0) {
            valueBits = sign;
        } else {
            std::uint32_t normalized = fraction;
            std::uint32_t shift = 0;
            while ((normalized & 0x0400u) == 0) {
                normalized <<= 1;
                ++shift;
            }
            normalized &= 0x03ffu;
            valueBits = sign | ((127u - 14u - shift) << 23) | (normalized << 13);
        }
    } else if (exponent == 0x1fu) {
        valueBits = sign | 0x7f800000u | (fraction << 13);
    } else {
        valueBits = sign | ((exponent + (127u - 15u)) << 23) | (fraction << 13);
    }
    return std::bit_cast<float>(valueBits);
}

// Owns tightly packed native-endian pixels. Moving transfers storage and leaves
// the source empty. Slice output currently supports UInt16 and Float32.
class SliceBuffer {
public:
    SliceBuffer() = default;
    SliceBuffer(const SliceBuffer&) = delete;
    SliceBuffer& operator=(const SliceBuffer&) = delete;
    SliceBuffer(SliceBuffer&& other) noexcept { MoveFrom(std::move(other)); }
    SliceBuffer& operator=(SliceBuffer&& other) noexcept {
        if (this != &other) {
            Clear();
            MoveFrom(std::move(other));
        }
        return *this;
    }

    bool Reset(std::size_t width, std::size_t height, ScalarType type) {
        if (!width || !height || !IsSliceBufferScalarType(type))
            return false;
        const std::size_t pixelBytes = ScalarTypeSize(type);
        if (width > std::numeric_limits<std::size_t>::max() / pixelBytes)
            return false;
        const std::size_t row = width * pixelBytes;
        if (height > std::numeric_limits<std::size_t>::max() / row)
            return false;
        const std::size_t bytes = row * height;
        if (bytes > storage_.max_size()) return false;
        try {
            std::vector<std::uint8_t> replacement(bytes);
            storage_.swap(replacement);
        } catch (...) {
            return false;
        }
        width_ = width;
        height_ = height;
        rowBytes_ = row;
        type_ = type;
        return true;
    }

    void Clear() noexcept {
        storage_.clear();
        width_ = height_ = rowBytes_ = 0;
        type_ = ScalarType::UInt16;
    }

    std::size_t width() const noexcept { return width_; }
    std::size_t height() const noexcept { return height_; }
    std::size_t rowBytes() const noexcept { return rowBytes_; }
    std::size_t stride() const noexcept { return rowBytes_; }
    std::size_t byteSize() const noexcept { return storage_.size(); }
    ScalarType scalarType() const noexcept { return type_; }
    std::uint8_t* data() noexcept { return storage_.empty() ? nullptr : storage_.data(); }
    const std::uint8_t* data() const noexcept { return storage_.empty() ? nullptr : storage_.data(); }
    bool empty() const noexcept { return storage_.empty(); }

private:
    void MoveFrom(SliceBuffer&& other) noexcept {
        storage_ = std::move(other.storage_);
        width_ = other.width_;
        height_ = other.height_;
        rowBytes_ = other.rowBytes_;
        type_ = other.type_;
        other.width_ = other.height_ = other.rowBytes_ = 0;
        other.type_ = ScalarType::UInt16;
        other.storage_.clear();
    }

    std::vector<std::uint8_t> storage_;
    std::size_t width_ = 0;
    std::size_t height_ = 0;
    std::size_t rowBytes_ = 0;
    ScalarType type_ = ScalarType::UInt16;
};

} // namespace imaging
} // namespace vg
