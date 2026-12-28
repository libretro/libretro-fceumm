/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 1998 BERO
 *  Copyright (C) 2003 Xodnizel
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include        <string.h>
#include        <stdlib.h>

#include        "fceu-types.h"
#include        "x6502.h"
#include        "fceu.h"
#include        "ppu.h"
#include        "nsf.h"
#include        "sound.h"
#include        "general.h"
#include        "fceu-endian.h"
#include        "fceu-memory.h"

#include        "cart.h"
#include        "palette.h"
#include        "state.h"
#include        "video.h"
#include        "input.h"

#ifdef HAVE_HDPACK
#include        "hdpack/hdpack.h"
#endif

#define VBlankON        (PPU[0] & 0x80)		/* Generate VBlank NMI */
#define Sprite16        (PPU[0] & 0x20)		/* Sprites 8x16/8x8 */
#define BGAdrHI         (PPU[0] & 0x10)		/* BG pattern adr $0000/$1000 */
#define SpAdrHI         (PPU[0] & 0x08)		/* Sprite pattern adr $0000/$1000 */
#define INC32           (PPU[0] & 0x04)		/* auto increment 1/32 */

#define SpriteON        (PPU[1] & 0x10)		/* Show Sprite */
#define ScreenON        (PPU[1] & 0x08)		/* Show screen */
#define GRAYSCALE       (PPU[1] & 0x01)		/* Grayscale (AND palette entries with 0x30) */

#define PPU_status      (PPU[2])

#define Pal             (PALRAM)

static void FetchSpriteData(void);
static void FASTAPASS(1) RefreshLine(int lastpixel);
static void RefreshSprites(void);
static void CopySprites(uint8_t *target);

static void Fixit1(void);
/* One block, so that a loop gets at all of it from one address: the pixels
 * of a byte of either plane, 4 bits for each, the colours of every pair of
 * background pixels, made from the palette when it has changed, and those of
 * every four with the same attribute (4 bits of either plane), made once it
 * has stayed the same for a line */
static struct {
	uint32_t lut1[256];
	uint32_t lut2[256];
	uint8_t pairs[256][2];
	uint8_t fours[4][256][4];
} bg;
#define ppulut1  bg.lut1
#define ppulut2  bg.lut2
#define bg_pairs bg.pairs
static uint32_t ppulut3[128];

static void makeppulut(void) {
	int x;
	int y;
	int cc, xo, pixel;


	for (x = 0; x < 256; x++) {
		ppulut1[x] = 0;
		for (y = 0; y < 8; y++)
			ppulut1[x] |= ((x >> (7 - y)) & 1) << (y * 4);
		ppulut2[x] = ppulut1[x] << 1;
	}

	for (cc = 0; cc < 16; cc++) {
		for (xo = 0; xo < 8; xo++) {
			ppulut3[xo | (cc << 3)] = 0;
			for (pixel = 0; pixel < 8; pixel++) {
				int shiftr;
				shiftr = (pixel + xo) / 8;
				shiftr *= 2;
				ppulut3[xo | (cc << 3)] |= (uint32_t)((cc >> shiftr) & 3) << (2 + pixel * 4);
			}
		}
	}
}

static uint8_t ppudead = 1;
static uint8_t kook = 0;

int MMC5Hack = 0, PEC586Hack = 0;
uint32_t MMC5HackVROMMask = 0;
uint8_t *MMC5HackExNTARAMPtr = 0;
uint8_t *MMC5HackVROMPTR = 0;
uint8_t MMC5HackCHRMode = 0;
uint8_t MMC5HackSPMode = 0;
uint8_t MMC50x5130 = 0;
uint8_t MMC5HackSPScroll = 0;
uint8_t MMC5HackSPPage = 0;

uint8_t VRAMBuffer = 0, PPUGenLatch = 0;
uint8_t *vnapage[4];
uint8_t PPUNTARAM = 0;
uint8_t PPUCHRRAM = 0;

/* Color deemphasis emulation.  Joy... */
static uint8_t deemp = 0;
static int deempcnt[8];

void (*GameHBIRQHook)(void), (*GameHBIRQHook2)(void);
void FP_FASTAPASS(1) (*PPU_hook)(uint32_t A);
void (*GameA12Hook)(void);	/* when the CPU lets A12 of the PPU go up, outside of a picture */

uint8_t vtoggle = 0;
uint8_t XOffset = 0;

uint32_t TempAddr = 0, RefreshAddr = 0;

static int maxsprites = 8;

/* scanline is equal to the current visible scanline we're on. */
int scanline;
static uint32_t scanlines_per_frame;

uint8_t PPU[4];
uint8_t NTARAM[0x800], PALRAM[0x20], SPRAM[0x100], SPRBUF[0x100];
uint8_t UPALRAM[0x03];/* for 0x4/0x8/0xC addresses in palette, the ones in
					 * 0x20 are 0 to not break fceu rendering.
					 */

#define MMC5SPRVRAMADR(V)   &MMC5SPRVPage[(V) >> 10][(V)]
#define VRAMADR(V)          &VPage[(V) >> 10][(V)]

/* The second set of banks is only for the background, and only with 8x16 sprites. */
static uint8_t * MMC5BGVRAMADR(uint32_t V) {
	if (!Sprite16)
		return MMC5SPRVRAMADR(V);
	return &MMC5BGVPage[(V) >> 10][(V)];
}

/* Sprite 0 on the current line, until its hit is found (0x100: none). */
static int32_t sphitx;
static uint8_t sphitdata;

/* A status or open-bus read changes nothing rendering depends on, so the
 * line is brought up to date only when the read can see the sprite-0 hit
 * land, or when a mapper or input hook watches the rendering as it goes.
 * Otherwise the next register access or the end of the line renders it. */
#define PPU_READ_NEEDS_LINE \
	((sphitx < PIXELS_SEEN && !(PPU_status & 0x40)) || PPU_hook || MMC5Hack || InputScanlineHook)

/* The flag of the blanking changes at the end of a run of the CPU: which of these it
 * does then, so that an access just before can be told. */
enum { VBL_KEPT, VBL_SET, VBL_CLEARED };
static uint8_t vbl_next;
static uint8_t vbl_missed;	/* read a dot before it was to be set, which stops it */

/* Accesses are in the last cycle of an opcode, mostly of 4. */
#define A_DOT_BEFORE_VBL_CHANGES() \
	((int32_t)((timestamp - 4) * 48 - (uint32_t)x6502_count_base) >= (PAL ? -15 : -16))

/* The PPU's bus keeps what was last on it for a while, each bit by itself. A read of
 * $2002 refreshes the upper three bits, and one of the palette the lower six. */
static uint8_t bus_refreshed;	/* the bits that were in this frame */
static uint8_t bus_age[3];		/* frames since then for bits 0-4, bit 5, bits 6-7 */

#define BUS_FRAMES 36			/* 600 ms, as measured */

#define SET_BUS(V) (bus_refreshed = 0xFF, PPUGenLatch = (V))

static void AgeBus(void) {
	static const uint8_t bits[3] = { 0x1F, 0x20, 0xC0 };
	int x;

	for (x = 0; x < 3; x++) {
		if (bus_refreshed & bits[x])
			bus_age[x] = 0;
		else if (bus_age[x] < BUS_FRAMES && ++bus_age[x] == BUS_FRAMES)
			PPUGenLatch &= ~bits[x];
	}
	bus_refreshed = 0;
}

#define GETLASTPIXEL    ((int)(PAL ? ((timestamp * 48 - linestartts) / 15) : ((timestamp * 48 - linestartts) >> 4)))
/* As the CPU reads it before its cycle ends. */
#define READ_DOT        (GETLASTPIXEL - READ_LEAD)
#define READ_LEAD       26

/* Those that can have set the flag of the sprite 0 hit by then. */
#define PIXELS_SEEN     (READ_DOT - 1)

static int linestartts;

#define OVERFLOW_FIRST  130
#define NO_OVERFLOW     0x400
static int OverflowDot(int line);

