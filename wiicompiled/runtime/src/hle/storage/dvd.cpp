#include "hle_stubs.h"
#include "game_build.h"
#include "isa/big_endian.h"
#include "hle/dvd_contract.h"
#include "hle/runtime_parse_helpers.h"
#include "guest_interrupt_context.h"
#include "memory.h"
#if defined(RECOMP_GAME_PRIME3)
#include "port_menu.h"
#endif

// Defined in hle/gx/gx_objects.cpp. DVD reads are DMA-class writes to guest
// RAM: the game brackets them with DCInvalidateRange (not a flush), so the GX
// layer's caches must be notified explicitly that these bytes changed.
extern "C" void GxNotifyGuestRamDmaWrite(uint32_t addr, uint32_t size);
#include "hle/storage/riivolution.h"
#include "ppc_runtime.h"
#include "recomp_mod_loader.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <vector>
#include <string>
#include <map>
#include <unordered_set>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <memory>
#include <thread>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

// ============================================================================
// Configuration
// ============================================================================

// The extracted ISO "DATA" folder. We map its "files" subfolder to the DVD
// root "/" and its "sys" subfolder to "/sys/". The root is user-owned input:
// it is never embedded into or copied by the public runtime.
static fs::path g_dvdRoot;
static std::once_flag g_dvdRootOnce;

static uint32_t CurrentDiscGameCode() {
    return RuntimeHle::CurrentGameCode(::GuestRegion::CurrentFacts().gameCode);
}

// ============================================================================
// DVD Constants & Structures
// ============================================================================

#define DVD_STATE_FATAL_ERROR  -1
#define DVD_STATE_END           0
#define DVD_STATE_BUSY          1
#define DVD_STATE_WAITING       2
#define DVD_STATE_COVER_CLOSED  3
#define DVD_STATE_NO_DISK       4
#define DVD_STATE_COVER_OPEN    5

// Offsets in DVD Command Block (OS standard)
#define DVD_CB_OFFSET_STATE       0x0C
#define DVD_CB_OFFSET_TRANSFERRED 0x20
#define DVD_CB_OFFSET_COMMAND     0x08
#define DVD_CB_OFFSET_DISC_OFFSET 0x10
#define DVD_CB_OFFSET_LENGTH      0x14
#define DVD_CB_OFFSET_ADDR        0x18
#define DVD_COMMAND_READ          1
#define DVD_FILEINFO_OFFSET_ADDR  0x30
#define DVD_FILEINFO_OFFSET_LEN   0x34

struct DVDFileEntry {
    fs::path hostPath;
    std::string dvdPath;  // Virtual Wii path (e.g., "/Race/Course.szs")
    uint32_t size;
    uint32_t discOffsetWords = 0;
    bool isDirectory = false;
};

struct FstFileEntry {
    uint32_t start;
    uint32_t end;
    uint32_t size;
    std::string dvdPath;
    fs::path hostPath;
};

// Global State
static std::vector<DVDFileEntry> g_fileEntries;
static std::map<std::string, int32_t> g_pathToEntry;
// Maps each published file's disc range back to its runtime entry.
struct PublishedExtent {
    uint64_t startBytes = 0;
    uint64_t endBytes = 0;
    int32_t entryIndex = -1;
};
static std::vector<PublishedExtent> g_publishedExtents;
static bool g_dvdInitialized = false;
static std::vector<FstFileEntry> g_fstFiles;
static bool g_fstLoaded = false;
static std::unordered_set<std::string> g_loggedReadErrors;
static constexpr int32_t kDvdFatalError = -3;

extern "C" void DVDInit_8015EA1C();

// This MEM2 region is reserved at startup for the published FST.
extern "C" uint32_t g_dvdFstReservedBase;
extern "C" uint32_t g_dvdFstReservedSize;

// Copy into guest RAM plus the DMA notification the GX caches need. A fully writable 1 MiB page
// takes its bytes in one memcpy, since Write8 is a plain store there; any other page keeps Write8.
static void CopyToGuestAsDma(uint32_t dest, const uint8_t* data, size_t size) {
    size_t done = 0;
    while (done < size) {
        const uint32_t address = dest + static_cast<uint32_t>(done);
        const size_t pageLeft = MemoryInline::kPageSize - (address & MemoryInline::kPageMask);
        const size_t chunk = std::min(size - done, pageLeft);
        if (const uintptr_t bias = MemoryInline::g_fullWritablePageBias[address >> MemoryInline::kPageShift];
            bias != 0) {
            std::memcpy(reinterpret_cast<uint8_t*>((bias - 1u) + address), data + done, chunk);
        } else {
            for (size_t i = 0; i < chunk; ++i) {
                Memory::Write8(address + static_cast<uint32_t>(i), data[done + i]);
            }
        }
        done += chunk;
    }
    GxNotifyGuestRamDmaWrite(dest, static_cast<uint32_t>(size));
}

// Host path strings only ever leave this module as UTF-8 display text.
static std::string HostPathText(const fs::path& path) {
    return RuntimeConfigFile::PathToUtf8(path);
}

static bool IsDvdDataRoot(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec) && !ec &&
           fs::is_directory(path / "files", ec) && !ec &&
           fs::is_regular_file(path / "sys" / "fst.bin", ec) && !ec;
}

// Single fatal idiom for this module: crash artifacts under `reason`, the same
// text in the popup, a non-zero exit code, and no second generic report from
// the atexit handler.
[[noreturn]] static void FailDvd(const char* reason, const char* category,
                                 const std::string& details) {
    RuntimeCrash::WriteCrashArtifacts(reason, details);
    SetRuntimeExitCode(EXIT_FAILURE);
    ShowRuntimeFatalPopup(category, details);
    MarkFatalErrorReported();
    std::exit(EXIT_FAILURE);
}

[[noreturn]] static void FailDvdRoot(const char* source, const fs::path& path = {}) {
    RT_LOGF(RT_TAG_DVD, "ERROR: %s", source);
    if (!path.empty()) {
        std::fprintf(stderr, ": %s", HostPathText(path).c_str());
    }
    std::fprintf(stderr,
                 "\n[dvd] Set [paths] dvd_root in Config.toml "
                 "to your extracted " RECOMP_GAME_TITLE " DATA directory.\n");
    std::string details = source ? source : "The configured DVD root could not be opened.";
    if (!path.empty()) {
        details += "\n\nPath: ";
        details += HostPathText(path);
    }
    details += "\n\nSet [paths] dvd_root in Config.toml to the extracted "
               RECOMP_GAME_TITLE " DATA directory.";
    FailDvd("dvd_root", "DVD data is unavailable", details);
}

static const fs::path& GetDvdRoot() {
    std::call_once(g_dvdRootOnce, []() {
        const fs::path path = RuntimeConfigFile::ResolvedDvdRoot();
        if (path.empty()) {
            FailDvdRoot("No DVD root is configured");
        }
        if (!IsDvdDataRoot(path)) {
            FailDvdRoot("Configured DVD root is not an extracted DATA directory", path);
        }
        std::error_code ec;
        const auto bootBin = path / "sys" / "boot.bin";
        if (fs::is_regular_file(bootBin, ec)) {
            std::ifstream file(bootBin, std::ios::binary);
            char id[7] = {};
            if (!file.read(id, 6)) {
                FailDvdRoot("Configured DVD root has an unreadable or truncated sys/boot.bin", bootBin);
            }
#if !RECOMP_GAME_IS_MKW
            // Another game's build serves only its own disc: Mario Kart data (or any other title) under a
            // Prime 3 executable would fail much later, in game code, with no hint why.
            if (std::memcmp(id, ::GuestRegion::CurrentFacts().gameId, 3) != 0) {
                FailDvd("dvd_game_mismatch", "Wrong game data",
                        std::string("Configured DVD root has disc ID '") + id + "', but this build is " +
                        RECOMP_GAME_TITLE + " (" + ::GuestRegion::CurrentFacts().gameId +
                        ").\nSet [paths] dvd_root in Config.toml to the extracted DATA directory of that game.");
            }
#endif
            if (std::memcmp(id, ::GuestRegion::CurrentFacts().gameId, 3) == 0 &&
                id[3] != ::GuestRegion::CurrentFacts().letter) {
                FailDvd("dvd_region_mismatch", "DVD region mismatch",
                        std::string("Configured DVD root has disc ID '") + id +
                        "', but this build was compiled for region " + ::GuestRegion::CurrentFacts().gameId +
                        ".\nThe extracted game assets must match the region of the compiled executable.");
            }
        }
        g_dvdRoot = path;
    });

    return g_dvdRoot;
}

