/* Pokemon Coop for mGBA: the mods of the Game Boy and Game Boy Color games (Red, Blue, Yellow, Gold,
 * Silver, Crystal, French versions): the roulette (Select held), the blackjack (Start held), the
 * money given from the launcher (argent.txt), the Soul Link and the level cap.
 *
 * Included by GbaCoop.cpp inside its unnamed namespace, after GbTrade gbt, struct GbGame, the
 * co-op state `co`, the casino `rm` and the Soul Link `nz`.  Measured in the lab on 2026-12-03
 * (French versions, the addresses are WRAM ones like the rest of the Game Boy co-op):
 *   generation 1 (Red, Blue, Yellow): the money is 3 bytes of BCD (wPlayerMoney), the badges one
 *     byte of bits; a Pokemon's species is the internal index (a table to the national number).
 *   generation 2 (Gold, Silver, Crystal): the money is 3 bytes, binary, big endian; the badges are
 *     two bytes (Johto, Kanto); a Pokemon carries the place where it was caught.
 * Generation 1 does not remember where a Pokemon was caught: its place is the map (grouped for the
 * caves with several floors) where the Pokemon was first seen in the party, kept in
 * soullink-gb.txt next to soullink.txt.
 */
#pragma once

namespace gbmods {

struct Place {
	const char* title;      // GbGame::title
	int gen;
	uint16_t money;         // 3 bytes
	uint16_t name;          // the player's name: a loaded game has one
	uint16_t badges;        // generation 1: wObtainedBadges; generation 2: wJohtoBadges then wKantoBadges
	uint16_t playing;       // generation 1: bit 0 set once a game is continued or begun (the title screen's attract mode
	                        // already has the default names, NINTEN...); generation 2: 0, its title screen has no name
	uint16_t box;           // generation 2: the active PC box (sBox) in the cartridge RAM, bank 1; 0: not known
};
const Place kPlaces[] = {
	{ "POKEMON RED", 1, 0xD34C, 0xD15D, 0xD35B, 0xD737, 0 },
	{ "POKEMON BLUE", 1, 0xD34C, 0xD15D, 0xD35B, 0xD737, 0 },
	{ "POKEMON YELAPSF", 1, 0xD34B, 0xD15C, 0xD35A, 0xD736, 0 },
	{ "POKEMON_GLDAAUF", 2, 0xD573, 0xD1A3, 0xD57C, 0, 0xAD6C },
	{ "POKEMON_SLVAAXF", 2, 0xD573, 0xD1A3, 0xD57C, 0, 0xAD6C },
	{ "PM_CRYSTAL", 2, 0xD84E, 0xD47D, 0xD857, 0, 0xAD10 },
};

const Place* placeOf(const GbGame* g) {
	for (const Place& p : kPlaces) {
		if (g && !strcmp(g->title, p.title)) {
			return &p;
		}
	}
	return nullptr;
}

inline uint8_t peek(uint16_t a) {
	return gbt.peek(a);
}
inline void poke(uint16_t a, uint8_t v) {
	gbt.poke(a, v);
}
inline int bits(uint8_t b) {
	int n = 0;
	for (; b; b = uint8_t(b >> 1)) {
		n += b & 1;
	}
	return n;
}

// A game is loaded when the player's name is a real one (letters, ended by 0x50) and has been for
// a second: the title screen leaves it empty, and a save being loaded copies its parts one after
// the other, the name before the money.
int steady = 0;
bool nameOk(const Place* p) {
	const uint8_t first = peek(p->name);
	if (first < 0x80 || first >= 0xF6) {
		return false;
	}
	for (int i = 0; i < 11; ++i) {
		const uint8_t c = peek(uint16_t(p->name + i));
		if (c == 0x50) {
			return true;
		}
		if (!((c >= 0x80 && c <= 0xBF) || (c >= 0xE0 && c <= 0xFF) || c == 0x7F)) {
			return false;
		}
	}
	return false;
}
void tick(const Place* p) {
	const bool running = p && nameOk(p) && (!p->playing || (peek(p->playing) & 1));
	steady = running ? std::min(steady + 1, 1000) : 0;
}
bool loaded(const Place* p) {
	return p && steady >= 60;
}

// ---------------------------------------------------------------------------
// The money
// ---------------------------------------------------------------------------

struct Money : CoopRoulette::Money {
	const Place* place = nullptr;