static DECLFR(A2002) {
	uint8_t ret;

	if (vbl_next == VBL_SET && A_DOT_BEFORE_VBL_CHANGES())
		vbl_missed = 1;

	if (PPU_READ_NEEDS_LINE)
		FCEUPPU_LineUpdate();
	if (scanline < 240 && !(PPU_status & 0x20) && (ScreenON || SpriteON)
		&& READ_DOT >= OVERFLOW_FIRST && READ_DOT >= OverflowDot(scanline))
		PPU_status |= 0x20;
	ret = PPU_status;
	ret |= PPUGenLatch & 0x1F;

	{
		vtoggle = 0;
		PPU_status &= 0x7F;
		PPUGenLatch = ret;
		bus_refreshed |= 0xE0;
	}

	return ret;
}

static DECLFR(A200x) {
	if (PPU_READ_NEEDS_LINE)
		FCEUPPU_LineUpdate();
	return PPUGenLatch;
}

/* What $2004 reads while a line is drawn: where the PPU is looking for the sprites
 * of the next one, which it copies out of OAM eight at a time and then fetches the
 * tiles of. Starts over for each read, as next to nothing reads it then. */
static uint8_t SpritesBus(const uint8_t *oam, int line, int height, int dot) {
	uint8_t copy[32];
	uint8_t value = 0xFF;
	int addr = 0, count = 0, done = 0;	/* count is of the bytes copied */
	int i;

	if (dot <= 64)
		return dot ? 0xFF : oam[0];	/* the copies are cleared */

	memset(copy, 0xFF, sizeof(copy));
	for (i = 65; i <= dot && i <= 256; i += 2) {
		int byte = addr & 3;

		value = oam[addr];
		if (byte == 2)
			value &= 0xE3;
		if (done) {
			addr = (addr + 4) & 0xFC;
			continue;
		}
		if (count < 32)
			copy[count] = value;

		if ((count < 32 && byte) || (unsigned)(line - value) < (unsigned)height) {
			count += count < 32;
			addr++;
		} else if (count < 32)
			addr += 4;
		else
			/* once there are eight, it goes to the next byte as well by mistake */
			addr += byte == 3 ? 1 : 5;
		done = addr >> 8;
		addr &= 0xFF;
	}

	if (dot > 320)
		return copy[0];
	if (dot > 256) {
		i = (dot - 257) & 7;
		return copy[((dot - 257) >> 3) * 4 + (i < 3 ? i : 3)];
	}
	return value;
}

static DECLFR(A2004) {
	if (scanline < 240 && (ScreenON || SpriteON)) {
		int line = scanline;
		int dot  = READ_DOT - 4;	/* what is on the bus is from a bit before */

		if (dot < 0) {	/* the line before it hasn't ended */
			dot += 341;
			line--;
		}
		if (line >= 0)
			return SET_BUS(SpritesBus(SPRAM, line, 8 + ((PPU[0] & 0x20) >> 2), dot));
	}
	return SET_BUS(SPRAM[PPU[3]] & ((PPU[3] & 3) == 2 ? 0xE3 : 0xFF));
}

#define A12_CHANGED(old) { \
	if ((~(old) & RefreshAddr & 0x1000) && GameA12Hook && !(scanline < 240 && (ScreenON || SpriteON))) \
		GameA12Hook(); \
}

static DECLFR(A2007) {
	uint8_t ret;
	uint32_t tmp = RefreshAddr & 0x3FFF;

	FCEUPPU_LineUpdate();

	if (tmp >= 0x3F00) {	/* Palette RAM tied directly to the output data, without VRAM buffer */
		if (!(tmp & 3)) {
			if (!(tmp & 0xC))
				ret = PALRAM[0x00];
			else
				ret = UPALRAM[((tmp & 0xC) >> 2) - 1];
		} else
			ret = PALRAM[tmp & 0x1F];
		if (GRAYSCALE)
			ret &= 0x30;
		ret = (ret & 0x3F) | (PPUGenLatch & 0xC0);
		PPUGenLatch = ret;
		bus_refreshed |= 0x3F;
		{
			if ((tmp - 0x1000) < 0x2000)
				VRAMBuffer = VPage[(tmp - 0x1000) >> 10][tmp - 0x1000];
			else
				VRAMBuffer = vnapage[((tmp - 0x1000) >> 10) & 0x3][(tmp - 0x1000) & 0x3FF];
			if (PPU_hook) PPU_hook(tmp);
		}
	} else {
		ret = VRAMBuffer;
		{
			if (PPU_hook) PPU_hook(tmp);
			SET_BUS(VRAMBuffer);
			if (tmp < 0x2000) {
				VRAMBuffer = VPage[tmp >> 10][tmp];
			} else if (tmp < 0x3F00)
				VRAMBuffer = vnapage[(tmp >> 10) & 0x3][tmp & 0x3FF];
		}
	}

	{
		if ((ScreenON || SpriteON) && (scanline < 240)) {
			uint32_t rad = RefreshAddr;
			if ((rad & 0x7000) == 0x7000) {
				rad ^= 0x7000;
				if ((rad & 0x3E0) == 0x3A0)
					rad ^= 0xBA0;
				else if ((rad & 0x3E0) == 0x3e0)
					rad ^= 0x3e0;
				else
					rad += 0x20;
			} else
				rad += 0x1000;
			RefreshAddr = rad;
		} else {
			if (INC32)
				RefreshAddr += 32;
			else
				RefreshAddr++;
		}
		if (PPU_hook) PPU_hook(RefreshAddr & 0x3fff);
		A12_CHANGED(tmp);
	}
	return ret;
}

static DECLFW(B2000) {
	FCEUPPU_LineUpdate();
	SET_BUS(V);

	if (!(PPU[0] & 0x80) && (V & 0x80) && (PPU_status & 0x80) &&
			!(vbl_next == VBL_CLEARED && A_DOT_BEFORE_VBL_CHANGES()))
		TriggerNMI2();

	PPU[0] = V;
	TempAddr &= 0xF3FF;
	TempAddr |= (V & 3) << 10;
}

static DECLFW(B2001) {
	FCEUPPU_LineUpdate();
	SET_BUS(V);
	PPU[1] = V;
	if (V & 0xE0)
		deemp = V >> 5;
}

static DECLFW(B2002) {
	SET_BUS(V);
}

static DECLFW(B2003) {
	SET_BUS(V);
	PPU[3] = V;
}

/* For scanlines 0-255, the sprites whose rows cover each line, as bits
 * by OAM index (lo: 0-31, hi: 32-63), rebuilt when OAM or the sprite
 * height has changed since. */
static uint32_t spr_line_lo[256], spr_line_hi[256];
static uint8_t spr_lines_h;
static uint8_t spr_lines_dirty = 1;

static DECLFW(B2004) {
	SET_BUS(V);
	spr_lines_dirty = 1;
	SPRAM[PPU[3]++] = V;
}

static DECLFW(B2005) {
	uint32_t tmp = TempAddr;
	FCEUPPU_LineUpdate();
	SET_BUS(V);
	if (!vtoggle) {
		tmp &= 0xFFE0;
		tmp |= V >> 3;
		XOffset = V & 7;
	} else {
		tmp &= 0x8C1F;
		tmp |= ((V & ~0x7) << 2);
		tmp |= (V & 7) << 12;
	}
	TempAddr = tmp;
	vtoggle ^= 1;
}


static DECLFW(B2006) {
	uint32_t old = RefreshAddr;
	FCEUPPU_LineUpdate();

	SET_BUS(V);
	if (!vtoggle) {
		TempAddr &= 0x00FF;
		TempAddr |= (V & 0x3f) << 8;
	} else {
		TempAddr &= 0xFF00;
		TempAddr |= V;

		RefreshAddr = TempAddr;
		if (PPU_hook)
			PPU_hook(RefreshAddr);
		A12_CHANGED(old);
	}
	vtoggle ^= 1;
}