static std::string NormalizePath(const std::string& path);
static fs::path ResolveDvdMappedHostPath(const std::string& dvdPath, const fs::path& fallbackHostPath);

// The SDK's DVDReadAbsAsyncPrio fills the command block (command, disc offset in words, length, buffer
// address, nothing transferred yet) before it queues a read. Callbacks read those fields back: Prime 3's
// read callback (0x803E7C8C) passes cb.addr and cb.length to DCInvalidateRange, which here is what tells
// GX that the buffer changed. Without them it saw leftover bytes and the new textures never showed.
static void FillDvdReadCommandBlock(uint32_t cmdBlockPtr, uint32_t bufferPtr, uint32_t length, uint32_t discOffsetWords) {
    try {
        Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_COMMAND, DVD_COMMAND_READ);
        Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_DISC_OFFSET, discOffsetWords);
        Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_LENGTH, length);
        Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_ADDR, bufferPtr);
        Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_TRANSFERRED, 0);
    } catch (const Memory::AccessViolation&) {
    }
}

static void InvokeDvdCallback(uint32_t callbackPtr, int32_t result, uint32_t fileInfoPtr) {
    if (callbackPtr == 0) {
        return;
    }
    if (!TranslatedFunctionRegistry::FindByAddressPtr(callbackPtr)) {
        return;
    }
    auto& cpu = GetPersistentCpuContext();
    cpu.gpr[3] = static_cast<uint32_t>(result);
    cpu.gpr[4] = fileInfoPtr;
    InvokeIndirectCpu(callbackPtr, &cpu);
}

// A read's completion is an interrupt: started with interrupts off, its callback must not run before they are back on.
// Metroid Prime 1's music streamer (0x8035CDAC) marks its slot "reading" after the read call and before restoring
// interrupts; called back inside the read, the "done" mark was overwritten and the music never started.
struct DeferredDvdCallback {
    uint32_t callback;
    int32_t result;
    uint32_t fileInfo;
};
static std::vector<DeferredDvdCallback> g_deferredDvdCallbacks; // game thread only
bool g_dvdCallbacksDeferred = false;

extern "C" void OS_HLE_BeginDeferredGuestCallbacks();
extern "C" void OS_HLE_EndDeferredGuestCallbacks();

// Called when interrupts are switched back on, and from the audio poll for a thread that went to sleep with them off.
void DVD_HLE_DeliverDeferredCallbacks() {
    static bool active = false;
    if (active || g_deferredDvdCallbacks.empty() || !OS_HLE_InterruptsEnabled()) {
        return;
    }
    active = true;
    {
        GuestInterruptCallbackContext interrupt;
        OS_HLE_BeginDeferredGuestCallbacks();
        try {
            while (!g_deferredDvdCallbacks.empty()) {
                const DeferredDvdCallback next = g_deferredDvdCallbacks.front();
                g_deferredDvdCallbacks.erase(g_deferredDvdCallbacks.begin());
                OS__RestoreInterrupts_801a65d4(0);
                interrupt.get()->gpr[3] = static_cast<uint32_t>(next.result);
                interrupt.get()->gpr[4] = next.fileInfo;
                InvokeIndirectCpu(next.callback, interrupt.get());
            }
        } catch (...) {
            OS_HLE_EndDeferredGuestCallbacks();
            active = false;
            throw;
        }
        OS_HLE_EndDeferredGuestCallbacks();
        g_dvdCallbacksDeferred = false;
    }
    active = false;
}

static void CompleteDvdRead(uint32_t callbackPtr, int32_t result, uint32_t fileInfoPtr) {
    if (callbackPtr != 0 && !OS_HLE_InterruptsEnabled() &&
        TranslatedFunctionRegistry::FindByAddressPtr(callbackPtr)) {
        g_deferredDvdCallbacks.push_back({callbackPtr, result, fileInfoPtr});
        g_dvdCallbacksDeferred = true;
        return;
    }
    InvokeDvdCallback(callbackPtr, result, fileInfoPtr);
}

// Same shape as InvokeDvdCallback minus the command block: the DVDLow callbacks
// take only a result, so r4 is deliberately left untouched here.
static void InvokeDvdLowCallback(uint32_t callbackPtr, int32_t result) {
    if (callbackPtr == 0) {
        return;
    }
    if (!TranslatedFunctionRegistry::FindByAddressPtr(callbackPtr)) {
        return;
    }
    auto& cpu = GetPersistentCpuContext();
    cpu.gpr[3] = static_cast<uint32_t>(result);
    InvokeIndirectCpu(callbackPtr, &cpu);
}

static void ReportDvdReadError(const std::string& hostPath,
                               int64_t offset,
                               uint32_t length,
                               const char* reason) {
    const std::string key = hostPath + "\n" + std::to_string(offset);
    if (!g_loggedReadErrors.insert(key).second) {
        return;
    }

    RT_LOGF(RT_TAG_DVD,
                 "ERROR: DVD read failed: host=\"%s\" offset=%lld (0x%llx) "
                 "length=%u: %s\n",
                 hostPath.c_str(),
                 static_cast<long long>(offset),
                 static_cast<unsigned long long>(offset),
                 length,
                 reason ? reason : "unknown read error");
}

static int32_t DvdReadFatal(uint32_t fileInfoPtr,
                            const std::string& hostPath,
                            int64_t offset,
                            uint32_t length,
                            const char* reason) {
    ReportDvdReadError(hostPath, offset, length, reason);
    try {
        // Who asked: the file info's words and the guest's return addresses.
        std::ostringstream who;
        who << std::hex << "[dvd] file info " << fileInfoPtr << ":";
        for (uint32_t i = 0; i < 0x40; i += 4) who << ' ' << Memory::Read32(fileInfoPtr + i);
        who << "\n[dvd] called from:";
        uint32_t sp = GetPersistentCpuContext().gpr[1];
        for (int i = 0; i < 12 && Memory::Contains(sp, 8); ++i) { who << ' ' << Memory::Read32(sp + 4); sp = Memory::Read32(sp); }
        const uint32_t object = GetPersistentCpuContext().gpr[31]; // Prime 2: the game's CDvdFile
        who << "\n[dvd] r31 " << object << ":";
        for (uint32_t i = 0; i < 0x28 && Memory::Contains(object, 0x28); i += 4) {
            const uint32_t v = Memory::Read32(object + i);
            who << ' ' << v;
            if (v >= 0x80000000u && Memory::Contains(v, 48)) {
                who << "=\"";
                for (uint32_t k = 0; k < 47; ++k) { const char c = static_cast<char>(Memory::Read8(v + k)); if (c < 32 || c > 126) break; who << c; }
                who << '"';
            }
        }
        std::cerr << who.str() << std::endl;
        Memory::Write32(fileInfoPtr + DVD_CB_OFFSET_STATE,
                        static_cast<uint32_t>(DVD_STATE_FATAL_ERROR));
        Memory::Write32(fileInfoPtr + DVD_CB_OFFSET_TRANSFERRED, 0);
    } catch (const Memory::AccessViolation&) {
    }
    return kDvdFatalError;
}

#if defined(__SWITCH__)
// runtime/src/switch/disc_read_switch.cpp: says on the screen that files on the card are not whole
void prime_switch_short_files(const std::vector<std::string>& lines);
#endif

// A file that was not copied whole ends in a level that never loads (2026-12-26: MP3/Metroid1.pak, 1 MB of 744).
static void CheckDiscFile(const std::string& dvdPath, uint32_t fileSize, std::vector<std::string>& shortFiles) {
    const auto it = g_pathToEntry.find(NormalizePath(dvdPath));
    const bool found = it != g_pathToEntry.end() && it->second >= 0 && it->second < static_cast<int32_t>(g_fileEntries.size());
    const uint32_t have = found ? g_fileEntries[it->second].size : 0;
    if (found && have >= fileSize) return;
    shortFiles.push_back(dvdPath.substr(1) + ": " + (found ? std::to_string(have) : std::string("missing")) + " / " +
                         std::to_string(fileSize) + " bytes");
}

