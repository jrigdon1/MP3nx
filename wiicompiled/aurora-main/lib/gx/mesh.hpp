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
};
