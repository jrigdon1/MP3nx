#include "texture.hpp"

#include "../gfx/lru_cache.hpp"
#include "../gfx/presentation.hpp"
#include "../gfx/recording.hpp"
#include "../gfx/tex_copy_conv.hpp"
#include "../gfx/tex_palette_conv.hpp"
#include "../gfx/texture_convert.hpp"
#include "../gfx/texture_replacement.hpp"
#include "shader_info.hpp"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>
#include <tracy/Tracy.hpp>
#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

namespace aurora::gx::texture::preconvert {
bool take(const GXTexObj_& obj, const XXH128_hash_t& hash, gfx::ConvertedTexture& out);
void note_fifo_time(bool ahead, int64_t us);
}

namespace aurora::gx {
namespace {
constexpr Module Log{"aurora::gx::texture"};

struct DynamicPaletteKey {
  const void* sourceIdentity = nullptr;
  u32 width = 0;
  u32 height = 0;
  u32 format = 0;

  bool operator==(const DynamicPaletteKey& rhs) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const DynamicPaletteKey& key) {
    return H::combine(std::move(h), key.sourceIdentity, key.width, key.height, key.format);
  }
};

struct DynamicPaletteEntry {
  gfx::TextureHandle handle;
  u32 sourceRevision = 0;
  u32 tlutDataVersion = 0;
  uint64_t lastUsedFrame = 0;
};

// Digest of guest source bytes plus the guest write generation sampled before hashing them.
struct SourceStamp {
  XXH128_hash_t digest{};
  uint64_t generation = AURORA_GUEST_WRITE_UNTRACKED;
  bool valid = false;
};

// What source_unchanged learned when it had to hash, so a miss can reuse the digest.
struct SourceProbe {
  XXH128_hash_t digest{};
  uint64_t generation = AURORA_GUEST_WRITE_UNTRACKED;
  bool hashed = false;
};

struct CachedTextureEntry {
  gfx::TextureHandle handle;
  // handle->contentVersion when stored; a streaming texture rewritten since then no longer holds this entry's bytes.
  u32 contentVersion = 0;
  u32 texDataVersion = 0;
  u32 tlutObjId = 0;
  u32 tlutDataVersion = 0;
  uint64_t replacementId = 0;
  uint64_t lastUsedFrame = 0;
  uint64_t validationRevision = 0;
  SourceStamp texture;
  SourceStamp tlut;
};

struct CachedTlutTextureEntry {
  gfx::TextureHandle handle;
  u32 tlutDataVersion = 0;
  uint64_t validationRevision = 0;
  SourceStamp source;
};

struct TlutObjectCache {
  CachedTlutTextureEntry tlutTexture;
  absl::flat_hash_map<DynamicPaletteKey, DynamicPaletteEntry> dynamicPaletteTextures;
  absl::flat_hash_set<u32> staticTextureUsers;
  uint64_t lastUsedFrame = 0;
};

struct TextureContentKey {
  XXH128_hash_t textureHash{};
  u32 width = 0;
  u32 height = 0;
  u32 format = 0;
  u32 mipCount = 0;
  XXH128_hash_t tlutHash{};
  u32 tlutFormat = 0;
  u16 tlutEntries = 0;

  bool operator==(const TextureContentKey& rhs) const noexcept {
    return textureHash.low64 == rhs.textureHash.low64 && textureHash.high64 == rhs.textureHash.high64 &&
           width == rhs.width && height == rhs.height && format == rhs.format && mipCount == rhs.mipCount &&
           tlutHash.low64 == rhs.tlutHash.low64 && tlutHash.high64 == rhs.tlutHash.high64 &&
           tlutFormat == rhs.tlutFormat && tlutEntries == rhs.tlutEntries;
  }

  template <typename H>
  friend H AbslHashValue(H h, const TextureContentKey& key) {
    return H::combine(std::move(h), key.textureHash.low64, key.textureHash.high64, key.width, key.height, key.format,
                      key.mipCount, key.tlutHash.low64, key.tlutHash.high64, key.tlutFormat, key.tlutEntries);
  }
};

struct StreamingSourceKey {
  const void* data = nullptr;
  u32 width = 0;
  u32 height = 0;
  u32 format = 0;
  u32 mipCount = 0;

  bool operator==(const StreamingSourceKey& rhs) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const StreamingSourceKey& key) {
    return H::combine(std::move(h), key.data, key.width, key.height, key.format, key.mipCount);
  }
};

// Change history of one non-palette static source. Once its bytes keep changing it owns `handle`, which is never
// shared through the content cache, so it can be rewritten in place.
struct StreamingSource {
  XXH128_hash_t digest{};
  uint64_t lastChangeFrame = 0;
  uint32_t changeStreak = 0;
  uint64_t lastUsedFrame = 0;
  gfx::TextureHandle handle;
  XXH128_hash_t handleDigest{};
};

constexpr size_t SourceKeyCacheMaxEntries = 16384;

struct SourceKeyCacheEntry {
  aurora::texture::TextureSourceKey sourceKey;
  uint32_t minTlutIndex = UINT32_MAX;
  uint32_t maxTlutIndex = 0;
};

struct SourceKeyCacheKey {
  XXH128_hash_t hash;

  bool operator==(const SourceKeyCacheKey& rhs) const noexcept {
    return hash.low64 == rhs.hash.low64 && hash.high64 == rhs.hash.high64;
  }

  template <typename H>
  friend H AbslHashValue(H h, const SourceKeyCacheKey& key) {
    return H::combine(std::move(h), key.hash.low64, key.hash.high64);
  }
};

absl::flat_hash_map<u32, CachedTextureEntry> s_textureObjectCaches;
absl::flat_hash_map<u32, TlutObjectCache> s_tlutObjectCaches;
absl::flat_hash_map<SourceKeyCacheKey, SourceKeyCacheEntry> s_sourceKeyCache;
absl::flat_hash_map<uint64_t, absl::flat_hash_set<u32>> s_replacementUsers;
absl::flat_hash_map<StreamingSourceKey, StreamingSource> s_streamingSources;
TextureStats s_stats;
gfx::LruCache<TextureContentKey, gfx::TextureHandle> s_contentCache{
    {.bytes = texture::ContentCacheBudgetBytes},
    [](const gfx::TextureHandle&) { ++s_stats.evictions; },
};
void retire_copy_texture(const GXState::CopyTextureRef& copy);
gfx::LruCache<GXState::CopyTextureKey, GXState::CopyTextureRef> s_copyCache{
    gfx::RenderTextureCacheLimits,
    retire_copy_texture,
};
uint64_t s_frameCount = 0;
uint64_t s_bindGeneration = 1;
std::atomic<uint64_t> s_pendingInvalidations = 0;
std::atomic<uint64_t> s_pendingCacheClears = 0;
uint64_t s_validationRevision = 1;
bool s_validationRevisionUsed = false;

#if DEBUG
constexpr bool BuildSourceKeyForDebug = true;
#else
constexpr bool BuildSourceKeyForDebug = false;
#endif

constexpr uint32_t div_ceil(uint32_t value, uint32_t divisor) noexcept { return (value + divisor - 1) / divisor; }

void do_clear_static_texture_cache() noexcept {
  s_textureObjectCaches.clear();
  s_replacementUsers.clear();
  s_streamingSources.clear();
  for (auto& [_, cache] : s_tlutObjectCaches) {
    cache.staticTextureUsers.clear();
  }
}

void apply_pending_invalidations() noexcept {
  const uint64_t pendingCacheClears = s_pendingCacheClears.exchange(0, std::memory_order_acq_rel);
  const uint64_t pendingInvalidations = s_pendingInvalidations.exchange(0, std::memory_order_acq_rel);
  if (pendingCacheClears != 0) {
    do_clear_static_texture_cache();
  }
  s_bindGeneration += pendingCacheClears + pendingInvalidations;
  if (s_bindGeneration == 0) {
    s_bindGeneration = 1;
  }
}

