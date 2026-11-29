/* Pokemon Coop: the partner seen on the map in the third generation games, and a test lab.
 *
 * POKECOOP_GBA_MODE=host|join, POKECOOP_GBA_CODE=<room>, POKECOOP_GBA_CODEFILE=<file where the host
 * publishes its code>, POKECOOP_GBA_NAME=<name>, POKECOOP_GBA_LOG=<log file>.
 * GBA_LAB=<dir> drives the emulator from <dir>/cmd.txt (test lab), GBA_GHOST=dx,dy shows a fake
 * partner a few tiles away.
 */
#pragma once

#include <cstdint>
#include <string>

struct mCore;

namespace GbaCoop {

// Every frame, from the emulation thread, before the image is shown: the partner is drawn in it.
void frame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride);

// The interface's keys (updateKeys): what the game may see of them (the roulette mod keeps
// them while it is open, and Select while it may be the start of a long press).
uint32_t gameKeys(uint32_t keys);
// A mod wants the keys (POKECOOP_MODS).
bool modsOn();

// Keys the test lab holds down.
uint32_t labKeys();
// The test lab asks for the emulation at full speed.
bool labFast();
bool labEnabled();

// Test lab: the roulette mod.
std::string rouletteDebug();
void rouletteForce(int number);

}
