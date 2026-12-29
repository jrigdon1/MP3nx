// What switch/deko (KartPadNX's deko3d layer) expects from the program around it.
// The folder on the card: the Trilogy's, or prime3 for the standalone Prime 3 (switch/gen_runtime.py).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
#include "log_switch.h"

#include <switch.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

extern "C" const char kartpad_build_stamp[] = "prime3 " __DATE__ " " __TIME__;

// The shader compiler's thread: the two cores the game does not use, at the lowest priority.
extern "C" int kartpad_thread_apply(int, int) {
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 0b101);
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
    return 0;
}

// Optional settings, one "name number" a line in sd:/switch/primetrilogy/perf.cfg (the names are in switch/deko).
extern "C" int kartpad_opt(const char* key, int fallback) {
    static const std::map<std::string, int> options = [] {
        std::map<std::string, int> m;
        if (FILE* f = std::fopen("sdmc:/switch/" PRIME_FOLDER "/perf.cfg", "r")) {
            char name[64], line[160];
            int value;
            while (std::fgets(line, sizeof line, f))
                if (line[0] != '#' && std::sscanf(line, "%63s %d", name, &value) == 2) m[name] = value;
            std::fclose(f);
        }
        return m;
    }();
    const auto it = options.find(key);
    return it == options.end() ? fallback : it->second;
}