DynamicPaletteKey make_dynamic_palette_key(const GXTexObj_& obj, const GXState::CopyTextureRef& source) {
  return {
      .sourceIdentity = source.handle.get(),
      .width = obj.width(),
      .height = obj.height(),
      .format = obj.format(),
  };
}

void clear_texture_dependency(u32 texObjId, u32 tlutObjId, uint64_t replacementId) {
  if (texObjId == 0) {
    return;
  }
  if (tlutObjId != 0) {
    if (auto it = s_tlutObjectCaches.find(tlutObjId); it != s_tlutObjectCaches.end()) {
      it->second.staticTextureUsers.erase(texObjId);
      if (!it->second.tlutTexture.handle && it->second.dynamicPaletteTextures.empty() &&
          it->second.staticTextureUsers.empty()) {
        s_tlutObjectCaches.erase(it);
      }
    }
  }
  if (replacementId != 0) {
    if (auto it = s_replacementUsers.find(replacementId); it != s_replacementUsers.end()) {
      it->second.erase(texObjId);
      if (it->second.empty()) {
        s_replacementUsers.erase(it);
      }
    }
  }
}

void clear_texture_dependency(u32 texObjId, const CachedTextureEntry& entry) {
  clear_texture_dependency(texObjId, entry.tlutObjId, entry.replacementId);
}

uint64_t source_generation(const void* data, size_t size) noexcept {
  return gfx::presentation::guest_write_generation(data, size);
}

SourceStamp make_stamp(const XXH128_hash_t& digest, uint64_t generation) noexcept {
  return {.digest = digest, .generation = generation, .valid = true};
}

// A stamp whose write generation is unchanged skips the digest; untracked sources are always re-hashed.
bool source_unchanged(const void* data, size_t size, SourceStamp& stamp, SourceProbe* probe = nullptr) noexcept {
  if (!stamp.valid) {
    return true;
  }
  const uint64_t generation = source_generation(data, size);
  if (generation != AURORA_GUEST_WRITE_UNTRACKED && generation == stamp.generation) {
    return true;
  }
  const XXH128_hash_t digest = XXH3_128bits(data, size);
  s_stats.hashedBytes += size;
  if (probe != nullptr) {
    *probe = {.digest = digest, .generation = generation, .hashed = true};
  }
  if (!XXH128_isEqual(digest, stamp.digest)) {
    return false;
  }
  stamp.generation = generation;
  return true;
}

bool validate_texture_entry(CachedTextureEntry& entry, const GXTexObj_& obj, const GXTlutObj_* tlut,
                            SourceProbe* textureProbe = nullptr) noexcept {
  if (entry.validationRevision == s_validationRevision) {
    return true;
  }
  const size_t textureBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  if (!source_unchanged(obj.data, textureBytes, entry.texture, textureProbe)) {
    return false;
  }
  if (tlut != nullptr && !source_unchanged(tlut->data, texture::tlut_source_size(tlut->numEntries), entry.tlut)) {
    return false;
  }
  entry.validationRevision = s_validationRevision;
  s_validationRevisionUsed = true;
  return true;
}

void store_cached_texture(const GXTexObj_& obj, gfx::TextureHandle handle, u32 tlutObjId = 0, u32 tlutDataVersion = 0,
                          uint64_t replacementId = 0, SourceStamp textureStamp = {}, SourceStamp tlutStamp = {}) {
  if (obj.texObjId == 0) {
    return;
  }

  auto& entry = s_textureObjectCaches[obj.texObjId];
  if (entry.tlutObjId != tlutObjId || entry.replacementId != replacementId) {
    clear_texture_dependency(obj.texObjId, entry);
  }

  entry.handle = std::move(handle);
  entry.contentVersion = entry.handle ? entry.handle->contentVersion : 0;
  entry.texDataVersion = obj.texDataVersion;
  entry.tlutObjId = tlutObjId;
  entry.tlutDataVersion = tlutDataVersion;
  entry.replacementId = replacementId;
  entry.lastUsedFrame = s_frameCount;
  entry.validationRevision = s_validationRevision;
  entry.texture = textureStamp;
  entry.tlut = tlutStamp;
  s_validationRevisionUsed = true;

  if (tlutObjId != 0) {
    auto& cache = s_tlutObjectCaches[tlutObjId];
    cache.staticTextureUsers.insert(obj.texObjId);
    cache.lastUsedFrame = s_frameCount;
  }
  if (replacementId != 0) {
    s_replacementUsers[replacementId].insert(obj.texObjId);
  }
}

gfx::TextureHandle find_content_texture(const TextureContentKey& key) {
  if (const auto* handle = s_contentCache.find(key)) {
    ++s_stats.contentHits;
    return *handle;
  }
  return {};
}

uint64_t texture_handle_size(const gfx::TextureHandle& handle) noexcept {
  if (!handle) {
    return 0;
  }
  return gfx::calc_texture_size(handle->format, handle->size.width, handle->size.height, handle->mipCount);
}

void update_cache_stats() {
  s_stats.contentCacheBytes = s_contentCache.cached_bytes();
  s_stats.contentCacheEntries = s_contentCache.cached_count();
  s_stats.copyCacheBytes = s_copyCache.cached_bytes();
  s_stats.copyCacheEntries = s_copyCache.cached_count();
  s_stats.currentCopyBytes = s_copyCache.pinned_bytes();
}

void retire_copy_texture(const GXState::CopyTextureRef& copy) {
  for (auto& [_, cache] : s_tlutObjectCaches) {
    absl::erase_if(cache.dynamicPaletteTextures,
                   [&](const auto& entry) { return entry.first.sourceIdentity == copy.handle.get(); });
  }
  ++s_stats.copyCacheEvictions;
}

void cache_content_texture(TextureContentKey key, const gfx::TextureHandle& handle) {
  const uint64_t bytes = texture_handle_size(handle);
  if (bytes == 0 || bytes > s_contentCache.budget()) {
    return;
  }
  s_contentCache.insert(std::move(key), handle, bytes);
  update_cache_stats();
}

struct TextureKeys {
  TextureContentKey contentKey;
  std::optional<aurora::texture::TextureSourceKey> sourceKey;
};

