#include "trilogy_handover.h"

#include "aurora_events.h"
#include "memory.h"
#include "ppc_runtime.h"
#include "runtime_log.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__SWITCH__)
#include "../../../../../switch/src/handover_switch.h"
#endif

namespace TrilogyHandover {
namespace {

constexpr uint32_t kMagic = 0x54524831u; // "TRH1"
constexpr uint32_t kMaxRegion = 0x200000u;
constexpr uint32_t kExecParamsPointer = 0x800030F0u; // __OSExecParams
constexpr uint32_t kExecParamsSize = 0x1Cu;

struct Handover {
    uint32_t restartCode = 0;
    uint32_t start = 0;
    std::vector<uint8_t> bytes;
};
bool g_received = false;
Handover g_handover;

#if defined(__SWITCH__)
constexpr const char* kHandoverFile = "/switch/primetrilogy/handover.bin";
#endif
#if defined(_WIN32)
constexpr const wchar_t* kFileVariable = L"PRIME_HANDOVER_FILE";

std::filesystem::path OwnPath() {
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    return length == 0 || length >= path.size() ? std::filesystem::path() : std::filesystem::path(path.data());
}

std::wstring Variable(const wchar_t* name) {
    std::vector<wchar_t> value(32768);
    const DWORD length = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
    return length == 0 || length >= value.size() ? std::wstring() : std::wstring(value.data(), length);
}

// Test aid: PRIME_HANDOVER_LOG=prefix gives the new program prefix.out and prefix.err; otherwise it logs to UserData/Logs only
// (this process's own redirected output does not survive it).
HANDLE LogFile(const std::wstring& prefix, const wchar_t* ending) {
    if (prefix.empty()) return nullptr;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE file = CreateFileW((prefix + ending).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return file == INVALID_HANDLE_VALUE ? nullptr : file;
}

bool StartProcess(const std::filesystem::path& program) {
    std::wstring command = L"\"" + program.wstring() + L"\"";
    const std::wstring log = Variable(L"PRIME_HANDOVER_LOG");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = log.empty() ? 0 : STARTF_USESTDHANDLES;
    startup.hStdOutput = LogFile(log, L".out");
    startup.hStdError = LogFile(log, L".err");
    if (log.empty()) {
        SetStdHandle(STD_INPUT_HANDLE, nullptr);
        SetStdHandle(STD_OUTPUT_HANDLE, nullptr);
        SetStdHandle(STD_ERROR_HANDLE, nullptr);
    }
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, log.empty() ? FALSE : TRUE, 0, nullptr, nullptr, &startup, &process))
        return false;
    AllowSetForegroundWindow(process.dwProcessId); // else the new window comes up behind the others
    RT_LOGF(RT_TAG_OS, "hand-over: started %s, process %lu\n", program.filename().string().c_str(), process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
#endif

bool Write(const std::filesystem::path& path, const Handover& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const uint32_t head[4] = {kMagic, data.restartCode, data.start, static_cast<uint32_t>(data.bytes.size())};
    file.write(reinterpret_cast<const char*>(head), sizeof(head));
    file.write(reinterpret_cast<const char*>(data.bytes.data()), static_cast<std::streamsize>(data.bytes.size()));
    file.close();
    return !file.fail();
}

bool Read(const std::filesystem::path& path, Handover& data) {
    std::ifstream file(path, std::ios::binary);
    uint32_t head[4] = {};
    if (!file.read(reinterpret_cast<char*>(head), sizeof(head)) || head[0] != kMagic || head[3] > kMaxRegion) return false;
    data.restartCode = head[1];
    data.start = head[2];
    data.bytes.resize(head[3]);
    return head[3] == 0 || static_cast<bool>(file.read(reinterpret_cast<char*>(data.bytes.data()), head[3]));
}

// Read once, before the first guest instruction.
void Receive() {
#if defined(_WIN32)
    static bool done = false;
    if (done) return;
    done = true;
    const std::wstring name = Variable(kFileVariable);
    if (name.empty()) return;
    SetEnvironmentVariableW(kFileVariable, nullptr);
    g_received = Read(name, g_handover);
    std::error_code ignored;
    std::filesystem::remove(name, ignored);
    if (!g_received) RT_LOGF(RT_TAG_OS, "hand-over: the file could not be read, starting cold\n");
#elif defined(__SWITCH__)
    static bool done = false;
    if (done) return;
    done = true;
    std::error_code error;
    if (!std::filesystem::exists(kHandoverFile, error)) return;
    g_received = Read(kHandoverFile, g_handover);
    std::filesystem::remove(kHandoverFile, error);
    if (!g_received) RT_LOGF(RT_TAG_OS, "hand-over: the file could not be read, starting cold\n");
#endif
}

} // namespace

// The game runs on a fiber, where exit() ends in std::terminate; this is the way out a closed window takes.
void Close(const char* reason) {
    RT_LOGF(RT_TAG_OS, "%s\n", reason);
    std::fflush(stdout);
    std::fflush(stderr);
    std::this_thread::sleep_for(std::chrono::milliseconds(150)); // the log's copying thread would lose the last lines
    ExitForAuroraWindowClose();
}

void Start(const std::string& dolName, uint32_t restartCode, uint32_t saveStart, uint32_t saveEnd) {
    Handover data;
    data.restartCode = restartCode;
    if (saveStart != 0 && saveEnd > saveStart && saveEnd - saveStart <= kMaxRegion && Memory::Contains(saveStart, saveEnd - saveStart)) {
        data.start = saveStart;
        data.bytes.resize(saveEnd - saveStart);
        for (uint32_t i = 0; i < data.bytes.size(); ++i) data.bytes[i] = Memory::Read8(saveStart + i);
    }
    RT_LOGF(RT_TAG_OS, "hand-over: program '%s', code %08X, memory %08X-%08X\n", dolName.c_str(), restartCode, saveStart, saveEnd);

    // Everything the new process reads or takes over must be finished first: saves, window place, controllers.
    NandCommit::WaitForPendingCommits();
    WindowPlacementPersistence::Flush(true);
    settings_overlay::ReleaseControllers();
    SteamInputLayout::Release();

#if defined(_WIN32)
    std::filesystem::path program = OwnPath();
    if (!dolName.empty()) program = program.parent_path() / std::filesystem::path(dolName).filename().replace_extension(".exe");
    std::error_code error;
    if (!std::filesystem::exists(program, error)) {
        const std::wstring text = L"This part of the Trilogy is not in this folder yet:\n" + program.wstring() + L"\n\nThe current program starts again.";
        // On its own thread: the guest runs on a fiber with a small stack.
        if (Variable(L"PRIME_HANDOVER_LOG").empty())
            std::thread([&] { MessageBoxW(nullptr, text.c_str(), L"Metroid Prime Trilogy", MB_OK | MB_ICONINFORMATION); }).join();
        RT_LOGF(RT_TAG_OS, "hand-over: %s is missing, this program starts again\n", program.filename().string().c_str());
        program = OwnPath();
        data = {};
    }
    const std::filesystem::path file =
        std::filesystem::temp_directory_path(error) / ("trilogy_handover_" + std::to_string(GetCurrentProcessId()) + ".bin");
    if ((data.restartCode != 0 || !data.bytes.empty()) && Write(file, data)) SetEnvironmentVariableW(kFileVariable, file.c_str());
    // Test aid: a copy of what was handed over (prefix.bin); a copy of it as PRIME_HANDOVER_FILE starts the program alone with that state.
    if (const std::wstring log = Variable(L"PRIME_HANDOVER_LOG"); !log.empty()) Write(log + L".bin", data);
    if (!StartProcess(program)) {
        std::filesystem::remove(file, error);
        Close("hand-over: the program could not be started, closing");
    }
#elif defined(__SWITCH__)
    // rs5mp1_p.dol -> mp1; no name: this program again
    std::string program = RECOMP_GAME_NAME;
    if (!dolName.empty()) for (const char* name : {"fe", "mp1", "mp2", "mp3"}) if (dolName.find(std::string("rs5") + name) != std::string::npos) program = name;
    if (data.restartCode != 0 || !data.bytes.empty()) Write(kHandoverFile, data);
    HandoverSwitch::Request(program.c_str());
#endif
    Close("hand-over: this program ends");
}

void ExecFromGuest(uint32_t nameAddress, uint32_t saveStart, uint32_t saveEnd) {
    std::string name;
    for (uint32_t i = 0; i < 64; ++i) {
        const char c = static_cast<char>(Memory::Read8(nameAddress + i));
        if (c == 0) break;
        name.push_back(c);
    }
    Start(name, 0xC0000000u, saveStart, saveEnd); // the code OSExecl passes
}

void Install() {
    Receive();
    if (!g_received) return;
    const uint32_t size = static_cast<uint32_t>(g_handover.bytes.size());
    if (size != 0) {
        if (!Memory::Contains(g_handover.start, size)) return;
        for (uint32_t i = 0; i < size; ++i) Memory::Write8(g_handover.start + i, g_handover.bytes[i]);
    }
    // OSExecParams at the top of the arena, with the arena's end moved below it:
    // valid, restart code, DOL, region start, region end, default arguments, arguments.
    const uint32_t params = (Memory::Read32(0x80003110u) - kExecParamsSize) & ~31u;
    const uint32_t words[7] = {1u, g_handover.restartCode, 0u, size ? g_handover.start : 0u, size ? g_handover.start + size : 0u, 1u, 0u};
    for (uint32_t i = 0; i < 7; ++i) Memory::Write32(params + 4 * i, words[i]);
    Memory::Write32(0x80000034u, params);
    Memory::Write32(0x80003110u, params);
    Memory::Write32(kExecParamsPointer, params);
    RT_LOGF(RT_TAG_OS, "hand-over: received code %08X, %u bytes at %08X\n", g_handover.restartCode, size, g_handover.start);
}

uint32_t ResetCode() { return g_received ? g_handover.restartCode | 0x80000000u : 0u; }

} // namespace TrilogyHandover

// fe, mp1, mp2 or mp3; the renderer picks the program's own shader file by it
#ifdef RECOMP_GAME_NAME
extern "C" const char* prime_program_name() { return RECOMP_GAME_NAME; }
#endif

#if defined(_WIN32)
// Test aid (PRIME_PIXELS, aurora's encoding.cpp): Dawn asks D3D12 only whether anything of a draw was seen. The three query calls of
// the command lists are passed on with the exact kind instead, so a count comes back.
#include <d3d12.h>
namespace {
using QueryCall = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT);
using ResolveCall = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*, UINT64);
QueryCall g_begin, g_end;
ResolveCall g_resolve;
D3D12_QUERY_TYPE Exact(D3D12_QUERY_TYPE t) { return t == D3D12_QUERY_TYPE_BINARY_OCCLUSION ? D3D12_QUERY_TYPE_OCCLUSION : t; }
void STDMETHODCALLTYPE BeginExact(ID3D12GraphicsCommandList* l, ID3D12QueryHeap* h, D3D12_QUERY_TYPE t, UINT i) { g_begin(l, h, Exact(t), i); }
void STDMETHODCALLTYPE EndExact(ID3D12GraphicsCommandList* l, ID3D12QueryHeap* h, D3D12_QUERY_TYPE t, UINT i) { g_end(l, h, Exact(t), i); }
void STDMETHODCALLTYPE ResolveExact(ID3D12GraphicsCommandList* l, ID3D12QueryHeap* h, D3D12_QUERY_TYPE t, UINT i, UINT n, ID3D12Resource* r, UINT64 o) {
    g_resolve(l, h, Exact(t), i, n, r, o);
}
} // namespace
void ExactPixelQueries() {
    static bool done = false;
    if (done) return;
    done = true;
    const auto create = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(reinterpret_cast<void*>(GetProcAddress(LoadLibraryW(L"d3d12.dll"), "D3D12CreateDevice")));
    ID3D12Device* device = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    if (create == nullptr || FAILED(create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) ||
        FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
        FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list)))) {
        std::printf("[pixels] exact counting is not possible\n");
        return;
    }
    void** table = *reinterpret_cast<void***>(list);
    DWORD was = 0;
    VirtualProtect(table + 52, 3 * sizeof(void*), PAGE_EXECUTE_READWRITE, &was); // BeginQuery, EndQuery, ResolveQueryData
    g_begin = reinterpret_cast<QueryCall>(table[52]);
    g_end = reinterpret_cast<QueryCall>(table[53]);
    g_resolve = reinterpret_cast<ResolveCall>(table[54]);
    table[52] = reinterpret_cast<void*>(&BeginExact);
    table[53] = reinterpret_cast<void*>(&EndExact);
    table[54] = reinterpret_cast<void*>(&ResolveExact);
    VirtualProtect(table + 52, 3 * sizeof(void*), was, &was);
    std::printf("[pixels] exact counting\n"); // the three objects stay, so does the table
}
#endif
