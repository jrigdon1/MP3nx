#include "gx.hpp"
#include "__gx.h"

#include "../../gx/fifo.hpp"
#include "../../gx/mesh.hpp"
#include "dolphin/gx/GXAurora.h"

#include <cstring>
#include <memory>

static __GXData_struct sSavedGXData;

extern "C" {
void GXBeginDisplayList(void* list, u32 size) {
  CHECK(!aurora::gx::fifo::in_display_list(), "Display list began twice!");

  // Flush any pending dirty state before recording
  if (__gx->dirtyState != 0) {
    __GXSetDirtyState();
  }

  // Save current shadow register state if requested
  if (__gx->dlSaveContext != 0) {
    std::memcpy(&sSavedGXData, __gx, sizeof(sSavedGXData));
  }

  __gx->inDispList = 1;

  // Redirect FIFO writes to the user-provided buffer
  aurora::gx::fifo::begin_display_list(static_cast<u8*>(list), size);
}

u32 GXEndDisplayList() {
  // Flush any pending dirty state into the display list
  if (__gx->dirtyState != 0) {
    __GXSetDirtyState();
  }

  // End FIFO redirection and get the byte count (ROUNDUP32)
  u32 bytesWritten = aurora::gx::fifo::end_display_list();

  // Restore saved shadow register state
  if (__gx->dlSaveContext != 0) {
    std::memcpy(__gx, &sSavedGXData, sizeof(*__gx));
  }

  __gx->inDispList = 0;
  __GXInvalidateVtxState();

  return bytesWritten;
}

// All meshes together; past the limit lists are drawn the plain way.
static std::atomic<size_t> sMeshBytes{0};
constexpr size_t kMeshBytesLimit = size_t{64} << 20;

AuroraMesh* AuroraMeshCreate(const void* list, u32 nbytes, u32 vertexSize) {
  const auto* data = static_cast<const u8*>(list);
  if (vertexSize == 0 || sMeshBytes.load(std::memory_order_relaxed) > kMeshBytesLimit) {
    return nullptr;
  }
  auto mesh = std::make_unique<AuroraMesh>();
  mesh->vertexSize = vertexSize;
  auto& idx = mesh->indices;
  bool first = true;
  for (u32 pos = 0; pos < nbytes;) {
    const u8 cmd = data[pos++];
    if (cmd == GX_NOP) {
      continue;
    }
    if (cmd < 0x80 || cmd >= 0xC0 || nbytes - pos < 2) {
      return nullptr;
    }
    auto prim = static_cast<GXPrimitive>(cmd & GX_OPCODE_MASK);
    if (prim == static_cast<GXPrimitive>(0x88)) {
      prim = GX_QUADS;
    }
    if (prim != GX_QUADS && prim != GX_TRIANGLES && prim != GX_TRIANGLESTRIP && prim != GX_TRIANGLEFAN) {
      return nullptr;
    }
    const auto fmt = static_cast<GXVtxFmt>(cmd & GX_VAT_MASK);
    if (!first && fmt != mesh->fmt) {
      return nullptr;
    }
    first = false;
    mesh->fmt = fmt;
    const u32 count = static_cast<u32>(data[pos]) << 8 | data[pos + 1];
    pos += 2;
    if (static_cast<uint64_t>(count) * vertexSize > nbytes - pos) {
      return nullptr;
    }
    // The same vertices and triangles as command_processor.cpp's draw_prim and prepare_idx_buffer.
    u32 used = 0;
    if (prim == GX_QUADS) {
      used = count % 4 == 3 ? count : count - count % 4;
    } else if (prim == GX_TRIANGLES) {
      used = count - count % 3;
    } else {
      used = count >= 3 ? count : 0;
    }
    const u32 base = mesh->vertexCount;
    if (base + used > 0xffff) {
      return nullptr;
    }
    const auto add = [&](u32 a, u32 b, u32 c) {
      idx.push_back(static_cast<u16>(base + a));
      idx.push_back(static_cast<u16>(base + b));
      idx.push_back(static_cast<u16>(base + c));
    };
    if (prim == GX_QUADS) {
      for (u32 v = 0; v + 2 < used; v += 4) {
        add(v, v + 1, v + 2);
        if (v + 3 < used) {
          add(v + 2, v + 3, v);
        }
      }
    } else if (prim == GX_TRIANGLES) {
      for (u32 v = 0; v < used; v += 3) {
        add(v, v + 1, v + 2);
      }
    } else {
      for (u32 v = 2; v < used; ++v) {
        if (prim == GX_TRIANGLEFAN) {
          add(0, v - 1, v);
        } else if ((v & 1) == 0) {
          add(v - 2, v - 1, v);
        } else {
          add(v - 1, v - 2, v);
        }
      }
    }
    mesh->vertices.insert(mesh->vertices.end(), data + pos, data + pos + static_cast<size_t>(used) * vertexSize);
    mesh->vertexCount += used;
    mesh->primitives += used != 0;
    pos += count * vertexSize;
  }
  if (idx.empty()) {
    return nullptr;
  }
  mesh->list.assign(data, data + nbytes);
  idx.shrink_to_fit();
  mesh->vertices.shrink_to_fit();
  sMeshBytes.fetch_add(AuroraMeshBytes(mesh.get()), std::memory_order_relaxed);
  return mesh.release();
}

u32 AuroraMeshBytes(const AuroraMesh* mesh) {
  return static_cast<u32>(sizeof(*mesh) + mesh->vertices.size() + mesh->indices.size() * 2 + mesh->list.size());
}

void AuroraMeshRelease(AuroraMesh* mesh) {
  if (mesh != nullptr && mesh->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    sMeshBytes.fetch_sub(AuroraMeshBytes(mesh), std::memory_order_relaxed);
    delete mesh;
  }
}

u64 AuroraGetVtxDescRegs(void) {
  const u64 normals = (__gx->hasNrms ? 1u : 0u) | (__gx->hasBiNrms ? 2u : 0u);
  return normals << 62 | static_cast<u64>(__gx->vcdHi & 0x3fffffffu) << 32 | __gx->vcdLo;
}

void GXCallMesh(AuroraMesh* mesh) {
  if (aurora::gx::fifo::in_display_list()) {
    // Recorded lists are guest memory: no pointers in there.
    GXCallDisplayList(mesh->list.data(), static_cast<u32>(mesh->list.size()));
    return;
  }
  if (__gx->dirtyState != 0) {
    __GXSetDirtyState();
  }
  if (*reinterpret_cast<u32*>(&__gx->vNum) != 0) {
    __GXSendFlushPrim();
  }
  mesh->references.fetch_add(1, std::memory_order_relaxed);
  GX_WRITE_AURORA(GX_AURORA_DRAW_MESH);
  GX_WRITE_U64(reinterpret_cast<uintptr_t>(mesh));
  __GXInvalidateVtxState();
  aurora::gx::fifo::publish_batch();
}

AuroraRow* AuroraRowCreate(u32 count) {
  auto* row = new AuroraRow;
  row->count = count;
  row->data.resize(size_t{count} * 36);
  return row;
}
float* AuroraRowData(AuroraRow* row) { return row->data.data(); }
u32 AuroraRowCount(const AuroraRow* row) { return row->count; }
void AuroraRowHold(AuroraRow* row) {
  if (row != nullptr) row->references.fetch_add(1, std::memory_order_relaxed);
}
void AuroraRowRelease(AuroraRow* row) {
  if (row != nullptr && row->references.fetch_sub(1, std::memory_order_acq_rel) == 1) delete row;
}
void GXCallRow(AuroraMesh* mesh, AuroraRow* row, u32 texCoords) {
  if (__gx->dirtyState != 0) {
    __GXSetDirtyState();
  }
  if (*reinterpret_cast<u32*>(&__gx->vNum) != 0) {
    __GXSendFlushPrim();
  }
  mesh->references.fetch_add(1, std::memory_order_relaxed);
  row->references.fetch_add(1, std::memory_order_relaxed);
  GX_WRITE_AURORA(GX_AURORA_DRAW_ROW);
  GX_WRITE_U64(reinterpret_cast<uintptr_t>(mesh));
  GX_WRITE_U64(reinterpret_cast<uintptr_t>(row));
  GX_WRITE_U32(texCoords);
  __GXInvalidateVtxState();
  aurora::gx::fifo::publish_batch();
}

void AuroraPublishMeshes(void) { aurora::gx::fifo::publish_batched(); }

void GXCallDisplayList(const void* data, u32 nbytes) {
  // Flush any pending dirty state before calling
  if (__gx->dirtyState != 0) {
    __GXSetDirtyState();
  }

  // Flush pending primitives
  if (*reinterpret_cast<u32*>(&__gx->vNum) != 0) {
    __GXSendFlushPrim();
  }

  // Write display list contents to the FIFO
  aurora::gx::fifo::write_data(data, nbytes);
  __GXInvalidateVtxState();
  aurora::gx::fifo::publish();
}

}