// `textureProbe`: a digest of these exact texture bytes that validation already computed, if any.
TextureKeys hash_texture_source(const GXTexObj_& obj, const GXTlutObj_* tlut, bool buildSourceKey,
                                const SourceProbe& textureProbe = {}) {
  ZoneScoped;
  const size_t textureBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  CHECK(obj.has_data() && textureBytes != 0, "invalid texture source for content hash");

  TextureKeys keys;
  keys.contentKey = {
      .textureHash = textureProbe.hashed ? textureProbe.digest : XXH3_128bits(obj.data, textureBytes),
      .width = obj.width(),
      .height = obj.height(),
      .format = obj.format(),
      .mipCount = obj.mip_count(),
  };
  if (!textureProbe.hashed) {
    s_stats.hashedBytes += textureBytes;
  }

  uint32_t minTlutIndex = UINT32_MAX;
  uint32_t maxTlutIndex = 0;
  if (buildSourceKey) {
    if (const auto it = s_sourceKeyCache.find(SourceKeyCacheKey{keys.contentKey.textureHash});
        it != s_sourceKeyCache.end()) {
      keys.sourceKey = it->second.sourceKey;
      minTlutIndex = it->second.minTlutIndex;
      maxTlutIndex = it->second.maxTlutIndex;
      buildSourceKey = false;
    }
  }
  if (buildSourceKey) {
    const size_t baseBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), 1);
    keys.sourceKey = aurora::texture::TextureSourceKey{
        .textureHash = XXH64(obj.data, baseBytes, 0),
        .width = obj.width(),
        .height = obj.height(),
        .format = obj.format(),
        .hasTlut = is_palette_format(obj.format()),
    };

    const auto* textureData = static_cast<const uint8_t*>(obj.data);
    switch (obj.format()) {
    case GX_TF_C4:
      for (size_t i = 0; i < baseBytes; ++i) {
        minTlutIndex = std::min(
            {minTlutIndex, static_cast<uint32_t>(textureData[i] & 0xf), static_cast<uint32_t>(textureData[i] >> 4)});
        maxTlutIndex = std::max(
            {maxTlutIndex, static_cast<uint32_t>(textureData[i] & 0xf), static_cast<uint32_t>(textureData[i] >> 4)});
      }
      break;
    case GX_TF_C8:
      for (size_t i = 0; i < baseBytes; ++i) {
        minTlutIndex = std::min(minTlutIndex, static_cast<uint32_t>(textureData[i]));
        maxTlutIndex = std::max(maxTlutIndex, static_cast<uint32_t>(textureData[i]));
      }
      break;
    case GX_TF_C14X2:
      for (size_t i = 0; i + sizeof(uint16_t) <= baseBytes; i += sizeof(uint16_t)) {
        uint16_t value = 0;
        std::memcpy(&value, textureData + i, sizeof(value));
        const uint32_t index = bswap(value) & 0x3fff;
        minTlutIndex = std::min(minTlutIndex, index);
        maxTlutIndex = std::max(maxTlutIndex, index);
      }
      break;
    default:
      break;
    }

    if (s_sourceKeyCache.size() >= SourceKeyCacheMaxEntries) {
      s_sourceKeyCache.clear();
    }
    s_sourceKeyCache.emplace(SourceKeyCacheKey{keys.contentKey.textureHash},
                             SourceKeyCacheEntry{*keys.sourceKey, minTlutIndex, maxTlutIndex});
  }

  if (tlut != nullptr) {
    const size_t tlutBytes = texture::tlut_source_size(tlut->numEntries);
    CHECK(tlut->data != nullptr && tlutBytes != 0, "invalid TLUT source for content hash");
    keys.contentKey.tlutHash = XXH3_128bits(tlut->data, tlutBytes);
    keys.contentKey.tlutFormat = static_cast<u32>(tlut->format);
    keys.contentKey.tlutEntries = tlut->numEntries;
    s_stats.hashedBytes += tlutBytes;

    if (keys.sourceKey.has_value() && minTlutIndex != UINT32_MAX) {
      const size_t tlutOffset = static_cast<size_t>(minTlutIndex) * sizeof(uint16_t);
      const size_t referencedBytes = static_cast<size_t>(maxTlutIndex + 1 - minTlutIndex) * sizeof(uint16_t);
      if (tlutOffset + referencedBytes <= tlutBytes) {
        const auto* tlutData = static_cast<const uint8_t*>(tlut->data);
        keys.sourceKey->tlutHash = XXH64(tlutData + tlutOffset, referencedBytes, 0);
      }
    }
  }
  return keys;
}

gfx::TextureHandle get_tlut_texture(const GXTlutObj_& tlut) {
  if (tlut.tlutObjId != 0) {
    auto& cache = s_tlutObjectCaches[tlut.tlutObjId];
    cache.lastUsedFrame = s_frameCount;
    auto& cached = cache.tlutTexture;
    if (cached.handle && cached.tlutDataVersion == tlut.tlutDataVersion) {
      if (cached.validationRevision == s_validationRevision) {
        return cached.handle;
      }
      if (source_unchanged(tlut.data, texture::tlut_source_size(tlut.numEntries), cached.source)) {
        cached.validationRevision = s_validationRevision;
        s_validationRevisionUsed = true;
        return cached.handle;
      }
    }
    cache.dynamicPaletteTextures.clear();
    for (const u32 texObjId : cache.staticTextureUsers) {
      if (const auto textureIt = s_textureObjectCaches.find(texObjId); textureIt != s_textureObjectCaches.end()) {
        const uint64_t replacementId = textureIt->second.replacementId;
        s_textureObjectCaches.erase(textureIt);
        clear_texture_dependency(texObjId, 0, replacementId);
      }
    }
    cache.staticTextureUsers.clear();
  }

  const size_t sourceBytes = texture::tlut_source_size(tlut.numEntries);
  const uint64_t generation = source_generation(tlut.data, sourceBytes);
  const XXH128_hash_t digest = XXH3_128bits(tlut.data, sourceBytes);
  const auto handle = gfx::new_static_texture_2d(tlut.numEntries, 1, 1, gfx::tlut_texture_format(tlut.format),
                                                 {static_cast<const u8*>(tlut.data), sourceBytes}, true, "Loaded TLUT");
  if (tlut.tlutObjId != 0) {
    auto& cache = s_tlutObjectCaches[tlut.tlutObjId];
    cache.tlutTexture.handle = handle;
    cache.tlutTexture.tlutDataVersion = tlut.tlutDataVersion;
    cache.tlutTexture.validationRevision = s_validationRevision;
    cache.tlutTexture.source = make_stamp(digest, generation);
    s_validationRevisionUsed = true;
    cache.lastUsedFrame = s_frameCount;
  }
  return handle;
}

gfx::TextureHandle resolve_dynamic_palette_texture(const GXTexObj_& obj, const GXState::CopyTextureRef& source,
                                                   const GXTlutObj_& tlut) {
  ZoneScoped;

  const auto tlutHandle = get_tlut_texture(tlut);
  auto& tlutCache = s_tlutObjectCaches[tlut.tlutObjId];
  tlutCache.lastUsedFrame = s_frameCount;
  auto& entries = tlutCache.dynamicPaletteTextures;
  const DynamicPaletteKey key = make_dynamic_palette_key(obj, source);
  auto found = entries.find(key);
  if (found == entries.end()) {
    // Screen effects (Prime 3's scan visor) convert a new screen copy every few frames; each copy is a new key, and
    // the old entries were kept until the copy left the copy cache: 30+ full-screen targets, 110+ MiB, and the
    // Switch ran out of graphics memory. Take over the target of an entry of the same size unused for two frames.
    // Build 31: across every palette's list (the game uses a new palette object each time), and whoever else still
    // holds the handle (bind group caches) only ever sees it through the entry, which is gone.
    gfx::TextureHandle reused;
    for (auto& [_, other] : s_tlutObjectCaches) {
      for (auto it = other.dynamicPaletteTextures.begin(); it != other.dynamicPaletteTextures.end(); ++it) {
        const gfx::TextureHandle& h = it->second.handle;
        if (h && it->second.lastUsedFrame + 2 <= s_frameCount && h->size.width == source.handle->size.width &&
            h->size.height == source.handle->size.height) {
          reused = std::move(it->second.handle);
          other.dynamicPaletteTextures.erase(it);
          break;
        }
      }
      if (reused) break;
    }
    static uint64_t made = 0, taken = 0;
    if (((reused ? ++taken : ++made) + taken) % 200 == 0 || made + taken <= 3)
      Log.info("Dynamic palette targets: {} made, {} reused", made, taken);
    found = entries.emplace(key, DynamicPaletteEntry{}).first;
    found->second.handle = std::move(reused);
    found->second.sourceRevision = UINT32_MAX;  // converted below whatever the copy's revision
  }
  auto& entry = found->second;
  entry.lastUsedFrame = s_frameCount;
  if (!entry.handle) {
    // Use source size instead of target (logical) size.
    entry.handle = gfx::new_conv_texture(source.handle->size.width, source.handle->size.height, GX_TF_RGBA8,
                                         "GX Dynamic Palette Texture");
  }
  if (entry.sourceRevision != source.revision || entry.tlutDataVersion != tlut.tlutDataVersion) {
    gfx::queue_palette_conv({
        .variant = obj.format() == GX_TF_C4 ? gfx::tex_palette_conv::Variant::FromFloat4
                                            : gfx::tex_palette_conv::Variant::FromFloat8,
        .src = source.handle,
        .dst = entry.handle,
        .tlut = tlutHandle,
    });
    entry.sourceRevision = source.revision;
    entry.tlutDataVersion = tlut.tlutDataVersion;
  }
  return entry.handle;
}

