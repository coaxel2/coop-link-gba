/* Pokemon Coop for mGBA: see GbaCoop.h. */
#include "GbaCoop.h"
#include "CoopBlackjack.h"
#include "CoopLook.h"
#include "CoopRescue.h"
#include "CoopNotice.h"
#include "CoopRoulette.h"
#include "CoopNuzlocke.h"
#include "CoopTrade.h"
#include "PmdCoopRed.h"

#include <mgba/core/core.h>
#include <mgba/core/serialize.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gb/io.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <mgba-util/vfs.h>

#include <QApplication>
#include <QKeyEvent>
#include <QMetaObject>
#include <QWidget>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <random>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace GbaCoop {

namespace {

// ---------------------------------------------------------------------------
// Test lab: <dir>/cmd.txt ("id N", then one command per line), <dir>/out.txt
// ---------------------------------------------------------------------------

// The Soul Link and level cap mods' lab commands (below, with the mods).
bool nuzlockeLab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out);
// The co-op's drawing: what covers the other players (see Screen).
bool screenLab(const std::string& op, std::istringstream& args, std::vector<std::string>& out);
// The player's look (CoopLook.h).
bool lookLab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out);
// The menu between two players (below, with the mods).
bool tradeLab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out);
// The Game Boy games' mods (CoopGbMods.h).
namespace gbmods {
bool labOp(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out);
}

struct Lab {
	bool checked = false;
	bool on = false;
	std::string dir;
	long lastId = 0, curId = 0;
	std::vector<std::string> prog;
	size_t pc = 0;
	std::vector<std::string> out;
	uint32_t frame = 0;
	uint32_t pressKeys = 0;
	int pressLeft = 0;
	uint32_t heldKeys = 0;
	int waitLeft = 0;
	bool fast = false;
};
Lab lab;

std::string labPath(const std::string& file) {
	return lab.dir + "/" + file;
}

int keyBit(const std::string& k) {
	static const char* const names[] = { "A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L" };
	for (int i = 0; i < 10; ++i) {
		if (k == names[i]) {
			return i;
		}
	}
	return -1;
}

void labFinish(const char* status) {
	std::ostringstream s;
	s << "id " << lab.curId << " " << status << " frame=" << lab.frame << "\n";
	for (const std::string& l : lab.out) {
		s << l << "\n";
	}
	const std::string tmp = labPath("out.txt.tmp");
	if (FILE* f = fopen(tmp.c_str(), "wb")) {
		const std::string text = s.str();
		fwrite(text.data(), 1, text.size(), f);
		fclose(f);
		remove(labPath("out.txt").c_str());
		rename(tmp.c_str(), labPath("out.txt").c_str());
	}
	lab.out.clear();
	lab.prog.clear();
	lab.pc = 0;
}

void labPoll() {
	std::ifstream in(labPath("cmd.txt"), std::ios::binary);
	std::string line;
	long id = 0;
	if (!in || !std::getline(in, line) || sscanf(line.c_str(), "id %ld", &id) != 1 || id <= lab.lastId) {
		return;
	}
	lab.lastId = lab.curId = id;
	lab.prog.clear();
	lab.pc = 0;
	lab.out.clear();
	while (std::getline(in, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
			line.pop_back();
		}
		if (!line.empty() && line[0] != '#') {
			lab.prog.push_back(line);
		}
	}
}

void writeShot(const std::string& file, const uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	FILE* f = fopen(file.c_str(), "wb");
	if (!f) {
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", width, height);
	std::vector<unsigned char> row(width * 3);
	for (unsigned y = 0; y < height; ++y) {
		for (unsigned x = 0; x < width; ++x) {
			const uint32_t c = pixels[y * stride + x];
			row[x * 3] = c & 0xFF;
			row[x * 3 + 1] = (c >> 8) & 0xFF;
			row[x * 3 + 2] = (c >> 16) & 0xFF;
		}
		fwrite(row.data(), 1, row.size(), f);
	}
	fclose(f);
}

void labStep(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	while (lab.pc < lab.prog.size()) {
		if (lab.pressLeft || lab.waitLeft) {
			return;
		}
		std::istringstream cmd(lab.prog[lab.pc++]);
		std::string op;
		cmd >> op;
		if (op == "press" || op == "hold") {
			std::string keys, k;
			int n = 1;
			cmd >> keys >> n;
			std::stringstream ks(keys);
			uint32_t mask = 0;
			while (std::getline(ks, k, ',')) {
				const int b = keyBit(k);
				if (b < 0) {
					lab.out.push_back("touche inconnue " + k);
					labFinish("error");
					return;
				}
				mask |= 1u << b;
			}
			if (op == "hold") {
				lab.heldKeys = mask;
			} else {
				lab.pressKeys = mask;
				lab.pressLeft = n;
			}
		} else if (op == "qtdown" || op == "qtup") {
			// qtdown/qtup <key>: a real Qt key event (the letter, or 0x<Qt::Key code>) sent to the
			// window, so that the keyboard map of the player's config.ini is what is tested.
			std::string name;
			cmd >> name;
			int code = 0;
			if (name.size() == 1) {
				code = toupper(static_cast<unsigned char>(name[0]));
			} else {
				code = static_cast<int>(strtol(name.c_str(), nullptr, 0));
			}
			if (!code) {
				lab.out.push_back("touche Qt inconnue " + name);
				labFinish("error");
				return;
			}
			const QEvent::Type type = op == "qtdown" ? QEvent::KeyPress : QEvent::KeyRelease;
			QMetaObject::invokeMethod(qApp, [code, type]() {
				for (QWidget* w : QApplication::topLevelWidgets()) {
					if (w->isWindow() && !strcmp(w->metaObject()->className(), "QGBA::Window")) {
						QKeyEvent ev(type, code, Qt::NoModifier);
						QApplication::sendEvent(w, &ev);
					}
				}
			}, Qt::QueuedConnection);
		} else if (op == "release") {
			lab.heldKeys = 0;
		} else if (op == "wait") {
			cmd >> lab.waitLeft;
		} else if (op == "fast") {
			std::string v;
			cmd >> v;
			lab.fast = v == "on";
		} else if (op == "peek") {
			// peek <addr hex> <count> <size 1|2|4>
			uint32_t addr = 0;
			int n = 1, size = 4;
			cmd >> std::hex >> addr >> std::dec >> n >> size;
			std::ostringstream s;
			s << std::hex;
			for (int i = 0; i < n; ++i) {
				const uint32_t a = addr + i * size;
				s << (size == 1 ? core->busRead8(core, a) : size == 2 ? core->busRead16(core, a) : core->busRead32(core, a)) << " ";
			}
			lab.out.push_back(s.str());
		} else if (op == "poke") {
			// poke <addr hex> <value hex> <size 1|2|4>
			uint32_t addr = 0, value = 0;
			int size = 4;
			cmd >> std::hex >> addr >> value >> std::dec >> size;
			if (size == 1) {
				core->busWrite8(core, addr, value);
			} else if (size == 2) {
				core->busWrite16(core, addr, value);
			} else {
				core->busWrite32(core, addr, value);
			}
		} else if (op == "dump") {
			// dump <addr hex> <len hex> <file>
			uint32_t addr = 0, len = 0;
			std::string file;
			cmd >> std::hex >> addr >> len >> std::dec >> file;
			if (FILE* f = fopen(labPath(file).c_str(), "wb")) {
				for (uint32_t a = addr; a < addr + len; ++a) {
					const unsigned char b = core->busRead8(core, a);
					fwrite(&b, 1, 1, f);
				}
				fclose(f);
			}
		} else if (op == "write") {
			// write <addr hex> <file>: the file's bytes into memory (a party made for a test...)
			uint32_t addr = 0;
			std::string file;
			cmd >> std::hex >> addr >> std::dec >> file;
			if (FILE* f = fopen(labPath(file).c_str(), "rb")) {
				int c;
				while ((c = fgetc(f)) != EOF) {
					core->busWrite8(core, addr++, uint8_t(c));
				}
				fclose(f);
			} else {
				lab.out.push_back("write: fichier introuvable " + file);
			}
		} else if (op == "shot") {
			std::string file;
			cmd >> file;
			writeShot(labPath(file), pixels, width, height, stride);
		} else if (op == "save" || op == "load") {
			std::string file;
			cmd >> file;
			const std::string path = labPath(file);
			struct VFile* vf = VFileOpen(path.c_str(), op == "save" ? O_CREAT | O_TRUNC | O_RDWR : O_RDONLY);
			bool ok = false;
			if (vf) {
				ok = op == "save" ? mCoreSaveStateNamed(core, vf, SAVESTATE_SAVEDATA | SAVESTATE_RTC)
				                  : mCoreLoadStateNamed(core, vf, SAVESTATE_RTC);
				vf->close(vf);
			}
			lab.out.push_back(op + (ok ? " ok" : " echec"));
			lab.waitLeft = 2;
		} else if (op == "cpu") {
			// cpu : the registers (where a frozen game is stuck)
			const ARMCore* arm = static_cast<const ARMCore*>(core->cpu);
			std::ostringstream o;
			o << std::hex;
			for (int r = 0; r < 16; ++r) {
				o << "r" << std::dec << r << std::hex << "=" << arm->gprs[r] << " ";
			}
			o << "halted=" << arm->halted;
			lab.out.push_back(o.str());
		} else if (op == "roulette") {
			lab.out.push_back(GbaCoop::rouletteDebug());
		} else if (op == "roulettenext") {
			int n = -1;
			cmd >> n;
			GbaCoop::rouletteForce(n);
		} else if (nuzlockeLab(core, op, cmd, lab.out)) {
		} else if (screenLab(op, cmd, lab.out)) {
		} else if (lookLab(core, op, cmd, lab.out)) {
		} else if (tradeLab(core, op, cmd, lab.out)) {
		} else if (gbmods::labOp(core, op, cmd, lab.out)) {
		} else if (PmdRed::lab(core, op, cmd, lab.out)) {
		} else if (op == "log") {
			std::string rest;
			std::getline(cmd, rest);
			lab.out.push_back(rest);
		} else {
			lab.out.push_back("commande inconnue " + op);
			labFinish("error");
			return;
		}
	}
	if (!lab.prog.empty() && lab.pc >= lab.prog.size() && !lab.pressLeft && !lab.waitLeft) {
		labFinish("ok");
	}
}

void labFrame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	if (!lab.checked) {
		lab.checked = true;
		if (const char* d = getenv("GBA_LAB")) {
			lab.dir = d;
			lab.on = !lab.dir.empty();
		}
	}
	if (!lab.on) {
		return;
	}
	++lab.frame;
	if (lab.pressLeft) {
		--lab.pressLeft;
	}
	if (lab.waitLeft) {
		--lab.waitLeft;
	}
	if (lab.prog.empty() && lab.frame % 10 == 0) {
		labPoll();
	}
	labStep(core, pixels, width, height, stride);
	// The lab paces the emulation itself, at the GBA's 59.73 frames a second (its scripts turn the
	// audio sync off: a sound card that stops taking the sound would freeze the emulation), unless
	// told to go fast.
	if (!lab.fast) {
		using Clock = std::chrono::steady_clock;
		static Clock::time_point next = Clock::now();
		next += std::chrono::microseconds(16743);
		const Clock::time_point now = Clock::now();
		if (next > now) {
			std::this_thread::sleep_until(next);
		} else if (now - next > std::chrono::milliseconds(200)) {
			next = now;
		}
	}
	if (lab.frame % 60 == 0) {
		if (FILE* f = fopen(labPath("status.txt").c_str(), "w")) {
			fprintf(f, "frame=%u pc=%zu/%zu\n", lab.frame, lab.pc, lab.prog.size());
			fclose(f);
		}
	}
}


// ---------------------------------------------------------------------------
// The partner on the map: Emerald, Fire Red and Leaf Green
// ---------------------------------------------------------------------------

// Where the game keeps what is needed, by version (the French ones were checked in the lab;
// they match the decompiled English games).
struct Game {
	const char* code;          // first 3 letters of the game code
	uint32_t objectEvents;     // gObjectEvents: 16 of 0x24 bytes
	uint32_t saveBlock1Ptr;    // gSaveBlock1Ptr: the map is at +4 (group, number).  The game moves its save blocks each
	                           // time the map is loaded again (back from the bag, the trainer card...): only these
	                           // pointers follow them.  French Fire Red and Leaf Green: 0x03004F58 and 0x03004F5C, found
	                           // in the lab (0x03005300 holds the save sectors' table, right only just after loading)
	uint32_t sprites;          // gSprites: 0x44 bytes each
	uint32_t coordOffset;      // gSpriteCoordOffsetX, then Y: where the sprites are drawn from (a small room is centred)
	uint32_t mapHeader;        // gMapHeader: the current map, its place (mapsec) at +0x14
	uint32_t placeNames;       // in the ROM: the places' names
	int placeStride;           // 8: Emerald's region map entries (the name at +4); 4: a list of names
	int firstPlace;            // the mapsec of the list's first name
	uint32_t paletteUnfaded;   // gPlttBufferUnfaded: the palettes before a fade (the sprites' from +0x200),
	                           // gPlttBufferFaded 0x400 after it
	uint32_t saveBlock2Ptr;    // gSaveBlock2Ptr: the player's sex at +8 (not always right after gSaveBlock1Ptr)
	uint32_t playerAvatar;     // gPlayerAvatar: its state flags at +0, the state to draw again at +1, the sex at +7
	uint16_t outfit[2];        // the palette indices of the hero's clothes, boy and girl (checked in the lab)
	uint32_t lockControls;     // sLockFieldControls: 1 while a script, a dialogue or a menu holds the player (found in the lab)
	uint32_t coordOffsetY = 0; // gSpriteCoordOffsetY when it is not right after X (Ruby, Sapphire)
	uint8_t world = 0;         // the maps' numbering (myWorld): 0 = from the code, Emerald 1, Fire Red and Leaf Green 2
};
const Game kGames[] = {
	{ "BPE", 0x02037350, 0x03005D8C, 0x02020630, 0x02021BBC, 0x02037318, 0x085A5ADC + 4, 8, 0, 0x02037714, 0x03005D90, 0x02037590,
	  { 0x3DE0, 0x3C60 }, 0x03000F2C },   // Brendan: navy, green and red; May: shorts, bandana and top (not her hair)
	{ "BPR", 0x02036E38, 0x03004F58, 0x0202063C, 0x02021BC8, 0x02036DFC, 0x083EA268, 4, 0x58, 0x020371F8, 0x03004F5C, 0x02037078,
	  { 0x78E0, 0x78E0 }, 0x03000F9C },   // one palette for both heroes: blues, reds and yellows
	{ "BPG", 0x02036E38, 0x03004F58, 0x0202063C, 0x02021BC8, 0x02036DFC, 0x083EA0A4, 4, 0x58, 0x020371F8, 0x03004F5C, 0x02037078,
	  { 0x78E0, 0x78E0 }, 0x03000F9C },
	// Ruby and Sapphire (French, measured in the lab; EWRAM as in pret/pokeruby, the IWRAM 0x10
	// further than the English games, as in the German ones): no pointer, the save blocks stay
	// put; gObjectEvents in IWRAM; gSpriteCoordOffsetY away from X.
	{ "AXV", 0x030048B0, 0x02025734, 0x02020004, 0x030024D0, 0x0202E828, 0x083EF168 + 4, 8, 0, 0x0202EAC8, 0x02024EA4, 0x0202E858,
	  { 0x3DE0, 0x3C60 }, 0x030006A4, 0x030027E0, 3 },
	{ "AXP", 0x030048B0, 0x02025734, 0x02020004, 0x030024D0, 0x0202E828, 0x083EEC98 + 4, 8, 0, 0x0202EAC8, 0x02024EA4, 0x0202E858,
	  { 0x3DE0, 0x3C60 }, 0x030006A4, 0x030027E0, 3 },
};

// The Game Boy and Game Boy Color games (French versions, measured in the lab on 2026-11-11;
// pret's English symbols + 5 for Red, Blue and Yellow, the same as the English ones for Gold,
// Silver and Crystal).  Told apart by their header: the title, else its 4-letter code, and the
// global checksum for Red and Blue (their header is the English one's).
struct GbGame {
	const char* title;         // at 0x134
	uint16_t checksum;         // the global checksum at 0x14E, 0: any
	int gen;
	uint16_t mapGroup;         // 0: one group (generation 1)
	uint16_t mapNum, yCoord, xCoord;
	uint16_t battle;           // wIsInBattle / wBattleMode: not 0 in a battle
	uint8_t world;             // myWorld: the same maps for the same number
	uint16_t busy;             // wJoyIgnore (generation 1) / wScriptRunning (2): 0 when the player is free
	uint16_t tilemap;          // wTileMap: the screen's tiles, 20 x 18 (a box's corners are tiles 0x79 to 0x7E)
	uint16_t direction;        // wPlayerDirection
	uint16_t partyCount;       // wPartyCount, then the species list, the records, their trainers', their nicknames
	uint16_t partyMons, partyOT, partyNicks;
	uint8_t monSize, levelAt, hpAt;
};
const GbGame kGbGames[] = {
	{ "POKEMON RED", 0x7AFC, 1, 0, 0xD363, 0xD366, 0xD367, 0xD05C, 4, 0xCD6B, 0xC3A0, 0xD52F, 0xD168, 0xD170, 0xD278, 0xD2BA, 44, 0x21, 1 },
	{ "POKEMON BLUE", 0x56A4, 1, 0, 0xD363, 0xD366, 0xD367, 0xD05C, 4, 0xCD6B, 0xC3A0, 0xD52F, 0xD168, 0xD170, 0xD278, 0xD2BA, 44, 0x21, 1 },
	{ "POKEMON YELAPSF", 0, 1, 0, 0xD362, 0xD365, 0xD366, 0xD05B, 4, 0xCD6B, 0xC3A0, 0xD52E, 0xD167, 0xD16F, 0xD277, 0xD2B9, 44, 0x21, 1 },
	{ "POKEMON_GLDAAUF", 0, 2, 0xDA00, 0xDA01, 0xDA02, 0xDA03, 0xD116, 5, 0xD15F, 0xC4A0, 0xD205, 0xDA22, 0xDA2A, 0xDB4A, 0xDB8C, 48, 0x1F, 0x22 },
	{ "POKEMON_SLVAAXF", 0, 2, 0xDA00, 0xDA01, 0xDA02, 0xDA03, 0xD116, 5, 0xD15F, 0xC4A0, 0xD205, 0xDA22, 0xDA2A, 0xDB4A, 0xDB8C, 48, 0x1F, 0x22 },
	{ "PM_CRYSTAL", 0, 2, 0xDCB5, 0xDCB6, 0xDCB7, 0xDCB8, 0xD22D, 6, 0xD438, 0xC4A0, 0xD4DE, 0xDCD7, 0xDCDF, 0xDDFF, 0xDE41, 48, 0x1F, 0x22 },
};

// One message each time something changes, and every second: where a player is and what they
// look like.
struct Wire {
	char magic[2];             // 'G', '3'
	uint8_t mapGroup, mapNum;
	int32_t x, y;              // in pixels on the map: tile * 16, while walking too
	int16_t x2, y2;            // the sprite's own offset (a jump, a bike's bounce)
	int8_t cornerX, cornerY;   // from the sprite's centre to its corner
	uint8_t width, height;
	uint8_t hflip, visible, nameLen, place;   // place: the map section (a town, a route...)
	char name[16];
	uint32_t look;             // a hash of the picture below: sent again when it changes
};
static_assert(sizeof(Wire) == 44, "wire");
// The picture, when it changes: u8 width, u8 height, u16 0, palette (16 colours), the 4 bits per
// pixel tiles of the sprite as the game has them in video memory.
// The Soul Link mod: what CoopNuzlocke::Engine::outgoing() gives.

const char kRelayHost[] = "193.122.236.144";
constexpr int kRelayPort = 7833;
// 42: up to 8 players, every frame says whose it is; the relay refuses an older mod in the same
// room, whose stream reader would stop at a frame it does not know.  43: the menu between two
// players (kTrade).
constexpr int kWireVersion = 44;

// A room holds up to 8 players: the host (seat 0) and up to 7 joiners (seats 1 to 7), each one
// linked to the host through the relay.  The host passes on what each player says to the others.
// Every frame: 'C', '3', u8 seat of the player it is about, u8 kind, u16 size, then size bytes.  A
// joiner writes 0xFF as its seat: the host knows it by the connection.
constexpr int kSeats = 8;
constexpr size_t kFrameHead = 6;
enum : uint8_t {
	kPos = 1,       // a Wire
	kLook = 2,      // the picture
	kSoul = 3,      // the Soul Link
	kLeft = 4,      // the player of that seat is gone (no data)
	kWelcome = 5,   // to a new joiner: its seat (one byte)
	kJoined = 6,    // someone new came in: send the picture and the Soul Link again (no data)
	kTrade = 7,     // the menu between two players: a CoopTrade message (it says whom it is for)
	kMail = 8,      // a joiner to the host: the code of its mailbox room (see mailboxThread), not relayed
	kPmd = 9,       // Pokemon Mystery Dungeon Red Rescue Team: PmdRed's message (where, look, host's seed)
	kRescue = 10,   // the host to a new joiner: "first code:secret", the key of the fallback channel (CoopRescue.h)
	kBeat = 11,     // every 2 s, both ways, no data: "still here" (older versions ignore it, see Link::quiet)
};

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
void closeSocket(Socket s) { closesocket(s); }
bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
int lastErr() { return WSAGetLastError(); }
void setNonBlocking(Socket s) {
	u_long on = 1;
	ioctlsocket(s, FIONBIO, &on);
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void closeSocket(Socket s) { close(s); }
bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
int lastErr() { return errno; }
void setNonBlocking(Socket s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#endif

struct Look {
	uint8_t width = 0, height = 0;
	uint16_t palette[16] = {};
	std::vector<uint8_t> tiles;
};

// What came from one seat, waiting for the emulation thread.
struct Inbox {
	Wire wire{};
	bool wireFresh = false;
	std::vector<uint8_t> look;
	bool lookFresh = false;
	bool left = false;
};

// Another player, as the emulation thread shows them.
// The bubble over each seat's player now (CoopTrade::Session::emoteOf), copied each frame where
// the session is (under rm.lock) for the drawing.
std::atomic<int> gEmotes[kSeats];

struct Partner {
	bool known = false;
	Wire wire{};
	Look look;
	float shownX = 0, shownY = 0;
	uint32_t seenMs = 0;       // when their last position came (a fast-forward runs many frames a second)
};

struct Coop {
	bool checked = false;
	const Game* game = nullptr;
	const GbGame* gb = nullptr;    // a Game Boy game instead
	// Game Boy: the screen scrolls, the hero stays in the middle.  The scroll added up since the
	// map came, and the last registers.
	int gbScrollX = 0, gbScrollY = 0;
	uint8_t gbScx = 0, gbScy = 0;
	int gbStill = 0;
	bool online = false;
	bool pmd = false;          // Mystery Dungeon Red Rescue Team (PmdCoopRed.cpp)
	std::vector<std::pair<int, int>> ghosts;   // test lab: fake players, tiles away
	std::string mode, code, codeFile, name;
	FILE* log = nullptr;
	std::string lastLog;
	uint32_t frame = 0;

	// Where the map is, for the player's sprite: its tile times 16 minus its sprite's x.
	bool anchored = false;
	int anchorX = 0, anchorY = 0;
	int lastGroup = -1, lastNum = -1;

	std::mutex lock;           // shared with the network thread
	Wire out{};
	bool outDirty = false;
	std::vector<uint8_t> lookOut;
	bool lookDirty = false;
	uint32_t lookSent = 0;
	Inbox inbox[kSeats];
	bool linkUp = false;       // the host has a joiner, or the joiner is with its host
	int seat = 0;              // ours: the host is 0, a joiner learns its own
	std::string roomCode;
	// A host that loses the relay comes back with a new room code (the relay keeps no room without
	// its host).  Each joiner keeps a room of its own, its mailbox, and gives the host its code; the
	// host back with a new code drops it in every mailbox it knows, and the joiners join it.
	std::string mailCode;                  // a joiner: its mailbox's code, once the relay gave it
	std::vector<std::string> mailCodes;    // the host: the joiners' mailboxes
	// The fallback channel when host and joiners lose the relay together (no mailbox survives): the host
	// drops its new code on the project's server under "first code:secret"; a joiner that cannot find the
	// room asks there every few seconds.
	std::string rescueOrigin, rescueSecret;
	std::vector<uint8_t> soulOut;          // Soul Link: to send, then what came in (seat, message)
	bool soulDirty = false;
	std::deque<std::pair<int, std::vector<uint8_t>>> soulIn;
	bool soulResend = false;   // someone joined: the Soul Link state again
	std::deque<std::vector<uint8_t>> tradeOut;                       // the menu between two players: to send,
	std::deque<std::pair<int, std::vector<uint8_t>>> tradeIn;        // and what came in (seat, message)

	// Emulation thread.
	Partner partners[kSeats];
	// Our own player as of the last frame: on the map, where (as in Wire), looking which way
	// (the game's numbers: 1 down, 2 up, 3 left, 4 right).
	bool myField = false;
	int myX = 0, myY = 0, myDir = 0;
	uint8_t myGroup = 0, myNum = 0;
	std::deque<std::pair<Wire, Look>> ghostTrail;
};
Coop co;

uint32_t rd8(mCore* c, uint32_t a) { return c->busRead8(c, a); }

// Milliseconds of the machine's steady clock.
uint32_t nowMs() {
	return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
uint32_t rd16(mCore* c, uint32_t a) { return c->busRead16(c, a); }
uint32_t rd32(mCore* c, uint32_t a) { return c->busRead32(c, a); }
// A save block: through its pointer (Emerald, Fire Red, Leaf Green move their blocks around), or
// where it always is when the table gives an address in EWRAM (Ruby and Sapphire have no pointer).
uint32_t saveBlock(mCore* c, uint32_t where) {
	return where >= 0x02000000 && where < 0x02040000 ? where : c->busRead32(c, where);
}
int16_t rds16(mCore* c, uint32_t a) { return int16_t(c->busRead16(c, a)); }

// ---- network: the room through the relay

// ---- the journal (coop-gba.log): one wall-clock line per network event, and every 5 s per link its
// bytes, frames by kind, the age of the last frame and the queue.  What a "report a bug" attaches, from
// both sides.  Nothing personal: an address is written with its last octet masked.

std::mutex gLogLock;

const char* osName() {
#ifdef _WIN32
	return "Windows";
#elif defined(__APPLE__)
	return "macOS";
#else
	return "Linux";
#endif
}

// The journal file, opened once (caller holds gLogLock): the version and the system first.
FILE* logOpen() {
	if (!co.log) {
		const char* path = getenv("POKECOOP_GBA_LOG");
		if (!path || !(co.log = fopen(path, "w"))) {
			return nullptr;
		}
		const char* v = getenv("POKECOOP_VERSION");
		fprintf(co.log, "# Pokemon Coop GBA wire=%d build=%s %s os=%s mode=%s\n", kWireVersion, __DATE__, __TIME__, osName(),
		        co.mode.c_str());
		if (v) {
			fprintf(co.log, "# version=%s\n", v);
		}
		fflush(co.log);
	}
	return co.log;
}

// Dotted quads lose their last octet: 1.2.3.4 becomes 1.2.3.x.
std::string maskIp(const std::string& in) {
	std::string out;
	size_t i = 0;
	while (i < in.size()) {
		size_t j = i;
		int dots = 0;
		while (j < in.size() && (isdigit(static_cast<unsigned char>(in[j])) || (in[j] == '.' && dots < 3 && ++dots))) {
			++j;
		}
		if (dots == 3 && j > i && in[j - 1] != '.') {
			const size_t last = in.rfind('.', j - 1);
			out.append(in, i, last - i + 1);
			out += 'x';
			i = j;
		} else if (j > i) {
			out.append(in, i, j - i);
			i = j;
		} else {
			out += in[i++];
		}
	}
	return out;
}

void netLog(const char* fmt, ...) {
	char text[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	const auto wall = std::chrono::system_clock::now();
	const time_t t = std::chrono::system_clock::to_time_t(wall);
	const int ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(wall.time_since_epoch()).count() % 1000);
	tm lt{};
#ifdef _WIN32
	localtime_s(&lt, &t);
#else
	localtime_r(&t, &lt);
#endif
	std::lock_guard<std::mutex> g(gLogLock);
	if (FILE* f = logOpen()) {
		fprintf(f, "%02d:%02d:%02d.%03d NET %s\n", lt.tm_hour, lt.tm_min, lt.tm_sec, ms, maskIp(text).c_str());
		fflush(f);
	}
}

const char* kindName(uint8_t k) {
	static const char* const names[] = { "?", "pos", "look", "soul", "left", "welcome", "joined", "trade", "mail", "pmd", "rescue", "beat" };
	return k < sizeof(names) / sizeof(names[0]) ? names[k] : "?";
}

Socket dial() {
	Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == kNoSocket) {
		return kNoSocket;
	}
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(kRelayPort);
	inet_pton(AF_INET, kRelayHost, &a.sin_addr);
	// The lab only (never set for a player): POKECOOP_RELAY_ADDR=ip:port sends the room through a local
	// proxy that adds the latency and the cuts of a real Internet line.
	if (const char* lab = getenv("POKECOOP_RELAY_ADDR")) {
		const std::string v = lab;
		const size_t c = v.rfind(':');
		if (c != std::string::npos) {
			inet_pton(AF_INET, v.substr(0, c).c_str(), &a.sin_addr);
			a.sin_port = htons(uint16_t(atoi(v.c_str() + c + 1)));
		}
	}
	char shown[INET_ADDRSTRLEN] = "?";
	inet_ntop(AF_INET, &a.sin_addr, shown, sizeof(shown));
	const auto began = std::chrono::steady_clock::now();
	if (connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) {
		netLog("relais %s:%d connexion impossible (erreur %d)", shown, int(ntohs(a.sin_port)), lastErr());
		closeSocket(s);
		return kNoSocket;
	}
	netLog("relais %s:%d connecte en %d ms", shown, int(ntohs(a.sin_port)),
	       int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()));
	int yes = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
	return s;
}

// A blocking socket, or a non-blocking one with a few bytes (the relay's lines).
bool sendAll(Socket s, const char* data, int n) {
	int stalls = 0;
	while (n > 0) {
		const int r = send(s, data, n, 0);
		if (r > 0) {
			data += r;
			n -= r;
		} else if (r < 0 && wouldBlock() && ++stalls < 200) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		} else {
			return false;
		}
	}
	return true;
}

bool readable(Socket s, int ms) {
	fd_set rd;
	FD_ZERO(&rd);
	FD_SET(s, &rd);
	timeval tv{ms / 1000, (ms % 1000) * 1000};
	return select(int(s) + 1, &rd, nullptr, nullptr, &tv) > 0;
}

// One line from a blocking socket, one byte at a time: what follows it stays in the socket.
bool readLine(Socket s, std::string& line, int ms) {
	line.clear();
	const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (std::chrono::steady_clock::now() < end) {
		if (!readable(s, 200)) {
			continue;
		}
		char c;
		if (recv(s, &c, 1, 0) != 1) {
			return false;
		}
		if (c == '\n') {
			return true;
		}
		if (c != '\r' && line.size() < 200) {
			line += c;
		}
	}
	return false;
}

// The next line of a non-blocking socket, a byte at a time: 1 a line, 0 not yet, -1 gone.
int pollLine(Socket s, std::string& partial, std::string& line) {
	while (true) {
		char c;
		const int r = recv(s, &c, 1, 0);
		if (r == 1) {
			if (c == '\n') {
				line.swap(partial);
				partial.clear();
				return 1;
			}
			if (c != '\r' && partial.size() < 200) {
				partial += c;
			}
			continue;
		}
		return r < 0 && wouldBlock() ? 0 : -1;
	}
}

std::string safeName(const std::string& name) {
	std::string n;
	for (char c : name) {
		n += (c == ' ' || static_cast<unsigned char>(c) < 0x20) ? '_' : c;
	}
	return n.empty() ? std::string("Joueur") : n;
}

void appendFrame(std::string& out, uint8_t seat, uint8_t kind, const void* data, size_t size) {
	const char head[kFrameHead] = { 'C', '3', char(seat), char(kind), char(size & 0xFF), char(size >> 8) };
	out.append(head, kFrameHead);
	if (size) {
		out.append(static_cast<const char*>(data), size);
	}
}

// One stream of frames, non-blocking once the relay has joined it.
struct Link {
	Socket s = kNoSocket;
	std::string rx, tx;
	// A stream can die without a word (a line that drops everything after the first packets, a PC that
	// slept): TCP then takes minutes to notice, the host keeps a ghost seat and the joiner waits for
	// nothing.  Once the other side has shown it talks every second (a position, or a beat), a few
	// seconds of silence mean it is gone (quiet(): the host waits 8, a joiner 6).  Before that (a peer
	// that never spoke) ghost() frees the seat 15 s after its "OK".
	std::chrono::steady_clock::time_point lastRx = std::chrono::steady_clock::now();
	std::chrono::steady_clock::time_point born = std::chrono::steady_clock::now();
	std::chrono::steady_clock::time_point lastStat = std::chrono::steady_clock::now();
	bool talks = false;
	// The journal: totals, frames by kind (received, queued to send), the reason the link ended.
	uint64_t rxB = 0, txB = 0, sRxB = 0, sTxB = 0;
	uint32_t rxK[16] = {}, txK[16] = {}, sRxK[16] = {}, sTxK[16] = {};
	size_t scanned = 0;        // bytes of tx whose frames are already counted
	std::string why;
	void heard(uint8_t kind) {
		lastRx = std::chrono::steady_clock::now();
		talks = talks || kind == kPos || kind == kBeat;
		rxK[kind & 15]++;
	}
	bool quiet(int secs) const { return talks && std::chrono::steady_clock::now() - lastRx > std::chrono::seconds(secs); }
	bool ghost() const { return !talks && std::chrono::steady_clock::now() - born > std::chrono::seconds(15); }
	void opened() {
		const auto now = std::chrono::steady_clock::now();
		lastRx = born = lastStat = now;
		talks = false;
		rxB = txB = sRxB = sTxB = 0;
		memset(rxK, 0, sizeof(rxK));
		memset(txK, 0, sizeof(txK));
		memset(sRxK, 0, sizeof(sRxK));
		memset(sTxK, 0, sizeof(sTxK));
		scanned = 0;
		why.clear();
	}
	std::string kinds(const uint32_t* now, uint32_t* before) const {
		std::string out;
		for (int k = 1; k < 16; ++k) {
			if (now[k] != before[k]) {
				char one[40];
				snprintf(one, sizeof(one), "%s%s=%u", out.empty() ? "" : ",", kindName(uint8_t(k)), now[k] - before[k]);
				out += one;
				before[k] = now[k];
			}
		}
		return out.empty() ? std::string("-") : out;
	}
	// Every 5 s, and once more when the link ends.
	void report(const char* tag, bool force = false) {
		const auto now = std::chrono::steady_clock::now();
		if (!force && now - lastStat < std::chrono::seconds(5)) {
			return;
		}
		lastStat = now;
		const std::string a = kinds(rxK, sRxK), b = kinds(txK, sTxK);
		netLog("%s rx=%lluo(+%llu) tx=%lluo(+%llu) recu[%s] envoye[%s] age=%dms file_tx=%zuo talks=%d", tag,
		       (unsigned long long)rxB, (unsigned long long)(rxB - sRxB), (unsigned long long)txB, (unsigned long long)(txB - sTxB),
		       a.c_str(), b.c_str(),
		       int(std::chrono::duration_cast<std::chrono::milliseconds>(now - lastRx).count()), tx.size(), talks ? 1 : 0);
		sRxB = rxB;
		sTxB = txB;
	}
	// Counts the frames queued since the last look (every frame is whole).
	void scanTx() {
		while (tx.size() >= scanned + kFrameHead) {
			const size_t size = uint8_t(tx[scanned + 4]) | (size_t(uint8_t(tx[scanned + 5])) << 8);
			if (tx.size() < scanned + kFrameHead + size) {
				break;
			}
			txK[uint8_t(tx[scanned + 3]) & 15]++;
			scanned += kFrameHead + size;
		}
	}

	bool up() const { return s != kNoSocket; }
	void shut() {
		if (s != kNoSocket) {
			closeSocket(s);
		}
		s = kNoSocket;
		rx.clear();
		tx.clear();
		scanned = 0;
		talks = false;
		lastRx = std::chrono::steady_clock::now();
	}
	// Reads what came: false when the stream is gone.
	bool fill() {
		char buffer[1 << 14];
		while (true) {
			const int r = recv(s, buffer, int(sizeof(buffer)), 0);
			if (r > 0) {
				rx.append(buffer, size_t(r));
				rxB += uint64_t(r);
				if (rx.size() > (1u << 20)) {
					why = "file de reception trop pleine";
					return false;
				}
				continue;
			}
			if (r < 0 && wouldBlock()) {
				return true;
			}
			why = r == 0 ? std::string("fermeture recv=0 (l'autre bout ou le relais a ferme)") : "erreur recv " + std::to_string(lastErr());
			return false;
		}
	}
	// Sends what it can: false when the stream is gone, or so far behind it is as good as gone.
	bool flush() {
		scanTx();
		while (!tx.empty()) {
			const int r = send(s, tx.data(), int(std::min<size_t>(tx.size(), 1 << 16)), 0);
			if (r > 0) {
				tx.erase(0, size_t(r));
				scanned = scanned > size_t(r) ? scanned - size_t(r) : 0;
				txB += uint64_t(r);
			} else if (r < 0 && wouldBlock()) {
				break;
			} else {
				why = "erreur send " + std::to_string(r < 0 ? lastErr() : 0);
				return false;
			}
		}
		if (tx.size() >= (1u << 20)) {
			why = "file d'envoi trop pleine (" + std::to_string(tx.size()) + " o)";
			return false;
		}
		return true;
	}
	// The next whole frame: 1 one, 0 none yet, -1 the stream makes no sense.
	int next(uint8_t& seat, uint8_t& kind, std::string& data) {
		if (rx.size() < kFrameHead) {
			return 0;
		}
		if (rx[0] != 'C' || rx[1] != '3') {
			return -1;
		}
		const size_t size = uint8_t(rx[4]) | (size_t(uint8_t(rx[5])) << 8);
		if (rx.size() < kFrameHead + size) {
			return 0;
		}
		seat = uint8_t(rx[2]);
		kind = uint8_t(rx[3]);
		data.assign(rx, kFrameHead, size);
		rx.erase(0, kFrameHead + size);
		return 1;
	}
};

