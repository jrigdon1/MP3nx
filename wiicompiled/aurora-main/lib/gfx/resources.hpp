#pragma once

#include "types.hpp"

namespace aurora::gfx {
inline constexpr bool UseTextureBuffer = true;
// Prime 3 mostly uses 1.4 MiB, but its map screen went past 8 MiB when it showed the next objectives.
inline constexpr uint64_t UniformBufferSize = 25165824; // 24 MiB
inline constexpr uint64_t VertexBufferSize = 8388608;   // 8 MiB
inline constexpr uint64_t IndexBufferSize = 4194304;    // 4 MiB
inline constexpr uint64_t StorageBufferSize = 25165824; // 24 MiB
// Behind the part every frame fills anew: vertex arrays that stay the same (gx/command_processor.cpp, KeptArray).
inline constexpr uint64_t KeptStorageSize = 50331648; // 48 MiB
#if defined(AURORA_GFX_DEKO3D)
inline constexpr uint64_t TextureUploadSize = 16777216; // 16 MiB; larger uploads go through the queue
#else
inline constexpr uint64_t TextureUploadSize = 25165824; // 24 MiB
#endif

namespace detail {
struct Resources {
  wgpu::Buffer vertexBuffer;
  wgpu::Buffer uniformBuffer;
  wgpu::Buffer indexBuffer;
  wgpu::Buffer storageBuffer;
  wgpu::BindGroupLayout staticBindGroupLayout;
  wgpu::BindGroup staticBindGroup;
  wgpu::BindGroupLayout uniformBindGroupLayout;
  wgpu::BindGroup uniformBindGroup;
  wgpu::Limits limits;
  AuroraStats stats{};
};

Resources& resources() noexcept;
} // namespace detail
} // namespace aurora::gfx