static DECLFW(B2007) {
	uint32_t old, tmp;

	/* what is drawn already has the colors from before */
	if ((RefreshAddr & 0x3F00) == 0x3F00)
		FCEUPPU_LineUpdate();
	old = RefreshAddr;
	tmp = RefreshAddr & 0x3FFF;
	SET_BUS(V);
	if (tmp < 0x2000) {
		if (PPUCHRRAM & (1 << (tmp >> 10)))
			VPage[tmp >> 10][tmp] = V;
	} else if (tmp < 0x3F00) {
		if (PPUNTARAM & (1 << ((tmp & 0xF00) >> 10)))
			vnapage[((tmp & 0xF00) >> 10)][tmp & 0x3FF] = V;
	} else {
		if (!(tmp & 3)) {
			if (!(tmp & 0xC))
				PALRAM[0x00] = PALRAM[0x04] = PALRAM[0x08] = PALRAM[0x0C] = V & 0x3F;
			else
				UPALRAM[((tmp & 0xC) >> 2) - 1] = V & 0x3F;
		} else
			PALRAM[tmp & 0x1F] = V & 0x3F;
	}
	if (INC32)
		RefreshAddr += 32;
	else
		RefreshAddr++;
	if (PPU_hook)
		PPU_hook(RefreshAddr & 0x3fff);
	A12_CHANGED(old);
}

static DECLFW(B4014) {
	uint32_t t = V << 8;
	int x;

	/* It waits for a cycle to stop the CPU, and for the APU's divider by two. */
	X6502_Wait(1 + (~(timestampbase + timestamp) & 1));

	for (x = 0; x < 256; x++)
		X6502_DMW(0x2004, X6502_DMR(t + x));
}

#define PAL(c)  ((c) + cc)


static uint8_t *Pline, *Plinef;
static int firsttile;
static int tofix = 0;

static void ResetRL(uint8_t *target) {
	memset(target, 0xFF, 256);
	if (InputScanlineHook)
		InputScanlineHook(0, 0, 0, 0);
	Plinef = target;
	Pline = target;
	firsttile = 0;
	linestartts = x6502_count_base;
	tofix = 0;
	FCEUPPU_LineUpdate();
	tofix = 1;
}

static uint8_t sprlinebuf[256 + 8];
/* Columns [spr_xmin, spr_xmax) of sprlinebuf that sprites drew into. */
static int spr_xmin, spr_xmax;

void FCEUPPU_LineUpdate(void) {
	if (Pline) {
		int l = GETLASTPIXEL;
		RefreshLine(l);
	}
}

static int rendis = 0;

void FCEUI_SetRenderDisable(int sprites, int bg) {
	if (sprites >= 0) {
		if (sprites == 2) rendis ^= 1;
		else rendis = (rendis & ~1) | sprites ? 1 : 0;
	}
	if (bg >= 0) {
		if (bg == 2) rendis ^= 2;
		else rendis = (rendis & ~2) | bg ? 2 : 0;
	}
}

static void CheckSpriteHit(int p);

static void EndRL(void) {
	RefreshLine(272);
	if (tofix)
		Fixit1();
	CheckSpriteHit(256);
	Pline = 0;
}

/* Of the first count pixels of the line. */
static void CheckSpriteHit(int count) {
	int x, end;

	if (sphitx == 0x100) return;

	x = sphitx;
	end = x + 8;
	if (end > count)
		end = count;
	if (end > 255)
		end = 255;
	if ((PPU[1] & 6) != 6 && x < 8)
		x = 8;		/* neither is there where one of them is clipped */
	for (; x < end; x++) {
		if ((sphitdata & (0x80 >> (x - sphitx))) && !(Plinef[x] & 64)) {
			PPU_status |= 0x40;
			sphitx = 0x100;
			break;
		}
	}
}

/* spork the world.  Any sprites on this line? Then this will be set to 1.
 * Needed for zapper emulation and *gasp* sprite emulation.
 */
static int spork = 0;

static uint8_t bg_pairs_pal[16];
static uint8_t bg_fours_made;

static void MakeBGPairs(void) {
	int x;

	memcpy(bg_pairs_pal, PALRAM, sizeof(bg_pairs_pal));
	for (x = 0; x < 256; x++) {
		bg_pairs[x][0] = PALRAM[x & 0xF];
		bg_pairs[x][1] = PALRAM[x >> 4];
	}
	bg_fours_made = 0;
}

static void MakeBGFours(void) {
	int attr, x, i;

	for (attr = 0; attr < 4; attr++)
		for (x = 0; x < 256; x++)
			for (i = 0; i < 4; i++)
				bg.fours[attr][x][i] = bg_pairs_pal[attr * 4 + ((x >> (7 - i)) & 1)
						+ ((x >> (3 - i)) & 1) * 2];
	bg_fours_made = 1;
}

/* Eight pixels, the first in the lowest bits */
static INLINE void PutPixels(uint8_t *P, uint32_t pixdata) {
	memcpy(P + 0, bg_pairs[ pixdata        & 0xFF], 2);
	memcpy(P + 2, bg_pairs[(pixdata >>  8) & 0xFF], 2);
	memcpy(P + 4, bg_pairs[(pixdata >> 16) & 0xFF], 2);
	memcpy(P + 6, bg_pairs[ pixdata >> 24        ], 2);
}

/* What the background has fetched and not put out yet: its last 16 bits of
 * each plane and their attributes, or with bg_packed set, its last two
 * tiles as 8 pixels of 4 bits. */
static uint32_t pshift[2];
static uint32_t atlatch;
static uint32_t bg_tiles[2];
static uint8_t bg_packed;

static void PackBG(void) {
	int x;

	for (x = 0; x < 2; x++) {
		int s = 8 - x * 8;
		bg_tiles[x] = ppulut1[(pshift[0] >> s) & 0xFF] | ppulut2[(pshift[1] >> s) & 0xFF]
				| ((atlatch >> (x * 2)) & 3) * 0x44444444u;
	}
	bg_packed = 1;
}

static void UnpackBG(void) {
	int x, i;

	pshift[0] = pshift[1] = 0;
	for (x = 0; x < 2; x++)
		for (i = 0; i < 32; i += 4) {
			pshift[0] = (pshift[0] << 1) | ((bg_tiles[x] >> i) & 1);
			pshift[1] = (pshift[1] << 1) | ((bg_tiles[x] >> (i + 1)) & 1);
		}
	atlatch = ((bg_tiles[0] >> 2) & 3) | (((bg_tiles[1] >> 2) & 3) << 2);
	bg_packed = 0;
}

/* The loop of pputile.h for boards that don't watch what is fetched, or
 * fetch it from elsewhere */
static uint8_t *PlainTiles(uint8_t *P, int first, int last, uint32_t vofs, uint32_t *addr) {
	uint32_t ra       = *addr;
	const uint8_t *nt = vnapage[(ra >> 10) & 3] + (ra & 0x3E0);
	/* from there to the row's attributes */
	const int at_row  = 0x3C0 + ((ra & 0x380) >> 4) - (int)(ra & 0x3E0);
	const int at_y    = (ra & 0x40) >> 4;
	const int xo      = XOffset * 4;
	const int fine_y  = vofs & 7;
	const uint8_t *pages[4];
	uint32_t older, newer, attr;
	int col = ra & 0x1F;
	int x;

	if (!bg_packed)
		PackBG();
	older = bg_tiles[0];
	newer = bg_tiles[1];
	for (x = 0; x < 4; x++)
		pages[x] = VPage[(vofs >> 10) + x] + (vofs & 0x1000) + x * 0x400 + fine_y;
	attr = ((nt[at_row + (col >> 2)] >> (at_y + (col & 2))) & 3) * 0x44444444u;

	for (; first < last; first++) {
		uint32_t name    = nt[col];
		const uint8_t *C = pages[name >> 6] + (name & 0x3F) * 16;
		uint32_t tile    = ppulut1[C[0]] | ppulut2[C[8]] | attr;

		if (first >= 2) {
			PutPixels(P, (older >> xo) | ((newer << (28 - xo)) << 4));
			P += 8;
		}
		older = newer;
		newer = tile;

		if (!(++col & 1)) {
			if (col == 32) {
				col = 0;
				ra ^= 0x400;
				nt = vnapage[(ra >> 10) & 3] + (ra & 0x3E0);
			}
			attr = ((nt[at_row + (col >> 2)] >> (at_y + (col & 2))) & 3) * 0x44444444u;
		}
	}

	bg_tiles[0] = older;
	bg_tiles[1] = newer;
	*addr = (ra & ~0x1Fu) | col;
	return P;
}