// What this player has to say now, as frames about `seat`.
std::string collect(uint8_t seat, std::chrono::steady_clock::time_point& lastPos) {
	std::string out;
	std::lock_guard<std::mutex> g(co.lock);
	if (co.soulDirty) {
		if (!co.soulOut.empty() && co.soulOut.size() < 0x10000) {
			appendFrame(out, seat, kSoul, co.soulOut.data(), co.soulOut.size());
		}
		co.soulOut.clear();
		co.soulDirty = false;
	}
	if (co.lookDirty) {
		if (co.lookOut.size() < 0x10000) {
			appendFrame(out, seat, kLook, co.lookOut.data(), co.lookOut.size());
		}
		co.lookDirty = false;
	}
	for (const std::vector<uint8_t>& m : co.tradeOut) {
		if (!m.empty() && m.size() < 0x1000) {
			appendFrame(out, seat, kTrade, m.data(), m.size());
		}
	}
	co.tradeOut.clear();
	{
		std::string pmd;
		if (co.pmd && PmdRed::outgoing(pmd) && pmd.size() < 0x10000) {
			appendFrame(out, seat, kPmd, pmd.data(), pmd.size());
		}
	}
	const auto now = std::chrono::steady_clock::now();
	// Nothing before the player has been on the map once (the title screen, the intro).
	if (co.out.magic[0] == 'G' && (co.outDirty || now - lastPos > std::chrono::seconds(1))) {
		appendFrame(out, seat, kPos, &co.out, sizeof(co.out));
		co.outDirty = false;
		lastPos = now;
	}
	return out;
}

// A frame about another player, for the emulation thread.
void deliver(int seat, uint8_t kind, const std::string& data) {
	if (seat < 0 || seat >= kSeats) {
		return;
	}
	std::lock_guard<std::mutex> g(co.lock);
	Inbox& in = co.inbox[seat];
	switch (kind) {
	case kPos:
		if (data.size() == sizeof(Wire)) {
			memcpy(&in.wire, data.data(), sizeof(Wire));
			in.wireFresh = true;
		}
		break;
	case kLook:
		in.look.assign(data.begin(), data.end());
		in.lookFresh = true;
		break;
	case kSoul:
		if (co.soulIn.size() < 64) {
			co.soulIn.emplace_back(seat, std::vector<uint8_t>(data.begin(), data.end()));
		}
		break;
	case kPmd:
		if (co.pmd) {
			PmdRed::receive(seat, data);
		}
		break;
	case kTrade:
		if (co.tradeIn.size() < 64) {
			co.tradeIn.emplace_back(seat, std::vector<uint8_t>(data.begin(), data.end()));
		}
		break;
	case kLeft:
		in = Inbox();
		in.left = true;
		if (co.pmd) {
			PmdRed::left(seat);
		}
		break;
	case kJoined:
		if (co.pmd) {
			PmdRed::resend();
		}
		co.lookSent = 0;
		co.soulResend = true;
		break;
	default:
		break;
	}
}

// Everyone else is gone.
void forgetAll() {
	std::lock_guard<std::mutex> g(co.lock);
	co.linkUp = false;
	for (Inbox& in : co.inbox) {
		in = Inbox();
		in.left = true;
	}
	co.soulIn.clear();
	co.tradeIn.clear();
	co.tradeOut.clear();
	co.lookSent = 0;           // the next ones get the picture again
}

void postCode(const std::string& code);

// The lab's `coupe`: this side loses the relay, as with a dropped connection.
std::atomic<bool> gLabCut{false};

void runHost() {
	Socket control = dial();
	if (control == kNoSocket) {
		netLog("hote: relais injoignable, nouvel essai plus tard");
		return;
	}
	std::string line;
	const std::string hello = "PMRELAY1 HOST " + std::to_string(kWireVersion) + " " + safeName(co.name) + "\n";
	sendAll(control, hello.data(), int(hello.size()));
	netLog("hote: HOST envoye");
	if (!readLine(control, line, 20000) || line.rfind("OK ", 0) != 0) {
		netLog("hote: reponse du relais a HOST: %s", line.empty() ? "aucune (delai ou fermeture)" : line.c_str());
		closeSocket(control);
		return;
	}
	const std::string code = line.substr(3);
	netLog("hote: reponse HOST OK, salon %s", code.c_str());
	{
		std::lock_guard<std::mutex> g(co.lock);
		co.roomCode = code;
		co.seat = 0;
	}
	if (FILE* f = fopen(co.codeFile.c_str(), "w")) {
		fputs(code.c_str(), f);
		fclose(f);
	}
	postCode(code);
	{
		std::string origin, secret;
		{
			std::lock_guard<std::mutex> g(co.lock);
			if (co.rescueSecret.empty()) {
				co.rescueSecret = CoopRescue::newSecret();
				co.rescueOrigin = code;
			}
			origin = co.rescueOrigin;
			secret = co.rescueSecret;
		}
		if (code != origin) {
			std::thread([origin, secret, code]() {
				for (int i = 0; i < 6; ++i) {
					if (CoopRescue::put(origin, secret, code)) {
						return;
					}
					std::this_thread::sleep_for(std::chrono::seconds(5));
				}
			}).detach();
		}
	}
	setNonBlocking(control);
	struct Pending {
		Socket s;
		std::string partial;
		std::chrono::steady_clock::time_point until;
	};
	std::vector<Pending> pending;
	Link peers[kSeats];        // seats 1 to 7
	std::string controlPartial;
	auto lastPos = std::chrono::steady_clock::now() - std::chrono::seconds(2);
	auto lastControl = std::chrono::steady_clock::now();
	auto lastBeat = std::chrono::steady_clock::now();

	const auto drop = [&](int seat) {
		peers[seat].report(("siege " + std::to_string(seat) + " bilan").c_str(), true);
		netLog("siege %d depart apres %d s: %s", seat,
		       int(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - peers[seat].born).count()),
		       peers[seat].why.empty() ? "raison inconnue" : peers[seat].why.c_str());
		peers[seat].shut();
		std::string left;
		appendFrame(left, uint8_t(seat), kLeft, nullptr, 0);
		for (int o = 1; o < kSeats; ++o) {
			if (peers[o].up()) {
				peers[o].tx += left;
			}
		}
		deliver(seat, kLeft, std::string());
	};

	bool alive = true;
	while (alive) {
		std::string mine = collect(0, lastPos);
		if (std::chrono::steady_clock::now() - lastBeat > std::chrono::seconds(2)) {
			lastBeat = std::chrono::steady_clock::now();
			appendFrame(mine, 0, kBeat, nullptr, 0);
		}
		bool any = false;
		for (int s = 1; s < kSeats; ++s) {
			if (peers[s].up()) {
				peers[s].tx += mine;
				any = true;
			}
		}
		{
			std::lock_guard<std::mutex> g(co.lock);
			co.linkUp = any;
		}

		fd_set rd, wr;
		FD_ZERO(&rd);
		FD_ZERO(&wr);
		FD_SET(control, &rd);
		int top = int(control);
		for (const Pending& p : pending) {
			FD_SET(p.s, &rd);
			top = std::max(top, int(p.s));
		}
		for (int s = 1; s < kSeats; ++s) {
			if (peers[s].up()) {
				FD_SET(peers[s].s, &rd);
				if (!peers[s].tx.empty()) {
					FD_SET(peers[s].s, &wr);
				}
				top = std::max(top, int(peers[s].s));
			}
		}
		timeval tv{0, 4000};
		select(top + 1, &rd, &wr, nullptr, &tv);
		const auto now = std::chrono::steady_clock::now();

		// The relay: "PING", and "JOIN <ticket>" when someone asks for the room.
		if (FD_ISSET(control, &rd)) {
			int got;
			while ((got = pollLine(control, controlPartial, line)) == 1) {
				lastControl = now;
				if (line.rfind("PING", 0) == 0) {
					sendAll(control, "PONG\n", 5);
				} else if (line.rfind("JOIN ", 0) == 0) {
					netLog("hote: JOIN recu du relais (ticket %s), %zu en attente", line.substr(5, 40).c_str(), pending.size());
					Socket s = dial();
					if (s == kNoSocket) {
						netLog("hote: ACCEPT impossible, relais injoignable");
						continue;
					}
					const std::string accept = "PMRELAY1 ACCEPT " + code + " " + line.substr(5) + "\n";
					sendAll(s, accept.data(), int(accept.size()));
					netLog("hote: ACCEPT envoye");
					setNonBlocking(s);
					pending.push_back({ s, std::string(), now + std::chrono::seconds(20) });
				} else if (line.rfind("PONG", 0) != 0) {
					netLog("hote: ligne du relais sur la voie de controle: %s", line.substr(0, 60).c_str());
				}
			}
			if (got < 0) {
				netLog("hote: voie de controle du relais perdue (%s)", lastErr() ? ("erreur " + std::to_string(lastErr())).c_str() : "fermee");
				alive = false;
			}
		}
		// The relay never stays quiet that long: it pings every few seconds.
		if (now - lastControl > std::chrono::seconds(120) || gLabCut.exchange(false)) {
			netLog("hote: voie de controle abandonnee (silence du relais ou coupure de labo)");
			alive = false;
		}

		// The accepted connections: the relay's "OK", then they are players.
		for (size_t i = 0; i < pending.size();) {
			Pending& p = pending[i];
			const int got = FD_ISSET(p.s, &rd) ? pollLine(p.s, p.partial, line) : 0;
			bool done = got != 0 || now > p.until;
			if (got == 1) {
				netLog("hote: reponse sur la connexion ACCEPT: %s", line.substr(0, 40).c_str());
			} else if (got < 0) {
				netLog("hote: la connexion ACCEPT s'est fermee avant le OK");
			} else if (now > p.until) {
				netLog("hote: la connexion ACCEPT n'a rien recu en 20 s, abandon");
			}
			if (got == 1 && line.rfind("OK", 0) == 0) {
				int seat = 0;
				for (int s = 1; s < kSeats && !seat; ++s) {
					if (!peers[s].up()) {
						seat = s;
					}
				}
				if (seat) {
					peers[seat].s = p.s;
					peers[seat].opened();
					netLog("hote: siege %d attribue", seat);
					p.s = kNoSocket;
					const uint8_t you = uint8_t(seat);
					appendFrame(peers[seat].tx, 0, kWelcome, &you, 1);
					{
						std::string key;
						{
							std::lock_guard<std::mutex> g(co.lock);
							key = co.rescueOrigin + ":" + co.rescueSecret;
						}
						appendFrame(peers[seat].tx, 0, kRescue, key.data(), key.size());
					}
					std::string joined;
					appendFrame(joined, uint8_t(seat), kJoined, nullptr, 0);
					for (int o = 1; o < kSeats; ++o) {
						if (o != seat && peers[o].up()) {
							peers[o].tx += joined;
						}
					}
					deliver(seat, kJoined, std::string());   // ours again too
				} else {
					netLog("hote: OK recu mais plus de siege libre, connexion refusee");
				}
			}
			if (done) {
				if (p.s != kNoSocket) {
					closeSocket(p.s);       // gone, refused, or no seat left: the room is full
				}
				pending.erase(pending.begin() + long(i));
			} else {
				++i;
			}
		}

		// The players: what each one says goes to the others, tagged with its seat.
		for (int s = 1; s < kSeats; ++s) {
			Link& l = peers[s];
			if (!l.up()) {
				continue;
			}
			bool ok = !FD_ISSET(l.s, &rd) || l.fill();
			uint8_t seat = 0, kind = 0;
			std::string data;
			int got = 0;
			while (ok && (got = l.next(seat, kind, data)) == 1) {
				l.heard(kind);
				if (kind == kMail && !data.empty() && data.size() <= 12) {
					std::lock_guard<std::mutex> g(co.lock);
					if (std::find(co.mailCodes.begin(), co.mailCodes.end(), data) == co.mailCodes.end()) {
						co.mailCodes.push_back(data);
						if (co.mailCodes.size() > 16) {
							co.mailCodes.erase(co.mailCodes.begin());
						}
					}
					continue;
				}
				if (kind != kPos && kind != kLook && kind != kSoul && kind != kTrade && kind != kPmd) {
					continue;
				}
				std::string frame;
				appendFrame(frame, uint8_t(s), kind, data.data(), data.size());
				for (int o = 1; o < kSeats; ++o) {
					if (o != s && peers[o].up()) {
						peers[o].tx += frame;
					}
				}
				deliver(s, kind, data);
			}
			if (ok && got < 0) {
				l.why = "flux incoherent (trame inconnue)";
				ok = false;
			}
			if (ok && l.quiet(8)) {
				l.why = "silence depuis plus de 8 s alors qu'il parlait";
				ok = false;   // silent: free the seat (the joiner, if alive, comes back to the first free one)
			}
			if (ok && l.ghost()) {
				l.why = "siege fantome: rien envoye en 15 s apres le OK";
				ok = false;   // a seat that never said a word (a code check that left, a stuck first try)
			}
			if (ok) {
				l.report(("siege " + std::to_string(s)).c_str());
			}
			if (!ok) {
				drop(s);
			}
		}
		for (int s = 1; s < kSeats; ++s) {
			if (peers[s].up() && !peers[s].flush()) {
				drop(s);
			}
		}
	}
	for (Pending& p : pending) {
		closeSocket(p.s);
	}
	for (Link& l : peers) {
		l.shut();
	}
	closeSocket(control);
	forgetAll();
}

// True when the relay said OK (a link was up), so a loss of it is worth a quick return.
bool runJoin() {
	Socket s = dial();
	if (s == kNoSocket) {
		netLog("invite: relais injoignable");
		return false;
	}
	std::string room;
	{
		std::lock_guard<std::mutex> g(co.lock);
		room = co.code;
	}
	const std::string hello = "PMRELAY1 JOIN " + room + " " + std::to_string(kWireVersion) + " " + safeName(co.name) + "\n";
	sendAll(s, hello.data(), int(hello.size()));
	netLog("invite: JOIN envoye (salon %s)", room.c_str());
	std::string line;
	if (!readLine(s, line, 20000) || line.rfind("OK", 0) != 0) {
		netLog("invite: reponse du relais a JOIN: %s", line.empty() ? "aucune (delai ou fermeture)" : line.substr(0, 60).c_str());
		if (line.rfind("ERR NOROOM", 0) == 0) {
			CoopNotice::roomMissing();   // a first try with an unknown code: the banner says so
		}
		closeSocket(s);
		return false;
	}
	CoopNotice::linked();
	netLog("invite: reponse JOIN %s", line.substr(0, 40).c_str());
	setNonBlocking(s);
	Link host;
	host.s = s;
	host.opened();
	{
		std::lock_guard<std::mutex> g(co.lock);
		co.linkUp = true;
		co.lookSent = 0;
		co.soulResend = true;
	}
	auto lastPos = std::chrono::steady_clock::now() - std::chrono::seconds(2);
	std::string mailSent;
	auto lastBeat = std::chrono::steady_clock::now();
	host.lastRx = lastBeat;
	while (true) {
		host.tx += collect(0xFF, lastPos);
		if (std::chrono::steady_clock::now() - lastBeat > std::chrono::seconds(2)) {
			lastBeat = std::chrono::steady_clock::now();
			appendFrame(host.tx, 0xFF, kBeat, nullptr, 0);
		}
		std::string mail;
		{
			std::lock_guard<std::mutex> g(co.lock);
			mail = co.mailCode;
		}
		if (!mail.empty() && mail != mailSent) {
			appendFrame(host.tx, 0, kMail, mail.data(), mail.size());
			mailSent = mail;
		}
		fd_set rd, wr;
		FD_ZERO(&rd);
		FD_ZERO(&wr);
		FD_SET(host.s, &rd);
		if (!host.tx.empty()) {
			FD_SET(host.s, &wr);
		}
		timeval tv{0, 4000};
		select(int(host.s) + 1, &rd, &wr, nullptr, &tv);
		if (FD_ISSET(host.s, &rd) && !host.fill()) {
			break;
		}
		host.report("hote");
		uint8_t seat, kind;
		std::string data;
		int got;
		while ((got = host.next(seat, kind, data)) == 1) {
			host.heard(kind);
			if (kind == kBeat) {
				continue;
			}
			if (kind == kWelcome && data.size() == 1) {
				netLog("invite: siege attribue %d", int(data[0]));
				std::lock_guard<std::mutex> g(co.lock);
				co.seat = uint8_t(data[0]);
			} else if (kind == kRescue && data.size() > 33 && data[data.size() - 33] == ':') {
				std::lock_guard<std::mutex> g(co.lock);
				co.rescueOrigin = data.substr(0, data.size() - 33);
				co.rescueSecret = data.substr(data.size() - 32);
			} else {
				deliver(seat, kind, data);
			}
		}
		if (got < 0 || !host.flush() || host.quiet(6) || gLabCut.exchange(false)) {
			if (got < 0) {
				host.why = "flux incoherent (trame inconnue)";
			} else if (host.why.empty() && host.quiet(6)) {
				host.why = "plus rien recu depuis plus de 6 s alors que l'hote parlait: reconnexion";
			} else if (host.why.empty()) {
				host.why = "coupure de labo";
			}
			break;
		}
	}
	host.report("hote bilan", true);
	netLog("invite: liaison finie apres %d s: %s", int(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - host.born).count()),
	       host.why.empty() ? "raison inconnue" : host.why.c_str());
	host.shut();
	forgetAll();
	return true;
}

// A room code as the relay makes them: letters and digits.
bool roomCodeOk(const std::string& c) {
	if (c.empty() || c.size() > 12) {
		return false;
	}
	for (char ch : c) {
		if (!isalnum(static_cast<unsigned char>(ch))) {
			return false;
		}
	}
	return true;
}

// The host, with a room code: to every joiner's mailbox, each in its own short thread (a mailbox
// gone with its joiner costs its own wait, not the room's).
void postCode(const std::string& code) {
	std::vector<std::string> boxes;
	{
		std::lock_guard<std::mutex> g(co.lock);
		boxes = co.mailCodes;
	}
	for (const std::string& box : boxes) {
		std::thread([box, code]() {
			Socket s = dial();
			if (s == kNoSocket) {
				return;
			}
			std::string line;
			const std::string hello = "PMRELAY1 JOIN " + box + " " + std::to_string(kWireVersion) + " " + safeName(co.name) + "\n";
			sendAll(s, hello.data(), int(hello.size()));
			if (readLine(s, line, 20000) && line.rfind("OK", 0) == 0) {
				const std::string say = "PMCOOP NEWCODE " + code + "\n";
				sendAll(s, say.data(), int(say.size()));
				readLine(s, line, 3000);            // the mailbox closes once it has read it
			}
			closeSocket(s);
		}).detach();
	}
}

// A joiner's mailbox: a room of its own on the relay, for the host's new code after the host lost
// the relay.  Kept up as long as the game runs, made again when the relay drops it.
void mailboxThread() {
	while (true) {
		Socket control = dial();
		std::string line;
		const std::string hello = "PMRELAY1 HOST " + std::to_string(kWireVersion) + " " + safeName(co.name) + "\n";
		if (control != kNoSocket && sendAll(control, hello.data(), int(hello.size())) && readLine(control, line, 20000) &&
		    line.rfind("OK ", 0) == 0 && roomCodeOk(line.substr(3))) {
			const std::string box = line.substr(3);
			{
				std::lock_guard<std::mutex> g(co.lock);
				co.mailCode = box;
			}
			auto lastControl = std::chrono::steady_clock::now();
			while (std::chrono::steady_clock::now() - lastControl < std::chrono::seconds(120)) {
				if (!readable(control, 1000)) {
					continue;
				}
				if (!readLine(control, line, 5000)) {
					break;
				}
				lastControl = std::chrono::steady_clock::now();
				if (line.rfind("PING", 0) == 0) {
					sendAll(control, "PONG\n", 5);
				} else if (line.rfind("JOIN ", 0) == 0) {
					Socket s = dial();
					if (s == kNoSocket) {
						continue;
					}
					const std::string accept = "PMRELAY1 ACCEPT " + box + " " + line.substr(5) + "\n";
					std::string got;
					if (sendAll(s, accept.data(), int(accept.size())) && readLine(s, got, 20000) && got.rfind("OK", 0) == 0 &&
					    readLine(s, got, 10000) && got.rfind("PMCOOP NEWCODE ", 0) == 0) {
						const std::string code = got.substr(15);
						if (roomCodeOk(code)) {
							std::lock_guard<std::mutex> g(co.lock);
							co.code = code;
						}
					}
					closeSocket(s);
				}
			}
		}
		if (control != kNoSocket) {
			closeSocket(control);
		}
		{
			std::lock_guard<std::mutex> g(co.lock);
			co.mailCode.clear();
		}
		std::this_thread::sleep_for(std::chrono::seconds(6));
	}
}

void networkThread() {
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#else
	signal(SIGPIPE, SIG_IGN);
#endif
	bool linkedBefore = false;
	while (true) {
		if (co.mode == "host") {
			runHost();
		} else {
			linkedBefore = runJoin();
			// No room found: the host may be back under a new code that only the project's server knows.
			std::string origin, secret, have;
			{
				std::lock_guard<std::mutex> g(co.lock);
				origin = co.rescueOrigin;
				secret = co.rescueSecret;
				have = co.code;
			}
			if (!linkedBefore && !secret.empty()) {
				const std::string fresh = CoopRescue::get(origin, secret);
				if (!fresh.empty() && fresh != have) {
					std::lock_guard<std::mutex> g(co.lock);
					co.code = fresh;
				}
			}
		}
		// A link that was up and went silent (a frozen direction): back at once, not after the slow retry
		// kept for a relay that does not answer or a wrong code.
		const int wait = linkedBefore && co.mode != "host" ? 1 : CoopNotice::retrySeconds(6);
		linkedBefore = false;
		netLog("%s: nouvel essai dans %d s", co.mode == "host" ? "hote" : "invite (reconnexion)", wait);
		std::this_thread::sleep_for(std::chrono::seconds(wait));
	}
}

// ---- drawing into the image

uint32_t* gPixels = nullptr;
unsigned gWidth = 0, gHeight = 0, gStride = 0;
// Where the game's own picture is in the image (a Super Game Boy border around it), and its size.
int gOriginX = 0, gOriginY = 0, gGameW = 240, gGameH = 160;

void plot(int x, int y, uint32_t c) {
	if (x >= 0 && y >= 0 && x < gGameW && y < gGameH && x + gOriginX < int(gWidth) && y + gOriginY < int(gHeight)) {
		gPixels[(y + gOriginY) * gStride + x + gOriginX] = c;
	}
}

uint32_t rgb(int r, int g, int b) {
	return 0xFF000000u | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r);
}

uint32_t fromGba(uint16_t c) {
	const int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
	return rgb((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2));
}

constexpr uint16_t gbaColour(int r, int g, int b) {
	return uint16_t(r | (g << 5) | (b << 10));
}

// The screen as the GBA drew this frame (mGBA keeps the write-only registers too): the other
// players go under whatever covers them there, like any sprite of the game, and fade with it.
struct Screen {
	bool overworld = false;    // the map as the games show it for walking, not a menu or a battle
	uint16_t dispcnt = 0, bgcnt[4] = {}, hofs[4] = {}, vofs[4] = {};
	uint16_t winh[2] = {}, winv[2] = {}, winin = 0, winout = 0, bldcnt = 0, bldy = 0;
	const uint16_t* vram = nullptr;
	int fade = 0;              // the game's palette fade: 0 to 16 of the way to fadeColour
	uint16_t fadeColour = 0;
	struct Obj {
		int left, top, w, h, priority;
		uint32_t tile;
		bool colours256, hflip, vflip;
	};
	std::vector<Obj> objs;     // the game's own sprites this frame
};
Screen gScreen;
std::string gDrawStats;    // test lab: each sprite drawn this frame (where, priority, pixels shown and hidden)

void spriteSize(uint16_t attr0, uint16_t attr1, uint8_t& w, uint8_t& h);

uint8_t vramByte(uint32_t at) {
	if (!gScreen.vram || at >= 0x18000) {
		return 0;
	}
	const uint16_t pair = gScreen.vram[at >> 1];
	return (at & 1) ? uint8_t(pair >> 8) : uint8_t(pair & 0xFF);
}

void captureScreen(mCore* core) {
	const GBA* gba = static_cast<const GBA*>(core->board);
	const uint16_t* io = gba->memory.io;
	Screen& s = gScreen;
	s.dispcnt = io[REG_DISPCNT >> 1];
	for (int n = 0; n < 4; ++n) {
		s.bgcnt[n] = io[(REG_BG0CNT >> 1) + n];
		s.hofs[n] = io[(REG_BG0HOFS >> 1) + n * 2] & 0x1FF;
		s.vofs[n] = io[(REG_BG0VOFS >> 1) + n * 2] & 0x1FF;
	}
	s.winh[0] = io[REG_WIN0H >> 1];
	s.winh[1] = io[REG_WIN1H >> 1];
	s.winv[0] = io[REG_WIN0V >> 1];
	s.winv[1] = io[REG_WIN1V >> 1];
	s.winin = io[REG_WININ >> 1];
	s.winout = io[REG_WINOUT >> 1];
	s.bldcnt = io[REG_BLDCNT >> 1];
	s.bldy = io[REG_BLDY >> 1];
	s.vram = gba->video.vram;
	// The map as the three games draw it: mode 0, the sprites on, and their four backgrounds
	// (windows and text, then the map's top, middle and bottom layers), whatever their mosaic bit.
	s.overworld = (s.dispcnt & 7) == 0 && (s.dispcnt & 0x1000) && s.bgcnt[0] == 0x1F08 && (s.bgcnt[1] & ~0x40) == 0x1D01 &&
	              (s.bgcnt[2] & ~0x40) == 0x1C02 && (s.bgcnt[3] & ~0x40) == 0x1E03;
	s.objs.clear();
	if (!s.overworld) {
		return;
	}
	const uint16_t* oam = gba->video.oam.raw;
	for (int i = 0; i < 128; ++i) {
		const uint16_t a0 = oam[i * 4], a1 = oam[i * 4 + 1], a2 = oam[i * 4 + 2];
		// Rotated sprites (rare on the map) and the sprite window are left out; bit 9 alone hides one.
		if ((a0 & 0x300) || ((a0 >> 10) & 3) == 2) {
			continue;
		}
		uint8_t w = 0, h = 0;
		spriteSize(a0, a1, w, h);
		int top = a0 & 0xFF, left = a1 & 0x1FF;
		if (top >= 160) {
			top -= 256;
		}
		if (left >= 240) {
			left -= 512;
		}
		if (!w || top + h <= 0 || left + w <= 0 || top >= 160 || left >= 240) {
			continue;
		}
		s.objs.push_back({ left, top, w, h, (a2 >> 10) & 3, uint32_t(a2 & 0x3FF), (a0 & 0x2000) != 0, (a1 & 0x1000) != 0, (a1 & 0x2000) != 0 });
	}
}

uint16_t blendColour(uint16_t c, int coeff, uint16_t target) {
	int out = 0;
	for (int shift = 0; shift < 15; shift += 5) {
		const int a = (c >> shift) & 31, b = (target >> shift) & 31;
		out |= ((a + (((b - a) * coeff) >> 4)) & 31) << shift;
	}
	return uint16_t(out);
}

// The fade the game put on its palettes, seen on the player's own sprite: pokeemerald's
// BlendPalette takes each channel coeff/16 of the way to a colour, black or white.
void findFade(const uint16_t* unfaded, const uint16_t* shown) {
	gScreen.fade = 0;
	gScreen.fadeColour = 0;
	bool same = true;
	for (int i = 1; i < 16; ++i) {
		same = same && (unfaded[i] & 0x7FFF) == (shown[i] & 0x7FFF);
	}
	if (same) {
		return;
	}
	for (uint16_t target : { uint16_t(0), uint16_t(0x7FFF) }) {
		for (int c = 1; c <= 16; ++c) {
			bool ok = true;
			for (int i = 1; i < 16 && ok; ++i) {
				ok = blendColour(unfaded[i] & 0x7FFF, c, target) == (shown[i] & 0x7FFF);
			}
			if (ok) {
				gScreen.fade = c;
				gScreen.fadeColour = target;
				return;
			}
		}
	}
	// Some other change of colours (a weather): as far toward black or white as its brightness.
	int before = 0, after = 0;
	for (int i = 1; i < 16; ++i) {
		for (int shift = 0; shift < 15; shift += 5) {
			before += (unfaded[i] >> shift) & 31;
			after += (shown[i] >> shift) & 31;
		}
	}
	if (after < before) {
		gScreen.fade = std::min(16, (before - after) * 16 / before);
	} else {
		const int room = 15 * 3 * 31 - before;
		gScreen.fade = room > 0 ? std::min(16, (after - before) * 16 / room) : 0;
		gScreen.fadeColour = 0x7FFF;
	}
}

bool within(uint16_t range, int v, int limit) {
	const int start = range >> 8;
	int end = range & 0xFF;
	if (end > limit || start > end) {
		end = limit;           // what the GBA does with such a window
	}
	return v >= start && v < end;
}

// The layers the windows let through at a pixel: bits 0-3 the backgrounds, 4 the sprites, 5 the
// colour effects.  The sprite window is left out (the map does not use it).
int layersAt(int x, int y) {
	const Screen& s = gScreen;
	if (!(s.dispcnt & 0xE000)) {
		return 0x3F;
	}
	for (int w = 0; w < 2; ++w) {
		if ((s.dispcnt & (0x2000 << w)) && within(s.winh[w], x, 240) && within(s.winv[w], y, 160)) {
			return (s.winin >> (8 * w)) & 0x3F;
		}
	}
	return s.winout & 0x3F;
}

// A text background's pixel at a point of the screen: drawn, or transparent.
bool bgOpaque(int n, int x, int y) {
	const Screen& s = gScreen;
	const uint16_t cnt = s.bgcnt[n];
	const uint32_t charBase = ((cnt >> 2) & 3) * 0x4000u;
	const uint32_t screenBase = ((cnt >> 8) & 0x1F) * 0x800u;
	const int size = cnt >> 14;
	const int w = (size & 1) ? 512 : 256, h = (size & 2) ? 512 : 256;
	int px = (x + s.hofs[n]) & (w - 1), py = (y + s.vofs[n]) & (h - 1);
	uint32_t block = 0;
	if (px >= 256) {
		block += 1;
		px -= 256;
	}
	if (py >= 256) {
		block += (w == 512) ? 2 : 1;
		py -= 256;
	}
	const uint32_t entryAt = screenBase + block * 0x800 + uint32_t((py >> 3) * 32 + (px >> 3)) * 2;
	if (entryAt + 1 >= 0x10000) {
		return false;
	}
	const uint16_t entry = uint16_t(vramByte(entryAt) | (vramByte(entryAt + 1) << 8));
	int fx = px & 7, fy = py & 7;
	if (entry & 0x400) {
		fx = 7 - fx;
	}
	if (entry & 0x800) {
		fy = 7 - fy;
	}
	const uint32_t tile = entry & 0x3FF;
	if (cnt & 0x80) {
		const uint32_t at = charBase + tile * 64 + uint32_t(fy * 8 + fx);
		return at < 0x10000 && vramByte(at) != 0;
	}
	const uint32_t at = charBase + tile * 32 + uint32_t(fy * 4 + fx / 2);
	if (at >= 0x10000) {
		return false;
	}
	const uint8_t pair = vramByte(at);
	return ((fx & 1) ? pair >> 4 : pair & 15) != 0;
}

bool objOpaque(const Screen::Obj& o, int x, int y) {
	int fx = x - o.left, fy = y - o.top;
	if (fx < 0 || fy < 0 || fx >= o.w || fy >= o.h) {
		return false;
	}
	if (o.hflip) {
		fx = o.w - 1 - fx;
	}
	if (o.vflip) {
		fy = o.h - 1 - fy;
	}
	const int step = o.colours256 ? 2 : 1;
	const int rowTiles = (gScreen.dispcnt & 0x40) ? (o.w / 8) * step : 32;   // one or two dimensions
	const uint32_t tile = (o.tile + uint32_t((fy / 8) * rowTiles + (fx / 8) * step)) & 0x3FF;
	const uint32_t base = 0x10000 + tile * 32;
	if (o.colours256) {
		return vramByte(base + uint32_t((fy % 8) * 8 + fx % 8)) != 0;
	}
	const uint8_t pair = vramByte(base + uint32_t((fy % 8) * 4 + (fx % 8) / 2));
	return ((fx & 1) ? pair >> 4 : pair & 15) != 0;
}

// A colour of the game as the screen shows it now: the game's palette fade, then the hardware's
// brighten or darken when the windows let it apply there.
uint32_t onScreen(uint16_t c, int x, int y) {
	c &= 0x7FFF;
	if (gScreen.fade) {
		c = blendColour(c, gScreen.fade, gScreen.fadeColour);
	}
	const int mode = (gScreen.bldcnt >> 6) & 3;
	if ((mode == 2 || mode == 3) && (gScreen.bldcnt & 0x10) && (layersAt(x, y) & 0x20)) {
		c = blendColour(c, std::min(16, gScreen.bldy & 0x1F), mode == 2 ? 0x7FFF : 0);
	}
	return fromGba(c);
}

// A window of the game (a message, a menu, a place's name) over that pixel.
bool underWindow(int x, int y) {
	if (co.gb) {
		return false;
	}
	return (gScreen.dispcnt & 0x100) && (layersAt(x, y) & 1) && bgOpaque(0, x, y);
}

const char kChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.!?%+/:";
const uint16_t kGlyphs[] = {
	0x2BED, 0x6BAE, 0x3923, 0x6B6E, 0x79A7, 0x79A4, 0x396B, 0x5BED, 0x7497, 0x126A, 0x5BAD,
	0x4927, 0x5FED, 0x6B6D, 0x2B6A, 0x6BA4, 0x2B51, 0x6BAD, 0x388E, 0x7492, 0x5B6F, 0x5B6A,
	0x5BFD, 0x5AAD, 0x5A92, 0x72A7, 0x7B6F, 0x2C97, 0x62A7, 0x628E, 0x5BC9, 0x798E, 0x39EF,
	0x7292, 0x7BEF, 0x7BCE, 0x01C0, 0x0002, 0x2482, 0x6282, 0x52A5, 0x05D0, 0x12A4, 0x0410,
};

// Text over the map, in a colour of the game: under its windows, and faded with it.
void drawText(int x, int y, const std::string& text, uint16_t colour) {
	const auto dot = [](int px, int py, uint16_t c) {
		if (px >= 0 && py >= 0 && px < 240 && py < 160 && !underWindow(px, py)) {
			plot(px, py, onScreen(c, px, py));
		}
	};
	for (int pass = 0; pass < 2; ++pass) {
		for (size_t i = 0; i < text.size(); ++i) {
			const char up = char(toupper(static_cast<unsigned char>(text[i])));
			const char* hit = up ? strchr(kChars, up) : nullptr;
			if (!hit) {
				continue;
			}
			const uint16_t bits = kGlyphs[hit - kChars];
			const int gx = x + int(i) * 4;
			for (int row = 0; row < 5; ++row) {
				for (int col = 0; col < 3; ++col) {
					if (!((bits >> (14 - (row * 3 + col))) & 1)) {
						continue;
					}
					if (pass == 1) {
						dot(gx + col, y + row, colour);
					} else {
						for (int dy = -1; dy <= 1; ++dy) {
							for (int dx = -1; dx <= 1; ++dx) {
								dot(gx + col + dx, y + row + dy, 0);
							}
						}
					}
				}
			}
		}
	}
}