static void LoadFstIndex() {
    if (g_fstLoaded) {
        return;
    }
    g_fstLoaded = true;

    const fs::path fstPath = GetDvdRoot() / "sys" / "fst.bin";
    std::ifstream fstFile(fstPath, std::ios::binary);
    if (!fstFile.is_open()) {
        return;
    }

    fstFile.seekg(0, std::ios::end);
    const std::streamsize size = fstFile.tellg();
    fstFile.seekg(0, std::ios::beg);
    if (size < 12) {
        return;
    }

    std::vector<uint8_t> data(static_cast<size_t>(size));
    fstFile.read(reinterpret_cast<char*>(data.data()), size);
    if (!fstFile) {
        return;
    }

    const uint32_t entryCount = BigEndian::Read32(&data[8]);
    if (entryCount == 0 || entryCount > 0x10000) {
        return;
    }

    const size_t entriesSize = static_cast<size_t>(entryCount) * 12;
    if (entriesSize >= data.size()) {
        return;
    }

    const size_t stringBase = entriesSize;

    struct DirFrame {
        uint32_t endIndex;
        std::string path;
    };

    std::vector<DirFrame> stack;
    stack.push_back({entryCount, std::string()});

    g_fstFiles.clear();
    g_fstFiles.reserve(entryCount / 2);
    std::vector<std::string> shortFiles;

    for (uint32_t i = 1; i < entryCount; ++i) {
        while (!stack.empty() && i >= stack.back().endIndex) {
            stack.pop_back();
        }
        if (stack.empty()) {
            break;
        }

        const size_t entryOff = static_cast<size_t>(i) * 12;
        const uint32_t nameWord = BigEndian::Read32(&data[entryOff]);
        const uint8_t type = static_cast<uint8_t>(nameWord >> 24);
        const uint32_t nameOffset = nameWord & 0x00FFFFFFu;
        if (stringBase + nameOffset >= data.size()) {
            break;
        }

        const char* namePtr = reinterpret_cast<const char*>(&data[stringBase + nameOffset]);
        std::string name(namePtr);

        if (type != 0) {
            const uint32_t nextIndex = BigEndian::Read32(&data[entryOff + 8]);
            std::string dirPath = stack.back().path;
            if (!dirPath.empty()) {
                dirPath += "/";
            }
            dirPath += name;
            stack.push_back({nextIndex, dirPath});
            continue;
        }

        const uint32_t fileOffset = BigEndian::Read32(&data[entryOff + 4]);
        const uint32_t fileSize = BigEndian::Read32(&data[entryOff + 8]);

        std::string relPath = stack.back().path;
        if (!relPath.empty()) {
            relPath += "/";
        }
        relPath += name;
        CheckDiscFile("/" + relPath, fileSize, shortFiles);

        const uint64_t startBytes64 = static_cast<uint64_t>(fileOffset) * 4ull;
        if (startBytes64 > 0xFFFFFFFFu) {
            continue;
        }
        const uint32_t startBytes = static_cast<uint32_t>(startBytes64);
        const uint32_t endBytes = startBytes + fileSize;

        FstFileEntry entry;
        entry.start = startBytes;
        entry.end = endBytes;
        entry.size = fileSize;
        entry.dvdPath = "/" + relPath;
        const fs::path baseHostPath = GetDvdRoot() / "files" / fs::path(relPath);
        entry.hostPath = ResolveDvdMappedHostPath(entry.dvdPath, baseHostPath);
        g_fstFiles.push_back(std::move(entry));
    }

    std::sort(g_fstFiles.begin(), g_fstFiles.end(),
              [](const FstFileEntry& a, const FstFileEntry& b) { return a.start < b.start; });

    for (const std::string& line : shortFiles) RT_LOG(RT_TAG_DVD) << "NOT WHOLE: " << line << std::endl;
    if (shortFiles.empty()) RT_LOG(RT_TAG_DVD) << "every file has its full size" << std::endl;
#if defined(__SWITCH__)
    else prime_switch_short_files(shortFiles);
#endif
}

static const PublishedExtent* FindPublishedExtentForByteOffset(uint64_t offset) {
    if (g_publishedExtents.empty()) {
        return nullptr;
    }

    auto it = std::upper_bound(
        g_publishedExtents.begin(), g_publishedExtents.end(), offset,
        [](uint64_t value, const PublishedExtent& extent) { return value < extent.startBytes; });
    if (it == g_publishedExtents.begin()) {
        return nullptr;
    }
    --it;
    if (offset >= it->startBytes && offset < it->endBytes) {
        return &(*it);
    }
    return nullptr;
}

struct AbsReadResult {
    const DVDFileEntry* entry = nullptr;
    uint32_t fileOffset = 0;
    uint32_t readLength = 0;
};

static bool ResolveAbsRead(uint32_t offset, uint32_t length, AbsReadResult& out) {
    // The extent table is available after DVDInit publishes the FST.
    DVDInit_8015EA1C();
    const PublishedExtent* extent = FindPublishedExtentForByteOffset(offset);
    uint64_t effectiveOffset = offset;

    if (!extent) {
        // Accept both byte offsets and the FST's four-byte word offsets.
        const uint64_t scaledOffset = static_cast<uint64_t>(offset) * 4ull;
        extent = FindPublishedExtentForByteOffset(scaledOffset);
        if (extent) {
            effectiveOffset = scaledOffset;
        }
    }

    if (!extent) {
        return false;
    }

    const DVDFileEntry& entry = g_fileEntries[extent->entryIndex];
    const uint32_t fileOffset = static_cast<uint32_t>(effectiveOffset - extent->startBytes);
    uint32_t readLength = length;
    if (readLength == 0 || fileOffset + readLength > entry.size) {
        readLength = entry.size - fileOffset;
    }

    out.entry = &entry;
    out.fileOffset = fileOffset;
    out.readLength = readLength;
    return true;
}

// Helper: Normalize paths (Windows backslash -> forward slash, lowercase for lookup)
static std::string NormalizePath(const std::string& path) {
    return DvdFstContract::NormalizeLookupPath(path);
}

static void RegisterFileEntry(std::string dvdPath, const fs::path& hostPath, uint32_t size) {
    dvdPath = DvdFstContract::CanonicalizePath(dvdPath);

    DVDFileEntry fileEntry;
    fileEntry.hostPath = hostPath;
    fileEntry.dvdPath = dvdPath;
    fileEntry.size = size;

    const int32_t entryNum = static_cast<int32_t>(g_fileEntries.size());
    g_fileEntries.push_back(std::move(fileEntry));
    g_pathToEntry[NormalizePath(dvdPath)] = entryNum;
}

// True when a disc path already has an entry (vanilla disc or an earlier
// overlay registration). Uses the same canonicalization as RegisterFileEntry.
static bool DvdEntryExists(const std::string& dvdPath) {
    return g_pathToEntry.find(NormalizePath(DvdFstContract::CanonicalizePath(dvdPath))) !=
           g_pathToEntry.end();
}

// Walk `root` and hand every entry to `visit`. Uses the error_code iterator forms so an
// unreadable entry doesn't abort the rest of the overlay. `announceErrors` keeps the
// disc-index scan noisy and the by-name mapping quiet, matching each caller's old behavior.
template <typename Visit>
static void WalkDirectory(const fs::path& root, bool recursive, bool announceErrors, Visit&& visit) {
    std::error_code ec;

    if (!recursive) {
        for (const auto& entry : fs::directory_iterator(
                 root, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) {
                break;
            }
            visit(entry);
        }
        return;
    }

    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        if (announceErrors) {
            RT_LOG(RT_TAG_DVD) << "WARNING: cannot enumerate " << HostPathText(root) << ": "
                      << ec.message() << std::endl;
        }
        return;
    }

    const fs::recursive_directory_iterator end;
    while (it != end) {
        const fs::directory_entry entry = *it;

        it.increment(ec);
        if (ec) {
            if (announceErrors) {
                RT_LOG(RT_TAG_DVD) << "WARNING: stopped enumerating " << HostPathText(root) << ": "
                          << ec.message() << std::endl;
                return;
            }
            visit(entry);
            return;
        }

        visit(entry);
    }
}