u32 resolved_format_for_handle(const gfx::TextureHandle& handle) {
  if (!handle) {
    return GX_TF_RGBA8;
  }
  if (handle->gxFormat != gfx::InvalidTextureFormat) {
    return handle->gxFormat;
  }
  return GX_TF_RGBA8_PC;
}

void touch_bound_texture(const GXTexObj_& obj) {
  if (auto it = s_textureObjectCaches.find(obj.texObjId); it != s_textureObjectCaches.end()) {
    it->second.lastUsedFrame = s_frameCount;
    if (it->second.tlutObjId != 0) {
      if (auto tlutIt = s_tlutObjectCaches.find(it->second.tlutObjId); tlutIt != s_tlutObjectCaches.end()) {
        tlutIt->second.lastUsedFrame = s_frameCount;
      }
    }
  }

  if (!is_palette_format(obj.format()) || obj.tlut >= g_gxState.loadedTluts.size()) {
    return;
  }
  const auto copyIt = g_gxState.copyTextures.find(obj.data);
  if (copyIt == g_gxState.copyTextures.end()) {
    return;
  }
  const auto& tlut = g_gxState.loadedTluts[obj.tlut];
  if (auto tlutIt = s_tlutObjectCaches.find(tlut.tlutObjId); tlutIt != s_tlutObjectCaches.end()) {
    tlutIt->second.lastUsedFrame = s_frameCount;
    if (auto dynamicIt = tlutIt->second.dynamicPaletteTextures.find(make_dynamic_palette_key(obj, copyIt->second));
        dynamicIt != tlutIt->second.dynamicPaletteTextures.end()) {
      dynamicIt->second.lastUsedFrame = s_frameCount;
    }
  }
}

void sweep_object_caches() {
  const auto expired = [](uint64_t lastUsedFrame) {
    return s_frameCount > lastUsedFrame && s_frameCount - lastUsedFrame > texture::ObjectCacheIdleFrames;
  };

  for (auto it = s_textureObjectCaches.begin(); it != s_textureObjectCaches.end();) {
    if (expired(it->second.lastUsedFrame)) {
      const u32 texObjId = it->first;
      const CachedTextureEntry entry = it->second;
      s_textureObjectCaches.erase(it++);
      clear_texture_dependency(texObjId, entry);
    } else {
      ++it;
    }
  }

  for (auto it = s_streamingSources.begin(); it != s_streamingSources.end();) {
    auto& source = it->second;
    if (source.handle && source.handle->lastSampledFrame != UINT64_MAX) {
      source.lastUsedFrame = std::max(source.lastUsedFrame, source.handle->lastSampledFrame);
    }
    const uint64_t idle = s_frameCount > source.lastUsedFrame ? s_frameCount - source.lastUsedFrame : 0;
    if (source.handle && idle > texture::StreamingIdleFrames) {
      source.handle.reset();
    }
    if (!source.handle && expired(source.lastUsedFrame)) {
      s_streamingSources.erase(it++);
    } else {
      ++it;
    }
  }

  for (auto cacheIt = s_tlutObjectCaches.begin(); cacheIt != s_tlutObjectCaches.end();) {
    auto& cache = cacheIt->second;
    for (auto it = cache.dynamicPaletteTextures.begin(); it != cache.dynamicPaletteTextures.end();) {
      if (expired(it->second.lastUsedFrame)) {
        cache.dynamicPaletteTextures.erase(it++);
      } else {
        ++it;
      }
    }
    if (expired(cache.lastUsedFrame) && cache.staticTextureUsers.empty() && cache.dynamicPaletteTextures.empty()) {
      s_tlutObjectCaches.erase(cacheIt++);
    } else {
      ++cacheIt;
    }
  }
}

bool use_replacement(std::optional<gfx::texture_replacement::ReplacementResult> replacement, gfx::TextureHandle& handle,
                     uint64_t& replacementId) noexcept {
  if (!replacement.has_value()) {
    return false;
  }
  handle = std::move(replacement->handle);
  replacementId = replacement->id;
  if (handle) {
    ++s_stats.replacementHits;
  }
  return true;
}

gfx::TextureHandle new_static_source_texture(const GXTexObj_& obj, const TextureKeys& keys) {
#if DEBUG
  const auto name = gfx::texture_replacement::build_texture_replacement_name(*keys.sourceKey);
  const auto nameStr = name.c_str();
#else
  const auto nameStr = "GX Static Texture";
#endif
  const size_t sourceBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  gfx::ConvertedTexture ahead{};
  const bool haveAhead = texture::preconvert::take(obj, keys.contentKey.textureHash, ahead);
  const auto createStart = std::chrono::steady_clock::now();
  auto handle = gfx::new_static_texture_2d(obj.width(), obj.height(), obj.mip_count(), obj.format(),
                                           {static_cast<const uint8_t*>(obj.data), sourceBytes}, false, nameStr,
                                           haveAhead ? &ahead : nullptr);
  texture::preconvert::note_fifo_time(haveAhead, std::chrono::duration_cast<std::chrono::microseconds>(
                                                     std::chrono::steady_clock::now() - createStart)
                                                     .count());
  ++s_stats.misses;
  s_stats.uploadBytes += texture_handle_size(handle);
  return handle;
}

// Content for a non-palette, non-replaced static source that missed the object cache. Draws recorded earlier in
// this frame see an in-place rewrite (its upload is encoded ahead of their pass), so a streaming texture already
// sampled this frame is replaced by a fresh one instead; earlier frames' draws are unaffected.
gfx::TextureHandle resolve_streaming_source(const GXTexObj_& obj, const TextureKeys& keys) {
  const TextureContentKey& contentKey = keys.contentKey;
  const XXH128_hash_t& digest = contentKey.textureHash;
  auto [it, inserted] = s_streamingSources.try_emplace(StreamingSourceKey{
      .data = obj.data,
      .width = obj.width(),
      .height = obj.height(),
      .format = obj.format(),
      .mipCount = obj.mip_count(),
  });
  auto& source = it->second;
  source.lastUsedFrame = s_frameCount;
  if (inserted) {
    source.digest = digest;
  } else if (!XXH128_isEqual(source.digest, digest)) {
    const bool recent =
        source.changeStreak != 0 && s_frameCount - source.lastChangeFrame <= texture::StreamingChangeWindowFrames;
    source.changeStreak = recent ? source.changeStreak + 1 : 1;
    source.lastChangeFrame = s_frameCount;
    source.digest = digest;
  }

  if (source.handle && XXH128_isEqual(source.handleDigest, digest)) {
    ++s_stats.streamingHits;
    return source.handle;
  }
  if (auto handle = find_content_texture(contentKey)) {
    return handle;
  }
  if (source.handle && source.handle->lastSampledFrame != s_frameCount) {
    const size_t sourceBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
    gfx::write_texture(*source.handle, {static_cast<const uint8_t*>(obj.data), sourceBytes});
    ++source.handle->contentVersion;
    source.handleDigest = digest;
    ++s_stats.streamingUpdates;
    s_stats.uploadBytes += texture_handle_size(source.handle);
    return source.handle;
  }
  if (source.handle || source.changeStreak >= 2) {
    source.handle = new_static_source_texture(obj, keys);
    source.handleDigest = digest;
    return source.handle;
  }
  auto handle = new_static_source_texture(obj, keys);
  cache_content_texture(contentKey, handle);
  return handle;
}
} // namespace