// Another player's sprite (4 bits per pixel, its tiles one after the other as the games map
// sprites), with its priority among the game's layers: what the game draws over a sprite there
// covers it (a window, a roof, a tree top, a sprite standing lower on the screen).
void drawSprite(const Look& look, int left, int top, bool hflip, int priority) {
	const int w = look.width, h = look.height;
	if (!w || !h || look.tiles.size() < size_t(w * h / 2)) {
		return;
	}
	const int feet = top + h;
	std::vector<const Screen::Obj*> front;
	for (const Screen::Obj& o : gScreen.objs) {
		if (o.left < left + w && o.left + o.w > left && o.top < top + h && o.top + o.h > top &&
		    (o.priority < priority || (o.priority == priority && o.top + o.h > feet))) {
			front.push_back(&o);
		}
	}
	const int tilesPerRow = w / 8;
	int shownPixels = 0, hiddenPixels = 0;
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			const int tile = (y / 8) * tilesPerRow + x / 8;
			const int at = tile * 32 + (y % 8) * 4 + (x % 8) / 2;
			const uint8_t pair = look.tiles[at];
			const int index = (x & 1) ? pair >> 4 : pair & 15;
			if (!index) {
				continue;
			}
			const int sx = left + (hflip ? w - 1 - x : x), sy = top + y;
			if (sx < 0 || sy < 0 || sx >= 240 || sy >= 160) {
				continue;
			}
			const int layers = layersAt(sx, sy);
			bool hidden = !(layers & 0x10);
			for (int n = 0; n < 4 && !hidden; ++n) {
				hidden = (gScreen.dispcnt & (0x100 << n)) && (layers & (1 << n)) && int(gScreen.bgcnt[n] & 3) < priority && bgOpaque(n, sx, sy);
			}
			for (size_t k = 0; k < front.size() && !hidden; ++k) {
				hidden = objOpaque(*front[k], sx, sy);
			}
			if (!hidden) {
				plot(sx, sy, onScreen(look.palette[index], sx, sy));
				++shownPixels;
			} else {
				++hiddenPixels;
			}
		}
	}
	char stats[80];
	snprintf(stats, sizeof(stats), " [%d,%d %dx%d p%d vu=%d cache=%d]", left, top, w, h, priority, shownPixels, hiddenPixels);
	gDrawStats += stats;
}

bool screenLab(const std::string& op, std::istringstream& args, std::vector<std::string>& out) {
	const Screen& s = gScreen;
	char line[300];
	if (op == "screen") {
		// The registers of the last frame, the fade, and the game's sprites.
		snprintf(line, sizeof(line), "carte=%d dispcnt=%04X bg=%04X,%04X,%04X,%04X ofs=%d.%d,%d.%d,%d.%d,%d.%d win=%04X.%04X,%04X.%04X in=%04X out=%04X bld=%04X y=%d fondu=%d.%04X sprites=%d",
		         s.overworld, s.dispcnt, s.bgcnt[0], s.bgcnt[1], s.bgcnt[2], s.bgcnt[3], s.hofs[0], s.vofs[0], s.hofs[1], s.vofs[1], s.hofs[2], s.vofs[2],
		         s.hofs[3], s.vofs[3], s.winh[0], s.winv[0], s.winh[1], s.winv[1], s.winin, s.winout, s.bldcnt, s.bldy, s.fade, s.fadeColour, int(s.objs.size()));
		out.push_back(line);
		out.push_back("dessins:" + gDrawStats);
		return true;
	}
	if (op == "occ") {
		// occ <x> <y>: what would cover another player's pixel there.
		int x = 0, y = 0;
		args >> x >> y;
		int at = snprintf(line, sizeof(line), "occ %d,%d couches=%02X bg=", x, y, layersAt(x, y));
		for (int n = 0; n < 4; ++n) {
			at += snprintf(line + at, sizeof(line) - at, "%d", bgOpaque(n, x, y) ? 1 : 0);
		}
		at += snprintf(line + at, sizeof(line) - at, " sprites:");
		for (const Screen::Obj& o : s.objs) {
			if (objOpaque(o, x, y) && at < int(sizeof(line)) - 40) {
				at += snprintf(line + at, sizeof(line) - at, " %d,%d %dx%d p%d", o.left, o.top, o.w, o.h, o.priority);
			}
		}
		out.push_back(line);
		return true;
	}
	return false;
}

void spriteSize(uint16_t attr0, uint16_t attr1, uint8_t& w, uint8_t& h) {
	static const uint8_t sizes[3][4][2] = {
		{ { 8, 8 }, { 16, 16 }, { 32, 32 }, { 64, 64 } },
		{ { 16, 8 }, { 32, 8 }, { 32, 16 }, { 64, 32 } },
		{ { 8, 16 }, { 8, 32 }, { 16, 32 }, { 32, 64 } },
	};
	const int shape = attr0 >> 14, size = attr1 >> 14;
	if (shape > 2) {
		w = h = 0;
		return;
	}
	w = sizes[shape][size][0];
	h = sizes[shape][size][1];
}

// The name of a place as the game writes it, in capitals for the overlay's font.
std::string placeName(mCore* core, int place) {
	const Game& g = *co.game;
	const int index = place - g.firstPlace;
	if (index < 0 || index > 250) {
		return std::string();
	}
	const uint32_t text = core->busRead32(core, g.placeNames + index * g.placeStride);
	if (text < 0x08000000 || text >= 0x0A000000) {
		return std::string();
	}
	static const char kAccents[] = "?AAACEEEEIIIIOOOOUUUNS"; // 0x00-0x15 then the lower case ones
	std::string out;
	for (int i = 0; i < 24; ++i) {
		const uint8_t c = core->busRead8(core, text + i);
		if (c == 0xFF) {
			break;
		}
		char a = 0;
		if (c >= 0xBB && c <= 0xD4) {
			a = char('A' + c - 0xBB);
		} else if (c >= 0xD5 && c <= 0xEE) {
			a = char('A' + c - 0xD5);
		} else if (c >= 0xA1 && c <= 0xAA) {
			a = char('0' + c - 0xA1);
		} else if (c == 0x00 || c == 0xFE || c == 0xB4) {
			a = ' ';
		} else if (c == 0xAE) {
			a = '-';
		} else if (c == 0xAD) {
			a = '.';
		} else if (c >= 0x01 && c <= 0x15) {
			a = kAccents[c];
		} else if (c >= 0x16 && c <= 0x2B) {
			a = kAccents[c - 0x15];
		}
		if (a) {
			out += a;
		}
	}
	return out;
}

void writeLog(const char* state) {
	if (co.frame % 30 || state == co.lastLog) {
		return;
	}
	std::lock_guard<std::mutex> g(gLogLock);
	if (!logOpen()) {
		return;
	}
	co.lastLog = state;
	fprintf(co.log, "%u %s\n", co.frame, state);
	fflush(co.log);
}

// Bits 4-7 of Wire.visible: the world the player walks in, the same maps for the same number.
// Emerald 1, Fire Red and Leaf Green 2 (one region, the same maps), Ruby and Sapphire 3 (Hoenn
// again, but numbered before Emerald added its maps).  0 from a mod before it (it
// was not said): taken as ours, as then.
uint8_t myWorld() {
	if (!co.game && !co.gb) {
		return 15;
	}
	if (co.gb) {
		return co.gb->world;
	}
	if (co.game->world) {
		return co.game->world;
	}
	return strcmp(co.game->code, "BPE") == 0 ? 1 : 2;
}

bool sameWorld(const Wire& w) {
	const uint8_t theirs = uint8_t(w.visible >> 4);
	return theirs == 0 || theirs == myWorld();
}

void checkEnvironment(mCore* core) {
	co.checked = true;
	if (core->platform(core) == mPLATFORM_GB) {
		char title[17] = {};
		for (int i = 0; i < 16; ++i) {
			title[i] = char(core->busRead8(core, 0x134 + i));
		}
		const uint16_t sum = uint16_t((core->busRead8(core, 0x14E) << 8) | core->busRead8(core, 0x14F));
		for (const GbGame& g : kGbGames) {
			if (!strncmp(title, g.title, strlen(g.title)) && (!g.checksum || g.checksum == sum)) {
				co.gb = &g;
			}
		}
	} else {
		char code[4] = {};
		for (int i = 0; i < 3; ++i) {
			code[i] = char(core->busRead8(core, 0x080000AC + i));
		}
		for (const Game& g : kGames) {
			if (!strncmp(code, g.code, 3)) {
				co.game = &g;
			}
		}
	}
	co.pmd = PmdRed::isRed(core);
	// GBA_GHOST=dx,dy[;dx,dy...]: fake players a few tiles away, each one a little later than the last.
	if (const char* g = getenv("GBA_GHOST")) {
		std::stringstream list(g);
		std::string item;
		while (std::getline(list, item, ';') && co.ghosts.size() < size_t(kSeats - 1)) {
			int dx = 0, dy = 0;
			if (sscanf(item.c_str(), "%d,%d", &dx, &dy) == 2) {
				co.ghosts.emplace_back(dx, dy);
			}
		}
	}
	const char* mode = getenv("POKECOOP_GBA_MODE");
	if ((co.game || co.gb || co.pmd) && mode && (!strcmp(mode, "host") || !strcmp(mode, "join"))) {
		co.mode = mode;
		if (const char* v = getenv("POKECOOP_GBA_CODE")) {
			co.code = v;
		}
		if (const char* v = getenv("POKECOOP_GBA_CODEFILE")) {
			co.codeFile = v;
		}
		if (const char* v = getenv("POKECOOP_GBA_NAME")) {
			co.name = v;
		}
		co.online = true;
		if (co.pmd) {
			PmdRed::configure(co.name, co.mode == "host");
		}
		std::thread(networkThread).detach();
		if (co.mode != "host") {
			std::thread(mailboxThread).detach();
		}
	}
}

uint32_t hashLook(const Look& l) {
	uint32_t h = 2166136261u ^ l.width ^ (l.height << 8);
	for (uint16_t c : l.palette) {
		h = (h ^ c) * 16777619u;
	}
	for (uint8_t b : l.tiles) {
		h = (h ^ b) * 16777619u;
	}
	return h;
}

std::string nameOf(const Partner& p) {
	return std::string(p.wire.name, std::min<size_t>(p.wire.nameLen, sizeof(p.wire.name)));
}

// ---------------------------------------------------------------------------
// The Game Boy games: the hero stays in the middle of the screen (64, 60), the map scrolls.
// ---------------------------------------------------------------------------

// A colour of the image as the GBA writes it (5 bits a channel), for a Look's palette.
uint16_t toGba(uint32_t c) {
	const int r = (c & 0xFF) >> 3, g = ((c >> 8) & 0xFF) >> 3, b = ((c >> 16) & 0xFF) >> 3;
	return uint16_t(r | (g << 5) | (b << 10));
}

// Another player's sprite on a Game Boy screen: nothing of the game drawn over it.
void drawFlat(const Look& look, int left, int top, bool hflip) {
	const int w = look.width, h = look.height;
	if (!w || !h || look.tiles.size() < size_t(w * h / 2)) {
		return;
	}
	const int tilesPerRow = w / 8;
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			const int tile = (y / 8) * tilesPerRow + x / 8;
			const uint8_t pair = look.tiles[tile * 32 + (y % 8) * 4 + (x % 8) / 2];
			const int index = (x & 1) ? pair >> 4 : pair & 15;
			if (index) {
				plot(left + (hflip ? w - 1 - x : x), top + y, fromGba(look.palette[index]));
			}
		}
	}
}

// The player on a Game Boy map: where they are (tile * 16, plus the steps the screen has scrolled
// since the last tile seen standing still) and their 16x16 sprite, its four objects at the middle
// of the screen, coloured as the image shows them (any palette: Game Boy, Super Game Boy, Color).
// A box or a menu of the game on the screen (a dialogue, START): its corners are font tiles, 0x79
// to 0x7E, that no map uses.  The other players are not drawn over it, and A then is the game's.
bool gbBoxShown(mCore* core) {
	for (int i = 0; i < 20 * 18; ++i) {
		const uint8_t t = rd8(core, co.gb->tilemap + i);
		if (t >= 0x79 && t <= 0x7E) {
			return true;
		}
	}
	return false;
}

bool gbReadMe(mCore* core, Wire& me, Look& look, int& centerX, int& centerY) {
	const GbGame& g = *co.gb;
	const GB* gb = static_cast<const GB*>(core->board);
	const uint8_t scx = gb->memory.io[GB_REG_SCX], scy = gb->memory.io[GB_REG_SCY];
	const int dx = int(int8_t(uint8_t(scx - co.gbScx))), dy = int(int8_t(uint8_t(scy - co.gbScy)));
	co.gbScx = scx;
	co.gbScy = scy;
	const uint8_t group = g.mapGroup ? rd8(core, g.mapGroup) : 0, num = rd8(core, g.mapNum);
	const bool battle = rd8(core, g.battle) != 0;
	// The hero's four objects: at (64, 60) to (80, 76) on the screen.
	int found = 0;
	uint8_t pixels[16][16] = {};
	for (int i = 0; i < 40 && found < 4; ++i) {
		const uint8_t* o = &gb->video.oam.raw[i * 4];
		const int top = int(o[0]) - 16, left = int(o[1]) - 8;
		if ((top != 60 && top != 68) || (left != 64 && left != 72)) {
			continue;
		}
		const uint8_t tile = o[2], attr = o[3];
		const bool cgb = (gb->model & GB_MODEL_CGB) != 0;
		const uint8_t* data = gb->video.vram + ((cgb && (attr & 8)) ? 0x2000 : 0) + tile * 16;
		for (int y = 0; y < 8; ++y) {
			const int row = (attr & 0x40) ? 7 - y : y;
			const uint8_t lo = data[row * 2], hi = data[row * 2 + 1];
			for (int x = 0; x < 8; ++x) {
				const int bit = (attr & 0x20) ? x : 7 - x;
				const int index = ((lo >> bit) & 1) | (((hi >> bit) & 1) << 1);
				if (index) {
					pixels[top - 60 + y][left - 64 + x] = 1;
				}
			}
		}
		++found;
	}
	const bool field = !battle && found == 4 && gPixels;
	if (group != co.lastGroup || num != co.lastNum || std::abs(dx) > 8 || std::abs(dy) > 8) {
		co.anchored = false;
		co.lastGroup = group;
		co.lastNum = num;
		co.gbScrollX = co.gbScrollY = 0;
	} else {
		co.gbScrollX += dx;
		co.gbScrollY += dy;
	}
	co.gbStill = (dx || dy) ? 0 : co.gbStill + 1;
	if (field && co.gbStill >= 2) {
		co.anchorX = rd8(core, g.xCoord) * 16 - co.gbScrollX;
		co.anchorY = rd8(core, g.yCoord) * 16 - co.gbScrollY;
		co.anchored = true;
	}
	if (field) {
		me.mapGroup = group;
		me.mapNum = num;
		me.place = 0;
		me.x = co.anchorX + co.gbScrollX;
		me.y = co.anchorY + co.gbScrollY;
		me.cornerX = -8;
		me.cornerY = -8;
		me.width = me.height = 16;
		// Bit 3: on land (generation 1: wWalkBikeSurfState 2 on the water; 2: wPlayerState 4).  The
		// place: the map one leaves a building for (generation 1's wLastMap), for REJOINDRE.
		const bool water = g.gen == 1 ? rd8(core, g.mapNum + 0x3A2) == 2 : rd8(core, g.gen == 2 && !strcmp(g.title, "PM_CRYSTAL") ? 0xD95D : 0xD682) == 4;
		me.visible = uint8_t((co.anchored ? 1 : 0) | (water ? 0 : 8) | (myWorld() << 4));
		me.place = g.gen == 1 ? uint8_t(rd8(core, g.mapNum + 7)) : 0;
		look.width = look.height = 16;
		look.tiles.assign(16 * 16 / 2, 0);
		int colours = 1;
		for (int y = 0; y < 16; ++y) {
			for (int x = 0; x < 16; ++x) {
				if (!pixels[y][x]) {
					continue;
				}
				const uint16_t c = toGba(gPixels[(60 + y + gOriginY) * gStride + 64 + x + gOriginX]);
				int index = 1;
				while (index < colours && look.palette[index] != c) {
					++index;
				}
				if (index == colours) {
					if (colours == 16) {
						index = 15;
					} else {
						look.palette[colours++] = c;
					}
				}
				const int tile = (y / 8) * 2 + x / 8, at = tile * 32 + (y % 8) * 4 + (x % 8) / 2;
				look.tiles[at] |= uint8_t((x & 1) ? index << 4 : index);
			}
		}
		me.look = hashLook(look);
		centerX = 72;
		centerY = 68;
		const size_t n = std::min<size_t>(co.name.size(), sizeof(me.name));
		me.nameLen = uint8_t(n);
		memcpy(me.name, co.name.data(), n);
	}
	co.myField = field && co.anchored;
	co.myX = me.x;
	co.myY = me.y;
	co.myGroup = me.mapGroup;
	co.myNum = me.mapNum;
	// The way the hero looks, as the GBA games give it: 1 down, 2 up, 3 left, 4 right.
	const uint8_t d = rd8(core, g.direction);
	if (g.gen == 1) {
		co.myDir = d == 4 ? 1 : d == 8 ? 2 : d == 2 ? 3 : d == 1 ? 4 : 0;
	} else {
		co.myDir = d == 0 ? 1 : d == 4 ? 2 : d == 8 ? 3 : d == 12 ? 4 : 0;
	}
	return field;
}

void coopFrame(mCore* core) {
	if (!co.checked) {
		checkEnvironment(core);
	}
	if ((!co.game && !co.gb) || (!co.online && co.ghosts.empty())) {
		return;
	}
	++co.frame;
	Wire me{};
	me.magic[0] = 'G';
	me.magic[1] = '3';
	Look myLook;
	int myCenterX = 0, myCenterY = 0;
	bool field = false;
	if (co.gb) {
		field = gbReadMe(core, me, myLook, myCenterX, myCenterY);
	} else {
		const Game& g = *co.game;

		// The player: the object event the game numbers 0xFF, active.
		uint32_t player = 0;
		for (int i = 0; i < 16; ++i) {
			const uint32_t e = g.objectEvents + i * 0x24;
			if ((rd32(core, e) & 1) && rd8(core, e + 8) == 0xFF) {
				player = e;
				break;
			}
		}
		const uint32_t save = saveBlock(core, g.saveBlock1Ptr);
		field = player && save >= 0x02000000 && save < 0x02040000;
		if (field) {
			me.mapGroup = rd8(core, save + 4);
			me.mapNum = rd8(core, save + 5);
			me.place = rd8(core, g.mapHeader + 0x14);
			const int cx = rds16(core, player + 0x10), cy = rds16(core, player + 0x12);
			const int px = rds16(core, player + 0x14), py = rds16(core, player + 0x16);
			const uint32_t sprite = g.sprites + rd8(core, player + 4) * 0x44;
			const int sx = rds16(core, sprite + 0x20), sy = rds16(core, sprite + 0x22);
			if (me.mapGroup != co.lastGroup || me.mapNum != co.lastNum) {
				co.anchored = false;          // a new map: its sprites start from elsewhere
				co.lastGroup = me.mapGroup;
				co.lastNum = me.mapNum;
			}
			// Standing still, the sprite tells where the map's origin is for this camera; walking, the
			// sprite moves one pixel at a time with the player, and the tile has already changed.
			if (cx == px && cy == py && rds16(core, sprite + 0x24) == 0) {
				co.anchorX = cx * 16 - sx;
				co.anchorY = cy * 16 - sy;
				co.anchored = true;
			}
			me.x = sx + co.anchorX;
			me.y = sy + co.anchorY;
			me.x2 = rds16(core, sprite + 0x24);
			me.y2 = rds16(core, sprite + 0x26);
			me.cornerX = int8_t(rd8(core, sprite + 0x28));
			me.cornerY = int8_t(rd8(core, sprite + 0x29));
			const uint16_t attr0 = rd16(core, sprite), attr1 = rd16(core, sprite + 2), attr2 = rd16(core, sprite + 4);
			const uint8_t flags = rd8(core, sprite + 0x3E);
			// Bit 0: shown; bits 1-2: its priority among the layers (a bridge, a roof...); bit 3: on land
			// (not surfing, not diving), where another player may come to (REJOINDRE); bits 4-7: the
			// world (myWorld).
			const bool onLand = !(rd8(core, g.playerAvatar) & 0x18);
			me.visible = uint8_t((co.anchored && (flags & 1) && !(flags & 4) ? 1 : 0) | (((attr2 >> 10) & 3) << 1) | (onLand ? 8 : 0) |
			                     (myWorld() << 4));
			me.hflip = (attr0 & 0x100) ? 0 : (attr1 >> 12) & 1;
			spriteSize(attr0, attr1, me.width, me.height);
			myLook.width = me.width;
			myLook.height = me.height;
			// The palette before any fade: the others see the player as they are, and fade them with
			// their own screen.  The fade of this screen is the one on the player's own palette.
			const uint32_t slot = attr2 >> 12;
			uint16_t shown[16];
			for (int i = 0; i < 16; ++i) {
				myLook.palette[i] = rd16(core, g.paletteUnfaded + 0x200 + slot * 32 + i * 2);
				shown[i] = rd16(core, 0x05000200 + slot * 32 + i * 2);
			}
			findFade(myLook.palette, shown);
			const uint32_t tiles = 0x06010000 + (attr2 & 0x3FF) * 32;
			myLook.tiles.resize(me.width * me.height / 2);
			for (size_t i = 0; i < myLook.tiles.size(); ++i) {
				myLook.tiles[i] = rd8(core, tiles + i);
			}
			me.look = hashLook(myLook);
			myCenterX = sx + rds16(core, g.coordOffset);
			myCenterY = sy + rds16(core, g.coordOffsetY ? g.coordOffsetY : g.coordOffset + 2);
			const size_t n = std::min<size_t>(co.name.size(), sizeof(me.name));
			me.nameLen = uint8_t(n);
			memcpy(me.name, co.name.data(), n);
		}
		co.myField = field && co.anchored;
		co.myX = me.x;
		co.myY = me.y;
		co.myGroup = me.mapGroup;
		co.myNum = me.mapNum;
		co.myDir = field ? int(rd8(core, player + 0x18) & 0x0F) : 0;
	}

	std::string roomCode;
	bool linkUp = false;
	int mySeat = -1;
	{
		std::lock_guard<std::mutex> lock(co.lock);
		mySeat = co.linkUp ? co.seat : -1;
		if (field && co.online) {
			if (memcmp(&me, &co.out, sizeof(me))) {
				co.out = me;
				co.outDirty = true;
			}
			if (me.look != co.lookSent && !myLook.tiles.empty()) {
				std::vector<uint8_t> blob(6 + 32 + myLook.tiles.size());
				blob[0] = myLook.width;
				blob[1] = myLook.height;
				memcpy(blob.data() + 4, myLook.palette, 32);
				memcpy(blob.data() + 36, myLook.tiles.data(), myLook.tiles.size());
				co.lookOut = blob;
				co.lookDirty = true;
				co.lookSent = me.look;
			}
		}
		for (int s = 0; s < kSeats; ++s) {
			Inbox& in = co.inbox[s];
			Partner& p = co.partners[s];
			if (in.left) {
				in.left = false;
				p = Partner();
			}
			if (in.lookFresh) {
				in.lookFresh = false;
				if (in.look.size() >= 36) {
					p.look.width = in.look[0];
					p.look.height = in.look[1];
					memcpy(p.look.palette, in.look.data() + 4, 32);
					p.look.tiles.assign(in.look.begin() + 36, in.look.end());
				}
			}
			if (in.wireFresh) {
				in.wireFresh = false;
				if (in.wire.magic[0] == 'G' && in.wire.magic[1] == '3') {
					const bool jump = !p.known || in.wire.mapGroup != p.wire.mapGroup || in.wire.mapNum != p.wire.mapNum ||
					                  std::abs(in.wire.x - p.wire.x) > 64 || std::abs(in.wire.y - p.wire.y) > 64;
					p.wire = in.wire;
					p.known = true;
					p.seenMs = nowMs();
					if (jump) {
						p.shownX = float(p.wire.x);
						p.shownY = float(p.wire.y);
					}
				}
			}
		}
		linkUp = co.linkUp;
		roomCode = co.roomCode;
	}
	if (co.online) {
		for (Partner& p : co.partners) {
			// A position comes at least every second from a player still there.
			if (p.known && (!linkUp || nowMs() - p.seenMs > 5000)) {
				p = Partner();
			}
		}
	}
	if (!co.ghosts.empty() && field) {
		// Test lab: the player as they were half a second ago (then a quarter more for each next
		// one), a few tiles away.
		co.ghostTrail.emplace_back(me, myLook);
		while (co.ghostTrail.size() > 30 + 15 * co.ghosts.size()) {
			co.ghostTrail.pop_front();
		}
		for (size_t k = 0; k < co.ghosts.size(); ++k) {
			const size_t delay = 30 + 15 * k;
			if (co.ghostTrail.size() <= delay) {
				continue;
			}
			const std::pair<Wire, Look>& then = co.ghostTrail[co.ghostTrail.size() - 1 - delay];
			Partner& p = co.partners[k + 1];
			p.wire = then.first;
			p.look = then.second;
			p.wire.x += co.ghosts[k].first * 16;
			p.wire.y += co.ghosts[k].second * 16;
			const std::string name = "GHOST" + std::to_string(k + 1);
			memset(p.wire.name, 0, sizeof(p.wire.name));
			memcpy(p.wire.name, name.data(), name.size());
			p.wire.nameLen = uint8_t(name.size());
			if (!p.known) {
				p.shownX = float(p.wire.x);
				p.shownY = float(p.wire.y);
			}
			p.known = true;
			p.seenMs = nowMs();
		}
	}

	// The other players on this map, the farthest up first so the nearer ones stand in front.
	std::vector<Partner*> here, elsewhere;
	for (Partner& p : co.partners) {
		if (!p.known) {
			continue;
		}
		p.shownX += (p.wire.x - p.shownX) * 0.5f;
		p.shownY += (p.wire.y - p.shownY) * 0.5f;
		if (field && p.wire.mapGroup == me.mapGroup && p.wire.mapNum == me.mapNum && sameWorld(p.wire)) {
			here.push_back(&p);
		} else {
			elsewhere.push_back(&p);
		}
	}
	std::stable_sort(here.begin(), here.end(), [](const Partner* a, const Partner* b) { return a->shownY < b->shownY; });
	struct Label {
		int x, y;
		std::string text;
	};
	std::vector<Label> labels;
	int drawn = 0;
	gDrawStats.clear();
	const bool showing = field && (co.gb ? !gbBoxShown(core) : gScreen.overworld);
	for (Partner* p : here) {
		if (!showing || !co.anchored || !(p->wire.visible & 1)) {
			continue;
		}
		const int centerX = myCenterX + int(std::lround(p->shownX)) - me.x;
		const int centerY = myCenterY + int(std::lround(p->shownY)) - me.y;
		const int left = centerX + p->wire.x2 + p->wire.cornerX;
		const int top = centerY + p->wire.y2 + p->wire.cornerY;
		if (left > -64 && left < gGameW + 64 && top > -64 && top < gGameH + 64) {
			if (co.gb) {
				drawFlat(p->look, left, top, p->wire.hflip);
			} else {
				drawSprite(p->look, left, top, p->wire.hflip, (p->wire.visible >> 1) & 3);
			}
			const std::string name = nameOf(*p);
			labels.push_back({ centerX - int(name.size()) * 2, top - 3, name });
			++drawn;
		}
	}
	// The names over all the sprites: a sprite never hides one.
	for (const Label& l : labels) {
		drawText(l.x, l.y, l.text, gbaColour(31, 31, 31));
	}
	// The bubbles over the heads (SALUER in the L+R panel): the others', and this player's own.
	if (showing && co.anchored) {
		const auto put = [](int x, int y, uint8_t r, uint8_t g, uint8_t b) {
			if (!underWindow(x, y)) {
				plot(x, y, rgb(r, g, b));
			}
		};
		for (Partner* p : here) {
			const int seat = int(p - co.partners);
			const int id = seat >= 0 && seat < kSeats ? gEmotes[seat].load() : 0;
			if (id && (p->wire.visible & 1)) {
				const int centerX = myCenterX + int(std::lround(p->shownX)) - me.x;
				const int top = myCenterY + int(std::lround(p->shownY)) - me.y + p->wire.y2 + p->wire.cornerY;
				CoopTrade::Session::drawEmote(gGameW, gGameH, put, centerX, top - 9, id);
			}
		}
		const int id = mySeat >= 0 && mySeat < kSeats ? gEmotes[mySeat].load() : 0;
		if (id) {
			CoopTrade::Session::drawEmote(gGameW, gGameH, put, myCenterX, myCenterY + me.y2 + me.cornerY - 1, id);
		}
	}
	if (co.online && showing) {
		if (!linkUp && !roomCode.empty()) {
			drawText(3, 3, "SALON " + roomCode, gbaColour(31, 27, 11));
		} else if (linkUp) {
			// Where the others are, as the game names it (a town, a route); the same place's other
			// rooms and floors share its name.
			int line = 0;
			for (const Partner* p : elsewhere) {
				// (another game's place numbers name nothing here)
				std::string where = !sameWorld(p->wire) ? std::string("AUTRE JEU") : co.gb ? std::string("AILLEURS") : placeName(core, p->wire.place);
				if (where.empty()) {
					where = "AILLEURS";
				}
				drawText(3, 3 + 8 * line++, nameOf(*p) + " : " + where, gbaColour(25, 27, 31));
			}
		}
	}
	char state[400];
	int at = snprintf(state, sizeof(state), "terrain=%d carte=%d.%d ancre=%d lien=%d potes=%d ici=%d dessines=%d moi=%d,%d", field,
	                  me.mapGroup, me.mapNum, co.anchored, linkUp, int(here.size() + elsewhere.size()), int(here.size()), drawn, me.x, me.y);
	for (int s = 0; s < kSeats && at > 0 && at < int(sizeof(state)) - 40; ++s) {
		const Partner& p = co.partners[s];
		if (p.known) {
			at += snprintf(state + at, sizeof(state) - at, " p%d=%d.%d:%d,%d", s, p.wire.mapGroup, p.wire.mapNum, p.wire.x, p.wire.y);
		}
	}
	writeLog(state);
	if (lab.on && co.frame % 30 == 0) {
		if (FILE* f = fopen(labPath("coop.txt").c_str(), "w")) {
			fprintf(f, "%s\n", state);
			fclose(f);
		}
	}
}

// ---------------------------------------------------------------------------
// The roulette mod (POKECOOP_MODS=roulette): hold Select, bet the game's money.
// ---------------------------------------------------------------------------

// The money is in the first save block, the key that hides it in the second: the two blocks
// move around in memory, their addresses sit next to each other.
struct MoneyPlace {
	const char* code;
	uint32_t saveBlock1Ptr;    // gSaveBlock1Ptr
	uint32_t saveBlock2Ptr;    // gSaveBlock2Ptr: right after it in Emerald, before it in the French Fire Red
	uint32_t money;            // in save block 1
	uint32_t key;              // encryptionKey, in save block 2
};
const MoneyPlace kMoney[] = {
	{ "BPE", 0x03005D8C, 0x03005D90, 0x490, 0xAC },
	{ "BPR", 0x03004F58, 0x03004F5C, 0x290, 0xF20 },
	{ "BPG", 0x03004F58, 0x03004F5C, 0x290, 0xF20 },
	{ "AXV", 0x02025734, 0x02024EA4, 0x490, 0 },    // Ruby and Sapphire: the money in clear
	{ "AXP", 0x02025734, 0x02024EA4, 0x490, 0 },
};

struct GbaMoney : CoopRoulette::Money {
	mCore* core = nullptr;
	const MoneyPlace* place = nullptr;

	bool where(uint32_t& money, uint32_t& key) {
		if (!core || !place) {
			return false;
		}
		const uint32_t b1 = saveBlock(core, place->saveBlock1Ptr), b2 = saveBlock(core, place->saveBlock2Ptr);
		const auto inRam = [](uint32_t a) { return a >= 0x02000000 && a < 0x02040000; };
		if (!inRam(b1) || !inRam(b2)) {
			return false;          // before the save is loaded
		}
		money = b1 + place->money;
		key = place->key ? rd32(core, b2 + place->key) : 0;
		return true;
	}
	bool read(uint32_t& value) override {
		uint32_t at, key;
		if (!where(at, key)) {
			return false;
		}
		value = rd32(core, at) ^ key;
		return value <= 999999;
	}
	bool write(uint32_t value) override {
		uint32_t at, key;
		if (!where(at, key)) {
			return false;
		}
		core->busWrite32(core, at, value ^ key);
		return true;
	}
	// playTimeHours (16 bits), playTimeMinutes and playTimeSeconds, at 0x0E in save block 2:
	// they only run once a game is continued or started.
	bool timed() const override {
		return true;
	}
	bool clock(uint32_t& seconds) override {
		if (!core || !place) {
			return false;
		}
		const uint32_t b2 = saveBlock(core, place->saveBlock2Ptr);
		if (b2 < 0x02000000 || b2 >= 0x02040000) {
			return false;
		}
		const uint32_t hm = rd32(core, b2 + 0x0C);   // 0x0C-0x0D: trainer id; hours; minutes
		seconds = (hm >> 16) * 3600u + core->busRead8(core, b2 + 0x10) * 60u + core->busRead8(core, b2 + 0x11);
		return true;
	}
	const char* missing() const override {
		return place ? "COMMENCE OU CHARGE UNE PARTIE" : "JEU NON PRIS EN CHARGE";
	}
};

bool rouletteWanted() {
	static const bool wanted = [] {
		const char* mods = getenv("POKECOOP_MODS");
		const char* gift = getenv("POKECOOP_MONEY_ADD");     // the money asked for in the launcher
		return (mods && (strstr(mods, "roulette") || strstr(mods, "blackjack"))) || (gift && *gift);
	}();
	return wanted;
}

struct RouletteMod {
	bool checked = false, on = false;
	std::mutex lock;           // the keys come from the interface's thread
	CoopBlackjack::Casino roulette;   // the roulette (Select) and the blackjack (Start)
	GbaMoney money;
	std::atomic<uint32_t> realKeys{ 0 };
};
RouletteMod rm;

void rouletteCheck(mCore* core) {
	if (rm.checked) {
		return;
	}
	rm.checked = true;
	rm.on = rouletteWanted();
	rm.roulette.configure();
	char code[4] = {};
	for (int i = 0; i < 3; i++) {
		code[i] = char(core->busRead8(core, 0x080000AC + i));
	}
	for (const MoneyPlace& m : kMoney) {
		if (!strncmp(code, m.code, 3)) {
			rm.money.place = &m;
		}
	}
}

// Each frame: the keys the game gets, and the roulette over the picture.
void rouletteFrame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	rouletteCheck(core);
	if (!rm.on) {
		return;
	}
	std::lock_guard<std::mutex> g(rm.lock);
	if (pixels && width >= 240 && height >= 160) {
		rm.roulette.draw(int(width), int(height), [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
			pixels[y * stride + x] = rgb(r, gr, b);
		});
	}
}

// ---------------------------------------------------------------------------
// The player's look (CoopLook.h): L and R held, the sex and the outfit's colour.  The others see
// it as they see the player: the picture the game draws, sent with its palette.
// ---------------------------------------------------------------------------

// The co-op's table of the game (inside GbaLook, Game is CoopLook's).
using CoopGame = Game;

void sendEmote(int id);
int mySeatForEmote();

struct GbaLook : CoopLook::Game {
	mCore* core = nullptr;
	const CoopGame* game = nullptr;
	bool onMap = false;        // this frame: the player walks the map (not a menu screen, not a battle)

	uint32_t saveBlock2() const {
		const uint32_t b = saveBlock(core, game->saveBlock2Ptr);
		return b >= 0x02000000 && b < 0x02040000 ? b : 0;
	}
	int sex() override {
		if (!core || !game || !onMap) {
			return -1;
		}
		const uint32_t b = saveBlock2();
		return b ? (rd8(core, b + 8) ? 1 : 0) : -1;
	}
	bool setSex(int sex, std::string& why) override {
		const uint32_t b = core && game && onMap ? saveBlock2() : 0;
		if (!b) {
			why = "PAS ICI : RETOURNE SUR LA CARTE";
			return false;
		}
		// The game draws its hero again for the state it is in, on foot or on a bike (the
		// transition flags, read at the player's next step).  Surfing or diving, it would mean the
		// game's own way down from the water: not there.
		const uint8_t flags = uint8_t(rd8(core, game->playerAvatar));
		const uint8_t state = flags & 0x07;     // on foot 1, Mach bike 2, Acro bike 4 (Fire Red: its bike 2)
		if (!state || (flags & 0x18)) {
			why = "SEULEMENT SUR LA TERRE FERME";
			return false;
		}
		core->busWrite8(core, b + 8, uint8_t(sex));                    // the save's
		core->busWrite8(core, game->playerAvatar + 7, uint8_t(sex));   // the one the hero is drawn from
		core->busWrite8(core, game->playerAvatar + 1, state);          // the same state again: drawn anew
		return true;
	}