/* One row of a tile. pages have the row's address in them. */
#define PUT_TILE(out, name) {							\
	const uint32_t n = name;							\
	const uint8_t *C = pages[n >> 6] + n * 16;			\
	const uint32_t lo = C[0], hi = C[8];				\
	memcpy((out),     fours[(lo & 0xF0) | (hi >> 4)], 4);				\
	memcpy((out) + 4, fours[((lo << 4) & 0xF0) | (hi & 0x0F)], 4);	\
}
#define ATTR() ((at[col >> 2] >> (at_y + (col & 2))) & 3)
#define ATTR_FOURS() bg.fours[ATTR()]

/* The same, from any tile but the first two to the end of the line: each
 * tile goes where it ends up, a fine scroll to the left of its place. */
static NOINLINE uint8_t *RestOfTiles(uint8_t *P, int first, uint32_t vofs, uint32_t *addr) {
	uint32_t ra       = *addr;
	const uint8_t *nt = vnapage[(ra >> 10) & 3];
	const uint8_t *at = nt + 0x3C0 + ((ra & 0x380) >> 4);
	const int at_y    = (ra & 0x40) >> 4;
	const int xo      = XOffset;
	const uint8_t (*fours)[4];
	const uint8_t *pages[4];
	uint8_t *out      = P + 16 - xo;
	uint8_t *end      = P + (34 - first) * 8;
	uint8_t last[8];
	int col           = ra & 0x1F;
	int x;

	PutPixels(P, (bg_tiles[0] >> (xo * 4)) | ((bg_tiles[1] << (28 - xo * 4)) << 4));
	PutPixels(P + 8 - xo, bg_tiles[1]);
	for (x = 0; x < 4; x++)
		pages[x] = VPage[(vofs >> 10) + x] + vofs;
	nt += ra & 0x3E0;

	/* The last whole tile ends a fine scroll before the end of the line. */
	end -= xo;
	if ((col & 1) && out < end) {
		fours = ATTR_FOURS();
		PUT_TILE(out, nt[col]);
		out += 8;
		if (++col == 32)
			goto wrap;
	}
	for (;;) {
		while (col < 32 && out + 8 < end) {
			fours = ATTR_FOURS();
			PUT_TILE(out, nt[col]);
			PUT_TILE(out + 8, nt[col + 1]);
			out += 16;
			col += 2;
		}
		if (col < 32)
			break;
wrap:
		col = 0;
		ra ^= 0x400;
		nt = vnapage[(ra >> 10) & 3];
		at = nt + 0x3C0 + ((ra & 0x380) >> 4);
		nt += ra & 0x3E0;
	}

	fours = ATTR_FOURS();
	if (out < end) {
		PUT_TILE(out, nt[col]);
		col++;
	}

	/* Of the 33rd tile only the scroll's part shows, and none of the 34th.
	 * Both are still there if the picture is off when the next line starts,
	 * and is turned on in the middle of it. */
	for (x = 0; x < 2; x++) {
		const uint32_t n = nt[col];
		const uint8_t *C = pages[n >> 6] + n * 16;

		bg_tiles[x] = ppulut1[C[0]] | ppulut2[C[8]] | ATTR() * 0x44444444u;
		if (++col == 32) {
			col = 0;
			ra ^= 0x400;
			nt = vnapage[(ra >> 10) & 3];
			at = nt + 0x3C0 + ((ra & 0x380) >> 4);
			nt += ra & 0x3E0;
		}
	}
	PutPixels(last, bg_tiles[0]);
	for (x = 0; x < xo; x++)
		end[x] = last[x];

	*addr = (ra & ~0x1Fu) | col;
	return end + xo;
}

/* lasttile is really "second to last tile." */
static void FASTAPASS(1) RefreshLine(int lastpixel) {
	uint32_t smorkus = RefreshAddr;

	#define RefreshAddr smorkus
	uint32_t vofs;
	int X1;

	register uint8_t *P = Pline;
	int lasttile = lastpixel >> 3;
	int numtiles;
	static int norecurse = 0;	/* Yeah, recursion would be bad.
								 * PPU_hook() functions can call
								 * mirroring/chr bank switching functions,
								 * which call FCEUPPU_LineUpdate, which call this
								 * function.
								 */
	if (norecurse) return;

	if (lasttile > 34) lasttile = 34;
	numtiles = lasttile - firsttile;

	if (numtiles <= 0) {
		CheckSpriteHit(lastpixel - READ_LEAD - 1);
		return;
	}

	P = Pline;

	vofs = 0;

	if(PEC586Hack)
		vofs = ((RefreshAddr & 0x200) << 3) | ((RefreshAddr >> 12) & 7);
	else
		vofs = ((PPU[0] & 0x10) << 8) | ((RefreshAddr >> 12) & 7);

	if (!ScreenON && !SpriteON) {
		/* An address in the palette selects the color that is shown. */
		uint32_t tem = Pal[0];
		if ((RefreshAddr & 0x3F00) == 0x3F00) {
			if (RefreshAddr & 3)
				tem = PALRAM[RefreshAddr & 0x1F];
			else if (RefreshAddr & 0xC)
				tem = UPALRAM[((RefreshAddr & 0xC) >> 2) - 1];
		}
		tem = tem * 0x01010101u | 0x40404040;
		FCEU_dwmemset(Pline, tem, numtiles * 8);
		P += numtiles * 8;
		Pline = P;

		firsttile = lasttile;

		#define TOFIXNUM (272 - 0x4)
		if (lastpixel >= TOFIXNUM && tofix) {
			Fixit1();
			tofix = 0;
		}

		if (InputScanlineHook && (lastpixel - 16) >= 0) {
			InputScanlineHook(Plinef, spork ? sprlinebuf : 0, linestartts, lasttile * 8 - 16);
		}
		return;
	}

	/* Priority bits, needed for sprite emulation. */
	Pal[0] |= 64;
	Pal[4] |= 64;
	Pal[8] |= 64;
	Pal[0xC] |= 64;

	if (memcmp(bg_pairs_pal, PALRAM, sizeof(bg_pairs_pal)))
		MakeBGPairs();
	else if (!bg_fours_made)
		MakeBGFours();

#ifdef HAVE_HDPACK
	if (!MMC5Hack && !PPU_hook && !PEC586Hack && !hdnes_active)
#else
	if (!MMC5Hack && !PPU_hook && !PEC586Hack)
#endif
	{
		int next = firsttile;

		if (lasttile == 34 && next <= 32 && bg_fours_made) {
			if (next < 2) {
				P    = PlainTiles(P, next, 2, vofs, &smorkus);
				next = 2;
			} else if (!bg_packed)
				PackBG();
			P = RestOfTiles(P, next, vofs, &smorkus);
		} else
			P = PlainTiles(P, next, lasttile, vofs, &smorkus);
		goto drawn;
	}
	if (bg_packed)
		UnpackBG();

	/* This high-level graphics MMC5 emulation code was written for MMC5 carts in "CL" mode.
	 * It's probably not totally correct for carts in "SL" mode.
	 */

#define PPUT_MMC5
	if (MMC5Hack && geniestage != 1) {
		if (MMC5HackCHRMode == 0 && (MMC5HackSPMode & 0x80)) {
			int tochange = MMC5HackSPMode & 0x1F;
			tochange -= firsttile;
			for (X1 = firsttile; X1 < lasttile; X1++) {
				if ((tochange <= 0 && MMC5HackSPMode & 0x40) || (tochange > 0 && !(MMC5HackSPMode & 0x40))) {
					#define PPUT_MMC5SP
					#include "pputile.h"
					#undef PPUT_MMC5SP
				} else {
					#include "pputile.h"
				}
				tochange--;
			}
		} else if (MMC5HackCHRMode == 1 && (MMC5HackSPMode & 0x80)) {
			int tochange = MMC5HackSPMode & 0x1F;
			tochange -= firsttile;

			#define PPUT_MMC5CHR1
			for (X1 = firsttile; X1 < lasttile; X1++) {
				if ((tochange <= 0 && MMC5HackSPMode & 0x40) || (tochange > 0 && !(MMC5HackSPMode & 0x40))) {
					#define PPUT_MMC5SP
					#include "pputile.h"
					#undef PPUT_MMC5SP
				} else {
					#include "pputile.h"
				}
				tochange--;
			}
			#undef PPUT_MMC5CHR1
		} else if (MMC5HackCHRMode == 1) {
			#define PPUT_MMC5CHR1
			for (X1 = firsttile; X1 < lasttile; X1++) {
				#include "pputile.h"
			}
			#undef PPUT_MMC5CHR1
		} else {
			for (X1 = firsttile; X1 < lasttile; X1++) {
				#include "pputile.h"
			}
		}
	}
	#undef PPUT_MMC5
	else if (PPU_hook) {
		norecurse = 1;
		#define PPUT_HOOK
		if (PEC586Hack) {
			#define PPU_BGFETCH
			for (X1 = firsttile; X1 < lasttile; X1++) {
				#include "pputile.h"
			}
			#undef PPU_BGFETCH
		} else {
			for (X1 = firsttile; X1 < lasttile; X1++) {
				#include "pputile.h"
			}
		}
		#undef PPUT_HOOK
		norecurse = 0;
	} else {
		if (PEC586Hack) {
			#define PPU_BGFETCH
			for (X1 = firsttile; X1 < lasttile; X1++) {
				#include "pputile.h"
			}
			#undef PPU_BGFETCH
		} else {
			for (X1 = firsttile; X1 < lasttile; X1++) {
				#include "pputile.h"
			}
		}
	}

#undef vofs
#undef RefreshAddr

drawn:

	/* Reverse changes made before. */
	Pal[0] &= 63;
	Pal[4] &= 63;
	Pal[8] &= 63;
	Pal[0xC] &= 63;

	RefreshAddr = smorkus;
	if (firsttile <= 2 && 2 < lasttile && !(PPU[1] & 2)) {
		uint32_t tem;
		tem = Pal[0] | (Pal[0] << 8) | (Pal[0] << 16) | ((uint32_t)Pal[0] << 24);
		tem |= 0x40404040;
		*(uint32_t*)Plinef = *(uint32_t*)(Plinef + 4) = tem;
	}

	if (!ScreenON) {
		uint32_t tem;
		int tstart, tcount;
		tem = Pal[0] | (Pal[0] << 8) | (Pal[0] << 16) | ((uint32_t)Pal[0] << 24);
		tem |= 0x40404040;

		tcount = lasttile - firsttile;
		tstart = firsttile - 2;
		if (tstart < 0) {
			tcount += tstart;
			tstart = 0;
		}
		if (tcount > 0)
			FCEU_dwmemset(Plinef + tstart * 8, tem, tcount * 8);
	}

	if (lastpixel >= TOFIXNUM && tofix) {
		Fixit1();
		tofix = 0;
	}

	CheckSpriteHit(lastpixel - READ_LEAD - 1);

	if (InputScanlineHook && (lastpixel - 16) >= 0) {
		InputScanlineHook(Plinef, spork ? sprlinebuf : 0, linestartts, lasttile * 8 - 16);
	}
	Pline = P;
	firsttile = lasttile;
}

