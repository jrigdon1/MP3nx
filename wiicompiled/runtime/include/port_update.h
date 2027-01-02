#pragma once
// "Check for Update" in the Trilogy menu (Extras, in place of "Configure WiiConnect24"): fetches new versions from
// GitHub as patches for the player's own programs (online_update/make_update.py), or, with an update.cfg on the card, the files that
// differ from the user's own PC over the home network (pc_update/trilogy_update.py).
// The Switch's side is switch/src/update_switch.cpp; the PC build has none. Drawn as a page of the port's options screen.
#include <cstdint>
#include <string>

namespace PortUpdate {
enum class State { Searching, Comparing, Offer, Loading, UpToDate, Done, Failed };
struct Shown { State state; char text[200]; char detail[200]; float part; }; // part: how much is done, 0 to 1, below 0: no bar
bool Exists();
void Begin();        // looks for the PC and compares the files; changes nothing
void Accept();       // after Offer: loads, checks and puts them in place
void Stop();         // gives up what is running; files already on the card stay as they were
bool Busy();         // the worker is still there
Shown Get();
std::string NewVersion(); // of the offer, and how much has to be loaded
float NewMegabytes();
bool Connected();    // is the console on the internet at all
}
