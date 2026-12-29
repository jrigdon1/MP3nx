// Disc reads on the Switch: files stay open (opening one on the SD card for every read is slow), and the time spent
// is added up, because reads run on the game's thread and so count as frame time.
#if defined(__SWITCH__)
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <cstring>
#include <deque>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>

extern "C" int kartpad_opt(const char* key, int fallback);

namespace {
// Reading ahead (build 51). The game reads the disc on its own thread, 2 ms a time, hundreds of times while the next area
// comes in; 84% of those reads continue where the last one of the same file ended. A thread on another core fetches the
// next pieces, so that they are a copy when the game asks. What the game sees does not change: a read is still
// finished when it returns. perf.cfg `read_ahead N`: KiB to stay ahead (256; 0: off); `read_ahead_check 1`: compare all.
constexpr uint32_t kPiece = 64 * 1024;
struct Piece { uint64_t start; std::vector<uint8_t> data; uint64_t End() const { return start + data.size(); } };
struct Open {
    int fd = -1;
    off_t size = 0;
    uint64_t used = 0;
    uint64_t lastEnd = ~0ull;    // where the game's last read ended
    std::deque<Piece> pieces;    // one after the other without gaps
    uint64_t wantEnd = 0;        // the reader stays busy with this file up to here
    uint64_t fetching = 0;       // piece being read now, valid while busy
    uint32_t fetchingSize = 0;
    bool busy = false;
    uint32_t users = 0;          // reads under way (the game's thread, the helper of dvd.cpp): it is not closed
    uint32_t turn = 0;           // counts the times the pieces were thrown away
    uint64_t Next() const { return pieces.empty() ? nextStart : pieces.back().End(); }
    uint64_t nextStart = 0;      // where the pieces begin while there are none
};
std::mutex g_mutex;              // everything below and the files; never held while the card is read
std::mutex g_card;               // the card: a file has one position
std::condition_variable g_work, g_done;
std::map<std::string, Open> g_open;
std::map<std::string, uint32_t> g_read; // file name -> KB since the last report
uint64_t g_clock = 0, g_bytes = 0;
uint32_t g_count = 0, g_ahead = 0, g_wrong = 0;
std::atomic<uint64_t> g_lastReadTick{0};  // when the last read ended (armGetSystemTick)
double g_ms = 0, g_worst = 0;
uint32_t g_helperCount = 0; // reads that did not hold up the game (dvd.cpp, LaterRead)
uint64_t g_helperBytes = 0;
double g_helperMs = 0;
constexpr size_t kMaxOpen = 12;

uint32_t AheadBytes() {
    static const uint32_t n = static_cast<uint32_t>(std::clamp(kartpad_opt("read_ahead", 256), 0, 2048)) * 1024;
    return n;
}

bool ReadCard(int fd, uint64_t offset, uint32_t length, uint8_t* to) {
    std::lock_guard card(g_card);
    if (lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) return false;
    for (uint32_t done = 0; done < length;) {
        const ssize_t n = read(fd, to + done, length - done);
        if (n <= 0) return false;
        done += static_cast<uint32_t>(n);
    }
    g_lastReadTick.store(armGetSystemTick(), std::memory_order_relaxed);
    return true;
}

void Reader() {
    std::unique_lock lock(g_mutex);
    for (;;) {
        Open* file = nullptr;
        for (auto& [path, f] : g_open)
            if (f.Next() < f.wantEnd && (file == nullptr || f.used > file->used)) file = &f;
        if (file == nullptr) { g_work.wait(lock); continue; }
        Piece piece{file->Next(), std::vector<uint8_t>(static_cast<size_t>(std::min<uint64_t>(kPiece, file->wantEnd - file->Next())))};
        file->busy = true; // so it is not closed either
        file->fetching = piece.start;
        file->fetchingSize = static_cast<uint32_t>(piece.data.size());
        const uint32_t turn = file->turn;
        lock.unlock();
        const bool ok = ReadCard(file->fd, piece.start, static_cast<uint32_t>(piece.data.size()), piece.data.data());
        lock.lock();
        file->busy = false;
        if (!ok) file->wantEnd = 0;
        else if (turn == file->turn) file->pieces.push_back(std::move(piece));
        g_done.notify_all();
    }
}
}

// Milliseconds since the game last read the disc. Cache writes to the SD card wait for a quiet moment (build 30:
// the 7 MB pipeline list rewritten every 10 s and per-shader appends made disc reads take up to 1.4 s).
extern "C" uint64_t prime_switch_disc_quiet_ms() {
    const u64 last = g_lastReadTick.load(std::memory_order_relaxed);
    return armTicksToNs(armGetSystemTick() - last) / 1000000ull;
}

thread_local bool t_discHelper = false; // set by the helper thread of dvd.cpp

// Is all of it here already, so that a read is only a copy?
bool prime_switch_disc_ready(const std::string& path, uint64_t offset, uint32_t length) {
    std::lock_guard lock(g_mutex);
    const auto it = g_open.find(path);
    if (it == g_open.end()) return false;
    uint64_t at = offset;
    for (const Piece& p : it->second.pieces) if (at >= p.start && at < p.End()) at = p.End();
    return at >= offset + length;
}

