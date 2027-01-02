// The Switch's side of "Check for Update", see port_update.h. Two sources: with an update.cfg on the card the user's own PC
// (pc_update/trilogy_update.py), without one the public updates on GitHub (online_update/make_update.py). Those hold no programs,
// only what changed: each new program is made here out of the player's own one, whose sha256 must be one the update knows.
// Everything is loaded next to the old files first (.new) and compared with the signed list; only when all of them are right do
// they take the old ones' places. So a lost connection or a full card changes nothing.
#include "../../wiicompiled/runtime/include/port_update.h"
#include "update_switch.h"

#include <switch.h>

#include <arpa/inet.h>
#include <atomic>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <zlib.h>

// The standalone Prime 3 (PRIME_STANDALONE) has the online part alone: its own folder, program and public repository. It asks by itself
// when a save slot is loaded, and its version number settles most of it without reading the program (prime3_update_natives.cpp).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
#if defined(PRIME_STANDALONE)
#define UPDATE_REPOSITORY "MP3nx"
#define UPDATE_PROGRAM "prime3.nro"
#else
#define UPDATE_REPOSITORY "PrimeTrilogyNX"
#define UPDATE_PROGRAM "trilogy.nro"
#endif

namespace {
constexpr const char* kFolder = "sdmc:/switch/" PRIME_FOLDER "/";
struct File { std::string path, hash; u64 size = 0; std::string from, patch, patchHash; u64 load = 0; }; // the last four: online only
constexpr const char* kOnline = "https://raw.githubusercontent.com/jrigdon1/" UPDATE_REPOSITORY "/updates/";
struct Error { std::string text, detail; };
struct Stopped {};

std::mutex g_mutex;
PortUpdate::Shown g_shown{};
std::atomic<bool> g_busy{false}, g_stop{false};
std::string g_address;
int g_port = 47811;
u8 g_key[32];
std::vector<File> g_wanted;
bool g_online = false;
std::string g_base, g_newVersion;
std::atomic<u32> g_newSize{0};

void Show(PortUpdate::State state, const std::string& text, const std::string& detail = "", float part = -1.0f) {
    std::lock_guard lock(g_mutex);
    const bool fresh = state != g_shown.state || text != g_shown.text;
    g_shown.state = state;
    std::snprintf(g_shown.text, sizeof g_shown.text, "%s", text.c_str());
    std::snprintf(g_shown.detail, sizeof g_shown.detail, "%s", detail.c_str());
    g_shown.part = part;
    if (fresh) std::printf("[update] %s %s\n", text.c_str(), detail.c_str());
}
void Check() { if (g_stop) throw Stopped{}; }

std::string Hex(const u8* d, size_t n) {
    std::string s;
    char two[3];
    for (size_t i = 0; i < n; ++i) { std::snprintf(two, sizeof two, "%02x", d[i]); s += two; }
    return s;
}
std::string Sign(const std::string& text) {
    u8 mac[32];
    hmacSha256CalculateMac(mac, g_key, sizeof g_key, text.data(), text.size());
    return Hex(mac, sizeof mac);
}
std::string Nonce() { u8 r[16]; randomGet(r, sizeof r); return Hex(r, sizeof r); }
std::string Megabytes(u64 n) { char s[40]; std::snprintf(s, sizeof s, "%.1f MB", n / 1e6); return s; }

bool ReadSettings() {
    g_base.clear();
    FILE* f = std::fopen((std::string(kFolder) + "update.cfg").c_str(), "r");
    if (f == nullptr) return false;
    char line[200], name[32], value[128];
    bool key = false;
    while (std::fgets(line, sizeof line, f)) {
        if (std::sscanf(line, "%31s %127s", name, value) != 2) continue;
        if (std::strcmp(name, "pc") == 0) g_address = value;
        if (std::strcmp(name, "online_test") == 0 && std::strncmp(value, "http://127.0.0.1:", 17) == 0) g_base = value; // tests in the emulator
        if (std::strcmp(name, "port") == 0) g_port = std::atoi(value);
        if (std::strcmp(name, "key") == 0 && std::strlen(value) == 64) {
            key = true;
            for (int i = 0; i < 32; ++i) { unsigned v = 0; key = key && std::sscanf(value + 2 * i, "%2x", &v) == 1; g_key[i] = u8(v); }
        }
    }
    std::fclose(f);
    return key && g_port > 0 && g_port < 65536;
}

struct Socket {
    int fd = -1;
    Socket(int type) : fd(socket(AF_INET, type, 0)) {}
    ~Socket() { if (fd >= 0) close(fd); }
    Socket(const Socket&) = delete;
    // Waits until there is something to read (or room to write), in short steps so that the player can stop it. The sockets' own
    // time limits are not used: the emulator takes them for milliseconds.
    bool Ready(short what, int ms) const {
        for (int waited = 0; waited < ms; waited += 100) {
            Check();
            pollfd p{fd, what, 0};
            const int n = poll(&p, 1, 100);
            if (n > 0) return true;
            if (n < 0) return false;
        }
        return false;
    }
    void NoWaiting() const { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }
};
sockaddr_in Address(const std::string& ip) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u16>(g_port));
    a.sin_addr.s_addr = inet_addr(ip.c_str());
    return a;
}

