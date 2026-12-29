#pragma once

#include "gx.hpp"

#include <atomic>
#include <vector>

// A display list whose primitives have been joined once (see AuroraMeshCreate in GXAurora.h). Never changes after it
// is made: the GX producer's cache and the FIFO commands in flight share it by reference count.
struct AuroraMesh {
  std::atomic<uint32_t> references{1};
  GXVtxFmt fmt = GX_VTXFMT0;
  uint32_t vertexSize = 0;
  uint32_t vertexCount = 0;
  uint32_t primitives = 0;
  std::vector<uint8_t> vertices; // as the guest wrote them
  std::vector<uint16_t> indices; // triangles, from 0
  std::vector<uint8_t> list;     // the list itself, should the vertex size differ when it is drawn
  // FIFO thread only: where this picture's buffers hold the shape already (valid while the number is the picture's).
  mutable uint32_t sharedPicture = 0;
  mutable bool joined = false; // something was joined to it, which needs it at the end of the buffers
  mutable aurora::gfx::Range sharedVerts{};
  mutable aurora::gfx::Range sharedIndices{};
};

// Copies of one model with matrices of their own (GXAurora.h). Not changed any more once it is drawn.
struct AuroraRow {
  std::atomic<uint32_t> references{1};
  uint32_t count = 0;
  std::vector<float> data; // 36 an entry: position, normal, texture matrix
};