#if defined(__SWITCH__)
// runtime/src/switch/disc_read_switch.cpp: every file below root (path below root, size), false if a folder is unreadable
bool prime_switch_list_files(const std::string& root, std::vector<std::pair<std::string, uint64_t>>& out);
#endif

// Helper: Scan directory and build file index.
// addNewFiles=false is Riivolution's create="false": only files already on
// the disc may be replaced, nothing new is added.
static void ScanDirectory(const fs::path& root, const std::string& virtualPrefix,
                          bool recursive = true, bool addNewFiles = true) {
    std::error_code ec;
    if (!fs::exists(root, ec)) {
        return;
    }

#if defined(__SWITCH__)
    // One read per folder. The walk below asks the card some twenty things about every file, most through fs::relative.
    if (std::vector<std::pair<std::string, uint64_t>> files; recursive && addNewFiles && prime_switch_list_files(root.string(), files)) {
        std::string prefix = virtualPrefix.empty() ? "/" : virtualPrefix;
        if (prefix.back() != '/') prefix += "/";
        for (const auto& [name, size] : files) RegisterFileEntry(prefix + name, root / name, static_cast<uint32_t>(size));
        return;
    }
#endif

    const auto registerEntry = [&](const fs::directory_entry& entry) {
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc) || entryEc) {
            return;
        }

        const std::uintmax_t size = fs::file_size(entry.path(), entryEc);
        if (entryEc) {
            RT_LOG(RT_TAG_DVD) << "WARNING: skipping " << HostPathText(entry.path()) << ": "
                      << entryEc.message() << std::endl;
            return;
        }

        const fs::path relative = fs::relative(entry.path(), root, entryEc);
        if (entryEc) {
            return;
        }

        std::string prefix = virtualPrefix.empty() ? "/" : virtualPrefix;
        if (prefix.back() != '/' && prefix.back() != '\\') {
            prefix += "/";
        }
        std::string dvdPath = prefix + HostPathText(relative);
        if (!addNewFiles && !DvdEntryExists(dvdPath)) {
            return;
        }
        RegisterFileEntry(std::move(dvdPath), entry.path(), static_cast<uint32_t>(size));
    };

    WalkDirectory(root, recursive, /*announceErrors=*/true, registerEntry);
}

// Riivolution <folder> without a disc path: replace disc files that share a
// filename with a file in the external folder (Dolphin's
// FindFilenameNodeInFST behavior, applied across the whole index).
static void ApplyFolderByNameMapping(const RuntimeRiivolution::Mapping& mapping) {
    // Snapshot the current index: matches by filename may only target entries
    // that exist before this mapping, and RegisterFileEntry appends.
    std::map<std::string, std::vector<std::string>> discPathsByName;
    const size_t entryCount = g_fileEntries.size();
    for (size_t i = 0; i < entryCount; ++i) {
        const std::string& dvdPath = g_fileEntries[i].dvdPath;
        const size_t lastSlash = dvdPath.rfind('/');
        std::string name = lastSlash == std::string::npos ? dvdPath : dvdPath.substr(lastSlash + 1);
        RuntimeHle::LowerInPlace(name);
        if (!name.empty()) {
            discPathsByName[name].push_back(dvdPath);
        }
    }

    uint32_t replaced = 0;
    const auto applyEntry = [&](const fs::directory_entry& entry) {
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc) || entryEc) {
            return;
        }
        std::string name = HostPathText(entry.path().filename());
        RuntimeHle::LowerInPlace(name);
        const auto matches = discPathsByName.find(name);
        if (matches == discPathsByName.end()) {
            return;
        }
        const std::uintmax_t size = fs::file_size(entry.path(), entryEc);
        if (entryEc) {
            return;
        }
        for (const std::string& dvdPath : matches->second) {
            RegisterFileEntry(dvdPath, entry.path(), static_cast<uint32_t>(size));
            ++replaced;
        }
    };

    WalkDirectory(mapping.hostPath, mapping.recursive, /*announceErrors=*/false, applyEntry);

    RT_LOG(RT_TAG_DVD) << HostPathText(mapping.hostPath) << ": replaced " << replaced
              << " disc file(s) by filename" << std::endl;
}

static void ScanOverlayRoot(const RuntimeRiivolution::Overlay& overlay) {
    if (!overlay.patches) {
        // Fallback for mod roots that mirror the disc filesystem directly (not a
        // Riivolution pack, which wouldn't map anything useful this way).
        RT_LOG(RT_TAG_DVD) << HostPathText(overlay.root)
                  << ": no Riivolution XML found, treating the root as a disc-shaped overlay"
                  << std::endl;
        ScanDirectory(overlay.root, "/");
        return;
    }

    for (const auto& mapping : overlay.patches->mappings) {
        switch (mapping.kind) {
        case RuntimeRiivolution::Mapping::Kind::File: {
            if (!mapping.create && !DvdEntryExists(mapping.discPath)) {
                break;
            }
            std::error_code ec;
            const std::uintmax_t size = fs::file_size(mapping.hostPath, ec);
            if (!ec) {
                RegisterFileEntry(mapping.discPath, mapping.hostPath, static_cast<uint32_t>(size));
            }
            break;
        }
        case RuntimeRiivolution::Mapping::Kind::Folder:
            ScanDirectory(mapping.hostPath, mapping.discPath, mapping.recursive, mapping.create);
            break;
        case RuntimeRiivolution::Mapping::Kind::FolderByName:
            ApplyFolderByNameMapping(mapping);
            break;
        }
    }
}

static fs::path ResolveDvdMappedHostPath(const std::string& dvdPath, const fs::path& fallbackHostPath) {
    const std::string normalized = NormalizePath(dvdPath);
    const auto it = g_pathToEntry.find(normalized);
    if (it != g_pathToEntry.end() && it->second >= 0 &&
        it->second < static_cast<int32_t>(g_fileEntries.size())) {
        return g_fileEntries[it->second].hostPath;
    }

    for (const auto& overlay : RuntimeRiivolution::Overlays()) {
        const fs::path candidate = overlay.root / fs::path(normalized.substr(1));
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }

    return fallbackHostPath;
}

[[noreturn]] static void FailRuntimeFst(const std::string& reason) {
    RT_LOGF(RT_TAG_DVD, "ERROR: cannot publish the runtime FST: %s\n", reason.c_str());
    FailDvd("dvd_fst", "DVD file table is unavailable", reason);
}