	bool read(uint32_t& value) override {
		if (!place || !loaded(place)) {
			return false;
		}
		const uint8_t b[3] = { peek(place->money), peek(uint16_t(place->money + 1)), peek(uint16_t(place->money + 2)) };
		if (place->gen == 1) {
			uint32_t v = 0;
			for (uint8_t x : b) {
				if ((x >> 4) > 9 || (x & 15) > 9) {
					return false;
				}
				v = v * 100 + uint32_t((x >> 4) * 10 + (x & 15));
			}
			value = v;
			return true;
		}
		value = (uint32_t(b[0]) << 16) | (uint32_t(b[1]) << 8) | b[2];
		return value <= 999999;
	}
	bool write(uint32_t value) override {
		if (!place || !loaded(place) || value > 999999) {
			return false;
		}
		uint8_t b[3];
		if (place->gen == 1) {
			uint32_t v = value;
			for (int i = 2; i >= 0; --i) {
				const uint32_t two = v % 100;
				v /= 100;
				b[i] = uint8_t(((two / 10) << 4) | (two % 10));
			}
		} else {
			b[0] = uint8_t(value >> 16), b[1] = uint8_t(value >> 8), b[2] = uint8_t(value);
		}
		for (int i = 0; i < 3; ++i) {
			poke(uint16_t(place->money + i), b[i]);
		}
		return true;
	}
	const char* missing() const override {
		return place ? "COMMENCE OU CHARGE UNE PARTIE" : "JEU NON PRIS EN CHARGE";
	}
};
Money money;

// ---------------------------------------------------------------------------
// The party (the Soul Link and the level cap)
// ---------------------------------------------------------------------------

// Generation 1: the internal index of the species to the national number (0: no Pokemon).
const uint8_t kNational1[191] = {
	0, 112, 115, 32, 35, 21, 100, 34, 80, 2, 103, 108, 102, 88, 94, 29, 31, 104, 111, 131, 59, 151, 130, 90, 72, 92, 123, 120, 9, 127, 114, 0,
	0, 58, 95, 22, 16, 79, 64, 75, 113, 67, 122, 106, 107, 24, 47, 54, 96, 76, 0, 126, 0, 125, 82, 109, 0, 56, 86, 50, 128, 0, 0, 0,
	83, 48, 149, 0, 0, 0, 84, 60, 124, 146, 144, 145, 132, 52, 98, 0, 0, 0, 37, 38, 25, 26, 0, 0, 147, 148, 140, 141, 116, 117, 0, 0,
	27, 28, 138, 139, 39, 40, 133, 136, 135, 134, 66, 41, 23, 46, 61, 62, 13, 14, 15, 0, 85, 57, 51, 49, 87, 0, 0, 10, 11, 12, 68, 0,
	55, 97, 42, 150, 143, 129, 0, 0, 89, 0, 99, 91, 0, 101, 36, 110, 53, 105, 0, 93, 63, 65, 17, 18, 121, 1, 3, 73, 0, 118, 119, 0,
	0, 0, 0, 77, 78, 19, 20, 33, 30, 74, 137, 142, 0, 81, 0, 0, 4, 7, 5, 8, 6, 0, 0, 0, 0, 43, 44, 45, 69, 70, 71,
};

// Generation 1 has no place of capture: the map the Pokemon was first seen on, the floors of a
// cave counting as one (wCurMap numbers, from pokered).
uint16_t zone1(uint8_t map) {
	static const uint8_t kGroups[][5] = {
		{ 59, 60, 61 },                                 // Mt. Moon
		{ 82, 232 },                                    // Rock Tunnel
		{ 83 },                                         // Power Plant
		{ 108, 194, 198 },                              // Victory Road
		{ 159, 160, 161, 162, 192 },                    // Seafoam Islands
		{ 228, 229, 230 },                              // Cerulean Cave
		{ 165, 214, 215, 216 },                         // Pokemon Mansion
		{ 142, 143, 144, 145, 146 },                    // Pokemon Tower
		{ 147, 148 },                                   // Pokemon Tower, the top
		{ 156, 157, 158, 220 },                         // Safari Zone
	};
	for (const auto& g : kGroups) {
		for (int i = 0; i < 5; ++i) {
			if (g[i] == map && (i == 0 || g[i] != 0)) {
				return uint16_t(0x100 | g[0]);
			}
		}
	}
	return map;
}

struct Game : CoopNuzlocke::Game {
	mCore* core = nullptr;
	const GbGame* g = nullptr;
	const Place* place = nullptr;
	std::map<uint64_t, uint16_t> zones;      // generation 1: Pokemon -> place
	bool zonesLoaded = false, zonesDirty = false;
	std::string zonesPath;
	int lastCount = 0;
	std::string why;

