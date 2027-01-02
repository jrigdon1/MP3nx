// mkdelta OLD NEW OUT: what changed between two finished programs, for the online update (see make_update.py).
// The Switch makes NEW from the player's own OLD and this. Output, all little endian: the operations, then the differences, then
// the new bytes (each preceded by its u64 size). One operation: u32 same-ish words, u32 new words, i32 by how many bytes the
// place in OLD moves afterwards. NEW is made word by word: difference + the word of OLD at that place (unaligned allowed).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
using namespace std;
typedef vector<unsigned char> Bytes;
static Bytes load(const char* p) { ifstream f(p, ios::binary); return Bytes(istreambuf_iterator<char>(f), {}); }
static uint32_t w(const Bytes& b, size_t i) { uint32_t v; memcpy(&v, &b[i], 4); return v; }
int main(int n, char** a) {
    if (n != 4) return 2;
    Bytes o = load(a[1]), d = load(a[2]);
    if (o.size() < 64 || d.size() < 64 || d.size() % 4) { puts("sizes"); return 1; }
    const int bits = 24, K = 16;
    vector<uint32_t> head(1u << bits, ~0u), next(o.size(), ~0u);
    auto hash = [&](const unsigned char* p) { uint64_t x, y; memcpy(&x, p, 8); memcpy(&y, p + 8, 8); return uint32_t(((x * 0x9E3779B97F4A7C15ull) ^ (y * 0xC2B2AE3D27D4EB4Full)) * 0xFF51AFD7ED558CCDull >> (64 - bits)); };
    for (size_t i = o.size() - K + 1; i-- > 0;) { uint32_t h = hash(&o[i]); next[i] = head[h]; head[h] = uint32_t(i); }
    const int64_t N = d.size(), O = o.size();
    auto fits = [&](int64_t p, int64_t q) { return q >= 0 && q + 4 <= O && w(d, p) == w(o, q); };
    // how well NEW at p goes on with OLD at q: +1 a right word, -1 a wrong one, until it has lost 8 from its best
    auto run = [&](int64_t p, int64_t q, int64_t limit, int64_t& len) { int64_t s = 0, best = 0; len = 0; for (int64_t i = 0; p + i < N && i < limit; i += 4) { if (q + i < 0 || q + i + 4 > O) break; s += fits(p + i, q + i) ? 1 : -1; if (s > best) { best = s; len = i + 4; } if (s < best - 8) break; } return best; };
    struct Op { int64_t p, q, len; };
    vector<Op> ops;
    int64_t p = 0, D = 0, lit = 0;
    while (p < N) {
        int64_t len, bl = 0, bq = 0, best = 0;
        if (int64_t s = run(p, p + D, N, len); s >= 4) { best = s + 2; bl = len; bq = p + D; }
        if (bl < 4096 && p + K <= N) {
            int tries = 0;
            for (uint32_t c = head[hash(&d[p])]; c != ~0u && tries < 200; c = next[c], ++tries) { int64_t s = run(p, c, 1 << 16, len); if (s > best) { best = s; bl = len; bq = c; } }
            if (best >= 4) run(p, bq, N, bl);
        }
        if (best < 4) { p += 4; continue; }
        // backwards into the words not yet covered
        int64_t s = 0, top = 0, back = 0;
        for (int64_t i = 4; p - i >= lit && bq - i >= 0; i += 4) { s += fits(p - i, bq - i) ? 1 : -1; if (s > top) { top = s; back = i; } if (s < top - 8) break; }
        ops.push_back({p - back, bq - back, bl + back});
        D = bq - p; p += bl; lit = p;
    }
    Bytes ctl, dif, ext; auto put = [](Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> 8 * i)); };
    int64_t at = 0, oldAt = 0; size_t i = 0;
    // operations: (words from OLD at oldAt), (new words), then OLD moves
    while (at < N) {
        int64_t copy = 0;
        if (i < ops.size() && ops[i].p == at) { copy = ops[i].len; for (int64_t k = 0; k < copy; k += 4) put(dif, w(d, at + k) - w(o, ops[i].q + k)); at += copy; oldAt = ops[i].q + copy; ++i; }
        int64_t to = i < ops.size() ? ops[i].p : N; ext.insert(ext.end(), d.begin() + at, d.begin() + to);
        put(ctl, uint32_t(copy / 4)); put(ctl, uint32_t((to - at) / 4)); at = to;
        put(ctl, uint32_t(int32_t(i < ops.size() ? ops[i].q - oldAt : 0)));
        if (i < ops.size()) oldAt = ops[i].q;
    }
    Bytes back; back.reserve(d.size()); int64_t from = 0; size_t di = 0, ei = 0; // the same steps as on the Switch
    for (size_t c = 0; c < ctl.size(); c += 12) {
        for (uint32_t k = w(ctl, c); k--; from += 4, di += 4) { if (from < 0 || from + 4 > O) { puts("outside"); return 1; } put(back, w(dif, di) + w(o, from)); }
        size_t e = size_t(w(ctl, c + 4)) * 4; back.insert(back.end(), ext.begin() + ei, ext.begin() + ei + e); ei += e;
        from += int32_t(w(ctl, c + 8));
    }
    if (back != d) { puts("the result is not the new program"); return 1; }
    ofstream f(a[3], ios::binary); for (Bytes* b : {&ctl, &dif, &ext}) { uint64_t z = b->size(); f.write((char*)&z, 8); f.write((char*)b->data(), z); }
    printf("operations %zu, from the old one %zu KB, new %zu KB\n", ops.size(), dif.size() >> 10, ext.size() >> 10);
}
