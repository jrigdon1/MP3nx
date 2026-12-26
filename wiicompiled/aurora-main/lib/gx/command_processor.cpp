#include "command_processor.hpp"

#include "../gfx/hash.hpp"
#include "../gfx/presentation.hpp"
#include "../gfx/recording.hpp"
#include "../internal.hpp"
#include "dolphin/gd/GDGeometry.h"
#include "dolphin/gx/GXAurora.h"
#include "frame_interpolation.hpp"
#include "gx.hpp"
#include "mesh.hpp"
#include "pipeline.hpp"
#include "../gfx/pipeline_cache.hpp"
#include "readback.hpp"
#include "regs.hpp"
#include "shader_info.hpp"
#include "texture.hpp"

#include <tracy/Tracy.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <unordered_map>
#include <vector>
#include <atomic>
#include <memory>

#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback);
#endif

namespace aurora::gx::fifo {
namespace {
constexpr Module Log{"aurora::gx::fifo"};

u32 prepare_idx_buffer(ByteBuffer& buf, GXPrimitive prim, u16 vtxStart, u16 vtxCount) noexcept {
	if (prim == GX_LINES || prim == GX_LINESTRIP || prim == GX_POINTS) {
		constexpr std::array<u16, 6> indices{0, 1, 3, 3, 2, 0};
		buf.append(indices);
		return indices.size();
	}

	struct Pattern {
		std::vector<u16> indices;
		u32 vertices = 0;
	};
	static std::array<Pattern, 4> patterns;
	size_t slot;
	u32 count;
	if (prim == GX_QUADS) {
		slot = 0;
		count = (u32(vtxCount) / 4) * 6 + (vtxCount % 4 == 3 ? 3 : 0);
	} else if (prim == GX_TRIANGLES) {
		slot = 1;
		count = vtxCount - vtxCount % 3;
	} else if (prim == GX_TRIANGLEFAN) {
		slot = 2;
		count = vtxCount;
		if (vtxCount > 3) {
			count = (u32(vtxCount) - 2) * 3;
		}
	} else if (prim == GX_TRIANGLESTRIP) {
		slot = 3;
		count = vtxCount;
		if (vtxCount > 3) {
			count = (u32(vtxCount) - 2) * 3;
		}
	} else {
		FATAL("unsupported primitive type {}", static_cast<u32>(prim));
	}

	if (count == 0) {
		return 0;
	}

	auto& pattern = patterns[slot];
	if (pattern.vertices < vtxCount) {
		pattern.indices.reserve(count);
		for (u32 v = pattern.vertices; v < vtxCount; ++v) {
			if (prim == GX_QUADS) {
				pattern.indices.insert(pattern.indices.end(), {u16(v), u16(v + 1), u16(v + 2),
					u16(v + 2), u16(v + 3), u16(v)});
				v += 3;
				pattern.vertices = v + 1;
			} else if (prim == GX_TRIANGLES || v < 3) {
				pattern.indices.push_back(static_cast<u16>(v));
			} else if (prim == GX_TRIANGLEFAN) {
				pattern.indices.insert(pattern.indices.end(), {0, u16(v - 1), u16(v)});
			} else if ((v & 1) == 0) {
				pattern.indices.insert(pattern.indices.end(), {u16(v - 2), u16(v - 1), u16(v)});
			} else {
				pattern.indices.insert(pattern.indices.end(), {u16(v - 1), u16(v - 2), u16(v)});
			}
		}
		pattern.vertices = std::max(pattern.vertices, u32(vtxCount));
	}

	const size_t offset = buf.size();
	buf.append(pattern.indices.data(), count * sizeof(u16));
	if (vtxStart != 0) {
		auto* indices = reinterpret_cast<u16*>(buf.data() + offset);
		for (u32 i = 0; i < count; ++i) {
			indices[i] = static_cast<u16>(indices[i] + vtxStart);
		}
	}
	return count;
}

// GX FIFO opcodes - use CP_ prefix to avoid clashing with GXCommandList.h macros
constexpr u8 CP_CMD_NOP = GX_NOP;
constexpr u8 CP_CMD_LOAD_CP_REG = GX_LOAD_CP_REG;
constexpr u8 CP_CMD_LOAD_XF_REG = GX_LOAD_XF_REG;
constexpr u8 CP_CMD_LOAD_INDX_A = GX_LOAD_INDX_A;
constexpr u8 CP_CMD_LOAD_INDX_B = GX_LOAD_INDX_B;
constexpr u8 CP_CMD_LOAD_INDX_C = GX_LOAD_INDX_C;
constexpr u8 CP_CMD_LOAD_INDX_D = GX_LOAD_INDX_D;
constexpr u8 CP_CMD_CALL_DL = GX_CMD_CALL_DL;
constexpr u8 CP_CMD_INVAL_VTX = GX_CMD_INVL_VC;
constexpr u8 CP_CMD_LOAD_BP_REG = GX_LOAD_BP_REG & GX_OPCODE_MASK;

// Primitive type mask
constexpr u8 CP_OPCODE_MASK = GX_OPCODE_MASK;
constexpr u8 CP_VAT_MASK = GX_VAT_MASK;

struct FogRangeLutKey {
  std::array<u16, 10> rangeK;
  f32 rangeCenter;
  f32 renderWidth;
  u32 targetWidth;

