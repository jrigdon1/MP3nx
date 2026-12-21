// Leaving the game: restart, return to the Wii Menu, power off.
//
// The main loop (0x802ED6C4) ends in one of three OS calls. Each first runs the SDK's shutdown functions
// (__OSShutdownDevices, 0x804E53C0) and repeats until all of them agree. The WiiConnect24 one (0x80556424) waits for
// an IOS callback to its "NWC24iRequestShutdown", which is never delivered inside that loop, so the game froze on
// Reset. The steps after it reload the disc's executable or a system title, which do not exist here either, so the
// whole calls are replaced: a restart starts the program again, the other two close it.
// Saves are safe: the save manager has finished its NAND writes before the main loop gets here.
#define RECOMP_GAME_NATIVE_SOURCE 1 // before any include: without it nothing here is registered
#include "memory.h"
#include "hle_stubs.h"
#include "ppc_runtime.h"
#include "runtime_log.h"
#include "aurora_events.h"

#include <cstdio>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#endif

namespace {

// Starts this program again with the same arguments and folder. It gets no output handles, so it logs to its own
// UserData/Logs folder: this process's redirected output does not survive it.
bool StartAgain()
{
#if defined(_WIN32)
    std::wstring command = GetCommandLineW();
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0])));
    if (length == 0 || length >= sizeof(path) / sizeof(path[0])) return false;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    SetStdHandle(STD_INPUT_HANDLE, nullptr);
    SetStdHandle(STD_OUTPUT_HANDLE, nullptr);
    SetStdHandle(STD_ERROR_HANDLE, nullptr);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    return false;
#endif
}

// The game runs on a fiber, where exit() ends in std::terminate; this is the way out a closed window takes.
[[noreturn]] void Leave()
{
    std::fflush(stderr);
    ExitForAuroraWindowClose();
}

} // namespace

extern "C" void Prime3_OSRestart_804e57c4()
{
    // Everything the new copy reads or takes over must be finished first: saves, window place, controller layout.
    NandCommit::WaitForPendingCommits();
    WindowPlacementPersistence::Flush(true);
    settings_overlay::ReleaseControllers();
    SteamInputLayout::Release();
    const bool started = StartAgain();
    RT_LOGF(RT_TAG_OS, "OSRestart: %s\n", started ? "starting the game again" : "could not start again, closing");
    Leave();
}
PPC_NATIVE_OVERRIDE_VOID(804E57C4, Prime3_OSRestart_804e57c4, (), ());

extern "C" void Prime3_OSReturnToMenu_804e5850()
{
    RT_LOGF(RT_TAG_OS, "OSReturnToMenu: closing\n");
    Leave();
}
PPC_NATIVE_OVERRIDE_VOID(804E5850, Prime3_OSReturnToMenu_804e5850, (), ());

extern "C" void Prime3_OSShutdownSystem_804e55f8()
{
    RT_LOGF(RT_TAG_OS, "OSShutdownSystem: closing\n");
    Leave();
}
PPC_NATIVE_OVERRIDE_VOID(804E55F8, Prime3_OSShutdownSystem_804e55f8, (), ());