	// REJOINDRE: the game's own warp, run by its script engine from the four words of data of
	// the global script context (in IWRAM, unused by the warp): warp group num 0xFF x y; end.
	// Only to a map this player has been to (kept in lieux.txt) or a town or city the game says
	// is visited (its fly flags): nothing of the story is skipped.  Not onto the water: the other
	// player must be on land.
	struct Script {
		const char* code;
		uint32_t status;       // sGlobalScriptContextStatus: 0 running, 1 waiting, 2 off
		uint32_t context;      // sGlobalScriptContext (its data[] at +0x64)
		uint32_t flagsInSb1;   // the flags in save block 1
		uint32_t flyFlag;      // the first town's fly flag, for the map section firstSec
		int firstSec, lastSec;
	};
	// Emerald: FLAG_VISITED_* = 0x86F + the map section, 0 to 15 (checked in the lab).  Fire Red
	// and Leaf Green (pret/pokefirered script.c): the same variables with an unused word before
	// each context, so 0xF4 before sLockFieldControls (0x03000F9C, found in the lab) as in
	// Emerald; the flags at 0xEE0, FLAG_WORLD_MAP_PALLET_TOWN 0x890 for MAPSEC_PALLET_TOWN 0x58
	// to MAPSEC_SAFFRON_CITY 0x62, in the same order.
	static const Script* script(const char* code) {
		static const Script kScripts[] = {
			{ "BPE", 0x03000E38, 0x03000E40, 0x1270, 0x86F, 0, 15 },
			{ "BPR", 0x03000EA8, 0x03000EB0, 0xEE0, 0x890, 0x58, 0x62 },
			{ "BPG", 0x03000EA8, 0x03000EB0, 0xEE0, 0x890, 0x58, 0x62 },
			// Ruby and Sapphire: FLAG_VISITED_LITTLEROOT_TOWN 0x80F for MAPSEC_LITTLEROOT_TOWN 0 (pokeruby).
			{ "AXV", 0x030005B0, 0x030005B8, 0x1220, 0x80F, 0, 15 },
			{ "AXP", 0x030005B0, 0x030005B8, 0x1220, 0x80F, 0, 15 },
		};
		for (const Script& k : kScripts) {
			if (code && !strncmp(code, k.code, 3)) {
				return &k;
			}
		}
		return nullptr;
	}
	static void runWarp(mCore* core, const Script& sc, const uint8_t (&bytes)[9]) {
		for (uint32_t k = 0; k < 16; ++k) {
			core->busWrite8(core, sc.context + 0x64 + k, k < sizeof(bytes) ? bytes[k] : 0);
		}
		core->busWrite32(core, sc.context, 0x00000100);          // stackDepth 0, bytecode, comparison 0
		core->busWrite32(core, sc.context + 4, 0);
		core->busWrite32(core, sc.context + 8, sc.context + 0x64);
		core->busWrite8(core, sc.status, 0);                       // running from the game's next frame
	}
	std::vector<int> seats;                // the players one can be sent to, in seat order
	std::vector<uint16_t> visited;         // (group << 8) | number, sorted
	std::string visitedPath;
	bool visitedLoaded = false;

	void loadVisited() {
		if (visitedLoaded) {
			return;
		}
		visitedLoaded = true;
		const char* dir = std::getenv("POKECOOP_MOD_STATE");
		if (!dir || !*dir) {
			return;
		}
		visitedPath = std::string(dir) + "/lieux.txt";
		if (FILE* f = CoopRoulette::file::open(visitedPath, "rb")) {
			int a = 0, b = 0;
			while (std::fscanf(f, "%d %d", &a, &b) == 2) {
				if (a >= 0 && a < 256 && b >= 0 && b < 256) {
					visited.push_back(uint16_t(a << 8 | b));
				}
			}
			std::fclose(f);
			std::sort(visited.begin(), visited.end());
			visited.erase(std::unique(visited.begin(), visited.end()), visited.end());
		}
	}
	// Each frame on the field: this map is one the player has been to.
	void noteMap(uint8_t group, uint8_t num) {
		loadVisited();
		const uint16_t key = uint16_t(group << 8 | num);
		const auto at = std::lower_bound(visited.begin(), visited.end(), key);
		if (at != visited.end() && *at == key) {
			return;
		}
		visited.insert(at, key);
		if (visitedPath.empty()) {
			return;
		}
		std::string text;
		for (uint16_t k : visited) {
			text += std::to_string(k >> 8) + " " + std::to_string(k & 0xFF) + "\n";
		}
		const std::string temp = visitedPath + ".tmp";
		if (FILE* f = CoopRoulette::file::open(temp, "wb")) {
			const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
			if (std::fclose(f) == 0 && ok && !CoopRoulette::file::rename(temp, visitedPath)) {
				CoopRoulette::file::remove(visitedPath);
				CoopRoulette::file::rename(temp, visitedPath);
			}
		}
	}

	int travelers() override {
		seats.clear();
		if (!core || !game || !co.online || !script(game->code)) {
			return 0;
		}
		for (int s = 0; s < kSeats; ++s) {
			if (co.partners[s].known && co.partners[s].wire.magic[0] == 'G' && sameWorld(co.partners[s].wire)) {
				seats.push_back(s);
			}
		}
		return int(seats.size());
	}
	std::string travelerName(int i) override {
		if (i < 0 || i >= int(seats.size())) {
			return std::string();
		}
		const std::string name = CoopTrade::caps(nameOf(co.partners[seats[size_t(i)]]), 10);
		return name.empty() ? std::string("JOUEUR") : name;
	}
	bool canEmote() override {
		return co.online && mySeatForEmote() >= 0;
	}
	void emote(int id) override {
		sendEmote(id);
	}
	int emoteCount() const override {
		return CoopTrade::Session::kEmotes;
	}
	std::string emoteName(int id) const override {
		return CoopTrade::Session::emoteName(id);
	}
	bool travel(int i, std::string& why) override {
		if (i < 0 || i >= int(seats.size()) || !co.partners[seats[size_t(i)]].known) {
			why = "PLUS PERSONNE ICI";
			return false;
		}
		const Wire& w = co.partners[seats[size_t(i)]].wire;
		const std::string name = travelerName(i);
		const Script* sc = game ? script(game->code) : nullptr;
		if (!sc) {
			why = "PAS DANS CE JEU";
			return false;
		}
		if (!onMap || !co.myField || rd8(core, game->lockControls) != 0 || rd8(core, sc->status) != 2) {
			why = "PAS ICI : RETOURNE SUR LA CARTE";
			return false;
		}
		if (w.mapGroup == co.myGroup && w.mapNum == co.myNum && std::abs(w.x - co.myX) <= 32 && std::abs(w.y - co.myY) <= 32) {
			why = "TU ES D" "\x02" "J" "\x02" " PR" "\x02" "S DE " + name;
			return false;
		}
		if (!(w.visible & 8)) {
			why = name + " EST SUR L'EAU";
			return false;
		}
		const uint32_t sb1 = saveBlock(core, game->saveBlock1Ptr);
		if (sb1 < 0x02000000 || sb1 >= 0x02040000) {
			why = "PAS MAINTENANT";
			return false;
		}
		loadVisited();
		const uint16_t key = uint16_t(w.mapGroup << 8 | w.mapNum);
		bool allowed = std::binary_search(visited.begin(), visited.end(), key);
		if (!allowed && w.place >= sc->firstSec && w.place <= sc->lastSec) {
			const uint32_t flag = sc->flyFlag + uint32_t(w.place - sc->firstSec);
			allowed = (rd8(core, sb1 + sc->flagsInSb1 + flag / 8) >> (flag % 8)) & 1;
		}
		if (!allowed) {
			why = "TU N'ES PAS ENCORE ALL" "\x02" " L" "\x01";
			return false;
		}
		// The wire's position is the object's, which counts 7 squares of border (MAP_OFFSET).
		const int tx = w.x / 16 - 7, ty = w.y / 16 - 7;
		if (tx < 0 || ty < 0 || tx > 0x3FFF || ty > 0x3FFF) {
			why = "PAS MAINTENANT";
			return false;
		}
		const uint8_t warp[9] = { 0x39, w.mapGroup, w.mapNum, 0xFF, uint8_t(tx), uint8_t(tx >> 8), uint8_t(ty), uint8_t(ty >> 8), 0x02 };
		runWarp(core, *sc, warp);
		phase = Warping;
		frames = settled = 0;
		toGroup = w.mapGroup;
		toNum = w.mapNum;
		toX = tx + 7;
		toY = ty + 7;
		return true;
	}

	// The warp puts this player on the other's square: then a step aside, the game's own (its
	// collisions), as on the Game Boy: right, left, down, up, the first that moves.
	enum Phase { Idle, Warping, Aside };
	Phase phase = Idle;
	int frames = 0, settled = 0, aside = 0, asideFrames = 0;
	uint8_t toGroup = 0, toNum = 0;
	int toX = 0, toY = 0, fromX = 0, fromY = 0;
	uint32_t steer = 0;
	bool playerAt(int& x, int& y) const;   // the player's square, MAP_OFFSET included
	// Each frame, the keys the game gets: the walk aside once there.
	uint32_t tick(uint32_t keys) {
		if (phase == Idle) {
			return keys;
		}
		const Script* sc = core && game ? script(game->code) : nullptr;
		if (!sc) {
			phase = Idle;
			steer = 0;
			return keys;
		}
		frames++;
		int x = 0, y = 0;
		const bool at = playerAt(x, y);
		if (phase == Warping) {
			const uint32_t sb1 = saveBlock(core, game->saveBlock1Ptr);
			// There once the map is the other's, the player on the square, the fade over (the game
			// lets go of the controls) and the warp's script ended; then 15 frames more, the same.
			const bool there = onMap && at && x == toX && y == toY && sb1 >= 0x02000000 && sb1 < 0x02040000 &&
			                   rd8(core, sb1 + 4) == toGroup && rd8(core, sb1 + 5) == toNum &&
			                   rd8(core, game->lockControls) == 0 && rd8(core, sc->status) == 2;
			settled = there ? settled + 1 : 0;
			if (settled >= 15) {
				phase = Aside;
				aside = asideFrames = 0;
				fromX = x;
				fromY = y;
			} else if (frames > 600) {
				phase = Idle;   // the game did not take it: the player stays where it is
			}
			return keys;
		}
		// Aside: each arrow held up to 30 frames (a turn, then a step), then 24 to settle.  The
		// step starts the moment the square changes: the arrow is let go then, one square only.
		static const uint32_t kDirs[4] = { CoopRoulette::KeyRight, CoopRoulette::KeyLeft, CoopRoulette::KeyDown, CoopRoulette::KeyUp };
		const bool moved = !at || x != fromX || y != fromY;
		if (moved || aside >= 4) {
			steer = 0;
			if (++asideFrames > 24 || aside >= 4) {
				phase = Idle;
			}
		} else if (rd8(core, game->lockControls) != 0) {
			steer = 0;   // a script or a dialogue holds the player: wait, the same arrow after
		} else if (++asideFrames <= 30) {
			steer = kDirs[aside];
		} else {
			steer = 0;
			if (asideFrames > 54) {
				aside++;
				asideFrames = 0;
			}
		}
		return steered(keys);
	}
	uint32_t steered(uint32_t keys) const {
		return phase == Aside ? (keys & ~0xF0u) | steer : keys;
	}
};


struct LookMod {
	bool checked = false, on = false;
	CoopLook::Panel panel;     // under rm.lock: the interface thread reads its keys too
	GbaLook game;
	// The hero's palette as the game loaded it, and as it is now in the game's buffers.
	uint32_t slot = 0xFFFFFFFF;
	uint16_t original[16] = {};
	uint16_t written[16] = {};
	bool haveOriginal = false;
};
LookMod lk;
std::atomic<bool> gLookOn{ false };
std::atomic<bool> gGbOn{ false };   // a Game Boy game in co-op: its keys go through the menu between players

void lookCheck(mCore* core) {
	if (lk.checked) {
		return;
	}
	lk.checked = true;
	char code[4] = {};
	for (int i = 0; i < 3; i++) {
		code[i] = char(core->busRead8(core, 0x080000AC + i));
	}
	for (const Game& g : kGames) {
		if (!strncmp(code, g.code, 3)) {
			lk.game.game = &g;
		}
	}
	lk.on = lk.game.game != nullptr;
	lk.panel.configure();
	gLookOn.store(lk.on);
}

// The player's object event on the map, or 0.
uint32_t playerObject(mCore* core, const Game& g) {
	for (int i = 0; i < 16; ++i) {
		const uint32_t e = g.objectEvents + i * 0x24;
		if ((rd32(core, e) & 1) && rd8(core, e + 8) == 0xFF) {
			return e;
		}
	}
	return 0;
}

bool GbaLook::playerAt(int& x, int& y) const {
	const uint32_t p = core && game ? playerObject(core, *game) : 0;
	if (!p) {
		return false;
	}
	x = rds16(core, p + 0x10);
	y = rds16(core, p + 0x12);
	return true;
}

// Each frame: the hero's clothes in the chosen colour, where the game keeps its palette (the
// unfaded buffer the fades start from, and the shown one with the hardware's when no fade runs).
// A palette the game loads again (a new map, the other hero) is taken as the new original.
void lookOutfit(mCore* core) {
	lk.game.core = core;
	lk.game.onMap = false;
	const Game& g = *lk.game.game;
	const uint32_t player = playerObject(core, g);
	const uint32_t save = saveBlock(core, g.saveBlock1Ptr);
	if (!player || save < 0x02000000 || save >= 0x02040000 || !gScreen.overworld) {
		return;
	}
	lk.game.onMap = true;
	lk.game.noteMap(uint8_t(rd8(core, save + 4)), uint8_t(rd8(core, save + 5)));
	const uint32_t sb2 = lk.game.saveBlock2();
	const int sex = sb2 && rd8(core, sb2 + 8) ? 1 : 0;
	const uint32_t sprite = g.sprites + rd8(core, player + 4) * 0x44;
	const uint32_t slot = rd16(core, sprite + 4) >> 12;
	const uint32_t unfaded = g.paletteUnfaded + 0x200 + slot * 32, faded = unfaded + 0x400, shown = 0x05000200 + slot * 32;
	uint16_t now[16], fadedNow[16];
	for (int i = 0; i < 16; ++i) {
		now[i] = uint16_t(rd16(core, unfaded + i * 2));
		fadedNow[i] = uint16_t(rd16(core, faded + i * 2));
	}
	bool reload = !lk.haveOriginal || slot != lk.slot;
	for (int i = 0; i < 16 && !reload; ++i) {
		reload = now[i] != lk.written[i];
	}
	if (reload) {
		memcpy(lk.original, now, sizeof(now));
		lk.slot = slot;
		lk.haveOriginal = true;
	}
	const int colour = lk.panel.colour();
	const uint16_t mask = g.outfit[sex];
	uint16_t target[16];
	for (int i = 0; i < 16; ++i) {
		target[i] = (mask >> i) & 1 ? CoopLook::recolor(lk.original[i], colour) : lk.original[i];
	}
	memcpy(lk.written, target, sizeof(target));
	if (!memcmp(target, now, sizeof(now))) {
		return;
	}
	// No fade running: the shown palette is the unfaded one, its other colours untouched.
	bool fading = false;
	for (int i = 0; i < 16 && !fading; ++i) {
		fading = !((mask >> i) & 1) && fadedNow[i] != now[i];
	}
	for (int i = 0; i < 16; ++i) {
		if (target[i] == now[i]) {
			continue;
		}
		core->busWrite16(core, unfaded + i * 2, target[i]);
		if (!fading) {
			core->busWrite16(core, faded + i * 2, target[i]);
			core->busWrite16(core, shown + i * 2, target[i]);
		}
	}
}

// Each frame, while a mod holds the keys: what the game gets of the player's own.
// The menu between two players (further down, with the party).
uint32_t tradeKeys(mCore* core, uint32_t keys, bool panelOpen);
bool tradeMenuOpen();

void controlsFrame(mCore* core) {
	std::lock_guard<std::mutex> g(rm.lock);
	uint32_t keys = rm.realKeys.load() & 0x3FF;
	// The L+R panel before the menu between two players, and only while that menu is closed: the
	// A that confirms REJOINDRE stays the panel's until let go, and never reaches the menu as a
	// new press (it opened it, on a player of the map left behind).  The menu does not open
	// while a panel is.
	if (lk.on && !tradeMenuOpen()) {
		keys = lk.panel.filter(keys, lk.game);
	}
	keys = tradeKeys(core, keys, (lk.on && lk.panel.isOpen()) || (rm.on && rm.roulette.isOpen()));
	if (lk.on) {
		keys = lk.game.tick(keys);   // the step aside after REJOINDRE
	}
	if (rm.on) {
		rm.money.core = core;
		keys = rm.roulette.filter(keys, rm.money);
	}
	core->setKeys(core, keys);
}

bool lookLab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out) {
	if (op == "look") {
		// The panel, the sex as the game says it, the hero's palette now.
		std::lock_guard<std::mutex> g(rm.lock);
		std::string line = lk.panel.debug() + " sexe=" + std::to_string(lk.game.sex()) + " carte=" + std::to_string(lk.game.onMap) +
		                   " palette=" + std::to_string(lk.slot);
		char c[8];
		for (int i = 0; i < 16; ++i) {
			snprintf(c, sizeof(c), " %04X", lk.written[i]);
			line += c;
		}
		out.push_back(line);
		return true;
	}
	if (op == "warpto") {
		// warpto <group> <number> <warp>: the game's warp command to that map's warp (a door), as
		// REJOINDRE writes it (to put a lab player somewhere else).
		int g = 0, n = 0, w = 0;
		args >> g >> n >> w;
		const GbaLook::Script* sc = GbaLook::script(lk.game.game ? lk.game.game->code : nullptr);
		if (!sc) {
			out.push_back("warpto: pas dans ce jeu");
			return true;
		}
		const uint8_t warp[9] = { 0x39, uint8_t(g), uint8_t(n), uint8_t(w), 0, 0, 0, 0, 0x02 };
		GbaLook::runWarp(core, *sc, warp);
		out.push_back("warpto " + std::to_string(g) + "." + std::to_string(n) + " sortie " + std::to_string(w));
		return true;
	}
	if (op == "lookcolour") {
		int n = 0;
		args >> n;
		std::lock_guard<std::mutex> g(rm.lock);
		lk.panel.forceColour(n);
		out.push_back("couleur " + std::to_string(lk.panel.colour()));
		return true;
	}
	if (op == "looksex") {
		int n = 0;
		args >> n;
		std::string why;
		lk.game.core = core;
		const bool ok = lk.game.setSex(n, why);
		out.push_back(ok ? "sexe ok" : "sexe refuse : " + why);
		return true;
	}
	return false;
}


// ---------------------------------------------------------------------------
// The Soul Link and level cap mods (POKECOOP_MODS=soullink, plafond): the rules are in
// CoopNuzlocke.h, here is how the third generation keeps its party.
// ---------------------------------------------------------------------------

// A party Pokemon is 100 bytes: the box part (80 bytes, its 48 bytes of data hidden by
// personality ^ otId, in four blocks whose order comes from personality % 24, checked by a sum of
// the plain halfwords), then the level (0x54), HP (0x56) and max HP (0x58) in the clear.
constexpr uint32_t kMonSize = 100;

struct PartyPlace {
	const char* code;
	uint32_t party;            // gPlayerParty in the English games (checked in the French Emerald)
	uint32_t count;            // gPlayerPartyCount
	uint32_t saveBlock1Ptr;    // the same pointers as the map above
	uint32_t flags;            // the event flags in save block 1
	uint16_t firstBadge;       // FLAG_BADGE01_GET, the eight badges follow
	uint16_t gotPokemon;       // FLAG_SYS_POKEMON_GET: the party is no longer empty
};
const PartyPlace kParty[] = {
	{ "BPE", 0x020244EC, 0x020244E9, 0x03005D8C, 0x1270, 0x867, 0x860 },
	{ "BPR", 0x02024284, 0x02024029, 0x03004F58, 0x0EE0, 0x820, 0x828 },
	{ "BPG", 0x02024284, 0x02024029, 0x03004F58, 0x0EE0, 0x820, 0x828 },
	{ "AXV", 0x03004370, 0x03004360, 0x02025734, 0x1220, 0x807, 0x800 },   // measured in the French games
	{ "AXP", 0x03004370, 0x03004360, 0x02025734, 0x1220, 0x807, 0x800 },
};

// The order of the four blocks (growth, attacks, EVs, misc) for each personality % 24: where
// growth and misc are.
constexpr uint8_t kBlockOrder[24][4] = {
	{ 0, 1, 2, 3 }, { 0, 1, 3, 2 }, { 0, 2, 1, 3 }, { 0, 3, 1, 2 }, { 0, 2, 3, 1 }, { 0, 3, 2, 1 },
	{ 1, 0, 2, 3 }, { 1, 0, 3, 2 }, { 2, 0, 1, 3 }, { 3, 0, 1, 2 }, { 2, 0, 3, 1 }, { 3, 0, 2, 1 },
	{ 1, 2, 0, 3 }, { 1, 3, 0, 2 }, { 2, 1, 0, 3 }, { 3, 1, 0, 2 }, { 2, 3, 0, 1 }, { 3, 2, 0, 1 },
	{ 1, 2, 3, 0 }, { 1, 3, 2, 0 }, { 2, 1, 3, 0 }, { 3, 1, 2, 0 }, { 2, 3, 1, 0 }, { 3, 2, 1, 0 },
};  // [personality % 24][block] = the position of growth (0), attacks (1), EVs (2), misc (3)

// The species after Celebi are not in the national order in these games (252 to 276 are empty).
uint16_t nationalSpecies(uint16_t internal) {
	static const uint16_t kHoenn[] = {
	252, 253, 254, 255, 256, 257, 258, 259, 260, 261, 262, 263, 264, 265, 266, 267, 268, 269, 270, 271,
	272, 273, 274, 275, 290, 291, 292, 276, 277, 285, 286, 327, 278, 279, 283, 284, 320, 321, 300, 301,
	352, 343, 344, 299, 324, 302, 339, 340, 370, 341, 342, 349, 350, 318, 319, 328, 329, 330, 296, 297,
	309, 310, 322, 323, 363, 364, 365, 331, 332, 361, 362, 337, 338, 298, 325, 326, 311, 312, 303, 307,
	308, 333, 334, 360, 355, 356, 315, 287, 288, 289, 316, 317, 357, 293, 294, 295, 366, 367, 368, 359,
	353, 354, 336, 335, 369, 304, 305, 306, 351, 313, 314, 345, 346, 347, 348, 280, 281, 282, 371, 372,
	373, 374, 375, 376, 377, 378, 379, 382, 383, 384, 380, 381, 385, 386, 358,
	};
	if (internal >= 1 && internal <= 251) {
		return internal;
	}
	if (internal >= 277 && internal < 277 + sizeof(kHoenn) / sizeof(kHoenn[0])) {
		return kHoenn[internal - 277];
	}
	return 0;
}

struct Gen3Mon {
	uint8_t raw[kMonSize];
	uint8_t data[48];          // decrypted
	int growth = 0, misc = 0;  // offsets of the blocks in data

	uint32_t u32(const uint8_t* p) const { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
	uint16_t u16(const uint8_t* p) const { return uint16_t(p[0] | p[1] << 8); }
	uint32_t personality() const { return u32(raw); }
	uint32_t otId() const { return u32(raw + 4); }
	uint32_t key() const { return personality() ^ otId(); }
	// An empty slot: its box part is zero (the game leaves the mail byte at 0xFF behind).
	bool empty() const {
		for (uint32_t i = 0; i < 80; i++) {
			if (raw[i]) {
				return false;
			}
		}
		return true;
	}
	void decrypt() {
		const uint32_t k = key();
		for (int i = 0; i < 48; i += 4) {
			const uint32_t v = u32(raw + 0x20 + i) ^ k;
			data[i] = uint8_t(v), data[i + 1] = uint8_t(v >> 8), data[i + 2] = uint8_t(v >> 16), data[i + 3] = uint8_t(v >> 24);
		}
		const uint8_t* order = kBlockOrder[personality() % 24];
		growth = order[0] * 12;
		misc = order[3] * 12;
	}
	uint16_t sum() const {
		uint16_t s = 0;
		for (int i = 0; i < 48; i += 2) {
			s = uint16_t(s + u16(data + i));
		}
		return s;
	}
	uint16_t internalSpecies() const { return u16(data + growth); }
	uint32_t exp() const { return u32(data + growth + 4); }
	uint8_t metLocation() const { return data[misc + 1]; }
	bool egg() const { return (raw[0x13] & 4) || (data[misc + 7] & 0x40); }
	uint8_t level() const { return raw[0x54]; }
	uint16_t hp() const { return u16(raw + 0x56); }
	uint16_t maxHp() const { return u16(raw + 0x58); }
	// Everything a party Pokemon must have: the sum, a species, the flags of a real one, and for
	// one out of its egg, a level and HP that make sense.
	bool sane() const {
		const uint8_t flags = raw[0x13];
		if (u16(raw + 0x1C) != sum() || (flags & 1) || !(flags & 2) || !nationalSpecies(internalSpecies()) || exp() > 1640000) {
			return false;
		}
		return egg() || (level() >= 1 && level() <= 100 && maxHp() > 0 && hp() <= maxHp());
	}
};

bool readMon(mCore* core, uint32_t at, Gen3Mon& m) {
	for (uint32_t i = 0; i < kMonSize; i += 4) {
		const uint32_t v = core->busRead32(core, at + i);
		m.raw[i] = uint8_t(v), m.raw[i + 1] = uint8_t(v >> 8), m.raw[i + 2] = uint8_t(v >> 16), m.raw[i + 3] = uint8_t(v >> 24);
	}
	m.decrypt();
	return m.sane();
}

// The species' base data in the ROM (28 bytes each, the EXP curve at 0x13), found by its shape
// so a patched or randomized game is read as it is: the empty first entry, then 251 species whose
// types, curve, egg groups and talents all make sense.  0 when not found: the curve is then
// guessed safely by the rules.
uint32_t findBaseStats(mCore* core) {
	const size_t size = core->romSize(core);
	if (size < 0x100000) {
		return 0;
	}
	std::vector<uint8_t> rom(size);
	for (size_t i = 0; i + 4 <= size; i += 4) {
		const uint32_t v = core->busRead32(core, uint32_t(0x08000000 + i));
		rom[i] = uint8_t(v), rom[i + 1] = uint8_t(v >> 8), rom[i + 2] = uint8_t(v >> 16), rom[i + 3] = uint8_t(v >> 24);
	}
	constexpr size_t kEntry = 28;
	for (size_t t = 0; t + 252 * kEntry <= size; t += 4) {
		bool ok = true;
		for (size_t k = 0; k < kEntry && ok; k++) {
			ok = rom[t + k] == 0;
		}
		for (size_t sp = 1; sp <= 251 && ok; sp++) {
			const uint8_t* e = rom.data() + t + sp * kEntry;
			ok = e[0] && e[8] && e[6] <= 17 && e[7] <= 17 && e[0x13] <= 5 && e[0x14] <= 15 && e[0x15] <= 15 && e[0x16] && e[0x16] <= 77 &&
			     e[0x17] <= 77;
		}
		if (ok) {
			return uint32_t(0x08000000 + t);
		}
	}
	return 0;
}

struct GbaGame : CoopNuzlocke::Game {
	mCore* core = nullptr;
	const PartyPlace* place = nullptr;
	uint32_t baseStats = 0;    // findBaseStats, once
	bool statsLooked = false;
	uint32_t partyAt = 0;      // where the party was found (the known place, or by a search)
	uint32_t searchedAt = 0;   // frame of the last search
	uint32_t frame = 0;
	int lastCount = 0;
	std::string why;           // for the lab: why the party is not read

	uint32_t saveBlock1() const {
		const uint32_t b = saveBlock(core, place->saveBlock1Ptr);
		return b >= 0x02000000 && b < 0x02040000 ? b : 0;
	}
	bool flag(uint32_t sb1, int f) const {
		return (core->busRead8(core, sb1 + place->flags + uint32_t(f / 8)) >> (f % 8)) & 1;
	}
	// The party at an address: true with how many when every slot is a sane Pokemon or zero.
	bool partyAtAddress(uint32_t at, int& count, Gen3Mon* mons) const {
		count = 0;
		bool ended = false;
		for (int i = 0; i < 6; i++) {
			Gen3Mon m;
			const bool ok = readMon(core, at + uint32_t(i) * kMonSize, m);
			if (ok && !ended) {
				if (mons) {
					mons[i] = m;
				}
				count++;
			} else if (m.empty()) {
				ended = true;
			} else {
				return false;
			}
		}
		return count > 0;
	}
	// The French Fire Red and Leaf Green were not checked: if the English place holds nothing,
	// the party is looked for in the work RAM, the one whose count sits where the game keeps it
	// (Emerald: just before; Fire Red: before the enemy's party, which comes first).
	void search() {
		searchedAt = frame;
		const uint32_t countFromParty = place->party - place->count;
		for (uint32_t at = 0x02020000; at + 6 * kMonSize < 0x02040000; at += 4) {
			const uint32_t pid = core->busRead32(core, at);
			if (!pid || !(core->busRead8(core, at + 0x13) & 2)) {
				continue;
			}
			int n = 0;
			if (at >= countFromParty && partyAtAddress(at, n, nullptr) && int(core->busRead8(core, at - countFromParty)) == n) {
				partyAt = at;
				return;
			}
		}
	}
	bool readParty(Gen3Mon (&mons)[6], int& count) {
		why.clear();
		if (!core || !place) {
			why = "jeu inconnu";
			return false;
		}
		const uint32_t sb1 = saveBlock1();
		if (!sb1) {
			why = "pas de sauvegarde chargee";
			return false;
		}
		if (!flag(sb1, place->gotPokemon)) {
			count = 0;             // before the first Pokemon (a new game, or the title's leftovers)
			return true;
		}
		if (!partyAt) {
			partyAt = place->party;
		}
		const int known = core->busRead8(core, partyAt == place->party ? place->count : partyAt - (place->party - place->count));
		if (partyAtAddress(partyAt, count, mons) && count == known) {
			return true;
		}
		if (partyAt != place->party && partyAtAddress(place->party, count, mons) && count == int(core->busRead8(core, place->count))) {
			partyAt = place->party;
			return true;
		}
		if (frame - searchedAt > 300 || !searchedAt) {
			search();
		}
		why = "equipe illisible a " + std::to_string(partyAt);
		return false;
	}

	bool party(CoopNuzlocke::Mon (&out)[6], int& count) override {
		Gen3Mon mons[6];
		if (!readParty(mons, count)) {
			return false;
		}
		lastCount = count;
		for (int i = 0; i < count; i++) {
			const Gen3Mon& m = mons[i];
			CoopNuzlocke::Mon& o = out[i];
			o.id = uint64_t(m.personality()) | uint64_t(m.otId()) << 32;
			o.species = nationalSpecies(m.internalSpecies());
			o.location = m.metLocation();
			o.egg = m.egg();
			o.level = m.level();
			o.hp = m.hp();
			o.maxHp = m.maxHp();
			o.exp = m.exp();
			o.growth = growth(m.internalSpecies());
		}
		return true;
	}
	uint8_t growth(uint16_t internal) {
		if (!statsLooked) {
			statsLooked = true;
			baseStats = findBaseStats(core);
		}
		if (!baseStats || internal == 0 || internal > 411) {
			return 0xFF;
		}
		const uint8_t g = uint8_t(core->busRead8(core, baseStats + uint32_t(internal) * 28 + 0x13));
		return g <= 5 ? g : 0xFF;
	}
	// The slot as party() gave it, still the same Pokemon.
	bool slot(int i, Gen3Mon& m, uint32_t& at) const {
		if (!partyAt || i < 0 || i >= lastCount) {
			return false;
		}
		at = partyAt + uint32_t(i) * kMonSize;
		return readMon(core, at, m);
	}
	bool setHp(int i, uint16_t hp) override {
		Gen3Mon m;
		uint32_t at;
		if (!slot(i, m, at) || hp > m.maxHp()) {
			return false;
		}
		core->busWrite16(core, at + 0x56, hp);
		Gen3Mon back;
		return readMon(core, at, back) && back.hp() == hp && back.personality() == m.personality();
	}
	bool setExp(int i, uint32_t exp) override {
		Gen3Mon m;
		uint32_t at;
		if (!slot(i, m, at)) {
			return false;
		}
		uint8_t* e = m.data + m.growth + 4;
		e[0] = uint8_t(exp), e[1] = uint8_t(exp >> 8), e[2] = uint8_t(exp >> 16), e[3] = uint8_t(exp >> 24);
		const uint16_t sum = m.sum();
		const uint32_t k = m.key();
		// The check first, then the data: a frame never runs in between (this is the emulation
		// thread, between two frames).
		core->busWrite16(core, at + 0x1C, sum);
		for (int j = 0; j < 48; j += 4) {
			core->busWrite32(core, at + 0x20 + uint32_t(j), m.u32(m.data + j) ^ k);
		}
		Gen3Mon back;
		return readMon(core, at, back) && back.exp() == exp && back.personality() == m.personality() && back.level() == m.level();
	}
	int badges() override {
		if (!core || !place) {
			return -1;
		}
		// Before the first Pokemon, the title screen and the intro: nothing to cap yet, and a save
		// about to be loaded may have badges.
		const uint32_t sb1 = saveBlock1();
		if (!sb1 || !flag(sb1, place->gotPokemon)) {
			return -1;
		}
		int n = 0;
		for (int b = 0; b < 8; b++) {
			n += flag(sb1, place->firstBadge + b);
		}
		return n;
	}
};

struct NuzlockeMod {
	bool checked = false;
	std::mutex lock;           // the lab and the drawing come from this thread, the network from its own
	CoopNuzlocke::Engine engine;
	GbaGame game;
	bool peerWasUp = false;
	std::vector<uint8_t> waiting[kSeats];   // each seat's latest Soul Link message, until its name is known
};
NuzlockeMod nz;

void nuzlockeCheck(mCore* core) {
	if (nz.checked) {
		return;
	}
	nz.checked = true;
	nz.engine.configure();
	char code[4] = {};
	for (int i = 0; i < 3; i++) {
		code[i] = char(core->busRead8(core, 0x080000AC + i));
	}
	for (const PartyPlace& p : kParty) {
		if (!strncmp(code, p.code, 3)) {
			nz.game.place = &p;
		}
	}
}

// A battle between two players is going on (the menu's COMBATTRE): nothing of it counts.
bool duelOn();

void nuzlockeFrame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	nuzlockeCheck(core);
	if (!nz.engine.enabled()) {
		return;
	}
	std::lock_guard<std::mutex> g(nz.lock);
	nz.game.core = core;
	nz.game.frame++;
	// The other players: what came in, then ours when it is due.
	std::deque<std::pair<int, std::vector<uint8_t>>> in;
	bool up, resend;
	{
		std::lock_guard<std::mutex> c(co.lock);
		in.swap(co.soulIn);
		up = co.linkUp;
		resend = co.soulResend;
		co.soulResend = false;
	}
	if ((up && !nz.peerWasUp) || resend) {
		nz.engine.peerJoined();
	}
	nz.peerWasUp = up;
	// Each message is a player's whole state: the latest one waits for the player's name (their
	// first position on the map), so their Pokemon are never filed under nobody.
	for (std::pair<int, std::vector<uint8_t>>& m : in) {
		if (m.first >= 0 && m.first < kSeats) {
			nz.waiting[m.first].swap(m.second);
		}
	}
	// During a duel the rules sleep: a Pokemon knocked out there is not dead (the party comes
	// back as it was after it), no cap is applied, and what the others sent waits for its end.
	if (duelOn()) {
		return;
	}
	for (int s = 0; s < kSeats; ++s) {
		if (nz.waiting[s].empty()) {
			continue;
		}
		if (!co.partners[s].known) {
			if (!up) {
				nz.waiting[s].clear();
			}
			continue;
		}
		const std::string name = nameOf(co.partners[s]);
		if (!name.empty()) {
			nz.engine.receive(nz.waiting[s].data(), nz.waiting[s].size(), name);
			nz.waiting[s].clear();
		}
	}
	nz.engine.frame(nz.game);
	if (up) {
		std::vector<uint8_t> out = nz.engine.outgoing();
		if (!out.empty()) {
			std::lock_guard<std::mutex> c(co.lock);
			co.soulOut.swap(out);
			co.soulDirty = true;
		}
	}
	if (pixels && width >= 240 && height >= 160) {
		nz.engine.draw(int(width), int(height), [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
			pixels[y * stride + x] = rgb(r, gr, b);
		});
	}
}

bool nuzlockeLab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out) {
	if (op == "nz") {
		// The engine, then the party as decoded.
		nuzlockeCheck(core);
		std::lock_guard<std::mutex> g(nz.lock);
		nz.game.core = core;
		out.push_back(nz.engine.debug() + " badges=" + std::to_string(nz.game.badges()));
		Gen3Mon mons[6];
		int count = 0;
		if (!nz.game.readParty(mons, count)) {
			out.push_back("equipe: non lue (" + nz.game.why + ")");
			return true;
		}
		char line[200];
		snprintf(line, sizeof(line), "equipe: %d a %08X stats=%08X", count, unsigned(nz.game.partyAt), unsigned(nz.game.baseStats));
		out.push_back(line);
		for (int i = 0; i < count; i++) {
			const Gen3Mon& m = mons[i];
			snprintf(line, sizeof(line), "%d pid=%08X ot=%08X espece=%u(%s) lieu=%u oeuf=%d niv=%u pv=%u/%u exp=%u courbe=%u somme=%04X mort=%d", i,
			         unsigned(m.personality()), unsigned(m.otId()), unsigned(nationalSpecies(m.internalSpecies())),
			         CoopNuzlocke::speciesName(nationalSpecies(m.internalSpecies())), unsigned(m.metLocation()), int(m.egg()),
			         unsigned(m.level()), unsigned(m.hp()), unsigned(m.maxHp()), unsigned(m.exp()), unsigned(nz.game.growth(m.internalSpecies())), unsigned(m.sum()),
			         int(nz.engine.isDead(uint64_t(m.personality()) | uint64_t(m.otId()) << 32)));
			out.push_back(line);
		}
		return true;
	}
	if (op == "nzhp") {
		// nzhp <slot> <hp>: the HP written as the game would (a hit, a heal), past the rules.
		int slot = 0, hp = 0;
		args >> slot >> hp;
		std::lock_guard<std::mutex> g(nz.lock);
		nz.game.core = core;
		Gen3Mon mons[6];
		int count = 0;
		const bool ok = nz.game.readParty(mons, count) && slot >= 0 && slot < count && hp >= 0 && hp <= mons[slot].maxHp();
		if (ok) {
			core->busWrite16(core, nz.game.partyAt + uint32_t(slot) * kMonSize + 0x56, uint16_t(hp));
		}
		out.push_back(ok ? "nzhp ok" : "nzhp echec");
		return true;
	}
	if (op == "nzexp") {
		// nzexp <slot> <exp>: through the mod's own writer (encryption and checksum).
		int slot = 0;
		uint32_t exp = 0;
		args >> slot >> exp;
		std::lock_guard<std::mutex> g(nz.lock);
		nz.game.core = core;
		Gen3Mon mons[6];
		int count = 0;
		nz.game.readParty(mons, count);
		out.push_back(nz.game.setExp(slot, exp) ? "nzexp ok" : "nzexp echec");
		return true;
	}
	if (op == "nzflag") {
		// nzflag <flag hex>: an event flag of save block 1.
		int f = 0;
		args >> std::hex >> f >> std::dec;
		std::lock_guard<std::mutex> g(nz.lock);
		nz.game.core = core;
		const uint32_t sb1 = nz.game.place ? nz.game.saveBlock1() : 0;
		out.push_back(sb1 ? "flag " + std::to_string(nz.game.flag(sb1, f)) : std::string("flag ?"));
		return true;
	}
	return false;
}

} // namespace

