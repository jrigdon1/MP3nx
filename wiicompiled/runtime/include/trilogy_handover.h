#pragma once
// Starting one of the Trilogy's programs from another. On the console OSExec reboots into the other DOL; what survives is a
// piece of memory the old program names (OSSetSaveRegion) and a restart code. Here every program is an exe of its own in one
// folder (rs5fe_p.exe, rs5mp1_p.exe, ...), so the memory travels in a small file that the new process reads and deletes.
#include <cstdint>
#include <string>

struct CpuContext;

namespace TrilogyHandover {
// Starts `dolName` ("/rs5mp1_p.dol"; empty = this program again) with the memory [saveStart, saveEnd) and ends this process.
[[noreturn]] void Start(const std::string& dolName, uint32_t restartCode, uint32_t saveStart, uint32_t saveEnd);
[[noreturn]] void Close(const char* reason);
// OSExecl(const char* dolName, const char* params, ...).
[[noreturn]] void ExecFromGuest(uint32_t nameAddress, uint32_t saveStart, uint32_t saveEnd);
// Puts what was handed over where the SDK's start-up code looks for it. Called when low memory is set up.
void Install();
// OSGetResetCode's value after a hand-over; 0 at a cold start.
uint32_t ResetCode();
} // namespace TrilogyHandover