	uint16_t expAt() const { return g->gen == 1 ? 14 : 8; }
	uint16_t levelOff() const { return g->levelAt; }
	uint16_t maxHpAt() const { return g->gen == 1 ? 34 : 36; }
	uint16_t monAt(int i) const { return uint16_t(g->partyMons + i * g->monSize); }
	uint8_t at(int i, uint16_t off) const { return peek(uint16_t(monAt(i) + off)); }
	uint16_t be16(int i, uint16_t off) const { return uint16_t((at(i, off) << 8) | at(i, uint16_t(off + 1))); }
	uint32_t exp(int i) const { return (uint32_t(at(i, expAt())) << 16) | (uint32_t(at(i, uint16_t(expAt() + 1))) << 8) | at(i, uint16_t(expAt() + 2)); }

	void loadZones() {
		zonesLoaded = true;
		const char* dir = std::getenv("POKECOOP_MOD_STATE");
		zonesPath = dir && *dir ? std::string(dir) + "/soullink-gb.txt" : std::string();
		if (zonesPath.empty()) {
			return;
		}
		if (FILE* f = CoopRoulette::file::open(zonesPath, "rb")) {
			char line[96];
			while (std::fgets(line, sizeof(line), f)) {
				char id[40] = {};
				unsigned zone = 0;
				if (std::sscanf(line, "%39s %u", id, &zone) == 2) {
					zones[std::strtoull(id, nullptr, 16)] = uint16_t(zone);
				}
			}
			std::fclose(f);
		}
	}
	void saveZones() {
		zonesDirty = false;
		if (zonesPath.empty()) {
			return;
		}
		std::string text;
		char line[96];
		for (const auto& z : zones) {
			std::snprintf(line, sizeof(line), "%016llx %u\n", static_cast<unsigned long long>(z.first), unsigned(z.second));
			text += line;
		}
		const std::string temp = zonesPath + ".tmp";
		FILE* f = CoopRoulette::file::open(temp, "wb");
		if (!f) {
			return;
		}
		const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
		if (std::fclose(f) != 0 || !written) {
			CoopRoulette::file::remove(temp);
			return;
		}
		if (!CoopRoulette::file::rename(temp, zonesPath)) {
			CoopRoulette::file::remove(zonesPath);
			CoopRoulette::file::rename(temp, zonesPath);
		}
	}

