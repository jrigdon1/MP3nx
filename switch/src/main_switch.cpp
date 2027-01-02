// Start-up for the Trilogy's four programs on the Switch (PRIME_PROGRAM: fe, mp1, mp2, mp3). The heap split (__libnx_initheap) follows KartPadNX's main_switch.cpp (GPL-3.0):
// a homebrew loader hands over nearly all memory as heap, which would leave none for guest RAM and the GPU.
// The folder on the card: the Trilogy's, or prime3 for the standalone Prime 3 (switch/gen_runtime.py).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
#if defined(PRIME_STANDALONE)
#define PRIME_TITLE "Metroid Prime 3"
#else
#define PRIME_TITLE "Metroid Prime Trilogy"
#endif
#include "../../wiicompiled/runtime/include/mii_convert.h"
#include <filesystem>
#include <vector>
#include "handover_switch.h"
#include "log_switch.h"
#include "prof_switch.h"
#include "update_switch.h"

void PauseWatchStart();                                  // pause_switch.cpp
void DrawProfileFinish();                                // the same
extern "C" void prime_switch_watch_me(const char* name);

#include <switch.h>
#include "../../wiicompiled/runtime/include/gx_worker.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <reent.h>
#include <string>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

extern "C" {
extern char _start[];
extern char* fake_heap_start;
extern char* fake_heap_end;
void kartpad_sync_clang_tls(void);
int PrimeRuntimeMain(int argc, char** argv);
int kartpad_opt(const char* key, int fallback);

u64 prime_heap_given = 0; // the heap's size as the loader made it, 0: it is still that (see HandoverSwitch::GiveHeapBack)

void __libnx_initheap(void) {
    constexpr u64 kStep = 0x200000, kKeepFree = 1024ull << 20;
    void* addr = nullptr;
    u64 size = 0;
    if (envHasHeapOverride()) {
        addr = envGetHeapOverrideAddr();
        size = envGetHeapOverrideSize();
        u64 region = 0;
        const u64 base = reinterpret_cast<u64>(addr);
        if (size > kKeepFree + 2 * kStep && R_SUCCEEDED(svcGetInfo(&region, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0)) &&
            region != 0 && region <= base) {
            const u64 top = (base + size - kKeepFree) & ~(kStep - 1);
            void* out = nullptr;
            if (top > base + kStep && R_SUCCEEDED(svcSetHeapSize(&out, top - region))) {
                prime_heap_given = (base + size - region + kStep - 1) & ~(kStep - 1);
                size = top - base;
            }
        }
    } else {
        u64 total = 0, used = 0;
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
        const u64 want = (total - used - kStep - kKeepFree) & ~(kStep - 1);
        if (R_SUCCEEDED(svcSetHeapSize(&addr, want))) size = want;
    }
    fake_heap_start = static_cast<char*>(addr);
    fake_heap_end = static_cast<char*>(addr) + size;
}
}

// Threads: the main thread runs the game, alone on core 1; every other thread shares cores 0 and 2 (core 3 is the
// system's). Called by clang_tls_switch.c on each new thread. They keep libnx's priority 0x3B, which is time-sliced.
// Sound threads (the AX mix worker, the audout feeder): a higher priority than the default 0x2C, so shader
// compiles on cores 0 and 2 cannot starve them (build 26: choppy sound when new effects appeared). Light work.
extern "C" void prime_switch_audio_thread(const char* name) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x28);
    prime_switch_watch_me(name);
}

extern "C" void kartpad_thread_default_placement(void) {
    static std::atomic<int> next{0};
    const int core = (next.fetch_add(1) & 1) ? 0 : 2;
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 0b101);
}

