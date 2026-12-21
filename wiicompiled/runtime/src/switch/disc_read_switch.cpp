// Disc reads on the Switch: files stay open (opening one on the SD card for every read is slow), and the time spent
// is added up, because reads run on the game's thread and so count as frame time.
#if defined(__SWITCH__)
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <cstring>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {
struct Open { int fd; off_t size; uint64_t used; };
std::mutex g_mutex;
std::map<std::string, Open> g_open;
std::map<std::string, uint32_t> g_read; // file name -> KB since the last report
uint64_t g_clock = 0, g_bytes = 0;
uint32_t g_count = 0;
std::atomic<uint64_t> g_lastReadTick{0};  // when the last read ended (armGetSystemTick)
double g_ms = 0, g_worst = 0;
constexpr size_t kMaxOpen = 12;
}

// Milliseconds since the game last read the disc. Cache writes to the SD card wait for a quiet moment (build 30:
// the 7 MB pipeline list rewritten every 10 s and per-shader appends made disc reads take up to 1.4 s).
extern "C" uint64_t prime_switch_disc_quiet_ms() {
    const u64 last = g_lastReadTick.load(std::memory_order_relaxed);
    return armTicksToNs(armGetSystemTick() - last) / 1000000ull;
}

// 0 = done, 1 = no file, 2 = bad offset, 3 = too short
int prime_switch_disc_read(const std::string& path, uint64_t offset, uint32_t length, uint8_t* to) {
    const u64 start = armGetSystemTick();
    std::lock_guard lock(g_mutex);
    auto it = g_open.find(path);
    if (it == g_open.end()) {
        if (g_open.size() >= kMaxOpen) {
            auto old = std::min_element(g_open.begin(), g_open.end(), [](auto& a, auto& b) { return a.second.used < b.second.used; });
            close(old->second.fd);
            g_open.erase(old);
        }
        const int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0) return 1;
        it = g_open.emplace(path, Open{fd, lseek(fd, 0, SEEK_END), 0}).first;
    }
    Open& file = it->second;
    file.used = ++g_clock;
    if (file.size < 0 || offset >= static_cast<uint64_t>(file.size) || lseek(file.fd, static_cast<off_t>(offset), SEEK_SET) < 0) return 2;
    if (length > static_cast<uint64_t>(file.size) - offset) return 3;
    for (uint32_t done = 0; done < length;) {
        const ssize_t n = read(file.fd, to + done, length - done);
        if (n <= 0) return 3;
        done += static_cast<uint32_t>(n);
    }
    const u64 end = armGetSystemTick();
    g_lastReadTick.store(end, std::memory_order_relaxed);
    const double ms = armTicksToNs(end - start) / 1e6;
    if (ms > 100.0) std::printf("[disc] slow read: %.1f ms for %u KB of %s\n", ms, (length + 1023) / 1024,
                                path.substr(path.find_last_of('/') + 1).c_str());
    g_ms += ms;
    g_worst = std::max(g_worst, ms);
    ++g_count;
    g_bytes += length;
    g_read[path.substr(path.find_last_of('/') + 1)] += (length + 1023) / 1024;
    return 0;
}

static bool ListFolder(FsFileSystem* card, const std::string& folder, const std::string& below,
                       std::vector<std::pair<std::string, uint64_t>>& out) {
    if (folder.size() >= FS_MAX_PATH) return false;
    char path[FS_MAX_PATH]{};
    std::memcpy(path, folder.c_str(), folder.size());
    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(card, path, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir))) return false;
    std::vector<FsDirectoryEntry> entries, part(32);
    Result rc = 0;
    for (;;) {
        s64 n = 0;
        rc = fsDirRead(&dir, &n, part.size(), part.data());
        if (R_FAILED(rc) || n <= 0) break;
        entries.insert(entries.end(), part.begin(), part.begin() + n);
    }
    fsDirClose(&dir); // before the folders in it: one open at a time
    if (R_FAILED(rc)) return false;
    for (const FsDirectoryEntry& e : entries) {
        const std::string name = e.name;
        if (e.type == FsDirEntryType_File) out.emplace_back(below + name, static_cast<uint64_t>(e.file_size));
        else if (!ListFolder(card, folder + "/" + name, below + name + "/", out)) return false;
    }
    return true;
}

bool prime_switch_list_files(const std::string& root, std::vector<std::pair<std::string, uint64_t>>& out) {
    FsFileSystem* card = nullptr;
    char path[FS_MAX_PATH];
    if (fsdevTranslatePath(root.c_str(), &card, path) != 0 || card == nullptr) return false;
    std::string folder = path;
    while (folder.size() > 1 && folder.back() == '/') folder.pop_back();
    return ListFolder(card, folder, "", out);
}

void prime_switch_disc_report() {
    std::lock_guard lock(g_mutex);
    if (g_count == 0) return;
    std::printf("[disc] %u reads, %llu KB, %.1f ms in all, longest %.1f ms:", g_count, static_cast<unsigned long long>(g_bytes >> 10), g_ms, g_worst);
    for (const auto& [name, kb] : g_read) std::printf(" %s %u", name.c_str(), kb);
    std::printf("\n");
    g_read.clear();
    g_bytes = 0; g_count = 0; g_ms = g_worst = 0;
}
#endif