	bool party(CoopNuzlocke::Mon (&out)[6], int& count) override {
		why.clear();
		if (!core || !g || !place) {
			why = "jeu inconnu";
			return false;
		}
		gbt.core = core;
		if (!loaded(place)) {
			why = "pas de partie chargee";
			return false;
		}
		const int n = peek(g->partyCount);
		if (n > 6) {
			why = "compte illisible";
			return false;
		}
		count = 0;
		if (n == 0) {
			lastCount = 0;
			return true;
		}
		if (peek(uint16_t(g->partyCount + 1 + n)) != 0xFF) {
			why = "liste sans fin";
			return false;
		}
		if (!zonesLoaded) {
			loadZones();
		}
		const uint8_t map = peek(g->mapNum);
		for (int i = 0; i < n; ++i) {
			const uint8_t listed = peek(uint16_t(g->partyCount + 1 + i)), own = at(i, 0);
			const bool egg = g->gen == 2 && listed == 0xFD;
			if (listed != own && !egg) {
				why = "espece incoherente";
				return false;
			}
			const uint16_t hp = be16(i, g->hpAt), maxHp = be16(i, maxHpAt());
			const uint8_t level = at(i, levelOff());
			if (!egg && (level < 1 || level > 100 || maxHp == 0 || hp > maxHp)) {
				why = "pokemon invalide";
				return false;
			}
			CoopNuzlocke::Mon& o = out[i];
			o = CoopNuzlocke::Mon();
			uint16_t species;
			if (g->gen == 1) {
				species = own <= 190 ? kNational1[own] : 0;
				if (species == 0) {
					why = "espece inconnue";
					return false;
				}
			} else {
				species = egg ? uint16_t(own) : uint16_t(listed);
				if (species == 0 || (!egg && species > 251)) {
					why = "espece inconnue";
					return false;
				}
			}
			// Who it is: the trainer ID and the DVs, which do not change with a level or an evolution.
			const uint16_t ot = be16(i, g->gen == 1 ? 12 : 6), dvs = be16(i, g->gen == 1 ? 27 : 21);
			o.id = (uint64_t(1) << 40) | (uint64_t(ot) << 16) | dvs;
			o.species = species;
			o.egg = egg;
			o.level = level;
			o.hp = hp;
			o.maxHp = maxHp;
			o.exp = exp(i);
			if (g->gen == 2) {
				o.location = uint16_t(be16(i, 29) & 0x7F);
			} else if (!egg) {
				const auto z = zones.find(o.id);
				if (z == zones.end()) {
					zones[o.id] = zone1(map);
					zonesDirty = true;
					o.location = zones[o.id];
				} else {
					o.location = z->second;
				}
			}
		}
		if (zonesDirty) {
			saveZones();
		}
		count = n;
		lastCount = n;
		return true;
	}
	bool setHp(int i, uint16_t hp) override {
		if (i < 0 || i >= lastCount || !core) {
			return false;
		}
		const uint16_t at0 = uint16_t(monAt(i) + g->hpAt);
		if (hp > be16(i, maxHpAt())) {
			return false;
		}
		poke(at0, uint8_t(hp >> 8));
		poke(uint16_t(at0 + 1), uint8_t(hp));
		return be16(i, g->hpAt) == hp;
	}
	bool setExp(int i, uint32_t value) override {
		if (i < 0 || i >= lastCount || !core || value > 0xFFFFFF) {
			return false;
		}
		const uint16_t at0 = uint16_t(monAt(i) + expAt());
		poke(at0, uint8_t(value >> 16));
		poke(uint16_t(at0 + 1), uint8_t(value >> 8));
		poke(uint16_t(at0 + 2), uint8_t(value));
		return exp(i) == value;
	}
	// -----------------------------------------------------------------------
	// The dead leave the party and the PC (generation 2; pokecrystal / pokegold layouts)
	// -----------------------------------------------------------------------
	enum : size_t { kBoxLen = 0x450, kBoxMons = 20, kRecord = 32 };

	bool keepsDeadDown() override { return true; }

	bool canRemove() override {
		if (!core || !g || !place || !loaded(place) || g->gen != 2) {
			return false;
		}
		return peek(g->battle) == 0 && peek(g->busy) == 0 && !gbBoxShown(core);
	}

	uint8_t* sram(size_t& size) const {
		size = 0;
		uint8_t* p = core ? static_cast<uint8_t*>(core->getMemoryBlock(core, 0xA /* GB_REGION_EXTERNAL_RAM */, &size)) : nullptr;
		return p && size >= 0x8000 ? p : nullptr;
	}
	void sramDirty() const {
		static_cast<GB*>(core->board)->sramDirty |= 1;   // mSAVEDATA_DIRT_NEW
	}

	// The held item of a dead Pokemon back to the bag (the Balls pocket for a ball, the Items pocket
	// otherwise), to the PC's item storage when the bag is full.  1 bag, 2 PC, 0 nowhere.
	static bool isBall(uint8_t item) {
		static const uint8_t kBalls[] = { 0x01, 0x02, 0x04, 0x05, 0x9D, 0x9F, 0xA0, 0xA1, 0xA4, 0xA5, 0xA6, 0xB1 };
		for (uint8_t b : kBalls) {
			if (b == item) {
				return true;
			}
		}
		return false;
	}
	static bool isMail(uint8_t item) {
		return item == 0x9E || (item >= 0xB5 && item <= 0xBD);
	}
	bool bagAdd(uint16_t num, int max, uint8_t item) {
		const int n = peek(num);
		if (n > max) {
			return false;
		}
		for (int i = 0; i < n; ++i) {
			const uint16_t at0 = uint16_t(num + 1 + 2 * i);
			if (peek(at0) == item && peek(uint16_t(at0 + 1)) < 99) {
				poke(uint16_t(at0 + 1), uint8_t(peek(uint16_t(at0 + 1)) + 1));
				return true;
			}
		}
		if (n >= max) {
			return false;
		}
		const uint16_t at0 = uint16_t(num + 1 + 2 * n);
		poke(at0, item);
		poke(uint16_t(at0 + 1), 1);
		poke(uint16_t(at0 + 2), 0xFF);
		poke(num, uint8_t(n + 1));
		return true;
	}
	uint8_t giveBack(uint8_t item) {
		if (!item || item >= 0xBF || !place) {
			return 0;     // nothing, or a TM / HM (a Pokemon cannot hold one)
		}
		const uint16_t numItems = uint16_t(place->badges + 0x3B);   // wNumItems: the Items pocket, 20 slots
		const bool ball = isBall(item);
		if (ball ? bagAdd(uint16_t(numItems + 0x45), 12, item) : bagAdd(numItems, 20, item)) {
			return 1;
		}
		return bagAdd(uint16_t(numItems + 0x5F), 50, item) ? 2 : 0;   // wNumPCItems
	}

