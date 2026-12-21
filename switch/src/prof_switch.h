#pragma once
void ProfSpeedChecks();             // run on the game's core before the game starts
void ProfStart(unsigned gameThread); // thread handle of the game thread
void ProfWindow(double cpuMs);       // every 240 frames: decides whether the samples count as "level" or "other"
int ProfPercent();                   // progress of the level samples; 100 = the result is in the log
unsigned CpuHz();
unsigned ModuleHz(int module); // a PcvModuleId; 0: not known
bool SetCpuHz(unsigned hz);