  bool operator==(const FogRangeLutKey&) const = default;
};

struct FogRangeLutEntry {
  FogRangeLutKey key;
  std::vector<f32> factors;
};

constexpr size_t MaxFogRangeLuts = 32;
std::vector<FogRangeLutEntry> sFogRangeLuts;

struct DrawCache {
  uint64_t targetLayoutKey = 0;
  PipelineConfig config{};
  ShaderInfo shaderInfo{};
  gfx::PipelineRef pipelineRef{};
  GXBindGroups bindGroups{};
  uint64_t bindGeneration = 0;
  GXVtxFmt fmt = GX_MAX_VTXFMT;
  u8 lineMode = 0;
  bool hasPipeline = false;
  gfx::Range uniformRange{};
  MatrixUse matrixUse{};      // by the shader; the position matrix comes with the draw
  bool indexedMatrices = false; // position matrices chosen by the vertices
  u32 uniformPnMtx = 0;       // position and normal matrices written in uniformRange
  gfx::Range fogRange{};
  FogRangeLutKey fogRangeKey{};
  bool hasFogRange = false;
  GXVtxFmt lastDrawFmt = GX_MAX_VTXFMT;
  // Frame interpolation state of the cached uniform block.
  uint32_t interpUniformBase = UINT32_MAX;
  u32 interpCurrentMatrix = 0;
  bool interpRecorded = false;
};
DrawCache sDrawCache;
// Uniform block of the draw being recorded for interpolation, in memory it can read back.
ByteBuffer sInterpolationUniform;

struct PnMtxUsage {
  uint16_t mask = 0;
  HashType topologySignature = 0;
};

// Position matrix slots a draw reads, and a hash of its per-vertex matrix-index stream.
PnMtxUsage pn_mtx_usage(const uint8_t* vertices, uint16_t vtxCount, uint32_t vtxStride) noexcept {
  if (g_gxState.vtxDesc[GX_VA_PNMTXIDX] != GX_DIRECT) {
    return {.mask = static_cast<uint16_t>(1u << std::min<uint32_t>(g_gxState.currentPnMtx, MaxPnMtx - 1))};
  }
  Hasher topology;
  topology.update(vtxCount);
  uint16_t mask = 0;
  for (uint16_t vertex = 0; vertex < vtxCount; ++vertex) {
    // Matrix-index attributes come first in a vertex and are one byte each.
    const uint8_t row = vertices[static_cast<size_t>(vertex) * vtxStride] & 0x3fu;
    topology.update(row);
    if (const uint32_t index = row / 3u; index < MaxPnMtx) {
      mask |= static_cast<uint16_t>(1u << index);
    }
  }
  return {.mask = mask, .topologySignature = static_cast<HashType>(topology.digest())};
}

// Mesh identity: vertex data without the matrix-index bytes, which only select palette slots,
// plus the arrays indexed attributes read from.
HashType draw_geometry_signature(const uint8_t* vertices, uint16_t vtxCount, uint32_t vtxStride) noexcept {
  Hasher hasher;
  hasher.update(vtxCount);
  hasher.update(vtxStride);
  uint32_t matrixPrefix = 0;
  for (int i = GX_VA_PNMTXIDX; i < GX_VA_POS; ++i) {
    matrixPrefix += g_gxState.vtxDesc[i] != GX_NONE ? 1 : 0;
  }
  matrixPrefix = std::min(matrixPrefix, vtxStride);
  if (matrixPrefix == 0) {
    hasher.update(vertices, static_cast<size_t>(vtxCount) * vtxStride);
  } else {
    for (uint16_t vertex = 0; vertex < vtxCount; ++vertex) {
      hasher.update(vertices + static_cast<size_t>(vertex) * vtxStride + matrixPrefix, vtxStride - matrixPrefix);
    }
  }
  for (int i = GX_VA_POS; i <= GX_VA_TEX7; ++i) {
    if (g_gxState.vtxDesc[i] != GX_INDEX8 && g_gxState.vtxDesc[i] != GX_INDEX16) {
      continue;
    }
    const auto& array = g_gxState.arrays[i];
    hasher.update(static_cast<uint32_t>(i));
    hasher.update(reinterpret_cast<uintptr_t>(array.data));
    hasher.update(array.stride);
  }
  return static_cast<HashType>(hasher.digest());
}

FogRangeLutKey fog_range_lut_key() noexcept {
  const auto& state = g_gxState.fog;
  const f32 logicalWidth = std::max(g_gxState.logicalViewport.width, 1.f);
  const f32 renderWidth = std::max(g_gxState.renderViewport.width, 1.f);
  return {
      .rangeK = state.rangeK,
      .rangeCenter = ((static_cast<f32>(state.rangeCenter) - g_gxState.logicalViewport.left) / logicalWidth) * 2.f -
                     1.f + (g_gxState.renderViewport.left / renderWidth) * 2.f,
      .renderWidth = renderWidth,
      .targetWidth = gfx::get_render_target_size().x,
  };
}

std::vector<f32> build_fog_range_lut(const FogRangeLutKey& key) {
  std::array<f32, 10> rangeK;
  for (u32 i = 0; i < rangeK.size(); ++i) {
    const u32 source = (i & ~1u) | (1u - (i & 1u));
    rangeK[i] = static_cast<f32>(key.rangeK[source]) / 64.f;
  }

  std::vector<f32> lut(key.targetWidth);
  for (u32 x = 0; x < key.targetWidth; ++x) {
    const f32 screenX = ((static_cast<f32>(x) + 0.5f) / key.renderWidth) * 2.f - 1.f;
    const f32 offset = screenX - key.rangeCenter;
    const f32 rangeIndex = std::clamp(9.f - std::abs(offset) * 9.f, 0.f, 9.f);
    const u32 lower = static_cast<u32>(rangeIndex);
    const u32 upper = std::min(lower + 1, 9u);
    const f32 fraction = rangeIndex - static_cast<f32>(lower);
    const f32 k = std::max(rangeK[lower] * (1.f - fraction) + rangeK[upper] * fraction, 0.000001f);
    lut[x] = std::sqrt(offset * offset + k * k) / k;
  }
  return lut;
}

const std::vector<f32>& resolve_fog_range_lut(const FogRangeLutKey& key) {
  for (const auto& entry : sFogRangeLuts) {
    if (entry.key == key) {
      return entry.factors;
    }
  }
  if (sFogRangeLuts.size() == MaxFogRangeLuts) {
    sFogRangeLuts.erase(sFogRangeLuts.begin());
  }
  sFogRangeLuts.emplace_back(FogRangeLutEntry{key, build_fog_range_lut(key)});
  return sFogRangeLuts.back().factors;
}

gfx::Range push_fog_range_lut(const FogRangeLutKey& key) {
  const auto& lut = resolve_fog_range_lut(key);
  return gfx::push_storage(reinterpret_cast<const u8*>(lut.data()), lut.size() * sizeof(f32));
}

u8 line_mode_for_prim(GXPrimitive prim) noexcept {
  switch (prim) {
  case GX_LINES:
    return 1;
  case GX_LINESTRIP:
    return 2;
  case GX_POINTS:
    return 3;
  default:
    return 0;
  }
}
} // namespace

static void handle_draw(u8 cmd, ByteReader& reader) noexcept;
static void handle_aurora(ByteReader& reader) noexcept;

ProcessResult process(const u8* data, u32 size) noexcept {
  ZoneScoped;
  ByteReader reader{{data, size}};

  while (!reader.empty()) {
    const u8 cmd = reader.read<u8>();
    u8 opcode = cmd & CP_OPCODE_MASK;

    switch (opcode) {
    case CP_CMD_NOP:
      continue;

    case CP_CMD_LOAD_BP_REG: {
      const u32 value = reader.read<u32>();
      handle_bp(value);
      if (reg_get(value, 8, 24) == 0x48) {
        return {static_cast<u32>(reader.offset()), false, true, static_cast<u16>(value)};
      }
      if (reg_get(value, 8, 24) == GX_BP_REG_DRAWDONE) {
        return {static_cast<u32>(reader.offset()), true};
      }
      break;
    }

    case CP_CMD_LOAD_CP_REG: {
      const u8 addr = reader.read<u8>();
      handle_cp(addr, reader.read<u32>());
      break;
    }

    case CP_CMD_LOAD_XF_REG: {
      const u32 header = reader.read<u32>();
      const u32 count = ((header >> 16) & 0xFFFF) + 1;
      const u16 addr = header & 0xFFFF;
      if (count * sizeof(u32) > reader.remaining()) {
        // A count past the end of the buffer means the stream is out of step (seen in Prime 3's first level);
        // drop the rest of the buffer as the other malformed-command paths do instead of asserting.
        static int sLogged = 0;
        if (sLogged < 16) {
          ++sLogged;
          Log.warn("XF load overrun: {} words at 0x{:04X} at pos {}, have {} bytes; skipping the rest of the buffer",
                   count, addr, reader.offset(), reader.remaining());
        }
        reader.skip(reader.remaining());
        break;
      }
      handle_xf(addr, reader.take(count * sizeof(u32)));
      break;
    }

    case CP_CMD_LOAD_INDX_A:
    case CP_CMD_LOAD_INDX_B:
    case CP_CMD_LOAD_INDX_C:
    case CP_CMD_LOAD_INDX_D: {
      ZoneScopedN("LOAD_INDX");
      const u32 arrayType = GX_POS_MTX_ARRAY + (opcode - CP_CMD_LOAD_INDX_A) / 0x08;
      const u16 srcArrayIdx = reader.read<u16>();
      const u16 addrLen = reader.read<u16>();

      const u16 len = (addrLen >> 12) + 1;
      const u16 dstAddr = addrLen & 0x0FFF;
      auto const& array = g_gxState.arrays[arrayType];
      const u32 srcOffset = static_cast<u32>(srcArrayIdx) * array.stride;
      const u32 srcSize = static_cast<u32>(len) * sizeof(u32);
      if (array.data == nullptr || srcOffset > array.size || srcSize > array.size - srcOffset) {
        static int sLogged = 0;
        if (sLogged < 16) {
          ++sLogged;
          Log.warn("Skipping indexed XF load outside array {}: offset={}, size={}, array size={}", arrayType,
                   srcOffset, srcSize, array.data != nullptr ? array.size : 0);
        }
        break;
      }
      auto const* srcData = static_cast<const u8*>(array.data) + srcOffset;
      if (!copy_xf_data(dstAddr, srcData, len, array.le ? std::endian::little : std::endian::big)) {
#ifndef NDEBUG
        Log.debug("Unimplemented indexed XF load (opcode 0x{:02X}, dstAddr=%04x)", opcode, dstAddr);
#endif
      }
      break;
    }

    case CP_CMD_CALL_DL: {
      // Call display list: 8 bytes (address + size)
      Log.warn("Ignoring nested GX_CMD_CALL_DL");
      reader.skip(8);
      break;
    }

    case CP_CMD_INVAL_VTX: {
      for (auto& array : g_gxState.arrays) {
        array.cachedRange = {};
      }
      g_gxState.dirty |= DirtyImmediates;
      break;
    }

    case GX_AURORA: {
      handle_aurora(reader);
      break;
    }

    // Draw commands: 0x80-0xBF
    case GX_DRAW_QUADS:
    case GX_DRAW_TRIANGLES:
    case GX_DRAW_TRIANGLE_STRIP:
    case GX_DRAW_TRIANGLE_FAN:
    case GX_DRAW_LINES:
    case GX_DRAW_LINE_STRIP:
    case GX_DRAW_POINTS: {
      handle_draw(cmd, reader);
      break;
    }

    default:
      // Check if it's a draw command (0x80-0xBF range)
      if (cmd >= 0x80) {
        handle_draw(cmd, reader);
      } else {
        // Hex dump surrounding bytes for debugging
        {
          const size_t pos = reader.offset();
          size_t dumpStart = (pos > 17) ? pos - 17 : 0;
          size_t dumpEnd = (pos + 16 < size) ? pos + 16 : size;
          std::string hex;
          for (size_t i = dumpStart; i < dumpEnd; i++) {
            if (i == pos - 1)
              hex += fmt::format("[{:02x}]", data[i]);
            else
              hex += fmt::format(" {:02x}", data[i]);
          }
          static int sLogged = 0;
          if (sLogged < 16) {
            ++sLogged;
            Log.warn("command_processor: unknown opcode 0x{:02X} at pos {}, skipping the rest of the buffer",
                     cmd, reader.offset() - 1);
            Log.warn("  hex dump (pos {}-{}):{}", dumpStart, dumpEnd - 1, hex);
          }
        }
        reader.skip(reader.remaining());
      }
      break;
    }
  }
  return {size, false};
}

static void handle_draw_overrun(size_t totalVtxBytes, ByteReader& reader) noexcept {
  static int sLogged = 0;
  if (sLogged >= 64) {
    reader.skip(reader.remaining());
    return;
  }
  ++sLogged;
  // Hex dump around the draw command for debugging
  const size_t pos = reader.offset();
  const size_t size = reader.size();
  const u8* data = reader.data();
  size_t cmdPos = pos - 2 - 1; // opcode byte position (before vtxCount and pos++)
  size_t dumpStart = (cmdPos > 16) ? cmdPos - 16 : 0;
  size_t dumpEnd = (cmdPos + 32 < size) ? cmdPos + 32 : size;
  std::string hex;
  for (size_t i = dumpStart; i < dumpEnd; i++) {
    if (i == cmdPos)
      hex += fmt::format("[{:02x}]", data[i]);
    else
      hex += fmt::format(" {:02x}", data[i]);
  }
  Log.warn("draw vertex data overrun: need {} bytes at pos {}, have {}; skipping the rest of the buffer",
           totalVtxBytes, pos, reader.remaining());
  Log.warn("  hex dump around draw cmd (pos {}-{}):{}", dumpStart, dumpEnd - 1, hex);
  reader.skip(reader.remaining());
}

// Vertices a primitive actually uses: incomplete trailing primitives are never drawn, so they
// cannot join a later merged draw either.
static u16 usable_vertex_count(GXPrimitive prim, u16 vtxCount) noexcept {
  switch (prim) {
  case GX_QUADS:
    return vtxCount % 4 == 3 ? vtxCount : vtxCount - vtxCount % 4;
  case GX_TRIANGLES:
    return vtxCount - vtxCount % 3;
  case GX_TRIANGLESTRIP:
  case GX_TRIANGLEFAN:
    return vtxCount >= 3 ? vtxCount : 0;
  case GX_LINES:
    return vtxCount - vtxCount % 2;
  case GX_LINESTRIP:
    return vtxCount >= 2 ? vtxCount : 0;
  default:
    return vtxCount;
  }
}

static u32 calc_vtx_size(GXVtxFmt fmt) noexcept {
  u32 vtxSize = 0;
  const auto& vtxFmt = g_gxState.vtxFmts[fmt];
  for (int i = GX_VA_PNMTXIDX; i <= GX_VA_TEX7; ++i) {
    const auto& attrFmt = vtxFmt.attrs[i];
    switch (g_gxState.vtxDesc[i]) {
    case GX_NONE:
      break;
    case GX_DIRECT: {
      const auto attr = static_cast<GXAttr>(i);
      vtxSize += comp_type_size(attr, attrFmt.type) * comp_cnt_count(attr, attrFmt.cnt);
      break;
    }
    case GX_INDEX8:
      vtxSize += i == GX_VA_NRM && attrFmt.cnt == GX_NRM_NBT3 ? 3 : 1;
      break;
    case GX_INDEX16:
      vtxSize += i == GX_VA_NRM && attrFmt.cnt == GX_NRM_NBT3 ? 6 : 2;
      break;
    }
  }
  g_gxState.lastVtxFmt = fmt;
  g_gxState.lastVtxSize = vtxSize;
  return vtxSize;
}

// Vertex arrays already in this frame's storage buffer, by source address. AttrArray::cachedRange only covers the
// array that is current; a game that alternates between arrays would upload each one again on every switch and
// overrun the buffer (Metroid Prime 3 did). The hash catches data rewritten at the same address mid-frame.
struct ArrayUpload {
  u32 size;
  HashType hash;
  gfx::Range range;
  uint64_t generation; // guest writes to it, as of the hash
};
static std::unordered_map<const uint8_t*, std::vector<ArrayUpload>> sArrayUploads;

// What the draws of a picture are made of, every 900 frames ("[draws]" in the log). FIFO thread only.
struct DrawStats {
  struct Material {
    u32 stages = 0, textures = 0, uniformSize = 0;
    bool lit = false, fog = false, blend = false, indirect = false, indexed = false, manyMatrices = false;
    uint64_t draws = 0, vertices = 0;
  };
  std::unordered_map<HashType, Material> materials;
  Material* current = nullptr;
  uint64_t frames = 0, draws = 0, merged = 0, configs = 0, pipelines = 0, uniforms = 0, uniformBytes = 0, binds = 0;
  uint64_t meshes = 0, meshPrimitives = 0, arrayBytes = 0, arrayBytesKept = 0;
};
static DrawStats sStats;

// What a pipeline config means, worked out once. The game goes back and forth between some 150 of them, hundreds of
// times a frame; the config is 1 KiB.
struct KnownMaterial {
  ShaderInfo info;
  MatrixUse matrixUse;
  bool indexedMatrices = false;
  HashType statsKey = 0;
  // Pipelines found built, by render target layout; two layouts are usual.
  std::array<std::pair<uint64_t, gfx::PipelineRef>, 4> built{};
  u32 builtCount = 0;
};
static std::unordered_map<HashType, KnownMaterial> sKnownMaterials;

static void stats_material(const PipelineConfig& config, const ShaderInfo& info, HashType key) noexcept {
  auto& m = sStats.materials[key];
  sStats.current = &m;
  if (m.uniformSize != 0) {
    return;
  }
  m.stages = config.shaderConfig.tevStageCount;
  m.textures = static_cast<u32>(info.sampledTextures.count());
  m.uniformSize = info.uniformSize;
  m.lit = info.lightingEnabled;
  m.fog = info.usesFog;
  m.blend = config.blendMode == GX_BM_BLEND;
  m.indirect = info.usedIndStages.any();
  m.indexed = info.indexAttr.any();
  m.manyMatrices = g_gxState.vtxDesc[GX_VA_PNMTXIDX] != GX_NONE;
}

static void stats_frame() noexcept {
  auto& s = sStats;
  if (++s.frames < 900) {
    return;
  }
  const double n = static_cast<double>(s.frames);
  std::vector<std::pair<HashType, const DrawStats::Material*>> order;
  uint64_t total = 0;
  for (const auto& [key, m] : s.materials) {
    if (m.draws != 0) {
      order.emplace_back(key, &m);
      total += m.draws;
    }
  }
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second->draws > b.second->draws; });
  std::printf("[draws] per frame: %.0f draws, %.0f joined to the one before; state read again %.0f, pipeline changed %.0f, "
              "textures bound %.0f, uniform blocks %.0f (%.0f KiB); %zu materials; ready shapes %.0f (of %.0f primitives); arrays copied %.0f KiB, kept %.0f KiB\n",
              s.draws / n, s.merged / n, s.configs / n, s.pipelines / n, s.binds / n, s.uniforms / n,
              s.uniformBytes / n / 1024, order.size(), s.meshes / n, s.meshPrimitives / n, s.arrayBytes / n / 1024, s.arrayBytesKept / n / 1024);
  uint64_t sum = 0;
  for (size_t i = 0; i < order.size() && i < 12; ++i) {
    const auto& m = *order[i].second;
    sum += m.draws;
    std::printf("[draws]  %08x %.1f draws (%.0f%%, so far %.0f%%), %.0f vertices each, %u stages, %u textures, uniforms %u%s%s%s%s%s%s\n",
                static_cast<u32>(order[i].first), m.draws / n, 100.0 * m.draws / total, 100.0 * sum / total,
                static_cast<double>(m.vertices) / m.draws, m.stages, m.textures, m.uniformSize, m.lit ? " lit" : "",
                m.fog ? " fog" : "", m.blend ? " blend" : "", m.indirect ? " indirect" : "", m.indexed ? " indexed" : "",
                m.manyMatrices ? " matrices" : "");
  }
  s = {};
}