static void BuildAndPublishRuntimeFst() {
    // Preserve real disc offsets where a runtime entry replaces a file from the
    // extracted image. Created Riivolution paths have no physical disc extent;
    // they are opened by their shared FST/SDK entry number instead.
    for (const FstFileEntry& fstFile : g_fstFiles) {
        const auto mapped = g_pathToEntry.find(NormalizePath(fstFile.dvdPath));
        if (mapped == g_pathToEntry.end() || mapped->second < 0 ||
            mapped->second >= static_cast<int32_t>(g_fileEntries.size())) {
            continue;
        }
        if (g_fileEntries[mapped->second].size > fstFile.end - fstFile.start) continue; // a longer replacement gets a place of its own
        g_fileEntries[mapped->second].discOffsetWords = fstFile.start / 4u;
    }

    // Give runtime-added files unique synthetic disc ranges so reads can find them.
    uint64_t nextFreeBytes = 0;
    for (const FstFileEntry& fstFile : g_fstFiles) {
        nextFreeBytes = std::max(nextFreeBytes, static_cast<uint64_t>(fstFile.end));
    }
    for (const DVDFileEntry& entry : g_fileEntries) {
        if (entry.discOffsetWords != 0) {
            nextFreeBytes = std::max(
                nextFreeBytes, static_cast<uint64_t>(entry.discOffsetWords) * UINT64_C(4) +
                                   static_cast<uint64_t>(entry.size));
        }
    }
    for (DVDFileEntry& entry : g_fileEntries) {
        if (entry.isDirectory || entry.discOffsetWords != 0) {
            continue;
        }
        nextFreeBytes = (nextFreeBytes + 31ull) & ~31ull;
        if (nextFreeBytes / 4ull > 0xFFFFFFFFull) {
            FailRuntimeFst("synthetic disc extents exceed the 32-bit FST word offset range");
        }
        entry.discOffsetWords = static_cast<uint32_t>(nextFreeBytes / 4ull);
        nextFreeBytes += std::max<uint32_t>(entry.size, 4u);
    }

    std::vector<DvdFstContract::RegisteredFile> registrations;
    registrations.reserve(g_fileEntries.size());
    for (const DVDFileEntry& entry : g_fileEntries) {
        registrations.push_back({entry.hostPath, entry.dvdPath, entry.size, entry.discOffsetWords});
    }

    DvdFstContract::Image image;
    try {
        image = DvdFstContract::BuildImage(registrations);
    } catch (const std::exception& error) {
        FailRuntimeFst(error.what());
    }

    std::vector<DVDFileEntry> indexedEntries;
    indexedEntries.reserve(image.entries.size());
    for (const DvdFstContract::IndexedEntry& entry : image.entries) {
        indexedEntries.push_back({entry.hostPath, entry.dvdPath, entry.size,
                                  entry.discOffsetWords, entry.isDirectory});
    }
    g_fileEntries = std::move(indexedEntries);
    g_pathToEntry = std::move(image.pathToEntry);

    g_publishedExtents.clear();
    g_publishedExtents.reserve(g_fileEntries.size());
    for (size_t i = 0; i < g_fileEntries.size(); ++i) {
        const DVDFileEntry& entry = g_fileEntries[i];
        if (entry.isDirectory || entry.discOffsetWords == 0) {
            continue;
        }
        const uint64_t startBytes = static_cast<uint64_t>(entry.discOffsetWords) * 4ull;
        // Give empty files a one-byte range so their handles still resolve.
        const uint64_t endBytes = startBytes + std::max<uint32_t>(entry.size, 1u);
        g_publishedExtents.push_back({startBytes, endBytes, static_cast<int32_t>(i)});
    }
    std::sort(g_publishedExtents.begin(), g_publishedExtents.end(),
              [](const PublishedExtent& a, const PublishedExtent& b) {
                  return a.startBytes < b.startBytes;
              });

    // Use the FST memory reserved before guest code can allocate over it.
    if (g_dvdFstReservedBase == 0 || image.bytes.size() > g_dvdFstReservedSize ||
        !Memory::Contains(g_dvdFstReservedBase, g_dvdFstReservedSize)) {
        std::ostringstream reason;
        reason << "The " << image.bytes.size() << "-byte runtime FST does not fit the "
               << g_dvdFstReservedSize << "-byte guest reservation at 0x" << std::hex
               << g_dvdFstReservedBase << ".";
        FailRuntimeFst(reason.str());
    }

    const uint32_t fstAddress = g_dvdFstReservedBase;
    for (size_t i = 0; i < image.bytes.size(); ++i) {
        Memory::Write8(fstAddress + static_cast<uint32_t>(i), image.bytes[i]);
    }

    Memory::Write32(0x80000038u, fstAddress);
    Memory::Write32(0x8000003Cu, static_cast<uint32_t>(image.bytes.size()));

    RT_LOG(RT_TAG_DVD) << "published " << image.entries.size() << " FST entries ("
              << image.bytes.size() << " bytes) at 0x" << std::hex << fstAddress
              << " inside the boot-time MEM2 reservation" << std::dec << std::endl;

    if (const char* dumpPath = std::getenv("MKW_DUMP_FST")) {
        std::ofstream dump(dumpPath, std::ios::binary);
        dump.write(reinterpret_cast<const char*>(image.bytes.data()),
                   static_cast<std::streamsize>(image.bytes.size()));
        RT_LOG(RT_TAG_DVD) << "dumped published FST to " << dumpPath << std::endl;
    }
}

extern "C" const char* DVDResolveHostPathForTest(const char* dvdPath)
{
    static std::string resolved;
    resolved.clear();

    if (!dvdPath || dvdPath[0] == '\0') {
        return nullptr;
    }

    DVDInit_8015EA1C();
    const std::string normalized = NormalizePath(dvdPath);
    const auto it = g_pathToEntry.find(normalized);
    if (it == g_pathToEntry.end() ||
        it->second < 0 ||
        it->second >= static_cast<int32_t>(g_fileEntries.size()) ||
        g_fileEntries[it->second].isDirectory) {
        return nullptr;
    }

    resolved = HostPathText(g_fileEntries[it->second].hostPath);
    return resolved.c_str();
}

// ============================================================================
// High-Level DVD API
// ============================================================================

static void InitDvdWaitingQueues()
{
    const uint32_t kQueueBase = MKW_GADDR(80343230);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t queue = kQueueBase + (i * 8);
        Memory::Write32(queue + 0, queue);
        Memory::Write32(queue + 4, queue);
    }
}

// A game built without one of these SDK globals (Prime 3 strips DVDCancelAll, see prime3_sdk_map.inc) leaves it
// out of the address map; writes to it are skipped.
static void WriteDvdGlobal32(uint32_t address, uint32_t value)
{
#if defined(RECOMP_GAME_PRIME3)
    if (::GuestRegion::IsForeignGameAddress(address)) {
        return;
    }
#endif
    Memory::Write32(address, value);
}

static void CompleteDvdCancelState()
{
    InitDvdWaitingQueues();

    // These are the SDK DVD globals used by DVDCancelAll/__DVDPrepareReset.
    // The actual drive work is HLE'd, so complete pending cancel/reset waits.
    WriteDvdGlobal32(MKW_GADDR(80386664), 0); // Canceling
    WriteDvdGlobal32(MKW_GADDR(80386668), 0); // ResumeFromHere
    WriteDvdGlobal32(MKW_GADDR(80386670), 0); // PausingFlag
    WriteDvdGlobal32(MKW_GADDR(8038667C), 1); // CancelAllSync complete
    WriteDvdGlobal32(MKW_GADDR(803866A8), 1); // PrepareReset complete
    WriteDvdGlobal32(MKW_GADDR(803866F0), 0); // executing command block
}

