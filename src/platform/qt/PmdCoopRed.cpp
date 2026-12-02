/* Pokemon Coop: Pokemon Mystery Dungeon, Red Rescue Team (EU).  See PmdCoopRed.h. */
#include "PmdCoopRed.h"

#include <mgba/core/core.h>
#include <mgba/internal/gba/gba.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>

namespace PmdRed {

std::function<void(int, int, const std::string&)> drawText;

namespace {

// Addresses of the European ROM (B24P), EWRAM.  VU = read in the lab.
constexpr uint32_t kGDungeon = 0x0203D580;        // Dungeon* (0 outside a dungeon)                    VU
constexpr uint32_t kGroundRng = 0x0203D13C;       // ground generator state (u32), LCG 0x5D588B65 + 1  VU
constexpr uint32_t kPreseedState = 0x0203D5D4;    // gDungeonRngPreseedState (u32)                     VU
constexpr uint32_t kGroundX = 0x0201BC24;         // the hero in the base / village: pixel x (s32)     VU
constexpr uint32_t kGroundY = 0x0201BC28;         // and y                                             VU
// The ground map: u16 at the head of the structure that also holds the hero's position (x at +0x34).  VU: 0x3E in the
// team base, 0xC0 at the end of Tiny Woods; the same values and layout as in Blue Rescue Team (DS).
constexpr uint32_t kGroundMap = 0x0201BBF0;
// The ground's actors (gGroundLives, pmd-red ground_lives.c): a pointer in IWRAM to 0x18 entries of 0x1F0 bytes.  VU in the
// lab (base, courtyard, Pokemon Square): id s16 +0 (0 = the hero), kind s16 +2 (-1 = free slot; 1..3 the hero, 6..9 the
// partner that follows him), species s16 +8, hitbox corners (s32 << 8) +0x144 / +0x14C, updated every step.
constexpr uint32_t kGroundLives = 0x03001B84;
constexpr uint32_t kLiveSize = 0x1F0;
constexpr uint32_t kLiveId = 0, kLiveKind = 2, kLiveSpecies = 8, kLiveBox0 = 0x144, kLiveBox1 = 0x14C;
constexpr int kLiveCount = 0x18;
constexpr int kLiveScriptedMate = 34;   // kind of the scripted partner NPC of the base's courtyard (VU)
// The camera: kGroundX/Y is the scroll of the map (the hero is drawn at world - scroll = (122, 92) when the camera follows
// him; in a small map such as the Pokemon Square the scroll is clamped and the hero walks across the screen, VU), and the
// anchor of a look (the point its pieces are relative to) is the hitbox centre minus (2, 12).
constexpr int kAnchorDx = -2, kAnchorDy = -12;
// Offsets in the Dungeon (pmd-red's layout, the same in the EU ROM).
constexpr uint32_t kDunLocation = 0x1C570;        // u8 dungeon id, u8 floor                           VU
constexpr uint32_t kDunPreseed = 0x644 + 0x38;    // unk644.prngPreseed23Bit (u32)                     VU
constexpr uint32_t kDunSeed = 0x644 + 0x3C;       // unk644.unk3C, the floor's seed                    VU
constexpr uint32_t kDunTeam = 0x1381C;            // Entity teamPokemonEntities[4], 0x74 each          VU
constexpr uint32_t kDunWild = 0x139EC;            // Entity wildPokemonEntities[16]                    CODE
constexpr uint32_t kDunTilePtrs = 0xE8C0;         // Tile* tilePointers[32][56]; Tile.monster at +0x10 CODE
constexpr uint32_t kEntitySize = 0x74;
// Entity: isVisible +0x20, spawnGenID +0x26 (the same order for everybody on the same plan).  EntityInfo: id +2,
// isNotTeamMember +6, HP +0xE, exp +0x18 (pmd-red).
constexpr uint32_t kEntVisible = 0x20, kEntGenId = 0x26, kInfoNotTeam = 6, kInfoHp = 0xE, kInfoExp = 0x18;
// Experience waiting for the game's end of action pass (AddExpPoints at 0x08075E7C only adds to expGainedInTurn; the
// pass, EnemyEvolution, then adds it to the total and runs LevelUp with its messages, stats and moves), and the
// Dungeon byte (+0xD) that asks for it.
constexpr uint32_t kInfoLevel = 9, kInfoExpPending = 0x1FC, kDunExpFlag = 0xD;
constexpr int kMaxFoes = 16, kMaxDead = 48;
// An Entity: type +0 (1: a Pokemon), pos +4 (s16 x, y), pixelPos +0xC (s32 x, y, << 8), info +0x70.
// Its EntityInfo: isTeamLeader +7.
constexpr size_t kMaxBlob = 0xF000;

struct Piece {
	int dx = 0, dy = 0;
	uint8_t w = 0, h = 0;
	bool hflip = false, vflip = false;
	std::vector<uint8_t> tiles;   // w*h/2 bytes, tile after tile, row of tiles after row of tiles
	uint16_t palette[16] = {};
	bool operator==(const Piece& o) const {
		return dx == o.dx && dy == o.dy && w == o.w && h == o.h && hflip == o.hflip && vflip == o.vflip && tiles == o.tiles &&
		       !memcmp(palette, o.palette, sizeof(palette));
	}
};
bool gShadowFilter = true;   // lab: pmdshadow 0|1
struct Look {
	std::vector<Piece> pieces;
	bool operator==(const Look& o) const { return pieces == o.pieces; }
};

// Where a player is.
struct Where {
	bool inDungeon = false;
	uint8_t dungeonId = 0xFF, floor = 0;
	int32_t x = 0, y = 0;     // pixels: in a dungeon the entity's (pixelPos >> 8), on the ground the hero's hitbox centre in the map
	int32_t cx = 0, cy = 0;   // ground only, local: the map scroll (not sent)
	uint32_t hostSeed = 0;
	bool mate = false;        // the partner (dungeon, or on the ground when he follows the hero), same units
	int32_t mx = 0, my = 0;
};

// An enemy on the floor: its spawn index, species, HP; for a fallen one, the experience it gave.
struct Foe {
	uint16_t gen = 0, species = 0;
	int16_t hp = 0;
	uint16_t exp = 0;
};

struct Friend {
	bool present = false;
	Where where;
	Look look, mateLook;
	std::string name;
	std::vector<Foe> foes, dead;
};

struct LocalFoe {
	Foe f;
	uint32_t ent = 0, info = 0;
	int32_t x = 0, y = 0;
	unsigned stillSince = 0;
	bool gone = false;
};
struct Pending {
	Foe f;
	unsigned frame = 0;
	bool hasExp = false;
};

struct Mod {
	std::mutex lock;
	// Set up once.
	std::string name;
	bool host = false, configured = false;
	bool linkUp = false;
	// Shared with the network thread (under lock).
	Friend friends[8];
	Where mine;
	bool mineOk = false, free = false;
	Look myLook, myMateLook;
	bool lookDirty = true, posDirty = false;
	// Shared enemies (emulation thread writes, the network thread reads under lock).
	int foeScene = -1;
	std::vector<LocalFoe> foes;
	std::vector<Foe> dead;
	std::vector<Pending> pending;
	uint32_t leaderInfo = 0, leaderExp = 0;
	unsigned sharedKos = 0, sharedExp = 0, hpSyncs = 0;
	std::chrono::steady_clock::time_point lastSent{};
	uint32_t hostSeed = 0;          // ours if we are the host, else the host's (0: not heard yet)
	// Emulation thread only.
	bool checked = false, red = false;
	uint32_t lastDungeon = 0, lastPre = 0;
	int seedApplied = 0;
	bool wasInDungeon = false;
	unsigned frames = 0;
	// Lab.
	Look ghostLook;
	bool ghost = false;
	int ghostDx = 0, ghostDy = 0;
	bool labSeed = false;
	uint32_t labSeedValue = 0;
};
Mod m;

GBA* gba(mCore* c) { return static_cast<GBA*>(c->board); }
bool inEwram(uint32_t a) { return a >= 0x02000000 && a < 0x02040000 - 4; }

uint32_t floorSeed(uint32_t host, int dungeon) {
	uint32_t h = host * 0x9E3779B1u ^ uint32_t(dungeon + 1) * 0x85EBCA6Bu;
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	return h & 0xFFFFFF;
}

uint32_t newSeed() {
	std::random_device rd;
	uint32_t s = rd() ^ uint32_t(std::chrono::steady_clock::now().time_since_epoch().count());
	return s ? s : 1;
}

void spriteSize(uint16_t a0, uint16_t a1, uint8_t& w, uint8_t& h) {
	static const uint8_t sizes[3][4][2] = { { { 8, 8 }, { 16, 16 }, { 32, 32 }, { 64, 64 } },
	                                        { { 16, 8 }, { 32, 8 }, { 32, 16 }, { 64, 32 } },
	                                        { { 8, 16 }, { 8, 32 }, { 16, 32 }, { 32, 64 } } };
	const int shape = a0 >> 14, size = a1 >> 14;
	w = h = 0;
	if (shape < 3) {
		w = sizes[shape][size][0];
		h = sizes[shape][size][1];
	}
}

// The OAM pieces that overlap the screen's column [x0, x1): the hero is always drawn in the middle
// (the camera follows it), in the dungeon and on the ground.
Look capture(mCore* core, int x0, int x1, int y0 = -999, int y1 = 999, int bank = -1, int ax = 120, int ay = 80) {
	Look look;
	GBA* g = gba(core);
	const uint16_t* oam = g->video.oam.raw;
	const bool oneD = (g->memory.io[0] & 0x40) != 0;   // DISPCNT bit 6: one-dimensional tile mapping
	const uint8_t* vram = reinterpret_cast<const uint8_t*>(g->video.vram);
	for (int i = 0; i < 128; ++i) {
		const uint16_t a0 = oam[i * 4], a1 = oam[i * 4 + 1], a2 = oam[i * 4 + 2];
		if ((a0 & 0x300) == 0x200 || (a0 & 0x300) == 0x300 || (a0 & 0x2000) || ((a0 >> 10) & 3) == 2) {
			continue;   // hidden, double size, 8 bits a pixel, or the sprite window
		}
		uint8_t w, h;
		spriteSize(a0, a1, w, h);
		int top = a0 & 0xFF, left = a1 & 0x1FF;
		if (top >= 160) top -= 256;
		if (left >= 240) left -= 512;
		// Palette banks 0 (shadows) to 2 are the leader's; the partner and the others use the next ones (VU in a dungeon
		// and on the ground): a partner walking into the column is not the hero.
		const int pal = a2 >> 12;
		if (!w || top >= 160 || top + h <= 0 || left + w <= x0 || left >= x1 || top + h <= y0 || top >= y1 ||
		    (bank < 0 ? pal >= 3 : pal != bank)) {
			continue;
		}
		Piece p;
		p.dx = left - ax;
		p.dy = top - ay;
		p.w = w;
		p.h = h;
		p.hflip = (a1 & 0x1000) != 0;
		p.vflip = (a1 & 0x2000) != 0;
		const int tile = a2 & 0x3FF, tilesPerRow = w / 8;
		p.tiles.resize(size_t(w) * h / 2);
		for (int ty = 0; ty < h / 8; ++ty) {
			for (int tx = 0; tx < tilesPerRow; ++tx) {
				const int n = tile + (oneD ? ty * tilesPerRow + tx : ty * 32 + tx);
				std::memcpy(&p.tiles[size_t(ty * tilesPerRow + tx) * 32], vram + 0x10000 + uint32_t(n & 0x3FF) * 32, 32);
			}
		}
		for (int c = 0; c < 16; ++c) {
			p.palette[c] = g->video.palette[256 + (a2 >> 12) * 16 + c];
		}
		look.pieces.push_back(std::move(p));
	}
	return look;
}

// In a dungeon the hero's column also catches the partner (body and shadow) when it walks past. The hero is drawn at the screen's
// middle: keep the body pieces centred within 8 pixels of it, and the flat pieces (shadows, 8 pixels high or less) centred under
// one of those bodies. Measured (VU): hero 16x32 at -8 or 32x32 at -11, partner 32x32 at -27 with its shadow at -15.
void keepOwnShadow(Look& look) {
	if (!gShadowFilter) {
		return;
	}
	std::vector<int> centres;
	for (const Piece& p : look.pieces) {
		if (p.h > 8 && std::abs(p.dx + p.w / 2) <= 8) {
			centres.push_back(p.dx + p.w / 2);
		}
	}
	if (centres.empty()) {
		return;
	}
	std::vector<Piece> keep;
	for (Piece& p : look.pieces) {
		const int c = p.dx + p.w / 2;
		bool ok = false;
		for (int bc : centres) {
			ok = ok || std::abs(c - bc) <= (p.h > 8 ? 0 : 5);
		}
		if (ok) {
			keep.push_back(std::move(p));
		}
	}
	look.pieces = std::move(keep);
}

uint32_t rgb32(uint16_t c) {
	const uint32_t r = (c & 31) * 255 / 31, gg = ((c >> 5) & 31) * 255 / 31, b = ((c >> 10) & 31) * 255 / 31;
	return 0xFF000000u | (b << 16) | (gg << 8) | r;
}

void drawLook(const Look& look, int ax, int ay, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	for (const Piece& p : look.pieces) {
		const int tilesPerRow = p.w / 8;
		if (p.tiles.size() < size_t(p.w) * p.h / 2) {
			continue;
		}
		for (int y = 0; y < p.h; ++y) {
			for (int x = 0; x < p.w; ++x) {
				const int sx = p.hflip ? p.w - 1 - x : x, sy = p.vflip ? p.h - 1 - y : y;
				const int tile = (sy / 8) * tilesPerRow + sx / 8;
				const uint8_t pair = p.tiles[size_t(tile) * 32 + (sy % 8) * 4 + (sx % 8) / 2];
				const int index = (sx & 1) ? pair >> 4 : pair & 15;
				if (!index) {
					continue;
				}
				const int px = ax + p.dx + x, py = ay + p.dy + y;
				if (px >= 0 && py >= 0 && px < int(width) && py < int(height)) {
					pixels[py * stride + px] = rgb32(p.palette[index]);
				}
			}
		}
	}
}

// The game's windows (messages, menus) are panels of one dark colour: with many of them on the picture, the
// hero is not walking free and the friends are not drawn (they would cover the text).  Colour measured in the lab.
bool windowOpen(const uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	if (!pixels || width < 240 || height < 160) {
		return false;
	}
	int n = 0;
	for (unsigned y = 0; y < 160; y += 2) {
		for (unsigned x = 0; x < 240; x += 2) {
			const uint32_t c = pixels[y * stride + x] & 0xFFFFFF;
			const int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
			if (std::abs(r - 33) < 6 && std::abs(g - 74) < 6 && std::abs(b - 107) < 6) {
				++n;
			}
		}
	}
	if (n > 400) {    // of 4800 sampled
		return true;
	}
	// The menus are see-through, in a frame of one bright colour (255, 115, 198) (VU, dungeon menu): a long straight
	// run of it is a window border (the pink flowers of the grass are a few pixels wide).
	for (unsigned y = 0; y < 160; ++y) {
		int run = 0;
		for (unsigned x = 0; x < 240; ++x) {
			const uint32_t c = pixels[y * stride + x] & 0xFFFFFF;
			const int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
			run = (std::abs(r - 255) < 8 && std::abs(g - 115) < 8 && std::abs(b - 198) < 8) ? run + 1 : 0;
			if (run >= 32) {
				return true;
			}
		}
	}
	return false;
}

// The centre of an actor's hitbox on the ground map, in pixels.
bool liveCentre(mCore* core, uint32_t a, int32_t& x, int32_t& y) {
	const int32_t x0 = int32_t(core->busRead32(core, a + kLiveBox0)), y0 = int32_t(core->busRead32(core, a + kLiveBox0 + 4));
	const int32_t x1 = int32_t(core->busRead32(core, a + kLiveBox1)), y1 = int32_t(core->busRead32(core, a + kLiveBox1 + 4));
	x = int32_t((int64_t(x0) + x1) >> 9);
	y = int32_t((int64_t(y0) + y1) >> 9);
	return x > -4096 && x < 4096 && y > -4096 && y < 4096 && x1 >= x0 && y1 >= y0;
}

// Reads the hero: false when neither a dungeon with a leader nor the ground can be read.
bool readMe(mCore* core, Where& w) {
	const uint32_t d = core->busRead32(core, kGDungeon);
	if (d) {
		if (!inEwram(d + 0x1CEDC - 4)) {
			return false;
		}
		for (int i = 0; i < 4; ++i) {
			const uint32_t e = d + kDunTeam + i * kEntitySize;
			const uint32_t info = core->busRead32(core, e + 0x70);
			if (core->busRead32(core, e) != 1 || !inEwram(info) || !core->busRead8(core, info + 7)) {
				continue;   // not a Pokemon, or not the leader
			}
			w.inDungeon = true;
			w.dungeonId = core->busRead8(core, d + kDunLocation);
			w.floor = core->busRead8(core, d + kDunLocation + 1);
			w.x = int32_t(core->busRead32(core, e + 0xC)) >> 8;
			w.y = int32_t(core->busRead32(core, e + 0x10)) >> 8;
			// The partner: the first other team member on the floor.
			for (int k = 0; k < 4; ++k) {
				const uint32_t pe = d + kDunTeam + k * kEntitySize;
				const uint32_t pi = core->busRead32(core, pe + 0x70);
				if (k == i || core->busRead32(core, pe) != 1 || !inEwram(pi) || core->busRead8(core, pi + kInfoNotTeam)) {
					continue;
				}
				w.mate = true;
				w.mx = int32_t(core->busRead32(core, pe + 0xC)) >> 8;
				w.my = int32_t(core->busRead32(core, pe + 0x10)) >> 8;
				break;
			}
			return true;
		}
		return false;
	}
	w.inDungeon = false;
	// On the ground, the map id travels in the dungeon id and floor bytes: friends are drawn on the same map only.
	const uint16_t map = core->busRead16(core, kGroundMap);
	w.dungeonId = uint8_t(map & 0xFF);
	w.floor = uint8_t(map >> 8);
	w.cx = int32_t(core->busRead32(core, kGroundX));
	w.cy = int32_t(core->busRead32(core, kGroundY));
	w.x = w.cx + 122;   // if the actors cannot be read: the hero is in the middle
	w.y = w.cy + 92;
	const uint32_t lives = core->busRead32(core, kGroundLives);
	if (inEwram(lives) && inEwram(lives + kLiveSize * kLiveCount)) {
		int32_t hx, hy;
		const uint32_t hero = lives;   // array[0]
		if (liveCentre(core, hero, hx, hy) && core->busRead16(core, hero + kLiveId) == 0) {
			w.x = hx;
			w.y = hy;
			// The partner who follows the hero: array[1] or [2], a "partner" kind.
			for (int k = 1; k <= 2; ++k) {
				const uint32_t a = lives + kLiveSize * k;
				const int16_t kind = int16_t(core->busRead16(core, a + kLiveKind));
				int32_t px, py;
				if (kind >= 6 && kind <= 9 && int16_t(core->busRead16(core, a + kLiveId)) == k && core->busRead16(core, a + kLiveSpecies) &&
				    liveCentre(core, a, px, py)) {
					w.mate = true;
					w.mx = px;
					w.my = py;
					break;
				}
			}
			// Courtyard of the base (day 2): the partner is a scripted NPC (kind 34 in slot 3, VU), not slot 1 or 2.
			for (int k = 3; k < kLiveCount && !w.mate; ++k) {
				const uint32_t a = lives + kLiveSize * k;
				int32_t px, py;
				if (int16_t(core->busRead16(core, a + kLiveKind)) == kLiveScriptedMate && int16_t(core->busRead16(core, a + kLiveId)) == k &&
				    core->busRead16(core, a + kLiveSpecies) && core->busRead16(core, a + kLiveSpecies) != core->busRead16(core, hero + kLiveSpecies) &&
				    liveCentre(core, a, px, py)) {
					w.mate = true;
					w.mx = px;
					w.my = py;
				}
			}
		}
	}
	return true;
}

// The floor's seed: when a run starts (the Dungeon is new, or its pre-seed changed), the pre-seed state is
// replaced by one derived from the host's seed and the dungeon, so every floor of the run follows the same chain for
// everybody.  RunDungeon sets it, then loads for many frames before the first GenerateDungeonRNGSeed; the next
// floors just go on along the chain.
void imposeSeed(mCore* core, const Where& me, uint32_t seed) {
	const uint32_t d = core->busRead32(core, kGDungeon);
	if (!d || !seed || !me.inDungeon) {
		m.lastDungeon = 0;
		return;
	}
	const uint32_t pre = core->busRead32(core, d + kDunPreseed);
	if (d != m.lastDungeon || pre != m.lastPre) {
		m.lastDungeon = d;
		m.lastPre = pre;
		core->busWrite32(core, kPreseedState, (1 | floorSeed(seed, me.dungeonId)) & 0xFFFFFF);
		++m.seedApplied;
	}
}

// ---- Shared enemies.  On the same plan the first enemies are the same, with the same spawnGenID.  Each game keeps
// its own turns; only the enemies' state travels: a K.O. anywhere takes the enemy off every floor (with the
// experience the K.O. gave, for each team), a hit lowers its HP everywhere (the lowest wins).  Emulation thread.
bool inDead(const Foe& f) {
	for (const Foe& d : m.dead) {
		if (d.gen == f.gen && d.species == f.species) {
			return true;
		}
	}
	return false;
}

void addDead(const Foe& f) {
	if (inDead(f)) {
		return;
	}
	if (int(m.dead.size()) >= kMaxDead) {
		m.dead.erase(m.dead.begin());
	}
	m.dead.push_back(f);
	m.posDirty = true;
}

void followFoes(mCore* core, const Where& me) {
	const uint32_t d = core->busRead32(core, kGDungeon);
	std::lock_guard<std::mutex> g(m.lock);
	if (!d || !me.inDungeon) {
		m.foeScene = -1;
		m.foes.clear();
		m.dead.clear();
		m.pending.clear();
		m.leaderInfo = 0;
		return;
	}
	const int scene = me.dungeonId | (me.floor << 8);
	if (scene != m.foeScene) {
		m.foeScene = scene;
		m.foes.clear();
		m.dead.clear();
		m.pending.clear();
	}
	std::vector<LocalFoe> now;
	for (int k = 0; k < kMaxFoes; ++k) {
		const uint32_t e = d + kDunWild + k * kEntitySize;
		const uint32_t info = core->busRead32(core, e + 0x70);
		if (core->busRead32(core, e) != 1 || !inEwram(info) || !core->busRead8(core, info + kInfoNotTeam)) {
			continue;
		}
		LocalFoe f;
		f.f.gen = core->busRead16(core, e + kEntGenId);
		f.f.species = core->busRead16(core, info + 2);
		f.f.hp = int16_t(core->busRead16(core, info + kInfoHp));
		f.ent = e;
		f.info = info;
		f.x = int32_t(core->busRead32(core, e + 0xC));
		f.y = int32_t(core->busRead32(core, e + 0x10));
		f.stillSince = m.frames;
		for (const LocalFoe& o : m.foes) {
			if (o.f.gen == f.f.gen && o.f.species == f.f.species) {
				f.stillSince = (o.x == f.x && o.y == f.y && o.f.hp == f.f.hp) ? o.stillSince : m.frames;
				break;
			}
		}
		if (f.f.hp != 0) {
			now.push_back(f);
		}
	}
	for (const LocalFoe& o : m.foes) {
		bool still = o.gone;
		for (const LocalFoe& f : now) {
			still = still || (f.f.gen == o.f.gen && f.f.species == o.f.species);
		}
		if (!still && !inDead(o.f)) {
			Pending p;
			p.f = o.f;
			p.frame = m.frames;
			m.pending.push_back(p);
		}
	}
	if (now.size() != m.foes.size()) {
		m.posDirty = true;
	}
	for (size_t i = 0; i < now.size() && i < m.foes.size(); ++i) {
		if (now[i].f.hp != m.foes[i].f.hp) {
			m.posDirty = true;
		}
	}
	m.foes.swap(now);
	// The experience our leader gets for a K.O. here (a moment after it) goes with it to the others.
	uint32_t leaderInfo = 0;
	for (int k = 0; k < 4; ++k) {
		const uint32_t e = d + kDunTeam + k * kEntitySize;
		const uint32_t info = core->busRead32(core, e + 0x70);
		if (core->busRead32(core, e) == 1 && inEwram(info) && core->busRead8(core, info + 7)) {
			leaderInfo = info;
		}
	}
	// The game's K.O.s first land in the pending experience.
	const uint32_t xp = leaderInfo ? core->busRead32(core, leaderInfo + kInfoExp) + core->busRead32(core, leaderInfo + kInfoExpPending) : 0;
	if (leaderInfo && leaderInfo == m.leaderInfo && xp > m.leaderExp) {
		for (Pending& p : m.pending) {
			if (!p.hasExp) {
				p.f.exp = uint16_t(std::min<uint32_t>(xp - m.leaderExp, 0xFFFF));
				p.hasExp = true;
				break;
			}
		}
	}
	m.leaderInfo = leaderInfo;
	m.leaderExp = xp;
	for (size_t i = 0; i < m.pending.size();) {
		if (m.pending[i].hasExp || m.frames - m.pending[i].frame > 360) {
			addDead(m.pending[i].f);
			m.pending.erase(m.pending.begin() + i);
		} else {
			++i;
		}
	}
}

// Another player's K.O.: the enemy leaves our floor the way the game frees an entity (type 0, invisible, off its
// tile), and our team gets the experience.  Only once the enemy has been still for a moment (not mid-move here).
void applyFriendsFoes(mCore* core, const Where& me) {
	const uint32_t d = core->busRead32(core, kGDungeon);
	std::lock_guard<std::mutex> g(m.lock);
	if (!d || !me.inDungeon || m.foeScene < 0) {
		return;
	}
	for (const Friend& fr : m.friends) {
		if (!fr.present || !fr.where.inDungeon || fr.where.dungeonId != me.dungeonId || fr.where.floor != me.floor) {
			continue;
		}
		for (LocalFoe& f : m.foes) {
			if (f.gone || m.frames - f.stillSince < 10) {
				continue;
			}
			const Foe* gone = nullptr;
			for (const Foe& x : fr.dead) {
				if (x.gen == f.f.gen && x.species == f.f.species) {
					gone = &x;
				}
			}
			if (gone) {
				const Foe x = *gone;
				const int tx = int16_t(core->busRead16(core, f.ent + 4)), ty = int16_t(core->busRead16(core, f.ent + 6));
				if (tx >= 0 && tx < 56 && ty >= 0 && ty < 32) {
					const uint32_t tile = core->busRead32(core, d + kDunTilePtrs + (ty * 56 + tx) * 4);
					if (inEwram(tile) && core->busRead32(core, tile + 0x10) == f.ent) {
						core->busWrite32(core, tile + 0x10, 0);
					}
				}
				core->busWrite16(core, f.info + kInfoHp, 0);
				core->busWrite8(core, f.ent + kEntVisible, 0);
				core->busWrite32(core, f.ent, 0);
				for (int k = 0; k < 4 && x.exp; ++k) {
					const uint32_t e = d + kDunTeam + k * kEntitySize;
					const uint32_t info = core->busRead32(core, e + 0x70);
					if (core->busRead32(core, e) != 1 || !inEwram(info) || core->busRead8(core, info + kInfoNotTeam) || core->busRead8(core, info + kInfoLevel) >= 100) {
						continue;
					}
					// As AddExpPoints does: the game's next end of action pass adds it and plays the level up.
					core->busWrite32(core, info + kInfoExpPending, core->busRead32(core, info + kInfoExpPending) + x.exp);
					core->busWrite8(core, d + kDunExpFlag, 1);
					if (info == m.leaderInfo) {
						m.leaderExp += x.exp;   // not a K.O. of ours
					}
				}
				f.gone = true;
				addDead(x);
				++m.sharedKos;
				m.sharedExp += x.exp;
				continue;
			}
			for (const Foe& o : fr.foes) {
				if (o.gen == f.f.gen && o.species == f.f.species && o.hp > 0 && o.hp < f.f.hp) {
					core->busWrite16(core, f.info + kInfoHp, uint16_t(o.hp));
					f.f.hp = o.hp;
					++m.hpSyncs;
				}
			}
		}
	}
}

// ---- the wire (version 2): u8 version, u8 flags (1 dungeon, 2 look follows, 4 partner's look follows, 8 partner
// there), u8 dungeon, u8 floor, s32 x, s32 y, u32 host seed, s32 partner x, s32 partner y, u8 name length, the name,
// the looks: u8 pieces, each s16 dx, s16 dy, u8 w, u8 h, u8 flags (1 hflip, 2 vflip), 16 colours, the tiles; then
// u8 enemies alive, u8 fallen, (u16 gen, u16 species, s16 hp) each, (u16 gen, u16 species, u16 exp) each.
void put(std::string& s, const void* p, size_t n) { s.append(static_cast<const char*>(p), n); }
template <class T> void putv(std::string& s, T v) { put(s, &v, sizeof(v)); }

void putLook(std::string& s, const Look& look) {
	putv<uint8_t>(s, uint8_t(look.pieces.size()));
	for (const Piece& p : look.pieces) {
		putv<int16_t>(s, int16_t(p.dx));
		putv<int16_t>(s, int16_t(p.dy));
		putv<uint8_t>(s, p.w);
		putv<uint8_t>(s, p.h);
		putv<uint8_t>(s, uint8_t((p.hflip ? 1 : 0) | (p.vflip ? 2 : 0)));
		put(s, p.palette, 32);
		put(s, p.tiles.data(), p.tiles.size());
	}
}

std::string encode(const Where& w, const std::string& name, const Look* look, const Look* mateLook, const std::vector<LocalFoe>& foes,
                   const std::vector<Foe>& dead) {
	std::string s;
	putv<uint8_t>(s, 2);
	putv<uint8_t>(s, uint8_t((w.inDungeon ? 1 : 0) | (look ? 2 : 0) | (mateLook ? 4 : 0) | (w.mate ? 8 : 0)));
	putv<uint8_t>(s, w.dungeonId);
	putv<uint8_t>(s, w.floor);
	putv<int32_t>(s, w.x);
	putv<int32_t>(s, w.y);
	putv<uint32_t>(s, w.hostSeed);
	putv<int32_t>(s, w.mx);
	putv<int32_t>(s, w.my);
	const size_t n = std::min<size_t>(name.size(), 15);
	putv<uint8_t>(s, uint8_t(n));
	put(s, name.data(), n);
	if (look) {
		putLook(s, *look);
	}
	if (mateLook) {
		putLook(s, *mateLook);
	}
	uint8_t alive = 0;
	for (const LocalFoe& f : foes) {
		alive += (!f.gone && alive < kMaxFoes) ? 1 : 0;
	}
	putv<uint8_t>(s, alive);
	putv<uint8_t>(s, uint8_t(std::min<size_t>(dead.size(), kMaxDead)));
	uint8_t put1 = 0;
	for (const LocalFoe& f : foes) {
		if (f.gone || put1 >= alive) {
			continue;
		}
		putv<uint16_t>(s, f.f.gen);
		putv<uint16_t>(s, f.f.species);
		putv<int16_t>(s, f.f.hp);
		++put1;
	}
	for (size_t i = 0; i < dead.size() && i < size_t(kMaxDead); ++i) {
		putv<uint16_t>(s, dead[i].gen);
		putv<uint16_t>(s, dead[i].species);
		putv<uint16_t>(s, dead[i].exp);
	}
	return s;
}

struct Reader {
	const std::string& s;
	size_t at = 0;
	bool bad = false;
	template <class T> T get() {
		T v{};
		if (at + sizeof(T) > s.size()) {
			bad = true;
			return v;
		}
		memcpy(&v, s.data() + at, sizeof(T));
		at += sizeof(T);
		return v;
	}
	void bytes(void* d, size_t n) {
		if (at + n > s.size()) {
			bad = true;
			return;
		}
		memcpy(d, s.data() + at, n);
		at += n;
	}
};

}   // namespace

bool isRed(mCore* core) {
	if (!m.checked) {
		m.checked = true;
		char code[5] = {};
		for (int i = 0; i < 4; ++i) {
			code[i] = char(core->busRead8(core, 0x080000AC + i));
		}
		m.red = core->platform(core) == mPLATFORM_GBA && std::strcmp(code, "B24P") == 0;
	}
	return m.red;
}

void configure(const std::string& name, bool host) {
	std::lock_guard<std::mutex> g(m.lock);
	m.name = name;
	m.host = host;
	m.configured = true;
	m.hostSeed = host ? newSeed() : 0;
}

void linkChanged(bool up) {
	std::lock_guard<std::mutex> g(m.lock);
	m.linkUp = up;
	if (!up) {
		for (Friend& f : m.friends) {
			f = Friend();
		}
		if (!m.host) {
			m.hostSeed = 0;
		}
	}
}

void resend() {
	std::lock_guard<std::mutex> g(m.lock);
	m.lookDirty = true;
	m.posDirty = true;
}

void left(int seat) {
	if (seat < 0 || seat >= 8) {
		return;
	}
	std::lock_guard<std::mutex> g(m.lock);
	m.friends[seat] = Friend();
}

bool getLook(Reader& r, Look& look) {
	const uint8_t pieces = std::min<uint8_t>(r.get<uint8_t>(), 8);
	for (int i = 0; i < pieces && !r.bad; ++i) {
		Piece p;
		p.dx = r.get<int16_t>();
		p.dy = r.get<int16_t>();
		p.w = r.get<uint8_t>();
		p.h = r.get<uint8_t>();
		const uint8_t f = r.get<uint8_t>();
		p.hflip = (f & 1) != 0;
		p.vflip = (f & 2) != 0;
		r.bytes(p.palette, 32);
		if (p.w > 64 || p.h > 64 || (p.w % 8) || (p.h % 8)) {
			r.bad = true;
			break;
		}
		p.tiles.resize(size_t(p.w) * p.h / 2);
		r.bytes(p.tiles.data(), p.tiles.size());
		look.pieces.push_back(std::move(p));
	}
	return !r.bad;
}

void receive(int seat, const std::string& data) {
	if (seat < 0 || seat >= 8) {
		return;
	}
	Reader r{ data };
	if (r.get<uint8_t>() != 2) {
		return;
	}
	const uint8_t flags = r.get<uint8_t>();
	Where w;
	w.inDungeon = (flags & 1) != 0;
	w.mate = (flags & 8) != 0;
	w.dungeonId = r.get<uint8_t>();
	w.floor = r.get<uint8_t>();
	w.x = r.get<int32_t>();
	w.y = r.get<int32_t>();
	w.hostSeed = r.get<uint32_t>();
	w.mx = r.get<int32_t>();
	w.my = r.get<int32_t>();
	const uint8_t n = std::min<uint8_t>(r.get<uint8_t>(), 15);
	std::string name(n, ' ');
	r.bytes(&name[0], n);
	Look look, mateLook;
	if ((flags & 2) && !getLook(r, look)) {
		return;
	}
	if ((flags & 4) && !getLook(r, mateLook)) {
		return;
	}
	const uint8_t alive = r.get<uint8_t>(), fallen = r.get<uint8_t>();
	if (alive > kMaxFoes || fallen > kMaxDead) {
		return;
	}
	std::vector<Foe> foes, dead;
	for (int i = 0; i < alive; ++i) {
		Foe f;
		f.gen = r.get<uint16_t>();
		f.species = r.get<uint16_t>();
		f.hp = r.get<int16_t>();
		foes.push_back(f);
	}
	for (int i = 0; i < fallen; ++i) {
		Foe f;
		f.gen = r.get<uint16_t>();
		f.species = r.get<uint16_t>();
		f.exp = r.get<uint16_t>();
		dead.push_back(f);
	}
	if (r.bad) {
		return;
	}
	std::lock_guard<std::mutex> g(m.lock);
	Friend& f = m.friends[seat];
	f.present = true;
	f.where = w;
	f.name = name;
	if (flags & 2) {
		f.look = std::move(look);
	}
	if (flags & 4) {
		f.mateLook = std::move(mateLook);
	}
	f.foes.swap(foes);
	f.dead.swap(dead);
	if (seat == 0 && !m.host && w.hostSeed) {
		m.hostSeed = w.hostSeed;   // the host's seed
	}
}

bool outgoing(std::string& blob) {
	std::lock_guard<std::mutex> g(m.lock);
	if (!m.configured || !m.mineOk) {
		return false;
	}
	const auto now = std::chrono::steady_clock::now();
	// 30 messages a second at most: the network thread asks every few milliseconds and the hero's look changes with
	// each step of its animation: without this limit the lab measured over 100 000 messages in a minute, and a friend
	// whose data stayed stale.
	if (now - m.lastSent < std::chrono::milliseconds(33)) {
		return false;
	}
	if (!m.posDirty && !m.lookDirty && now - m.lastSent < std::chrono::seconds(1)) {
		return false;
	}
	Where w = m.mine;
	w.hostSeed = m.host ? m.hostSeed : 0;
	const bool withLook = m.lookDirty && !m.myLook.pieces.empty();
	const bool withMate = m.lookDirty && w.mate && !m.myMateLook.pieces.empty();
	blob = encode(w, m.name, withLook ? &m.myLook : nullptr, withMate ? &m.myMateLook : nullptr, m.foes, m.dead);
	if (blob.size() > kMaxBlob) {
		blob = encode(w, m.name, nullptr, nullptr, m.foes, m.dead);
	}
	m.posDirty = false;
	if (withLook) {
		m.lookDirty = false;
	}
	m.lastSent = now;
	return true;
}

void frame(mCore* core, uint32_t* pixels, unsigned width, unsigned height, unsigned stride) {
	if (!isRed(core)) {
		return;
	}
	Where me;
	const bool ok = readMe(core, me);
	// The host's seed changes when its run ends: the next run is another set of floors.
	{
		std::lock_guard<std::mutex> g(m.lock);
		// The host draws a new seed once nobody (neither itself nor a friend) is in a dungeon any more: every new entry is
		// another set of floors, the same for those who enter while somebody is inside (a joiner who goes in first keeps the
		// seed the host announced; the host takes it on entering).
		bool anyIn = ok && me.inDungeon;
		for (const Friend& f : m.friends) {
			anyIn = anyIn || (f.present && f.where.inDungeon);
		}
		if (m.host && m.wasInDungeon && !anyIn) {
			m.hostSeed = newSeed();
			m.posDirty = true;
		}
		m.wasInDungeon = anyIn;
	}
	uint32_t seed = 0;
	bool anyFriend = false;
	{
		std::lock_guard<std::mutex> g(m.lock);
		if (m.labSeed) {
			seed = m.labSeedValue;
		} else if (m.linkUp) {
			for (const Friend& f : m.friends) {
				anyFriend = anyFriend || f.present;
			}
			// The host imposes its seed once somebody is there; a joiner, the host's once it has heard it.
			seed = (m.host ? anyFriend : m.friends[0].present) ? m.hostSeed : 0;
		}
	}
	if (seed && !core->busRead32(core, kGDungeon)) {
		// The game draws the run's seed (Dungeon+0x67C) from its ground generator (LCG x * 0x5D588B65 + 1, VU: 6 draws a frame) when it creates
		// the Dungeon, and generates the first floor in the same few frames. Holding the generator at a value drawn from the host's seed,
		// every frame including those of the transition, makes the first floor the same everywhere and new for each new host seed.
		core->busWrite32(core, kGroundRng, floorSeed(seed, 0xD5) | 1);
	}
	if (!ok) {
		std::lock_guard<std::mutex> g(m.lock);
		m.mineOk = false;
		return;
	}
	imposeSeed(core, me, seed);
	followFoes(core, me);
	applyFriendsFoes(core, me);
	const bool shown = windowOpen(pixels, width, height, stride);
	// The hero's look: the pieces drawn in the screen's middle column, taken again every few frames (the walk
	// animation changes the tiles), sent when it differs.
	Look now, mateNow;
	const bool recapture = ++m.frames % 4 == 0;
	if (recapture) {
		if (me.inDungeon) {
			now = capture(core, 112, 132);
			keepOwnShadow(now);
			if (me.mate) {
				// The partner is drawn with palette bank 3, where its pixels are relative to the hero (VU).
				const int sx = 120 + me.mx - me.x, sy = 80 + me.my - me.y;
				mateNow = capture(core, sx - 8, sx + 8, sy - 24, sy + 8, 3, sx, sy);
			}
		} else {
			// On the ground the camera does not always follow the hero (small maps): look for him and for the partner
			// where the actors' positions put them on the screen.
			const int hx = me.x - me.cx + kAnchorDx, hy = me.y - me.cy + kAnchorDy;
			now = capture(core, hx - 8, hx + 12, hy - 28, hy + 20, -1, hx, hy);
			if (me.mate) {
				const int sx = me.mx - me.cx + kAnchorDx, sy = me.my - me.cy + kAnchorDy;
				mateNow = capture(core, sx - 10, sx + 12, sy - 28, sy + 20, 3, sx, sy);
			}
		}
	}
	{
		std::lock_guard<std::mutex> g(m.lock);
		m.mineOk = true;
		m.free = !shown;
		if (me.x != m.mine.x || me.y != m.mine.y || me.floor != m.mine.floor || me.dungeonId != m.mine.dungeonId ||
		    me.inDungeon != m.mine.inDungeon) {
			m.posDirty = true;
		}
		m.mine = me;
		if (recapture && !shown && !now.pieces.empty() && !(now == m.myLook)) {
			m.myLook = std::move(now);
			m.lookDirty = true;
		}
		if (recapture && !shown && !mateNow.pieces.empty() && !(mateNow == m.myMateLook)) {
			m.myMateLook = std::move(mateNow);
			m.lookDirty = true;
		}
	}
	if (!pixels || width < 240 || height < 160 || shown) {
		return;
	}
	std::lock_guard<std::mutex> g(m.lock);
	if (m.ghost) {
		drawLook(m.ghostLook, 120 + m.ghostDx, 80 + m.ghostDy, pixels, width, height, stride);
	}
	if (!m.linkUp) {
		return;
	}
	for (const Friend& f : m.friends) {
		// Only a friend in the same place: the same dungeon and floor, or both on the ground.
		if (!f.present || f.where.inDungeon != me.inDungeon || f.where.dungeonId != me.dungeonId || f.where.floor != me.floor) {
			continue;
		}
		// The friend's anchor on my screen: in a dungeon my camera is on my hero (120, 80); on the ground it is the map
		// scroll, which does not always follow the hero.
		int ax, ay, mx, my;
		if (me.inDungeon) {
			ax = 120 + f.where.x - me.x;
			ay = 80 + f.where.y - me.y;
			mx = 120 + f.where.mx - me.x;
			my = 80 + f.where.my - me.y;
		} else {
			ax = f.where.x - me.cx + kAnchorDx;
			ay = f.where.y - me.cy + kAnchorDy;
			mx = f.where.mx - me.cx + kAnchorDx;
			my = f.where.my - me.cy + kAnchorDy;
		}
		if (f.where.mate) {
			drawLook(f.mateLook, mx, my, pixels, width, height, stride);
		}
		drawLook(f.look, ax, ay, pixels, width, height, stride);
		if (drawText && !f.name.empty()) {
			drawText(ax - int(f.name.size()) * 3, ay - 28, f.name);
		}
	}
}

bool lab(mCore* core, const std::string& op, std::istringstream& args, std::vector<std::string>& out) {
	if (op == "pmd") {
		Where w;
		const bool ok = isRed(core) && readMe(core, w);
		const uint32_t d = core->busRead32(core, kGDungeon);
		int friends = 0;
		bool free;
		uint32_t hs;
		{
			std::lock_guard<std::mutex> g(m.lock);
			for (const Friend& f : m.friends) {
				friends += f.present;
			}
			free = m.free;
			hs = m.hostSeed;
		}
		char buf[400];
		snprintf(buf, sizeof(buf),
		         "pmd red=%d ok=%d dun=%d id=%d floor=%d xy=%d,%d free=%d friends=%d host=%d hostseed=%x applied=%d preseed=%x dseed=%x mate=%d,%d,%d foes=%d dead=%d kos=%u xp=%u hpsync=%u", isRed(core),
		         ok, w.inDungeon, w.dungeonId, w.floor, w.x, w.y, free, friends, int(m.host), hs, m.seedApplied, core->busRead32(core, kPreseedState),
		         d ? core->busRead32(core, d + kDunSeed) : 0, w.mate, w.mx, w.my, int(m.foes.size()), int(m.dead.size()), m.sharedKos,
		         m.sharedExp, m.hpSyncs);
		out.push_back(buf);
		std::lock_guard<std::mutex> g(m.lock);
		for (int i = 0; i < 8; ++i) {
			const Friend& f = m.friends[i];
			if (!f.present) {
				continue;
			}
			snprintf(buf, sizeof(buf), "ami %d %s dun=%d id=%d floor=%d xy=%d,%d look=%d mate=%d,%d,%d matelook=%d foes=%d dead=%d", i, f.name.c_str(),
			         f.where.inDungeon, f.where.dungeonId, f.where.floor, f.where.x, f.where.y, int(f.look.pieces.size()), f.where.mate, f.where.mx,
			         f.where.my, int(f.mateLook.pieces.size()), int(f.foes.size()), int(f.dead.size()));
			out.push_back(buf);
		}
		snprintf(buf, sizeof(buf), "moi look=%d matelook=%d mine=%d,%d,%d ok=%d cam=%d,%d any=%d host=%d", int(m.myLook.pieces.size()),
		         int(m.myMateLook.pieces.size()), m.mine.inDungeon, m.mine.x, m.mine.y, int(m.mineOk), m.mine.cx, m.mine.cy, int(m.wasInDungeon), int(m.host));
		out.push_back(buf);
		std::string pcs = "moipieces";
		for (const Piece& p : m.myLook.pieces) {
			pcs += " " + std::to_string(p.w) + "x" + std::to_string(p.h) + "@" + std::to_string(p.dx) + "," + std::to_string(p.dy);
		}
		out.push_back(pcs);
	} else if (op == "pmdseed") {
		uint32_t s = 0;
		args >> std::hex >> s;
		std::lock_guard<std::mutex> g(m.lock);
		m.labSeed = s != 0;
		m.labSeedValue = s;
		m.lastDungeon = 0;   // the lab loads states: forget the run seen
		m.seedApplied = 0;
		out.push_back("pmdseed");
	} else if (op == "pmdshadow") {
		int v = 1;
		args >> v;
		gShadowFilter = v != 0;
		out.push_back(std::string("pmdshadow ") + (gShadowFilter ? "1" : "0"));
	} else if (op == "pmdcapture") {
		int x0 = 112, x1 = 132;
		args >> x0 >> x1;
		Look l = capture(core, x0, x1);
		std::lock_guard<std::mutex> g(m.lock);
		m.ghostLook = std::move(l);
		out.push_back("pmdcapture pieces=" + std::to_string(m.ghostLook.pieces.size()));
	} else if (op == "pmdghost") {
		std::lock_guard<std::mutex> g(m.lock);
		args >> m.ghostDx >> m.ghostDy;
		m.ghost = true;
	} else if (op == "pmdoff") {
		std::lock_guard<std::mutex> g(m.lock);
		m.ghost = false;
	} else {
		return false;
	}
	return true;
}

}   // namespace PmdRed