namespace {
struct Window { double avg, p95, max, cpu; };
std::mutex g_windowMutex;
Window g_last{};
double g_worstAvg = 0;
int g_windows = 0;

// Docked, the processor can run faster than the system's 1020 MHz: perf.cfg `docked_mhz`, at most 1785. Off unless
// asked for: with 1785 the user's console went down seconds after a docked start (build 13, cause not proven).
// Handheld is never touched, and the earlier speed comes back when the console leaves the dock or the game ends.
class DockedClock {
public:
    void Tick(bool docked) {
        static const unsigned want = std::clamp(kartpad_opt("docked_mhz", 0), 0, 1785) * 1'000'000u;
        std::lock_guard lock(m_mutex);
        if (want == 0 || m_ended) return;
        if (!docked) {
            Restore();
            m_tries = 0;
            return;
        }
        if (m_tries >= 10) return;
        const unsigned now = CpuHz();
        if (now >= want) {
            if (m_before != 0 && ++m_held >= 60) m_tries = 0; // it stays: whatever lowers it later is something new
            return;
        }
        m_held = 0;
        ++m_tries; // the system lowers it after sleep; a clock tool that insists wins in the end
        if (m_before == 0) m_before = now;
        const bool ok = SetCpuHz(want);
        std::printf("[speed] docked: asked for %u MHz (was %u), %s, now %u\n", want / 1'000'000, now / 1'000'000,
                    ok ? "accepted" : "refused", CpuHz() / 1'000'000);
        if (m_tries == 10) std::printf("[speed] docked: not asking again, something else sets the clock\n");
    }
    void End() {
        std::lock_guard lock(m_mutex);
        if (!m_ended) Restore();
        m_ended = true;
    }

private:
    void Restore() {
        if (m_before == 0) return;
        if (CpuHz() > m_before) SetCpuHz(m_before);
        std::printf("[speed] clock put back, now %u MHz\n", CpuHz() / 1'000'000);
        m_before = 0;
        m_held = 0;
    }
    std::mutex m_mutex;
    unsigned m_before = 0; // 0: not changed by us
    int m_tries = 0, m_held = 0;
    bool m_ended = false;
} g_clock;
std::atomic<bool> g_gameEnded{false};

// Keeps the log on the card up to date, and hears from the system: docked or not, closed from the HOME menu.
extern "C" void prime_switch_flush_shader_cache();
extern "C" void prime_switch_heap_report(); // malloc_switch.c
extern "C" void prime_switch_heap_cache_start(int wanted);

void StatusThread() {
    bool open = true;
    for (int quick = 0, heap = 0;;) {
        svcSleepThread(1'000'000'000);
        if (++heap % 5 == 0) prime_switch_heap_report();
        if (quick < 300 && (++quick < 10 || quick % 10 == 0)) { // the first five minutes
            std::printf("[start] %d s, %s, processor %u, graphics %u, memory %u MHz\n", quick,
                        appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld", CpuHz() / 1'000'000,
                        ModuleHz(PcvModuleId_GPU) / 1'000'000, ModuleHz(PcvModuleId_EMC) / 1'000'000);
        }
        if (open && !g_gameEnded) {
            for (int i = 0; i < 8 && open; ++i) open = appletMainLoop(); // one message each
            if (open) {
                g_clock.Tick(appletGetOperationMode() == AppletOperationMode_Console);
            } else {
                g_clock.End();
                std::printf("[switch] closed from the HOME menu\n");
                DrawProfileFinish();
                std::fflush(nullptr);
                prime_switch_flush_shader_cache(); // shaders built since the disc was last quiet (shaders.cpp)
                std::printf("[switch] shader cache written\n");
                LogFlush();
                appletUnlockExit(); // now the system may end the program
            }
        }
        int windows;
        {
            std::lock_guard lock(g_windowMutex);
            windows = g_windows;
        }
        std::fflush(nullptr);
        if (windows > 0) LogGoAsync();
        LogFlush();
    }
}
}

void prime_switch_disc_report(); // runtime/src/switch/disc_read_switch.cpp

extern "C" void prime_switch_frame_window(double avg, double p95, double max, double cpu) {
    prime_switch_disc_report();
    std::printf("[speed] processor %u MHz\n", CpuHz() / 1'000'000);
    std::lock_guard lock(g_windowMutex);
    g_last = {avg, p95, max, cpu};
    if (avg > g_worstAvg) g_worstAvg = avg;
    ++g_windows;
}

extern "C" int prime_switch_handheld() { return appletGetOperationMode() == AppletOperationMode_Handheld; }
// The processor clock, asked of the system at most every two seconds (each ask is a service call).
extern "C" unsigned prime_switch_cpu_mhz() {
    static std::atomic<unsigned> mhz{0};
    static std::atomic<uint64_t> asked{0};
    const uint64_t now = armGetSystemTick();
    if (!mhz.load() || now - asked.load() > armGetSystemTickFreq() * 2) {
        asked = now;
        mhz = CpuHz() / 1'000'000;
    }
    return mhz.load();
}

static constexpr const char* kFolder = "sdmc:/switch/" PRIME_FOLDER;

// The card without Atmosphere's ams.mitm in between. libnx turns its file service session into a domain, so every read
// and write goes through the mitm's threads, and those aborted twice (0xffe, svc result Cancelled) while the game was
// running docked. The mitm hands OpenSdCardFileSystem on to the real service; asked for outside a domain, the file system
// is a session of its own, straight to it. That session is then made a domain, so that all files share it: with a session
// for every file (build 18, `direct_sd` 2) the console froze while the disc's folders were listed. `direct_sd` 0 goes back.
static std::string DirectCard() {
    const int how = kartpad_opt("direct_sd", 1);
    if (how == 0) {
        return "through ams.mitm, as perf.cfg asks";
    }
    Service srv{};
    FsFileSystem card{};
    Result rc = smGetService(&srv, "fsp-srv");
    if (R_SUCCEEDED(rc)) {
        const u64 pid = 0;
        rc = serviceDispatchIn(&srv, 1, pid, .in_send_pid = true); // SetCurrentProcess
        if (R_SUCCEEDED(rc)) rc = serviceDispatch(&srv, 18, .out_num_objects = 1, .out_objects = &card.s); // OpenSdCardFileSystem
        if (R_SUCCEEDED(rc) && how != 2) {
            rc = serviceConvertToDomain(&card.s);
            if (R_FAILED(rc)) serviceClose(&card.s);
        }
        serviceClose(&srv);
    }
    if (R_FAILED(rc)) {
        char text[80];
        std::snprintf(text, sizeof text, "through ams.mitm, no direct way: 0x%x", rc);
        return text;
    }
    // Before this nothing has a file open on the card but the log, which the caller opens afterwards.
    FsFileSystem* old = fsdevGetDeviceFileSystem("sdmc");
    if (old == nullptr) { fsFsClose(&card); return "through ams.mitm, the card is not mounted"; }
    FsFileSystem before = *old;
    *old = card; // fsdev closes it at the end
    fsFsClose(&before);
    return how == 2 ? "straight to the file service, a session for each file" : "straight to the file service, one session";
}

static int Stop(const char* text) {
    consoleInit(nullptr);
    std::printf(PRIME_TITLE "\n\n%s\n\nPress + to exit.\n", text);
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        consoleUpdate(nullptr);
    }
    consoleExit(nullptr);
    return 0;
}