// 0x8015EA1C -> DVDInit
extern "C" void DVDInit_8015EA1C()
{
    if (g_dvdInitialized) return;
    // The scan below builds g_fileEntries incrementally, so a re-entrant call
    // must not start a second scan on top of a half-built index and duplicate
    // every entry.
    static bool initializing = false;
    if (initializing) return;
    initializing = true;


    // 1. Initialize Global Flags (Emulate OS state)
    // These addresses are standard OS globals for DVD context
    Memory::Write8(MKW_GADDR(80386724), 1);   // Contexts initialized
    Memory::Write8(MKW_GADDR(80386725), 1);   // LowInit called
    Memory::Write32(MKW_GADDR(80386720), 0);  // Current context index
    Memory::Write8(MKW_GADDR(803866a0), 1);   // DVDInit called flag
    CompleteDvdCancelState();

    // 2. Initialize DVD Context structures (prevent crashes in callbacks)
    const uint32_t kContextBase = MKW_GADDR(803434e0);
    constexpr uint32_t kMagicValue = 0xFEEBDAED;
    for (int i = 0; i < 4; i++) {
        uint32_t ctx = kContextBase + i * 0x20;
        Memory::Write32(ctx + 0x0C, kMagicValue);
        Memory::Write32(ctx + 0x10, i);
    }

    // 3. Set Low Memory Globals (The "Magic" Identification)
    // This tells the game "Yes, I am Mario Kart Wii"
    uint32_t diskHeader = 0x80000000;
    Memory::Write32(diskHeader + 0x00, CurrentDiscGameCode());
    Memory::Write16(diskHeader + 0x04, 0x3031);     // '01' (Maker)
    Memory::Write8(diskHeader + 0x06, 0x01);        // Disk #1
    // 4. Scan Files
    const fs::path& rootPath = GetDvdRoot();
    
    // Map "<dvd_root>/files" -> "/"
    RT_LOG(RT_TAG_DVD) << "listing the disc's files" << std::endl;
    ScanDirectory(rootPath / "files", "/");
    RT_LOG(RT_TAG_DVD) << "files listed" << std::endl;

#if defined(RECOMP_GAME_PRIME3)
    // The Trilogy's menu in another language: its files with the European disc's texts, if the player made them (scripts/langpack.py).
    // The last registration of a name counts.
    if (PortMenu::languageRow && PortMenu::Get().language != 0) {
#if defined(__SWITCH__)
        const fs::path pack = "sdmc:/switch/primetrilogy/languages/fe";
#else
        const fs::path pack = "UserData/languages/fe";
#endif
        std::error_code packError;
        const bool there = fs::exists(pack, packError);
        if (there) ScanDirectory(pack, "/fe");
        std::printf("[language] the menu's language pack: %s\n", there ? "used" : "none");
    }
#endif

    // Map "<dvd_root>/sys" -> "/sys/" (e.g. main.dol, bi2.bin)
    ScanDirectory(rootPath / "sys", "/sys/");

    const auto& overlays = RuntimeRiivolution::Overlays();
    if (overlays.empty() && RuntimeProduct::IsRetroRewind()) {
        RT_LOG(RT_TAG_DVD) << "WARNING: no Retro Rewind overlay root was found. "
                     "File replacements (menu archives, karts, drivers, courses) will not apply "
                     "and the game will look and play like the unmodded disc. Set "
                     "[paths] retro_rewind_root in Config.toml "
                     "with the RetroRewind6 folder."
                  << std::endl;
    }
    // RegisterFileEntry lets the last registration win, so apply the roots in
    // reverse discovery order: the explicitly configured root outranks the mod
    // manifest.
    const size_t vanillaEntryCount = g_fileEntries.size();
    for (auto overlay = overlays.rbegin(); overlay != overlays.rend(); ++overlay) {
        ScanOverlayRoot(*overlay);
    }
    RT_LOG(RT_TAG_DVD) << "disc index: " << vanillaEntryCount << " disc file(s), "
              << (g_fileEntries.size() - vanillaEntryCount) << " overlay registration(s) from "
              << overlays.size() << " root(s)" << std::endl;

    // Load FST mapping so real files keep their physical disc extents.
    LoadFstIndex();
    BuildAndPublishRuntimeFst();

    // Initialize the translated DVD filesystem so it can use the published FST.
    const uint32_t kDvdFsInitAddress = MKW_GADDR(8015DF1C);
    if (TranslatedFunctionRegistry::FindByAddressPtr(kDvdFsInitAddress)) {
        InvokeIndirectCpu(kDvdFsInitAddress, &GetPersistentCpuContext());
    }

    g_dvdInitialized = true;
    initializing = false;
}
PPC_NATIVE_OVERRIDE_VOID(8015EA1C, DVDInit_8015EA1C, (), ());

// FST-only DVD functions run translated so mods can override them safely.

// ---- Reads the game does not wait for (Prime 3) ----
// The game starts its loads with CDvdFile::AsyncSeekRead (803E651C) and asks later whether they are done
// (CDvdRequest::IsComplete -> DVDGetCommandBlockStatus 804C9278). They were read inside the call, on the game's thread.
// Now a read that is not lying ready goes to a helper thread once the picture has waited `read_wait` ms for the card, and is handed
// over when the game asks. The game sees its memory change only inside its own question, never in between. Hooks: scripts/patch_shards.py.
// perf.cfg `read_later` 1 on (default), 0 off; `read_wait` 0 (ms a picture may wait first; 0 loads fastest, since the game then joins neighbouring reads). PC: PRIME_READ_LATER, PRIME_READ_WAIT, PRIME_DISC_DELAY (test: ms a read takes).
struct LaterRead {
    uint32_t block = 0, buffer = 0, length = 0, callback = 0;
    uint64_t offset = 0;
    fs::path path;
    std::vector<uint8_t> data;
    DvdReadContract::HostReadFailure failure = DvdReadContract::HostReadFailure::None;
    bool ok = false;
    bool done = false; // under g_laterMutex
};
static std::vector<std::shared_ptr<LaterRead>> g_later; // the game's thread only
static std::mutex g_laterMutex;
static std::condition_variable g_laterWork, g_laterDone;
static std::deque<std::shared_ptr<LaterRead>> g_laterQueue;
static bool g_laterWanted = false; // the next DVDReadAsyncPrio is AsyncSeekRead's
static double g_waitedMs = 0;      // for the card, in this picture

#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback);
#endif
static int LaterOption([[maybe_unused]] const char* key, [[maybe_unused]] const char* name, int fallback) {
#if defined(__SWITCH__)
    return kartpad_opt(key, fallback);
#else
    const char* v = std::getenv(name);
    return v ? std::atoi(v) : fallback;
#endif
}
static void DiscDelay() {
#if !defined(__SWITCH__)
    static const int ms = LaterOption("", "PRIME_DISC_DELAY", 0);
    if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}
static void LaterThread() {
#if defined(__SWITCH__)
    t_discHelper = true;
#endif
    std::unique_lock lock(g_laterMutex);
    for (;;) {
        while (g_laterQueue.empty()) g_laterWork.wait(lock);
        const std::shared_ptr<LaterRead> job = g_laterQueue.front();
        g_laterQueue.pop_front();
        lock.unlock();
        DiscDelay();
        const bool ok = DvdReadContract::ReadExact(job->path, job->offset, job->length, job->data, job->failure);
        lock.lock();
        job->ok = ok;
        job->done = true;
        g_laterDone.notify_all();
    }
}
// The game asks about a block, or needs it now.
static void LaterCollect(uint32_t block, bool wait) {
    for (size_t i = 0; i < g_later.size(); ++i) {
        if (g_later[i]->block != block) continue;
        const std::shared_ptr<LaterRead> job = g_later[i];
        {
            std::unique_lock lock(g_laterMutex);
            if (!job->done && !wait) return;
            while (!job->done) g_laterDone.wait(lock);
        }
        g_later.erase(g_later.begin() + static_cast<std::ptrdiff_t>(i));
        int32_t result = static_cast<int32_t>(job->length);
        if (job->ok) {
            CopyToGuestAsDma(job->buffer, job->data.data(), job->length);
            Memory::Write32(block + DVD_CB_OFFSET_TRANSFERRED, job->length);
            Memory::Write32(block + DVD_CB_OFFSET_STATE, DVD_STATE_END);
        } else {
            result = DvdReadFatal(block, HostPathText(job->path), static_cast<int64_t>(job->offset), job->length, DvdReadContract::Describe(job->failure));
        }
        if (job->callback != 0 && TranslatedFunctionRegistry::FindByAddressPtr(job->callback)) {
            g_deferredDvdCallbacks.push_back({job->callback, result, block});
            g_dvdCallbacksDeferred = true;
            DVD_HLE_DeliverDeferredCallbacks();
        }
        return;
    }
}
extern "C" void Prime3_ReadLater() { g_laterWanted = true; }
extern "C" void Prime3_ReadAsked(uint32_t block) { if (!g_later.empty()) LaterCollect(block, false); }
extern "C" void Prime3_ReadNeeded(uint32_t block) { if (!g_later.empty()) LaterCollect(block, true); }
void DVD_HLE_Picture() { g_waitedMs = 0; }

static bool StartLater(uint32_t block, uint32_t buffer, uint32_t length, uint32_t callback, uint32_t startWords, uint32_t blockOffset, const fs::path& path, uint64_t offset) {
    static const int on = LaterOption("read_later", "PRIME_READ_LATER", 1);
    static const int budget = LaterOption("read_wait", "PRIME_READ_WAIT", 0);
    if (on == 0 || length == 0 || g_waitedMs < budget) return false;
    std::string kind = path.extension().string();
    for (char& c : kind) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (kind != ".pak" && kind != ".rso") return false;
#if defined(__SWITCH__)
    if (prime_switch_disc_ready(path.string(), offset, length)) return false;
#endif
    static const bool started = [] { std::thread(LaterThread).detach(); return true; }();
    (void)started;
    FillDvdReadCommandBlock(block, buffer, length, startWords + (blockOffset >> 2));
    Memory::Write32(block + DVD_CB_OFFSET_STATE, 1); // busy
    auto job = std::make_shared<LaterRead>();
    job->block = block; job->buffer = buffer; job->length = length; job->callback = callback; job->offset = offset; job->path = path;
    g_later.push_back(job);
    {
        std::lock_guard lock(g_laterMutex);
        g_laterQueue.push_back(std::move(job));
    }
    g_laterWork.notify_one();
#if !defined(__SWITCH__)
    static uint32_t count = 0;
    if (kind == ".rso") std::printf("[disc] module %s, %u bytes, for the helper thread\n", path.filename().string().c_str(), length);
    if (++count % 100 == 1) std::printf("[disc] %u reads for the helper thread, %zu under way\n", count, g_later.size());
#endif
    return true;
}
static uint32_t g_laterCallback = 0; // of the call being served
static bool g_laterStarted = false;