const TextureStats& texture_stats() noexcept { return s_stats; }

namespace texture {
GXState::CopyTextureRef resolve_copy_texture(const GXState::CopyTextureKey& key) noexcept {
  ZoneScoped;
  auto* copy = s_copyCache.pin(key);
  auto& current = g_gxState.copyTextures[key.dest];
  if (current && current.key != key) {
    s_copyCache.unpin(current.key);
  }
  if (copy) {
    ++s_stats.copyCacheHits;
  } else {
    auto handle = gfx::tex_copy_conv::needs_conversion(key.format)
                      ? gfx::new_conv_texture(key.width, key.height, key.format, "Copy Conv Texture")
                      : gfx::new_render_texture(key.width, key.height, GX_TF_RGBA8, "Resolved Texture");
    const uint64_t bytes = texture_handle_size(handle);
    copy = &s_copyCache.insert_pinned(key, {.handle = std::move(handle), .key = key}, bytes);
    ++s_stats.copyCacheMisses;
  }
  if (copy->revision == 0 || s_frameCount - copy->producedFrame > 1) {
    copy->consecutiveFrames = 0;
  } else if (s_frameCount != copy->producedFrame) {
    ++copy->consecutiveFrames;
  }
  copy->producedFrame = s_frameCount;
  ++copy->revision;
  current = *copy;
  update_cache_stats();
  invalidate_bindings();
  return current;
}

size_t texture_source_size(u32 format, u32 width, u32 height, u32 mipCount) noexcept {
  if (width == 0 || height == 0 || mipCount == 0) {
    return 0;
  }

  uint64_t total = 0;
  for (u32 mip = 0; mip < mipCount; ++mip) {
    const uint64_t mipWidth = std::max(width >> mip, 1u);
    const uint64_t mipHeight = std::max(height >> mip, 1u);
    switch (format) {
    case GX_TF_R8_PC:
      total += mipWidth * mipHeight;
      break;
    case GX_TF_RG8_PC:
      total += mipWidth * mipHeight * 2;
      break;
    case GX_TF_RGBA8_PC:
      total += mipWidth * mipHeight * 4;
      break;
    case GX_TF_BC1_PC:
      total += div_ceil(static_cast<u32>(mipWidth), 4) * div_ceil(static_cast<u32>(mipHeight), 4) * 8;
      break;
    case GX_TF_I4:
    case GX_TF_C4:
    case GX_TF_CMPR:
      total += div_ceil(static_cast<u32>(mipWidth), 8) * div_ceil(static_cast<u32>(mipHeight), 8) * 32;
      break;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_C8:
      total += div_ceil(static_cast<u32>(mipWidth), 8) * div_ceil(static_cast<u32>(mipHeight), 4) * 32;
      break;
    case GX_TF_IA8:
    case GX_TF_RGB565:
    case GX_TF_RGB5A3:
    case GX_TF_C14X2:
      total += div_ceil(static_cast<u32>(mipWidth), 4) * div_ceil(static_cast<u32>(mipHeight), 4) * 32;
      break;
    case GX_TF_RGBA8:
      total += div_ceil(static_cast<u32>(mipWidth), 4) * div_ceil(static_cast<u32>(mipHeight), 4) * 64;
      break;
    default:
      return 0;
    }
  }
  CHECK(total <= SIZE_MAX, "texture source size overflow");
  return static_cast<size_t>(total);
}

size_t tlut_source_size(u16 numEntries) noexcept { return static_cast<size_t>(numEntries) * sizeof(u16); }

void invalidate_bindings() noexcept { s_pendingInvalidations.fetch_add(1, std::memory_order_release); }

u32 palette_content_id(const void* data, size_t size, u32 format) noexcept {
  static absl::flat_hash_map<SourceKeyCacheKey, u32> ids;
  static u32 next = 0x80000000u; // objects count up from 1
  if (ids.size() >= 16384) {
    ids.clear();
  }
  const auto [it, inserted] = ids.try_emplace({XXH3_128bits_withSeed(data, size, (uint64_t{size} << 8) | format)}, next);
  if (inserted && ++next == 0) {
    next = 0x80000000u;
  }
  return it->second;
}

void invalidate_sources() noexcept {
  ++s_stats.sourceInvalidations;
  // Nothing was validated since the last bump, so every entry is already stale.
  if (!s_validationRevisionUsed) {
    return;
  }
  ++s_validationRevision;
  s_validationRevisionUsed = false;
  invalidate_bindings();
}

uint64_t current_bind_generation() noexcept {
  apply_pending_invalidations();
  return s_bindGeneration;
}

void invalidate_replacement(uint64_t replacementId) noexcept {
  const auto users = s_replacementUsers.find(replacementId);
  if (users == s_replacementUsers.end()) {
    return;
  }

  auto texObjIds = std::move(users->second);
  s_replacementUsers.erase(users);
  for (const u32 texObjId : texObjIds) {
    const auto it = s_textureObjectCaches.find(texObjId);
    if (it == s_textureObjectCaches.end()) {
      continue;
    }
    const CachedTextureEntry entry = it->second;
    s_textureObjectCaches.erase(it);
    clear_texture_dependency(texObjId, entry.tlutObjId, 0);
  }
}

gfx::TextureHandle resolve_static_texture(const GXTexObj_& obj) {
  ZoneScoped;

  SourceProbe probe;
  if (obj.texObjId != 0) {
    if (const auto it = s_textureObjectCaches.find(obj.texObjId); it != s_textureObjectCaches.end()) {
      auto& entry = it->second;
      if (entry.handle && entry.texDataVersion == obj.texDataVersion && entry.tlutObjId == 0 &&
          entry.handle->contentVersion == entry.contentVersion && validate_texture_entry(entry, obj, nullptr, &probe)) {
        entry.lastUsedFrame = s_frameCount;
        ++s_stats.objectHits;
        return entry.handle;
      }
    }
  }

  const size_t textureBytes = texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  // A reused digest must be stamped with the generation sampled before it was hashed.
  const uint64_t textureGeneration = probe.hashed ? probe.generation : source_generation(obj.data, textureBytes);
  gfx::TextureHandle handle;
  uint64_t replacementId = 0;
  std::optional<TextureKeys> keys;
  if (!use_replacement(gfx::texture_replacement::find_pointer_replacement(obj), handle, replacementId)) {
    const bool buildSourceKey = gfx::texture_replacement::should_build_source_key(obj.width(), obj.height(), obj.format()) || BuildSourceKeyForDebug;
    keys = hash_texture_source(obj, nullptr, buildSourceKey, probe);
    if (keys->sourceKey.has_value()) {
      use_replacement(gfx::texture_replacement::find_source_replacement(obj, *keys->sourceKey), handle, replacementId);
    }
  }
  if (!handle) {
    if (!keys.has_value()) {
      keys = hash_texture_source(obj, nullptr, BuildSourceKeyForDebug, probe);
    }
    // A pending replacement keeps the shared vanilla texture; only unreplaced sources may stream.
    if (replacementId == 0) {
      handle = resolve_streaming_source(obj, *keys);
    } else {
      handle = find_content_texture(keys->contentKey);
      if (!handle) {
        handle = new_static_source_texture(obj, *keys);
        cache_content_texture(keys->contentKey, handle);
      }
    }
  }
  if (!obj.no_cache()) {
    const SourceStamp textureStamp =
        keys.has_value() ? make_stamp(keys->contentKey.textureHash, textureGeneration) : SourceStamp{};
    store_cached_texture(obj, handle, 0, 0, replacementId, textureStamp);
  }
  return handle;
}

gfx::TextureHandle resolve_static_palette_texture(const GXTexObj_& obj, const GXTlutObj_& tlut) {
  ZoneScoped;

  SourceProbe probe;
  if (obj.texObjId != 0) {
    if (const auto it = s_textureObjectCaches.find(obj.texObjId); it != s_textureObjectCaches.end()) {
      auto& entry = it->second;
      if (entry.handle && entry.texDataVersion == obj.texDataVersion && entry.tlutObjId == tlut.tlutObjId &&
          entry.tlutDataVersion == tlut.tlutDataVersion && validate_texture_entry(entry, obj, &tlut, &probe)) {
        entry.lastUsedFrame = s_frameCount;
        if (auto tlutIt = s_tlutObjectCaches.find(tlut.tlutObjId); tlutIt != s_tlutObjectCaches.end()) {
          tlutIt->second.lastUsedFrame = s_frameCount;
        }
        ++s_stats.objectHits;
        return entry.handle;
      }
      // Other colors for the same texture: its own bytes need no second look.
      if (!probe.hashed && entry.texture.valid && entry.texDataVersion == obj.texDataVersion &&
          entry.validationRevision == s_validationRevision) {
        probe = {.digest = entry.texture.digest, .generation = entry.texture.generation, .hashed = true};
      }
    }
  }

  const uint64_t textureGeneration =
      probe.hashed ? probe.generation
                   : source_generation(obj.data,
                                       texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count()));
  const uint64_t tlutGeneration = source_generation(tlut.data, tlut_source_size(tlut.numEntries));
  gfx::TextureHandle handle;
  uint64_t replacementId = 0;
  std::optional<TextureKeys> keys;
  if (!use_replacement(gfx::texture_replacement::find_pointer_replacement(obj), handle, replacementId)) {
    keys = hash_texture_source(obj, &tlut, gfx::texture_replacement::should_build_source_key(obj.width(), obj.height(), obj.format()), probe);
    if (keys->sourceKey.has_value()) {
      use_replacement(gfx::texture_replacement::find_source_replacement(obj, *keys->sourceKey), handle, replacementId);
    }
  }
  if (!handle) {
    if (!keys.has_value()) {
      keys = hash_texture_source(obj, &tlut, false, probe);
    }
    handle = find_content_texture(keys->contentKey);
    if (!handle) {
      const size_t textureBytes = texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
      const size_t tlutBytes = tlut_source_size(tlut.numEntries);
      auto converted = gfx::convert_texture_palette(obj.format(), obj.width(), obj.height(), obj.mip_count(),
                                                    {static_cast<const u8*>(obj.data), textureBytes}, tlut.format,
                                                    tlut.numEntries, {static_cast<const u8*>(tlut.data), tlutBytes});
      if (converted.data.empty()) {
        return {};
      }
      handle = gfx::new_static_texture_2d(obj.width(), obj.height(), obj.mip_count(), GX_TF_RGBA8_PC,
                                          {converted.data.data(), converted.data.size()}, false,
                                          "GX Static Palette Texture");
      handle->hasArbitraryMips = converted.hasArbitraryMips;
      ++s_stats.misses;
      s_stats.uploadBytes += texture_handle_size(handle);
      cache_content_texture(std::move(keys->contentKey), handle);
    }
  }
  if (!obj.no_cache() && !tlut.no_cache()) {
    SourceStamp textureStamp;
    SourceStamp tlutStamp;
    if (keys.has_value()) {
      textureStamp = make_stamp(keys->contentKey.textureHash, textureGeneration);
      tlutStamp = make_stamp(keys->contentKey.tlutHash, tlutGeneration);
    }
    store_cached_texture(obj, handle, tlut.tlutObjId, tlut.tlutDataVersion, replacementId, textureStamp, tlutStamp);
  }
  return handle;
}