static INLINE void Fixit2(void) {
	if (ScreenON || SpriteON) {
		uint32_t rad = RefreshAddr;
		rad &= 0xFBE0;
		rad |= TempAddr & 0x041f;
		RefreshAddr = rad;
	}
}

static void Fixit1(void) {
	if (ScreenON || SpriteON) {
		uint32_t rad = RefreshAddr;

		if ((rad & 0x7000) == 0x7000) {
			rad ^= 0x7000;
			if ((rad & 0x3E0) == 0x3A0)
				rad ^= 0xBA0;
			else if ((rad & 0x3E0) == 0x3e0)
				rad ^= 0x3e0;
			else
				rad += 0x20;
		} else
			rad += 0x1000;
		RefreshAddr = rad;
	}
}

void MMC5_hb(int);		/* Ugh ugh ugh. */

/* The lines are run as steps of the CPU's loop. Each does what is due
 * after the cycles the one before it returned, and returns how many are
 * next. */
static int32_t (*line_step)(void);

/* The boards that count lines do so when A12 of the PPU rises, which is where
 * it goes to the pattern table at $1000 after the one at $0000: either to fetch
 * the sprites, or 64 dots later the first tiles of the next line. The hook is
 * called as long after the picture, in dots, as the CPU takes to see it. */
#define HOOK_DOT 18
#define MMC5_DOT 18		/* it sees the fourth dot of the line */
#define HOOK_ON()         (GameHBIRQHook && (ScreenON || SpriteON))
#define HOOK_BY_TILES()   (HOOK_ON() && (PPU[0] & 0x38) == 0x10)
#define HOOK_BY_SPRITES() (HOOK_ON() && (PPU[0] & 0x38) != 0x18 && (PPU[0] & 0x38) != 0x10)


static int32_t LineStep(void) {
	return line_step();
}

static int32_t LineDone(void);
static int32_t PictureDone(void);
static int32_t LineSeen(void);
static int32_t HBlankBeforeHook(void);
static int32_t HBlankHook(void);
static int32_t HBlankScroll(void);
static int32_t HBlankLateHook(void);
static int32_t HBlankDone(void);
static int32_t HBlankTileHook(void);

static int32_t ExtraLineDone(void) {
	scanline++;
	line_step = LineDone;
	return 16;
}

static int32_t StartLine(void) {
	deempcnt[deemp]++;

	if (scanline >= 240 && (unsigned)scanline != totalscanlines) {
		line_step = ExtraLineDone;
		return 256 + 69;
	}

#ifdef HAVE_HDPACK
	/* HD packs: snapshot the loopy-t / fine-x scroll registers at line
	 * start and invalidate the per-line tile fetch slots. */
	if (hdnes_active && scanline < 240)
		HDNes_LineStart(scanline);
#endif

	if (MMC5Hack && (ScreenON || SpriteON)) {
		line_step = LineSeen;
		return MMC5_DOT;
	}

	line_step = PictureDone;
	return 256;
}

/* The MMC5 has found out that there's another line: see HOOK_DOT. */
static int32_t LineSeen(void) {
	if (ScreenON || SpriteON)
		MMC5_hb(scanline);
	line_step = PictureDone;
	return 256 - MMC5_DOT;
}

static int32_t PictureDone(void) {
	int x;
	uint8_t *target  = XBuf + ((scanline < 240 ? scanline : 240) << 8);
	uint8_t *dtarget = XDBuf + ((scanline < 240 ? scanline : 240) << 8);

	EndRL();

	if (rendis & 2) {/* User asked to not display background data. */
		uint32_t tem;
		tem = Pal[0] | (Pal[0] << 8) | (Pal[0] << 16) | ((uint32_t)Pal[0] << 24);
		tem |= 0x40404040;
		FCEU_dwmemset(target, tem, 256);
	}

#ifdef HAVE_HDPACK
	/* HD packs: the line's XBuf still holds pure background pixels
	 * here (bit 6 = colour-0 transparency), which is exactly what the
	 * per-pixel HD screen info needs; sprites are merged from the
	 * records made by FetchSpriteData on the previous line. */
	if (hdnes_active && scanline < 240)
		HDNes_RecordLine(scanline, target, rendis);
#endif

	if (SpriteON)
		CopySprites(target);

	/* One pass over the line: greyscale, then the
	 * palette bank bits the line's emphasis selects. */
	{
		uint32_t and_mask = 0xFFFFFFFFu;
		uint32_t or_mask;

		if (GRAYSCALE)
			and_mask = 0x30303030u;
		if ((PPU[1] >> 5) == 0x7) {
			and_mask &= 0x3f3f3f3fu;
			or_mask   = 0xc0c0c0c0u;
		} else if (PPU[1] & 0xE0)
			or_mask   = 0x40404040u;
		else {
			and_mask &= 0x3f3f3f3fu;
			or_mask   = 0x80808080u;
		}
		for (x = 0; x < 256; x += 16) {
			uint32_t w[4];
			memcpy(w, target + x, 16);
			w[0] = (w[0] & and_mask) | or_mask;
			w[1] = (w[1] & and_mask) | or_mask;
			w[2] = (w[2] & and_mask) | or_mask;
			w[3] = (w[3] & and_mask) | or_mask;
			memcpy(target + x, w, 16);
		}
	}

	/* The line's colour emphasis, one byte per pixel. */
	memset(dtarget, PPU[1] >> 5, 256);

    sphitx = 0x100;

	if (ScreenON || SpriteON)
		FetchSpriteData();

	if (HOOK_BY_SPRITES()) {
		line_step = HBlankBeforeHook;
	} else {
		line_step = HBlankScroll;	/* Tried 65, caused problems with Slalom(maybe others) */
	}
	return 6;
}