// 0x8015E834 -> DVDReadPrio
extern "C" int32_t DVDReadPrio_8015E834(uint32_t fileInfoPtr, uint32_t bufferPtr, int32_t length, int32_t offset, int32_t prio)
{
    (void)prio;

    uint32_t startWords = 0;
    try {
        startWords = Memory::Read32(fileInfoPtr + DVD_FILEINFO_OFFSET_ADDR);
    } catch (const Memory::AccessViolation&) {
        return DvdReadFatal(fileInfoPtr, "<invalid DVD file info>", offset,
                            length > 0 ? static_cast<uint32_t>(length) : 0,
                            "DVD file info is outside guest memory");
    }

    // Treat startAddr as an FST offset, including offsets inside a file.
    const uint64_t startBytes = static_cast<uint64_t>(startWords) * 4ull;
    const PublishedExtent* extent = FindPublishedExtentForByteOffset(startBytes);
    if (!extent) {
        return DvdReadFatal(fileInfoPtr, "<unresolved DVD file handle>", offset,
                            length > 0 ? static_cast<uint32_t>(length) : 0,
                            "DVD file info does not reference a published FST extent");
    }

    const DVDFileEntry& entry = g_fileEntries[extent->entryIndex];

    if (offset < 0 || length < 0) {
        return DvdReadFatal(fileInfoPtr, HostPathText(entry.hostPath), offset,
                            length > 0 ? static_cast<uint32_t>(length) : 0,
                            "negative DVD read offset or length");
    }

    FillDvdReadCommandBlock(fileInfoPtr, bufferPtr, static_cast<uint32_t>(length),
                            startWords + (static_cast<uint32_t>(offset) >> 2));

    const uint64_t extentBias = startBytes - extent->startBytes;
    const uint64_t requestedOffset = extentBias + static_cast<uint32_t>(offset);
    uint32_t uLength = (uint32_t)length;

    if (requestedOffset >= entry.size) {
        return DvdReadFatal(fileInfoPtr, HostPathText(entry.hostPath), offset, uLength,
                            "read offset is outside the indexed DVD file");
    }
    const uint32_t uOffset = static_cast<uint32_t>(requestedOffset);

    if (uLength > entry.size - uOffset) {
        uLength = entry.size - uOffset;
    }

    if (uLength != 0 && !Memory::Contains(bufferPtr, uLength)) {
        return DvdReadFatal(fileInfoPtr, HostPathText(entry.hostPath), offset, uLength,
                            "DVD read destination is outside guest memory");
    }

    static const bool trace = std::getenv("PRIME_DISC_TRACE") != nullptr; // test aid: the pattern of the reads
    if (trace) {
        std::printf("[dr] %lld %s %u %u\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count()), entry.hostPath.filename().string().c_str(), uOffset, uLength);
    }
    if (g_laterWanted) {
        g_laterWanted = false;
        if (StartLater(fileInfoPtr, bufferPtr, uLength, g_laterCallback, startWords, static_cast<uint32_t>(offset), entry.hostPath, uOffset)) {
            g_laterStarted = true;
            return static_cast<int32_t>(uLength);
        }
    }
    const auto waitFrom = std::chrono::steady_clock::now();
    struct Waited { std::chrono::steady_clock::time_point from; ~Waited() { g_waitedMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(); } } waited{waitFrom};
    DiscDelay();
    std::vector<uint8_t> tempBuf;
    DvdReadContract::HostReadFailure failure;
    if (!DvdReadContract::ReadExact(entry.hostPath, uOffset, uLength, tempBuf, failure)) {
        return DvdReadFatal(fileInfoPtr, HostPathText(entry.hostPath), offset, uLength,
                            DvdReadContract::Describe(failure));
    }

    CopyToGuestAsDma(bufferPtr, tempBuf.data(), uLength);

    Memory::Write32(fileInfoPtr + DVD_CB_OFFSET_TRANSFERRED, uLength);
    Memory::Write32(fileInfoPtr + DVD_CB_OFFSET_STATE, DVD_STATE_END);
    CompleteDvdCancelState();

    return static_cast<int32_t>(uLength);
}
PPC_NATIVE_OVERRIDE(8015E834, DVDReadPrio_8015E834, int32_t, (uint32_t f, uint32_t b, int32_t l, int32_t o, int32_t p), (f, b, l, o, p));

// 0x8015E74C -> DVDReadAsyncPrio (internal)
// HLE: perform synchronous read and invoke callback immediately.
extern "C" int32_t DVD__ReadAsyncPrio_HLE_8015e74c(uint32_t fileInfoPtr,
                                                   uint32_t bufferPtr,
                                                   int32_t length,
                                                   int32_t offset,
                                                   uint32_t callbackPtr,
                                                   int32_t prio)
{
    g_laterCallback = callbackPtr;
    g_laterStarted = false;
    const int32_t bytesRead = DVDReadPrio_8015E834(fileInfoPtr, bufferPtr, length, offset, prio);
    g_laterWanted = false;
    if (g_laterStarted) return 1;

    CompleteDvdRead(callbackPtr, bytesRead, fileInfoPtr);
    CompleteDvdCancelState();
    return bytesRead >= 0 ? 1 : 0;
}
PPC_NATIVE_OVERRIDE(8015E74C, DVD__ReadAsyncPrio_HLE_8015e74c, int32_t,
         (uint32_t f, uint32_t b, int32_t l, int32_t o, uint32_t cb, int32_t p),
         (f, b, l, o, cb, p));

// 0x801628CC -> DVDReadAbsAsyncPrio (internal)
// HLE: resolve the absolute disc offset to a host file and read it.
extern "C" int32_t DVD__ReadAbsAsyncPrio_HLE_801628cc(uint32_t cmdBlockPtr,
                                                      uint32_t bufferPtr,
                                                      int32_t length,
                                                      int32_t offset,
                                                      uint32_t callbackPtr,
                                                      int32_t prio)
{
    (void)prio;
    int32_t bytesRead = -1;
    {
        AbsReadResult readInfo;
        const uint32_t requestedLength = length > 0 ? static_cast<uint32_t>(length) : 0;
        const uint32_t absoluteOffset = static_cast<uint32_t>(offset);
        FillDvdReadCommandBlock(cmdBlockPtr, bufferPtr, requestedLength, absoluteOffset);
        if (length < 0) {
            bytesRead = DvdReadFatal(cmdBlockPtr, "<unmapped DVD offset>", absoluteOffset, 0,
                                     "negative absolute DVD read length");
        } else if (!ResolveAbsRead(absoluteOffset, requestedLength, readInfo)) {
            bytesRead = DvdReadFatal(cmdBlockPtr, "<unmapped DVD offset>", absoluteOffset,
                                     requestedLength,
                                     "absolute DVD read offset is not mapped to a host file");
        } else if (requestedLength != 0 && readInfo.readLength != requestedLength) {
            bytesRead = DvdReadFatal(cmdBlockPtr, HostPathText(readInfo.entry->hostPath),
                                     readInfo.fileOffset, requestedLength,
                                     "requested range extends beyond the indexed DVD file");
        } else if (requestedLength != 0 && !Memory::Contains(bufferPtr, requestedLength)) {
            bytesRead = DvdReadFatal(cmdBlockPtr, HostPathText(readInfo.entry->hostPath),
                                     readInfo.fileOffset, requestedLength,
                                     "DVD read destination is outside guest memory");
        } else {
            std::vector<uint8_t> tempBuf;
            DvdReadContract::HostReadFailure failure;
            if (!DvdReadContract::ReadExact(readInfo.entry->hostPath,
                                            readInfo.fileOffset,
                                            readInfo.readLength,
                                            tempBuf,
                                            failure)) {
                bytesRead = DvdReadFatal(cmdBlockPtr, HostPathText(readInfo.entry->hostPath),
                                         readInfo.fileOffset, readInfo.readLength,
                                         DvdReadContract::Describe(failure));
            } else {
                CopyToGuestAsDma(bufferPtr, tempBuf.data(), tempBuf.size());
                bytesRead = static_cast<int32_t>(tempBuf.size());
            }
        }

        if (bytesRead >= 0) {
            try {
                Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_STATE, DVD_STATE_END);
                Memory::Write32(cmdBlockPtr + DVD_CB_OFFSET_TRANSFERRED,
                                static_cast<uint32_t>(bytesRead));
            } catch (const Memory::AccessViolation&) {
            }
        }
    }

    CompleteDvdRead(callbackPtr, bytesRead, cmdBlockPtr);
    CompleteDvdCancelState();
    return bytesRead >= 0 ? 1 : 0;
}
PPC_NATIVE_OVERRIDE(801628CC, DVD__ReadAbsAsyncPrio_HLE_801628cc, int32_t,
         (uint32_t cb, uint32_t b, int32_t l, int32_t o, uint32_t cbfn, int32_t p),
         (cb, b, l, o, cbfn, p));