// ---------------------------------------------------------------------------
// The menu between two players (CoopTrade.h): A in front of another player
// ---------------------------------------------------------------------------

namespace {

// A letter of the games' own text, as a capital of the 5 x 7 font (0: none).
char gbaLetter(uint8_t c) {
	static const char kAccents[] = "?AAACEEEEIIIIOOOOUUUNS";   // 0x01 to 0x15, then the lower case ones
	if (c >= 0xBB && c <= 0xD4) {
		return char('A' + c - 0xBB);
	}
	if (c >= 0xD5 && c <= 0xEE) {
		return char('A' + c - 0xD5);
	}
	if (c >= 0xA1 && c <= 0xAA) {
		return char('0' + c - 0xA1);
	}
	if (c == 0x00) {
		return ' ';
	}
	if (c == 0xAE) {
		return '-';
	}
	if (c == 0xAD) {
		return '.';
	}
	if (c == 0xAB) {
		return '!';
	}
	if (c == 0xAC) {
		return '?';
	}
	if (c == 0xB4) {
		return '\'';
	}
	if (c == 0xB5) {
		return 'M';             // the male sign of a Nidoran
	}
	if (c == 0xB6) {
		return 'F';
	}
	if (c >= 0x01 && c <= 0x15) {
		return kAccents[c];
	}
	if (c >= 0x16 && c <= 0x2B) {
		return kAccents[c - 0x15];
	}
	return 0;
}

struct DexPlace {
	const char* code;
	uint32_t seen1, seen2;     // in save block 1: the two other copies of the "seen" flags (the first is in save block 2)
};
const DexPlace kDex[] = {
	{ "BPE", 0x988, 0x3B24 },
	{ "BPR", 0x5F8, 0x3A18 },
	{ "BPG", 0x5F8, 0x3A18 },
	{ "AXV", 0x938, 0x3A8C },
	{ "AXP", 0x938, 0x3A8C },
};


// COMBATTRE in Emerald: the game's own secret base battle (pret/pokeemerald, the same in the French
// version: its RAM is laid out as the English one's).  The other player's party is written as a
// secret base in the last slot of the save, VAR_CURRENT_SECRET_BASE points at it, and the global
// script context runs SecretBase_EventScript_BattleTrainer from the ROM (found by its bytes): the
// game builds the enemy party from that base (CreateSecretBaseEnemyParty), shows the base's
// name, and never whites out after a secret base battle.  Once the battle has started, the save's
// slot goes back as it was and the other player's exact records replace the game's copies; once
// back on the field, the player's party, money and the two secret base TV variables are put back
// too: nothing of the battle stays.
//
// COMBATTRE in Fire Red and Leaf Green: these games have no secret base, but kept all of
// Emerald's handling of a secret base trainer (pret/pokefirered: CreateNPCTrainerParty leaves the
// enemy party alone for TRAINER_SECRET_BASE, the name and the picture come from
// gBattleResources->secretBase, no whiting out after it) and StartSpecialBattle's case 1, the
// secret base battle, which only starts the transition.  So the other player's exact records go
// into gEnemyParty before the battle, gTrainerBattleOpponent_A is TRAINER_SECRET_BASE,
// gSpecialVar_0x8004 is 1, and the global script runs `special StartSpecialBattle` from the
// Seven Island e-Reader house's script (found by its bytes); once the battle has started, the
// base's record goes into gBattleResources->secretBase and the script goes on at an `end` instead
// of the rest of that house's script.  Addresses: the English games' (EWRAM laid out alike in the
// French ones, checked in the lab: the party, the script context).
struct BattleAt {
	const char* code;
	uint32_t status;              // sGlobalScriptContextStatus: 0 running, 1 waiting, 2 off
	uint32_t context;             // sGlobalScriptContext (checked in the lab: its command table)
	uint32_t typeFlags;           // gBattleTypeFlags
	uint32_t outcome;             // gBattleOutcome
	uint32_t enemyParty;          // gEnemyParty
	uint32_t money, bag;          // in the save block 1
	uint32_t key;                 // encryptionKey, in the save block 2: it hides the money and the
	                              // bag's quantities, and the game draws a new one when it moves
	                              // the save blocks (seen in the lab: during a battle); 0: none (Ruby, Sapphire)
	bool frlg;
	// The secret base battle (Emerald, Ruby, Sapphire): the variables and the bases in save block 1,
	// Emerald's two TV variables to put back, and how the script ends after the battle.
	uint32_t varsInSb1 = 0x139C, basesInSb1 = 0x1A9C;
	bool tvVars = true;
	bool rubyScript = false;      // special Heal; release; end (Ruby, Sapphire) instead of Emerald's compare
	// Ruby and Sapphire have no BATTLE_TYPE_SECRET_BASE: their secret base battle is a trainer
	// battle against gTrainerBattleOpponent 0x400 (measured in the lab: gBattleTypeFlags 0xC).
	uint32_t opponent = 0;
};
const BattleAt kBattleAt[] = {
	{ "BPE", 0x03000E38, 0x03000E40, 0x02022FEC, 0x0202433A, 0x02024744, 0x490, 0x560, 0xAC, false },
	{ "BPR", 0x03000EA8, 0x03000EB0, 0x02022B4C, 0x02023E8A, 0x0202402C, 0x290, 0x310, 0xF20, true },
	{ "BPG", 0x03000EA8, 0x03000EB0, 0x02022B4C, 0x02023E8A, 0x0202402C, 0x290, 0x310, 0xF20, true },
	// Ruby and Sapphire (French, measured in the lab; pret/pokeruby's SaveBlock1): the money and the
	// bag in clear.
	{ "AXV", 0x030005B0, 0x030005B8, 0x020239F8, 0x02024D26, 0x030045D0, 0x490, 0x560, 0, false, 0x1340, 0x1A08, false, true, 0x0202FF5E },
	{ "AXP", 0x030005B0, 0x030005B8, 0x020239F8, 0x02024D26, 0x030045D0, 0x490, 0x560, 0, false, 0x1340, 0x1A08, false, true, 0x0202FF5E },
};

// A bag slot is the item (2 bytes, in clear) and its quantity (2 bytes, xor the key's low half).
inline uint8_t bagKeyByte(uint32_t key, uint32_t at) {
	return at % 4 < 2 ? 0 : uint8_t(key >> (8 * (at % 2)));
}

// The link of the games that battle through it (EmeraldBattle): pret's link.c and battle code,
// the same in Emerald and in Fire Red / Leaf Green, at other addresses.  French Emerald has the
// English game's RAM (symbols of pret's `symbols` branches, checked by the battles themselves);
// the other French games do not (see each line).
struct LinkRam {
	const char* code;
	uint32_t blockRecv;      // gBlockRecvBuffer[5][0x100]
	uint32_t bigRecv;        // gDecompressionBuffer: a block over 0x100 goes there
	uint32_t linkType;       // gLinkType
	uint32_t players;        // gLinkPlayers[5], 0x1C each
	uint32_t savedPlayers;   // sSavedLinkPlayers / gSavedLinkPlayers
	uint32_t opponent;       // gTrainerBattleOpponent_A
	uint32_t blockSend;      // sBlockSend: pos, size, src, active
	uint32_t blockStatus;    // gBlockReceivedStatus[4]
	uint32_t wireless;       // gWirelessCommType
	uint32_t savedCount;     // gSavedLinkPlayerCount
	uint32_t remote;         // gReceivedRemoteLinkPlayers
	uint32_t callback;       // gLinkCallback
	uint32_t advance;        // gShouldAdvanceLinkState
	uint32_t link;           // gLink: isMaster, state, localId, playerCount
	uint32_t localId;        // gLocalLinkPlayerId
	uint32_t execFlags;      // gBattleControllerExecFlags
	uint8_t version;         // gGameVersion: 1 Sapphire, 2 Ruby, 3 Emerald, 4 Fire Red, 5 Leaf Green
	uint32_t bufferA;        // gBattleBufferA[4][0x200]: the engine's commands to each battler
	uint32_t bufferB;        // gBattleBufferB[4][0x200]: each battler's answers to the engine
	uint32_t enemyParty;     // gEnemyParty
	uint32_t partyIndexes;   // gBattlerPartyIndexes[4]
	uint32_t mainFunc;       // gBattleMainFunc
	uint32_t controllerFuncs;   // gBattlerControllerFuncs[4]
};
const LinkRam kLinkRam[] = {
	{ "BPE", 0x020223C4, 0x0201C000, 0x020229C6, 0x020229E8, 0x02022A74, 0x02038BCA, 0x03000D10, 0x0300307C,
	  0x030030FC, 0x03003100, 0x03003124, 0x03003140, 0x03003144, 0x03003170, 0x03005DB4, 0x02024068, 3,
	  0x02023064, 0x02023864, 0x02024744, 0x0202406E, 0x03005D04, 0x03005D60 },
	// Fire Red and Leaf Green: the French games' IWRAM is 0xB0 lower than the English games' from
	// well before gMain (gIntrTable, gBattlerControllerFuncs, gSaveBlock1Ptr measured), the same
	// below (sBlockSend, the script context) and the same EWRAM.
	{ "BPR", 0x02022118, 0x0201C000, 0x0202271A, 0x0202273C, 0x020227C8, 0x020386AE, 0x03000E08, 0x03003E0C,
	  0x03003E8C, 0x03003E90, 0x03003EB4, 0x03003ED0, 0x03003ED4, 0x03003F00, 0x03004F7C, 0x02023BC8, 4,
	  0x02022BC4, 0x020233C4, 0x0202402C, 0x02023BCE, 0x03004ED4, 0x03004F30 },
	{ "BPG", 0x02022118, 0x0201C000, 0x0202271A, 0x0202273C, 0x020227C8, 0x020386AE, 0x03000E08, 0x03003E0C,
	  0x03003E8C, 0x03003E90, 0x03003EB4, 0x03003ED0, 0x03003ED4, 0x03003F00, 0x03004F7C, 0x02023BC8, 5,
	  0x02022BC4, 0x020233C4, 0x0202402C, 0x02023BCE, 0x03004ED4, 0x03004F30 },
	// Ruby and Sapphire (pret/pokeruby): the French games have the German ones' IWRAM, 0x10 further
	// than the English games' from gLinkPlayers on (as their party and gObjectEvents, measured), the
	// same EWRAM.  No wireless and no gLocalLinkPlayerId (0: none); a big block goes to gSharedMem.
	{ "AXV", 0x03002B90, 0x02000000, 0x03002B84, 0x03002980, 0x03002FE0, 0x0202FF5E, 0x030003E8, 0x030029F0,
	  0, 0x03002F94, 0x03002FB4, 0x03002FD0, 0x03003050, 0x03003080, 0, 0x02024A64, 2,
	  0x02023A60, 0x02024260, 0x030045D0, 0x02024A6A, 0x030042E4, 0x03004340 },
	{ "AXP", 0x03002B90, 0x02000000, 0x03002B84, 0x03002980, 0x03002FE0, 0x0202FF5E, 0x030003E8, 0x030029F0,
	  0, 0x03002F94, 0x03002FB4, 0x03002FD0, 0x03003050, 0x03003080, 0, 0x02024A64, 1,
	  0x02023A60, 0x02024260, 0x030045D0, 0x02024A6A, 0x030042E4, 0x03004340 },
};

// Emerald's sSecretBaseFacilityClasses as the ROM has it (see EmeraldBattle::classTable).
constexpr uint8_t kSecretBaseClasses[10] = { 0x2B, 0x43, 0x15, 0x1B, 0x03, 0x47, 0x27, 0x13, 0x1C, 0x12 };

struct EmeraldBattle {
	static constexpr uint32_t kSecretBaseFlag = 1u << 27;   // BATTLE_TYPE_SECRET_BASE (Emerald)
	static constexpr uint32_t kBagSize = 0x2E8;              // the five pockets, items to berries (both games)
	// Fire Red and Leaf Green (pokefirered's symbols, all four revisions alike).
	static constexpr uint32_t kFrOpponent = 0x020386AE;      // gTrainerBattleOpponent_A
	static constexpr uint32_t kFrVar8004 = 0x020370C0;       // gSpecialVar_0x8004
	static constexpr uint32_t kFrResources = 0x02023FF4;     // gBattleResources (its secretBase first)
	static constexpr uint32_t kFrEnemyCount = 0x0202402A;    // gEnemyPartyCount
	static constexpr uint16_t kSecretBaseTrainer = 0x400;    // TRAINER_SECRET_BASE
	static constexpr uint32_t kTrainerBattle = 1u << 3;      // BATTLE_TYPE_TRAINER
	// BATTLE_TYPE_EREADER_TRAINER too: Fire Red prints a secret base trainer's name and then
	// overwrites it with gTrainers[TRAINER_SECRET_BASE] (out of its table: letters at random,
	// seen in the lab); with this flag the name comes from the save's e-Reader trainer (its first 5
	// letters), written there for the battle.  It also gives no experience: nothing of a duel stays.
	static constexpr uint32_t kEReaderBattle = 1u << 11;
	static constexpr uint32_t kFrEReaderName = 0xB0 + 0x3F0 + 4;   // in the save block 2: battleTower.ereaderTrainer.name
	uint8_t nameWas[8] = {};
	const BattleAt* at = nullptr;
	uint32_t endByte = 0;         // FRLG: an `end` in the ROM, where the script goes on after the battle
	uint8_t record[0xA0] = {};    // FRLG: the base's record, for gBattleResources->secretBase
	bool recordDone = false;
	static constexpr uint32_t kOwnedInSb2 = 0x28, kOwnedSize = 52;   // the Pokedex's "owned" flags
	static constexpr uint32_t kBaseSize = 0xA0;
	static constexpr uint32_t kSlot = 19;                     // the last of the 20 bases
	static constexpr uint16_t kVarCurrentBase = 0x4054, kVarTvLow = 0x40EE, kVarTvHigh = 0x40EF;

	enum Phase { Off, Starting, Fighting };
	Phase phase = Off;
	int frames = 0;
	uint32_t script = 0;          // SecretBase_EventScript_BattleTrainer in this ROM, 0 if not found
	uint32_t waitLoop = 0;        // the loop of WaitForVBlank (the game waiting for the screen), 0 if not found
	// Emerald's sSecretBaseFacilityClasses (pret/pokeemerald, pokemon.c): a base's owner looks like
	// one of five trainers by sex (Youngster to Cool Trainer), picked by its trainer id.  For a duel
	// the ROM's table says Brendan five times and May five times: the other player looks like a
	// player (RIVAL BRENDAN's picture), not a trainer at random.  Put back after the battle.
	static constexpr uint8_t kBrendan = 0x3C, kMay = 0x3F;   // FACILITY_CLASS_BRENDAN, FACILITY_CLASS_MAY
	uint32_t classTable = 0;      // where the table is in this ROM, 0 if not found
	bool classesPatched = false;
	bool searched = false;
	std::vector<std::vector<uint8_t>> theirs;
	// What is put back.
	uint32_t sb1 = 0;
	uint8_t party[6 * kMonSize];
	uint8_t partyCount = 0;
	uint32_t money = 0;           // in clear, like the bag's quantities (each slot: item, quantity)
	uint8_t bag[kBagSize];
	uint8_t owned[kOwnedSize];
	uint16_t varBase = 0, varLow = 0, varHigh = 0;
	uint8_t base[kBaseSize];
	bool baseBack = false;
	int outcome = -1;
	bool exactPending = false;    // the other player's records, to write at the first idle frame
	bool lost = false;            // the game went back to its title screen during the battle
	bool exact = false;           // they were (for the lab)

	// The game's own link battle (Emerald only): pret/pokeemerald's link.c over a cable, with the
	// mod as the cable.  The battle sends everything as blocks (SendBlock: sBlockSend, read back
	// from gBlockRecvBuffer once gBlockReceivedStatus says so, the sender's own block included),
	// and only blocks: each block the game starts is taken from sBlockSend and carried to the
	// other game, both games run the battle as linked (the master decides, the moves are the
	// players').  The serial port stays off: GetMultiplayerId reads SIOCNT, which the mod sets,
	// and the link's status (player count, local id) comes from gLink, which the mod fills.
	// Its addresses: LinkRam (kLinkRam), one per game.
	static constexpr uint32_t kLinkPlayerSize = 0x1C;
	static constexpr uint32_t kBattleLink = 1u << 1, kBattleLinkIn = 1u << 5;
	static constexpr uint16_t kLinkTypeBattle = 0x2211, kTrainerLinkOpponent = 0x800;
	const LinkRam* lr = nullptr;  // this game's link, if it battles through it
	bool link = false;            // this battle goes through the game's link
	bool linked = false;          // the game is in its link battle (the flags are the link's)
	int linkId = 0;               // the player's multiplayer id: 0 the one who asked, 1 the other
	std::vector<uint8_t> peerPlayer;          // the other's LinkPlayer, as its game made it
	std::deque<std::vector<uint8_t>> linkOut; // to the other game: [0][LinkPlayer] or [1][block]
	std::deque<std::vector<uint8_t>> linkIn[2];   // the blocks for each player's slot, in order
	int linkNext[2] = {};         // the frame (linkClock) from which the next block may go in that slot
	int linkClock = 0;            // frames of the link battle
	bool frlgEnded = false;       // Fire Red: the script goes on at an `end` after the battle
	uint16_t sioWas = 0;
	uint8_t linkWas[4] = {};
	uint16_t linkTypeWas = 0;
	int linkSent = 0, linkGot = 0, linkBig = 0;   // blocks (for the lab)
	bool helloSent = false;
	bool peerGone = false;        // the other player left the battle: this game ends it alone
	int linkWait = 0;             // Ruby: frames of the base's battle set up, the other's player not here
	uint32_t idleFuncs[2] = {};   // each battler's controller at rest (seen with no command running)
	uint32_t endTurns = 0;        // sEndTurnFuncsTable in this ROM (0: not looked for, 1: not found)
	bool slaveEnded = false;      // the other gone, this slave started the game's end of the battle
	bool serialIrqWas = false;    // Ruby: the serial interrupt was on before the link (IE bit 7)
	bool statusOurs[2] = {};      // the block flag of each player raised by the mod, not yet read
	int strays = 0;               // flags the mod did not raise, dropped (the lab shows them)
	uint32_t traceState = 0;      // the lab's trace: what it last wrote of the battle's start
	bool sentOwn = false;         // this game has sent the first block of this battle
	// While the other player chooses, the game says gText_LinkStandby ("{PAUSE 16}Connexion en
	// cours..." in French): for a duel, "En attente de <name>...", written in the ROM's free space
	// at its end, the pointers to the old words pointed there, all put back after.
	uint32_t standbyText = 0, freeRom = 0;
	uint32_t standbyPtrs[4] = {};
	int standbyPtrCount = 0;
	bool standbyPatched = false;
	std::string peerName;
	int linkCalls = 0;            // messages from the other game (for the lab)
	std::deque<std::string> trace;            // the link's blocks (for the lab)
};

uint8_t gbaChar(char c) {
	if (c >= 'A' && c <= 'Z') {
		return uint8_t(0xBB + (c - 'A'));
	}
	if (c >= 'a' && c <= 'z') {
		return uint8_t(0xD5 + (c - 'a'));
	}
	if (c >= '0' && c <= '9') {
		return uint8_t(0xA1 + (c - '0'));
	}
	return c == '-' ? 0xAE : c == '.' ? 0xAD : c == '!' ? 0xAB : c == '?' ? 0xAC : 0x00;
}

struct GbaTrade : CoopTrade::Game {
	mCore* core = nullptr;
	GbaGame mons;              // its own view of the party: the Nuzlocke mods may be off
	const DexPlace* dex = nullptr;
	bool panelOpen = false;    // another panel has the keys this frame

	bool free() override {
		return core && co.game && lk.game.onMap && co.myField && !panelOpen && rd8(core, co.game->lockControls) == 0;
	}
	int facing() override {
		if (!co.myField) {
			return -1;
		}
		static const int aheadX[5] = { 0, 0, 0, -16, 16 }, aheadY[5] = { 0, 16, -16, 0, 0 };   // -, down, up, left, right
		const int dir = co.myDir >= 1 && co.myDir <= 4 ? co.myDir : 0;
		int same = -1;
		for (int s = 0; s < kSeats; ++s) {
			const Partner& p = co.partners[s];
			if (!p.known || !(p.wire.visible & 1) || p.wire.mapGroup != co.myGroup || p.wire.mapNum != co.myNum || !sameWorld(p.wire)) {
				continue;
			}
			const int dx = p.wire.x - co.myX, dy = p.wire.y - co.myY;
			if (dir && std::abs(dx - aheadX[dir]) < 9 && std::abs(dy - aheadY[dir]) < 9) {
				return s;
			}
			if (std::abs(dx) < 9 && std::abs(dy) < 9) {
				same = s;
			}
		}
		return same;
	}
	std::string peerName(int seat) override {
		if (seat < 0 || seat >= kSeats || !co.partners[seat].known) {
			return std::string();
		}
		const std::string name = nameOf(co.partners[seat]);
		return name.empty() ? std::string("JOUEUR") : name;
	}
	bool party(std::vector<CoopTrade::Mon>& out) override {
		out.clear();
		if (!core || !mons.place) {
			return false;
		}
		mons.core = core;
		mons.frame += 30;       // asked for now and then: the searches are spaced by these
		Gen3Mon list[6];
		int count = 0;
		if (!mons.readParty(list, count) || count < 1) {
			return false;
		}
		for (int i = 0; i < count; i++) {
			const Gen3Mon& m = list[i];
			CoopTrade::Mon t;
			for (int k = 0; k < 10 && m.raw[8 + k] != 0xFF; k++) {
				if (const char c = gbaLetter(m.raw[8 + k])) {
					t.name += c;
				}
			}
			t.level = m.level();
			t.egg = m.egg();
			t.fit = !m.egg() && m.hp() > 0;
			t.data.assign(m.raw, m.raw + kMonSize);
			out.push_back(std::move(t));
		}
		return true;
	}
	bool valid(const std::vector<uint8_t>& data) override {
		if (data.size() != kMonSize) {
			return false;
		}
		Gen3Mon m;
		memcpy(m.raw, data.data(), kMonSize);
		m.decrypt();
		return m.sane();
	}
	// The trade evolutions, as the game does them after a trade (Kadabra, Machoke, Graveler and
	// Haunter; Onix, Scyther, Seadra, Porygon, Clamperl, Poliwhirl and Slowpoke with their item):
	// read in the ROM that runs, so a game whose launcher turned them into levels has none.
	uint32_t evoTable = 0, speciesNames = 0, baseData = 0;
	bool evoSearched = false;
	std::string evolvedName;     // the last received Pokemon's new species, empty if it did not

	void findEvolutions() {
		evoSearched = true;
		const size_t size = core->romSize(core);
		std::vector<uint8_t> rom(size);
		for (size_t i = 0; i + 4 <= size; i += 4) {
			const uint32_t v = core->busRead32(core, uint32_t(0x08000000 + i));
			rom[i] = uint8_t(v), rom[i + 1] = uint8_t(v >> 8), rom[i + 2] = uint8_t(v >> 16), rom[i + 3] = uint8_t(v >> 24);
		}
		// gEvolutionTable: 5 entries of 8 bytes per species (method, parameter, species, 0); the
		// empty first one, then Bulbasaur at level 16 and Ivysaur at level 32.
		uint8_t evo[120] = {};
		const uint8_t first[] = { 4, 0, 16, 0, 2, 0 }, second[] = { 4, 0, 32, 0, 3, 0 };
		memcpy(evo + 40, first, sizeof(first));
		memcpy(evo + 80, second, sizeof(second));
		// gSpeciesNames: 11 bytes each, the first "??????????".
		uint8_t unknown[11];
		memset(unknown, 0xAC, 10);
		unknown[10] = 0xFF;
		for (size_t a = 0; a + 120 <= size && (!evoTable || !speciesNames); a += 4) {
			if (!evoTable && memcmp(&rom[a], evo, 120) == 0) {
				evoTable = uint32_t(0x08000000 + a);
			}
			if (!speciesNames && memcmp(&rom[a], unknown, 11) == 0 && rom[a + 11] != 0xAC && rom[a + 11] != 0xFF) {
				speciesNames = uint32_t(0x08000000 + a);
			}
		}
		baseData = findBaseStats(core);
	}

	// Its stats, as CalculateMonStats: the species' base, its IVs, EVs, nature and level.
	void calcStats(const Gen3Mon& m, uint16_t species, uint16_t stats[6]) const {
		const uint8_t* order = kBlockOrder[m.personality() % 24];
		int evs = 0;
		for (int b = 0; b < 4; b++) {
			if (order[b] == 2) {
				evs = b * 12;
			}
		}
		const uint32_t ivs = m.u32(m.data + m.misc + 4);
		const int level = m.level();
		const uint32_t base = baseData + uint32_t(species) * 28;
		const int nature = int(m.personality() % 25);
		for (int st = 0; st < 6; st++) {
			const int b = core->busRead8(core, base + uint32_t(st)), iv = int((ivs >> (5 * st)) & 31), ev = m.data[evs + st];
			const int n = (2 * b + iv + ev / 4) * level / 100;
			if (st == 0) {
				stats[0] = uint16_t(nationalSpecies(species) == 292 ? 1 : n + level + 10);   // Shedinja: 1
				continue;
			}
			// Stats in the record's order (attack, defence, speed, sp. attack, sp. defence) are
			// the base data's; the nature raises the one of nature / 5 and lowers nature % 5.
			const int i = st - 1;
			uint16_t v = uint16_t(n + 5);
			if (nature / 5 != nature % 5) {
				if (nature / 5 == i) {
					v = uint16_t(uint16_t(v * 110) / 100);
				} else if (nature % 5 == i) {
					v = uint16_t(uint16_t(v * 90) / 100);
				}
			}
			stats[st] = v;
		}
	}

	// The received Pokemon at this place, its record sane: evolved if its species does by trade.
	void tradeEvolve(uint32_t at) {
		evolvedName.clear();
		if (!evoSearched) {
			findEvolutions();
		}
		Gen3Mon m;
		if (!evoTable || !baseData || !readMon(core, at, m) || m.egg()) {
			return;
		}
		const uint16_t species = m.internalSpecies();
		uint8_t* growth = m.data + m.growth;
		uint16_t item = uint16_t(growth[2] | growth[3] << 8);
		if (species == 0 || species > 411 || item == 195) {     // ITEM_EVERSTONE
			return;
		}
		uint16_t target = 0;
		for (uint32_t k = 0; k < 5; k++) {
			const uint32_t e = evoTable + uint32_t(species) * 40 + k * 8;
			const uint16_t method = uint16_t(rd16(core, e)), param = uint16_t(rd16(core, e + 2)), to = uint16_t(rd16(core, e + 4));
			if (method == 5) {                                    // EVO_TRADE
				target = to;
			} else if (method == 6 && param == item) {            // EVO_TRADE_ITEM: the item goes
				target = to;
				item = 0;
			}
		}
		if (target == 0 || target > 411 || !nationalSpecies(target)) {
			return;
		}
		growth[0] = uint8_t(target), growth[1] = uint8_t(target >> 8);
		growth[2] = uint8_t(item), growth[3] = uint8_t(item >> 8);

		uint16_t stats[6];
		calcStats(m, target, stats);
		const int oldMax = m.maxHp();
		int hp = m.hp();
		if (hp != 0) {
			hp = std::max(1, hp + int(stats[0]) - oldMax);
		}

		// Its name, if it was the species' own: the new species'.
		uint8_t name[10];
		memcpy(name, m.raw + 8, 10);
		if (speciesNames) {
			bool same = true;
			for (uint32_t k = 0; k < 10 && same; k++) {
				const uint8_t c = uint8_t(core->busRead8(core, speciesNames + uint32_t(species) * 11 + k));
				same = c == name[k] || (c == 0xFF && name[k] == 0xFF);
				if (c == 0xFF) {
					break;
				}
			}
			if (same) {
				for (uint32_t k = 0; k < 10; k++) {
					name[k] = uint8_t(core->busRead8(core, speciesNames + uint32_t(target) * 11 + k));
				}
			}
		}

		const uint16_t sum = m.sum();
		const uint32_t key = m.key();
		core->busWrite16(core, at + 0x1C, sum);
		for (int j = 0; j < 48; j += 4) {
			core->busWrite32(core, at + 0x20 + uint32_t(j), m.u32(m.data + j) ^ key);
		}
		for (uint32_t k = 0; k < 10; k++) {
			core->busWrite8(core, at + 8 + k, name[k]);
		}
		core->busWrite16(core, at + 0x56, uint16_t(hp));
		for (int st = 0; st < 6; st++) {
			core->busWrite16(core, at + 0x58 + uint32_t(st) * 2, stats[st]);
		}
		Gen3Mon back;
		if (!readMon(core, at, back) || back.internalSpecies() != target) {
			for (uint32_t i = 0; i < kMonSize; i++) {
				core->busWrite8(core, at + i, m.raw[i]);   // should never happen: as it came
			}
			return;
		}
		registerInDex(nationalSpecies(target));
		for (uint32_t k = 0; k < 10 && speciesNames; k++) {
			const uint8_t c = uint8_t(core->busRead8(core, speciesNames + uint32_t(target) * 11 + k));
			if (c == 0xFF) {
				break;
			}
			if (const char l = gbaLetter(c)) {
				evolvedName += l;
			}
		}
		if (evolvedName.empty()) {
			evolvedName = "?";
		}
	}

	bool give(int slot, const std::vector<uint8_t>& data) override {
		evolvedName.clear();
		if (!core || !valid(data) || !mons.partyAt || slot < 0 || slot >= 6) {
			return false;
		}
		const uint32_t at = mons.partyAt + uint32_t(slot) * kMonSize;
		Gen3Mon before;
		if (!readMon(core, at, before)) {
			return false;
		}
		for (uint32_t i = 0; i < kMonSize; i++) {
			core->busWrite8(core, at + i, data[i]);
		}
		Gen3Mon now;
		if (!readMon(core, at, now) || memcmp(now.raw, data.data(), kMonSize)) {
			for (uint32_t i = 0; i < kMonSize; i++) {
				core->busWrite8(core, at + i, before.raw[i]);   // should never happen: the one that was there
			}
			return false;
		}
		if (!now.egg()) {
			registerInDex(nationalSpecies(now.internalSpecies()));
			tradeEvolve(at);
		}
		return true;
	}
	std::string evolved() override {
		return evolvedName;
	}
	// Emerald, Fire Red and Leaf Green hold the same records.
	uint32_t family() const override { return 0x00030001; }
	// The bubbles are drawn over the players (coopFrame): SALUER in the menu too, not only in L+R.
	bool canEmote() override { return true; }

	EmeraldBattle eb;

	// Where the game says "Connexion en cours..." while the other player chooses, the pointers to
	// it, and free space at the ROM's end for the words that replace it (linkBegin).
	void findStandby(const std::vector<uint8_t>& rom) {
		// "{PAUSE n}Connexion en cours..." (the pause before it may differ between games).
		static const uint8_t kStandby[] = { 0xFC, 0x08, 0x10, 0xBD, 0xE3, 0xE2, 0xE2, 0xD9, 0xEC, 0xDD, 0xE3, 0xE2, 0x00,
		                                    0xD9, 0xE2, 0x00, 0xD7, 0xE3, 0xE9, 0xE6, 0xE7, 0xB0, 0xFF };
		for (size_t a = 0; a + sizeof(kStandby) <= rom.size() && !eb.standbyText; a++) {
			if (rom[a] == 0xFC && rom[a + 1] == 0x08 && memcmp(&rom[a + 3], kStandby + 3, sizeof(kStandby) - 3) == 0) {
				eb.standbyText = 0x08000000 + uint32_t(a);
			}
		}
		for (size_t a = 0; eb.standbyText && a + 4 <= rom.size() && eb.standbyPtrCount < 4; a += 4) {
			const uint32_t v = uint32_t(rom[a]) | uint32_t(rom[a + 1]) << 8 | uint32_t(rom[a + 2]) << 16 | uint32_t(rom[a + 3]) << 24;
			if (v == eb.standbyText) {
				eb.standbyPtrs[eb.standbyPtrCount++] = 0x08000000 + uint32_t(a);
			}
		}
		for (size_t a = rom.size() - 64; a > rom.size() / 2 && !eb.freeRom; a -= 4) {
			size_t k = 0;
			while (k < 64 && rom[a + k] == 0xFF) {
				k++;
			}
			if (k == 64) {
				eb.freeRom = 0x08000000 + uint32_t(a);
			}
		}
	}

	bool canBattle() override {
		if (!core || !co.game || !mons.place) {
			return false;
		}
		if (!eb.at) {
			for (const BattleAt& b : kBattleAt) {
				if (strcmp(co.game->code, b.code) == 0) {
					eb.at = &b;
				}
			}
			if (!eb.at) {
				return false;
			}
		}
		if (eb.at->frlg) {
			if (!eb.searched) {
				// setvar 0x8004, 2; setvar 0x8005, 0; special StartSpecialBattle; waitstate (Seven Island's
				// e-Reader house): the script starts at the special; the first `end` byte after it ends it.
				static const int kSig[] = { 0x16, 0x04, 0x80, 0x02, 0x00, 0x16, 0x05, 0x80, 0x00, 0x00, 0x25, -1, -1, 0x27 };
				eb.searched = true;
				const size_t n = sizeof(kSig) / sizeof(kSig[0]);
				std::vector<uint8_t> rom(0x01000000);
				for (uint32_t i = 0; i < rom.size(); i += 4) {
					const uint32_t v = core->busRead32(core, 0x08000000 + i);
					rom[i] = uint8_t(v), rom[i + 1] = uint8_t(v >> 8), rom[i + 2] = uint8_t(v >> 16), rom[i + 3] = uint8_t(v >> 24);
				}
				for (size_t a = 0; a + n <= rom.size() && !eb.script; a++) {
					size_t k = 0;
					while (k < n && (kSig[k] < 0 || rom[a + k] == kSig[k])) {
						k++;
					}
					if (k == n) {
						eb.script = 0x08000000 + uint32_t(a) + 10;
						for (size_t e = a + n; e < a + n + 256 && e < rom.size() && !eb.endByte; e++) {
							if (rom[e] == 0x02) {
								eb.endByte = 0x08000000 + uint32_t(e);
							}
						}
					}
				}
				if (!eb.endByte) {
					eb.script = 0;
				}
				findStandby(rom);
			}
			return eb.script != 0;
		}
		if (!eb.searched) {
			// special PrepSecretBaseBattleFlags; setvar 0x8004, 1; setvar 0x8005, 0;
			// special DoSpecialTrainerBattle; waitstate; compare VAR_RESULT, 3; call_if_eq
			static const int kEmerald[] = { 0x25, -1, 0x00, 0x16, 0x04, 0x80, 0x01, 0x00, 0x16, 0x05, 0x80, 0x00, 0x00, 0x25, -1, 0x00, 0x27,
			                                0x21, 0x0D, 0x80, 0x03, 0x00, 0x07, 0x01 };
			// Ruby and Sapphire: special PrepSecretBaseBattle; setvar 0x8004, 1; setvar 0x8005, 0;
			// special StartSpecialBattle; waitstate; special HealPlayerParty; release; end
			static const int kRuby[] = { 0x25, -1, 0x00, 0x16, 0x04, 0x80, 0x01, 0x00, 0x16, 0x05, 0x80, 0x00, 0x00, 0x25, -1, 0x00, 0x27,
			                             0x25, -1, 0x00, 0x6C, 0x02 };
			const int* kSig = eb.at->rubyScript ? kRuby : kEmerald;
			const size_t n = eb.at->rubyScript ? sizeof(kRuby) / sizeof(kRuby[0]) : sizeof(kEmerald) / sizeof(kEmerald[0]);
			eb.searched = true;
			std::vector<uint8_t> rom(0x01000000);
			for (uint32_t i = 0; i < rom.size(); i += 4) {
				const uint32_t v = core->busRead32(core, 0x08000000 + i);
				rom[i] = uint8_t(v), rom[i + 1] = uint8_t(v >> 8), rom[i + 2] = uint8_t(v >> 16), rom[i + 3] = uint8_t(v >> 24);
			}
			for (size_t a = 0; a + n <= rom.size() && !eb.script; a++) {
				size_t k = 0;
				while (k < n && (kSig[k] < 0 || rom[a + k] == kSig[k])) {
					k++;
				}
				if (k == n) {
					eb.script = 0x08000000 + uint32_t(a);
				}
			}
			// WaitForVBlank's loop: movs r3, #1; ldrh r1, [r2, #0x1C]; adds r0, r3, #0; ands r0, r1;
			// cmp r0, #0; beq (back).  Emerald never halts the processor: it spins there.
			static const uint8_t kWait[] = { 0x01, 0x23, 0x91, 0x8B, 0x18, 0x1C, 0x08, 0x40, 0x00, 0x28, 0xFA, 0xD0 };
			for (size_t a = 0; a + sizeof(kWait) <= 0x10000 && !eb.waitLoop; a += 2) {
				if (memcmp(&rom[a], kWait, sizeof(kWait)) == 0) {
					eb.waitLoop = 0x08000000 + uint32_t(a);
				}
			}
			if (!eb.at->rubyScript) {
				findStandby(rom);
			}
			if (!eb.at->rubyScript) {
				const size_t n = sizeof(kSecretBaseClasses);
				for (size_t a = 0; a + n <= rom.size() && !eb.classTable; a++) {
					if (memcmp(&rom[a], kSecretBaseClasses, n) == 0) {
						eb.classTable = 0x08000000 + uint32_t(a);
					}
				}
			}
		}
		return eb.script != 0;
	}

