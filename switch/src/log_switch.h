#pragma once
bool LogOpen(const char* path);
void LogGoAsync();
void LogFlush();
void LogUnlockAfterThreads(); // hand-over: no other thread runs any more
void LogStart(const char* text, bool fresh = false); // a line in start.txt, with or without an open log
void LogClose();               // hand-over: the next program renames the file
