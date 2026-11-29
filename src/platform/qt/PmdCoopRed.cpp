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
constexpr uint32_t kPreseedState = 0x0203D5D4;    // gDungeonRngPreseedState (u32)                     VU
constexpr uint32_t kGroundX = 0x0201BC24;         // the hero in the base / village: pixel x (s32)     VU
constexpr uint32_t kGroundY = 0x0201BC28;         // and y                                             VU
// Offsets in the Dungeon (pmd-red's layout, the same in the EU ROM).
constexpr uint32_t kDunLocation = 0x1C570;        // u8 dungeon id, u8 floor                           VU
constexpr uint32_t kDunPreseed = 0x644 + 0x38;    // unk644.prngPreseed23Bit (u32)                     VU
constexpr uint32_t kDunSeed = 0x644 + 0x3C;       // unk644.unk3C, the floor's seed                    VU
constexpr uint32_t kDunTeam = 0x1381C;            // Entity teamPokemonEntities[4], 0x74 each          VU
constexpr uint32_t kEntitySize = 0x74;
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
struct Look {
	std::vector<Piece> pieces;
	bool operator==(const Look& o) const { return pieces == o.pieces; }
};

// Where a player is.
struct Where {
	bool inDungeon = false;
	uint8_t dungeonId = 0xFF, floor = 0;
	int32_t x = 0, y = 0;     // pixels: in a dungeon the entity's (pixelPos >> 8), on the ground the hero's
	uint32_t hostSeed = 0;
};

struct Friend {
	bool present = false;
	Where where;
	Look look;
	std::string name;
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
	Look myLook;
	bool lookDirty = true, posDirty = false;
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
Look capture(mCore* core, int x0, int x1) {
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
		if (!w || top >= 160 || top + h <= 0 || left + w <= x0 || left >= x1 || (a2 >> 12) >= 3) {
			continue;
		}
		Piece p;
		p.dx = left - 120;
		p.dy = top - 80;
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
	return n > 400;   // of 4800 sampled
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
			return true;
		}
		return false;
	}
	w.inDungeon = false;
	w.dungeonId = 0xFF;   // the ground map is not read yet: see docs/pmd/rouge.md
	w.floor = 0;
	w.x = int32_t(core->busRead32(core, kGroundX));
	w.y = int32_t(core->busRead32(core, kGroundY));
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

// ---- the wire: u8 version, u8 flags (1 dungeon, 2 look follows), u8 dungeon, u8 floor, s32 x, s32 y, u32 host seed,
// u8 name length, the name, then the look: u8 pieces, each s16 dx, s16 dy, u8 w, u8 h, u8 flags (1 hflip, 2 vflip),
// 16 colours, the tiles.
void put(std::string& s, const void* p, size_t n) { s.append(static_cast<const char*>(p), n); }
template <class T> void putv(std::string& s, T v) { put(s, &v, sizeof(v)); }

std::string encode(const Where& w, const std::string& name, const Look* look) {
	std::string s;
	putv<uint8_t>(s, 1);
	putv<uint8_t>(s, uint8_t((w.inDungeon ? 1 : 0) | (look ? 2 : 0)));
	putv<uint8_t>(s, w.dungeonId);
	putv<uint8_t>(s, w.floor);
	putv<int32_t>(s, w.x);
	putv<int32_t>(s, w.y);
	putv<uint32_t>(s, w.hostSeed);
	const size_t n = std::min<size_t>(name.size(), 15);
	putv<uint8_t>(s, uint8_t(n));
	put(s, name.data(), n);
	if (look) {
		putv<uint8_t>(s, uint8_t(look->pieces.size()));
		for (const Piece& p : look->pieces) {
			putv<int16_t>(s, int16_t(p.dx));
			putv<int16_t>(s, int16_t(p.dy));
			putv<uint8_t>(s, p.w);
			putv<uint8_t>(s, p.h);
			putv<uint8_t>(s, uint8_t((p.hflip ? 1 : 0) | (p.vflip ? 2 : 0)));
			put(s, p.palette, 32);
			put(s, p.tiles.data(), p.tiles.size());
		}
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

void receive(int seat, const std::string& data) {
	if (seat < 0 || seat >= 8) {
		return;
	}
	Reader r{ data };
	if (r.get<uint8_t>() != 1) {
		return;
	}
	const uint8_t flags = r.get<uint8_t>();
	Where w;
	w.inDungeon = (flags & 1) != 0;
	w.dungeonId = r.get<uint8_t>();
	w.floor = r.get<uint8_t>();
	w.x = r.get<int32_t>();
	w.y = r.get<int32_t>();
	w.hostSeed = r.get<uint32_t>();
	const uint8_t n = std::min<uint8_t>(r.get<uint8_t>(), 15);
	std::string name(n, ' ');
	r.bytes(&name[0], n);
	Look look;
	if (flags & 2) {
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
	if (!m.posDirty && !m.lookDirty && now - m.lastSent < std::chrono::seconds(1)) {
		return false;
	}
	Where w = m.mine;
	w.hostSeed = m.host ? m.hostSeed : 0;
	const bool withLook = m.lookDirty && !m.myLook.pieces.empty();
	blob = encode(w, m.name, withLook ? &m.myLook : nullptr);
	if (blob.size() > kMaxBlob) {
		blob = encode(w, m.name, nullptr);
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
	if (ok) {
		std::lock_guard<std::mutex> g(m.lock);
		if (m.host && m.wasInDungeon && !me.inDungeon) {
			m.hostSeed = newSeed();
			m.posDirty = true;
		}
	}
	m.wasInDungeon = ok && me.inDungeon;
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
	if (!ok) {
		std::lock_guard<std::mutex> g(m.lock);
		m.mineOk = false;
		return;
	}
	imposeSeed(core, me, seed);
	const bool shown = windowOpen(pixels, width, height, stride);
	// The hero's look: the pieces drawn in the screen's middle column, taken again every few frames (the walk
	// animation changes the tiles), sent when it differs.
	Look now;
	const bool recapture = ++m.frames % 4 == 0;
	if (recapture) {
		now = capture(core, 112, 132);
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
		const int dx = f.where.x - me.x, dy = f.where.y - me.y;
		drawLook(f.look, 120 + dx, 80 + dy, pixels, width, height, stride);
		if (drawText && !f.name.empty()) {
			drawText(120 + dx - int(f.name.size()) * 3, 80 + dy - 28, f.name);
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
		char buf[260];
		snprintf(buf, sizeof(buf),
		         "pmd red=%d ok=%d dun=%d id=%d floor=%d xy=%d,%d free=%d friends=%d host=%d hostseed=%x applied=%d preseed=%x dseed=%x", isRed(core),
		         ok, w.inDungeon, w.dungeonId, w.floor, w.x, w.y, free, friends, int(m.host), hs, m.seedApplied, core->busRead32(core, kPreseedState),
		         d ? core->busRead32(core, d + kDunSeed) : 0);
		out.push_back(buf);
	} else if (op == "pmdseed") {
		uint32_t s = 0;
		args >> std::hex >> s;
		std::lock_guard<std::mutex> g(m.lock);
		m.labSeed = s != 0;
		m.labSeedValue = s;
		m.lastDungeon = 0;   // the lab loads states: forget the run seen
		m.seedApplied = 0;
		out.push_back("pmdseed");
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