	// The game's own link battle where it has one the mod knows (Emerald).
	bool linkable() {
		eb.lr = nullptr;
		for (const LinkRam& l : kLinkRam) {
			if (eb.at && strcmp(eb.at->code, l.code) == 0) {
				eb.lr = &l;
			}
		}
		return eb.lr != nullptr;
	}

	// The player as the game's link tells it to the other game (pokeemerald's InitLocalLinkPlayer).
	std::vector<uint8_t> myLinkPlayer() {
		std::vector<uint8_t> lp(EmeraldBattle::kLinkPlayerSize, 0);
		const uint32_t sb2 = saveBlock(core, co.game->saveBlock2Ptr);
		if (sb2 < 0x02000000 || sb2 >= 0x02040000) {
			return {};
		}
		lp[0] = eb.lr->version, lp[1] = 0x40;             // version: gGameVersion + 0x4000
		lp[2] = 0x00, lp[3] = eb.lr->version >= 3 ? 0x80 : 0x00;   // lp_field_2 (0 in Ruby and Sapphire)
		for (int i = 0; i < 4; i++) {
			lp[4 + i] = rd8(core, sb2 + 0x0A + i);        // playerTrainerId
		}
		for (int i = 0; i < 8; i++) {
			lp[8 + i] = rd8(core, sb2 + i);               // playerName, ended by 0xFF
		}
		lp[0x13] = rd8(core, sb2 + 8);                    // playerGender
		lp[0x14] = uint8_t(EmeraldBattle::kLinkTypeBattle), lp[0x15] = uint8_t(EmeraldBattle::kLinkTypeBattle >> 8);
		lp[0x1A] = 3;                                     // LANGUAGE_FRENCH (only shown)
		return lp;
	}

	void battleLinkRole(int id) override {
		if (eb.phase != EmeraldBattle::Off || !canBattle()) {
			return;
		}
		if (eb.helloSent && eb.link && eb.linkId == id) {
			return;                                       // asked again each frame until it starts
		}
		eb.linkId = id;
		eb.linkWait = 0;
		eb.link = linkable();
		if (eb.link) {
			std::vector<uint8_t> hello = myLinkPlayer();
			if (hello.empty()) {
				eb.link = false;
				return;
			}
			hello.insert(hello.begin(), 0);
			eb.linkOut.push_back(std::move(hello));
			eb.helloSent = true;
		}
	}

	bool battleLinkOut(std::vector<uint8_t>& out) override {
		if (eb.linkOut.empty()) {
			return false;
		}
		out = std::move(eb.linkOut.front());
		eb.linkOut.pop_front();
		return true;
	}

	void battleLinkIn(const std::vector<uint8_t>& data) override {
		eb.linkCalls++;
		if (data.size() == 1 + EmeraldBattle::kLinkPlayerSize && data[0] == 0) {
			eb.peerPlayer.assign(data.begin() + 1, data.end());
		} else if (data.size() > 1 && data.size() <= 1 + 0x500 && data[0] == 1 && eb.link && eb.phase != EmeraldBattle::Off) {
			eb.linkIn[1 - eb.linkId].emplace_back(data.begin() + 1, data.end());
			eb.linkGot++;
		}
	}

	void battlePeerGone() override {
		if (eb.linked) {
			eb.peerGone = true;
		}
	}

	// The other player gone, each frame: the mod answers for its battler as its game would, by
	// running (a link battle's forfeit: the game ends it itself, "won", and leaves it as after any
	// link battle).  Its game's "done" for every command is taken as given (its bits in the
	// controllers' flags cleared, see below), a move asked for is declined (back to the action), a Pokemon
	// asked for after a faint is the first one standing.
	// sEndTurnFuncsTable (battle_main.c), found by its shape: nine Thumb functions, the outcomes
	// LOST and DREW alike, PLAYER_TELEPORTED, CAUGHT and NO_SAFARI_BALLS alike.  One in each of
	// Ruby, Sapphire, Emerald, Fire Red and Leaf Green (French, checked).
	uint32_t findEndTurns() {
		for (uint32_t a = 0x08000000; a < 0x08400000; a += 4) {
			uint32_t e[9];
			bool ok = true;
			for (int i = 0; i < 9 && ok; i++) {
				e[i] = core->busRead32(core, a + uint32_t(i) * 4);
				ok = (e[i] & 1) && e[i] > 0x08000000 && e[i] < 0x08100000;
			}
			if (ok && e[2] == e[3] && e[5] == e[7] && e[7] == e[8] && e[0] != e[1] && e[1] != e[2] && e[2] != e[4] &&
			    e[4] != e[5] && e[5] != e[6] && e[0] != e[5] && e[1] != e[5] && e[1] != e[4]) {
				return a;
			}
		}
		return 1;
	}

	void linkGoneTick() {
		const uint32_t peer = uint32_t(1 - eb.linkId);             // its battler is its link id
		constexpr uint32_t kIsMaster = 1u << 2;                   // BATTLE_TYPE_IS_MASTER
		if (!(rd32(core, eb.at->typeFlags) & kIsMaster)) {
			// Only the master runs the battle; this slave just shows it, and has no one to show it
			// now.  It runs the game's end of a link battle won itself (HandleEndTurn_BattleWon:
			// "<player> defeated <them>!", then the link closed as after any link battle), its
			// controllers put back at rest first (the action menu would keep this player's).
			if (!eb.slaveEnded) {
				if (!eb.endTurns) {
					eb.endTurns = findEndTurns();
				}
				eb.slaveEnded = true;
				if (eb.endTurns > 1) {
					for (uint32_t b = 0; b < 2; b++) {
						if (eb.idleFuncs[b]) {
							core->busWrite32(core, eb.lr->controllerFuncs + b * 4, eb.idleFuncs[b]);
						}
					}
					core->busWrite32(core, eb.lr->execFlags, 0);
					core->busWrite8(core, eb.at->outcome, 1);        // B_OUTCOME_WON
					core->busWrite32(core, eb.at->typeFlags, rd32(core, eb.at->typeFlags) | kIsMaster);
					core->busWrite32(core, eb.lr->mainFunc, core->busRead32(core, eb.endTurns + 4));
				}
			}
			uint32_t ex = rd32(core, eb.lr->execFlags);
			const uint32_t local = (ex >> (uint32_t(eb.linkId) * 4)) & 0xF, theirs = (ex >> (peer * 4)) & 0xF;
			ex &= ~((theirs & ~local) << (peer * 4));
			core->busWrite32(core, eb.lr->execFlags, ex);
			return;
		}
		const uint32_t a = eb.lr->bufferA + peer * 0x200, b = eb.lr->bufferB + peer * 0x200;
		const uint8_t cmd = rd8(core, a);
		constexpr uint8_t kChooseMove = 20, kChoosePokemon = 22, kActionRun = 3;
		if (cmd == kChooseMove) {
			core->busWrite8(core, b + 1, 0);
			core->busWrite8(core, b + 2, 0xFF);
			core->busWrite8(core, b + 3, 0xFF);
		} else if (cmd == kChoosePokemon) {
			const uint32_t out = rd16(core, eb.lr->partyIndexes + peer * 2);
			for (uint32_t i = 0; i < 6; i++) {
				if (i != out && rd16(core, eb.lr->enemyParty + i * kMonSize + 0x56)) {
					core->busWrite8(core, b + 1, uint8_t(i));
					break;
				}
			}
		} else {
			core->busWrite8(core, b + 1, kActionRun);
		}
		// Its "done" for a battler only once this game's own controller is done with it, as the
		// real one comes after: on the slave the master's bits are also the local "active" ones, and
		// clearing them first would stop this player's own controller in the middle of a command.
		uint32_t ex = rd32(core, eb.lr->execFlags);
		const uint32_t local = (ex >> (uint32_t(eb.linkId) * 4)) & 0xF, theirs = (ex >> (peer * 4)) & 0xF;
		ex &= ~((theirs & ~local) << (peer * 4));
		core->busWrite32(core, eb.lr->execFlags, ex);
	}

	// The battle the script started (a secret base's) becomes the game's link battle, before the
	// battle reads its flags: both players, the link's state as an open cable would leave it.
	void linkBegin() {
		const std::vector<uint8_t> mine = myLinkPlayer();
		for (uint32_t i = 0; i < 2; i++) {
			const std::vector<uint8_t>& lp = int(i) == eb.linkId ? mine : eb.peerPlayer;
			for (uint32_t b = 0; b < EmeraldBattle::kLinkPlayerSize; b++) {
				const uint8_t v = b == 0x18 ? uint8_t(i) : b == 0x19 ? 0 : lp[b];   // id: the battler
				core->busWrite8(core, eb.lr->players + i * EmeraldBattle::kLinkPlayerSize + b, v);
				core->busWrite8(core, eb.lr->savedPlayers + i * EmeraldBattle::kLinkPlayerSize + b, v);
			}
		}
		eb.linkTypeWas = uint16_t(rd16(core, eb.lr->linkType));
		for (uint32_t i = 0; i < 4; i++) {
			eb.linkWas[i] = rd8(core, eb.lr->link + i);
		}
		eb.sioWas = static_cast<GBA*>(core->board)->sio.siocnt;
		eb.serialIrqWas = (core->busRead16(core, 0x04000200) & 0x80) != 0;
		core->busWrite8(core, eb.lr->savedCount, 2);
		core->busWrite16(core, eb.lr->linkType, EmeraldBattle::kLinkTypeBattle);
		core->busWrite16(core, eb.lr->opponent, EmeraldBattle::kTrainerLinkOpponent);
		if (eb.lr->wireless) {
			core->busWrite8(core, eb.lr->wireless, 0);
		}
		core->busWrite32(core, eb.lr->callback, 0);
		core->busWrite8(core, eb.lr->blockSend + 8, 0);
		core->busWrite32(core, eb.lr->blockStatus, 0);
		core->busWrite8(core, eb.lr->remote, 1);
		// The last battle's outcome stays until this one's set-up clears it: meanwhile linkTick would
		// take it for this one's and close the link (seen in Fire Red: its battle then waits forever).
		core->busWrite8(core, eb.at->outcome, 0);
		if (eb.lr->localId) {
			core->busWrite8(core, eb.lr->localId, uint8_t(eb.linkId));
		}
		core->busWrite32(core, eb.at->typeFlags, EmeraldBattle::kBattleLink | EmeraldBattle::kTrainerBattle);
		eb.sentOwn = false;
		eb.statusOurs[0] = eb.statusOurs[1] = false;
		eb.linked = true;
		linkHold();
		putBaseBack();      // no secret base in a link battle
		if (eb.standbyText && eb.freeRom && eb.standbyPtrCount) {
			std::vector<uint8_t> text = { 0xFC, 0x08, 0x10 };
			for (char c : std::string("En attente de ")) {
				text.push_back(gbaChar(c));
			}
			for (size_t i = 0; i < eb.peerName.size() && i < 15; i++) {
				text.push_back(gbaChar(eb.peerName[i]));
			}
			text.push_back(0xB0);       // ...
			text.push_back(0xFF);
			for (uint32_t i = 0; i < text.size() && i < 64; i++) {
				core->rawWrite8(core, eb.freeRom + i, -1, text[i]);
			}
			for (int p = 0; p < eb.standbyPtrCount; p++) {
				for (uint32_t b = 0; b < 4; b++) {
					core->rawWrite8(core, eb.standbyPtrs[p] + b, -1, uint8_t(eb.freeRom >> (8 * b)));
				}
			}
			eb.standbyPatched = true;
		}
	}

	// Each frame: the cable as the game expects it, never opened (gLink.state stays where
	// LinkMain1 does nothing, never master: no handshake), and this player's multiplayer id.
	void linkHold() {
		GBA* gba = static_cast<GBA*>(core->board);
		gba->sio.siocnt = uint16_t((gba->sio.siocnt & ~0x30) | (eb.linkId << 4));
		core->busWrite8(core, eb.lr->link + 0, 0);
		if (rd8(core, eb.lr->link + 1) == 0) {
			core->busWrite8(core, eb.lr->link + 1, 1);
		}
		core->busWrite8(core, eb.lr->link + 2, uint8_t(eb.linkId));
		core->busWrite8(core, eb.lr->link + 3, 2);
		core->busWrite8(core, eb.lr->advance, 0);
	}

	// Each frame of the link battle: the block the game started goes to both slots (the cable
	// echoes it to its sender) and to the other game; the blocks received go in, one at a time
	// per player, once the game has read the last one.
	// The lab's trace of the link's blocks, kept in memory (writing a file each block changed the
	// timing enough to hide what it was looking for); `lientrace <file>` writes it out.
	void linkTrace(const char* what, int slot, const std::vector<uint8_t>& b) {
		if (!getenv("GBA_LAB")) {
			return;
		}
		char line[160];
		int n = snprintf(line, sizeof(line), "%d %s %d n=%zu :", eb.frames, what, slot, b.size());
		for (size_t i = 0; i < b.size() && i < 12 && n > 0 && n < int(sizeof(line)) - 4; i++) {
			n += snprintf(line + n, sizeof(line) - size_t(n), " %02x", b[i]);
		}
		snprintf(line + n, sizeof(line) - size_t(n), " st=%02x%02x ex=%08x", rd8(core, eb.lr->blockStatus),
		         rd8(core, eb.lr->blockStatus + 1), rd32(core, eb.lr->execFlags));
		eb.trace.push_back(line);
		if (eb.trace.size() > 4000) {
			eb.trace.pop_front();
		}
	}

	void linkTick() {
		eb.linkClock++;
		if (getenv("GBA_LAB")) {
			// The lab: the battle's start (gBattleCommunication[0], right after gBattleOutcome's
			// neighbours), the link's callback and the block flags, each time one changes.
			const uint32_t comm = rd8(core, eb.at->outcome - 8), cb = rd32(core, eb.lr->callback);
			const uint32_t st = rd8(core, eb.lr->blockStatus) | (rd8(core, eb.lr->blockStatus + 1) << 8);
			const uint32_t now = comm | (st << 8) | (cb ? 1u << 24 : 0);
			if (now != eb.traceState) {
				eb.traceState = now;
				char line[96];
				snprintf(line, sizeof(line), "%d etat com=%u cb=%08x st=%04x", eb.frames, comm, cb, st);
				eb.trace.push_back(line);
			}
		}
		linkHold();
		if (eb.lr->version < 3 && !rd8(core, eb.at->outcome)) {
			// Ruby and Sapphire open the link whatever it is (HandleLinkBattleSetup calls OpenLink,
			// which says no other player is there yet, until a handshake that never comes here).
			core->busWrite8(core, eb.lr->remote, 1);
		}
		if (eb.lr->version < 3) {
			// OpenLink also starts the serial port: with no cable, mGBA gives the game its own words
			// back, and its own link code then marks its own block received whenever (seen in the
			// lab: the parties' exchange one round off, both games waiting).  The mod carries the
			// blocks: no serial interrupt while it does (put back by linkEnd).
			core->busWrite16(core, 0x04000200, uint16_t(core->busRead16(core, 0x04000200) & ~0x80));
		}
		if (eb.peerGone) {
			linkGoneTick();
		} else if (rd32(core, eb.lr->execFlags) == 0) {
			for (uint32_t b = 0; b < 2; b++) {
				const uint32_t f = rd32(core, eb.lr->controllerFuncs + b * 4);
				if (f > 0x08000000 && f < 0x08200000) {
					eb.idleFuncs[b] = f;
				}
			}
		}
		if (eb.at->frlg && !eb.frlgEnded && eb.linkClock > 120) {
			// The script waits for the battle (waitstate): once back, it ends instead of going on
			// with the e-Reader house's words.
			core->busWrite32(core, eb.at->context + 8, eb.endByte);
			eb.frlgEnded = true;
		}
		if (rd8(core, eb.lr->blockSend + 8)) {
			const uint32_t size = rd16(core, eb.lr->blockSend + 2);
			const uint32_t src = rd32(core, eb.lr->blockSend + 4);
			if (size > 0 && size <= 0x500 && src >= 0x02000000 && src + size <= 0x03008000) {
				std::vector<uint8_t> block(size);
				for (uint32_t i = 0; i < size; i++) {
					block[i] = rd8(core, src + i);
				}
				eb.linkIn[eb.linkId].push_back(block);
				eb.sentOwn = true;
				linkTrace("envoi", eb.linkId, block);
				block.insert(block.begin(), 1);
				eb.linkOut.push_back(std::move(block));
				eb.linkSent++;
			}
			core->busWrite8(core, eb.lr->blockSend + 8, 0);
			core->busWrite32(core, eb.lr->callback, 0);
		} else if (rd32(core, eb.lr->callback)) {
			// Waiting on the others (standby, or closing the link): nobody to wait for here.  Once
			// the battle is decided, closing it lets the game leave the battle.
			core->busWrite32(core, eb.lr->callback, 0);
			if (rd8(core, eb.at->outcome)) {
				core->busWrite8(core, eb.lr->remote, 0);
				core->busWrite32(core, eb.at->typeFlags, rd32(core, eb.at->typeFlags) & ~EmeraldBattle::kBattleLinkIn);
			}
		}
		// At a cable's pace: a block takes frames to come through (link.c sends 14 bytes a command),
		// never two in a row.  The game relies on it: a controller waiting two frames before it
		// draws (LinkOpponentHandleDrawPartyStatusSummary) loses its "active" bit when the master's
		// "done" for the same battler comes in meanwhile (on the slave, player 0's bits are the
		// local ones) and never ends: both games then wait for each other.  Seen in the lab when
		// the relay brought the two blocks two frames apart.
		for (uint32_t p = 0; p < 2; p++) {
			// A block received is only ever one the mod gave: a flag it did not raise is dropped.
			if (!rd8(core, eb.lr->blockStatus + p)) {
				eb.statusOurs[p] = false;
			} else if (!eb.statusOurs[p]) {
				core->busWrite8(core, eb.lr->blockStatus + p, 0);
				eb.strays++;
			}
		}
		for (uint32_t p = 0; p < 2; p++) {
			// Nothing from the other game before this one has sent its first block: its battle has
			// not opened the link yet (Ruby's OpenLink clears the flags, the block would be lost
			// and the parties' exchange one round off; seen in the lab).
			if (int(p) != eb.linkId && !eb.sentOwn) {
				continue;
			}
			if (eb.linkIn[p].empty() || rd8(core, eb.lr->blockStatus + p) || eb.linkClock < eb.linkNext[p]) {
				continue;
			}
			// As link.c's LINKCMD_CONT_BLOCK: up to 0x100 in the player's slot, a bigger one in
			// gDecompressionBuffer (whoever sent it).
			const std::vector<uint8_t>& block = eb.linkIn[p].front();
			const bool big = block.size() > 0x100;
			const uint32_t to = big ? eb.lr->bigRecv : eb.lr->blockRecv + p * 0x100;
			for (uint32_t i = 0; i < block.size(); i++) {
				core->busWrite8(core, to + i, block[i]);
			}
			eb.linkBig += big;
			eb.linkNext[p] = eb.linkClock + 3 + int((block.size() + 13) / 14);
			linkTrace("livre", int(p), block);
			core->busWrite8(core, eb.lr->blockStatus + p, 1);
			eb.statusOurs[p] = true;
			eb.linkIn[p].pop_front();
		}
	}

	// After it: the link closed, the port as it was.
	void linkEnd() {
		if (eb.standbyPatched) {
			for (int p = 0; p < eb.standbyPtrCount; p++) {
				for (uint32_t b = 0; b < 4; b++) {
					core->rawWrite8(core, eb.standbyPtrs[p] + b, -1, uint8_t(eb.standbyText >> (8 * b)));
				}
			}
			for (uint32_t i = 0; i < 64; i++) {
				core->rawWrite8(core, eb.freeRom + i, -1, 0xFF);
			}
			eb.standbyPatched = false;
		}
		if (eb.linked) {
			static_cast<GBA*>(core->board)->sio.siocnt = eb.sioWas;
			if (eb.lr->version < 3 && eb.serialIrqWas) {
				core->busWrite16(core, 0x04000200, uint16_t(core->busRead16(core, 0x04000200) | 0x80));
			}
			for (uint32_t i = 0; i < 4; i++) {
				core->busWrite8(core, eb.lr->link + i, eb.linkWas[i]);
			}
			core->busWrite16(core, eb.lr->linkType, eb.linkTypeWas);
			core->busWrite8(core, eb.lr->remote, 0);
			core->busWrite32(core, eb.lr->callback, 0);
			core->busWrite8(core, eb.lr->blockSend + 8, 0);
			core->busWrite16(core, eb.lr->opponent, 0);
		}
		eb.linked = false;
		eb.link = false;
		eb.helloSent = false;
		eb.peerGone = false;
		eb.slaveEnded = false;
		eb.idleFuncs[0] = eb.idleFuncs[1] = 0;
		eb.linkWait = 0;
		eb.peerPlayer.clear();
		eb.linkIn[0].clear();
		eb.linkIn[1].clear();
		eb.linkNext[0] = eb.linkNext[1] = 0;
		eb.statusOurs[0] = eb.statusOurs[1] = false;
		eb.sentOwn = false;
	}

	bool startBattle(const std::vector<CoopTrade::Mon>& them, const std::string& name) override {
		eb.peerName = name;
		if (!canBattle() || eb.phase != EmeraldBattle::Off || !free() || rd8(core, eb.at->status) != 2) {
			return false;
		}
		const uint32_t sb1 = saveBlock(core, co.game->saveBlock1Ptr);
		if (sb1 < 0x02000000 || sb1 >= 0x02040000 || !mons.partyAt) {
			return false;
		}
		// Their Pokemon able to fight, healed: the battle is between full teams.
		std::vector<std::vector<uint8_t>> theirs;
		uint8_t record[EmeraldBattle::kBaseSize] = {};
		for (const CoopTrade::Mon& t : them) {
			if (t.data.size() != kMonSize || theirs.size() >= 6) {
				continue;
			}
			Gen3Mon m;
			memcpy(m.raw, t.data.data(), kMonSize);
			m.decrypt();
			if (!m.sane() || m.egg()) {
				continue;
			}
			std::vector<uint8_t> raw(m.raw, m.raw + kMonSize);
			raw[0x50] = raw[0x51] = raw[0x52] = raw[0x53] = 0;     // no status
			raw[0x56] = raw[0x58];                                  // all its HP
			raw[0x57] = raw[0x59];
			// SecretBaseParty: personality[6] at 0x34, moves[24] at 0x4C, species[6] at 0x7C,
			// heldItems[6] at 0x88, levels[6] at 0x94, EVs[6] at 0x9A (in the base, from 0x1A9C).
			const size_t i = theirs.size();
			const int attacks = kBlockOrder[m.personality() % 24][1] * 12, evs = kBlockOrder[m.personality() % 24][2] * 12;
			auto put16 = [&](size_t at, uint16_t v) { record[at] = uint8_t(v); record[at + 1] = uint8_t(v >> 8); };
			for (int b = 0; b < 4; b++) {
				record[0x34 + i * 4 + b] = m.raw[b];
			}
			for (int k = 0; k < 4; k++) {
				put16(0x4C + (i * 4 + k) * 2, m.u16(m.data + attacks + k * 2));
			}
			put16(0x7C + i * 2, m.internalSpecies());
			put16(0x88 + i * 2, m.u16(m.data + m.growth + 2));
			record[0x94 + i] = m.level();
			record[0x9A + i] = m.data[evs];
			theirs.push_back(std::move(raw));
		}
		if (theirs.empty()) {
			return false;
		}
		record[0] = 1;                                    // a base id: the slot is taken
		uint32_t hash = 2166136261u;
		for (char c : name) {
			hash = (hash ^ uint8_t(c)) * 16777619u;
		}
		// Its owner's sex (the trainer's class and picture): the trainer of the first Pokemon, which
		// the other player most likely caught (origins, bit 15).
		// Most of its Pokemon's trainer: a traded one at the head of the team does not decide.
		bool female = (hash >> 7) & 1;
		{
			int girls = 0;
			for (const std::vector<uint8_t>& raw : theirs) {
				Gen3Mon m;
				memcpy(m.raw, raw.data(), kMonSize);
				m.decrypt();
				girls += (m.u16(m.data + m.misc + 2) >> 15) & 1;
			}
			Gen3Mon first;
			memcpy(first.raw, theirs[0].data(), kMonSize);
			first.decrypt();
			const int n = int(theirs.size());
			female = 2 * girls == n ? ((first.u16(first.data + first.misc + 2) >> 15) & 1) : 2 * girls > n;
		}
		record[1] = uint8_t(female ? 1 : 0) << 4;
		for (int k = 0; k < 7; k++) {
			record[2 + k] = k < int(name.size()) ? gbaChar(name[size_t(k)]) : 0xFF;
		}
		for (int k = 0; k < 4; k++) {
			record[9 + k] = uint8_t(hash >> (8 * k));
		}
		record[13] = 3;                                   // LANGUAGE_FRENCH: written as is

		// What goes back after.
		eb.sb1 = sb1;
		for (uint32_t i = 0; i < 6 * kMonSize; i++) {
			eb.party[i] = rd8(core, mons.partyAt + i);
		}
		eb.partyCount = rd8(core, mons.place->count);
		const uint32_t sb2 = saveBlock(core, co.game->saveBlock2Ptr);
		if (sb2 < 0x02000000 || sb2 >= 0x02040000) {
			return false;   // nothing written yet
		}
		const uint32_t key = eb.at->key ? rd32(core, sb2 + eb.at->key) : 0;
		eb.money = rd32(core, sb1 + eb.at->money) ^ key;
		for (uint32_t i = 0; i < EmeraldBattle::kBagSize; i++) {
			eb.bag[i] = rd8(core, sb1 + eb.at->bag + i) ^ bagKeyByte(key, i);
		}
		for (uint32_t i = 0; i < EmeraldBattle::kOwnedSize; i++) {
			eb.owned[i] = rd8(core, sb2 + EmeraldBattle::kOwnedInSb2 + i);
		}
		if (eb.at->frlg && eb.link) {
			// Fire Red's link battle: as the e-Reader house's script starts it, with the link's flags
			// from the start (StartSpecialBattle's case 1 keeps them), once the other game has said
			// who its player is (asked again each frame until then).
			if (eb.peerPlayer.empty()) {
				return false;
			}
			for (uint32_t i = 0; i < 8; i++) {
				eb.nameWas[i] = rd8(core, sb2 + EmeraldBattle::kFrEReaderName + i);
			}
			core->busWrite16(core, EmeraldBattle::kFrVar8004, 1);
			eb.baseBack = true;
			eb.recordDone = true;
			const uint32_t ctx = eb.at->context;
			core->busWrite32(core, ctx, 0x00000100);
			core->busWrite32(core, ctx + 4, 0);
			core->busWrite32(core, ctx + 8, eb.script);
			for (uint32_t i = 0; i < 4; i++) {
				core->busWrite32(core, ctx + 0x64 + i * 4, 0);
			}
			core->busWrite8(core, co.game->lockControls, 1);
			core->busWrite8(core, eb.at->status, 0);
			eb.theirs = std::move(theirs);
			linkBegin();
			eb.frlgEnded = false;
			eb.exactPending = false;
			eb.exact = true;
			eb.lost = false;
			eb.phase = EmeraldBattle::Fighting;
			eb.frames = 0;
			eb.outcome = -1;
			return true;
		}
		if (eb.at->frlg) {
			// Their exact records as the enemy party, the rest empty; then the trainer and the special.
			for (uint32_t i = 0; i < 6 * kMonSize; i++) {
				const size_t mon = i / kMonSize, b = i % kMonSize;
				core->busWrite8(core, eb.at->enemyParty + i, mon < theirs.size() ? theirs[mon][b] : 0);
			}
			core->busWrite8(core, EmeraldBattle::kFrEnemyCount, uint8_t(theirs.size()));
			core->busWrite32(core, eb.at->typeFlags, EmeraldBattle::kTrainerBattle | EmeraldBattle::kEReaderBattle);
			for (uint32_t i = 0; i < 8; i++) {
				eb.nameWas[i] = rd8(core, sb2 + EmeraldBattle::kFrEReaderName + i);
				core->busWrite8(core, sb2 + EmeraldBattle::kFrEReaderName + i, i < 7 ? record[2 + i] : 0xFF);
			}
			core->busWrite16(core, EmeraldBattle::kFrOpponent, EmeraldBattle::kSecretBaseTrainer);
			core->busWrite16(core, EmeraldBattle::kFrVar8004, 1);
			memcpy(eb.record, record, sizeof(eb.record));
			eb.recordDone = false;
			eb.baseBack = true;                           // no base slot in these games
			const uint32_t ctx = eb.at->context;
			core->busWrite32(core, ctx, 0x00000100);      // stackDepth 0, mode 1 (bytecode), comparison 0
			core->busWrite32(core, ctx + 4, 0);
			core->busWrite32(core, ctx + 8, eb.script);
			for (uint32_t i = 0; i < 4; i++) {
				core->busWrite32(core, ctx + 0x64 + i * 4, 0);
			}
			core->busWrite8(core, co.game->lockControls, 1);
			core->busWrite8(core, eb.at->status, 0);
			eb.theirs = std::move(theirs);
			eb.exactPending = false;
			eb.exact = true;                              // written before the battle: the game keeps them
			eb.lost = false;
			eb.phase = EmeraldBattle::Starting;
			eb.frames = 0;
			eb.outcome = -1;
			return true;
		}
		const auto var = [&](uint16_t id) { return sb1 + eb.at->varsInSb1 + (id - 0x4000) * 2; };
		eb.varBase = uint16_t(rd16(core, var(EmeraldBattle::kVarCurrentBase)));
		if (eb.at->tvVars) {
			eb.varLow = uint16_t(rd16(core, var(EmeraldBattle::kVarTvLow)));
			eb.varHigh = uint16_t(rd16(core, var(EmeraldBattle::kVarTvHigh)));
		}
		const uint32_t slot = sb1 + eb.at->basesInSb1 + EmeraldBattle::kSlot * EmeraldBattle::kBaseSize;
		for (uint32_t i = 0; i < EmeraldBattle::kBaseSize; i++) {
			eb.base[i] = rd8(core, slot + i);
		}
		eb.baseBack = false;

		for (uint32_t i = 0; i < EmeraldBattle::kBaseSize; i++) {
			core->busWrite8(core, slot + i, record[i]);
		}
		core->busWrite16(core, var(EmeraldBattle::kVarCurrentBase), uint16_t(EmeraldBattle::kSlot));
		// ScriptContext_SetupScript, as the game does it: bytecode mode, the script, nothing on the
		// stack, controls held, running.
		const uint32_t ctx = eb.at->context;
		core->busWrite32(core, ctx, 0x00000100);         // stackDepth 0, mode 1 (bytecode), comparison 0
		core->busWrite32(core, ctx + 4, 0);              // nativePtr
		core->busWrite32(core, ctx + 8, eb.script);      // scriptPtr
		for (uint32_t i = 0; i < 4; i++) {
			core->busWrite32(core, ctx + 0x64 + i * 4, 0);
		}
		core->busWrite8(core, eb.at->status, 0);   // the game holds the controls from its next frame
		if (eb.classTable && !eb.link) {
			for (uint32_t i = 0; i < sizeof(kSecretBaseClasses); i++) {
				core->rawWrite8(core, eb.classTable + i, -1, i < 5 ? EmeraldBattle::kBrendan : EmeraldBattle::kMay);
			}
			eb.classesPatched = true;
		}
		eb.theirs = std::move(theirs);
		eb.exactPending = false;
		eb.exact = false;
		eb.lost = false;
		eb.phase = EmeraldBattle::Starting;
		eb.frames = 0;
		eb.outcome = -1;
		return true;
	}

	// How it went, once (asked each frame while the menu says a battle is on).
	int battleOutcome() override {
		if (eb.phase != EmeraldBattle::Off) {
			return -1;
		}
		const int o = eb.outcome < 0 ? 0 : eb.outcome;
		eb.outcome = -1;
		return o;
	}

	// Each frame (from tradeKeys): the battle the mod led goes on.
	void battleTick() {
		if (!core || eb.phase == EmeraldBattle::Off) {
			return;
		}
		eb.frames++;
		const uint8_t status = rd8(core, eb.at->status);
		if (eb.linked) {
			linkTick();
		}
		if (eb.phase == EmeraldBattle::Starting && eb.at->frlg) {
			// The battle has its resources: the base's record for its name and picture, and the
			// script goes on at an `end` once back on the field.
			const uint32_t res = rd32(core, EmeraldBattle::kFrResources);
			const uint32_t base = res >= 0x02000000 && res < 0x02040000 ? rd32(core, res) : 0;
			if (rd16(core, EmeraldBattle::kFrOpponent) == EmeraldBattle::kSecretBaseTrainer && base >= 0x02000000 && base < 0x02040000) {
				for (uint32_t i = 0; i < sizeof(eb.record); i++) {
					core->busWrite8(core, base + i, eb.record[i]);
				}
				eb.recordDone = true;
				core->busWrite32(core, eb.at->context + 8, eb.endByte);
				eb.phase = EmeraldBattle::Fighting;
				eb.frames = 0;
			} else if (eb.frames > 60 * 20 || (eb.frames > 30 && status == 2)) {
				finishBattle(0);     // it never started
			}
			return;
		}
		if (eb.phase == EmeraldBattle::Starting && eb.link) {
			// The script's battle is set up (DoSpecialTrainerBattle wrote its flags) and has not
			// begun (CB2_InitBattle moves the save blocks): it becomes the link battle, once the
			// other game has said who its player is.  Begun without it: a battle against its party.
			const uint32_t flags = rd32(core, eb.at->typeFlags);
			// Ruby and Sapphire have no secret base flag: their trainer is TRAINER_SECRET_BASE.  Their
			// save blocks never move: begun is the battle's transition over, a second at most after
			// the special, the link waited for no longer than that.
			const bool baseBattle = eb.at->opponent
			                            ? (flags & EmeraldBattle::kTrainerBattle) && rd16(core, eb.at->opponent) == EmeraldBattle::kSecretBaseTrainer
			                            : (flags & EmeraldBattle::kSecretBaseFlag) != 0;
			if (saveBlock(core, co.game->saveBlock1Ptr) != eb.sb1 || eb.frames > 60 * 20 || (eb.frames > 30 && status == 2 && !baseBattle) ||
			    (eb.at->opponent && baseBattle && eb.peerPlayer.empty() && ++eb.linkWait > 30)) {
				eb.link = false;    // begun without the link, or never begun: as before
			} else if (baseBattle && !eb.peerPlayer.empty()) {
				linkBegin();
				eb.phase = EmeraldBattle::Fighting;
				eb.frames = 0;
				eb.exact = true;
				return;
			} else {
				return;     // not the party left in gEnemyParty by a battle before: the link's
			}
		}
		if (eb.phase == EmeraldBattle::Starting) {
			const uint32_t flags = rd32(core, eb.at->typeFlags);
			// The game has built its enemy party from the base (same personality: same species).
			const bool secretBase = eb.at->opponent
			                            ? (flags & EmeraldBattle::kTrainerBattle) && rd16(core, eb.at->opponent) == EmeraldBattle::kSecretBaseTrainer
			                            : (flags & EmeraldBattle::kSecretBaseFlag) != 0;
			if (secretBase && rd32(core, eb.at->enemyParty) == firstPersonality()) {
				eb.phase = EmeraldBattle::Fighting;
				eb.frames = 0;
				eb.exactPending = true;
			} else if (eb.frames > 60 * 20 || (eb.frames > 30 && status == 2)) {
				finishBattle(0);     // it never started
			}
			return;
		}
		// Then, at the first frame the game waits for the screen (spinning in WaitForVBlank, or its
		// processor halted), the save's slot goes back and the other player's exact records replace the copies the
		// game built (nickname, IVs and all).  Only then: the frames of a battle's start run longer
		// than a frame, and a write while the game is still at work lands between its own decrypting
		// and encrypting of the same Pokemon (it then never got past the start, seen in the lab).
		if (eb.exactPending) {
			const ARMCore* arm = static_cast<const ARMCore*>(core->cpu);
			const uint32_t pc = arm->gprs[15];   // two instructions ahead (the pipeline)
			if (arm->halted || (eb.waitLoop && pc >= eb.waitLoop && pc <= eb.waitLoop + 0x10)) {
				eb.exactPending = false;
				putBaseBack();
				if (rd32(core, eb.at->enemyParty) == firstPersonality()) {
					for (size_t i = 0; i < eb.theirs.size(); i++) {
						for (uint32_t b = 0; b < kMonSize; b++) {
							core->busWrite8(core, eb.at->enemyParty + uint32_t(i) * kMonSize + b, eb.theirs[i][b]);
						}
					}
					eb.exact = true;
				}
			} else if (eb.frames > 45) {
				eb.exactPending = false;   // never idle: the game's own copies stay
				putBaseBack();
			}
			return;
		}
		// A reset (the title screen: no save block) or a save state from elsewhere: whatever is on
		// the field afterwards is not this battle's end, and the party kept from before it must not
		// be written over another save.
		if (!currentSb1()) {
			eb.lost = true;
			return;
		}
		// Over once the script that led it has ended, back on the field.
		if (status == 2 && rd8(core, co.game->lockControls) == 0 && co.myField && eb.frames > 60) {
			if (eb.lost || !samePartyAsBefore()) {
				linkEnd();
				putClassesBack();
				eb.theirs.clear();
				eb.phase = EmeraldBattle::Off;
				eb.outcome = 0;
				return;
			}
			const uint8_t o = rd8(core, eb.at->outcome);
			finishBattle(o == 1 ? 1 : o == 2 ? 2 : 3);
		}
	}