void (*g_frameHook)() = nullptr; // the port's own registrations, on the thread that uses them

void end_frame() noexcept {
  if (g_frameHook != nullptr) g_frameHook();
  const auto streamingStats = gfx::texture_replacement::process_streaming();
  s_stats.pendingLoads = streamingStats.pendingLoads;
  s_stats.publishes = streamingStats.publishes;
  s_stats.publishBytes = streamingStats.publishBytes;
  TracyPlot("aurora: textureUploadBytes", static_cast<int64_t>(s_stats.uploadBytes));
  TracyPlot("aurora: textureHashedBytes", static_cast<int64_t>(s_stats.hashedBytes));
  TracyPlot("aurora: textureObjectHits", static_cast<int64_t>(s_stats.objectHits));
  TracyPlot("aurora: textureContentHits", static_cast<int64_t>(s_stats.contentHits));
  TracyPlot("aurora: textureStreamingUpdates", static_cast<int64_t>(s_stats.streamingUpdates));
  TracyPlot("aurora: textureStreamingHits", static_cast<int64_t>(s_stats.streamingHits));
  TracyPlot("aurora: textureCacheBytes", static_cast<int64_t>(s_contentCache.cached_bytes()));
  TracyPlot("aurora: textureCacheEntries", static_cast<int64_t>(s_contentCache.cached_count()));
  TracyPlot("aurora: copyTextureCacheBytes", static_cast<int64_t>(s_stats.copyCacheBytes));
  TracyPlot("aurora: copyTextureCacheEntries", static_cast<int64_t>(s_stats.copyCacheEntries));
  TracyPlot("aurora: copyTextureCacheHits", static_cast<int64_t>(s_stats.copyCacheHits));
  TracyPlot("aurora: copyTextureCacheMisses", static_cast<int64_t>(s_stats.copyCacheMisses));
  TracyPlot("aurora: copyTextureCacheEvictions", static_cast<int64_t>(s_stats.copyCacheEvictions));
  TracyPlot("aurora: currentCopyTextureBytes", static_cast<int64_t>(s_copyCache.pinned_bytes()));
  TracyPlot("aurora: texturePendingReplacementLoads", static_cast<int64_t>(s_stats.pendingLoads));
  TracyPlot("aurora: textureReplacementPublishes", static_cast<int64_t>(s_stats.publishes));
  TracyPlot("aurora: textureReplacementPublishBytes", static_cast<int64_t>(s_stats.publishBytes));

  {
    // Every 1200 frames: what the checks of guest textures cost.
    static uint64_t frames = 0, hashed = 0, checks = 0, uploads = 0, misses = 0;
    hashed += s_stats.hashedBytes;
    checks += s_stats.sourceInvalidations;
    uploads += s_stats.uploadBytes;
    misses += s_stats.misses;
    if (++frames == 1200) {
      std::fprintf(stderr, "[textures] per frame: %.0f KiB checked, %.1f rounds of checks, %.2f new (%.0f KiB)\n",
                   double(hashed) / 1024 / 1200, double(checks) / 1200, double(misses) / 1200, double(uploads) / 1024 / 1200);
      frames = hashed = checks = uploads = misses = 0;
    }
  }
  s_stats = {};
  s_stats.pendingLoads = streamingStats.pendingLoads;
  s_stats.publishes = streamingStats.publishes;
  s_stats.publishBytes = streamingStats.publishBytes;
  ++s_frameCount;
  apply_pending_invalidations();
  sweep_object_caches();
  s_copyCache.end_frame();
  s_contentCache.end_frame();
  update_cache_stats();
}

void shutdown() noexcept {
  clear_copy_texture_cache();
  s_copyCache.set_budget(gfx::RenderTextureCacheLimits.bytes);
  s_textureObjectCaches.clear();
  s_tlutObjectCaches.clear();
  s_replacementUsers.clear();
  s_streamingSources.clear();
  s_contentCache.clear();
  s_sourceKeyCache.clear();
  s_contentCache.set_budget(ContentCacheBudgetBytes);
  s_frameCount = 0;
  s_bindGeneration = 1;
  s_pendingInvalidations.store(0, std::memory_order_release);
  s_pendingCacheClears.store(0, std::memory_order_release);
  s_stats = {};
}