// Most vertex arrays are level geometry that never changes, some 5 MiB of it in every frame. Hashing and copying it
// each time also pushed the game's own data out of the cache all cores share (47% of the game thread's samples are loads
// from game memory). An array found the same in several frames is copied once more into a part of the GPU buffer that
// lasts; later frames read it there as long as the guest has not written to it.
struct KeptArray {
  u32 size = 0;
  HashType hash = 0;
  uint64_t generation = 0;
  u32 streak = 0;   // frames in a row with the same contents
  u32 lastFrame = 0;
  u32 changes = 0;  // times it changed after all; such arrays are left alone
  u32 offset = 0;   // in the kept area, valid with `done`
  std::shared_ptr<std::atomic<bool>> done;
};
static std::unordered_map<const uint8_t*, KeptArray> sKeptArrays;
static u32 sKeptUsed = 0, sKeptFrame = 0;
static bool sKeptFull = false;

static bool keep_arrays() noexcept {
  static const bool on = [] {
#if defined(__SWITCH__)
    const bool wanted = kartpad_opt("keep_arrays", 0) != 0;
#else
    const char* text = std::getenv("AURORA_KEEP_ARRAYS");
    const bool wanted = text != nullptr && text[0] == '1';
#endif
    std::printf("[arrays] unchanged vertex arrays stay on the GPU: %s\n", wanted ? "yes" : "no");
    return wanted;
  }();
  return on;
}

