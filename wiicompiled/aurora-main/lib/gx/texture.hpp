#pragma once

#include "gx.hpp"

#include <cstddef>
#include <cstdint>

namespace aurora::gx {
struct TextureStats {
  uint64_t uploadBytes = 0;
  uint64_t hashedBytes = 0;
  uint32_t sourceInvalidations = 0;
  uint64_t objectHits = 0;
  uint64_t contentHits = 0;
  uint64_t replacementHits = 0;
  uint64_t misses = 0;
  uint64_t streamingUpdates = 0;
  uint64_t streamingHits = 0;
  uint64_t evictions = 0;
  uint64_t contentCacheBytes = 0;
  uint64_t contentCacheEntries = 0;
  uint64_t copyCacheBytes = 0;
  uint64_t copyCacheEntries = 0;
  uint64_t copyCacheHits = 0;
  uint64_t copyCacheMisses = 0;
  uint64_t copyCacheEvictions = 0;
  uint64_t currentCopyBytes = 0;
  uint64_t pendingLoads = 0;
  uint64_t publishes = 0;
  uint64_t publishBytes = 0;
};

const TextureStats& texture_stats() noexcept;

namespace texture {
constexpr uint64_t ContentCacheBudgetBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t ObjectCacheIdleFrames = 600;
// A static source whose bytes change twice within this many frames gets one texture updated in place.
constexpr uint64_t StreamingChangeWindowFrames = 8;
constexpr uint64_t StreamingIdleFrames = 120;
constexpr bool AsyncTextureReplacements = true;
#ifdef __SWITCH__
constexpr uint32_t ReplacementThumbnailDim = 0; // a small copy of every file of a pack would be read from the card at the start
#else
constexpr uint32_t ReplacementThumbnailDim = 64;
#endif
constexpr uint64_t ReplacementPublishBudgetBytes = 12ull * 1024ull * 1024ull;

size_t texture_source_size(u32 format, u32 width, u32 height, u32 mipCount) noexcept;
size_t tlut_source_size(u16 numEntries) noexcept;

void invalidate_bindings() noexcept;
// GXInvalidateTexAll: cached sources are checked against guest memory before their next reuse.
void invalidate_sources() noexcept;
// An object id for a palette's colors, apart from the ids of palette objects.
u32 palette_content_id(const void* data, size_t size, u32 format) noexcept;
uint64_t current_bind_generation() noexcept;
void invalidate_replacement(uint64_t replacementId) noexcept;
void end_frame() noexcept;
void shutdown() noexcept;

GXState::CopyTextureRef resolve_copy_texture(const GXState::CopyTextureKey& key) noexcept;

// Internal resolvers exposed for cache tests.
gfx::TextureHandle resolve_static_texture(const GXTexObj_& obj);
// Starts converting a static texture on a worker thread as soon as the game describes it (GXInitTexObj /
// GXInitTexObjLOD), usually long before its first draw; resolve_static_texture then uploads the finished result if
// the bytes are still the same (content hash). Switch build 37: first-time conversions on the fifo thread were the
// remaining pauses.
// atBind: from GXLoadTexObj, where only a texture never seen before is queued (binds repeat every frame).
void preconvert_request(const GXTexObj_& obj, bool atBind = false) noexcept;
gfx::TextureHandle resolve_static_palette_texture(const GXTexObj_& obj, const GXTlutObj_& tlut);
void set_content_cache_budget_for_testing(uint64_t bytes) noexcept;
void set_copy_cache_budget_for_testing(uint64_t bytes) noexcept;
} // namespace texture
} // namespace aurora::gx