// The console's own Miis for the Mii screen and the save slots: written as the Wii's file each time the game starts, before
// it is read. A file somebody put there from a Wii stays (it lacks our mark). perf.cfg `miis 0` leaves all as it is.
static void WriteMiis() {
    if (kartpad_opt("miis", 1) == 0) return;
    static_assert(sizeof(MiiCharInfo) == sizeof(MiiConvert::CharInfo));
    const std::string folder = "sdmc:/switch/" PRIME_FOLDER "/UserData/NAND/shared2/menu/FaceLib", path = folder + "/RFL_DB.dat";
    if (FILE* old = std::fopen(path.c_str(), "rb")) {
        char mark[sizeof MiiConvert::kMark] = {};
        const bool ours = std::fseek(old, 0x1F1C8, SEEK_SET) == 0 && std::fread(mark, 1, sizeof mark, old) == sizeof mark &&
                          std::memcmp(mark, MiiConvert::kMark, sizeof mark) == 0;
        std::fclose(old);
        if (!ours) {
            std::printf("[mii] RFL_DB.dat is not ours, kept\n");
            return;
        }
    }
    Result rc = miiInitialize(MiiServiceType_User);
    if (R_FAILED(rc)) {
        std::printf("[mii] service: 0x%x\n", rc);
        return;
    }
    std::vector<MiiConvert::CharInfo> miis(MiiConvert::kMost);
    s32 count = 0;
    MiiDatabase database{};
    rc = miiOpenDatabase(&database, MiiSpecialKeyCode_Normal);
    if (R_SUCCEEDED(rc)) {
        rc = miiDatabaseGet1(&database, MiiSourceFlag_Database, reinterpret_cast<MiiCharInfo*>(miis.data()), MiiConvert::kMost, &count);
        miiDatabaseClose(&database);
    }
    miiExit();
    std::printf("[mii] %d on this console, 0x%x\n", static_cast<int>(count), rc);
    for (int i = 0; i < std::min<int>(count, 8); ++i) { // the parts by number, no name: which ones the Wii lacks
        const MiiConvert::CharInfo& m = miis[i];
        std::printf("[mii] %d: girl %d face %d skin %d lines %d/%d hair %d colour %d eyes %d colour %d brows %d nose %d mouth %d colour %d beard %d/%d glasses %d\n",
                    i, m.girl, m.face, m.skin, m.wrinkles, m.makeup, m.hair, m.hairColor, m.eye, m.eyeColor, m.brow, m.nose, m.mouth, m.mouthColor,
                    m.beard, m.mustache, m.glasses);
    }
    if (R_FAILED(rc)) return; // the last file, if there is one, stays
    const std::vector<uint8_t> file = MiiConvert::Database(miis.data(), std::clamp<int>(count, 0, MiiConvert::kMost));
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        const bool whole = std::fwrite(file.data(), 1, file.size(), f) == file.size();
        std::fclose(f);
        if (!whole) std::remove(path.c_str());
        std::printf("[mii] file %s\n", whole ? "written" : "not written, card full?");
    } else {
        std::printf("[mii] cannot write %s\n", path.c_str());
    }
}