static int32_t HBlankBeforeHook(void) {
	Fixit2();
	line_step = HBlankHook;
	return HOOK_DOT - 6;
}

static int32_t HBlankHook(void) {
	/* A board that changes mode can take its hook away. */
	if (GameHBIRQHook)
		GameHBIRQHook();
	line_step = HBlankDone;
	return 85 - 16 - HOOK_DOT;
}

static int32_t HBlankScroll(void) {
	Fixit2();
	line_step = HBlankLateHook;
	return 85 - 6 - 16;
}

static int32_t HBlankLateHook(void) {
	/* A semi-hack for Star Trek: 25th Anniversary */
	if (HOOK_BY_SPRITES())
		GameHBIRQHook();
	return HBlankDone();
}

static int32_t HBlankDone(void) {
	if (SpriteON)
		RefreshSprites();
	if (GameHBIRQHook2 && (ScreenON || SpriteON))
		GameHBIRQHook2();
	scanline++;
	if (scanline < 240) {
#ifdef HAVE_HDPACK
		if (hdnes_active)
			HDNes_LineFetchStart(scanline);
#endif
		ResetRL(XBuf + (scanline << 8));
	}
	if (HOOK_BY_TILES()) {
		line_step = HBlankTileHook;
		return 13;
	}
	line_step = LineDone;
	return 16;
}

static int32_t HBlankTileHook(void) {
	if (HOOK_BY_TILES()) {
		scanline--;	/* it's still that line */
		GameHBIRQHook();
		scanline++;
	}
	line_step = LineDone;
	return 3;
}

/* The CPU can't see the picture being drawn, or the PPU getting ready for
 * the next line, until it calls a handler. What it can is the scanline
 * hook's interrupt; and the next line's first tiles are to be fetched when
 * it starts. */
static int32_t LineAhead(void) {
	int32_t cycles;

	if (scanline >= 240 || PPU_hook || MMC5Hack || X6502_HookIsWatching() || InputScanlineHook || encryptOpcodes)
		return 0;
#ifdef HAVE_HDPACK
	if (hdnes_active)
		return 0;
#endif
	if (line_step == HBlankBeforeHook)
		return HOOK_DOT - 6;
	if (line_step == HBlankScroll)
		return 85 - 6 - 16;
	if (line_step != PictureDone && line_step != LineDone)
		return 0;
	cycles = HOOK_BY_SPRITES() ? HOOK_DOT : 85 - 16;
	if (line_step == LineDone)
		cycles += 256;
	return cycles;
}

static int32_t LineDone(void) {
	if ((unsigned)scanline < normal_scanlines || (unsigned)scanline == totalscanlines)
		overclocked = 0;
	else {
		if (DMC_7bit && skip_7bit_overclocking) { /* 7bit sample started after 240th line */
			overclocked = 0;
			return 0;
		}
		overclocked = 1;
	}
	return ((unsigned)scanline < totalscanlines) ? StartLine() : 0;
}

#define V_FLIP  0x80
#define H_FLIP  0x40
#define SP_BACK 0x20

typedef struct {
	uint8_t y, no, atr, x;
} SPR;

typedef struct {
	uint8_t ca[2], atr, x;
} SPRB;

void FCEUI_DisableSpriteLimitation(int a) {
	maxsprites = a ? 64 : 8;
}

static uint8_t numsprites, SpriteBlurp;
static void BuildSpriteLines(uint8_t H) {
	int i, t;

	memset(spr_line_lo, 0, sizeof(spr_line_lo));
	memset(spr_line_hi, 0, sizeof(spr_line_hi));
	for (i = 0; i < 64; i++) {
		int y = SPRAM[i << 2];
		uint32_t bit = (uint32_t)1 << (i & 31);
		uint32_t *line = (i < 32) ? spr_line_lo : spr_line_hi;
		for (t = 0; t < H && y + t < 256; t++)
			line[y + t] |= bit;
	}
	spr_lines_h = H;
	spr_lines_dirty = 0;
}

/* Index of the lowest set bit of a nonzero word. */
static const uint8_t spr_debruijn[32] = {
	0, 1, 28, 2, 29, 14, 24, 3, 30, 22, 20, 15, 25, 17, 4, 8,
	31, 27, 13, 23, 21, 19, 16, 7, 26, 12, 18, 6, 11, 5, 10, 9
};
#define SPR_LOWEST_BIT(m) \
	spr_debruijn[(((m) & (0u - (m))) * 0x077CB531u) >> 27]

/* Next OAM index from the candidate masks, lowest first; -1 when none
 * are left. */
static INLINE int NextSprite(uint32_t *lo, uint32_t *hi) {
	int i;
	if (*lo) {
		i = SPR_LOWEST_BIT(*lo);
		*lo &= *lo - 1;
		return i;
	}
	if (*hi) {
		i = 32 + SPR_LOWEST_BIT(*hi);
		*hi &= *hi - 1;
		return i;
	}
	return -1;
}

/* Where in the line the search for the sprites of the next one finds a ninth, which
 * takes 8 dots for each of the first eight and 2 for every other. From there it goes to
 * the next byte with each sprite by mistake, so that most of them aren't an Y. */
static int OverflowDot(int line) {
	uint8_t const H = 8 + ((PPU[0] & 0x20) >> 2);
	uint32_t lo, hi;
	int i = 0, n;

	if (spr_lines_dirty || spr_lines_h != H)
		BuildSpriteLines(H);
	lo = spr_line_lo[line];
	hi = spr_line_hi[line];
	if (!hi && lo < 0x80)
		return NO_OVERFLOW;
	for (n = 0; n < 8; n++)
		if ((i = NextSprite(&lo, &hi)) < 0)
			return NO_OVERFLOW;
	for (n = i * 4 + 4; n < 0x100; n += (n & 3) == 3 ? 1 : 5)
		if ((unsigned)(line - SPRAM[n]) < H)
			return OVERFLOW_FIRST + ((n >> 2) - 8) * 2;
	return NO_OVERFLOW;
}