// 0 = done, 1 = no file, 2 = bad offset, 3 = too short
int prime_switch_disc_read(const std::string& path, uint64_t offset, uint32_t length, uint8_t* to) {
    const u64 start = armGetSystemTick();
    std::unique_lock lock(g_mutex);
    auto it = g_open.find(path);
    if (it == g_open.end()) {
        if (g_open.size() >= kMaxOpen) {
            auto old = g_open.end();
            for (auto o = g_open.begin(); o != g_open.end(); ++o)
                if (!o->second.busy && o->second.users == 0 && (old == g_open.end() || o->second.used < old->second.used)) old = o;
            if (old != g_open.end()) {
                close(old->second.fd);
                g_open.erase(old);
            }
        }
        const int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0) return 1;
        it = g_open.try_emplace(path).first;
        it->second.fd = fd;
        it->second.size = lseek(fd, 0, SEEK_END);
    }
    Open& file = it->second;
    struct Using { Open& f; explicit Using(Open& o) : f(o) { ++f.users; } ~Using() { --f.users; } } inUse(file); // ends before `lock` does
    file.used = ++g_clock;
    if (file.size < 0 || offset >= static_cast<uint64_t>(file.size)) return 2;
    if (length > static_cast<uint64_t>(file.size) - offset) return 3;
    const uint64_t end = offset + length;
    const uint32_t ahead = AheadBytes();

    uint64_t at = offset;
    bool good = true, card = false;
    while (at < end) {
        const Piece* have = nullptr;
        for (const Piece& p : file.pieces) if (at >= p.start && at < p.End()) { have = &p; break; }
        if (have != nullptr) {
            const size_t n = static_cast<size_t>(std::min(end, have->End()) - at);
            std::memcpy(to + (at - offset), have->data.data() + (at - have->start), n);
            at += n;
        } else if (file.busy && file.fetching == file.Next() && at >= file.fetching && at < file.fetching + file.fetchingSize) {
            g_done.wait(lock); // on its way
        } else {
            lock.unlock();
            good = ReadCard(file.fd, at, static_cast<uint32_t>(end - at), to + (at - offset));
            lock.lock();
            card = true;
            break;
        }
    }
    if (!good) return 3;
    if (!card && length != 0) ++g_ahead;
    static const bool check = kartpad_opt("read_ahead_check", 0) != 0;
    if (check && !card) {
        std::vector<uint8_t> again(length);
        lock.unlock();
        const bool same = ReadCard(file.fd, offset, length, again.data()) && std::memcmp(again.data(), to, length) == 0;
        lock.lock();
        if (!same && ++g_wrong <= 20) std::printf("[disc] READ AHEAD WRONG: %s at %llu, %u bytes\n", path.c_str(), static_cast<unsigned long long>(offset), length);
    }

    if (ahead != 0) {
        static const bool started = [] { std::thread(Reader).detach(); return true; }();
        (void)started;
        const bool onwards = offset == file.lastEnd || !card;
        const uint64_t known = file.Next();
        if (card && !(at >= (file.pieces.empty() ? known : file.pieces.front().start) && end <= known)) {
            // Somewhere else: start again behind this read.
            file.pieces.clear();
            file.nextStart = end;
            ++file.turn;
        }
        while (!file.pieces.empty() && file.pieces.front().End() + kPiece <= offset) {
            file.nextStart = file.pieces.front().End();
            file.pieces.pop_front();
        }
        file.wantEnd = std::min<uint64_t>(static_cast<uint64_t>(file.size), end + (onwards ? ahead : std::min(ahead, kPiece)));
        file.lastEnd = end;
        if (file.Next() < file.wantEnd) g_work.notify_one();
    }

    const u64 now = armGetSystemTick();
    const double ms = armTicksToNs(now - start) / 1e6;
    if (ms > 100.0) std::printf("[disc] slow read: %.1f ms for %u KB of %s\n", ms, (length + 1023) / 1024,
                                path.substr(path.find_last_of('/') + 1).c_str());
    if (t_discHelper) {
        ++g_helperCount;
        g_helperBytes += length;
        g_helperMs += ms;
        return 0;
    }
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

// Shown once per start; the game goes on afterwards, since the other games may be fine.
void prime_switch_short_files(const std::vector<std::string>& lines) {
    std::string all = "These files on the SD card are missing or were not copied completely. Copy them again:\n";
    for (size_t i = 0; i < lines.size() && i < 12; ++i) all += "\n" + lines[i];
    if (lines.size() > 12) all += "\n... and " + std::to_string(lines.size() - 12) + " more (see log.txt)";
    // On its own thread: the menu must start even if the message never comes back (it does not in the emulator).
    std::thread([all] {
    static ErrorApplicationConfig c;
    Result rc = errorApplicationCreate(&c, "Some game files on the SD card are not complete.\nChoose Details to see which ones.", all.c_str());
    if (R_SUCCEEDED(rc)) rc = errorApplicationShow(&c);
    std::printf("[dvd] message shown: 0x%x\n", rc);
    }).detach();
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
    if (g_helperCount != 0) {
        std::printf("[disc] helper thread: %u reads, %llu KB, %.1f ms the game did not wait\n", g_helperCount, static_cast<unsigned long long>(g_helperBytes >> 10), g_helperMs);
        g_helperCount = 0; g_helperBytes = 0; g_helperMs = 0;
    }
    if (g_count == 0) return;
    std::printf("[disc] %u reads (%u ahead), %llu KB, %.1f ms in all, longest %.1f ms:", g_count, g_ahead,
                static_cast<unsigned long long>(g_bytes >> 10), g_ms, g_worst);
    for (const auto& [name, kb] : g_read) std::printf(" %s %u", name.c_str(), kb);
    std::printf("\n");
    g_read.clear();
    g_bytes = 0; g_count = g_ahead = 0; g_ms = g_worst = 0;
}
#endif
