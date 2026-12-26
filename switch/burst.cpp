// burst <pid> <seconds> <out prefix>: records the window of our own test copy (PrintWindow) and looks for flicker: pictures in which many
// pixels differ from the one before AND the one after while those two agree. Prints a summary, saves the worst as BMP triples.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
static HWND g_h; static DWORD g_pid;
static BOOL CALLBACK Cb(HWND h, LPARAM) { DWORD p; GetWindowThreadProcessId(h, &p); RECT r; GetClientRect(h, &r); if (p == g_pid && IsWindowVisible(h) && r.right > 300) { g_h = h; return FALSE; } return TRUE; }
constexpr int W = 640, H = 360; using Img = std::vector<unsigned char>;
static void Save(const std::string& n, const Img* v[3]) {
    const int w = W * 3; std::vector<unsigned char> d(w * H * 3);
    for (int k = 0; k < 3; ++k) for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) for (int c = 0; c < 3; ++c) d[(y * w + k * W + x) * 3 + c] = (*v[k])[(y * W + x) * 3 + c];
    BITMAPFILEHEADER f{0x4D42, DWORD(54 + d.size()), 0, 0, 54}; BITMAPINFOHEADER b{40, w, -H, 1, 24}; FILE* o = fopen(n.c_str(), "wb"); fwrite(&f, 14, 1, o); fwrite(&b, 40, 1, o); fwrite(d.data(), 1, d.size(), o); fclose(o);
}
int main(int, char** a) {
    SetProcessDPIAware(); g_pid = atoi(a[1]); EnumWindows(Cb, 0); if (!g_h) { puts("no window"); return 1; }
    RECT r; GetClientRect(g_h, &r); HDC dc = GetDC(g_h), m = CreateCompatibleDC(dc), s = CreateCompatibleDC(dc);
    SelectObject(m, CreateCompatibleBitmap(dc, r.right, r.bottom)); BITMAPINFO bi{{40, W, -H, 1, 32}}; void* px; SelectObject(s, CreateDIBSection(dc, &bi, 0, &px, 0, 0)); SetStretchBltMode(s, HALFTONE);
    std::vector<Img> v; const DWORD end = GetTickCount() + DWORD(atof(a[2]) * 1000); int shots = 0;
    while (GetTickCount() < end && v.size() < 1500) {
        PrintWindow(g_h, m, 3); StretchBlt(s, 0, 0, W, H, m, 0, 0, r.right, r.bottom, SRCCOPY); GdiFlush(); ++shots;
        Img i(W * H * 3); auto* p = static_cast<unsigned char*>(px); for (int k = 0; k < W * H; ++k) for (int c = 0; c < 3; ++c) i[k * 3 + c] = p[k * 4 + c];
        if (v.empty() || v.back() != i) v.push_back(std::move(i)); Sleep(2);
    }
    for (int part = 0; part < 3; ++part) { // three contact sheets of 24 pictures in a row, 6 x 4 at half size
        const int w = W / 2, h = H / 2, from = int(v.size()) * (part + 1) / 4; if (from + 24 > int(v.size())) break;
        std::vector<unsigned char> d(size_t(w * 6) * (h * 4) * 3);
        for (int k = 0; k < 24; ++k) for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) for (int c = 0; c < 3; ++c)
            d[((k / 6 * h + y) * size_t(w * 6) + k % 6 * w + x) * 3 + c] = v[from + k][(y * 2 * W + x * 2) * 3 + c];
        BITMAPFILEHEADER f{0x4D42, DWORD(54 + d.size()), 0, 0, 54}; BITMAPINFOHEADER b{40, w * 6, -h * 4, 1, 24}; FILE* o = fopen((std::string(a[3]) + "_sheet" + std::to_string(part) + ".bmp").c_str(), "wb"); fwrite(&f, 14, 1, o); fwrite(&b, 40, 1, o); fwrite(d.data(), 1, d.size(), o); fclose(o);
    }
    { // the helmet rim (top and bottom middle) hardly ever changes: pictures in which it is off its usual look
        std::vector<int> px; for (int y = 0; y < H; ++y) for (int x = 270; x < 370; ++x) if (y < 7 || y >= 350) px.push_back(y * W + x);
        int bad = 0; std::string list; std::vector<std::pair<double, int>> w;
        for (int i = 1; i + 1 < int(v.size()); ++i) { int n = 0;
            for (int q0 : px) { int ab = 0, bc = 0, ac = 0; for (int c = 0; c < 3; ++c) { ab = std::max(ab, abs(v[i-1][q0*3+c] - v[i][q0*3+c])); bc = std::max(bc, abs(v[i+1][q0*3+c] - v[i][q0*3+c])); ac = std::max(ac, abs(v[i-1][q0*3+c] - v[i+1][q0*3+c])); } n += ab > 14 && bc > 14 && ac < std::min(ab, bc) / 2; }
            // the real fault: a rim that is dark before and after is clearly brighter in between, at the top and the bottom alike
            auto mean = [&](const Img& m, int y0, int y1) { double t = 0; int c = 0; for (int y = y0; y < y1; ++y) for (int x = 270; x < 370; ++x) { t += m[(y * W + x) * 3 + 1]; ++c; } return t / c; };
            const double t0 = mean(v[i-1], 0, 7), t1 = mean(v[i], 0, 7), t2 = mean(v[i+1], 0, 7), b0 = mean(v[i-1], 353, 360), b1 = mean(v[i], 353, 360), b2 = mean(v[i+1], 353, 360);
            const double q = t1 - std::max(t0, t2); (void)n; (void)b0; (void)b1; (void)b2; if (q > 12 && std::max(t0, t2) < 34) { ++bad; if (list.size() < 90) list += " " + std::to_string(i); w.push_back({q, i}); } }
        printf("HELMET RIM wrong in %d of %zu pictures:%s\n", bad, v.size(), list.c_str()); std::sort(w.rbegin(), w.rend());
        for (int k = 0; k < 4 && k < int(w.size()); ++k) { const int i = std::clamp(w[k].second, 1, int(v.size()) - 2); const Img* t[3] = {&v[i-1], &v[i], &v[i+1]}; Save(std::string(a[3]) + "_rim" + std::to_string(k) + ".bmp", t); }
    }
    std::vector<std::pair<double, int>> o;
    for (int i = 1; i + 1 < int(v.size()); ++i) { int n = 0;
        for (int k = 0; k < W * H; ++k) { int ab = 0, bc = 0, ac = 0; for (int c = 0; c < 3; ++c) { ab = std::max(ab, abs(v[i-1][k*3+c] - v[i][k*3+c])); bc = std::max(bc, abs(v[i+1][k*3+c] - v[i][k*3+c])); ac = std::max(ac, abs(v[i-1][k*3+c] - v[i+1][k*3+c])); } n += ab > 24 && bc > 24 && ac < 12; }
        o.push_back({100.0 * n / (W * H), i}); }
    std::sort(o.rbegin(), o.rend()); double sum = 0; int big = 0; for (auto& x : o) { sum += x.first; big += x.first > 0.5; }
    printf("%d shots, %zu different pictures; flicker per picture %.3f%% of the area on average, worst %.2f%%, pictures above 0.5%%: %d\n", shots, v.size(), o.empty() ? 0 : sum / o.size(), o.empty() ? 0 : o[0].first, big);
    for (int k = 0; k < 3 && k < int(o.size()); ++k) { const int i = o[k].second; const Img* t[3] = {&v[i-1], &v[i], &v[i+1]}; Save(std::string(a[3]) + "_" + std::to_string(k) + ".bmp", t); printf("  worst %d: picture %d, %.2f%%\n", k, i, o[k].first); }
}