// Early constructor: the services and the card are open, no global object is made yet.
__attribute__((constructor(102))) static void SayStarting() { LogStart("services open"); }

int main(int, char**) {
    kartpad_sync_clang_tls();
    LogStart("main");
    HandoverSwitch::RememberMainThread();
    const AppletType type = appletGetAppletType();
    if (type != AppletType_Application && type != AppletType_SystemApplication) {
        return Stop("This needs the whole memory. Start the homebrew menu by holding R\nwhile opening an installed game, then start this again.");
    }
    // After a hand-over the loader could not finish by itself the Trilogy was closed and opened again: straight on to the program it wanted.
    if (std::strcmp(PRIME_PROGRAM, "fe") == 0) {
        const std::string next = HandoverSwitch::Pending();
        if (!next.empty() && next != "fe" && HandoverSwitch::SetNext(next.c_str())) {
            LogStart("straight on to the game that did not start");
            HandoverSwitch::GiveHeapBack();
            return 0;
        }
    } else if (std::strcmp(PRIME_PROGRAM, "prime3") != 0) HandoverSwitch::Pending(); // here it is: nothing left to go on to
    struct stat st {};
    if (stat("sdmc:/switch/" PRIME_FOLDER "/disc/files", &st) != 0) {
        return Stop("The game files are missing. They belong in\nsd:/switch/" PRIME_FOLDER "/disc (see the guide).");
    }
    chdir(kFolder);
    const std::string way = DirectCard(); // before the log is opened
    LogStart("card open");
    // The last eight logs stay as log_1.txt (the newest) to log_8.txt (each program writes its own): starting again after a crash used to erase its log.
    for (int i = 8; i > 0; --i) {
        const std::string to = "sdmc:/switch/" PRIME_FOLDER "/log_" + std::to_string(i) + ".txt";
        const std::string from = i == 1 ? "sdmc:/switch/" PRIME_FOLDER "/log.txt" : "sdmc:/switch/" PRIME_FOLDER "/log_" + std::to_string(i - 1) + ".txt";
        struct stat old {};
        if (stat(from.c_str(), &old) == 0) rename(from.c_str(), to.c_str());
    }
    if (!LogOpen("sdmc:/switch/" PRIME_FOLDER "/log.txt")) {
        return Stop("Cannot write sd:/switch/" PRIME_FOLDER "/log.txt.");
    }
    std::printf("[switch] started, " PRIME_TITLE " build " PRIME_BUILD ", " PRIME_PROGRAM ", program at %p, heap %p..%p (%zu MiB)\n", static_cast<void*>(_start), static_cast<void*>(fake_heap_start), static_cast<void*>(fake_heap_end),
                static_cast<size_t>(fake_heap_end - fake_heap_start) >> 20);
    std::printf("[sd] %s\n", way.c_str());
    if (std::strcmp(PRIME_PROGRAM, "fe") == 0) UpdateSwitch::Recover();
    std::cout.clear();
    std::cerr.clear();
    std::atexit([] { g_clock.End(); });
    appletLockExit(); // closing waits (15 s at most) until the clock is back and the shader cache is written, see StatusThread
    appletSetAutoSleepDisabled(true);  // keep the screen on during the test
    setenv("SDL_VIDEO_DRIVER", "dummy", 1); // SDL only uses these two when asked for by name
    setenv("SDL_AUDIO_DRIVER", "dummy", 1);
    setenv("MKW_PERF_STATS", "1", 1);
    setenv("PRIME_PROGRAM", PRIME_PROGRAM, 1); // a list of drawing states for each program (pipeline_cache.cpp)
    prime_switch_heap_cache_start(kartpad_opt("heap_cache", 1));
    WriteMiis();
    GxWorker::g_overlapFrames = kartpad_opt("gx_overlap", 1) != 0; // the next frame may start while the last is drawn
    if (kartpad_opt("autopilot", 0) != 0) { // test: plays by itself
        setenv("PRIME_AUTOPILOT", "0,-0.28;0.6,-0.28;-0.5,-0.28", 0);
        setenv("PRIME_AUTOPILOT_DELAY", "5", 0);
        setenv("PRIME_LOOK_TRACE", "1", 0);
        setenv("PRIME_PAD_SCRIPT", "sdmc:/switch/" PRIME_FOLDER "/pad_script.txt", 0);
    }
    if (kartpad_opt("test_input", 0) != 0) setenv("PRIME_INPUT_SCRIPT", "sdmc:/switch/" PRIME_FOLDER "/test_input.txt", 0); // test: a written-down controller
    if (kartpad_opt("pad_live", 0) != 0) setenv("PRIME_PAD_LIVE", "sdmc:/switch/" PRIME_FOLDER "/pad_live.txt", 0); // test: the same for the buttons, changeable while it runs
    if (kartpad_opt("disc_trace", 0) != 0) setenv("PRIME_DISC_TRACE", "1", 0); // test: every read of the disc in the log
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 1u << 1);
    std::printf("[start] %s, processor %u, graphics %u, memory %u MHz\n",
                appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld", CpuHz() / 1'000'000,
                ModuleHz(PcvModuleId_GPU) / 1'000'000, ModuleHz(PcvModuleId_EMC) / 1'000'000);
    std::printf("[switch] starting the status thread\n");
    try {
        std::thread(StatusThread).detach();
    } catch (const std::exception& e) {
        std::printf("[switch] no thread: %s\n", e.what());
    }
    std::printf("[switch] status thread running, starting the game\n");
    char name[] = PRIME_PROGRAM;
    char* args[] = {name, nullptr};
    // Not on the main thread: its stack is only 1 MiB and the game's start-up overran it. New threads get 8 MiB.
    static std::atomic<int> code{-1};
    static std::atomic<bool> ended{false};
    std::thread([&] {
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 1u << 1);
        prime_switch_watch_me("game");
        PauseWatchStart();
        code = PrimeRuntimeMain(1, args);
        ended = true;
    }).detach();
    while (!ended && !HandoverSwitch::Requested()) svcSleepThread(20'000'000);
    if (!ended) { // on to another of the four programs
        g_gameEnded = true;
        g_clock.End();
        prime_switch_flush_shader_cache();
        const bool ready = HandoverSwitch::Leave();
        appletUnlockExit();
        if (ready) HandoverSwitch::GiveHeapBack();
        if (ready) LogStart("closing the services");
        // The next program must start like the first one: libnx never sets this register, so ours would point into a program that is gone.
        if (ready) __asm__ volatile("msr tpidr_el0, xzr");
        if (ready) _exit(0); // to the loader, which starts the next one
        HandoverSwitch::SayStartAgain();
        return 0;
    }
    g_gameEnded = true;
    g_clock.End();
    std::printf("[switch] the game ended with code %d\n", code.load());
    std::fflush(nullptr);
    LogFlush();
    appletUnlockExit();
    while (appletMainLoop()) svcSleepThread(100'000'000);
    return code;
}