static void FetchSpriteData(void) {
	uint8_t ns, sb;
	SPR *spr;
	uint8_t H;
	int n;
	int vofs;
	uint8_t P0 = PPU[0];
	uint32_t cand_lo, cand_hi;
	int i;

	H = 8;

	ns = sb = 0;

	vofs = (uint32_t)(P0 & 0x8 & (((P0 & 0x20) ^ 0x20) >> 2)) << 9;
	H += (P0 & 0x20) >> 2;

	/* Past line 255 (the pre-render line) every sprite is a candidate
	 * and the range test below decides. */
	if ((uint32_t)scanline < 256) {
		if (spr_lines_dirty || spr_lines_h != H)
			BuildSpriteLines(H);
		cand_lo = spr_line_lo[scanline];
		cand_hi = spr_line_hi[scanline];
	} else
		cand_lo = cand_hi = 0xFFFFFFFFu;

#ifdef HAVE_HDPACK
	if (hdnes_active)
		HDNes_SpriteFetchStart(scanline + 1);
#endif

	if (!PPU_hook)
		while ((i = NextSprite(&cand_lo, &cand_hi)) >= 0) {
			spr = (SPR*)SPRAM + i;
			n = 63 - i;
			if ((uint32_t)(scanline - spr->y) >= H) continue;
			if (ns < maxsprites) {
				if (n == 63) sb = 1;

				{
					SPRB dst;
					uint8_t *C;
					int t;
					uint32_t vadr;

					t = (int)scanline - (spr->y);

					if (Sprite16)
						vadr = ((spr->no & 1) << 12) + ((spr->no & 0xFE) << 4);
					else
						vadr = (spr->no << 4) + vofs;

					if (spr->atr & V_FLIP) {
						vadr += 7;
						vadr -= t;
						vadr += (P0 & 0x20) >> 1;
						vadr -= t & 8;
					} else {
						vadr += t;
						vadr += t & 8;
					}

					/* Fix this geniestage hack */
					if (MMC5Hack && geniestage != 1)
						C = MMC5SPRVRAMADR(vadr);
					else
						C = VRAMADR(vadr);

					dst.ca[0] = C[0];
					dst.ca[1] = C[8];
					dst.x = spr->x;
					dst.atr = spr->atr;

					/* memcpy avoids the strict-aliasing UB of casting
					 * a uint8_t buffer and a struct SPRB through a
					 * uint32_t* and also dodges the alignment trap on
					 * strict-alignment hosts. The compiler emits the
					 * same single 32-bit move on x86/ARM. */
					memcpy(&SPRBUF[ns << 2], &dst, 4);

#ifdef HAVE_HDPACK
					/* HD packs: record the sprite for next
					 * line's per-pixel assembly.  vadr has
					 * v-flip and the 8x16 half applied, so
					 * (vadr & 7) is the source row and
					 * C - (vadr & 7) the 16-byte tile base. */
					if (hdnes_active)
						HDNes_RecordSprite(ns, spr->x, spr->atr,
							C - (vadr & 7), (uint8_t)(vadr & 7),
							dst.ca[0], dst.ca[1]);
#endif
				}

				ns++;
			} else
				break;
		}
	else
		while ((i = NextSprite(&cand_lo, &cand_hi)) >= 0) {
			spr = (SPR*)SPRAM + i;
			n = 63 - i;
			if ((uint32_t)(scanline - spr->y) >= H) continue;

			if (ns < maxsprites) {
				if (n == 63) sb = 1;

				{
					SPRB dst;
					uint8_t *C;
					int t;
					uint32_t vadr;

					t = (int)scanline - (spr->y);

					if (Sprite16)
						vadr = ((spr->no & 1) << 12) + ((spr->no & 0xFE) << 4);
					else
						vadr = (spr->no << 4) + vofs;

					if (spr->atr & V_FLIP) {
						vadr += 7;
						vadr -= t;
						vadr += (P0 & 0x20) >> 1;
						vadr -= t & 8;
					} else {
						vadr += t;
						vadr += t & 8;
					}

					if (MMC5Hack)
						C = MMC5SPRVRAMADR(vadr);
					else
						C = VRAMADR(vadr);
					dst.ca[0] = C[0];
					if (ns < 8) {
						PPU_hook(0x2000);
						PPU_hook(vadr);
					}
					dst.ca[1] = C[8];
					dst.x = spr->x;
					dst.atr = spr->atr;


					memcpy(&SPRBUF[ns << 2], &dst, 4);

#ifdef HAVE_HDPACK
					/* HD packs: record the sprite for next
					 * line's per-pixel assembly.  vadr has
					 * v-flip and the 8x16 half applied, so
					 * (vadr & 7) is the source row and
					 * C - (vadr & 7) the 16-byte tile base. */
					if (hdnes_active)
						HDNes_RecordSprite(ns, spr->x, spr->atr,
							C - (vadr & 7), (uint8_t)(vadr & 7),
							dst.ca[0], dst.ca[1]);
#endif
				}

				ns++;
			} else
				break;
		}

	if (ns >= 8 && !(PPU_status & 0x20) && OverflowDot(scanline) < NO_OVERFLOW)
		PPU_status |= 0x20;
	if (ns <= 8 && PPU_hook) {
		for (n = 0; n < (8 - ns); n++) {
			PPU_hook(0x2000);
			PPU_hook(vofs);
		}
	}
	numsprites = ns;
	SpriteBlurp = sb;
}

static void RefreshSprites(void) {
	int n;
	SPRB *spr;

	spork = 0;
	if (!numsprites) return;

	FCEU_dwmemset(sprlinebuf, 0x80808080, 256);
	numsprites--;
	spr = (SPRB*)SPRBUF + numsprites;
	spr_xmin = 256;
	spr_xmax = 0;

	for (n = numsprites; n >= 0; n--, spr--) {
		register uint32_t pixdata;
		register uint8_t J, atr;

		int x = spr->x;
		uint8_t *C;
		uint8_t *VB;

		pixdata = ppulut1[spr->ca[0]] | ppulut2[spr->ca[1]];
		J = spr->ca[0] | spr->ca[1];
		atr = spr->atr;

		if (J) {
			if (x < spr_xmin)
				spr_xmin = x;
			if (x + 8 > spr_xmax)
				spr_xmax = x + 8;
			if (n == 0 && SpriteBlurp && !(PPU_status & 0x40)) {
				sphitx = x;
				sphitdata = J;
				if (atr & H_FLIP)
					sphitdata = ((J << 7) & 0x80) |
								((J << 5) & 0x40) |
								((J << 3) & 0x20) |
								((J << 1) & 0x10) |
								((J >> 1) & 0x08) |
								((J >> 3) & 0x04) |
								((J >> 5) & 0x02) |
								((J >> 7) & 0x01);
			}

			C = sprlinebuf + x;
			VB = (PALRAM + 0x10) + ((atr & 3) << 2);

			if (atr & SP_BACK) {
				if (atr & H_FLIP) {
					if (J & 0x80) C[7] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x40) C[6] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x20) C[5] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x10) C[4] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x08) C[3] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x04) C[2] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x02) C[1] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x01) C[0] = VB[pixdata] | 0x40;
				} else {
					if (J & 0x80) C[0] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x40) C[1] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x20) C[2] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x10) C[3] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x08) C[4] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x04) C[5] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x02) C[6] = VB[pixdata & 3] | 0x40;
					pixdata >>= 4;
					if (J & 0x01) C[7] = VB[pixdata] | 0x40;
				}
			} else {
				if (atr & H_FLIP) {
					if (J & 0x80) C[7] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x40) C[6] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x20) C[5] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x10) C[4] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x08) C[3] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x04) C[2] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x02) C[1] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x01) C[0] = VB[pixdata];
				} else {
					if (J & 0x80) C[0] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x40) C[1] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x20) C[2] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x10) C[3] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x08) C[4] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x04) C[5] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x02) C[6] = VB[pixdata & 3];
					pixdata >>= 4;
					if (J & 0x01) C[7] = VB[pixdata];
				}
			}
		}
	}
	SpriteBlurp = 0;
	spork = 1;
}

static void CopySprites(uint8_t *target) {
	int n = ((PPU[1] & 4) ^ 4) << 1;
	int end;
	uint8_t *P = target;

	if (!spork) return;
	spork = 0;

	if (rendis & 1) return;	/* User asked to not display sprites. */

	/* Only the 4-byte groups sprites drew into. */
	if (n < (spr_xmin & ~3))
		n = spr_xmin & ~3;
	end = (spr_xmax + 3) & ~3;
	if (end > 256)
		end = 256;

	for (; n < end; n += 4)
	{
		uint32_t t;
		memcpy(&t, sprlinebuf + n, 4);

		if (t != 0x80808080) {
			#ifdef MSB_FIRST
			if (!(t & 0x80000000)) {
				if (!(t & 0x40000000) || (P[n] & 64))	/* Normal sprite || behind bg sprite */
					P[n] = sprlinebuf[n];
			}

			if (!(t & 0x800000)) {
				if (!(t & 0x400000) || (P[n + 1] & 64))	/* Normal sprite || behind bg sprite */
					P[n + 1] = (sprlinebuf + 1)[n];
			}

			if (!(t & 0x8000)) {
				if (!(t & 0x4000) || (P[n + 2] & 64))		/* Normal sprite || behind bg sprite */
					P[n + 2] = (sprlinebuf + 2)[n];
			}

			if (!(t & 0x80)) {
				if (!(t & 0x40) || (P[n + 3] & 64))		/* Normal sprite || behind bg sprite */
					P[n + 3] = (sprlinebuf + 3)[n];
			}
			#else

			if (!(t & 0x80)) {
				if (!(t & 0x40) || (P[n] & 0x40))		/* Normal sprite || behind bg sprite */
					P[n] = sprlinebuf[n];
			}

			if (!(t & 0x8000)) {
				if (!(t & 0x4000) || (P[n + 1] & 0x40))		/* Normal sprite || behind bg sprite */
					P[n + 1] = (sprlinebuf + 1)[n];
			}

			if (!(t & 0x800000)) {
				if (!(t & 0x400000) || (P[n + 2] & 0x40))	/* Normal sprite || behind bg sprite */
					P[n + 2] = (sprlinebuf + 2)[n];
			}

			if (!(t & 0x80000000)) {
				if (!(t & 0x40000000) || (P[n + 3] & 0x40))	/* Normal sprite || behind bg sprite */
					P[n + 3] = (sprlinebuf + 3)[n];
			}
			#endif
		}
	}
}