void set_content_cache_budget_for_testing(uint64_t bytes) noexcept {
  s_contentCache.set_budget(bytes);
  update_cache_stats();
}

void set_copy_cache_budget_for_testing(uint64_t bytes) noexcept {
  s_copyCache.set_budget(bytes);
  update_cache_stats();
}
} // namespace texture

void evict_texture_object(u32 texObjId) noexcept {
  if (const auto it = s_textureObjectCaches.find(texObjId); it != s_textureObjectCaches.end()) {
    const CachedTextureEntry entry = it->second;
    s_textureObjectCaches.erase(it);
    clear_texture_dependency(texObjId, entry);
  }
  // If there is a loaded slot with this ID, mark it as no_cache to avoid inserting it when it's resolved.
  // This also handles the case where the texture was created, loaded, and immediately destroyed before we resolved it.
  for (auto& obj : g_gxState.loadedTextures) {
    if (obj.texObjId == texObjId) {
      obj.set_no_cache(true);
    }
  }
}

void evict_tlut_object(u32 tlutObjId) noexcept {
  if (const auto it = s_tlutObjectCaches.find(tlutObjId); it != s_tlutObjectCaches.end()) {
    for (const u32 texObjId : it->second.staticTextureUsers) {
      if (const auto textureIt = s_textureObjectCaches.find(texObjId); textureIt != s_textureObjectCaches.end()) {
        const uint64_t replacementId = textureIt->second.replacementId;
        s_textureObjectCaches.erase(textureIt);
        clear_texture_dependency(texObjId, 0, replacementId);
      }
    }
    s_tlutObjectCaches.erase(it);
  }
  for (auto& obj : g_gxState.loadedTluts) {
    if (obj.tlutObjId == tlutObjId) {
      obj.set_no_cache(true);
    }
  }
  texture::invalidate_bindings();
}

void clear_copy_texture_cache() noexcept {
  g_gxState.copyTextures.clear();
  s_copyCache.clear();
  update_cache_stats();
  texture::invalidate_bindings();
}

void clear_static_texture_cache() noexcept { s_pendingCacheClears.fetch_add(1, std::memory_order_release); }

void evict_copy_texture(const void* dest) noexcept {
  g_gxState.copyTextures.erase(dest);
  s_copyCache.erase_if([&](const auto& key) { return key.dest == dest; });
  update_cache_stats();
  texture::invalidate_bindings();
}

void resolve_sampled_textures(const ShaderInfo& info) noexcept {
  ZoneScoped;
  apply_pending_invalidations();

  for (u32 i = 0; i < MaxTextures; ++i) {
    if (!info.sampledTextures.test(i)) {
      continue;
    }

    GXTexObj_ obj = g_gxState.loadedTextures[i];
		if (obj.format() == GX_TF_Z8 || obj.format() == GX_TF_Z16 || obj.format() == GX_TF_Z24X8) {
			obj.mFormat &= 0xF;
		}
    auto& textureBind = g_gxState.textures[i];
    if (textureBind.generation == s_bindGeneration && obj.texObjId != 0 &&
        obj.texObjId == textureBind.texObj.texObjId && obj.texDataVersion == textureBind.texObj.texDataVersion) {
      touch_bound_texture(obj);
      // Every draw of a frame binds textures resolved here first (fifo::end_frame clears the draw cache), so this
      // marks everything a streaming rewrite later in the frame must not touch.
      if (textureBind.ref) {
        textureBind.ref->lastSampledFrame = s_frameCount;
      }
      continue;
    }

    gfx::TextureHandle handle;
    const auto copyIt = g_gxState.copyTextures.find(obj.data);
    const GXState::CopyTextureRef* copyRef = copyIt != g_gxState.copyTextures.end() ? &copyIt->second : nullptr;
    if (is_palette_format(obj.format())) {
      const auto tlutIdx = static_cast<size_t>(obj.tlut);
      if (tlutIdx < g_gxState.loadedTluts.size()) {
        const auto& tlut = g_gxState.loadedTluts[tlutIdx];
        if (tlut.data != nullptr) {
          if (copyRef != nullptr) {
            handle = resolve_dynamic_palette_texture(obj, *copyRef, tlut);
          } else if (obj.has_data()) {
            handle = texture::resolve_static_palette_texture(obj, tlut);
          }
        }
      }
    } else if (copyRef != nullptr) {
      handle = copyRef->handle;
    } else if (obj.has_data()) {
      handle = texture::resolve_static_texture(obj);
    }

    obj.mFormat = resolved_format_for_handle(handle);
    textureBind = gfx::TextureBind{obj, std::move(handle), s_bindGeneration};
    if (textureBind.ref) {
      textureBind.ref->lastSampledFrame = s_frameCount;
    }
  }
}
} // namespace aurora::gx

#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback) __attribute__((weak)); // perf.cfg (switch/src)
#endif