// ============================================================================
// Low-Level / Core DVD (The "Magic" Handlers)
// ============================================================================

// 0x80164848 -> DVDLowInit
extern "C" int32_t DVDLowInit_80164848() {
    // Just ensure init is done
    DVDInit_8015EA1C(); 
    return 1;
}
PPC_NATIVE_OVERRIDE(80164848, DVDLowInit_80164848, int32_t, (), ());

// DVDLowInquiry(DVDDriveInfo* info, DVDLowCallback cb); reports a retail drive.
extern "C" int32_t DVDLowInquiry_80165A30(uint32_t driveInfoPtr, uint32_t callback)
{
    if (driveInfoPtr && Memory::Contains(driveInfoPtr, 0x20)) {
        Memory::Write32(driveInfoPtr + 0x0, 0x00000002); // revision level, device code
        Memory::Write32(driveInfoPtr + 0x4, 0x20060526); // release date
        Memory::Write32(driveInfoPtr + 0x8, 0x41000000);
    }
    InvokeDvdLowCallback(callback, DvdReadContract::kInterruptTransferComplete);
    CompleteDvdCancelState();
    return 1;
}
PPC_NATIVE_OVERRIDE(80165A30, DVDLowInquiry_80165A30, int32_t, (uint32_t b, uint32_t c), (b, c));

// 0x80164AAC -> DVDLowReadDiskID
extern "C" int32_t DVDLowReadDiskID_80164AAC(uint32_t diskIdPtr, uint32_t callback) {
    if (diskIdPtr && Memory::Contains(diskIdPtr, 0x20)) {
        for (uint32_t i = 0x07; i < 0x20; ++i) {
            Memory::Write8(diskIdPtr + i, 0);
        }
        Memory::Write32(diskIdPtr + 0x00, CurrentDiscGameCode());
        Memory::Write16(diskIdPtr + 0x04, 0x3031);
        Memory::Write8 (diskIdPtr + 0x06, 0x01);
        Memory::Write32(diskIdPtr + 0x18, 0x5D1C9EA3); // Wii disc magic
    }
    InvokeDvdLowCallback(callback, DvdReadContract::kInterruptTransferComplete);
    CompleteDvdCancelState();
    return 1; // Success
}
PPC_NATIVE_OVERRIDE(80164AAC, DVDLowReadDiskID_80164AAC, int32_t, (uint32_t p, uint32_t c), (p, c));

// Host files need no head positioning.
extern "C" int32_t DVDLowSeek_801664E0(uint32_t offset, uint32_t callback) {
    (void)offset;
    InvokeDvdLowCallback(callback, DvdReadContract::kInterruptTransferComplete);
    CompleteDvdCancelState();
    return 1;
}
PPC_NATIVE_OVERRIDE(801664E0, DVDLowSeek_801664E0, int32_t, (uint32_t o, uint32_t c), (o, c));

// 0x80166330 -> DVDLowRead (And 0x80165708 UnencryptedRead)
// The game calls this to read the Disk Header (offset 0) or raw data.
extern "C" int32_t DVDLowRead_80166330(uint32_t buffer, uint32_t length, uint32_t offset, uint32_t callback)
{
    const auto finish = [callback](bool succeeded) {
        const auto completion = DvdReadContract::CompletionFor(succeeded);
        InvokeDvdLowCallback(callback, completion.callbackResult);
        CompleteDvdCancelState();
        return completion.returnValue;
    };

    if (length == 0) {
        return finish(true);
    }

    if (offset == 0 && length >= 0x20) {
        if (!Memory::Contains(buffer, length)) {
            ReportDvdReadError("<synthetic disc header>", offset, length,
                               "DVD read destination is outside guest memory");
            return finish(false);
        }
        Memory::Write32(buffer + 0x00, CurrentDiscGameCode());
        Memory::Write16(buffer + 0x04, 0x3031);     // 01
        GxNotifyGuestRamDmaWrite(buffer, length);
        return finish(true);
    }

    AbsReadResult readInfo;
    if (!ResolveAbsRead(offset, length, readInfo)) {
        ReportDvdReadError("<unmapped DVD offset>", offset, length,
                           "absolute DVD read offset is not mapped to a host file");
        return finish(false);
    }
    if (readInfo.readLength != length) {
        ReportDvdReadError(HostPathText(readInfo.entry->hostPath), readInfo.fileOffset, length,
                           "requested range extends beyond the indexed DVD file");
        return finish(false);
    }
    if (!Memory::Contains(buffer, length)) {
        ReportDvdReadError(HostPathText(readInfo.entry->hostPath), readInfo.fileOffset, length,
                           "DVD read destination is outside guest memory");
        return finish(false);
    }

    std::vector<uint8_t> tempBuf;
    DvdReadContract::HostReadFailure failure;
    if (!DvdReadContract::ReadExact(readInfo.entry->hostPath,
                                    readInfo.fileOffset,
                                    readInfo.readLength,
                                    tempBuf,
                                    failure)) {
        ReportDvdReadError(HostPathText(readInfo.entry->hostPath), readInfo.fileOffset,
                           readInfo.readLength, DvdReadContract::Describe(failure));
        return finish(false);
    }

    CopyToGuestAsDma(buffer, tempBuf.data(), tempBuf.size());
    return finish(true);
}
PPC_NATIVE_OVERRIDE(80166330, DVDLowRead_80166330, int32_t, (uint32_t b, uint32_t l, uint32_t o, uint32_t c), (b, l, o, c));

// UnencryptedRead has the same completion and failure contract as DVDLowRead.
extern "C" int32_t DVDLowUnencryptedRead_80165708(uint32_t b, uint32_t l, uint32_t o, uint32_t c) {
    return DVDLowRead_80166330(b, l, o, c);
}
PPC_NATIVE_OVERRIDE(80165708, DVDLowUnencryptedRead_80165708, int32_t, (uint32_t b, uint32_t l, uint32_t o, uint32_t c), (b, l, o, c));

// For a game's own DVDLow natives (Prime 3: projects/prime3/native/prime3_dvd_natives.cpp): completes a drive
// command the way the natives above do, with "transfer complete" to the callback, and returns 1 (queued).
extern "C" int32_t DVD_HLE_CompleteLowCommand(uint32_t callback)
{
    InvokeDvdLowCallback(callback, DvdReadContract::kInterruptTransferComplete);
    CompleteDvdCancelState();
    return 1;
}

// ============================================================================
// Other Necessary Stubs
// ============================================================================

extern "C" int32_t DVDCheckDevice_801643FC() { return 1; } // Ready
PPC_NATIVE_OVERRIDE(801643FC, DVDCheckDevice_801643FC, int32_t, (), ());

extern "C" int32_t DVDLowClearCoverInterrupt_80166964(uint32_t cb) { return 1; }
PPC_NATIVE_OVERRIDE(80166964, DVDLowClearCoverInterrupt_80166964, int32_t, (uint32_t cb), (cb));