void FCEUPPU_SetVideoSystem(int w) {
	if (w) {
		scanlines_per_frame = dendy ? 262 : 312;
		FSettings.FirstSLine = FSettings.UsrFirstSLine[1];
		FSettings.LastSLine = FSettings.UsrLastSLine[1];
	} else {
		scanlines_per_frame = 262;
		FSettings.FirstSLine = FSettings.UsrFirstSLine[0];
		FSettings.LastSLine = FSettings.UsrLastSLine[0];
	}
}

void FCEUPPU_Init(void) {
	makeppulut();
}

void FCEUPPU_Reset(void) {
	VRAMBuffer = PPU[0] = PPU[1] = PPU_status = PPU[3] = 0;
	PPUGenLatch = 0;
	bus_refreshed = 0;
	memset(bus_age, 0, sizeof(bus_age));
	RefreshAddr = TempAddr = 0;
	vtoggle = 0;
	ppudead = 2;
	kook = 0;
}

void FCEUPPU_Power(void) {
	int x;

	memset(NTARAM, 0x00, 0x800);
	memset(PALRAM, 0x00, 0x20);
	memset(UPALRAM, 0x00, 0x03);
	memset(SPRAM, 0x00, 0x100);
	spr_lines_dirty = 1;
	FCEUPPU_Reset();
	for (x = 0x2000; x < 0x4000; x += 8) {
		ARead[x] = A200x;
		BWrite[x] = B2000;
		ARead[x + 1] = A200x;
		BWrite[x + 1] = B2001;
		ARead[x + 2] = A2002;
		BWrite[x + 2] = B2002;
		ARead[x + 3] = A200x;
		BWrite[x + 3] = B2003;
		ARead[x + 4] = A2004;
		BWrite[x + 4] = B2004;
		ARead[x + 5] = A200x;
		BWrite[x + 5] = B2005;
		ARead[x + 6] = A200x;
		BWrite[x + 6] = B2006;
		ARead[x + 7] = A2007;
		BWrite[x + 7] = B2007;
	}

	BWrite[0x4014] = B4014;
	X6502_HandlersChanged(0x2000, 0x4014);
}


int FCEUPPU_Loop(int skip) {
	/* Needed for Knight Rider, possibly others. */
	if (ppudead) {
		memset(XBuf, 0x80, 256 * 240);
#ifdef HAVE_HDPACK
		if (hdnes_active)
			HDNes_BlankFrame();
#endif
		X6502_Run(scanlines_per_frame * (256 + 85));
		ppudead--;
	} else {
		int nmi;

		vbl_next = VBL_SET;
		vbl_missed = 0;
		X6502_Run(256 + 85);
		vbl_next = VBL_KEPT;
		if (!vbl_missed)
			PPU_status |= 0x80;

		/* Not sure if this is correct.  According to Matt Conte and my own tests, it is.
		 * Timing is probably off, though.
		 * NOTE:  Not having this here breaks a Super Donkey Kong game.
		 */
		if (ScreenON || SpriteON)
			PPU[3] = 0;

		/* If the flag is read or NMIs are turned off by then there is none. */
		X6502_Run(2);
		nmi = VBlankON && (PPU_status & 0x80);

		/* I need to figure out the true nature and length of this delay. */
		X6502_Run(12);
		if (GameInfo->type == GIT_NSF)
			DoNSFFrame();
		else if (nmi)
			TriggerNMI();
		if (!(overclock_enabled && vblankscanlines))
			vbl_next = VBL_CLEARED;
		X6502_Run((scanlines_per_frame - 242) * (256 + 85) - 14);
		if (overclock_enabled && vblankscanlines) {
			if (!DMC_7bit || !skip_7bit_overclocking) {
				overclocked = 1;
				X6502_Run(vblankscanlines * (256 + 85) - 12);
				overclocked = 0;
			}
		}
		vbl_next = VBL_KEPT;
		PPU_status &= 0x1f;
		/* the first tiles after the blanking raise A12 as well */
		X6502_Run(HOOK_DOT);
		if (HOOK_BY_TILES())
			GameHBIRQHook();
		X6502_Run(256 - HOOK_DOT);

		{
			int x;

			if (ScreenON || SpriteON) {
				if (PPU_hook)
					for (x = 0; x < 42; x++) {
						PPU_hook(0x2000); PPU_hook(0);
					}
				if (GameHBIRQHook2)
					GameHBIRQHook2();
			}
			X6502_Run(HOOK_DOT);
			if (HOOK_BY_SPRITES())
				GameHBIRQHook();
			X6502_Run(85 - 16 - HOOK_DOT);
			if (ScreenON || SpriteON) {
				/* an address left in $2003 puts what is there in the first 8 bytes */
				if (PPU[3] >= 8)
					memcpy(SPRAM, SPRAM + (PPU[3] & 0xF8), 8);
				RefreshAddr = TempAddr;
				if (PPU_hook) PPU_hook(RefreshAddr & 0x3fff);
			}

			/* Clean this stuff up later. */
			spork = numsprites = 0;
			sphitx = 0x100;
#ifdef HAVE_HDPACK
			/* Those fetched for line 240 are not line 0's either. */
			if (hdnes_active) {
				HDNes_SpriteFetchStart(0);
				HDNes_LineFetchStart(0);
			}
#endif
			ResetRL(XBuf);

			/* a dot less in every other frame, if anything is shown */
			X6502_Run(12);
			x = kook && !PAL && (ScreenON || SpriteON);
			X6502_Run(1);
			if (HOOK_BY_TILES())
				GameHBIRQHook();
			X6502_Run(3 - x);
			kook ^= 1;
		}
		if (GameInfo->type == GIT_NSF)
			X6502_Run((256 + 85) * normal_scanlines);
		else {
			int x, max, maxref;

			deemp = PPU[1] >> 5;

         /* manual samples can't play correctly with overclocking */
			if (DMC_7bit && skip_7bit_overclocking)
				totalscanlines = normal_scanlines;
			else
				totalscanlines = normal_scanlines + (overclock_enabled ? extrascanlines : 0);

			scanline = 0;
			X6502_RunSteps(StartLine(), LineStep, LineAhead);

			DMC_7bit = 0;
			if (MMC5Hack && (ScreenON || SpriteON)) MMC5_hb(scanline);
			for (x = 1, max = 0, maxref = 0; x < 7; x++) {
				if (deempcnt[x] > max) {
					max = deempcnt[x];
					maxref = x;
				}
				deempcnt[x] = 0;
			}
			SetNESDeemph(maxref, 0);
		}
	}

	AgeBus();
	{
		FCEU_PutImage();
		return(1);
	}
}

static uint16_t TempAddrT, RefreshAddrT;

void FCEUPPU_LoadState(int version) {
	spr_lines_dirty = 1;
	TempAddr = TempAddrT;
	RefreshAddr = RefreshAddrT;
	XOffset &= 7;
	kook &= 1;
	if (ppudead > 2)
		ppudead = 0;
}

SFORMAT FCEUPPU_STATEINFO[] = {
	{ NTARAM, 0x800, "NTAR" },
	{ PALRAM, 0x20, "PRAM" },
	{ SPRAM, 0x100, "SPRA" },
	{ PPU, 0x4, "PPUR" },
	{ &kook, 1, "KOOK" },
	{ &ppudead, 1, "DEAD" },
	{ &XOffset, 1, "XOFF" },
	{ &vtoggle, 1, "VTGL" },
	{ &RefreshAddrT, 2 | FCEUSTATE_RLSB, "RADD" },
	{ &TempAddrT, 2 | FCEUSTATE_RLSB, "TADD" },
	{ &VRAMBuffer, 1, "VBUF" },
	{ &PPUGenLatch, 1, "PGEN" },
	{ bus_age, 3, "PBAG" },
	{ UPALRAM, 0x3, "UPAL" },
	{ 0 }
};

void FCEUPPU_SaveState(void) {
	TempAddrT = TempAddr;
	RefreshAddrT = RefreshAddr;
}