	bool removeMon(int slot, Removal& r) override {
		const int n = peek(g->partyCount);
		if (!canRemove() || n < 1 || n > 6 || slot < 0 || slot >= n || peek(uint16_t(g->partyCount + 1 + n)) != 0xFF) {
			return false;
		}
		const uint8_t item = at(slot, 1);
		r.item = item;
		r.where = giveBack(item);
		const uint16_t species = g->partyCount + 1;
		for (int k = slot; k < n; ++k) {                    // the list, its end mark too
			poke(uint16_t(species + k), peek(uint16_t(species + k + 1)));
		}
		for (int k = slot; k < n - 1; ++k) {
			for (int b = 0; b < g->monSize; ++b) {
				poke(uint16_t(monAt(k) + b), peek(uint16_t(monAt(k + 1) + b)));
			}
			for (int b = 0; b < 11; ++b) {
				poke(uint16_t(g->partyOT + k * 11 + b), peek(uint16_t(g->partyOT + (k + 1) * 11 + b)));
				poke(uint16_t(g->partyNicks + k * 11 + b), peek(uint16_t(g->partyNicks + (k + 1) * 11 + b)));
			}
		}
		for (int b = 0; b < g->monSize; ++b) {
			poke(uint16_t(monAt(n - 1) + b), 0);
		}
		for (int b = 0; b < 11; ++b) {
			poke(uint16_t(g->partyOT + (n - 1) * 11 + b), 0x50);
			poke(uint16_t(g->partyNicks + (n - 1) * 11 + b), 0x50);
		}
		poke(g->partyCount, uint8_t(n - 1));
		lastCount = n - 1;
		return true;
	}

	// One box image in the cartridge RAM: 1 + 21 species + 20 records of 32 + 20 names + 20 nicknames.
	bool boxImage(int img, uint8_t*& at0, size_t& size) const {
		uint8_t* s = sram(size);
		if (!s || !place || g->gen != 2) {
			return false;
		}
		size_t off;
		if (img == 0) {
			if (!place->box) {
				return false;
			}
			off = 0x2000 + (place->box - 0xA000);
		} else if (img >= 1 && img <= 14) {
			off = size_t(2 + (img - 1) / 7) * 0x2000 + size_t((img - 1) % 7) * kBoxLen;
		} else {
			return false;
		}
		if (off + kBoxLen > size) {
			return false;
		}
		at0 = s + off;
		return true;
	}
	static bool boxValid(const uint8_t* b) {
		const int n = b[0];
		if (n > int(kBoxMons) || b[1 + n] != 0xFF) {
			return false;
		}
		for (int i = 0; i < n; ++i) {
			const uint8_t listed = b[1 + i], own = b[22 + i * kRecord];
			if (listed != own && listed != 0xFD) {
				return false;
			}
			if (listed != 0xFD && (listed < 1 || listed > 251)) {
				return false;
			}
		}
		return true;
	}

	bool boxMons(std::vector<BoxMon>& out) override {
		if (!canRemove()) {
			return false;
		}
		bool any = false;
		for (int img = 0; img <= 14; ++img) {
			uint8_t* b;
			size_t size;
			if (!boxImage(img, b, size) || !boxValid(b)) {
				continue;
			}
			any = true;
			for (int i = 0; i < b[0]; ++i) {
				const uint8_t* rec = b + 22 + i * kRecord;
				if (b[1 + i] == 0xFD) {
					continue;
				}
				BoxMon m;
				m.handle = img * 32 + i;
				const uint16_t ot = uint16_t((rec[6] << 8) | rec[7]), dvs = uint16_t((rec[21] << 8) | rec[22]);
				m.mon.id = (uint64_t(1) << 40) | (uint64_t(ot) << 16) | dvs;
				m.mon.species = rec[0];
				m.mon.level = rec[31];
				m.mon.location = uint16_t(rec[30] & 0x7F);
				out.push_back(m);
			}
		}
		return any;
	}