namespace aurora::gx::texture {
namespace preconvert {
namespace {
constexpr Module PLog{"aurora::gx::preconvert"};

struct Key {
  const void* data = nullptr;
  u32 width = 0, height = 0, format = 0, mips = 0;
  bool operator==(const Key& rhs) const = default;
};
struct KeyHash {
  size_t operator()(const Key& k) const noexcept {
    return std::hash<const void*>()(k.data) ^ (size_t(k.width) << 1) ^ (size_t(k.height) << 17) ^
           (size_t(k.format) << 33) ^ (size_t(k.mips) << 41);
  }
};
enum class State { Queued, Running, Done };
struct Entry {
  State state = State::Queued;
  XXH128_hash_t hash{};
  gfx::ConvertedTexture result{};
  size_t bytes = 0;
  uint64_t seq = 0;
};
struct HashKey {
  XXH128_hash_t h;
  bool operator==(const HashKey& o) const noexcept { return XXH128_isEqual(h, o.h); }
};
struct HashKeyHash {
  size_t operator()(const HashKey& k) const noexcept { return size_t(k.h.low64 ^ (k.h.high64 * 31)); }
};

std::mutex s_mutex;
std::condition_variable s_work, s_done;
std::unordered_map<Key, Entry, KeyHash> s_entries;
std::deque<Key> s_queue;
std::deque<std::pair<Key, uint64_t>> s_doneOrder;
size_t s_doneBytes = 0;
uint64_t s_seq = 0;
// contents already uploaded once: a later describe of the same texture (the game rebinding it) converts nothing
std::unordered_map<HashKey, char, HashKeyHash> s_uploaded;
std::deque<HashKey> s_uploadedOrder;
// textures already asked for or drawn, so a bind asks only for new ones
std::unordered_set<Key, KeyHash> s_seen;
std::deque<Key> s_seenOrder;
bool s_started = false;
int s_workers = -1;
struct Stats {
  uint64_t atBind = 0, requested = 0, converted = 0, alreadyUploaded = 0, dropped = 0, evicted = 0;
  uint64_t used = 0, waited = 0, waitUs = 0, stolen = 0, mismatched = 0, notFound = 0, uses = 0;
  uint64_t fifoAheadN = 0, fifoAheadUs = 0, fifoSelfN = 0, fifoSelfUs = 0, fifoSelfMaxUs = 0;
} s_stats;

int worker_count() {
#if defined(__SWITCH__)
  return std::clamp(kartpad_opt ? kartpad_opt("texture_workers", 1) : 1, 0, 2);
#else
  const char* env = std::getenv("AURORA_TEXTURE_WORKERS");
  return env ? std::clamp(std::atoi(env), 0, 4) : 1;
#endif
}
size_t budget_bytes() {
#if defined(__SWITCH__)
  return size_t(std::clamp(kartpad_opt ? kartpad_opt("texture_ahead_mb", 64) : 64, 8, 256)) << 20;
#else
  return size_t(256) << 20;
#endif
}
bool worth_it(u32 format, size_t sourceBytes) {
  switch (format) {
  case GX_TF_I4:
  case GX_TF_I8:
  case GX_TF_IA4:
  case GX_TF_IA8:
  case GX_TF_RGB565:
  case GX_TF_RGB5A3:
  case GX_TF_RGBA8:
  case GX_TF_CMPR:
    return sourceBytes >= 2048; // tiny ones convert in microseconds
  default:
    return false; // palette formats need their TLUT; PC formats upload as they are
  }
}

void remember_uploaded_locked(const XXH128_hash_t& hash) {
  if (!s_uploaded.emplace(HashKey{hash}, 0).second) return;
  s_uploadedOrder.push_back(HashKey{hash});
  if (s_uploadedOrder.size() > 16384) {
    s_uploaded.erase(s_uploadedOrder.front());
    s_uploadedOrder.pop_front();
  }
}

void worker_main() {
  std::vector<uint8_t> copy;
  for (;;) {
    Key key;
    {
      std::unique_lock lock(s_mutex);
      s_work.wait(lock, [] { return !s_queue.empty(); });
      key = s_queue.front();
      s_queue.pop_front();
      const auto it = s_entries.find(key);
      if (it == s_entries.end() || it->second.state != State::Queued) continue; // taken back by the fifo thread
      it->second.state = State::Running;
    }
    const size_t bytes = texture_source_size(key.format, key.width, key.height, key.mips);
    copy.assign(static_cast<const uint8_t*>(key.data), static_cast<const uint8_t*>(key.data) + bytes);
    const XXH128_hash_t hash = XXH3_128bits(copy.data(), copy.size());
    bool skip;
    {
      std::lock_guard lock(s_mutex);
      skip = s_uploaded.contains(HashKey{hash});
    }
    gfx::ConvertedTexture result{};
    if (!skip) {
      result = gfx::convert_texture(key.format, gfx::static_texture_format(key.format, key.mips), key.width,
                                    key.height, key.mips, {copy.data(), copy.size()});
    }
    {
      std::lock_guard lock(s_mutex);
      const auto it = s_entries.find(key);
      if (skip || result.data.empty()) {
        if (skip) ++s_stats.alreadyUploaded;
        if (it != s_entries.end()) s_entries.erase(it);
      } else if (it != s_entries.end()) {
        ++s_stats.converted;
        it->second.state = State::Done;
        it->second.hash = hash;
        it->second.bytes = result.data.size();
        it->second.result = std::move(result);
        it->second.seq = ++s_seq;
        s_doneBytes += it->second.bytes;
        s_doneOrder.emplace_back(key, it->second.seq);
        // over the budget: the oldest results nobody drew go (a room loaded but not entered)
        while (s_doneBytes > budget_bytes() && !s_doneOrder.empty()) {
          const auto [oldKey, oldSeq] = s_doneOrder.front();
          s_doneOrder.pop_front();
          const auto old = s_entries.find(oldKey);
          if (old != s_entries.end() && old->second.state == State::Done && old->second.seq == oldSeq) {
            s_doneBytes -= old->second.bytes;
            s_entries.erase(old);
            s_seen.erase(oldKey); // its next bind asks again
            ++s_stats.evicted;
          }
        }
      }
    }
    s_done.notify_all();
  }
}

void log_stats_locked() {
  const auto& s = s_stats;
  PLog.info("Textures converted ahead: {} asked, {} converted, {} already on the GPU, {} dropped, {} expired, {} asked at bind | at "
            "draw: {} used ({} after waiting {:.1f} ms in all), {} not started, {} changed, {} not asked | {} KiB held | fifo "
            "texture creation: ready ahead {} in {:.1f} ms, converted there {} in {:.1f} ms (longest {:.1f})",
            s.requested, s.converted, s.alreadyUploaded, s.dropped, s.evicted, s.atBind, s.used, s.waited,
            double(s.waitUs) / 1000.0, s.stolen, s.mismatched, s.notFound, s_doneBytes >> 10, s.fifoAheadN,
            double(s.fifoAheadUs) / 1000.0, s.fifoSelfN, double(s.fifoSelfUs) / 1000.0,
            double(s.fifoSelfMaxUs) / 1000.0);
}
} // namespace

void note_fifo_time(bool ahead, int64_t us) {
  std::lock_guard lock(s_mutex);
  if (ahead) {
    ++s_stats.fifoAheadN;
    s_stats.fifoAheadUs += uint64_t(us);
  } else {
    ++s_stats.fifoSelfN;
    s_stats.fifoSelfUs += uint64_t(us);
    s_stats.fifoSelfMaxUs = std::max<uint64_t>(s_stats.fifoSelfMaxUs, uint64_t(us));
  }
}

// at draw time, on the fifo thread
bool take(const GXTexObj_& obj, const XXH128_hash_t& hash, gfx::ConvertedTexture& out) {
  if (s_workers <= 0) return false;
  const Key key{obj.data, obj.width(), obj.height(), obj.format(), obj.mip_count()};
  std::unique_lock lock(s_mutex);
  remember_uploaded_locked(hash);
  if (s_seen.insert(key).second) {
    s_seenOrder.push_back(key);
  }
  const bool logNow = ++s_stats.uses % 200 == 0;
  bool ok = false;
  auto it = s_entries.find(key);
  if (it == s_entries.end()) {
    ++s_stats.notFound;
  } else if (it->second.state == State::Queued) {
    s_entries.erase(it); // not started: converting it here is as quick
    ++s_stats.stolen;
  } else {
    if (it->second.state == State::Running) {
      const auto t0 = std::chrono::steady_clock::now();
      s_done.wait_for(lock, std::chrono::milliseconds(500), [&] {
        const auto e = s_entries.find(key);
        return e == s_entries.end() || e->second.state != State::Running;
      });
      ++s_stats.waited;
      s_stats.waitUs += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0)
                            .count();
      it = s_entries.find(key);
    }
    if (it != s_entries.end() && it->second.state == State::Done) {
      if (XXH128_isEqual(it->second.hash, hash)) {
        out = std::move(it->second.result);
        ok = true;
        ++s_stats.used;
      } else {
        ++s_stats.mismatched;
      }
      s_doneBytes -= it->second.bytes;
      s_entries.erase(it);
    } else if (it != s_entries.end()) {
      ++s_stats.notFound; // still running after 500 ms
    }
  }
  if (logNow) log_stats_locked();
  return ok;
}
} // namespace preconvert

void preconvert_request(const GXTexObj_& obj, bool atBind) noexcept {
  using namespace preconvert;
  if (!obj.has_data() || obj.width() == 0 || obj.height() == 0) return;
  const u32 mips = obj.mip_count();
  if (!worth_it(obj.format(), texture_source_size(obj.format(), obj.width(), obj.height(), mips))) return;
  std::lock_guard lock(s_mutex);
  if (!s_started) {
    s_started = true;
    s_workers = worker_count();
    for (int i = 0; i < s_workers; ++i) std::thread(worker_main).detach();
    PLog.info("Texture conversion ahead: {} worker(s), {} MiB for finished ones", s_workers, budget_bytes() >> 20);
  }
  if (s_workers <= 0) return;
  const Key key{obj.data, obj.width(), obj.height(), obj.format(), mips};
  if (s_entries.contains(key)) return;
  if (atBind) {
    if (s_seen.contains(key)) return;
    ++s_stats.atBind;
  }
  if (s_seen.insert(key).second) {
    s_seenOrder.push_back(key);
    if (s_seenOrder.size() > 32768) {
      s_seen.erase(s_seenOrder.front());
      s_seenOrder.pop_front();
    }
  }
  if (s_queue.size() >= 1024) {
    ++s_stats.dropped;
    return;
  }
  ++s_stats.requested;
  s_entries.emplace(key, Entry{});
  s_queue.push_back(key);
  s_work.notify_one();
}
} // namespace aurora::gx::texture
