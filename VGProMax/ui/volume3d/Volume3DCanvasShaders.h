#pragma once

#include <cstdint>

namespace volume_3d_shader {
inline constexpr std::uint32_t kVertex[] =
#include "Volume3DCanvasVertexSpv.inc"
;
inline constexpr std::uint32_t kFragment[] =
#include "Volume3DCanvasFragmentSpv.inc"
;
inline constexpr std::uint32_t kCompositeVertex[] =
#include "Volume3DCompositeVertexSpv.inc"
;
inline constexpr std::uint32_t kCompositeFragment[] =
#include "Volume3DCompositeFragmentSpv.inc"
;
} // namespace volume_3d_shader