// The kept copy of an array, if it still holds what the guest has.
static bool find_kept(const uint8_t* data, u32 size, gfx::Range& range) noexcept {
  const auto it = sKeptArrays.find(data);
  if (it == sKeptArrays.end() || !it->second.done || it->second.size < size ||
      !it->second.done->load(std::memory_order_acquire)) {
    return false;
  }
  KeptArray& kept = it->second;
  const uint64_t generation = gfx::presentation::guest_write_generation(data, kept.size);
  if (generation == AURORA_GUEST_WRITE_UNTRACKED || generation != kept.generation) {
    if (xxh3_hash_s(data, kept.size) != kept.hash) {
      ++kept.changes;
      kept.done.reset();
      kept.streak = 0;
      return false;
    }
    kept.generation = generation;
  }
  range = {gfx::kept_storage_offset(kept.offset), size};
  return true;
}

// After an ordinary upload: counts how often the array came back unchanged, and keeps it from the fourth frame on.
static void note_upload(const uint8_t* data, u32 size, HashType hash, uint64_t generation, gfx::Range range) noexcept {
  if (range.size == 0) {
    return;
  }
  KeptArray& kept = sKeptArrays[data];
  if (sKeptFrame - kept.lastFrame > 600) {
    kept.changes = 0; // another level may have put something else there
  }
  if (kept.done && (kept.size < size || (sKeptFrame - kept.lastFrame <= 1 && kept.streak++ > 240))) {
    // (240 frames and still asked for here: the copy was never made)
    kept.done.reset(); // a surface reaches further into it than any before
    kept.streak = 0;
  }
  if (kept.done || kept.changes >= 4) {
    kept.lastFrame = sKeptFrame;
    return; // on its way, or changing all the time
  }
  if (kept.size == size && kept.hash == hash) {
    kept.streak += kept.lastFrame != sKeptFrame;
  } else {
    kept.size = size;
    kept.hash = hash;
    kept.streak = 0;
  }
  kept.generation = generation;
  kept.lastFrame = sKeptFrame;
  if (kept.streak < 3) {
    return;
  }
  const u32 room = AURORA_ALIGN(size, 256);
  if (room > gfx::kept_storage_size() - sKeptUsed) {
    sKeptFull = true; // emptied between two frames, when no draw of the running one refers to it
    return;
  }
  kept.offset = sKeptUsed;
  sKeptUsed += room;
  kept.done = std::make_shared<std::atomic<bool>>(false);
  gfx::keep_storage(range, kept.offset, kept.done);
}

void reset_array_uploads() noexcept {
  sArrayUploads.clear();
  ++sKeptFrame;
  if (sKeptFull || sKeptArrays.size() > 16384) {
    sKeptArrays.clear();
    sKeptUsed = 0;
    sKeptFull = false;
  }
  stats_frame();
  // The material of the draws to come is found again at the next pipeline check.
  sDrawCache.hasPipeline = sDrawCache.hasPipeline && sStats.current != nullptr;
}

static gfx::Range upload_array(const uint8_t* data, u32 size) noexcept {
  if (data == nullptr || size == 0) {
    return gfx::push_storage(data, size);
  }
  const bool keep = keep_arrays();
  if (gfx::Range kept; keep && find_kept(data, size, kept)) {
    sStats.arrayBytesKept += size;
    return kept;
  }
  // Surfaces that share an array each ask for as much of it as their highest index needs, so a longer upload of the
  // same data serves the shorter ones too.
  auto& uploads = sArrayUploads[data];
  for (auto& upload : uploads) {
    if (upload.size < size) {
      continue;
    }
    // Sampled before hashing. The console only sees data the game flushed, so without a flush nothing has changed.
    const uint64_t generation = gfx::presentation::guest_write_generation(data, upload.size);
    if (generation != AURORA_GUEST_WRITE_UNTRACKED && generation == upload.generation) {
      return {upload.range.offset, size};
    }
    if (upload.hash == xxh3_hash_s(data, upload.size)) {
      upload.generation = generation;
      return {upload.range.offset, size};
    }
  }
  const uint64_t generation = gfx::presentation::guest_write_generation(data, size);
  const HashType hash = xxh3_hash_s(data, size);
  const gfx::Range range = gfx::push_storage(data, size);
  // Shorter ones are never needed again unless the data changes back.
  std::erase_if(uploads, [size](const ArrayUpload& upload) { return upload.size <= size; });
  uploads.push_back({size, hash, range, generation});
  sStats.arrayBytes += size;
  if (keep) {
    note_upload(data, size, hash, generation, range);
  }
  return range;
}