// Asks the last known address and everybody on the network; the right PC answers with our key's signature. Its address may have
// changed since update.cfg was written.
bool FindPc() {
    Socket s(SOCK_DGRAM);
    if (s.fd < 0) throw Error{"No network connection.", "Socket error " + std::to_string(errno)};
    int yes = 1;
    setsockopt(s.fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
    const std::string nonce = Nonce(), ask = "PTUPD1 FIND " + nonce, want = Sign("here " + nonce + " " + std::to_string(g_port));
    bool other = false;
    for (int i = 0; i < 8; ++i) {
        Check();
        for (const std::string& to : {g_address, std::string("255.255.255.255")}) {
            if (to.empty()) continue;
            const sockaddr_in a = Address(to);
            sendto(s.fd, ask.data(), ask.size(), 0, reinterpret_cast<const sockaddr*>(&a), sizeof a);
        }
        char got[200], sign[80] = {};
        sockaddr_in from{};
        socklen_t len = sizeof from;
        int port = 0;
        if (!s.Ready(POLLIN, 500)) { svcSleepThread(50'000'000); continue; }
        const ssize_t n = recvfrom(s.fd, got, sizeof got - 1, 0, reinterpret_cast<sockaddr*>(&from), &len);
        if (n <= 0) { svcSleepThread(50'000'000); continue; }
        got[n] = 0;
        if (std::sscanf(got, "PTUPD1 HERE %d %79s", &port, sign) != 2) continue;
        other |= want != sign;
        if (want == sign) {
            g_address = inet_ntoa(from.sin_addr);
            std::printf("[update] PC found\n");
            return true;
        }
    }
    if (other) throw Error{"Your PC has another key.", "Copy update.cfg from the PC's folder pc_update to sd:/switch/primetrilogy again."};
    return false;
}

// One request. `take` gets the body piece by piece; the body must have the length the PC announced.
template <class Take> void Fetch(const std::string& path, const std::string& signedText, const std::string& nonce, Take take) {
    const Error lost{"The connection to the PC was lost.", "Nothing was changed. Try again."};
    Socket s(SOCK_STREAM);
    if (s.fd < 0) throw lost;
    s.NoWaiting();
    const sockaddr_in a = Address(g_address);
    bool there = connect(s.fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
    if (!there && (errno == EINPROGRESS || errno == EAGAIN)) {
        int wrong = 0;
        socklen_t len = sizeof wrong;
        there = s.Ready(POLLOUT, 8000) && getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &wrong, &len) == 0 && wrong == 0;
    }
    if (!there) throw Error{"The PC does not answer.", "Is the update window still open there, and allowed in the Windows firewall?"};
    const std::string ask = "GET " + path + "?" + nonce + " HTTP/1.0\r\nAuth: " + Sign(signedText) + "\r\n\r\n";
    for (size_t sent = 0; sent < ask.size();) {
        if (!s.Ready(POLLOUT, 10'000)) throw lost;
        const ssize_t n = send(s.fd, ask.data() + sent, ask.size() - sent, 0);
        if (n <= 0) throw lost;
        sent += n;
    }
    constexpr size_t kPiece = 256 << 10;
    const std::unique_ptr<char[]> piece(new char[kPiece]);
    std::string head;
    u64 left = 0;
    bool body = false;
    for (;;) {
        Check();
        const bool ready = s.Ready(POLLIN, 10'000);
        const ssize_t n = !ready ? -1 : recv(s.fd, piece.get(), body && left < kPiece ? size_t(left) : kPiece, 0);
        if (ready && n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (n <= 0) {
            std::printf("[update] %s: recv %d, error %d, %llu bytes missing, %zu of the answer's head\n", path.c_str(), int(n), errno, static_cast<unsigned long long>(left), head.size());
            throw lost;
        }
        const char* data = piece.get();
        size_t size = n;
        if (!body) {
            head.append(data, size);
            const size_t end = head.find("\r\n\r\n");
            if (end == std::string::npos) { if (head.size() > 8192) throw lost; continue; }
            if (head.find(" 403 ") < 20) throw Error{"The PC refused.", "update.cfg on the card belongs to another PC: copy it again."};
            const size_t at = head.find("Content-Length: ");
            if (head.find(" 200 ") > 20 || at > end) throw Error{"The PC could not send a file.", path};
            left = std::strtoull(head.c_str() + at + 16, nullptr, 10);
            body = true;
            data = head.data() + end + 4;
            size = head.size() - end - 4;
        }
        if (size > left) throw lost;
        if (size != 0) take(data, size);
        left -= size;
        if (left == 0) return;
    }
}

// Only names like the PC's own list has: nothing that could lead out of the folder.
bool GoodName(const std::string& p) {
    if (p.empty() || p.size() > 120 || p[0] == '/' || p.find("..") != std::string::npos) return false;
    for (const char c : p) if (!std::isalnum(static_cast<unsigned char>(c)) && std::strchr("_-./", c) == nullptr) return false;
    return p == UPDATE_PROGRAM || p == "READ_ME.txt" || p == "dsp_coef.bin" || p == "initial_dksh_cache.bin" || p.starts_with("shaders_") ||
           p.starts_with("programs/") || p.starts_with("languages/");
}

std::vector<File> List() {
    const std::string nonce = Nonce();
    std::string text;
    Fetch("/list", "list " + nonce, nonce, [&](const char* d, size_t n) { text.append(d, n); if (text.size() > 1 << 20) throw Error{"The PC's list is not right.", ""}; });
    const Error bad{"The PC's list is not right.", "Nothing was changed."};
    const size_t at = text.rfind("sign ");
    if (at == std::string::npos || text.size() < at + 69) throw bad;
    const std::string body = text.substr(0, at);
    if (text.substr(at + 5, 64) != Sign("body " + nonce + " " + body)) throw bad;
    std::vector<File> files;
    for (size_t i = 0, e; i < body.size() && (e = body.find('\n', i)) != std::string::npos; i = e + 1) {
        char hash[65] = {}, path[130] = {};
        unsigned long long size = 0;
        if (std::sscanf(body.substr(i, e - i).c_str(), "file %llu %64s %129s", &size, hash, path) != 3 || !GoodName(path)) throw bad;
        files.push_back({path, hash, size});
    }
    if (files.empty()) throw bad;
    return files;
}

std::string HashOf(const std::string& path, u64 before, u64 all, u64 most = ~0ull) { // most: only so many bytes
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) {
        std::printf("[update] cannot read %s, error %d: it counts as different\n", path.c_str(), errno);
        return "";
    }
    constexpr size_t kPiece = 1 << 20;
    const std::unique_ptr<u8[]> piece(new u8[kPiece]);
    std::setvbuf(f, nullptr, _IONBF, 0);
    Sha256Context c;
    sha256ContextCreate(&c);
    for (size_t n; (n = std::fread(piece.get(), 1, size_t(std::min<u64>(kPiece, most)), f)) != 0;) {
        most -= n;
        sha256ContextUpdate(&c, piece.get(), n);
        before += n;
        Show(PortUpdate::State::Comparing, "Comparing the files...", "", all != 0 ? float(double(before) / all) : 0.0f);
        if (g_stop) { std::fclose(f); throw Stopped{}; }
    }
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    u8 hash[32];
    sha256ContextGetHash(&c, hash);
    return bad ? "" : Hex(hash, sizeof hash);
}

void CompareOnline();
void Compare() {
    if (g_online) return CompareOnline();
    if (!FindPc()) throw Error{"Your PC was not found.", "Open \"Start update server\" there. Both must be on the same network, and the Windows firewall must allow it."};
    Show(PortUpdate::State::Comparing, "Comparing the files...", "", 0.0f);
    const std::vector<File> files = List();
    u64 all = 0, before = 0, load = 0;
    std::vector<bool> same(files.size());
    for (size_t i = 0; i < files.size(); ++i) { // another size: no need to read it
        struct stat st {};
        same[i] = stat((kFolder + files[i].path).c_str(), &st) == 0 && u64(st.st_size) == files[i].size;
        if (same[i]) all += files[i].size;
    }
    g_wanted.clear();
    std::string names;
    for (size_t i = 0; i < files.size(); ++i) {
        if (same[i]) {
            same[i] = HashOf(kFolder + files[i].path, before, all) == files[i].hash;
            before += files[i].size;
        }
        if (same[i]) continue;
        g_wanted.push_back(files[i]);
        load += files[i].size;
        if (names.size() < 90) names += (names.empty() ? "" : ", ") + files[i].path.substr(files[i].path.rfind('/') + 1);
        else if (!names.ends_with("...")) names += ", ...";
    }
    if (g_wanted.empty()) return Show(PortUpdate::State::UpToDate, "Everything is up to date.");
    const size_t n = g_wanted.size();
    Show(PortUpdate::State::Offer, std::to_string(n) + (n == 1 ? " new file, " : " new files, ") + Megabytes(load), names);
}

void MakeFolders(const std::string& path) {
    for (size_t i = std::strlen(kFolder); (i = path.find('/', i)) != std::string::npos; ++i) mkdir(path.substr(0, i).c_str(), 0777);
}

void NeedRoom(u64 all) {
    struct statvfs room {};
    const bool known = statvfs("sdmc:/", &room) == 0;
    const u64 left = u64(room.f_bavail) * room.f_frsize;
    std::printf("[update] room on the card: %s, %llu MB of %llu\n", known ? "known" : "not known", static_cast<unsigned long long>(left / 1000000),
                static_cast<unsigned long long>(u64(room.f_blocks) * room.f_frsize / 1000000));
    if (known && left < all + (20u << 20)) throw Error{"Not enough room on the SD card.", Megabytes(all + (20u << 20)) + " are needed. Nothing was changed."};
}

void Place() {
    Check();
    // All there and right: now they change places. If one does not go, all go back.
    size_t done = 0;
    for (; done < g_wanted.size(); ++done) {
        const std::string to = kFolder + g_wanted[done].path;
        std::remove((to + ".old").c_str());
        const bool had = std::rename(to.c_str(), (to + ".old").c_str()) == 0;
        if (std::rename((to + ".new").c_str(), to.c_str()) == 0) continue;
        std::printf("[update] %s does not change places, error %d\n", to.c_str(), errno);
        if (had) std::rename((to + ".old").c_str(), to.c_str());
        break;
    }
    fsdevCommitDevice("sdmc");
    if (done < g_wanted.size()) {
        for (size_t i = 0; i < done; ++i) {
            const std::string to = kFolder + g_wanted[i].path;
            struct stat st {};
            std::remove(to.c_str());
            if (stat((to + ".old").c_str(), &st) == 0) std::rename((to + ".old").c_str(), to.c_str());
        }
        fsdevCommitDevice("sdmc");
        throw Error{"A file could not be replaced: " + g_wanted[done].path, "The old files are back."};
    }
    for (const File& w : g_wanted) std::remove((kFolder + w.path + ".old").c_str());
    fsdevCommitDevice("sdmc");
    const size_t n = g_wanted.size();
    bool menu = false; // the menu program uses it itself; the games read their files when they start
    for (const File& w : g_wanted) menu |= w.path == UPDATE_PROGRAM || w.path == "initial_dksh_cache.bin" || w.path == "dsp_coef.bin" || w.path.starts_with("languages/fe/");
    Show(PortUpdate::State::Done, std::to_string(n) + (n == 1 ? " file updated." : " files updated."), menu ? "Close the Trilogy and start it again." : "The games use them from their next start on.");
}

void LoadOnline();
void Load() {
    if (g_online) return LoadOnline();
    u64 all = 0, got = 0;
    for (const File& f : g_wanted) all += f.size;
    Show(PortUpdate::State::Loading, "Loading...", "", 0.0f);
    NeedRoom(all);
    for (size_t i = 0; i < g_wanted.size(); ++i) {
        const File& w = g_wanted[i];
        const std::string to = kFolder + w.path + ".new", nonce = Nonce();
        MakeFolders(to);
        FILE* f = std::fopen(to.c_str(), "wb");
        const Error full{"The SD card cannot be written.", w.path + ". Nothing was changed."};
        if (f == nullptr) throw full;
        struct Close { FILE*& f; ~Close() { if (f) std::fclose(f); } } closer{f};
        std::setvbuf(f, nullptr, _IOFBF, 1 << 20);
        Sha256Context c;
        sha256ContextCreate(&c);
        u64 size = 0;
        Fetch("/get/" + w.path, "get " + nonce + " " + w.path, nonce, [&](const char* d, size_t n) {
            size += n;
            if (size > w.size) throw Error{"A file changed on the PC meanwhile.", "Nothing was changed. Try again."};
            sha256ContextUpdate(&c, d, n);
            if (std::fwrite(d, 1, n, f) != n) throw full;
            got += n;
            Show(PortUpdate::State::Loading, "Loading " + w.path.substr(w.path.rfind('/') + 1) + " (" + std::to_string(i + 1) + " of " + std::to_string(g_wanted.size()) + ")",
                 Megabytes(got) + " of " + Megabytes(all), float(double(got) / all));
        });
        const bool closed = std::fclose(f) == 0;
        f = nullptr;
        if (!closed) throw full;
        u8 hash[32];
        sha256ContextGetHash(&c, hash);
        if (size != w.size || Hex(hash, sizeof hash) != w.hash) throw Error{"A file arrived damaged: " + w.path, "Nothing was changed. Try again."};
    }
    Place();
}

// ---- the public updates ----
struct Url { bool tls; std::string host, path; int port; };
Url Split(const std::string& u) {
    Url r{u.starts_with("https://"), "", "/", 443};
    const size_t at = r.tls ? 8 : 7, slash = u.find('/', at);
    r.host = u.substr(at, slash - at);
    if (slash != std::string::npos) r.path = u.substr(slash);
    if (!r.tls) { const size_t colon = r.host.find(':'); r.port = std::atoi(r.host.c_str() + colon + 1); r.host.resize(colon); }
    return r;
}

// An encrypted connection by the system's own ssl service, which checks the server's name and certificate (both are its defaults).
struct Tls {
    SslContext context{};
    SslConnection connection{};
    bool service = false, haveContext = false, haveConnection = false;
    ~Tls() {
        if (haveConnection) sslConnectionClose(&connection);
        if (haveContext) sslContextClose(&context);
        if (service) sslExit();
    }
    void Open(int fd, const std::string& host) {
        const char* step = "service";
        Result rc = sslInitialize(1);
        service = R_SUCCEEDED(rc);
        if (service) { step = "context"; rc = sslCreateContext(&context, SslVersion_Auto); haveContext = R_SUCCEEDED(rc); }
        if (haveContext) { step = "connection"; rc = sslContextCreateConnection(&context, &connection); haveConnection = R_SUCCEEDED(rc); }
        if (haveConnection) { step = "option"; rc = sslConnectionSetOption(&connection, SslOptionType_DoNotCloseSocket, true); }
        if (haveConnection && R_SUCCEEDED(rc)) {
            step = "socket";
            if (socketSslConnectionSetSocketDescriptor(&connection, fd) == -1 && errno != ENOENT) rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        }
        if (haveConnection && R_SUCCEEDED(rc)) { step = "name"; rc = sslConnectionSetHostName(&connection, host.c_str(), host.size()); }
        if (haveConnection && R_SUCCEEDED(rc)) { step = "handshake"; rc = sslConnectionDoHandshake(&connection, nullptr, nullptr, nullptr, 0); }
        if (haveConnection && R_SUCCEEDED(rc)) { step = "mode"; rc = sslConnectionSetIoMode(&connection, SslIoMode_NonBlocking); }
        if (R_SUCCEEDED(rc)) return;
        std::printf("[update] secure connection to %s: %s failed, 0x%x\n", host.c_str(), step, rc);
        char code[16];
        std::snprintf(code, sizeof code, "%04u-%04u", 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
        throw Error{"No secure connection to GitHub.", std::string("Code ") + code + ". Are the console's date and time right?"};
    }
};

// One file of the public updates. False: there is none.
template <class Take> bool Web(const std::string& url, u64 most, Take take) {
    const Error lost{"The connection was lost.", "Nothing was changed. Try again."};
    const Url u = Split(url);
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (const int e = getaddrinfo(u.host.c_str(), std::to_string(u.port).c_str(), &hints, &found); e != 0 || found == nullptr) {
        std::printf("[update] %s: name not found, %d\n", u.host.c_str(), e);
        throw Error{"GitHub cannot be reached.", "Is the console connected to the internet? Some set-ups block names or the whole internet."};
    }
    sockaddr_storage to{};
    const socklen_t toSize = found->ai_addrlen;
    std::memcpy(&to, found->ai_addr, toSize);
    freeaddrinfo(found);
    Check();
    Socket s(SOCK_STREAM);
    if (s.fd < 0) throw lost;
    s.NoWaiting();
    bool there = connect(s.fd, reinterpret_cast<const sockaddr*>(&to), toSize) == 0;
    if (!there && (errno == EINPROGRESS || errno == EAGAIN)) {
        int wrong = 0;
        socklen_t len = sizeof wrong;
        there = s.Ready(POLLOUT, 10'000) && getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &wrong, &len) == 0 && wrong == 0;
    }
    if (!there) throw Error{"GitHub does not answer.", "Nothing was changed. Try again later."};
    Tls tls;
    if (u.tls) {
        fcntl(s.fd, F_SETFL, fcntl(s.fd, F_GETFL, 0) & ~O_NONBLOCK);
        tls.Open(s.fd, u.host);
    }
    constexpr Result kAgain = MAKERESULT(123, 204);
    // -1: nothing at the moment; 0: the end
    const auto read = [&](char* d, size_t n) -> ssize_t {
        if (!u.tls) { const ssize_t k = recv(s.fd, d, n, 0); return k >= 0 ? k : errno == EAGAIN || errno == EWOULDBLOCK ? -1 : 0; }
        u32 k = 0;
        const Result rc = sslConnectionRead(&tls.connection, d, u32(n), &k);
        if (R_FAILED(rc) && rc != kAgain) std::printf("[update] reading: 0x%x\n", rc);
        return R_SUCCEEDED(rc) ? ssize_t(k) : rc == kAgain ? -1 : 0;
    };
    const auto write = [&](const char* d, size_t n) -> ssize_t {
        if (!u.tls) { const ssize_t k = send(s.fd, d, n, 0); return k >= 0 ? k : errno == EAGAIN || errno == EWOULDBLOCK ? -1 : 0; }
        u32 k = 0;
        const Result rc = sslConnectionWrite(&tls.connection, d, u32(n), &k);
        return R_SUCCEEDED(rc) ? ssize_t(k) : rc == kAgain ? -1 : 0;
    };
    const std::string ask = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + "\r\nUser-Agent: updater\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n";
    int idle = 0; // steps of 20 ms
    for (size_t sent = 0; sent < ask.size();) {
        Check();
        const ssize_t n = write(ask.data() + sent, ask.size() - sent);
        if (n == 0 || (n < 0 && ++idle > 500)) throw lost;
        if (n < 0) svcSleepThread(20'000'000); else sent += n;
    }
    constexpr size_t kPiece = 64 << 10;
    const std::unique_ptr<char[]> piece(new char[kPiece]);
    std::string head;
    u64 left = 0;
    bool body = false;
    for (idle = 0;;) {
        Check();
        const ssize_t n = read(piece.get(), kPiece);
        if (n < 0) { if (++idle > 750) throw lost; svcSleepThread(20'000'000); continue; }
        if (n == 0) {
            std::printf("[update] %s: ended early, %llu bytes missing\n", u.path.c_str(), static_cast<unsigned long long>(left));
            throw lost;
        }
        idle = 0;
        const char* data = piece.get();
        size_t size = n;
        if (!body) {
            head.append(data, size);
            const size_t end = head.find("\r\n\r\n");
            if (end == std::string::npos) { if (head.size() > 16384) throw lost; continue; }
            std::string low = head.substr(0, end);
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            const int code = std::atoi(low.c_str() + std::min(low.size(), size_t(9)));
            if (code == 404) return false;
            const size_t at = low.find("\r\ncontent-length:");
            if (code != 200 || at == std::string::npos) {
                std::printf("[update] %s: answer %d\n", u.path.c_str(), code);
                throw Error{"GitHub could not send the update.", "Answer " + std::to_string(code) + ". Nothing was changed. Try again later."};
            }
            left = std::strtoull(low.c_str() + at + 17, nullptr, 10);
            if (left > most) throw Error{"The update is not right.", "Nothing was changed."};
            body = true;
            data = head.data() + end + 4;
            size = head.size() - end - 4;
        }
        if (size > left) throw lost;
        if (size != 0) take(data, size);
        left -= size;
        if (left == 0) return true;
    }
}

std::string HashOfBytes(const void* d, size_t n) { u8 h[32]; sha256CalculateHash(h, d, n); return Hex(h, sizeof h); }

// The program itself, without the icon and the title behind it: those are made on each player's PC and stay.
u64 BodySize(FILE* f) {
    u32 h[7];
    if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(h, 1, sizeof h, f) != sizeof h || h[4] != 0x304F524E /* NRO0 */) return 0;
    return h[6];
}

constexpr u64 kLargest = 256u << 20;
bool GoodHash(const std::string& h) { return h.size() == 64 && h.find_first_not_of("0123456789abcdef") == std::string::npos; }

// The list, latest.txt: see online_update/make_update.py.
void CompareOnline() {
    const Error bad{"The update is not right.", "Nothing was changed."};
    std::string text, version, about;
    if (!Web(g_base + "latest.txt", 1 << 20, [&](const char* d, size_t n) { text.append(d, n); })) return Show(PortUpdate::State::UpToDate, "There are no updates yet.");
    const size_t at = text.rfind("end ");
    if (!text.starts_with("PTONLINE 1\n") || at == std::string::npos || text.size() < at + 68 || text.substr(at + 4, 64) != HashOfBytes(text.data(), at)) {
        if (text.starts_with("PTONLINE ") && !text.starts_with("PTONLINE 1\n")) throw Error{"This update needs the newest kit.", "Build once more with the kit from GitHub."};
        throw bad;
    }
    struct Program { File to; std::vector<File> from; };
    std::vector<Program> programs;
    std::vector<File> files;
    for (size_t i = 0, e; i < at && (e = text.find('\n', i)) != std::string::npos; i = e + 1) {
        const std::string line = text.substr(i, e - i);
        char a[130] = {}, b[130] = {}, c[130] = {};
        unsigned long long size = 0;
        if (line.starts_with("version ")) version = line.substr(8, 30);
        else if (line.starts_with("about ")) about = line.substr(6, 180);
        else if (std::sscanf(line.c_str(), "program %129s %llu %129s", a, &size, b) == 3) {
            const std::string p = a;
            if (!GoodName(p) || (p != UPDATE_PROGRAM && !(p.starts_with("programs/") && p.ends_with(".nro"))) || !GoodHash(b) || size > kLargest || size % 4 != 0) throw bad;
            programs.push_back({{p, b, size}, {}});
        } else if (std::sscanf(line.c_str(), "from %129s %129s %llu %129s", a, b, &size, c) == 4) {
            if (programs.empty() || !GoodHash(a) || !GoodHash(c) || size > kLargest || std::string(b).find_first_not_of("0123456789abcdefp_.bin") != std::string::npos) throw bad;
            File f = programs.back().to;
            f.from = a; f.patch = b; f.patchHash = c; f.load = size;
            programs.back().from.push_back(f);
        } else if (std::sscanf(line.c_str(), "file %129s %llu %129s %129s", a, &size, b, c) == 4) {
            const std::string p = a;
            if (!GoodName(p) || p.ends_with(".nro") || p.starts_with("programs/") || p.starts_with("languages/") || !GoodHash(b) || size > kLargest ||
                std::string(c).find_first_not_of("0123456789abcdef_.bintx") != std::string::npos) throw bad;
            File f{p, b, size};
            f.patch = c; f.patchHash = b; f.load = size;
            files.push_back(f);
        }
    }
    if (programs.empty() && files.empty()) throw bad;
#if defined(PRIME_STANDALONE)
    if (version == PRIME_VERSION) return Show(PortUpdate::State::UpToDate, "Everything is up to date.", "Version " + version);
#endif
    Show(PortUpdate::State::Comparing, "Comparing the files...", "", 0.0f);
    u64 all = 0, before = 0, load = 0;
    std::vector<u64> body(programs.size());
    for (size_t i = 0; i < programs.size(); ++i) {
        if (FILE* f = std::fopen((kFolder + programs[i].to.path).c_str(), "rb")) { body[i] = BodySize(f); std::fclose(f); }
        all += body[i];
    }
    g_wanted.clear();
    for (size_t i = 0; i < programs.size(); ++i) {
        const Program& p = programs[i];
        const std::string have = body[i] != 0 ? HashOf(kFolder + p.to.path, before, all, body[i]) : "";
        before += body[i];
        if (have == p.to.hash) continue;
        const auto way = std::find_if(p.from.begin(), p.from.end(), [&](const File& f) { return f.from == have; });
        if (way == p.from.end()) {
            std::printf("[update] %s: %s is not known to the update\n", p.to.path.c_str(), have.c_str());
            g_wanted.clear();
            throw Error{"Your version cannot be updated online.", p.to.path + " is from an older or different build. Build once with the newest kit, then online updates work."};
        }
        g_wanted.push_back(*way);
        load += way->load;
    }
    for (const File& f : files) {
        struct stat st {};
        if (stat((kFolder + f.path).c_str(), &st) == 0 && u64(st.st_size) == f.size && HashOf(kFolder + f.path, 0, f.size) == f.hash) continue;
        g_wanted.push_back(f);
        load += f.load;
    }
    if (g_wanted.empty()) return Show(PortUpdate::State::UpToDate, "Everything is up to date.", "Version " + version);
    { std::lock_guard lock(g_mutex); g_newVersion = version; }
    g_newSize = u32(std::min<u64>(load, 0xFFFFFFFFu));
    Show(PortUpdate::State::Offer, "Version " + version + " is there: " + Megabytes(load), about);
}

// Reads one packed stream of a patch: its packed bytes lie in memory.
struct Unpack {
    z_stream z{};
    bool open = false;
    Unpack(const u8* d, size_t n) { z.next_in = const_cast<u8*>(d); z.avail_in = uInt(n); open = inflateInit(&z) == Z_OK; }
    ~Unpack() { if (open) inflateEnd(&z); }
    Unpack(const Unpack&) = delete;
    void Read(void* to, size_t n) {
        z.next_out = static_cast<u8*>(to);
        z.avail_out = uInt(n);
        while (z.avail_out != 0) {
            const uInt was = z.avail_out;
            const int e = open ? inflate(&z, Z_NO_FLUSH) : Z_STREAM_ERROR;
            if (e != Z_OK && !(e == Z_STREAM_END && z.avail_out == 0) && !(e == Z_BUF_ERROR && z.avail_out != was)) throw Error{"The update is not right.", "Nothing was changed."};
        }
    }
};

// Makes the new program out of the old one and the patch, next to the old one. What mkdelta.cpp wrote, each stream packed.
void Make(const File& w, const std::vector<u8>& patch, const std::string& title, float part, float share) {
    const Error bad{"The update is not right.", "Nothing was changed."}, full{"The SD card cannot be written.", w.path + ". Nothing was changed."};
    u32 packed[4];
    if (patch.size() < 16) throw bad;
    std::memcpy(packed, patch.data(), 16);
    if (packed[0] != 0x31445450 /* PTD1 */ || u64(16) + packed[1] + packed[2] + packed[3] != patch.size()) throw bad;
    FILE* in = std::fopen((kFolder + w.path).c_str(), "rb");
    if (in == nullptr) throw bad;
    struct Close { FILE*& f; ~Close() { if (f) std::fclose(f); } } closeIn{in};
    std::setvbuf(in, nullptr, _IONBF, 0);
    const u64 oldSize = BodySize(in);
    if (oldSize == 0 || oldSize > kLargest || std::fseek(in, 0, SEEK_SET) != 0) throw bad;
    std::vector<u8> old(oldSize);
    for (size_t i = 0; i < old.size();) {
        Check();
        const size_t n = std::fread(old.data() + i, 1, std::min<size_t>(4 << 20, old.size() - i), in);
        if (n == 0) throw Error{"The SD card cannot be read.", w.path + ". Nothing was changed."};
        i += n;
    }
    if (HashOfBytes(old.data(), old.size()) != w.from) throw Error{"A file changed meanwhile.", w.path + ". Nothing was changed. Try again."};
    FILE* out = std::fopen((kFolder + w.path + ".new").c_str(), "wb");
    if (out == nullptr) throw full;
    Close closeOut{out};
    std::setvbuf(out, nullptr, _IONBF, 0);
    Unpack ops(patch.data() + 16, packed[1]), differences(patch.data() + 16 + packed[1], packed[2]), fresh(patch.data() + 16 + packed[1] + packed[2], packed[3]);
    Sha256Context c;
    sha256ContextCreate(&c);
    constexpr size_t kWords = 256 << 10;
    std::vector<u32> words(kWords);
    u64 made = 0;
    s64 at = 0;
    while (made < w.size) {
        struct { u32 copy, add; s32 move; } op;
        ops.Read(&op, sizeof op);
        if (op.copy == 0 && op.add == 0 && op.move == 0) throw bad;
        for (const bool copy : {true, false}) {
            for (u32 left = copy ? op.copy : op.add; left != 0;) {
                Check();
                const size_t n = std::min<size_t>(left, kWords);
                if (n * 4 > w.size - made) throw bad;
                (copy ? differences : fresh).Read(words.data(), n * 4);
                if (copy) {
                    if (at < 0 || u64(at) + n * 4 > old.size()) throw bad;
                    for (size_t i = 0; i < n; ++i) { u32 v; std::memcpy(&v, old.data() + at + i * 4, 4); words[i] += v; }
                    at += n * 4;
                }
                sha256ContextUpdate(&c, words.data(), n * 4);
                if (std::fwrite(words.data(), 4, n, out) != n) throw full;
                made += n * 4;
                left -= u32(n);
                Show(PortUpdate::State::Loading, title, "", part + share * float(double(made) / w.size));
            }
        }
        at += op.move;
    }
    u8 hash[32];
    sha256ContextGetHash(&c, hash);
    if (Hex(hash, sizeof hash) != w.hash) throw Error{"A new program did not come out right: " + w.path, "Nothing was changed."};
    // the player's own icon and title go behind it again
    if (std::fseek(in, long(oldSize), SEEK_SET) != 0) throw bad;
    for (size_t n; (n = std::fread(old.data(), 1, std::min<size_t>(old.size(), 1 << 20), in)) != 0;) if (std::fwrite(old.data(), 1, n, out) != n) throw full;
    const bool wrong = std::ferror(in) != 0, closed = std::fclose(out) == 0;
    out = nullptr;
    if (wrong || !closed) throw full;
}

void LoadOnline() {
    u64 all = 0;
    for (const File& w : g_wanted) all += w.size + (64 << 10);
    NeedRoom(all);
    for (size_t i = 0; i < g_wanted.size(); ++i) {
        const File& w = g_wanted[i];
        const std::string name = w.path.substr(w.path.rfind('/') + 1) + " (" + std::to_string(i + 1) + " of " + std::to_string(g_wanted.size()) + ")";
        const float share = 1.0f / g_wanted.size(), part = i * share;
        std::vector<u8> got;
        got.reserve(w.load);
        const bool there = Web(g_base + w.patch, w.load, [&](const char* d, size_t n) {
            got.insert(got.end(), d, d + n);
            Show(PortUpdate::State::Loading, "Loading " + name, Megabytes(got.size()) + " of " + Megabytes(w.load), part + share * 0.5f * float(double(got.size()) / w.load));
        });
        if (!there) throw Error{"A part of the update is missing.", "It may have just been published: try again in a few minutes. Nothing was changed."};
        if (got.size() != w.load || HashOfBytes(got.data(), got.size()) != w.patchHash) throw Error{"A file arrived damaged: " + w.path, "Nothing was changed. Try again."};
        MakeFolders(w.path.empty() ? "" : kFolder + w.path);
        if (!w.from.empty()) { Make(w, got, "Updating " + name, part + share * 0.5f, share * 0.5f); continue; }
        const Error full{"The SD card cannot be written.", w.path + ". Nothing was changed."};
        FILE* f = std::fopen((kFolder + w.path + ".new").c_str(), "wb");
        if (f == nullptr) throw full;
        const bool written = std::fwrite(got.data(), 1, got.size(), f) == got.size(), closed = std::fclose(f) == 0;
        if (!written || !closed) throw full;
    }
    Place();
}

void RemoveLeft() { for (const File& w : g_wanted) std::remove((kFolder + w.path + ".new").c_str()); }

void Run(void (*what)()) {
    if (g_busy.exchange(true)) return;
    g_stop = false;
    std::thread([what] {
        Result rc = socketInitializeDefault(); // given back below: the hand-over to a game needs all memory returned
        const bool open = R_SUCCEEDED(rc);
        try {
            if (!open) throw Error{"No network connection.", "Is flight mode on?"};
            what();
        } catch (const Stopped&) {
            std::printf("[update] stopped by the player\n");
            RemoveLeft();
        } catch (const Error& e) {
            RemoveLeft();
            Show(PortUpdate::State::Failed, e.text, e.detail);
        } catch (const std::exception& e) {
            RemoveLeft();
            Show(PortUpdate::State::Failed, "Something went wrong.", e.what());
        }
        if (open) socketExit();
        g_busy = false;
    }).detach();
}
}

namespace PortUpdate {
bool Exists() { return true; }
bool Busy() { return g_busy; }
void Begin() {
    if (g_busy) return;
#if defined(PRIME_STANDALONE)
    ReadSettings();
    const bool pc = false;
#else
    const bool pc = ReadSettings();
#endif
    g_online = !pc || !g_base.empty();
    if (g_base.empty()) g_base = kOnline;
    if (g_online) Show(State::Searching, "Looking for updates...", "");
    else Show(State::Searching, "Looking for your PC...", "The update window must be open there, on the same network.");
    Run(Compare);
}
void Accept() { if (!g_busy && Get().state == State::Offer) { Show(State::Loading, "Loading...", "", 0.0f); Run(Load); } }
void Stop() { g_stop = true; }
Shown Get() { std::lock_guard lock(g_mutex); return g_shown; }
std::string NewVersion() { std::lock_guard lock(g_mutex); return g_newVersion; }
float NewMegabytes() { return g_newSize / 1e6f; }
bool Connected() {
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) return false;
    NifmInternetConnectionType type{};
    u32 strength = 0;
    NifmInternetConnectionStatus status{};
    const Result rc = nifmGetInternetConnectionStatus(&type, &strength, &status);
    nifmExit();
    return R_SUCCEEDED(rc) && status == NifmInternetConnectionStatus_Connected;
}
}

// If the console went off in the instant between the two renames, a program is only there as .old: put it back.
void UpdateSwitch::Recover() {
    for (const char* name : {"mp1.nro", "mp2.nro", "mp3.nro", "mp1native.nro", "mp2native.nro"}) {
        const std::string to = std::string(kFolder) + "programs/" + name;
        struct stat st {};
        if (stat(to.c_str(), &st) == 0 || stat((to + ".old").c_str(), &st) != 0) continue;
        std::printf("[update] %s was left half changed: %s\n", name, std::rename((to + ".old").c_str(), to.c_str()) == 0 ? "the old one is back" : "cannot put it back");
    }
}
