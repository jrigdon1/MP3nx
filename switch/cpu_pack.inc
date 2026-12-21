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
