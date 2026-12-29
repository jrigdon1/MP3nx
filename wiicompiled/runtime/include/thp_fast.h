#pragma once
#include <cstddef>
#include <cstdint>
// Decodes one THP picture (4:2:0) to the game's I8 tiles. true: done. false: nothing usable written, let the game's own decoder run.
// `limit`: bytes that may be read from `file` on.
bool ThpFastDecode(const uint8_t* file, size_t limit, uint8_t* y, uint8_t* u, uint8_t* v, uint32_t* width, uint32_t* height) noexcept;
