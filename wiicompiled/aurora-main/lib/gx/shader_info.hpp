#pragma once

#include "gx.hpp"

namespace aurora::gx {
ShaderInfo build_shader_info(const ShaderConfig& config) noexcept;
// The matrices of a uniform block its shader can read. The rest of their room is left as it is: Prime 3 uses about 4 of the 30.
struct MatrixUse {
  u32 posTex = 0xfffff; // 10 position matrices, then 10 texture matrices
  u32 normal = 0x3ff;
};
// The texture matrices by the shader alone (posTex bits 0-9 are empty), and whether vertices choose position matrices.
MatrixUse shader_matrix_use(const ShaderConfig& config, const ShaderInfo& info) noexcept;
gfx::Range build_uniform(const ShaderInfo& info, const MatrixUse& use = {}) noexcept;
// Builds the block in `scratch` and stages a copy, for callers that read it back: the frame's
// staging memory is write-combined and very slow to read.
gfx::Range build_uniform(const ShaderInfo& info, ByteBuffer& scratch) noexcept;
u8 color_channel(GXChannelID id) noexcept;
}; // namespace aurora::gx
