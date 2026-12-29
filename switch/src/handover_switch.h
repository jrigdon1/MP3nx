#pragma once
#include <string>
// From one Trilogy program to the next on the console: handover_switch.cpp
namespace HandoverSwitch {
void RememberMainThread();
[[noreturn]] void Request(const char* program); // "fe", "mp1", "mp2", "mp3"
bool Requested();
bool SetNext(const char* program);
std::string Pending();
bool Leave();
void GiveHeapBack(); // last thing before the loader
void SayStartAgain(); // after a Leave that failed
}
extern "C" void prime_log_raw(const char* text, unsigned long length);
