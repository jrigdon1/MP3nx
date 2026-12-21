#include "gpu.hpp"

#include "../frame_packet.hpp"
#include "../../webgpu/gpu.hpp"
#include "../../webgpu/gpu_prof.hpp"

#include <algorithm>
#include <mutex>
#include <vector>

#include <magic_enum.hpp>
#include <tracy/Tracy.hpp>

namespace aurora::gfx::readback::gpu {
namespace {
constexpr Module Log{"aurora::gfx::readback"};
constexpr uint64_t PoolLimit = 16ull << 20;

std::mutex g_poolMutex;
std::vector<std::pair<uint64_t, wgpu::Buffer>> g_freeBuffers;
uint64_t g_freeBytes = 0;

// Render worker only
wgpu::Buffer g_scratch;
uint64_t g_scratchBytes = 0;

wgpu::Buffer acquire_buffer(uint64_t bytes) {
  {
    std::lock_guard lock{g_poolMutex};
    const auto it = std::ranges::find(g_freeBuffers, bytes, &std::pair<uint64_t, wgpu::Buffer>::first);
    if (it != g_freeBuffers.end()) {
      auto buffer = std::move(it->second);
      g_freeBytes -= bytes;
      g_freeBuffers.erase(it);
      return buffer;
    }
  }
  const wgpu::BufferDescriptor descriptor{
      .label = "Readback Staging Buffer",
      .usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst,
      .size = bytes,
  };
  return webgpu::g_device.CreateBuffer(&descriptor);
}

const wgpu::Buffer& ensure_scratch(uint64_t bytes) {
  if (g_scratchBytes < bytes) {
    g_scratchBytes = staging_bucket(bytes);
    const wgpu::BufferDescriptor descriptor{
        .label = "Readback Pack Buffer",
        .usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc,
        .size = g_scratchBytes,
    };
    g_scratch = webgpu::g_device.CreateBuffer(&descriptor);
  }
  return g_scratch;
}

#if defined(AURORA_GFX_DEKO3D)
uint32_t copy_pixel_bytes(wgpu::TextureFormat format) {
  switch (format) {
  case wgpu::TextureFormat::R8Unorm:
    return 1;
  case wgpu::TextureFormat::RG8Unorm:
    return 2;
  default:
    return 4; // RGBA8 and BGRA8
  }
}

// The same packing as copy_pack.cpp's shader, on the processor.
std::vector<uint8_t> pack_copies(const Job& job, const uint8_t* data) {
  using Color = std::array<uint32_t, 4>;
  std::vector<uint8_t> out(job.outputBytes);
  std::vector<uint8_t> pixels;
  for (const auto& source : job.copies) {
    const auto& p = source.values;
    const uint32_t pixelBytes = copy_pixel_bytes(source.texture->format);
    const bool bgra = source.texture->format == wgpu::TextureFormat::BGRA8Unorm;
    // One pass over the mapped memory, which the processor does not cache.
    const uint8_t* mapped = data + source.offset;
    pixels.assign(mapped, mapped + size_t{source.stride} * p.srcHeight);
    const auto coord = [](uint32_t v, uint32_t logical, uint32_t size) {
      return std::min(((2 * v + 1) * size) / (2 * logical), size - 1);
    };
    const auto load = [&](uint32_t x, uint32_t y) -> Color {
      if (x >= p.width || y >= p.height) return {};
      const uint8_t* c = pixels.data() + size_t{coord(y, p.height, p.srcHeight)} * source.stride +
                         size_t{coord(x, p.width, p.srcWidth)} * pixelBytes;
      Color v{c[0], pixelBytes > 1 ? c[1] : 0u, pixelBytes > 2 ? c[2] : 0u, pixelBytes > 2 ? c[3] : 255u};
      if (bgra) std::swap(v[0], v[2]);
      if (p.quantizeRgba6 != 0) {
        for (auto& x : v) x = (x & 0xfcu) | (x >> 6);
      }
      return v;
    };
    const auto nibble = [](uint32_t v) { return (v * 15 + 127) / 255; };
    uint8_t* dst = out.data() + size_t{p.outWord} * 4;
    for (uint32_t offset = 0; offset < p.wordCount * 4; ++offset) {
      const uint32_t tile = offset / p.tileBytes, within = offset % p.tileBytes;
      const uint32_t baseX = (tile % p.tilesX) * p.tileWidth, baseY = (tile / p.tilesX) * p.tileHeight;
      uint32_t x, y, component = 0;
      switch (p.family) {
      case 0: // 4 bpp
        x = baseX + (within % 4) * 2;
        y = baseY + within / 4;
        break;
      case 1: // 8 bpp
        x = baseX + within % 8;
        y = baseY + within / 8;
        break;
      case 2: // 16 bpp
        x = baseX + (within / 2) % 4;
        y = baseY + (within / 2) / 4;
        component = within % 2;
        break;
      default: // 32 bpp: AR block, then GB block
        x = baseX + ((within % 32) / 2) % 4;
        y = baseY + ((within % 32) / 2) / 4;
        component = (within / 32) * 2 + within % 2;
        break;
      }
      const auto [r, g, b, a] = load(x, y);
      uint32_t value = 0;
      switch (p.encoding) {
      case 0: // Red
        value = r;
        break;
      case 1: // Nibble
        value = (nibble(r) << 4) | nibble(load(x + 1, y)[0]);
        break;
      case 2: // NibblePairAR
        value = (nibble(a) << 4) | nibble(r);
        break;
      case 3: // PairAR
        value = component == 0 ? a : r;
        break;
      case 4: { // RGB565
        const uint32_t v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        value = component == 0 ? v >> 8 : v & 0xff;
        break;
      }
      case 5: { // RGB5A3
        uint32_t v = ((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
        if (a >= 224) v = 0x8000u | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
        value = component == 0 ? v >> 8 : v & 0xff;
        break;
      }
      default: // RGBA8
        value = Color{a, r, g, b}[component];
        break;
      }
      dst[offset] = static_cast<uint8_t>(value);
    }
  }
  return out;
}
#endif

void on_mapped(Job& job, wgpu::Buffer buffer, wgpu::MapAsyncStatus status, wgpu::StringView message) {
  if (status != wgpu::MapAsyncStatus::Success) {
    fail_job(job, fmt::format("buffer mapping {}: {}", magic_enum::enum_name(status), message));
    return;
  }
#if defined(AURORA_GFX_DEKO3D)
  const auto* data = static_cast<const uint8_t*>(buffer.GetConstMappedRange(0, job.bufferBytes));
#else
  const auto* data = static_cast<const uint8_t*>(buffer.GetConstMappedRange(0, job.outputBytes));
#endif
#if defined(AURORA_GFX_DEKO3D)
  if (data != nullptr) {
    complete_job(job, pack_copies(job, data));
#else
  if (data != nullptr) {
    complete_job(job, {data, job.outputBytes});
#endif
  } else {
    fail_job(job, "mapped range unavailable");
  }
  buffer.Unmap();
  release_buffer(std::move(buffer), job.bufferBytes);
}

void map_job(const std::shared_ptr<Job>& job) {
  auto buffer = std::move(job->buffer);
#if defined(AURORA_GFX_DEKO3D)
  buffer.MapAsync(wgpu::MapMode::Read, 0, job->bufferBytes, wgpu::CallbackMode::AllowSpontaneous,
#else
  buffer.MapAsync(wgpu::MapMode::Read, 0, job->outputBytes, wgpu::CallbackMode::AllowSpontaneous,
#endif
                  [job, buffer](wgpu::MapAsyncStatus status, wgpu::StringView message) {
                    on_mapped(*job, buffer, status, message);
                  });
}
} // namespace

void initialize() {
#if defined(AURORA_GFX_DEKO3D)
  set_supported(true);
  return;
#endif
  if (!webgpu::g_hasCoreFeatures) {
    Log.info("Asynchronous readback is unavailable without core WebGPU features");
    return;
  }
  if (webgpu::g_graphicsConfig.msaaSamples > 1) {
    Log.info("Asynchronous readback is unavailable with MSAA");
    return;
  }
  initialize_efb_gather();
  initialize_copy_pack();
  set_supported(true);
}

void shutdown() {
  if (supported()) {
    set_supported(false);
    shutdown_efb_gather();
    shutdown_copy_pack();
  }
  g_scratch = {};
  g_scratchBytes = 0;
  std::lock_guard lock{g_poolMutex};
  g_freeBuffers.clear();
  g_freeBytes = 0;
}

void release_buffer(wgpu::Buffer buffer, uint64_t bytes) noexcept {
  if (!buffer || !supported()) {
    return;
  }
  std::lock_guard lock{g_poolMutex};
  if (g_freeBytes + bytes > PoolLimit) {
    return;
  }
  g_freeBytes += bytes;
  g_freeBuffers.emplace_back(bytes, std::move(buffer));
}

void encode_job(const wgpu::CommandEncoder& cmd, detail::FramePacket& frame, const std::shared_ptr<Job>& job) {
  ZoneScoped;
  if (!supported()) {
    fail_job(*job, "readback GPU resources are not initialized");
    return;
  }
#if defined(AURORA_GFX_DEKO3D)
  if (job->kind != JobKind::Copy) {
    fail_job(*job, "only copies can be read back on the Switch");
    return;
  }
  uint64_t bytes = 0;
  for (auto& source : job->copies) {
    source.offset = bytes;
    source.stride = AURORA_ALIGN(source.texture->size.width * copy_pixel_bytes(source.texture->format), 256);
    bytes += uint64_t{source.stride} * source.texture->size.height;
  }
  job->bufferBytes = staging_bucket(bytes);
  job->buffer = acquire_buffer(job->bufferBytes);
  for (const auto& source : job->copies) {
    const wgpu::TexelCopyTextureInfo from{.texture = source.texture->texture};
    const wgpu::TexelCopyBufferInfo to{
        .layout = {.offset = source.offset, .bytesPerRow = source.stride, .rowsPerImage = source.texture->size.height},
        .buffer = job->buffer,
    };
    cmd.CopyTextureToBuffer(&from, &to, &source.texture->size);
  }
  frame.afterSubmitCallbacks.emplace_back([job] { map_job(job); });
  return;
#endif
  const auto& scratch = ensure_scratch(job->outputBytes);
  job->bufferBytes = staging_bucket(job->outputBytes);
  job->buffer = acquire_buffer(job->bufferBytes);
  switch (job->kind) {
  case JobKind::Efb:
    encode_efb_gather(cmd, *job, scratch);
    break;
  case JobKind::Copy:
    encode_copy_pack(cmd, *job, scratch);
    break;
  }
  {
    const webgpu::gpu_prof::Zone zone{cmd, "Readback transfer"};
    cmd.CopyBufferToBuffer(scratch, 0, job->buffer, 0, job->outputBytes);
  }
  frame.afterSubmitCallbacks.emplace_back([job] { map_job(job); });
}

} // namespace aurora::gfx::readback::gpu