	bool removeBoxMon(int handle, Removal& r) override {
		uint8_t* b;
		size_t size;
		const int img = handle / 32, k = handle % 32;
		if (!canRemove() || !boxImage(img, b, size) || !boxValid(b) || k >= b[0]) {
			return false;
		}
		const int n = b[0];
		uint8_t* rec = b + 22 + k * kRecord;
		r.item = rec[1];
		r.where = giveBack(r.item);
		for (int j = k; j < n; ++j) {
			b[1 + j] = b[2 + j];                              // the list, its end mark too
		}
		for (int j = k; j < n - 1; ++j) {
			std::memcpy(b + 22 + j * kRecord, b + 22 + (j + 1) * kRecord, kRecord);
			std::memcpy(b + 22 + 20 * kRecord + j * 11, b + 22 + 20 * kRecord + (j + 1) * 11, 11);
			std::memcpy(b + 22 + 20 * kRecord + 220 + j * 11, b + 22 + 20 * kRecord + 220 + (j + 1) * 11, 11);
		}
		std::memset(b + 22 + (n - 1) * kRecord, 0, kRecord);
		std::memset(b + 22 + 20 * kRecord + (n - 1) * 11, 0x50, 11);
		std::memset(b + 22 + 20 * kRecord + 220 + (n - 1) * 11, 0x50, 11);
		b[0] = uint8_t(n - 1);
		sramDirty();
		return true;
	}
	int badges() override {
		if (!core || !place || !loaded(place)) {
			return -1;
		}
		int n = bits(peek(place->badges));
		if (place->gen == 2) {
			n += bits(peek(uint16_t(place->badges + 1)));
		}
		return n;
	}
};
Game game;

// ---------------------------------------------------------------------------
// Each frame
// ---------------------------------------------------------------------------

bool checked = false;
bool casinoOn = false;

void check(mCore* core) {
	if (checked) {
		return;
	}
	checked = true;
	gbt.core = core;
	money.place = placeOf(co.gb);
	game.core = core;
	game.g = co.gb;
	game.place = money.place;
	casinoOn = rouletteWanted();
	if (casinoOn) {
		rm.on = true;
		rm.checked = true;
		rm.roulette.configure();
	}
	nz.checked = true;
	nz.engine.configure();
}

// Once per frame, first.
void frame(mCore* core) {
	check(core);
	gbt.core = core;
	tick(money.place);
}

// The keys the game gets, the casino taking them while its table is open.  Under rm.lock.
uint32_t keys(uint32_t in) {
	if (!casinoOn) {
		return in;
	}
	return rm.roulette.filter(in, money);
}

// The tables and the banners over the picture.  Under rm.lock.
template <typename Put>
void draw(int w, int h, Put put) {
	if (casinoOn) {
		rm.roulette.draw(w, h, put);
	}
	nz.engine.draw(w, h, put);
}

// The Soul Link and the level cap, once per frame (the same as the GBA's nuzlockeFrame).
void soulLink() {
	if (!nz.engine.enabled() || !co.gb || !money.place) {
		return;
	}
	std::lock_guard<std::mutex> g(nz.lock);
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
	for (std::pair<int, std::vector<uint8_t>>& m : in) {
		if (m.first >= 0 && m.first < kSeats) {
			nz.waiting[m.first].swap(m.second);
		}
	}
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
	nz.engine.frame(game);
	if (up) {
		std::vector<uint8_t> out = nz.engine.outgoing();
		if (!out.empty()) {
			std::lock_guard<std::mutex> c(co.lock);
			co.soulOut.swap(out);
			co.soulDirty = true;
		}
	}
}

// Lab commands: gbnz (the engine and the party as decoded), gbnzhp <slot> <hp>, gbnzexp <slot> <exp>,
// gbmoney [value], gbbj <cards...> (the next cards of the blackjack).
bool labOp(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out) {
	if (op != "gbnz" && op != "gbnzhp" && op != "gbnzexp" && op != "gbmoney" && op != "gbbj" && op != "gbfree" && op != "gbsram" &&
	    op != "gbsramw" && op != "gbbox") {
		return false;
	}
	check(core);
	gbt.core = core;
	if (op == "gbfree" || op == "gbsram" || op == "gbsramw" || op == "gbbox") {
		std::lock_guard<std::mutex> g(nz.lock);
		if (op == "gbfree") {
			out.push_back("gbfree canRemove=" + std::to_string(int(game.canRemove())) + " battle=" + std::to_string(game.g ? int(peek(game.g->battle)) : -1) +
			              " busy=" + std::to_string(game.g ? int(peek(game.g->busy)) : -1) + " box=" + std::to_string(int(gbBoxShown(core))) +
			              " loaded=" + std::to_string(int(loaded(money.place))));
		} else if (op == "gbbox") {
			std::vector<CoopNuzlocke::Game::BoxMon> box;
			game.boxMons(box);
			for (const CoopNuzlocke::Game::BoxMon& b : box) {
				char line[120];
				snprintf(line, sizeof(line), "gbbox h=%d id=%llx espece=%u lieu=%u niv=%u", b.handle, static_cast<unsigned long long>(b.mon.id),
				         unsigned(b.mon.species), unsigned(b.mon.location), unsigned(b.mon.level));
				out.push_back(line);
			}
			out.push_back("gbbox total " + std::to_string(box.size()));
		} else {
			// gbsram <hex offset in the cartridge RAM> <count>  /  gbsramw <hex offset> <hex byte>...
			size_t size = 0;
			uint8_t* s = game.sram(size);
			unsigned off = 0, n = 0;
			args >> std::hex >> off;
			if (!s || off >= size) {
				out.push_back("gbsram absent");
				return true;
			}
			if (op == "gbsram") {
				args >> std::dec >> n;
				std::string line = "gbsram";
				for (unsigned i = 0; i < n && off + i < size; ++i) {
					char h[8];
					snprintf(h, sizeof(h), " %02x", unsigned(s[off + i]));
					line += h;
				}
				out.push_back(line);
				out.push_back("gbsram taille " + std::to_string(size));
			} else {
				unsigned v, i = 0;
				while (args >> std::hex >> v && off + i < size) {
					s[off + i++] = uint8_t(v);
				}
				game.sramDirty();
				out.push_back("gbsramw " + std::to_string(i));
			}
		}
		return true;
	}
	if (op == "gbbj") {
		std::vector<int> cards;
		int c;
		while (args >> c) {
			cards.push_back(c);
		}
		std::lock_guard<std::mutex> g(rm.lock);
		rm.roulette.stackNext(cards);
		out.push_back("gbbj " + std::to_string(cards.size()));
		return true;
	}
	if (op == "gbmoney") {
		uint32_t v = 0;
		bool set = bool(args >> v);
		std::lock_guard<std::mutex> g(rm.lock);
		if (set) {
			out.push_back(money.write(v) ? "gbmoney ecrit" : "gbmoney echec");
		}
		uint32_t now = 0;
		out.push_back(money.read(now) ? "gbmoney " + std::to_string(now) : std::string("gbmoney illisible"));
		return true;
	}
	std::lock_guard<std::mutex> g(nz.lock);
	if (op == "gbnz") {
		CoopNuzlocke::Mon mons[6];
		int count = 0;
		out.push_back(nz.engine.debug() + " badges=" + std::to_string(game.badges()));
		if (!game.party(mons, count)) {
			out.push_back("equipe: non lue (" + game.why + ")");
			return true;
		}
		char line[200];
		for (int i = 0; i < count; ++i) {
			const CoopNuzlocke::Mon& m = mons[i];
			snprintf(line, sizeof(line), "%d id=%llx espece=%u(%s) lieu=%u niv=%u pv=%u/%u exp=%u mort=%d", i,
			         static_cast<unsigned long long>(m.id), unsigned(m.species), CoopNuzlocke::speciesName(m.species), unsigned(m.location),
			         unsigned(m.level), unsigned(m.hp), unsigned(m.maxHp), unsigned(m.exp), int(nz.engine.isDead(m.id)));
			out.push_back(line);
		}
		return true;
	}
	int slot = 0;
	uint32_t value = 0;
	args >> slot >> value;
	CoopNuzlocke::Mon mons[6];
	int count = 0;
	game.party(mons, count);
	const bool ok = op == "gbnzhp" ? game.setHp(slot, uint16_t(value)) : game.setExp(slot, value);
	out.push_back(op + (ok ? " ok" : " echec"));
	return true;
}

} // namespace gbmods