	// The same Pokemon as when the battle began, in the same order (a battle changes their HP,
	// EXP, even their species, never who they are).
	bool samePartyAsBefore() {
		if (rd8(core, mons.place->count) != eb.partyCount) {
			return false;
		}
		for (uint32_t i = 0; i < eb.partyCount && i < 6; i++) {
			const uint8_t* r = eb.party + i * kMonSize;
			const uint32_t was = uint32_t(r[0]) | uint32_t(r[1]) << 8 | uint32_t(r[2]) << 16 | uint32_t(r[3]) << 24;
			if (rd32(core, mons.partyAt + i * kMonSize) != was) {
				return false;
			}
		}
		return true;
	}

	// The save blocks move when a battle starts (MoveSaveBlocks_ResetHeap) and when the field
	// comes back: always where the pointer says now.
	bool currentSb1() {
		const uint32_t sb1 = saveBlock(core, co.game->saveBlock1Ptr);
		if (sb1 < 0x02000000 || sb1 >= 0x02040000) {
			return false;
		}
		eb.sb1 = sb1;
		return true;
	}

	uint32_t firstPersonality() const {
		const std::vector<uint8_t>& r = eb.theirs[0];
		return uint32_t(r[0]) | uint32_t(r[1]) << 8 | uint32_t(r[2]) << 16 | uint32_t(r[3]) << 24;
	}

	void putBaseBack() {
		if (eb.baseBack || !currentSb1()) {
			return;
		}
		const uint32_t slot = eb.sb1 + eb.at->basesInSb1 + EmeraldBattle::kSlot * EmeraldBattle::kBaseSize;
		for (uint32_t i = 0; i < EmeraldBattle::kBaseSize; i++) {
			core->busWrite8(core, slot + i, eb.base[i]);
		}
		core->busWrite16(core, eb.sb1 + eb.at->varsInSb1 + (EmeraldBattle::kVarCurrentBase - 0x4000) * 2, eb.varBase);
		eb.baseBack = true;
	}

	// Everything as it was before the battle.  The save blocks may have moved (the field was
	// loaded again): they are read from their pointer.
	void putClassesBack() {
		if (!eb.classesPatched) {
			return;
		}
		for (uint32_t i = 0; i < sizeof(kSecretBaseClasses); i++) {
			core->rawWrite8(core, eb.classTable + i, -1, kSecretBaseClasses[i]);
		}
		eb.classesPatched = false;
	}

	void finishBattle(int outcome) {
		linkEnd();
		putClassesBack();
		putBaseBack();
		if (!currentSb1()) {
			eb.theirs.clear();       // no save to put anything back in
			eb.phase = EmeraldBattle::Off;
			eb.outcome = 0;
			return;
		}
		for (uint32_t i = 0; i < 6 * kMonSize; i++) {
			core->busWrite8(core, mons.partyAt + i, eb.party[i]);
		}
		core->busWrite8(core, mons.place->count, eb.partyCount);
		const uint32_t sb2 = saveBlock(core, co.game->saveBlock2Ptr);
		if (sb2 >= 0x02000000 && sb2 < 0x02040000) {
			// Hidden with the key of now, not the one of before the battle.
			const uint32_t key = eb.at->key ? rd32(core, sb2 + eb.at->key) : 0;
			core->busWrite32(core, eb.sb1 + eb.at->money, eb.money ^ key);
			// The items used in the battle, and an evolution after it (the Pokemon comes back as it
			// was, so the evolved species is not owned).  Seen stays: the other's Pokemon were.
			for (uint32_t i = 0; i < EmeraldBattle::kBagSize; i++) {
				core->busWrite8(core, eb.sb1 + eb.at->bag + i, eb.bag[i] ^ bagKeyByte(key, i));
			}
			for (uint32_t i = 0; i < EmeraldBattle::kOwnedSize; i++) {
				core->busWrite8(core, sb2 + EmeraldBattle::kOwnedInSb2 + i, eb.owned[i]);
			}
		}
		if (eb.at->frlg) {
			core->busWrite16(core, EmeraldBattle::kFrOpponent, 0);
			if (sb2 >= 0x02000000 && sb2 < 0x02040000) {
				for (uint32_t i = 0; i < 8; i++) {
					core->busWrite8(core, sb2 + EmeraldBattle::kFrEReaderName + i, eb.nameWas[i]);
				}
			}
		} else {
			const auto var = [&](uint16_t id) { return eb.sb1 + eb.at->varsInSb1 + (id - 0x4000) * 2; };
			if (eb.at->tvVars) {
				core->busWrite16(core, var(EmeraldBattle::kVarTvLow), eb.varLow);
				core->busWrite16(core, var(EmeraldBattle::kVarTvHigh), eb.varHigh);
			}
		}
		eb.theirs.clear();
		eb.phase = EmeraldBattle::Off;
		eb.outcome = outcome;
	}

	// As the game does for a Pokemon received: seen and owned in the Pokedex.  The "seen" flags
	// are kept three times and the game drops them all when they differ: they are written only
	// where the three copies are found equal, as a proof the places are the right ones.
	// ---- What this player's game tells the others (CoopTrade news): a Pokemon caught, one
	// evolved, an egg hatched, a badge won.  Seen every half second from the party, the Pokedex's
	// "owned" flags and the badges, against what they were.
	struct NewsWatch {
		bool ready = false;
		uint8_t owned[52] = {};
		int badges = -1;
		std::map<uint32_t, std::pair<uint16_t, bool>> party;   // personality: species, egg
		int tick = 0;
		// A species just owned, told once its Pokemon is seen (the game marks the Pokedex before
		// the caught Pokemon joins the party: the nickname screen comes in between), or after 10 s
		// (it went to the PC).
		std::vector<std::pair<uint16_t, int>> caught;   // national number, checks waited
	};
	NewsWatch nw;
	std::set<uint16_t> quiet;      // national numbers the mod put in the Pokedex itself (a trade)

	std::string speciesName(uint16_t internal) {
		if (!evoSearched) {
			findEvolutions();
		}
		std::string out;
		for (uint32_t k = 0; k < 10 && speciesNames && internal && internal <= 411; k++) {
			const uint8_t c = uint8_t(core->busRead8(core, speciesNames + uint32_t(internal) * 11 + k));
			if (c == 0xFF) {
				break;
			}
			if (const char l = gbaLetter(c)) {
				out += l;
			}
		}
		return out;
	}

	bool evolvesInto(uint16_t from, uint16_t to) {
		if (!evoSearched) {
			findEvolutions();
		}
		for (uint32_t k = 0; k < 5 && evoTable && from && from <= 411; k++) {
			if (rd16(core, evoTable + uint32_t(from) * 40 + k * 8 + 4) == to) {
				return true;
			}
		}
		return false;
	}

	void newsTick(CoopTrade::Session& session) {
		if (!core || !co.game || !mons.place || ++nw.tick < 30) {
			return;
		}
		nw.tick = 0;
		if (eb.phase != EmeraldBattle::Off) {
			return;                       // a duel: nothing of it is news, and all comes back after
		}
		const uint32_t sb2 = saveBlock(core, co.game->saveBlock2Ptr);
		mons.core = core;
		const int badges = mons.badges();
		Gen3Mon list[6];
		int count = 0;
		if (sb2 < 0x02000000 || sb2 >= 0x02040000 || badges < 0 || !mons.readParty(list, count)) {
			nw.ready = false;             // the title screen, a save being loaded: start again after
			nw.caught.clear();
			return;
		}
		if (!evoSearched) {
			findEvolutions();             // once, now (in the room, on the map) rather than at the first news
		}
		uint8_t owned[52];
		for (uint32_t i = 0; i < 52; i++) {
			owned[i] = uint8_t(rd8(core, sb2 + 0x28 + i));
		}
		std::map<uint32_t, std::pair<uint16_t, bool>> party;
		for (int i = 0; i < count; i++) {
			party[list[i].personality()] = { list[i].internalSpecies(), list[i].egg() };
		}
		if (nw.ready) {
			std::vector<uint16_t> fresh;  // national numbers newly owned
			for (uint16_t n = 1; n <= 386; n++) {
				const uint8_t bit = uint8_t(1u << ((n - 1) % 8));
				if ((owned[(n - 1) / 8] & bit) && !(nw.owned[(n - 1) / 8] & bit)) {
					fresh.push_back(n);
				}
			}
			if (fresh.size() <= 3) {      // more: another save, not something that happened
				for (int i = 0; i < count; i++) {
					const auto was = nw.party.find(list[i].personality());
					if (was == nw.party.end() || list[i].egg()) {
						continue;
					}
					const uint16_t now = list[i].internalSpecies(), national = nationalSpecies(now);
					if (was->second.second) {
						session.news(*this, CoopTrade::Session::Hatched, 0, speciesName(now));
					} else if (was->second.first != now && evolvesInto(was->second.first, now)) {
						// (a species that changed otherwise is a save state put back, not news)
						session.news(*this, CoopTrade::Session::Evolved, 0, speciesName(was->second.first), speciesName(now));
					} else {
						continue;
					}
					// Told: not a capture, whether the Pokedex marked it this check or one before.
					fresh.erase(std::remove(fresh.begin(), fresh.end(), national), fresh.end());
					nw.caught.erase(std::remove_if(nw.caught.begin(), nw.caught.end(),
					                               [national](const std::pair<uint16_t, int>& c) { return c.first == national; }),
					                nw.caught.end());
				}
				for (uint16_t n : fresh) {
					// Not a capture either: a Pokemon already in the party (an evolution or a
					// hatching told a check ago, the Pokedex marked after).
					bool had = quiet.count(n) != 0;
					for (int i = 0; i < count && !had; i++) {
						had = nationalSpecies(list[i].internalSpecies()) == n && nw.party.count(list[i].personality());
					}
					if (!had) {
						nw.caught.push_back({ n, 0 });
					}
				}
				for (auto c = nw.caught.begin(); c != nw.caught.end();) {
					const uint16_t n = c->first;
					uint16_t internal = 0;
					bool shiny = false, egg = false;
					for (int i = 0; i < count; i++) {
						if (nationalSpecies(list[i].internalSpecies()) != n) {
							continue;
						}
						egg = egg || list[i].egg();
						if (!list[i].egg() && !nw.party.count(list[i].personality())) {
							internal = list[i].internalSpecies();
							const uint32_t pid = list[i].personality(), ot = list[i].otId();
							shiny = ((ot & 0xFFFF) ^ (ot >> 16) ^ (pid & 0xFFFF) ^ (pid >> 16)) < 8;
						}
					}
					// (not while an egg of it is there: a hatching about to be told)
					if (!internal && (egg || ++c->second < 20)) {
						++c;
						continue;
					}
					for (uint16_t k = 1; k <= 411 && !internal; k++) {
						if (nationalSpecies(k) == n) {
							internal = k;   // to the PC
						}
					}
					session.news(*this, CoopTrade::Session::Caught, shiny ? 1 : 0, speciesName(internal));
					c = nw.caught.erase(c);
				}
				if (badges > nw.badges && nw.badges >= 0) {
					session.news(*this, CoopTrade::Session::Badge, uint8_t(badges), std::string());
				}
			}
		}
		quiet.clear();
		memcpy(nw.owned, owned, sizeof(owned));
		nw.party.swap(party);
		nw.badges = badges;
		nw.ready = true;
	}

	void registerInDex(uint16_t national) {
		if (!dex || !co.game || national < 1 || national > 386) {
			return;
		}
		const uint32_t sb1 = saveBlock(core, co.game->saveBlock1Ptr), sb2 = saveBlock(core, co.game->saveBlock2Ptr);
		if (sb1 < 0x02000000 || sb1 >= 0x02040000 || sb2 < 0x02000000 || sb2 >= 0x02040000) {
			return;
		}
		const uint32_t owned = sb2 + 0x28, seen = sb2 + 0x5C, seen1 = sb1 + dex->seen1, seen2 = sb1 + dex->seen2;
		for (uint32_t i = 0; i < 52; i++) {
			const uint32_t v = rd8(core, seen + i);
			if (rd8(core, seen1 + i) != v || rd8(core, seen2 + i) != v) {
				return;
			}
		}
		const uint32_t byte = uint32_t(national - 1) / 8;
		const uint8_t bit = uint8_t(1u << ((national - 1) % 8));
		quiet.insert(national);   // the mod's own doing: no news of it
		for (uint32_t a : { owned, seen, seen1, seen2 }) {
			core->busWrite8(core, a + byte, uint8_t(rd8(core, a + byte) | bit));
		}
	}
};

// The Game Boy games' party for the menu between players: each record travels whole, the
// species of the list, the record (44 bytes in generation 1, 48 in 2), its trainer's name and
// its nickname (11 bytes each).  Generation 1 and 2 records differ: they trade within their own.
struct GbTrade : CoopTrade::Game {
	mCore* core = nullptr;
	bool panelOpen = false;

	// COMBATTRE through the games' own link battle (pret's pokered, pokeyellow, pokegold,
	// pokecrystal).  Both games run the whole battle, the same: the same random numbers (the list
	// of the game clocking the cable, used by both) and each one's choice of the turn, a nybble the
	// other gets.  The mod is the cable for that nybble: the game waits for it in
	// wSerialExchangeNybbleReceiveData / wOtherPlayerLinkAction ($FF), and takes any byte with the
	// right high nybble ($60 / $80) put in hSerialReceiveData / hSerialReceive (Serial_ExchangeNybble,
	// LinkTransfer).  Addresses read in the French ROMs' own code (BattleRandom, the nybble
	// exchange): generation 1 is the English game 5 further from 0xCD6B on, generation 2 is the
	// English game's.
	struct LinkAt {
		const char* title;
		uint16_t linkState;    // wLinkState (generation 1) / wLinkMode (2)
		uint8_t linkValue;     // LINK_STATE_BATTLING 4 / LINK_COLOSSEUM 3
		uint16_t status;       // hSerialConnectionStatus
		uint16_t received;     // hSerialReceiveData / hSerialReceive
		uint16_t send, other;  // this player's nybble, the other's ($FF: waiting)
		uint8_t high;          // the nybble's high half on the cable
		uint16_t numbers, index;   // wLinkBattleRandomNumberList [10], its index
		uint16_t name;         // wLinkEnemyTrainerName / wOTPlayerName
	};
	static const LinkAt* linkAt(const GbGame* g) {
		static const LinkAt kAt[] = {
			{ "POKEMON RED", 0xD130, 4, 0xFFAA, 0xFFAD, 0xCC42, 0xCC3E, 0x60, 0xD14D, 0xCCDE, 0xD88C },
			{ "POKEMON BLUE", 0xD130, 4, 0xFFAA, 0xFFAD, 0xCC42, 0xCC3E, 0x60, 0xD14D, 0xCCDE, 0xD88C },
			{ "POKEMON YELAPSF", 0xD12F, 4, 0xFFAA, 0xFFAD, 0xCC42, 0xCC3E, 0x60, 0xD14C, 0xCCDE, 0xD88B },
			{ "POKEMON_GLDAAUF", 0xD042, 3, 0xFFCD, 0xFFD0, 0xCE56, 0xCE52, 0x80, 0xD0E3, 0xCBC3, 0xDD40 },
			{ "POKEMON_SLVAAXF", 0xD042, 3, 0xFFCD, 0xFFD0, 0xCE56, 0xCE52, 0x80, 0xD0E3, 0xCBC3, 0xDD40 },
			{ "PM_CRYSTAL", 0xC2DC, 3, 0xFFCB, 0xFFCE, 0xCF56, 0xCF52, 0x80, 0xD1FA, 0xC6E5, 0xD26B },
		};
		for (const LinkAt& l : kAt) {
			if (g && !strcmp(g->title, l.title)) {
				return &l;
			}
		}
		return nullptr;
	}
	const LinkAt* lk = nullptr;
	bool link = false, linked = false, helloSent = false, numbersReady = false, peerGone = false;
	int linkRole = 0;              // 0: the one who asked, the game clocking the cable
	uint8_t numbers[10] = {};
	std::deque<std::vector<uint8_t>> linkOut;
	int exchange = 0;              // the nybble exchanges of this battle so far
	uint8_t lastOther = 0;
	std::map<int, uint8_t> theirNybbles;
	static constexpr uint8_t kForfeit = 0x0F;   // LINKBATTLE_RUN / BATTLEACTION_FORFEIT

	uint8_t hram(uint16_t a) const {
		return core ? uint8_t(core->busRead8(core, a)) : 0;
	}
	void setHram(uint16_t a, uint8_t v) const {
		if (core) {
			core->busWrite8(core, a, v);
		}
	}
	void battleLinkRole(int id) override {
		if (phase != Off || !canBattle() || (helloSent && linkRole == id)) {
			return;
		}
		linkRole = id;
		lk = linkAt(co.gb);
		link = lk != nullptr;
		helloSent = true;
		if (link && id == 0) {
			// The list the clocking game makes (below SERIAL_PREAMBLE_BYTE), for both games.
			std::mt19937 rng(uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
			std::vector<uint8_t> m{ 2 };
			for (uint8_t& n : numbers) {
				n = uint8_t(rng() % 0xFD);
				m.push_back(n);
			}
			numbersReady = true;
			linkOut.push_back(std::move(m));
		}
	}
	bool battleLinkOut(std::vector<uint8_t>& out) override {
		if (linkOut.empty()) {
			return false;
		}
		out = std::move(linkOut.front());
		linkOut.pop_front();
		return true;
	}
	void battleLinkIn(const std::vector<uint8_t>& d) override {
		if (d.size() == 11 && d[0] == 2) {
			// (before this game knows its role: the other's answer may come first)
			memcpy(numbers, d.data() + 1, 10);
			numbersReady = true;
		} else if (d.size() == 4 && d[0] == 3) {
			theirNybbles[int(d[1] | (d[2] << 8))] = uint8_t(d[3] & 0x0F);
		}
	}
	void battlePeerGone() override {
		if (linked) {
			peerGone = true;   // it runs from now on: the game ends the battle, won
		}
	}
	// The battle has begun (the game has read its trainer): it is a link battle from now on.
	void linkBegin() {
		poke(lk->linkState, lk->linkValue);
		setHram(lk->status, linkRole == 0 ? 2 : 1);   // USING_INTERNAL_CLOCK / USING_EXTERNAL_CLOCK
		write(lk->numbers, std::vector<uint8_t>(numbers, numbers + 10));
		poke(lk->index, 0);
		write(lk->name, encode(foeName, 11));
		poke(lk->other, 0);
		exchange = 0;
		lastOther = 0;
		linked = true;
	}
	// Each frame of it: this player's nybble out at each exchange the game starts, the other's in
	// while the game waits for it.
	void linkTick() {
		const uint8_t other = peek(lk->other);
		if (other == 0xFF && lastOther != 0xFF) {
			exchange++;
			linkOut.push_back({ 3, uint8_t(exchange), uint8_t(exchange >> 8), uint8_t(peek(lk->send) & 0x0F) });
		}
		lastOther = other;
		if (other == 0xFF) {
			const auto it = theirNybbles.find(exchange);
			if (peerGone) {
				setHram(lk->received, uint8_t(lk->high | kForfeit));
			} else if (it != theirNybbles.end()) {
				setHram(lk->received, uint8_t(lk->high | it->second));
			}
		}
	}
	void linkEnd() {
		if (linked) {
			poke(lk->linkState, 0);
			setHram(lk->status, 0xFF);    // CONNECTION_NOT_ESTABLISHED
		}
		linked = false;
		link = false;
		helloSent = false;
		numbersReady = false;
		peerGone = false;
		theirNybbles.clear();
		linkOut.clear();
	}

	size_t recordSize() const {
		return co.gb ? size_t(1 + co.gb->monSize + 22) : 0;
	}
	bool boxShown() const {
		return gbBoxShown(core);
	}
	bool free() override {
		return core && co.gb && co.myField && !panelOpen && peek(co.gb->busy) == 0 && peek(co.gb->battle) == 0 && !boxShown();
	}
	int facing() override {
		if (!co.myField) {
			return -1;
		}
		static const int aheadX[5] = { 0, 0, 0, -16, 16 }, aheadY[5] = { 0, 16, -16, 0, 0 };
		const int dir = co.myDir >= 1 && co.myDir <= 4 ? co.myDir : 0;
		int same = -1;
		for (int s = 0; s < kSeats; ++s) {
			const Partner& p = co.partners[s];
			if (!p.known || !(p.wire.visible & 1) || p.wire.mapGroup != co.myGroup || p.wire.mapNum != co.myNum || !sameWorld(p.wire)) {
				continue;
			}
			const int dx = p.wire.x - co.myX, dy = p.wire.y - co.myY;
			if (dir && std::abs(dx - aheadX[dir]) < 9 && std::abs(dy - aheadY[dir]) < 9) {
				return s;
			}
			if (std::abs(dx) < 9 && std::abs(dy) < 9) {
				same = s;
			}
		}
		return same;
	}
	std::string peerName(int seat) override {
		if (seat < 0 || seat >= kSeats || !co.partners[seat].known) {
			return std::string();
		}
		const std::string name = nameOf(co.partners[seat]);
		return name.empty() ? std::string("JOUEUR") : name;
	}
	static std::string letters(const uint8_t* text, size_t most) {
		std::string out;
		for (size_t i = 0; i < most && text[i] != 0x50; ++i) {
			const uint8_t c = text[i];
			if (c >= 0x80 && c <= 0x99) {
				out += char('A' + (c - 0x80));
			} else if (c >= 0xA0 && c <= 0xB9) {
				out += char('A' + (c - 0xA0));
			} else if (c >= 0xF6) {
				out += char('0' + (c - 0xF6));
			} else if (c == 0x7F) {
				out += ' ';
			}
		}
		return out;
	}
	int count() const {
		const int n = rd8(core, co.gb->partyCount);
		return n >= 1 && n <= 6 ? n : 0;
	}
	bool record(int i, std::vector<uint8_t>& out) const {
		const GbGame& g = *co.gb;
		out.clear();
		out.push_back(rd8(core, g.partyCount + 1 + i));
		for (int b = 0; b < g.monSize; ++b) {
			out.push_back(rd8(core, g.partyMons + i * g.monSize + b));
		}
		for (int b = 0; b < 11; ++b) {
			out.push_back(rd8(core, g.partyOT + i * 11 + b));
		}
		for (int b = 0; b < 11; ++b) {
			out.push_back(rd8(core, g.partyNicks + i * 11 + b));
		}
		return true;
	}
	bool party(std::vector<CoopTrade::Mon>& out) override {
		out.clear();
		if (!core || !co.gb) {
			return false;
		}
		const GbGame& g = *co.gb;
		const int n = count();
		if (!n || rd8(core, g.partyCount + 1 + n) != 0xFF) {
			return false;
		}
		for (int i = 0; i < n; ++i) {
			CoopTrade::Mon t;
			record(i, t.data);
			if (!valid(t.data)) {
				return false;
			}
			t.name = letters(t.data.data() + 1 + g.monSize + 11, 11);
			t.level = t.data[1 + g.levelAt];
			t.egg = g.gen == 2 && t.data[0] == 0xFD;
			const int hp = (t.data[1 + g.hpAt] << 8) | t.data[1 + g.hpAt + 1];
			t.fit = !t.egg && hp > 0;
			out.push_back(std::move(t));
		}
		return true;
	}
	bool valid(const std::vector<uint8_t>& data) override {
		if (!co.gb || data.size() != recordSize()) {
			return false;
		}
		const GbGame& g = *co.gb;
		const uint8_t level = data[1 + g.levelAt];
		const bool egg = g.gen == 2 && data[0] == 0xFD;
		// The list's species is the record's own (an egg's list entry is 0xFD).
		return data[0] != 0 && data[0] != 0xFF && (egg || data[0] == data[1]) && level >= 1 && level <= 100;
	}
	bool give(int slot, const std::vector<uint8_t>& data) override {
		if (!core || !co.gb || !valid(data) || slot < 0 || slot >= count()) {
			return false;
		}
		const GbGame& g = *co.gb;
		core->busWrite8(core, g.partyCount + 1 + slot, data[0]);
		for (int b = 0; b < g.monSize; ++b) {
			core->busWrite8(core, g.partyMons + slot * g.monSize + b, data[1 + b]);
		}
		for (int b = 0; b < 11; ++b) {
			core->busWrite8(core, g.partyOT + slot * 11 + b, data[1 + g.monSize + b]);
			core->busWrite8(core, g.partyNicks + slot * 11 + b, data[1 + g.monSize + 11 + b]);
		}
		std::vector<uint8_t> back;
		record(slot, back);
		return back == data;
	}
	uint32_t family() const override {
		return co.gb && co.gb->gen == 1 ? 0x47420001u : 0x47420002u;
	}
	// The battle on the spot (measured in the lab on 2026-11-12, French versions).
	// Generation 1: wTrainerNo 1 and wCurOpponent 200 + class (GAMIN): OverworldLoop starts it,
	// no script.  At the first frame of wIsInBattle 2 the game has read its trainer: the other
	// player's party goes over it, and wCurMap becomes OAKS_LAB (0x28), the one map where the code
	// after a battle skips the whiteout; it is put back at the first frame of wIsInBattle 0 (the
	// game reads it again 10 frames later).
	// Generation 2: a script in WRAM run through the map reentry queue (winlosstext, loadtrainer
	// RIVAL1 1, startbattle, reloadend: no reloadmapafterbattle, no whiteout); RIVAL1 shows
	// wRivalName, the other player's name for the battle.
	// Both: wEnemyMonBaseExp 0 every frame (no experience), and the party, the Pokedex, the bag and
	// the money as they were before it, once it is over.  WRAM is read flat (Crystal switches its
	// WRAM bank during a battle: a bus read there may read bank 5 or 6).
	struct BattleAt {
		const char* title;
		uint16_t opponent, trainerNo, trainerName, flags4;    // generation 1
		uint16_t baseExp, result, count, mons, ot, nicks;
		uint16_t snapFrom, snapTo, extraFrom, extraTo;      // the party ... the money; Pikachu's mood
		uint16_t queue, scriptFlags, rival, script, money, items;   // generation 2
		uint8_t opWinLoss, opLoadTrainer, opStartBattle, opReloadEnd;
	};
	static const BattleAt* battleAt(const GbGame* g) {
		static const BattleAt kAt[] = {
			{ "POKEMON RED", 0xD05E, 0xD062, 0xD04F, 0xD733, 0xD00D, 0xCF10, 0xD8A1, 0xD8A9, 0xD9B1, 0xD9F3, 0xD168, 0xD35C, 0, 0 },
			{ "POKEMON BLUE", 0xD05E, 0xD062, 0xD04F, 0xD733, 0xD00D, 0xCF10, 0xD8A1, 0xD8A9, 0xD9B1, 0xD9F3, 0xD168, 0xD35C, 0, 0 },
			{ "POKEMON YELAPSF", 0xD05D, 0xD061, 0xD04E, 0xD732, 0xD00C, 0xCF10, 0xD8A0, 0xD8A8, 0xD9B0, 0xD9F2, 0xD167, 0xD35B, 0xD474, 0xD476 },
			{ "POKEMON_GLDAAUF", 0, 0, 0, 0, 0xD115, 0xCFE9, 0xDD55, 0xDD5D, 0xDE7D, 0xDEBF, 0xDA22, 0xDC34, 0, 0,
			  0xD183, 0xD180, 0xD1B9, 0xCA84, 0xD573, 0xD5B7, 0x63, 0x5D, 0x5E, 0x91 },
			{ "POKEMON_SLVAAXF", 0, 0, 0, 0, 0xD115, 0xCFE9, 0xDD55, 0xDD5D, 0xDE7D, 0xDEBF, 0xDA22, 0xDC34, 0, 0,
			  0xD183, 0xD180, 0xD1B9, 0xCA84, 0xD573, 0xD5B7, 0x63, 0x5D, 0x5E, 0x91 },
			{ "PM_CRYSTAL", 0, 0, 0, 0, 0xD22C, 0xD0EE, 0xD280, 0xD288, 0xD3A8, 0xD3EA, 0xDCD7, 0xDEE9, 0, 0,
			  0xD45C, 0xD459, 0xD493, 0xCB84, 0xD84E, 0xD892, 0x64, 0x5E, 0x5F, 0x92 },
		};
		for (const BattleAt& b : kAt) {
			if (g && !strcmp(g->title, b.title)) {
				return &b;
			}
		}
		return nullptr;
	}
	static constexpr uint16_t kItemsSize = 0x60;
	enum Phase { Off, Starting, In };
	Phase phase = Off;
	const BattleAt* at = nullptr;
	int frames = 0, outcome = -1;
	bool seen = false;
	uint8_t mapBefore = 0;
	std::vector<uint8_t> snap, extra, money, items, rival;
	uint8_t scriptFlags = 0;
	std::vector<CoopTrade::Mon> foes;
	std::string foeName;

	uint8_t* wram() const {
		size_t size = 0;
		uint8_t* w = core ? static_cast<uint8_t*>(core->getMemoryBlock(core, 0xC /* GB_REGION_WORKING_RAM_BANK0 */, &size)) : nullptr;
		return w && size >= 0x2000 ? w : nullptr;
	}
	// 0xC000-0xDFFF, bank 1 for 0xD000 up, whatever bank the game has switched in.
	uint8_t peek(uint16_t a) const {
		uint8_t* w = wram();
		return w && a >= 0xC000 && a < 0xE000 ? w[a - 0xC000] : 0;
	}
	void poke(uint16_t a, uint8_t v) const {
		uint8_t* w = wram();
		if (w && a >= 0xC000 && a < 0xE000) {
			w[a - 0xC000] = v;
		}
	}
	std::vector<uint8_t> read(uint16_t a, size_t n) const {
		std::vector<uint8_t> out(n);
		for (size_t i = 0; i < n; ++i) {
			out[i] = peek(uint16_t(a + i));
		}
		return out;
	}
	void write(uint16_t a, const std::vector<uint8_t>& b) const {
		for (size_t i = 0; i < b.size(); ++i) {
			poke(uint16_t(a + i), b[i]);
		}
	}
	// A name in the game's letters: capitals, digits and spaces, 0x50 at its end.
	static std::vector<uint8_t> encode(const std::string& name, size_t size) {
		std::vector<uint8_t> out;
		for (char c : name) {
			if (out.size() + 1 >= size || out.size() >= 10) {
				break;
			}
			if (c >= 'A' && c <= 'Z') {
				out.push_back(uint8_t(0x80 + (c - 'A')));
			} else if (c >= 'a' && c <= 'z') {
				out.push_back(uint8_t(0x80 + (c - 'a')));
			} else if (c >= '0' && c <= '9') {
				out.push_back(uint8_t(0xF6 + (c - '0')));
			} else if (c == ' ' && !out.empty()) {
				out.push_back(0x7F);
			}
		}
		if (out.empty()) {
			for (char c : std::string("AMI")) {
				out.push_back(uint8_t(0x80 + (c - 'A')));
			}
		}
		out.push_back(0x50);
		out.resize(size, 0x50);
		return out;
	}
	bool canBattle() override {
		at = co.gb ? battleAt(co.gb) : nullptr;
		if (!at || !free() || phase != Off) {
			return false;
		}
		if (co.gb->gen == 1) {
			return !(peek(at->flags4) & 0x10) && peek(at->opponent) == 0;   // BIT_NO_BATTLES
		}
		return peek(at->queue) == 0;
	}
	bool startBattle(const std::vector<CoopTrade::Mon>& theirs, const std::string& name) override {
		if (!canBattle() || (link && !numbersReady)) {
			return false;    // the other game's random numbers first (asked again each frame)
		}
		const GbGame& g = *co.gb;
		foes.clear();
		for (const CoopTrade::Mon& m : theirs) {
			if (m.egg || !valid(m.data) || foes.size() >= 6) {
				continue;
			}
			foes.push_back(m);
		}
		if (foes.empty()) {
			return false;
		}
		foeName = name;
		snap = read(at->snapFrom, size_t(at->snapTo - at->snapFrom));
		extra = at->extraTo ? read(at->extraFrom, size_t(at->extraTo - at->extraFrom)) : std::vector<uint8_t>();
		mapBefore = peek(g.mapNum);
		if (g.gen == 1) {
			poke(at->count, 0);
			poke(uint16_t(at->count + 1), 0xFF);
			poke(at->trainerNo, 1);
			poke(at->opponent, 200 + 1);   // GAMIN
		} else {
			money = read(at->money, 3);
			items = read(at->items, kItemsSize);
			rival = read(at->rival, 11);
			scriptFlags = peek(at->scriptFlags);
			writeScript();
			write(at->rival, encode(name, 11));
			write(at->queue, { 1, 0, uint8_t(at->script & 0xFF), uint8_t(at->script >> 8) });
		}
		phase = Starting;
		frames = 0;
		seen = false;
		outcome = -1;
		return true;
	}
	std::vector<uint8_t> script() const {
		const uint16_t text = uint16_t(at->script + 16);
		std::vector<uint8_t> s = { at->opWinLoss, uint8_t(text & 0xFF), uint8_t(text >> 8), uint8_t(text & 0xFF), uint8_t(text >> 8),
			at->opLoadTrainer, 9 /* RIVAL1 */, 1, at->opStartBattle, at->opReloadEnd, 0xF3 /* MAPSETUP_RELOADMAP */ };
		s.resize(16, 0);
		s.push_back(0x00);   // text_start
		for (char c : std::string("BIEN JOUE")) {
			s.push_back(c == ' ' ? 0x7F : uint8_t(0x80 + (c - 'A')));
		}
		s.push_back(0x57);   // text_end
		return s;
	}
	void writeScript() const {
		write(at->script, script());
	}
	int battleOutcome() override {
		if (phase != Off) {
			return -1;
		}
		const int o = outcome < 0 ? 0 : outcome;
		outcome = -1;
		return o;
	}
	// The enemy party: each record healed (a party with no one standing would never start).
	void putFoes() {
		const GbGame& g = *co.gb;
		const int n = int(foes.size());
		poke(at->count, uint8_t(n));
		for (int i = 0; i < n; ++i) {
			std::vector<uint8_t> rec(foes[i].data.begin() + 1, foes[i].data.begin() + 1 + g.monSize);
			const int maxHp = g.gen == 1 ? 0x22 : 0x24, status = g.gen == 1 ? 0x04 : 0x20;
			rec[g.hpAt] = rec[maxHp];
			rec[g.hpAt + 1] = rec[maxHp + 1];
			rec[status] = 0;
			if (!rec[g.hpAt] && !rec[g.hpAt + 1]) {
				rec[g.hpAt + 1] = 1;
			}
			poke(uint16_t(at->count + 1 + i), foes[i].data[0]);
			write(uint16_t(at->mons + i * g.monSize), rec);
			write(uint16_t(at->ot + i * 11), std::vector<uint8_t>(foes[i].data.begin() + 1 + g.monSize, foes[i].data.begin() + 1 + g.monSize + 11));
			write(uint16_t(at->nicks + i * 11), std::vector<uint8_t>(foes[i].data.begin() + 1 + g.monSize + 11, foes[i].data.begin() + 1 + g.monSize + 22));
		}
		poke(uint16_t(at->count + 1 + n), 0xFF);
		if (g.gen == 1) {
			write(at->trainerName, encode(foeName, 13));
			poke(g.mapNum, 0x28);   // OAKS_LAB: no whiteout after it
		} else {
			// Its `reloadend` is read after the battle: the script must still be there.
			const std::vector<uint8_t> sc = script();
			if (read(at->script, sc.size()) != sc) {
				writeScript();
			}
		}
	}
	void restore() {
		const GbGame& g = *co.gb;
		write(at->snapFrom, snap);
		if (!extra.empty()) {
			write(at->extraFrom, extra);
		}
		if (g.gen == 1) {
			poke(g.mapNum, mapBefore);
		} else {
			write(at->money, money);
			write(at->items, items);
			write(at->rival, rival);
			poke(at->scriptFlags, scriptFlags);
		}
	}
	// Each frame (from tradeKeys).
	void battleTick() {
		if (!core || !co.gb || !at || phase == Off) {
			return;
		}
		const GbGame& g = *co.gb;
		frames++;
		const uint8_t mode = peek(g.battle);
		if (phase == Starting) {
			if (mode == 2) {
				putFoes();
				if (link) {
					linkBegin();
				}
				phase = In;
				seen = true;
			} else if (frames > 300) {   // the trainer is read some 150 to 180 frames after it
				// The game did not take it (a menu, a script, no battles here): nothing stays.
				if (g.gen == 1) {
					poke(at->opponent, 0);
				} else {
					write(at->queue, { 0, 0, 0, 0 });
					write(at->rival, rival);
				}
				phase = Off;
				outcome = 0;
				linkEnd();
			}
			return;
		}
		if (mode != 0) {
			poke(at->baseExp, 0);   // no experience
			if (linked) {
				linkTick();
			}
			return;
		}
		linkEnd();
		const uint8_t r = uint8_t(peek(at->result) & (g.gen == 2 ? 0x0F : 0xFF));
		outcome = r == 0 ? 1 : r == 1 ? 2 : 3;
		restore();
		phase = Off;
	}
	bool fighting() const {
		return phase != Off;
	}
};
GbTrade gbt;

// REJOINDRE on the Game Boy games (measured in the lab on 2026-11-12, French versions), from the
// L+R panel as on the GBA.  Only to a map this player has been to (lieux.txt), or a town the game
// says is visited; never into the Safari Zone, an elevator, a link room, the League.
// Generation 1: the warp from the current map's script (wStatusFlags3 bit 3, WarpFound2 loads the
// map, its tileset, its music): hWarpDestinationMap, wDestinationWarpID 0xFF (else the map's own
// warp moves the player), the coordinates, the view pointer into wOverworldMap (its width from the
// map), the block coordinates, then the flag.  hWarpDestinationMap is HRAM others use too: written
// again each frame while the flag is up.  The way out of a building (wLastMap) is the friend's,
// written once there.  Not onto the water (the hero would land on foot on it).
// Generation 2: a script in WRAM through the map reentry queue: five loadmem (the map group and
// number, y, x, wDefaultSpawnpoint -1) then reloadend MAPSETUP_WARP; nothing of it is read after
// the warp (a `warp` command is, from a buffer the new map overwrites).
// Then a step aside, the game's own (its collisions): right, left, down, up, the first that moves.
namespace gbjoin {
static const uint8_t kGb1WidthRB[256] = {
	10,20,20,20,10,20,25,20,10,10,20,0,10,10,35,45,10,10,10,30,30,10,30,10,30,10,30,20,10,25,10,50,
	10,20,10,10,30,4,4,4,5,7,4,4,4,10,4,5,4,5,5,17,10,7,5,4,4,4,7,20,14,20,4,4,
	7,5,4,4,7,4,4,4,4,4,4,4,3,4,4,3,4,7,20,20,4,4,4,5,4,7,4,4,5,4,14,20,
	20,10,15,10,7,3,12,12,12,0,0,0,10,0,0,0,0,13,0,0,0,0,5,4,4,25,10,10,10,10,10,2,
	4,4,4,4,4,7,5,10,10,5,5,4,7,7,10,10,10,10,10,10,10,4,4,4,4,4,7,5,4,5,7,15,
	15,15,15,4,4,15,10,9,4,4,4,7,4,4,8,4,4,5,10,4,4,15,7,4,4,4,4,4,4,4,4,4,
	15,5,15,4,4,20,15,15,15,15,15,3,0,0,0,15,15,15,15,13,13,13,15,15,15,15,20,15,15,4,4,4,
	4,4,15,15,15,4,4,0,20,13,8,9,2,0,0,5,5,0,0,0,0,5,5,5,0,0,0,0,0,0,0,0,
};
static const uint8_t kGb1WidthY[256] = {
	10,20,20,20,10,20,25,20,10,10,20,0,10,10,35,45,10,10,10,30,30,10,30,10,30,10,30,20,10,25,10,50,
	10,20,10,10,30,4,4,4,5,7,4,4,4,10,4,5,4,5,5,17,10,7,5,4,4,4,7,20,14,20,4,4,
	7,5,4,4,7,4,4,4,4,4,4,4,3,4,4,3,4,7,20,20,4,4,4,5,4,7,4,4,5,4,14,20,
	20,10,15,10,7,3,12,12,12,0,0,0,10,0,0,0,0,13,0,0,0,0,5,4,4,25,10,10,10,10,10,2,
	4,4,4,4,4,7,5,10,10,5,5,4,7,7,10,10,10,10,10,10,10,4,4,4,4,4,7,5,4,5,7,15,
	15,15,15,4,4,15,10,9,4,4,4,7,4,4,8,4,4,5,10,4,4,15,7,4,4,4,4,4,4,4,4,4,
	15,5,15,4,4,20,15,15,15,15,15,3,0,0,0,15,15,15,15,13,13,13,15,15,15,15,20,15,15,4,4,4,
	4,4,15,15,15,4,4,0,20,13,8,9,2,0,0,5,5,0,0,0,0,5,5,5,7,0,0,0,0,0,0,0,
};
const uint8_t kRefused1[] = { 0x0B, 0x69, 0x6A, 0x6B, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x78, 0x7F, 0x9C, 0xCB, 0xCC, 0xCD, 0xCE, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE0, 0xE1, 0xE7, 0xEC, 0xED, 0xEE, 0xEF, 0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7 };
struct MapId { uint8_t group, num; };
// SpawnPoints (pokegold / pokecrystal data/maps/spawn_points.asm): bit n of wVisitedSpawns.
const MapId kSpawns[] = { { 24, 7 }, { 23, 9 }, { 13, 2 }, { 23, 3 }, { 14, 2 }, { 7, 17 }, { 7, 14 }, { 12, 3 }, { 18, 4 }, { 25, 2 }, { 21, 4 }, { 17, 5 }, { 6, 8 }, { 16, 1 }, { 24, 4 }, { 26, 3 }, { 10, 5 }, { 10, 1 }, { 8, 7 }, { 22, 3 }, { 11, 2 }, { 1, 14 }, { 4, 9 }, { 2, 7 }, { 9, 6 }, { 5, 10 }, { 19, 2 }, { 15, 5 } };
const MapId kRefusedGs[] = { { 1, 4 } , { 3, 16 } , { 3, 80 } , { 3, 81 } , { 6, 2 } , { 7, 5 } , { 7, 9 } , { 11, 18 } , { 12, 6 } , { 14, 7 } , { 15, 3 } , { 16, 3 } , { 16, 4 } , { 16, 5 } , { 16, 6 } , { 16, 7 } , { 16, 8 } , { 17, 11 } , { 18, 6 } , { 20, 1 } , { 20, 2 } , { 20, 3 } , { 20, 4 } , { 21, 11 } , { 21, 18 } , { 23, 10 } , { 25, 7 }  };
const MapId kRefusedC[] = { { 1, 4 } , { 3, 16 } , { 3, 89 } , { 3, 90 } , { 6, 2 } , { 7, 5 } , { 7, 9 } , { 11, 17 } , { 12, 6 } , { 14, 7 } , { 15, 3 } , { 16, 3 } , { 16, 4 } , { 16, 5 } , { 16, 6 } , { 16, 7 } , { 16, 8 } , { 17, 11 } , { 18, 6 } , { 20, 1 } , { 20, 2 } , { 20, 3 } , { 20, 4 } , { 20, 5 } , { 20, 6 } , { 21, 11 } , { 21, 18 } , { 22, 13 } , { 23, 10 } , { 25, 7 }  };
struct JoinAt {
	const char* title;
	// generation 1
	uint16_t destWarp, viewPointer, yBlock, xBlock, lastMap, flags3, flags5, surf, towns, font, walk;
	const uint8_t* widths;
	// generation 2
	uint16_t queue, spawnpoint, script, visitedSpawns, playerState;
	uint8_t reloadEnd;
};
const JoinAt kJoinAt[] = {
	{ "POKEMON RED", 0xD434, 0xD364, 0xD368, 0xD369, 0xD36A, 0xD732, 0xD735, 0xD705, 0xD710, 0xCFC9, 0xCFCA, kGb1WidthRB, 0, 0, 0, 0, 0, 0 },
	{ "POKEMON BLUE", 0xD434, 0xD364, 0xD368, 0xD369, 0xD36A, 0xD732, 0xD735, 0xD705, 0xD710, 0xCFC9, 0xCFCA, kGb1WidthRB, 0, 0, 0, 0, 0, 0 },
	{ "POKEMON YELAPSF", 0xD433, 0xD363, 0xD367, 0xD368, 0xD369, 0xD731, 0xD734, 0xD704, 0xD70F, 0xCFC8, 0xCFC9, kGb1WidthY, 0, 0, 0, 0, 0, 0 },
	{ "POKEMON_GLDAAUF", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, nullptr, 0xD183, 0xCEEC, 0xCB00, 0xD9EE, 0xD682, 0x91 },
	{ "POKEMON_SLVAAXF", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, nullptr, 0xD183, 0xCEEC, 0xCB00, 0xD9EE, 0xD682, 0x91 },
	{ "PM_CRYSTAL", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, nullptr, 0xD45C, 0xD001, 0xCC00, 0xDCA5, 0xD95D, 0x92 },
};
const JoinAt* joinAt(const GbGame* g) {
	for (const JoinAt& j : kJoinAt) {
		if (g && !strcmp(g->title, j.title)) {
			return &j;
		}
	}
	return nullptr;
}
} // namespace gbjoin

struct GbLook : CoopLook::Game {
	mCore* core = nullptr;
	bool configured = false;
	GbaLook places;                // its list of the maps this player has been to (lieux.txt)
	std::vector<int> seats;
	enum Phase { Idle, Warping, Aside };
	Phase phase = Idle;
	int frames = 0, sinceJump = 1000, aside = 0, asideFrames = 0;
	bool rose = false;
	uint8_t toGroup = 0, toNum = 0, toY = 0, toX = 0, lastMap = 0, fromY = 0, fromX = 0;

