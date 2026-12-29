// A fast THP picture decoder (hand-written), in place of the games' own THPVideoDecode translated from PowerPC.
// Prime 2's opening film has 60 pictures a second, two for every one drawn, with its sound inside the picture frames: the translated
// decoder took about 25 ms of a 33 ms step on the Switch, the film fell behind and its sound ran dry (heard as crackling).
// The arithmetic is that of aurora's lib/dolphin/thp/THPDec.cpp (the SDK's float IDCT with its shortcuts, results bit for bit the
// same); new are the table look-ups for the Huffman codes and the column pass on eight columns at once.
#include "thp_fast.h"
#include <algorithm>
#include <cstring>

#if defined(__x86_64__)
#pragma clang attribute push(__attribute__((target("avx2,fma"))), apply_to = function)
#endif
namespace {
typedef float F8 __attribute__((ext_vector_type(8)));
typedef int32_t I8 __attribute__((ext_vector_type(8)));
typedef uint8_t B8 __attribute__((ext_vector_type(8)));

constexpr uint8_t kNatural[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                  41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                  30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
constexpr double kAan[8] = {1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f};
constexpr float kSqrt2 = 1.414213562f, kC2 = 1.847759065f, kC2MinusC6 = 1.082392200f, kC2PlusC6 = 2.613125930f, kC6 = kC2 - kC2MinusC6;
constexpr float kBias = 128.0f * 8.0f;
constexpr int kLook = 10;

struct Huffman {
    uint16_t look[1 << kLook]; // length << 8 | symbol; 0: longer code
    uint32_t end[17];          // first code past this length, left-aligned to 16 bits
    int32_t base[17];          // symbol index = (code >> (16 - length)) + base
    uint8_t symbols[256];
    int count;
    bool valid;
};
struct Decoder {
    Huffman huff[4];
    float quant[3][64];
    bool quantValid[3];
    uint8_t q[3], dc[3], ac[3];
    int32_t pred[3];
    uint32_t width, height, restart;
};

inline float Fma(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
inline F8 Fma(F8 a, F8 b, F8 c) { return __builtin_elementwise_fma(a, b, c); }
inline F8 Fma(F8 a, float b, F8 c) { return Fma(a, F8(b), c); }
template <class T> struct Even { T o0, o1, o2, o3; };
template <class T> struct Odd { T o7, o6, o5, o4; };
template <class T> inline Even<T> EvenHalf(T s04, T d04, T s26, T d26) {
    const T r = Fma(d26, kSqrt2, -s26);
    return {s04 + s26, d04 + r, d04 - r, s04 - s26};
}
template <class T> inline Odd<T> OddHalf(T z10, T z11, T z12, T z13) {
    const T o7 = z11 + z13, z5 = (z10 + z12) * kC2, o6 = Fma(-z10, kC2PlusC6, z5) - o7;
    const T o5 = Fma(z11 - z13, kSqrt2, -o6), o4 = Fma(-z12, kC2MinusC6, z5) - o5;
    return {o7, o6, o5, o4};
}
inline void Combine(float* w, const Even<float>& e, const Odd<float>& o) {
    w[0] = e.o0 + o.o7; w[1] = e.o1 + o.o6; w[2] = e.o2 + o.o5; w[3] = e.o3 + o.o4;
    w[4] = e.o3 - o.o4; w[5] = e.o2 - o.o5; w[6] = e.o1 - o.o6; w[7] = e.o0 - o.o7;
}
inline void Row(float* w, const int16_t* c, const float* q) {
    uint64_t lo, hi;
    std::memcpy(&lo, c, 8);
    std::memcpy(&hi, c + 4, 8);
    if (hi == 0) {
        if ((lo >> 16) == 0) {
            const float v = static_cast<float>(c[0]) * q[0];
            for (int i = 0; i < 8; ++i) w[i] = v;
            return;
        }
        if ((lo >> 32) == 0) {
            const float dc = static_cast<float>(c[0]) * q[0], ac = static_cast<float>(c[1]) * q[1];
            const float a1 = Fma(ac, kC2, -ac), a2 = Fma(ac, kSqrt2, -a1), a3 = Fma(-ac, kC6, a2);
            w[0] = dc + ac; w[1] = dc + a1; w[2] = dc + a2; w[3] = dc - a3;
            w[4] = dc + a3; w[5] = dc - a2; w[6] = dc - a1; w[7] = dc - ac;
            return;
        }
        const float x0 = static_cast<float>(c[0]) * q[0], x1 = static_cast<float>(c[1]) * q[1];
        const float x2 = static_cast<float>(c[2]) * q[2], x3 = static_cast<float>(c[3]) * q[3];
        const float s = x0 + x2, d = x0 - x2;
        Combine(w, Even<float>{s, Fma(x2, kSqrt2, d), Fma(-x2, kSqrt2, s), d}, OddHalf<float>(-x3, x1, x1, x3));
        return;
    }
    const float x0 = static_cast<float>(c[0]) * q[0], x1 = static_cast<float>(c[1]) * q[1];
    const float x2 = static_cast<float>(c[2]) * q[2], x3 = static_cast<float>(c[3]) * q[3];
    const float c4 = c[4], c5 = c[5], c6 = c[6], c7 = c[7];
    Combine(w, EvenHalf<float>(Fma(c4, q[4], x0), Fma(-c4, q[4], x0), Fma(c6, q[6], x2), Fma(-c6, q[6], x2)),
            OddHalf<float>(Fma(c5, q[5], -x3), Fma(c7, q[7], x1), Fma(-c7, q[7], x1), Fma(c5, q[5], x3)));
}
// Rows 0-3 go to one 8x4 tile, 4-7 to the tile below it.
inline void Idct(const int16_t* c, const float* q, uint8_t* top, uint8_t* bottom) {
    alignas(32) float w[64];
    for (int r = 0; r < 8; ++r) Row(w + r * 8, c + r * 8, q + r * 8);
    F8 x[8];
    std::memcpy(x, w, sizeof(w));
    const Even<F8> e = EvenHalf<F8>((x[0] + x[4]) + kBias, (x[0] - x[4]) + kBias, x[2] + x[6], x[2] - x[6]);
    const Odd<F8> o = OddHalf<F8>(x[5] - x[3], x[1] + x[7], x[1] - x[7], x[5] + x[3]);
    auto put = [](uint8_t* out, F8 v) {
        v = __builtin_elementwise_min(__builtin_elementwise_max(v * 0.125f, F8(0.0f)), F8(255.0f));
        const B8 b = __builtin_convertvector(__builtin_convertvector(v, I8), B8);
        std::memcpy(out, &b, 8);
    };
    put(top, e.o0 + o.o7); put(top + 8, e.o1 + o.o6); put(top + 16, e.o2 + o.o5); put(top + 24, e.o3 + o.o4);
    put(bottom, e.o3 - o.o4); put(bottom + 8, e.o2 - o.o5); put(bottom + 16, e.o1 - o.o6); put(bottom + 24, e.o0 - o.o7);
}

struct Bits {
    const uint8_t* data;
    size_t pos; // in bits
    uint64_t Peek() const { // at least 57 bits, left-aligned
        uint64_t v;
        std::memcpy(&v, data + (pos >> 3), 8);
        return __builtin_bswap64(v) << (pos & 7);
    }
};
inline int32_t Extend(uint64_t bits, uint32_t n) { // n > 0: the top n bits of `bits`
    const int32_t v = static_cast<int32_t>(bits >> (64 - n));
    return v < (1 << (n - 1)) ? v - (1 << n) + 1 : v;
}
inline bool Symbol(const Huffman& h, uint64_t bits, uint32_t& length, uint32_t& symbol) {
    if (const uint16_t e = h.look[bits >> (64 - kLook)]) {
        length = e >> 8;
        symbol = e & 255;
        return true;
    }
    const uint32_t code = static_cast<uint32_t>(bits >> 48);
    for (uint32_t l = kLook + 1; l <= 16; ++l) {
        if (code < h.end[l]) {
            length = l;
            symbol = h.symbols[(static_cast<int32_t>(code >> (16 - l)) + h.base[l]) & 255];
            return true;
        }
    }
    return false;
}
bool Block(Decoder& d, Bits& in, int comp, uint8_t* top, uint8_t* bottom) {
    alignas(16) int16_t c[64] = {};
    uint32_t length, symbol;
    uint64_t bits = in.Peek();
    if (!Symbol(d.huff[d.dc[comp] * 2], bits, length, symbol) || symbol > 16) return false;
    if (symbol != 0) d.pred[comp] += Extend(bits << length, symbol);
    in.pos += length + symbol;
    c[0] = static_cast<int16_t>(d.pred[comp]);
    const Huffman& ac = d.huff[d.ac[comp] * 2 + 1];
    const float* q = d.quant[d.q[comp]];
    bool flat = true;
    for (uint32_t k = 1; k < 64;) {
        bits = in.Peek();
        if (!Symbol(ac, bits, length, symbol)) return false;
        const uint32_t run = symbol >> 4, n = symbol & 15;
        in.pos += length + n;
        if (n == 0) {
            if (run != 15) break;
            k += 16;
            continue;
        }
        k += run;
        if (k >= 64) return false;
        c[kNatural[k++]] = static_cast<int16_t>(Extend(bits << length, n));
        flat = false;
    }
    if (flat) {
        const float v = (static_cast<float>(c[0]) * q[0] + kBias) * 0.125f;
        const uint8_t b = v <= 0.0f ? 0 : v >= 255.0f ? 255 : static_cast<uint8_t>(v);
        std::memset(top, b, 32);
        std::memset(bottom, b, 32);
        return true;
    }
    Idct(c, q, top, bottom);
    return true;
}

bool Tables(Decoder& d, const uint8_t* p, size_t n) {
    while (n >= 17) {
        const uint8_t id = p[0];
        if ((id >> 4) > 1 || (id & 15) > 1) return false;
        Huffman& h = d.huff[(id & 15) * 2 + (id >> 4)];
        std::memset(&h, 0, sizeof(h));
        for (int l = 1; l <= 16; ++l) h.count += p[l];
        if (h.count > 256 || static_cast<size_t>(h.count) > n - 17) return false;
        std::memcpy(h.symbols, p + 17, h.count);
        uint32_t code = 0;
        int32_t index = 0;
        for (int l = 1; l <= 16; ++l) {
            const uint32_t count = p[l];
            if (code + count > (1u << l)) return false;
            h.base[l] = index - static_cast<int32_t>(code);
            if (l <= kLook) {
                for (uint32_t i = 0; i < count; ++i) {
                    const uint32_t first = (code + i) << (kLook - l);
                    std::fill_n(h.look + first, 1u << (kLook - l), static_cast<uint16_t>(l << 8 | h.symbols[index + i]));
                }
            }
            code += count;
            index += static_cast<int32_t>(count);
            h.end[l] = code << (16 - l);
            code <<= 1;
        }
        h.valid = true;
        p += 17 + h.count;
        n -= 17 + h.count;
    }
    return n == 0;
}
bool Headers(Decoder& d, const uint8_t* f, size_t limit, size_t& scan) {
    size_t at = 0;
    while (at + 4 < limit) {
        if (f[at] != 0xFF) return false;
        while (at < limit && f[at] == 0xFF) ++at;
        const uint8_t marker = f[at++];
        if (marker == 0xD8) continue;
        const size_t size = static_cast<size_t>(f[at]) << 8 | f[at + 1];
        if (size < 2 || at + size > limit) return false;
        const uint8_t* p = f + at + 2;
        const size_t n = size - 2;
        at += size;
        if ((marker >= 0xE0 && marker <= 0xEF) || marker == 0xFE) continue;
        switch (marker) {
        case 0xC0:
            if (n < 15 || p[0] != 8 || p[5] != 3 || p[7] != 0x22 || p[10] != 0x11 || p[13] != 0x11) return false;
            d.height = static_cast<uint32_t>(p[1]) << 8 | p[2];
            d.width = static_cast<uint32_t>(p[3]) << 8 | p[4];
            for (int i = 0; i < 3; ++i) if ((d.q[i] = p[8 + i * 3]) > 2) return false;
            break;
        case 0xC4: if (!Tables(d, p, n)) return false; break;
        case 0xDB:
            if (n % 65 != 0) return false;
            for (size_t t = 0; t < n; t += 65) {
                if (p[t] > 2) return false;
                for (int i = 0; i < 64; ++i) {
                    const int k = kNatural[i];
                    d.quant[p[t]][k] = static_cast<float>(static_cast<double>(static_cast<float>(p[t + 1 + i])) * kAan[k >> 3] * kAan[k & 7]);
                }
                d.quantValid[p[t]] = true;
            }
            break;
        case 0xDD: if (n != 2) return false; d.restart = static_cast<uint32_t>(p[0]) << 8 | p[1]; break;
        case 0xDA:
            if (n < 10 || p[0] != 3 || p[7] != 0 || p[8] != 63 || p[9] != 0) return false;
            for (int i = 0; i < 3; ++i) {
                d.dc[i] = p[2 + i * 2] >> 4;
                d.ac[i] = p[2 + i * 2] & 15;
                if (d.dc[i] > 1 || d.ac[i] > 1 || !d.huff[d.dc[i] * 2].valid || !d.huff[d.ac[i] * 2 + 1].valid || !d.quantValid[d.q[i]]) return false;
            }
            scan = at;
            return true;
        default: return false;
        }
    }
    return false;
}

bool Decode(const uint8_t* f, size_t limit, uint8_t* y, uint8_t* u, uint8_t* v, uint32_t* width, uint32_t* height) {
    Decoder d;
    std::memset(&d, 0, sizeof(d));
    size_t scan = 0;
    if (!Headers(d, f, limit, scan)) return false;
    *width = d.width;
    *height = d.height;
    if (d.width == 0 || d.height == 0 || ((d.width | d.height) & 15) != 0) return false;
    const uint32_t columns = d.width / 16, rows = d.height / 16;
    const size_t line = static_cast<size_t>(columns) * 2 * 32, half = static_cast<size_t>(columns) * 32; // one row of tiles
    Bits in{f, scan * 8};
    uint32_t count = 0;
    for (uint32_t r = 0; r < rows; ++r) {
        uint8_t *ty = y + r * 4 * line, *tu = u + r * 2 * half, *tv = v + r * 2 * half;
        for (uint32_t c = 0; c < columns; ++c, ty += 64, tu += 32, tv += 32) {
            if ((in.pos >> 3) + 1600 > limit) return false; // six blocks of at most 64 codes of 31 bits
            if (!Block(d, in, 0, ty, ty + line) || !Block(d, in, 0, ty + 32, ty + 32 + line) || !Block(d, in, 0, ty + 2 * line, ty + 3 * line) ||
                !Block(d, in, 0, ty + 2 * line + 32, ty + 3 * line + 32) || !Block(d, in, 1, tu, tu + half) || !Block(d, in, 2, tv, tv + half)) return false;
            if (d.restart != 0 && ++count == d.restart) {
                in.pos = (in.pos + 7) & ~static_cast<size_t>(7);
                count = 0;
                d.pred[0] = d.pred[1] = d.pred[2] = 0;
            }
        }
    }
    return true;
}
} // namespace
#if defined(__x86_64__)
#pragma clang attribute pop
#endif

bool ThpFastDecode(const uint8_t* file, size_t limit, uint8_t* y, uint8_t* u, uint8_t* v, uint32_t* width, uint32_t* height) noexcept {
#if defined(__x86_64__)
    static const bool able = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    if (!able) return false;
#endif
    return Decode(file, limit, y, u, v, width, height);
}