// `vertexData` is the command-stream copy of the vertices staged at `vertRange`; interpolation reads
// it instead of the write-combined staging.
static void push_gx_draw(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, const u8* vertexData, gfx::Range vertRange,
                         gfx::Range idxRange, u32 numIndices) noexcept {
  auto& state = g_gxState;
  auto& cache = sDrawCache;

  DrawImmediateData immediates{.vtxStart = vertRange.offset, .currentPnMtx = state.currentPnMtx};
  for (int i = GX_VA_POS; i <= GX_VA_TEX7; ++i) {
    if (state.vtxDesc[i] != GX_INDEX8 && state.vtxDesc[i] != GX_INDEX16) {
      continue;
    }
    auto& array = state.arrays[i];
    if (array.cachedRange.size == 0) {
      array.cachedRange = upload_array(static_cast<const uint8_t*>(array.data), array.size);
    }
    immediates.arrayStart[i - GX_VA_POS] = array.cachedRange.offset;
  }

  const u8 lineMode = line_mode_for_prim(prim);
  const auto targetLayoutKey = gfx::get_render_target_layout().key;
  const bool pipelineValid = cache.hasPipeline && (state.dirty & DirtyPipeline) == 0 && cache.fmt == fmt &&
                             cache.lineMode == lineMode && cache.targetLayoutKey == targetLayoutKey;
  if (!pipelineValid) {
    const bool hadPipeline = cache.hasPipeline;
    const auto previousPipeline = cache.pipelineRef;
    const auto prevSampledTextures = cache.shaderInfo.sampledTextures;
    const auto prevSampledIndTextures = cache.shaderInfo.sampledIndTextures;
    populate_pipeline_config(cache.config, prim, fmt);
    auto [known, isNew] = sKnownMaterials.try_emplace(xxh3_hash(cache.config));
    KnownMaterial& material = known->second;
    if (isNew) {
      material.info = build_shader_info(cache.config.shaderConfig);
      material.matrixUse = shader_matrix_use(cache.config.shaderConfig, material.info);
      material.indexedMatrices = cache.config.shaderConfig.attrs[GX_VA_PNMTXIDX].attrType != GX_NONE;
      material.statsKey = xxh3_hash(cache.config.shaderConfig);
    }
    cache.shaderInfo = material.info;
    cache.matrixUse = material.matrixUse;
    cache.indexedMatrices = material.indexedMatrices;
    const auto builtEnd = material.built.begin() + material.builtCount;
    if (const auto built = std::find_if(material.built.begin(), builtEnd,
                                        [&](const auto& entry) { return entry.first == targetLayoutKey; });
        built != builtEnd) {
      cache.pipelineRef = built->second;
    } else {
      cache.pipelineRef = gfx::pipeline_ref(cache.config);
      if (material.builtCount < material.built.size() && gfx::pipeline_ready(cache.pipelineRef)) {
        material.built[material.builtCount++] = {targetLayoutKey, cache.pipelineRef};
      }
    }
    cache.targetLayoutKey = targetLayoutKey;
    cache.fmt = fmt;
    cache.lineMode = lineMode;
    cache.hasPipeline = true;
    ++sStats.configs;
    sStats.pipelines += cache.pipelineRef != previousPipeline;
    stats_material(cache.config, cache.shaderInfo, material.statsKey);
    state.dirty = (state.dirty & ~DirtyPipeline) | DirtyUniform;
    if (!hadPipeline || prevSampledTextures != cache.shaderInfo.sampledTextures ||
        prevSampledIndTextures != cache.shaderInfo.sampledIndTextures) {
      cache.bindGeneration = 0;
    }
  }

  const bool bindGroupsValid =
      (state.dirty & DirtyTextures) == 0 && cache.bindGeneration == texture::current_bind_generation();
  if (!bindGroupsValid) {
    ++sStats.binds;
    const auto prevBindGroup = cache.bindGroups.textureBindGroup;
    resolve_sampled_textures(cache.shaderInfo);
    cache.bindGroups = build_bind_groups(cache.shaderInfo);
    cache.bindGeneration = texture::current_bind_generation();
    state.dirty &= ~DirtyTextures;
    // For texture_size_bias uniform
    if (cache.bindGroups.textureBindGroup != prevBindGroup) {
      state.dirty |= DirtyUniform;
    }
  }

  const bool interpolate = frame_interpolation_active() && state.projType == GX_PERSPECTIVE;
  const bool indexedMatrices = state.vtxDesc[GX_VA_PNMTXIDX] != GX_NONE;
  bool uniformValid = (state.dirty & DirtyUniform) == 0 && cache.uniformRange.size != 0;
  // A block holds only the matrices its draws needed so far.
  u32 livePnMtx = cache.indexedMatrices ? 0x3ffu : 1u << std::min<u32>(state.currentPnMtx, MaxPnMtx - 1);
  if (uniformValid && (cache.uniformPnMtx & livePnMtx) != livePnMtx) {
    uniformValid = false;
    livePnMtx |= cache.uniformPnMtx; // draws that take turns share the next block
  }
  // A block holds one interpolated live matrix, so each live matrix gets its own block.
  if (interpolate && uniformValid && cache.interpRecorded && !indexedMatrices &&
      cache.interpCurrentMatrix != state.currentPnMtx) {
    uniformValid = false;
  }
  PnMtxUsage usage{};
  const uint8_t* vertices = nullptr;
  uint32_t vtxStride = 0;
  if (interpolate && vtxCount != 0) {
    vertices = vertexData;
    vtxStride = vertRange.size / vtxCount;
    usage = pn_mtx_usage(vertices, vtxCount, vtxStride);
  }
  if (!uniformValid) {
    const bool recordInterpolation = interpolate && vertices != nullptr;
    cache.uniformRange = recordInterpolation ? build_uniform(cache.shaderInfo, sInterpolationUniform)
                                             : build_uniform(cache.shaderInfo, {.posTex = cache.matrixUse.posTex | livePnMtx,
                                                                                .normal = cache.matrixUse.normal | livePnMtx});
    cache.uniformPnMtx = recordInterpolation ? 0x3ffu : livePnMtx;
    ++sStats.uniforms;
    sStats.uniformBytes += cache.uniformRange.size;
    state.dirty &= ~DirtyUniform;
    cache.interpUniformBase = UINT32_MAX;
    cache.interpRecorded = false;
    if (recordInterpolation) {
      const size_t projectionOffset = 16 + (cache.shaderInfo.lineMode != 0 ? 16 : 0);
      const size_t positionOffset = projectionOffset + sizeof(Mat4x4<float>);
      const size_t normalOffset = positionOffset + sizeof(Mat3x4<float>) * (MaxPnMtx + MaxTexMtx);
      const uint8_t* uniformData = sInterpolationUniform.data();
      Mat4x4<float> projection;
      std::memcpy(&projection, uniformData + projectionOffset, sizeof(projection));

      const HashType drawShape = static_cast<HashType>(vtxCount) | (static_cast<HashType>(prim) << 16) |
                                 (static_cast<HashType>(fmt) << 24);
      const HashType pipelineSignature = xxh3_hash(cache.pipelineRef, drawShape);
      const HashType textureSignature = xxh3_hash(cache.bindGroups.textureBindGroup);
      const HashType material =
          xxh3_hash(usage.topologySignature, xxh3_hash(cache.bindGroups.textureBindGroup, pipelineSignature));
      const auto ranges = record_interpolation_draw(
          FrameInterpolationDrawIdentity{
              .combined = xxh3_hash(draw_geometry_signature(vertices, vtxCount, vtxStride), material),
              .pipeline = pipelineSignature,
              .texture = textureSignature,
              .matrixTopology = usage.topologySignature,
          },
          projection, usage.mask,
          InterpolatedUniformLayout{
              .sourceUniformData = uniformData,
              .uniformSize = cache.uniformRange.size,
              .projectionOffset = projectionOffset,
              .positionOffset = positionOffset,
              .normalOffset = normalOffset,
              .currentMatrix = std::min<size_t>(state.currentPnMtx, MaxPnMtx - 1),
              .indexedMatrices = indexedMatrices,
          });
      if (ranges[0].size != 0) {
        cache.interpUniformBase = ranges[0].offset;
      }
      cache.interpRecorded = true;
      cache.interpCurrentMatrix = state.currentPnMtx;
    }
  } else if (interpolate && cache.interpRecorded && vertices != nullptr) {
    extend_interpolation_draw(usage.mask);
  }
  if (cache.config.shaderConfig.fogRangeEnabled) {
    const auto key = fog_range_lut_key();
    if (!cache.hasFogRange || cache.fogRangeKey != key) {
      cache.fogRange = push_fog_range_lut(key);
      cache.fogRangeKey = key;
      cache.hasFogRange = true;
    }
  }
  immediates.fogRangeBase = cache.fogRange.offset / sizeof(u32);

  state.dirty &= ~DirtyImmediates;

  uint32_t instanceCount = 1;
  if (prim == GX_LINES) {
    instanceCount = vtxCount / 2;
  } else if (prim == GX_LINESTRIP) {
    instanceCount = vtxCount - 1;
  } else if (prim == GX_POINTS) {
    instanceCount = vtxCount;
  }
  cache.lastDrawFmt = fmt;
  ++sStats.draws;
  if (sStats.current != nullptr) {
    ++sStats.current->draws;
    sStats.current->vertices += vtxCount;
  }
  gfx::push_draw_command(DrawData{
      .pipeline = cache.pipelineRef,
      .textureBindGroup = cache.bindGroups.textureBindGroupHandle,
      .vertRange = vertRange,
      .idxRange = idxRange,
      .uniformRange = cache.uniformRange,
      .interpUniformBase = cache.interpUniformBase,
      .immediateData = immediates,
      .vtxCount = vtxCount,
      .indexCount = numIndices,
      .instanceCount = instanceCount,
      .dstAlpha = state.dstAlpha,
  });
}