	const gbjoin::JoinAt* at() const { return gbjoin::joinAt(co.gb); }
	uint8_t peek(uint16_t a) const { return gbt.peek(a); }
	void poke(uint16_t a, uint8_t v) const { gbt.poke(a, v); }

	int sex() override { return -1; }
	bool setSex(int, std::string& why) override {
		why = "PAS DANS CE JEU";
		return false;
	}
	bool hasColours() const override { return false; }
	bool hasLook() const override { return false; }
	int travelers() override {
		seats.clear();
		if (!core || !co.gb || !co.online || !at()) {
			return 0;
		}
		for (int s = 0; s < kSeats; ++s) {
			if (co.partners[s].known && co.partners[s].wire.magic[0] == 'G' && sameWorld(co.partners[s].wire)) {
				seats.push_back(s);
			}
		}
		return int(seats.size());
	}
	std::string travelerName(int i) override {
		if (i < 0 || i >= int(seats.size())) {
			return std::string();
		}
		const std::string name = CoopTrade::caps(nameOf(co.partners[seats[size_t(i)]]), 8);
		return name.empty() ? std::string("JOUEUR") : name;
	}
	// The player walks the map, nothing open, not between two maps.
	bool free() const {
		const GbGame& g = *co.gb;
		const gbjoin::JoinAt* j = at();
		if (!j || phase != Idle || sinceJump < 75 || !co.myField || gbt.fighting() || peek(g.battle) != 0) {
			return false;
		}
		if (g.gen == 1) {
			return peek(g.busy) == 0 && peek(j->font) == 0 && peek(j->walk) == 0 && !(peek(j->flags5) & 0x20) && !(peek(j->flags3) & 0x08);
		}
		return peek(j->queue) == 0;
	}
	bool visited(uint8_t group, uint8_t num) {
		places.loadVisited();
		if (std::binary_search(places.visited.begin(), places.visited.end(), uint16_t(group << 8 | num))) {
			return true;
		}
		const gbjoin::JoinAt* j = at();
		if (co.gb->gen == 1) {
			const unsigned towns = peek(j->towns) | (peek(uint16_t(j->towns + 1)) << 8);
			return num <= 10 && ((towns >> num) & 1);
		}
		for (size_t i = 0; i < sizeof(gbjoin::kSpawns) / sizeof(gbjoin::kSpawns[0]); ++i) {
			if (gbjoin::kSpawns[i].group == group && gbjoin::kSpawns[i].num == num && ((peek(uint16_t(j->visitedSpawns + i / 8)) >> (i % 8)) & 1)) {
				return true;
			}
		}
		return false;
	}
	bool refused(uint8_t group, uint8_t num) const {
		if (co.gb->gen == 1) {
			return std::find(std::begin(gbjoin::kRefused1), std::end(gbjoin::kRefused1), num) != std::end(gbjoin::kRefused1);
		}
		const bool crystal = !strcmp(co.gb->title, "PM_CRYSTAL");
		const gbjoin::MapId* list = crystal ? gbjoin::kRefusedC : gbjoin::kRefusedGs;
		const size_t n = crystal ? sizeof(gbjoin::kRefusedC) / sizeof(gbjoin::kRefusedC[0]) : sizeof(gbjoin::kRefusedGs) / sizeof(gbjoin::kRefusedGs[0]);
		for (size_t i = 0; i < n; ++i) {
			if (list[i].group == group && list[i].num == num) {
				return true;
			}
		}
		return false;
	}
	bool travel(int i, std::string& why) override {
		if (i < 0 || i >= int(seats.size()) || !co.partners[seats[size_t(i)]].known) {
			why = "PLUS PERSONNE ICI";
			return false;
		}
		const Wire& w = co.partners[seats[size_t(i)]].wire;
		const std::string name = travelerName(i);
		const gbjoin::JoinAt* j = at();
		if (!j) {
			why = "PAS DANS CE JEU";
			return false;
		}
		if (!free()) {
			why = "PAS ICI : RETOURNE SUR LA CARTE";
			return false;
		}
		if (w.mapGroup == co.myGroup && w.mapNum == co.myNum && std::abs(w.x - co.myX) <= 32 && std::abs(w.y - co.myY) <= 32) {
			why = "TU ES D" "\x02" "J" "\x02" " PR" "\x02" "S DE " + name;
			return false;
		}
		if (co.gb->gen == 1 && !(w.visible & 8)) {
			why = name + " EST SUR L'EAU";
			return false;
		}
		if (refused(w.mapGroup, w.mapNum)) {
			why = "PAS DANS CE LIEU";
			return false;
		}
		if (!visited(w.mapGroup, w.mapNum)) {
			why = "TU N'ES PAS ENCORE ALL" "\x02" " L" "\x01";
			return false;
		}
		const int x = (w.x + 8) / 16, y = (w.y + 8) / 16;
		if (x < 0 || y < 0 || x > 255 || y > 255) {
			why = "PAS MAINTENANT";
			return false;
		}
		toGroup = w.mapGroup;
		toNum = w.mapNum;
		toX = uint8_t(x);
		toY = uint8_t(y);
		lastMap = w.place;
		if (co.gb->gen == 1) {
			const int width = j->widths[toNum];
			if (!width) {
				why = "PAS DANS CE LIEU";
				return false;
			}
			const unsigned view = 0xC6E8 + 7 + width + (width + 6) * (toY >> 1) + (toX >> 1);
			core->busWrite8(core, 0xFF8B, toNum);     // hWarpDestinationMap
			poke(j->destWarp, 0xFF);
			poke(co.gb->yCoord, toY);
			poke(co.gb->xCoord, toX);
			poke(j->viewPointer, uint8_t(view & 0xFF));
			poke(uint16_t(j->viewPointer + 1), uint8_t(view >> 8));
			poke(j->yBlock, toY & 1);
			poke(j->xBlock, toX & 1);
			poke(j->flags3, uint8_t(peek(j->flags3) | 0x08));
		} else {
			std::vector<uint8_t> sc;
			const uint16_t mapAt = co.gb->mapGroup;
			const std::pair<uint16_t, uint8_t> loads[5] = { { mapAt, toGroup }, { uint16_t(mapAt + 1), toNum }, { uint16_t(mapAt + 2), toY },
				{ uint16_t(mapAt + 3), toX }, { j->spawnpoint, 0xFF } };
			for (const auto& l : loads) {
				sc.insert(sc.end(), { 0x1B, uint8_t(l.first & 0xFF), uint8_t(l.first >> 8), l.second });   // loadmem
			}
			sc.insert(sc.end(), { j->reloadEnd, 0xF1 });   // reloadend MAPSETUP_WARP
			for (size_t k = 0; k < sc.size(); ++k) {
				poke(uint16_t(j->script + k), sc[k]);
			}
			poke(j->queue, 1);
			poke(uint16_t(j->queue + 1), 0);
			poke(uint16_t(j->queue + 2), uint8_t(j->script & 0xFF));
			poke(uint16_t(j->queue + 3), uint8_t(j->script >> 8));
		}
		phase = Warping;
		frames = 0;
		rose = false;
		return true;
	}
	// Each frame, the keys the game gets: the walk aside once there.
	uint32_t tick(uint32_t keys) {
		const gbjoin::JoinAt* j = at();
		if (!core || !co.gb || !j) {
			return keys;
		}
		sinceJump = std::min(sinceJump + 1, 1000);
		const GbGame& g = *co.gb;
		if (phase == Idle) {
			if (co.myField && peek(g.battle) == 0) {
				places.noteMap(co.myGroup, co.myNum);
			}
			return keys;
		}
		frames++;
		if (phase == Warping) {
			sinceJump = 0;
			const bool there = (g.gen == 1 || peek(g.mapGroup) == toGroup) && peek(g.mapNum) == toNum;
			bool done = false;
			if (g.gen == 1) {
				if (peek(j->flags3) & 0x08) {
					core->busWrite8(core, 0xFF8B, toNum);
				}
				if (peek(j->flags5) & 0x20) {
					rose = true;
				}
				done = frames >= 75 && rose && there && !(peek(j->flags5) & 0x20) && !(peek(j->flags3) & 0x08) && peek(j->font) == 0;
				if (done) {
					poke(j->lastMap, lastMap);   // the way out of a building, the friend's
				}
			} else {
				done = frames >= 20 && there && peek(j->queue) == 0;
			}
			if (done) {
				phase = Aside;
				aside = 0;
				asideFrames = 0;
				fromY = peek(g.yCoord);
				fromX = peek(g.xCoord);
			} else if (frames > 600) {
				phase = Idle;   // the game did not take it: it stays where it is
			}
			return keys;
		}
		// Aside: right, left, down, up, each held up to 30 frames then 24 to settle.
		static const uint32_t kDirs[4] = { CoopRoulette::KeyRight, CoopRoulette::KeyLeft, CoopRoulette::KeyDown, CoopRoulette::KeyUp };
		const bool moved = peek(g.yCoord) != fromY || peek(g.xCoord) != fromX;
		if (moved || aside >= 4) {
			steer = 0;
			if (++asideFrames > 24 || aside >= 4) {
				phase = Idle;
				sinceJump = 0;
			}
		} else if (++asideFrames <= 30) {
			steer = kDirs[aside];
		} else {
			steer = 0;
			if (asideFrames > 54) {
				aside++;
				asideFrames = 0;
			}
		}
		return steered(keys);
	}
	// The arrows the game gets while the hero steps aside (the player's own wait): applied where
	// the keys are given to the game each frame (gameKeys), and in tick.
	uint32_t steer = 0;
	uint32_t steered(uint32_t keys) const {
		return phase == Aside ? (keys & ~0xF0u) | steer : keys;
	}
};
GbLook gbl;

struct TradeMod {
	bool checked = false;
	CoopTrade::Session session;   // under rm.lock: the interface thread asks whether it is open
	GbaTrade game;
	// A in front of another player is not held back: the game gets it first (a person, a sign
	// on that square answers), and the menu opens only if nothing did (CoopTrade::Session::step).
};
TradeMod tr;

bool tradeMenuOpen() {
	return tr.session.isOpen();
}

bool duelOn() {
	return tr.game.eb.phase != EmeraldBattle::Off || gbt.fighting();
}

// The Game Boy games' roulette, blackjack, money, Soul Link and level cap.
#include "CoopGbMods.h"

// Under rm.lock (the L+R panel is filtered there).
void sendEmote(int id) {
	tr.session.emote(tr.game, uint8_t(id));
}

int mySeatForEmote() {
	std::lock_guard<std::mutex> g(co.lock);
	return co.linkUp ? co.seat : -1;
}

void tradeCheck(mCore* core) {
	tr.game.core = core;
	gbt.core = core;
	if (tr.checked || core->platform(core) != mPLATFORM_GBA) {
		return;
	}
	tr.checked = true;
	char code[4] = {};
	for (int i = 0; i < 3; i++) {
		code[i] = char(core->busRead8(core, 0x080000AC + i));
	}
	for (const PartyPlace& p : kParty) {
		if (!strncmp(code, p.code, 3)) {
			tr.game.mons.place = &p;
		}
	}
	for (const DexPlace& d : kDex) {
		if (!strncmp(code, d.code, 3)) {
			tr.game.dex = &d;
		}
	}
}

// Emulation thread, with rm.lock held: the messages that came, then the keys.
uint32_t tradeKeys(mCore* core, uint32_t keys, bool panelOpen) {
	tradeCheck(core);
	if (!co.gb) {
		tr.game.battleTick();
	} else {
		gbt.battleTick();
	}
	if ((!co.game && !co.gb) || !co.online) {
		return keys;
	}
	CoopTrade::Game& game = co.gb ? static_cast<CoopTrade::Game&>(gbt) : static_cast<CoopTrade::Game&>(tr.game);
	std::deque<std::pair<int, std::vector<uint8_t>>> in;
	int seat = -1;
	{
		std::lock_guard<std::mutex> g(co.lock);
		in.swap(co.tradeIn);
		seat = co.linkUp ? co.seat : -1;
	}
	tr.game.panelOpen = panelOpen;
	gbt.panelOpen = panelOpen;
	tr.session.setMe(seat);
	for (const auto& m : in) {
		tr.session.receive(m.first, m.second.data(), m.second.size(), game);
	}
	if (!panelOpen || tr.session.isOpen()) {
		keys = tr.session.filter(keys, game);
	} else {
		tr.session.elsewhere();
	}
	std::vector<uint8_t> out;
	while (tr.session.take(out)) {
		std::lock_guard<std::mutex> g(co.lock);
		if (co.tradeOut.size() < 64) {
			co.tradeOut.push_back(out);
		}
	}
	if (seat >= 0 && !co.gb) {
		tr.game.newsTick(tr.session);
	}
	for (int s = 0; s < kSeats; s++) {
		gEmotes[s] = tr.session.emoteOf(s);
	}
	return keys;
}

bool tradeLab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out) {
	if (op == "trade") {
		std::lock_guard<std::mutex> g(rm.lock);
		tradeCheck(core);
		out.push_back(tr.session.debug() + " libre=" + std::to_string(tr.game.free()) + " devant=" + std::to_string(tr.game.facing()) +
		              " dir=" + std::to_string(co.myDir) + " moi=" + std::to_string(co.myX) + "," + std::to_string(co.myY));
		return true;
	}
	if (op == "battleself") {
		// battleself [0] [slot] : a battle against the player's own party, or one of its Pokemon
		int raw = 0, only = -1;
		args >> raw >> only;
		std::lock_guard<std::mutex> g(rm.lock);
		tradeCheck(core);
		std::vector<CoopTrade::Mon> mons;
		bool ok = tr.game.party(mons);
		if (ok && only >= 0 && only < int(mons.size())) {
			mons = { mons[size_t(only)] };
		}
		ok = ok && tr.game.startBattle(mons, "MIROIR");
		out.push_back(std::string("battleself ") + (ok ? "lance" : "impossible") + " script=" + std::to_string(tr.game.eb.script));
		return true;
	}
	if (op == "stats") {
		// stats: each party Pokemon's stats as the mod computes them, against the game's own.
		std::lock_guard<std::mutex> g(rm.lock);
		tradeCheck(core);
		if (!tr.game.evoSearched) {
			tr.game.findEvolutions();
		}
		std::vector<CoopTrade::Mon> mons;
		tr.game.party(mons);
		for (size_t i = 0; i < mons.size(); i++) {
			Gen3Mon m;
			memcpy(m.raw, mons[i].data.data(), kMonSize);
			m.decrypt();
			uint16_t st[6];
			tr.game.calcStats(m, m.internalSpecies(), st);
			std::string line = "stats " + std::to_string(i) + " nature=" + std::to_string(m.personality() % 25) + " :";
			bool same = true;
			for (int k = 0; k < 6; k++) {
				const uint16_t real = m.u16(m.raw + 0x58 + k * 2);
				line += " " + std::to_string(real) + "/" + std::to_string(st[k]);
				same = same && real == st[k];
			}
			if (!same) {
				const uint8_t* order = kBlockOrder[m.personality() % 24];
				int evs = 0;
				for (int b = 0; b < 4; b++) {
					if (order[b] == 2) {
						evs = b * 12;
					}
				}
				const uint32_t ivs = m.u32(m.data + m.misc + 4);
				line += " espece=" + std::to_string(m.internalSpecies()) + " niv=" + std::to_string(m.level()) + " exp=" + std::to_string(m.exp()) + " iv=";
				for (int k = 0; k < 6; k++) {
					line += std::to_string((ivs >> (5 * k)) & 31) + ",";
				}
				line += " ev=";
				for (int k = 0; k < 6; k++) {
					line += std::to_string(m.data[evs + k]) + ",";
				}
				line += " base=";
				for (int k = 0; k < 6; k++) {
					line += std::to_string(core->busRead8(core, tr.game.baseData + uint32_t(m.internalSpecies()) * 28 + uint32_t(k))) + ",";
				}
			}
			out.push_back(line + (same ? " IDENTIQUES" : " DIFFERENTES"));
		}
		return true;
	}
	if (op == "receive") {
		// receive <slot> <internal species> [item]: that party Pokemon made into another species
		// and given back as if received in a trade (the trade evolutions).
		int slot = 0, species = 0, item = -1, named = 0;
		args >> slot >> species >> item >> named;
		std::lock_guard<std::mutex> g(rm.lock);
		tradeCheck(core);
		std::vector<CoopTrade::Mon> mons;
		if (!tr.game.party(mons) || slot < 0 || slot >= int(mons.size())) {
			out.push_back("receive: pas d'equipe");
			return true;
		}
		Gen3Mon m;
		memcpy(m.raw, mons[size_t(slot)].data.data(), kMonSize);
		m.decrypt();
		uint8_t* growth = m.data + m.growth;
		growth[0] = uint8_t(species), growth[1] = uint8_t(species >> 8);
		if (item >= 0) {
			growth[2] = uint8_t(item), growth[3] = uint8_t(item >> 8);
		}
		if (named) {   // named after its species, as one never nicknamed
			if (!tr.game.evoSearched) {
				tr.game.findEvolutions();
			}
			for (uint32_t k = 0; k < 10; k++) {
				m.raw[8 + k] = uint8_t(core->busRead8(core, tr.game.speciesNames + uint32_t(species) * 11 + k));
			}
		}
		std::vector<uint8_t> rec(m.raw, m.raw + kMonSize);
		const uint16_t sum = m.sum();
		rec[0x1C] = uint8_t(sum), rec[0x1D] = uint8_t(sum >> 8);
		for (int j = 0; j < 48; j += 4) {
			const uint32_t v = m.u32(m.data + j) ^ m.key();
			rec[0x20 + size_t(j)] = uint8_t(v), rec[0x21 + size_t(j)] = uint8_t(v >> 8), rec[0x22 + size_t(j)] = uint8_t(v >> 16), rec[0x23 + size_t(j)] = uint8_t(v >> 24);
		}
		const bool ok = tr.game.give(slot, rec);
		out.push_back(std::string("receive ") + (ok ? "ok" : "refuse") + " evolue=\"" + tr.game.evolved() + "\" table=" +
		              std::to_string(tr.game.evoTable) + " noms=" + std::to_string(tr.game.speciesNames));
		return true;
	}
	if (op == "coupe") {
		gLabCut = true;
		out.push_back("coupe");
		return true;
	}
	if (op == "code") {
		std::lock_guard<std::mutex> g(co.lock);
		out.push_back("code salon=" + co.roomCode + " rejoint=" + co.code + " boite=" + co.mailCode + " boites=" +
		              std::to_string(co.mailCodes.size()) + " lien=" + std::to_string(co.linkUp));
		return true;
	}
	if (op == "lientrace") {
		std::string file;
		args >> file;
		std::lock_guard<std::mutex> g(rm.lock);
		std::ofstream f(file);
		for (const std::string& l : tr.game.eb.trace) {
			f << l << "\n";
		}
		out.push_back("lientrace " + std::to_string(tr.game.eb.trace.size()));
		return true;
	}
	if (op == "battle") {
		std::lock_guard<std::mutex> g(rm.lock);
		tradeCheck(core);
		out.push_back("battle phase=" + std::to_string(int(tr.game.eb.phase)) + " images=" + std::to_string(tr.game.eb.frames) + " exact=" + std::to_string(tr.game.eb.exact) + " perdu=" + std::to_string(tr.game.eb.lost) + 
		              " issue=" + std::to_string(tr.game.eb.outcome) + " classes=" + std::to_string(tr.game.eb.classTable) + "/" + std::to_string(tr.game.eb.classesPatched) +
		              " lien=" + std::to_string(tr.game.eb.link) + "/" + std::to_string(tr.game.eb.linked) + " id=" + std::to_string(tr.game.eb.linkId) +
		              " blocs=" + std::to_string(tr.game.eb.linkSent) + "/" + std::to_string(tr.game.eb.linkGot) + " pote=" + std::to_string(!tr.game.eb.peerPlayer.empty()) + " recus=" + std::to_string(tr.game.eb.linkCalls) + " gros=" + std::to_string(tr.game.eb.linkBig) + " attente=" + std::to_string(tr.game.eb.standbyPtrCount) + "/" + std::to_string(tr.game.eb.standbyPatched) + " parasites=" + std::to_string(tr.game.eb.strays) + " com=" + std::to_string(tr.game.eb.lr ? core->busRead8(core, tr.game.eb.lr->blockStatus) : 0) + std::to_string(tr.game.eb.lr ? core->busRead8(core, tr.game.eb.lr->blockStatus + 1) : 0));
		return true;
	}
	if (op == "party") {
		std::lock_guard<std::mutex> g(rm.lock);
		tradeCheck(core);
		std::vector<CoopTrade::Mon> mons;
		if (!tr.game.party(mons)) {
			out.push_back("party: illisible (" + tr.game.mons.why + ")");
		}
		for (size_t i = 0; i < mons.size(); i++) {
			Gen3Mon m;
			memcpy(m.raw, mons[i].data.data(), kMonSize);
			m.decrypt();
			char line[160];
			snprintf(line, sizeof(line), "party %d: %s N.%d%s%s  %02X%02X%02X%02X espece=%u objet=%u pv=%u/%u", int(i), mons[i].name.c_str(), mons[i].level,
			         mons[i].egg ? " oeuf" : "", mons[i].fit ? "" : " K.O.", mons[i].data[0], mons[i].data[1], mons[i].data[2], mons[i].data[3],
			         unsigned(m.internalSpecies()), unsigned(m.u16(m.data + m.growth + 2)), unsigned(m.hp()), unsigned(m.maxHp()));
			out.push_back(line);
		}
		return true;
	}
	return false;
}

} // namespace

bool modsOn() {
	// The look's panel is there in every game the co-op knows: its keys go through the mods too.
	return rouletteWanted() || gLookOn.load() || gGbOn.load();
}

uint32_t gameKeys(uint32_t keys) {
	if (!modsOn()) {
		return keys;
	}
	rm.realKeys.store(keys);
	std::lock_guard<std::mutex> g(rm.lock);
	uint32_t k = keys & 0x3FF;
	k = tr.session.between(k);     // nothing while the menu is open, nor the key that closed it
	if (gLookOn.load() || gGbOn.load()) {
		k = lk.panel.between(k);
	}
	if (gGbOn.load()) {
		k = gbl.steered(k);
	} else if (gLookOn.load()) {
		k = lk.game.steered(k);
	}
	if (rouletteWanted()) {
		k = rm.roulette.between(k);
	}
	return k | (keys & ~0x3FFu);
}

std::string rouletteDebug() {
	std::lock_guard<std::mutex> g(rm.lock);
	return rm.roulette.debug();
}

void rouletteForce(int number) {
	std::lock_guard<std::mutex> g(rm.lock);
	rm.roulette.forceNext(number);
}

void frame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	gPixels = pixels;
	gWidth = width;
	gHeight = height;
	gStride = stride;
	// The Game Boy and Game Boy Color games run in the same mGBA: everything below reads a GBA
	// (its registers, its memory map).  Only the test lab for them.
	if (core->platform(core) != mPLATFORM_GBA) {
		// The Super Game Boy's border puts the game's picture at (48, 40).
		const bool border = width == 256 && height == 224;
		gOriginX = border ? 48 : 0;
		gOriginY = border ? 40 : 0;
		gGameW = 160;
		gGameH = 144;
		if (core->platform(core) == mPLATFORM_GB) {
			coopFrame(core);
			gGbOn = co.gb && co.online;
			gbmods::frame(core);
			const auto put = [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
				plot(x, y, rgb(r, gr, b));
			};
			if (gGbOn) {
				std::lock_guard<std::mutex> g(rm.lock);
				if (!gbl.configured) {
					gbl.configured = true;
					lk.panel.configure();
				}
				gbl.core = core;
				// The L+R panel (REJOINDRE) first, while the menu between players is closed, so that
				// the A confirming a trip never opens that menu; then the menu; then the walk aside
				// after a trip.
				uint32_t keys = rm.realKeys.load() & 0x3FF;
				if (!tradeMenuOpen()) {
					keys = lk.panel.filter(keys, gbl);
				}
				keys = tradeKeys(core, keys, lk.panel.isOpen() || (gbmods::casinoOn && rm.roulette.isOpen()));
				keys = gbl.tick(keys);
				keys = gbmods::keys(keys);
				core->setKeys(core, keys);
				if (pixels) {
					lk.panel.draw(gGameW, gGameH, put, -1);
					tr.session.draw(gGameW, gGameH, put);
					gbmods::draw(gGameW, gGameH, put);
				}
			} else if (gbmods::casinoOn || nz.engine.enabled()) {
				// Alone, or before the link is up: the roulette, the blackjack and the Soul Link banners.
				std::lock_guard<std::mutex> g(rm.lock);
				if (gbmods::casinoOn) {
					core->setKeys(core, gbmods::keys(rm.realKeys.load() & 0x3FF));
				}
				if (pixels) {
					gbmods::draw(gGameW, gGameH, put);
				}
			}
			gbmods::soulLink();
		}
		if (pixels) {
			CoopNotice::draw(gGameW, gGameH, [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
				plot(x, y, rgb(r, gr, b));
			});
		}
		labFrame(core, pixels, width, height, stride);
		return;
	}
	gOriginX = gOriginY = 0;
	gGameW = int(width);
	gGameH = int(height);
	captureScreen(core);
	lookCheck(core);
	rouletteCheck(core);
	if (lk.on) {
		lookOutfit(core);
	}
	if (modsOn()) {
		controlsFrame(core);
	}
	coopFrame(core);
	if (co.pmd) {
		if (!PmdRed::drawText) {
			PmdRed::drawText = [](int x, int y, const std::string& t) { drawText(x, y, t, 0x7FFF); };
		}
		static bool pmdLinked = false;
		bool up;
		{
			std::lock_guard<std::mutex> g(co.lock);
			up = co.linkUp;
		}
		if (up != pmdLinked) {
			pmdLinked = up;
			PmdRed::linkChanged(up);
		}
		PmdRed::frame(core, pixels, width, height, stride);
	}
	rouletteFrame(core, pixels, width, height, stride);
	nuzlockeFrame(core, pixels, width, height, stride);
	if (lk.on && pixels && width >= 240 && height >= 160) {
		std::lock_guard<std::mutex> g(rm.lock);
		lk.panel.draw(int(width), int(height), [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
			pixels[y * stride + x] = rgb(r, gr, b);
		}, lk.game.sex());
	}
	if (pixels && width >= 240 && height >= 160) {
		std::lock_guard<std::mutex> g(rm.lock);
		tr.session.draw(int(width), int(height), [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
			pixels[y * stride + x] = rgb(r, gr, b);
		});
	}
	if (pixels && width >= 240 && height >= 160) {
		CoopNotice::draw(int(width), int(height), [&](int x, int y, uint8_t r, uint8_t gr, uint8_t b) {
			pixels[y * stride + x] = rgb(r, gr, b);
		});
	}
	labFrame(core, pixels, width, height, stride);
}

uint32_t labKeys() {
	return lab.on ? ((lab.pressLeft ? lab.pressKeys : 0) | lab.heldKeys) : 0;
}

bool labFast() {
	return lab.on && lab.fast;
}

bool labEnabled() {
	return lab.on;
}

} // namespace GbaCoop
