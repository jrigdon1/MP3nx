#pragma once

#include "types.hpp"

namespace aurora::gfx {
inline constexpr bool UseTextureBuffer = true;
#if defined(AURORA_GFX_DEKO3D)
inline constexpr uint64_t UniformBufferSize = 8388608; // 8 MiB; Prime 3 was seen to use 1.4
#else
inline constexpr uint64_t UniformBufferSize = 25165824; // 24 MiB
#endif
inline constexpr uint64_t VertexBufferSize = 5242880;   // 5 MiB
inline constexpr uint64_t IndexBufferSize = 2097152;    // 2 MiB
inline constexpr uint64_t StorageBufferSize = 25165824; // 24 MiB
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