static void handle_draw_unmerged(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, const u8* vertexData,
                                 gfx::Range vertRange) noexcept {
  ZoneScoped;
  u32 numIndices = 0;
  gfx::Range idxRange;

  if (prim != GX_TRIANGLES) {
    ZoneScopedN("build idx buffer");
    static ByteBuffer idxBuf;
    numIndices = prepare_idx_buffer(idxBuf, prim, 0, vtxCount);
    idxRange = gfx::push_indices(idxBuf.data(), idxBuf.size(), 4);
    idxBuf.clear();
  }

  push_gx_draw(prim, fmt, vtxCount, vertexData, vertRange, idxRange, numIndices);
}

static void draw_prim(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, ByteReader& reader) noexcept {
  ZoneScoped;
  u32 vtxSize;
  if (g_gxState.lastVtxFmt == fmt)
    LIKELY { vtxSize = g_gxState.lastVtxSize; }
  else
    UNLIKELY { vtxSize = calc_vtx_size(fmt); }

  u32 totalVtxBytes = vtxCount * vtxSize;
  if (totalVtxBytes > reader.remaining())
    UNLIKELY {
      handle_draw_overrun(totalVtxBytes, reader);
      return;
    }

  const u16 usableCount = usable_vertex_count(prim, vtxCount);
  const bool culledAll =
      g_gxState.cullMode == GX_CULL_ALL && prim != GX_LINES && prim != GX_LINESTRIP && prim != GX_POINTS;
  if (usableCount == 0 || culledAll) {
    reader.skip(totalVtxBytes);
    return;
  }
  if (usableCount != vtxCount) {
    const u32 usableBytes = usableCount * vtxSize;
    const auto usableData = reader.take(usableBytes);
    reader.skip(totalVtxBytes - usableBytes);
    ByteReader usableReader{usableData.data(), usableData.size()};
    draw_prim(prim, fmt, usableCount, usableReader);
    return;
  }

  // A strip or fan makes at most three 16-bit indices a vertex.
  if (!gfx::draw_space_available(totalVtxBytes, size_t{vtxCount} * 6)) {
    reader.skip(totalVtxBytes);
    return;
  }

  const bool cleanState = g_gxState.dirty == 0 && fmt == sDrawCache.lastDrawFmt && sDrawCache.lineMode == 0 &&
                          prim != GX_LINES && prim != GX_LINESTRIP && prim != GX_POINTS;
  auto* lastDraw = cleanState ? gfx::get_last_draw_command<DrawData>() : nullptr;
  const bool canMerge = lastDraw != nullptr && lastDraw->instanceCount == 1 &&
                        u32(lastDraw->vtxCount) + vtxCount <= 0xffff;

  // Push raw vertex data to buffer. Merged draws must remain contiguous with the previous range.
  const auto vertexData = reader.take(totalVtxBytes);
  gfx::Range vertRange = gfx::push_verts(vertexData.data(), vertexData.size(), canMerge ? 0 : 4);

  // Try to merge with previous draw call
  if (canMerge) {
    u32 numIndices = 0;
    gfx::Range idxRange;
    static ByteBuffer idxBuf;
    const bool hadIndexRange = lastDraw->idxRange.size != 0;
    if (lastDraw->indexCount == 0 && prim != GX_TRIANGLES) {
      // Generate triangle index buffer for previous draw
      lastDraw->indexCount = prepare_idx_buffer(idxBuf, GX_TRIANGLES, 0, lastDraw->vtxCount);
    }
    if (lastDraw->indexCount != 0) {
      numIndices += prepare_idx_buffer(idxBuf, prim, lastDraw->vtxCount, vtxCount);
      idxRange = gfx::push_indices(idxBuf.data(), idxBuf.size(), hadIndexRange ? 0 : 4);
      idxBuf.clear();
    }
    CHECK(lastDraw->vertRange.offset + lastDraw->vertRange.size == vertRange.offset,
          "Non-consecutive vertex ranges ({} < {})", lastDraw->vertRange.offset + lastDraw->vertRange.size,
          vertRange.offset);
    if (hadIndexRange) {
      CHECK(lastDraw->idxRange.offset + lastDraw->idxRange.size == idxRange.offset,
            "Non-consecutive index ranges ({} < {})", lastDraw->idxRange.offset + lastDraw->idxRange.size,
            idxRange.offset);
    }
    lastDraw->vertRange.size += vertRange.size;
    if (lastDraw->idxRange.size == 0) {
      lastDraw->idxRange = idxRange;
    } else {
      lastDraw->idxRange.size += idxRange.size;
    }
    lastDraw->vtxCount += vtxCount;
    lastDraw->indexCount += numIndices;
    if (sDrawCache.interpRecorded && frame_interpolation_active() && vtxCount != 0) {
      extend_interpolation_draw(pn_mtx_usage(vertexData.data(), vtxCount, vtxSize).mask);
    }
    gfx::detail::increment_merged_draw_count();
    ++sStats.merged;
    if (sStats.current != nullptr) {
      sStats.current->vertices += vtxCount;
    }
    return;
  }

  handle_draw_unmerged(prim, fmt, vtxCount, vertexData.data(), vertRange);
}

static void handle_draw(u8 cmd, ByteReader& reader) noexcept {
  const auto fmt = static_cast<GXVtxFmt>(cmd & CP_VAT_MASK);
  auto prim = static_cast<GXPrimitive>(cmd & CP_OPCODE_MASK);
  // 0x88 is the hardware alias of the quad opcode.
  if (prim == static_cast<GXPrimitive>(0x88)) {
    prim = GX_QUADS;
  }
  draw_prim(prim, fmt, reader.read<u16>(), reader);
}

// A display list joined ahead of time: what draw_prim does for each of its primitives, once for all of them.
static void draw_mesh(const AuroraMesh& mesh) noexcept {
  ZoneScoped;
  const u32 vtxSize = g_gxState.lastVtxFmt == mesh.fmt ? g_gxState.lastVtxSize : calc_vtx_size(mesh.fmt);
  if (vtxSize != mesh.vertexSize) {
    process(mesh.list.data(), static_cast<u32>(mesh.list.size()));
    return;
  }
  const size_t vtxBytes = mesh.vertices.size();
  const size_t idxBytes = mesh.indices.size() * sizeof(u16);
  if (g_gxState.cullMode == GX_CULL_ALL || !gfx::draw_space_available(vtxBytes, idxBytes + 0x30000)) {
    return;
  }
  const auto vtxCount = static_cast<u16>(mesh.vertexCount);
  const auto numIndices = static_cast<u32>(mesh.indices.size());
  const bool cleanState = g_gxState.dirty == 0 && mesh.fmt == sDrawCache.lastDrawFmt && sDrawCache.lineMode == 0;
  auto* lastDraw = cleanState ? gfx::get_last_draw_command<DrawData>() : nullptr;
  const bool canMerge =
      lastDraw != nullptr && lastDraw->instanceCount == 1 && u32(lastDraw->vtxCount) + mesh.vertexCount <= 0xffff;
  sStats.meshes += 1;
  sStats.meshPrimitives += mesh.primitives;
  const gfx::Range vertRange = gfx::push_verts(mesh.vertices.data(), vtxBytes, canMerge ? 0 : 4);
  if (!canMerge) {
    const gfx::Range idxRange =
        gfx::push_indices(reinterpret_cast<const u8*>(mesh.indices.data()), idxBytes, 4);
    push_gx_draw(GX_TRIANGLES, mesh.fmt, vtxCount, mesh.vertices.data(), vertRange, idxRange, numIndices);
    return;
  }
  static ByteBuffer idxBuf;
  const bool hadIndexRange = lastDraw->idxRange.size != 0;
  if (lastDraw->indexCount == 0) {
    lastDraw->indexCount = prepare_idx_buffer(idxBuf, GX_TRIANGLES, 0, lastDraw->vtxCount);
  }
  const size_t at = idxBuf.size();
  idxBuf.append(mesh.indices.data(), idxBytes);
  auto* const out = reinterpret_cast<u16*>(idxBuf.data() + at);
  const u16 base = lastDraw->vtxCount;
  for (u32 i = 0; i < numIndices; ++i) {
    out[i] = static_cast<u16>(out[i] + base);
  }
  const gfx::Range idxRange = gfx::push_indices(idxBuf.data(), idxBuf.size(), hadIndexRange ? 0 : 4);
  idxBuf.clear();
  CHECK(lastDraw->vertRange.offset + lastDraw->vertRange.size == vertRange.offset,
        "Non-consecutive vertex ranges for a mesh ({} < {})", lastDraw->vertRange.offset + lastDraw->vertRange.size,
        vertRange.offset);
  if (hadIndexRange) {
    CHECK(lastDraw->idxRange.offset + lastDraw->idxRange.size == idxRange.offset,
          "Non-consecutive index ranges for a mesh ({} < {})", lastDraw->idxRange.offset + lastDraw->idxRange.size,
          idxRange.offset);
    lastDraw->idxRange.size += idxRange.size;
  } else {
    lastDraw->idxRange = idxRange;
  }
  lastDraw->vertRange.size += vertRange.size;
  lastDraw->vtxCount += vtxCount;
  lastDraw->indexCount += numIndices;
  if (sDrawCache.interpRecorded && frame_interpolation_active() && vtxCount != 0) {
    extend_interpolation_draw(pn_mtx_usage(mesh.vertices.data(), vtxCount, vtxSize).mask);
  }
  gfx::detail::increment_merged_draw_count();
  ++sStats.merged;
  if (sStats.current != nullptr) {
    sStats.current->vertices += vtxCount;
  }
}

