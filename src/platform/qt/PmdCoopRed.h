/* Pokemon Coop: Pokemon Mystery Dungeon, Red Rescue Team (GBA, Europe, code B24P).
 *
 * In the base, the village and the dungeons:
 *  - reads where the hero is (dungeon id and floor, pixel position; or the ground map and position),
 *  - captures the hero's look as the game draws it (its OAM pieces, tiles and palette) and sends it: each
 *    friend is drawn with HIS species, whatever it is,
 *  - draws the friends over the picture where they are relative to the hero, with their name, but only
 *    while the hero walks free (no message window or menu open),
 *  - imposes the host's floor seed: when a run starts, the dungeon's pre-seed (gDungeonRngPreseedState)
 *    is replaced by one derived from the host's seed and the dungeon, so every floor of the run is the
 *    same for all the players of the room.  Nothing is written in the save.
 * Addresses are those of the European ROM, checked in the lab (docs/pmd/rouge.md).  The network is
 * GbaCoop's: one more kind of frame (kPmd) through the same relay and room.
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, either version 2
 * of the License, or (at your option) any later version.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

struct mCore;

namespace PmdRed {

// The game is Red Rescue Team (EU, B24P).
bool isRed(mCore* core);

// Once the room is set up: our name, and whether we are its host (the host chooses the floor seed).
void configure(const std::string& name, bool host);

// Every frame, from the emulation thread, before the image is shown.
void frame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride);

// The network thread: what to say now (a kPmd frame's data; empty: nothing), what came in, who left, someone joined
// (say everything again).
bool outgoing(std::string& blob);
void receive(int seat, const std::string& data);
void left(int seat);
void resend();
// The link to the room is up or down (nobody to be seen when it is down).
void linkChanged(bool up);

// Draws a text at the pixel x, y of the screen; set by the emulator (its own font).
extern std::function<void(int x, int y, const std::string& text)> drawText;

// Test lab: pmd | pmdseed <hex> | pmdcapture <x0> <x1> | pmdghost <dx> <dy> | pmdoff.  false: not mine.
bool lab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out);

}