void handle_aurora(ByteReader& reader) noexcept {
  ZoneScoped;
  const u16 subCmd = reader.read<u16>();

  if (subCmd == GX_AURORA_LOAD_VIEWPORT_RENDER) {
    const f32 left = reader.read<f32>();
    const f32 top = reader.read<f32>();
    const f32 width = reader.read<f32>();
    const f32 height = reader.read<f32>();
    const f32 nearZ = reader.read<f32>();
    const f32 farZ = reader.read<f32>();
    set_render_viewport({
        .left = left,
        .top = top,
        .width = width,
        .height = height,
        .znear = nearZ,
        .zfar = farZ,
    });
  } else if (subCmd == GX_AURORA_LOAD_SCISSOR_RENDER) {
    const s32 left = reader.read<s32>();
    const s32 top = reader.read<s32>();
    const s32 width = reader.read<s32>();
    const s32 height = reader.read<s32>();
    set_render_scissor({left, top, width, height});
  } else if (subCmd == GX_AURORA_LOAD_PROJECTION_FULL) {
    auto& proj = g_gxState.proj;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        proj[r][c] = reader.read<f32>();
      }
    }
    // Invalidate projection XF regs
    for (u32 reg = 0x20; reg <= 0x26; ++reg) {
      g_gxState.xfRegValid.reset(reg);
    }
    g_gxState.dirty |= DirtyUniform;
  } else if (subCmd >= GX_AURORA_LOAD_ARRAYBASE && subCmd <= (GX_AURORA_LOAD_ARRAYBASE | 0x0f)) {
    const u32 attrIdx = subCmd - GX_AURORA_LOAD_ARRAYBASE + GX_VA_POS;
    const u64 arrayAddr = reader.read<u64>();
    const u32 arraySize = reader.read<u32>();
    const bool le = reader.read<u8>() == 1;

    auto& array = g_gxState.arrays[attrIdx];
    const auto newData = reinterpret_cast<void*>(arrayAddr);
    if (array.data != newData || array.size != arraySize || array.le != le) {
      if (array.le != le) {
        // Endianness is baked into the shader
        g_gxState.dirty |= DirtyPipeline;
      }
      array.data = newData;
      array.size = arraySize;
      array.le = le;
      array.cachedRange = {};
      g_gxState.dirty |= DirtyImmediates;
    }
  } else if (subCmd == GX_AURORA_LOAD_TEX_POINTER) {
	const auto id = reader.read<u8>();
	CHECK(id < MaxTextures, "invalid texture map id {}", id);
	auto& slot = g_gxState.loadedTextures[id];
	slot.data = reinterpret_cast<const void*>(reader.read<u64>());
	slot.mWidth = 0;
	slot.mHeight = 0;
	slot.mFormat = gfx::InvalidTextureFormat;
	slot.texObjId = 0;
	slot.texDataVersion = 0;
	slot.flags = 0;
	if (((slot.mode1 >> 8) & 0xff) != 0) {
		slot.flags |= 1;
	}
	g_gxState.dirty |= DirtyTextures;
  } else if (subCmd == GX_AURORA_LOAD_TLUT_POINTER) {
	const auto id = reader.read<u8>();
	CHECK(id < MaxTluts, "invalid tlut slot {}", id);
	auto& slot = g_gxState.loadedTluts[id];
	slot.data = reinterpret_cast<const void*>(reader.read<u64>());
	slot.format = static_cast<GXTlutFmt>(reader.read<u32>());
	slot.numEntries = reader.read<u16>();
	slot.tlutObjId = 0;
	slot.tlutDataVersion = 0;
	slot.flags = 0;
	g_gxState.dirty |= DirtyTextures;
  } else if (subCmd == GX_AURORA_LOAD_TEXOBJ) {
    const auto texMapId = reader.read<u8>();
    CHECK(texMapId < MaxTextures, "invalid texture map id {}", texMapId);
    auto& slot = g_gxState.loadedTextures[texMapId];
    const auto newData = reinterpret_cast<const void*>(reader.read<u64>());
    const u32 newWidth = reader.read<u32>();
    const u32 newHeight = reader.read<u32>();
    const auto newFormat = static_cast<GXTexFmt>(reader.read<u32>());
    const auto newTlut = static_cast<GXTlut>(reader.read<u32>());
    u8 newFlags = slot.flags & ~0x80u; // Reset no-cache flag
    if (reader.read<u8>() != 0) {
      newFlags |= 1u;
    } else {
      newFlags &= ~1u;
    }
    const u32 newTexObjId = reader.read<u32>();
    const u32 newTexDataVersion = reader.read<u32>();
    if (slot.data != newData || slot.mWidth != newWidth || slot.mHeight != newHeight ||
        slot.mFormat != static_cast<u32>(newFormat) || slot.tlut != newTlut || slot.flags != newFlags ||
        slot.texObjId != newTexObjId || slot.texDataVersion != newTexDataVersion) {
      slot.data = newData;
      slot.mWidth = newWidth;
      slot.mHeight = newHeight;
      slot.mFormat = newFormat;
      slot.tlut = newTlut;
      slot.flags = newFlags;
      slot.texObjId = newTexObjId;
      slot.texDataVersion = newTexDataVersion;
      g_gxState.dirty |= DirtyTextures;
    }
  } else if (subCmd == GX_AURORA_LOAD_TLUT) {
    const auto idx = reader.read<u8>();
    CHECK(idx < MaxTluts, "invalid tlut slot {}", idx);
    auto& slot = g_gxState.loadedTluts[idx];
    const auto newData = reinterpret_cast<const void*>(reader.read<u64>());
    const auto newFormat = static_cast<GXTlutFmt>(reader.read<u32>());
    const u16 newNumEntries = reader.read<u16>();
    const u32 newTlutObjId = reader.read<u32>();
    const u32 newTlutDataVersion = reader.read<u32>();
    const u8 newFlags = slot.flags & ~0x80u; // Reset no-cache flag
    if (slot.data != newData || slot.format != newFormat || slot.numEntries != newNumEntries ||
        slot.tlutObjId != newTlutObjId || slot.tlutDataVersion != newTlutDataVersion || slot.flags != newFlags) {
      if (slot.tlutObjId != newTlutObjId || slot.tlutDataVersion != newTlutDataVersion) {
        texture::invalidate_bindings();
      }
      slot.data = newData;
      slot.format = newFormat;
      slot.numEntries = newNumEntries;
      slot.tlutObjId = newTlutObjId;
      slot.tlutDataVersion = newTlutDataVersion;
      slot.flags = newFlags;
      g_gxState.dirty |= DirtyTextures;
    }
  } else if (subCmd == GX_AURORA_LOAD_TLUT_DATA) {
    const auto idx = reader.read<u8>();
    CHECK(idx < MaxTluts, "invalid tlut slot {}", idx);
    const u32 size = reader.read<u32>();
    const auto bytes = reader.take(size);
    // Each slot owns its palette, like TMEM: draws read it until the slot is loaded again.
    static std::array<std::vector<u8>, MaxTluts> sPalettes;
    auto& slot = g_gxState.loadedTluts[idx];
    auto& palette = sPalettes[idx];
    if (bytes.size() >= static_cast<size_t>(slot.numEntries) * 2) {
      if (palette.size() != bytes.size() || std::memcmp(palette.data(), bytes.data(), bytes.size()) != 0) {
        palette.assign(bytes.begin(), bytes.end());
        texture::invalidate_bindings();
      }
      // The palette is known by its colors, not by the object it came from: a game that refills one object many times
      // a frame (Prime 3's scan visor) finds each set of colors again, and no other texture has to be checked.
      slot.tlutObjId = texture::palette_content_id(palette.data(), palette.size(), static_cast<u32>(slot.format));
      slot.tlutDataVersion = 1;
      slot.data = palette.data();
      g_gxState.dirty |= DirtyTextures;
    }
  } else if (subCmd == GX2_SET_POLYGON_OFFSET) {
    const f32 frontOffset = reader.read<f32>();
    const f32 frontScale = reader.read<f32>();
    const f32 backOffset = reader.read<f32>();
    const f32 backScale = reader.read<f32>();
    const f32 clamp = reader.read<f32>();
    if (g_gxState.frontOffset != frontOffset || g_gxState.frontScale != frontScale ||
        g_gxState.backOffset != backOffset || g_gxState.backScale != backScale || g_gxState.clamp != clamp) {
      g_gxState.frontOffset = frontOffset;
      g_gxState.frontScale = frontScale;
      g_gxState.backOffset = backOffset;
      g_gxState.backScale = backScale;
      g_gxState.clamp = clamp;
      g_gxState.dirty |= DirtyPipeline;
    }
  } else if (subCmd == GX_AURORA_SET_DRAWS_BLOCKING) {
    const bool blocking = reader.read<u8>() != 0;
    if (g_gxState.drawsBlocking != blocking) {
      g_gxState.drawsBlocking = blocking;
      g_gxState.dirty |= DirtyPipeline;
    }
  } else if (subCmd == GX_AURORA_INVALIDATE_TEX_ALL) {
    texture::invalidate_sources();
  } else if (subCmd == GX_AURORA_LOAD_COPY_SRC) {
    const s32 left = reader.read<s32>();
    const s32 top = reader.read<s32>();
    const s32 width = reader.read<s32>();
    const s32 height = reader.read<s32>();
    g_gxState.texCopySrc = {left, top, width, height};
  } else if (subCmd == GX_AURORA_LOAD_COPY_DST) {
    g_gxState.texCopyDstWidth = reader.read<u32>();
    g_gxState.texCopyDstHeight = reader.read<u32>();
    g_gxState.texCopyFmt = static_cast<GXTexFmt>(reader.read<u32>());
    reader.skip(1); // mipmap is not implemented, but remains part of the command payload
    g_gxState.texCopyDstWide = true;
  } else if (subCmd == GX_AURORA_LOAD_COPY_DEST) {
    g_gxState.texCopyDest = reinterpret_cast<const void*>(reader.read<u64>());
  } else if (subCmd == GX_AURORA_READBACK_CAPTURE_PEEKS) {
    readback::handle_capture_peeks(reader);
  } else if (subCmd == GX_AURORA_READBACK_CAPTURE_COPIES) {
    readback::handle_capture_copies(reader);
  } else if (subCmd == GX_AURORA_BEGIN_OFFSCREEN) {
    const u32 width = reader.read<u32>();
    const u32 height = reader.read<u32>();
    gfx::begin_offscreen(width, height);
  } else if (subCmd == GX_AURORA_END_OFFSCREEN) {
    gfx::end_offscreen();
  } else if (subCmd == GX_AURORA_DESTROY_TEXOBJ) {
    evict_texture_object(reader.read<u32>());
  } else if (subCmd == GX_AURORA_DESTROY_TLUT) {
    evict_tlut_object(reader.read<u32>());
  } else if (subCmd == GX_AURORA_DESTROY_COPY_TEX) {
    evict_copy_texture(reinterpret_cast<const void*>(reader.read<u64>()));
  } else if (subCmd == GX_AURORA_DRAW_SIZED) {
    const u8 cmd = reader.read<u8>();
    const u32 byteLen = reader.read<u32>();
    const GXVtxFmt fmt = static_cast<GXVtxFmt>(cmd & CP_VAT_MASK);
    const GXPrimitive prim = static_cast<GXPrimitive>(cmd & CP_OPCODE_MASK);
    if (byteLen != 0) {
      u32 vtxSize;
      if (g_gxState.lastVtxFmt == fmt) {
        vtxSize = g_gxState.lastVtxSize;
      } else {
        vtxSize = calc_vtx_size(fmt);
      }
      AURORA_ASSERT(vtxSize != 0 && byteLen % vtxSize == 0,
                    "GX_AURORA_DRAW_SIZED: {} bytes is not a whole number of size-{} vertices", byteLen, vtxSize);
      u32 vtxCount = byteLen / vtxSize;
      AURORA_ASSERT(vtxCount <= 0xFFFF, "GX_AURORA_DRAW_SIZED: too many vertices ({})", vtxCount);
      draw_prim(prim, fmt, static_cast<u16>(vtxCount), reader);
    }
  } else if (subCmd == GX_AURORA_DRAW_INDEXED) {
    ZoneScopedN("DRAW_INDEXED");
    const u8 cmd = reader.read<u8>();
    const u16 vtxCount = reader.read<u16>();
    const u32 indexCount = reader.read<u32>();
    const GXVtxFmt fmt = static_cast<GXVtxFmt>(cmd & CP_VAT_MASK);
    const GXPrimitive prim = static_cast<GXPrimitive>(cmd & CP_OPCODE_MASK);
    AURORA_ASSERT(prim == GX_TRIANGLES, "GX_AURORA_DRAW_INDEXED: primitive must be GX_TRIANGLES, got {}",
                  static_cast<u32>(prim));
    const size_t idxBytes = static_cast<size_t>(indexCount) * sizeof(u16);
    // Index data is always host-endian; push it to the GPU buffer as-is
    const auto indexData = reader.take(idxBytes);
    u32 vtxSize;
    if (g_gxState.lastVtxFmt == fmt) {
      vtxSize = g_gxState.lastVtxSize;
    } else {
      vtxSize = calc_vtx_size(fmt);
    }
    const u32 totalVtxBytes = vtxCount * vtxSize;
    const auto vertexData = reader.take(totalVtxBytes);
    if (indexCount != 0 && gfx::draw_space_available(totalVtxBytes, idxBytes)) {
      const gfx::Range idxRange = gfx::push_indices(indexData.data(), indexData.size(), 4);
      const gfx::Range vertRange = gfx::push_verts(vertexData.data(), vertexData.size(), 4);
      push_gx_draw(prim, fmt, vtxCount, vertexData.data(), vertRange, idxRange, indexCount);
    }
  } else if (subCmd == GX_AURORA_DRAW_MESH) {
    auto* mesh = reinterpret_cast<AuroraMesh*>(reader.read<u64>());
    draw_mesh(*mesh);
    AuroraMeshRelease(mesh);
  } else if (subCmd == GX_AURORA_DEBUG_GROUP_PUSH) {
    auto label = reader.read_string();
    gfx::push_debug_group(std::move(label));
  } else if (subCmd == GX_AURORA_DEBUG_GROUP_POP) {
    pop_debug_group();
  } else if (subCmd == GX_AURORA_DEBUG_MARKER_INSERT) {
    auto label = reader.read_string();
    gfx::insert_debug_marker(std::move(label));
  }

  else {
    Log.error("Unknown Aurora subcommand: {:04X}", subCmd);
  }
}

void clear_draw_cache() noexcept {
  sDrawCache.bindGeneration = 0;
  sDrawCache.uniformRange = {};
  sDrawCache.fogRange = {};
  sDrawCache.hasFogRange = false;
}

} // namespace aurora::gx::fifo
