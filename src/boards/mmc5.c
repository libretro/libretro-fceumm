/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2002 Xodnizel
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

/* None of this code should use any of the iNES bank switching wrappers. */

#include "mapinc.h"

static void (*sfun)(int P, uint32_t ts);
static void (*psfun)(void);

void MMC5RunSound(int Count);
void MMC5RunSoundHQ(void);

static INLINE void MMC5SPRVROM_BANK1(uint32_t A, uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask1[0];
		MMC5SPRVPage[(A) >> 10] = &CHRptr[0][(V) << 10] - (A);
	}
}

static INLINE void MMC5BGVROM_BANK1(uint32_t A, uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask1[0]; MMC5BGVPage[(A) >> 10] = &CHRptr[0][(V) << 10] - (A);
	}
}

static INLINE void MMC5SPRVROM_BANK2(uint32_t A, uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask2[0]; MMC5SPRVPage[(A) >> 10] = MMC5SPRVPage[((A) >> 10) + 1] = &CHRptr[0][(V) << 11] - (A);
	}
}
static INLINE void MMC5BGVROM_BANK2(uint32_t A, uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask2[0]; MMC5BGVPage[(A) >> 10] = MMC5BGVPage[((A) >> 10) + 1] = &CHRptr[0][(V) << 11] - (A);
	}
}

static INLINE void MMC5SPRVROM_BANK4(uint32_t A, uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask4[0]; MMC5SPRVPage[(A) >> 10] = MMC5SPRVPage[((A) >> 10) + 1] = MMC5SPRVPage[((A) >> 10) + 2] = MMC5SPRVPage[((A) >> 10) + 3] = &CHRptr[0][(V) << 12] - (A);
	}
}
static INLINE void MMC5BGVROM_BANK4(uint32_t A, uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask4[0]; MMC5BGVPage[(A) >> 10] = MMC5BGVPage[((A) >> 10) + 1] = MMC5BGVPage[((A) >> 10) + 2] = MMC5BGVPage[((A) >> 10) + 3] = &CHRptr[0][(V) << 12] - (A);
	}
}

static INLINE void MMC5SPRVROM_BANK8(uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask8[0]; MMC5SPRVPage[0] = MMC5SPRVPage[1] = MMC5SPRVPage[2] = MMC5SPRVPage[3] = MMC5SPRVPage[4] = MMC5SPRVPage[5] = MMC5SPRVPage[6] = MMC5SPRVPage[7] = &CHRptr[0][(V) << 13];
	}
}
static INLINE void MMC5BGVROM_BANK8(uint32_t V) {
	if (CHRptr[0]) {
		V &= CHRmask8[0]; MMC5BGVPage[0] = MMC5BGVPage[1] = MMC5BGVPage[2] = MMC5BGVPage[3] = MMC5BGVPage[4] = MMC5BGVPage[5] = MMC5BGVPage[6] = MMC5BGVPage[7] = &CHRptr[0][(V) << 13];
	}
}

static uint8_t PRGBanks[4];
static uint8_t WRAMPage;
static uint16_t CHRBanksA[8], CHRBanksB[4];
static uint8_t WRAMMaskEnable[2];
uint8_t mmc5ABMode;                /* A=0, B=1 */

static uint8_t IRQScanline, IRQEnable;
static uint8_t CHRMode, NTAMirroring, NTFill, ATFill;

static uint8_t MMC5IRQR;
static uint8_t MMC5LineCounter;
static uint8_t mmc5psize, mmc5vsize;
static uint8_t mul[2];

static uint32_t WRAMSIZE = 0;
static uint8_t *WRAM = NULL;
static uint8_t *MMC5fill = NULL;
static uint8_t *ExRAM = NULL;

static uint8_t MMC5WRAMsize; /* configuration, not state */
static uint8_t MMC5WRAMIndex[8]; /* configuration, not state */

static uint8_t MMC5ROMWrProtect[4];
static uint8_t MMC5MemIn[5];

static void MMC5CHRA(void);
static void MMC5CHRB(void);

static void BuildWRAMSizeTable(void) {
	int x;
	for (x = 0; x < 8; x++) {
		switch (MMC5WRAMsize) {
		case 0: MMC5WRAMIndex[x] = 255; break;                      /* X,X,X,X,X,X,X,X */
		case 1: MMC5WRAMIndex[x] = (x > 3) ? 255 : 0; break;        /* 0,0,0,0,X,X,X,X */
		case 2: MMC5WRAMIndex[x] = (x & 4) >> 2; break;             /* 0,0,0,0,1,1,1,1 */
		case 4: MMC5WRAMIndex[x] = (x > 3) ? 255 : (x & 3); break;  /* 0,1,2,3,X,X,X,X */
		case 8: MMC5WRAMIndex[x] = x; break; 						/* 0,1,2,3,4,5,6,7 */
		}
	}
}

static void MMC5CHRA(void) {
	int x;
	switch (mmc5vsize & 3) {
	case 0:
		setchr8(CHRBanksA[7]);
		MMC5SPRVROM_BANK8(CHRBanksA[7]);
		break;
	case 1:
		setchr4(0x0000, CHRBanksA[3]);
		setchr4(0x1000, CHRBanksA[7]);
		MMC5SPRVROM_BANK4(0x0000, CHRBanksA[3]);
		MMC5SPRVROM_BANK4(0x1000, CHRBanksA[7]);
		break;
	case 2:
		setchr2(0x0000, CHRBanksA[1]);
		setchr2(0x0800, CHRBanksA[3]);
		setchr2(0x1000, CHRBanksA[5]);
		setchr2(0x1800, CHRBanksA[7]);
		MMC5SPRVROM_BANK2(0x0000, CHRBanksA[1]);
		MMC5SPRVROM_BANK2(0x0800, CHRBanksA[3]);
		MMC5SPRVROM_BANK2(0x1000, CHRBanksA[5]);
		MMC5SPRVROM_BANK2(0x1800, CHRBanksA[7]);
		break;
	case 3:
		for (x = 0; x < 8; x++) {
			setchr1(x << 10, CHRBanksA[x]);
			MMC5SPRVROM_BANK1(x << 10, CHRBanksA[x]);
	}
		break;
	}
}

static void MMC5CHRB(void) {
	int x;
	switch (mmc5vsize & 3) {
	case 0:
		setchr8(CHRBanksB[3]);
		MMC5BGVROM_BANK8(CHRBanksB[3]);
		break;
	case 1:
		setchr4(0x0000, CHRBanksB[3]);
		setchr4(0x1000, CHRBanksB[3]);
		MMC5BGVROM_BANK4(0x0000, CHRBanksB[3]);
		MMC5BGVROM_BANK4(0x1000, CHRBanksB[3]);
		break;
	case 2:
		setchr2(0x0000, CHRBanksB[1]);
		setchr2(0x0800, CHRBanksB[3]);
		setchr2(0x1000, CHRBanksB[1]);
		setchr2(0x1800, CHRBanksB[3]);
		MMC5BGVROM_BANK2(0x0000, CHRBanksB[1]);
		MMC5BGVROM_BANK2(0x0800, CHRBanksB[3]);
		MMC5BGVROM_BANK2(0x1000, CHRBanksB[1]);
		MMC5BGVROM_BANK2(0x1800, CHRBanksB[3]);
		break;
	case 3:
		for (x = 0; x < 8; x++) {
			setchr1(x << 10, CHRBanksB[x & 3]);
			MMC5BGVROM_BANK1(x << 10, CHRBanksB[x & 3]);
	}
		break;
	}
}

static void FASTAPASS(2) MMC5WRAM(uint32_t A, uint32_t V) {
	V = MMC5WRAMIndex[V & 7];
	if (V != 255) {
		setprg8r(0x10, A, V);
		FCEU_CheatAddRAM(8, 0x6000, (WRAM + ((V * 8192) & (WRAMSIZE - 1))));
		MMC5MemIn[(A - 0x6000) >> 13] = 1;
	} else
		MMC5MemIn[(A - 0x6000) >> 13] = 0;
}

static void MMC5PRG(void) {
	int x;
	switch (mmc5psize & 3) {
	case 0:
		MMC5ROMWrProtect[0] = MMC5ROMWrProtect[1] = MMC5ROMWrProtect[2] = MMC5ROMWrProtect[3] = 1;
		setprg32(0x8000, ((PRGBanks[1] & 0x7F) >> 2));
		for (x = 0; x < 4; x++)
			MMC5MemIn[1 + x] = 1;
		break;
	case 1:
		if (PRGBanks[1] & 0x80) {
			MMC5ROMWrProtect[0] = MMC5ROMWrProtect[1] = 1;
			setprg16(0x8000, (PRGBanks[1] >> 1));
			MMC5MemIn[1] = MMC5MemIn[2] = 1;
		} else {
			MMC5ROMWrProtect[0] = MMC5ROMWrProtect[1] = 0;
			MMC5WRAM(0x8000, PRGBanks[1] & 7 & 0xFE);
			MMC5WRAM(0xA000, (PRGBanks[1] & 7 & 0xFE) + 1);
		}
		MMC5MemIn[3] = MMC5MemIn[4] = 1;
		MMC5ROMWrProtect[2] = MMC5ROMWrProtect[3] = 1;
		setprg16(0xC000, (PRGBanks[3] & 0x7F) >> 1);
		break;
	case 2:
		if (PRGBanks[1] & 0x80) {
			MMC5MemIn[1] = MMC5MemIn[2] = 1;
			MMC5ROMWrProtect[0] = MMC5ROMWrProtect[1] = 1;
			setprg16(0x8000, (PRGBanks[1] & 0x7F) >> 1);
		} else {
			MMC5ROMWrProtect[0] = MMC5ROMWrProtect[1] = 0;
			MMC5WRAM(0x8000, PRGBanks[1] & 7 & 0xFE);
			MMC5WRAM(0xA000, (PRGBanks[1] & 7 & 0xFE) + 1);
		}
		if (PRGBanks[2] & 0x80) {
			MMC5ROMWrProtect[2] = 1;
			MMC5MemIn[3] = 1;
			setprg8(0xC000, PRGBanks[2] & 0x7F);
		} else {
			MMC5ROMWrProtect[2] = 0;
			MMC5WRAM(0xC000, PRGBanks[2] & 7);
		}
		MMC5MemIn[4] = 1;
		MMC5ROMWrProtect[3] = 1;
		setprg8(0xE000, PRGBanks[3] & 0x7F);
		break;
	case 3:
		for (x = 0; x < 3; x++)
			if (PRGBanks[x] & 0x80) {
				MMC5ROMWrProtect[x] = 1;
				setprg8(0x8000 + (x << 13), PRGBanks[x] & 0x7F);
				MMC5MemIn[1 + x] = 1;
			} else {
				MMC5ROMWrProtect[x] = 0;
				MMC5WRAM(0x8000 + (x << 13), PRGBanks[x] & 7);
			}
		MMC5MemIn[4] = 1;
		MMC5ROMWrProtect[3] = 1;
		setprg8(0xE000, PRGBanks[3] & 0x7F);
		break;
	}
}

static DECLFW(Mapper5_write) {
	switch (A) {
		case 0x5100:
			mmc5psize = V;
			MMC5PRG();
			break;
		case 0x5101:
			mmc5vsize = V;
			if (!mmc5ABMode) {
				MMC5CHRB();
				MMC5CHRA();
			} else {
				MMC5CHRA();
				MMC5CHRB();
			}
			break;
		case 0x5102:
			WRAMMaskEnable[0] = V;
			break;
		case 0x5103:
			WRAMMaskEnable[1] = V;
			break;
		case 0x5104:
			CHRMode = V;
			MMC5HackCHRMode = V & 3;
			break;
		case 0x5105:
		{
			int x;
			for (x = 0; x < 4; x++) {
				switch ((V >> (x << 1)) & 3) {
				case 0: PPUNTARAM |= 1 << x; vnapage[x] = NTARAM; break;
				case 1: PPUNTARAM |= 1 << x; vnapage[x] = NTARAM + 0x400; break;
				case 2: PPUNTARAM |= 1 << x; vnapage[x] = ExRAM; break;
				case 3: PPUNTARAM &= ~(1 << x); vnapage[x] = MMC5fill; break;
				}
			}
			NTAMirroring = V;
			break;
		}
		case 0x5106:
			if (V != NTFill)
				memset(MMC5fill, V, 0x3c0);
			NTFill = V;
			break;
		case 0x5107:
			if (V != ATFill) {
				unsigned char moop = V | (V << 2) | (V << 4) | (V << 6);
				memset(MMC5fill + 0x3c0, moop, 0x40);
			}
			ATFill = V;
			break;
		case 0x5113:
			WRAMPage = V;
			MMC5WRAM(0x6000, V & 7);
			break;
		case 0x5114:
		case 0x5115:
		case 0x5116:
		case 0x5117:
			PRGBanks[A & 3] = V;
			MMC5PRG();
			break;
		case 0x5120:
		case 0x5121:
		case 0x5122:
		case 0x5123:
		case 0x5124:
		case 0x5125:
		case 0x5126:
		case 0x5127:
			mmc5ABMode = 0;
			CHRBanksA[A & 7] = V | ((MMC50x5130 & 0x3) << 8);
			MMC5CHRA();
			break;
		case 0x5128:
		case 0x5129:
		case 0x512a:
		case 0x512b:
			mmc5ABMode = 1;
			CHRBanksB[A & 3] = V | ((MMC50x5130 & 0x3) << 8);
			MMC5CHRB();
			break;
		case 0x5130: MMC50x5130 = V; break;
		case 0x5200: MMC5HackSPMode = V; break;
		case 0x5201: MMC5HackSPScroll = V; break;
		case 0x5202: MMC5HackSPPage = V; break;
		case 0x5203: X6502_IRQEnd(FCEU_IQEXT); IRQScanline = V; break;
		case 0x5204: X6502_IRQEnd(FCEU_IQEXT); IRQEnable = V & 0x80; break;
		case 0x5205: mul[0] = V; break;
		case 0x5206: mul[1] = V; break;
		}
}

static uint8_t PCMControl;	/* $5010 */
static uint8_t PCMTripped;	/* the last sample was 0, and $5010 wasn't read since */

static void MMC5_PCMSample(uint8_t V);
static uint8_t MMC5_SquareStatus(void);

static void MMC5_PCMIRQ(void) {
	if (PCMTripped && (PCMControl & 0x80))
		X6502_IRQBegin(FCEU_IQEXT2);
	else
		X6502_IRQEnd(FCEU_IQEXT2);
}

static DECLFR(MMC5_ReadROMRAM) {
	uint8_t V = X.DB;
	if (MMC5MemIn[(A - 0x6000) >> 13])
		V = Page[A >> 11][A];
	/* samples from what is read, rather than from writes to $5011 */
	if ((PCMControl & 1) && (A & 0xC000) == 0x8000)
		MMC5_PCMSample(V);
	return V;
}

static DECLFW(MMC5_WriteROMRAM) {
	if ((A >= 0x8000) && (MMC5ROMWrProtect[(A - 0x8000) >> 13]))
			return;
	if (MMC5MemIn[(A - 0x6000) >> 13])
		if (((WRAMMaskEnable[0] & 3) | ((WRAMMaskEnable[1] & 3) << 2)) == 6)
			CartBW(A, V);
}

static DECLFW(MMC5_ExRAMWr) {
	if (MMC5HackCHRMode != 3)
		ExRAM[A & 0x3ff] = V;
}

static DECLFR(MMC5_ExRAMRd) {
	return ExRAM[A & 0x3ff];
}

static DECLFR(MMC5_read) {
	switch (A) {
	case 0x5010: {
		uint8_t x = (PCMTripped && (PCMControl & 0x80)) ? 0x80 : 0;
		PCMTripped = 0;
		MMC5_PCMIRQ();
		return x;
		}
	case 0x5015:
		return MMC5_SquareStatus();
	case 0x5204: {
		uint8_t x;
		X6502_IRQEnd(FCEU_IQEXT);
		x = MMC5IRQR;
		MMC5IRQR &= 0x40;
		return x;
		}
	case 0x5205:
		return(mul[0] * mul[1]);
	case 0x5206:
		return((mul[0] * mul[1]) >> 8);
	}
	return(X.DB);
}

static void MMC5Synco(void) {
	int x;

	MMC5PRG();
	for (x = 0; x < 4; x++) {
		switch ((NTAMirroring >> (x << 1)) & 3) {
		case 0: PPUNTARAM |= 1 << x; vnapage[x] = NTARAM; break;
		case 1: PPUNTARAM |= 1 << x; vnapage[x] = NTARAM + 0x400; break;
		case 2: PPUNTARAM |= 1 << x; vnapage[x] = ExRAM; break;
		case 3: PPUNTARAM &= ~(1 << x); vnapage[x] = MMC5fill; break;
		}
	}
	MMC5WRAM(0x6000, WRAMPage & 7);
	if (!mmc5ABMode) {
		MMC5CHRB();
		MMC5CHRA();
	} else {
		MMC5CHRA();
		MMC5CHRB();
	}

	/* in case the fill register changed, we need to overwrite the fill buffer */
	memset(MMC5fill, NTFill, 0x3c0);
	{
		unsigned char moop = ATFill | (ATFill << 2) | (ATFill << 4) | (ATFill << 6);
		memset(MMC5fill + 0x3c0, moop, 0x40);
	}

	MMC5HackCHRMode = CHRMode & 3;

	/* zero 17-apr-2013 - why the heck should this happen here? anything in a `synco` should be depending on the state.
	 * im going to leave it commented out to see what happens
	 */
	 /* X6502_IRQEnd(FCEU_IQEXT); */
}

void MMC5_hb(int sl_param);
void MMC5_hb(int sl_param) {
	/* zero 24-jul-2014 - revised for newer understanding, to fix metal slader glory credits. see r7371 in bizhawk */
	
	int sl = sl_param + 1;
	int ppuon = (PPU[1] & 0x18);

	if (!ppuon || sl >= 241)
	{
		/* whenever rendering is off for any reason (vblank or forced disable
		 * the irq counter resets, as well as the inframe flag (easily verifiable from software)
		 */
		MMC5IRQR &= ~0x40;
		MMC5IRQR &= ~0x80;
		MMC5LineCounter = 0;
		X6502_IRQEnd(FCEU_IQEXT);
		return;
	}

	if (!(MMC5IRQR&0x40))
	{
		MMC5IRQR |= 0x40;
		MMC5IRQR &= ~0x80;
		MMC5LineCounter = 0;
		X6502_IRQEnd(FCEU_IQEXT);
	}
	else
	{
		MMC5LineCounter++;
		if (MMC5LineCounter == IRQScanline)
		{
			MMC5IRQR |= 0x80;
			if (IRQEnable & 0x80)
				X6502_IRQBegin(FCEU_IQEXT);
		}
	}

}

typedef struct {
	uint16_t wl[2];
	uint8_t env[2];
	uint8_t enable;
	uint8_t raw;
	uint8_t length[2];
	uint8_t envelope[2];
	uint8_t envdelay[2];
	uint8_t restart[2];	/* the envelope, at the next step */
	int32_t step;		/* cycles from the start of the frame until lengths and envelopes step */
	int32_t dcount[2];
	int32_t BC[3];
	int32_t vcount[2];
} MMC5APU;

static MMC5APU MMC5Sound;

static SFORMAT MMC5_SoundRegs[] = {
	{ &MMC5Sound.wl[0], 2 | FCEUSTATE_RLSB, "SDW0" },
	{ &MMC5Sound.wl[1], 2 | FCEUSTATE_RLSB, "SDW1" },
	{ &MMC5Sound.env[0], 1, "SEV1" },
	{ &MMC5Sound.env[1], 1, "SEV2" },
	{ &MMC5Sound.enable, 1, "SDEN" },
	{ MMC5Sound.length, 2, "SDLN" },
	{ MMC5Sound.envelope, 2, "SDEV" },
	{ MMC5Sound.envdelay, 2, "SDED" },
	{ MMC5Sound.restart, 2, "SDRS" },
	{ &MMC5Sound.step, 4 | FCEUSTATE_RLSB, "SDST" },
	{ &MMC5Sound.raw, 1, "SDRW" },
	{ &PCMControl, 1, "SDRC" },
	{ &PCMTripped, 1, "SDTR" },

	/* zero 17-apr-2013 - added */
	{ &MMC5Sound.dcount[0], 4 | FCEUSTATE_RLSB, "DCT0" },
	{ &MMC5Sound.dcount[1], 4 | FCEUSTATE_RLSB, "DCT1" },
	{ &MMC5Sound.BC[0], 4 | FCEUSTATE_RLSB, "BC00" },
	{ &MMC5Sound.BC[1], 4 | FCEUSTATE_RLSB, "BC01" },
	{ &MMC5Sound.BC[2], 4 | FCEUSTATE_RLSB, "BC02" },
	{ &MMC5Sound.vcount[0], 4 | FCEUSTATE_RLSB, "VCT0" },
	{ &MMC5Sound.vcount[1], 4 | FCEUSTATE_RLSB, "VCT1" },

	{ 0 }
};

/* The squares have no sweep, and lengths go as fast as envelopes, at 240 Hz whatever
 * $4017 has. */
#define MMC5_STEP (PAL ? 6927 : 7457)

static void MMC5_SoundRestore(int version) {
	int x;
	for (x = 0; x < 2; x++) {
		MMC5Sound.wl[x] &= 0x7FF;
		/* Low quality counts in finer steps. */
		MMC5Sound.dcount[x] &= 7;
		if (MMC5Sound.vcount[x] < 0 || (FSettings.soundq >= 1 && MMC5Sound.vcount[x] > (2048 << 1)))
			MMC5Sound.vcount[x] = 0;
	}
	if (MMC5Sound.step < 0 || MMC5Sound.step > MMC5_STEP)
		MMC5Sound.step = MMC5_STEP;
	GameExpSound.Fill = MMC5RunSound;
	GameExpSound.HiFill = MMC5RunSoundHQ;
}

static void MMC5_StateRestore(int version) {
	MMC5_SoundRestore(version);
	MMC5Synco();
}


/* Both are as loud as those of the APU; the squares that were measured are up to 1 dB
 * above. */
#define SQUARE_STEP 11
#define PCM_STEP    3

static void Do5PCM(void) {
	int32_t V;
	int32_t start, end;

	start = MMC5Sound.BC[2];
	end = (SOUNDTS << 16) / soundtsinc;
	if (end <= start) return;
	MMC5Sound.BC[2] = end;

	if (!(PCMControl & 0x40) && MMC5Sound.raw) {
		int32_t amp = GetExpOutput(SND_MMC5, MMC5Sound.raw * PCM_STEP);
		for (V = start; V < end; V++)
			Wave[V >> 4] += amp;
	}
}

static void Do5PCMHQ(void) {
	uint32_t V;
	if (!(PCMControl & 0x40) && MMC5Sound.raw) {
		int32_t amp = GetExpOutput(SND_MMC5, (MMC5Sound.raw * PCM_STEP) << 4);
		for (V = MMC5Sound.BC[2]; V < SOUNDTS; V++)
			WaveHi[V] += amp;
	}
	MMC5Sound.BC[2] = SOUNDTS;
}


/* 0 is for an interrupt, and leaves the level as it is. */
static void MMC5_PCMSample(uint8_t V) {
	PCMTripped = !V;
	if (V) {
		if (psfun) psfun();
		MMC5Sound.raw = V;
	}
	MMC5_PCMIRQ();
}

static void StepSquare(int P) {
	uint8_t period = MMC5Sound.env[P] & 0x0F;
	uint8_t loops = MMC5Sound.env[P] & 0x20;
	if (MMC5Sound.restart[P]) {
		MMC5Sound.restart[P] = 0;
		MMC5Sound.envelope[P] = 15;
		MMC5Sound.envdelay[P] = period;
	} else if (MMC5Sound.envdelay[P])
		MMC5Sound.envdelay[P]--;
	else {
		MMC5Sound.envdelay[P] = period;
		if (MMC5Sound.envelope[P])
			MMC5Sound.envelope[P]--;
		else if (loops)
			MMC5Sound.envelope[P] = 15;
	}
	if (MMC5Sound.length[P] && !loops)
		MMC5Sound.length[P]--;
}

/* Up to now */
static void RunSquares(void) {
	while (MMC5Sound.step <= (int32_t)sound_timestamp) {
		if (sfun) {
			sfun(0, MMC5Sound.step + soundtsoffs);
			sfun(1, MMC5Sound.step + soundtsoffs);
		}
		StepSquare(0);
		StepSquare(1);
		MMC5Sound.step += MMC5_STEP;
	}
	if (sfun) {
		sfun(0, SOUNDTS);
		sfun(1, SOUNDTS);
	}
}

static uint8_t MMC5_SquareStatus(void) {
	RunSquares();
	return (MMC5Sound.length[0] != 0) | ((MMC5Sound.length[1] != 0) << 1);
}

static DECLFW(Mapper5_SW) {
	static const uint8_t lengths[0x20] = {
		0x0A, 0xFE, 0x14, 0x02, 0x28, 0x04, 0x50, 0x06,
		0xA0, 0x08, 0x3C, 0x0A, 0x0E, 0x0C, 0x1A, 0x0E,
		0x0C, 0x10, 0x18, 0x12, 0x30, 0x14, 0x60, 0x16,
		0xC0, 0x18, 0x48, 0x1A, 0x10, 0x1C, 0x20, 0x1E
	};
	A &= 0x1F;

	GameExpSound.Fill = MMC5RunSound;
	GameExpSound.HiFill = MMC5RunSoundHQ;

	switch (A) {
	case 0x10:
		if (psfun) psfun();
		PCMControl = V;
		MMC5_PCMIRQ();
		break;
	case 0x11:
		if (!(PCMControl & 1))
			MMC5_PCMSample(V);
		break;

	case 0x0:
	case 0x4:
		RunSquares();
		MMC5Sound.env[A >> 2] = V;
		break;
	case 0x2:
	case 0x6:
		RunSquares();
		MMC5Sound.wl[A >> 2] &= ~0x00FF;
		MMC5Sound.wl[A >> 2] |= V & 0xFF;
		break;
	case 0x3:
	case 0x7:
		RunSquares();
		MMC5Sound.wl[A >> 2] &= ~0x0700;
		MMC5Sound.wl[A >> 2] |= (V & 0x07) << 8;
		if (MMC5Sound.enable & (1 << (A >> 2)))
			MMC5Sound.length[A >> 2] = lengths[V >> 3];
		MMC5Sound.restart[A >> 2] = 1;
		MMC5Sound.dcount[A >> 2] = 7;
		break;
	case 0x15:
		RunSquares();
		MMC5Sound.enable = V;
		if (!(V & 1))
			MMC5Sound.length[0] = 0;
		if (!(V & 2))
			MMC5Sound.length[1] = 0;
		break;
	}
}

static int SquareVolume(int P) {
	return (MMC5Sound.env[P] & 0x10) ? MMC5Sound.env[P] & 0xF : MMC5Sound.envelope[P];
}

/* Up to ts, which is as SOUNDTS */
static void Do5SQ(int P, uint32_t ts) {
	static int tal[4] = { 1, 2, 4, 6 };
	int32_t V, amp, rthresh, wl;
	int32_t start, end;

	start = MMC5Sound.BC[P];
	end = (ts << 16) / soundtsinc;
	if (end <= start) return;
	MMC5Sound.BC[P] = end;

	wl = MMC5Sound.wl[P] + 1;
	amp = GetExpOutput(SND_MMC5, SquareVolume(P) * SQUARE_STEP);
	rthresh = tal[(MMC5Sound.env[P] & 0xC0) >> 6];

	if (wl >= 8 && MMC5Sound.length[P]) {
		int dc, vc;

		wl <<= 18;
		dc = MMC5Sound.dcount[P];
		vc = MMC5Sound.vcount[P];

		for (V = start; V < end; V++) {
			if (dc < rthresh)
				Wave[V >> 4] += amp;
			vc -= nesincsize;
			while (vc <= 0) {
				vc += wl;
				dc = (dc + 1) & 7;
			}
		}
		MMC5Sound.dcount[P] = dc;
		MMC5Sound.vcount[P] = vc;
	}
}

static void Do5SQHQ(int P, uint32_t ts) {
	static int tal[4] = { 1, 2, 4, 6 };
	uint32_t V;
	int32_t amp, rthresh, wl;

	wl = MMC5Sound.wl[P] + 1;
	amp = GetExpOutput(SND_MMC5, (SquareVolume(P) * SQUARE_STEP) << 4);
	rthresh = tal[(MMC5Sound.env[P] & 0xC0) >> 6];

	if (wl >= 8 && MMC5Sound.length[P]) {
		int dc, vc;

		wl <<= 1;

		dc = MMC5Sound.dcount[P];
		vc = MMC5Sound.vcount[P];
		for (V = MMC5Sound.BC[P]; V < ts; V++) {
			if (dc < rthresh)
				WaveHi[V] += amp;
			vc--;
			if (vc <= 0) { /* Less than zero when first started. */
				vc = wl;
				dc = (dc + 1) & 7;
			}
		}
		MMC5Sound.dcount[P] = dc;
		MMC5Sound.vcount[P] = vc;
	}
	MMC5Sound.BC[P] = ts;
}

void MMC5RunSoundHQ(void) {
	RunSquares();
	Do5PCMHQ();
	MMC5Sound.step -= sound_timestamp;
}

static void MMC5HiSync(int32_t ts) {
	int x;
	for (x = 0; x < 3; x++)
		MMC5Sound.BC[x] = ts;
}

void MMC5RunSound(int Count) {
	int x;
	RunSquares();
	Do5PCM();
	MMC5Sound.step -= sound_timestamp;
	for (x = 0; x < 3; x++)
		MMC5Sound.BC[x] = Count;
}

static void Mapper5_ESI(void) {
	GameExpSound.RChange = Mapper5_ESI;
	if (FSettings.SndRate) {
		if (FSettings.soundq >= 1) {
			sfun = Do5SQHQ;
			psfun = Do5PCMHQ;
		} else {
			sfun = Do5SQ;
			psfun = Do5PCM;
		}
	} else {
		sfun = 0;
		psfun = 0;
	}
	memset(MMC5Sound.BC, 0, sizeof(MMC5Sound.BC));
	memset(MMC5Sound.vcount, 0, sizeof(MMC5Sound.vcount));
	GameExpSound.HiSync = MMC5HiSync;
}

void NSFMMC5_Init(void) {
	memset(&MMC5Sound, 0, sizeof(MMC5Sound));
	PCMControl = PCMTripped = 0;
	mul[0] = mul[1] = 0;
	/* Also run by a reset. */
	if (!ExRAM)
		ExRAM = (uint8_t*)FCEU_gmalloc(1024);
	memset(ExRAM, 0, 1024);
	Mapper5_ESI();
	GameStateRestore = MMC5_SoundRestore;
	AddExState(ExRAM, 1024, 0, "ERAM");
	AddExState(&mul[0], 1, 0, "MUL1");
	AddExState(&mul[1], 1, 0, "MUL2");
	AddExState(MMC5_SoundRegs, ~0, 0, 0);
	SetWriteHandler(0x5c00, 0x5fef, MMC5_ExRAMWr);
	SetReadHandler(0x5c00, 0x5fef, MMC5_ExRAMRd);
	MMC5HackCHRMode = 2;
	SetWriteHandler(0x5000, 0x5015, Mapper5_SW);
	SetReadHandler(0x5010, 0x5015, MMC5_read);
	SetWriteHandler(0x5205, 0x5206, Mapper5_write);
	SetReadHandler(0x5205, 0x5206, MMC5_read);
}

void NSFMMC5_Close(void);
void NSFMMC5_Close(void) {
	if (WRAM)
		FCEU_gfree(WRAM);
	WRAM = NULL;
	FCEU_gfree(ExRAM);
	ExRAM = NULL;
}

/* Cart-side close. GenMMC5_Init allocates WRAM (optional), MMC5fill, and
 * ExRAM. Without this, every MMC5 cart load/unload cycle leaks 2-66 KB. */
static void GenMMC5_Close(void) {
	if (WRAM)
		FCEU_gfree(WRAM);
	WRAM = NULL;
	if (MMC5fill)
		FCEU_gfree(MMC5fill);
	MMC5fill = NULL;
	if (ExRAM)
		FCEU_gfree(ExRAM);
	ExRAM = NULL;
}

static void GenMMC5Reset(void) {
	int x;

	for (x = 0; x < 4; x++) PRGBanks[x] = ~0;
	for (x = 0; x < 8; x++) CHRBanksA[x] = ~0;
	for (x = 0; x < 4; x++) CHRBanksB[x] = ~0;
	WRAMMaskEnable[0] = WRAMMaskEnable[1] = ~0;

	mmc5psize = mmc5vsize = 3;
	CHRMode = 0;
	WRAMPage = mmc5ABMode = 0;
	IRQScanline = IRQEnable = MMC5IRQR = MMC5LineCounter = 0;
	mul[0] = mul[1] = 0;
	MMC50x5130 = 0;
	memset(&MMC5Sound, 0, sizeof(MMC5Sound));
	PCMControl = PCMTripped = 0;

	NTAMirroring = NTFill = ATFill = 0xFF;

	MMC5Synco();

	SetWriteHandler(0x4020, 0x5bff, Mapper5_write);
	SetReadHandler(0x4020, 0x5bff, MMC5_read);

	SetWriteHandler(0x5c00, 0x5fff, MMC5_ExRAMWr);
	SetReadHandler(0x5c00, 0x5fff, MMC5_ExRAMRd);

	SetWriteHandler(0x6000, 0xFFFF, MMC5_WriteROMRAM);
	SetReadHandler(0x6000, 0xFFFF, MMC5_ReadROMRAM);

	SetWriteHandler(0x5000, 0x5015, Mapper5_SW);
	SetWriteHandler(0x5205, 0x5206, Mapper5_write);
	SetReadHandler(0x5205, 0x5206, MMC5_read);

/*	GameHBIRQHook=MMC5_hb; */
/*	FCEU_CheatAddRAM(8, 0x6000, WRAM); */
	FCEU_CheatAddRAM(1, 0x5c00, ExRAM);
}

/* TODO: Clean this up. State variables are expanded for
 * big-endian compatibility when saving and loading states */
static SFORMAT MMC5_StateRegs[] = {
	{ &PRGBanks[0], 1, "PRG1" },
	{ &PRGBanks[1], 1, "PRG2" },
	{ &PRGBanks[2], 1, "PRG3" },
	{ &PRGBanks[3], 1, "PRG4" },

	{ &CHRBanksA[0], 2 | FCEUSTATE_RLSB, "CRA1" },
	{ &CHRBanksA[1], 2 | FCEUSTATE_RLSB, "CRA2" },
	{ &CHRBanksA[2], 2 | FCEUSTATE_RLSB, "CRA3" },
	{ &CHRBanksA[3], 2 | FCEUSTATE_RLSB, "CRA4" },
	{ &CHRBanksA[4], 2 | FCEUSTATE_RLSB, "CRA5" },
	{ &CHRBanksA[5], 2 | FCEUSTATE_RLSB, "CRA6" },
	{ &CHRBanksA[6], 2 | FCEUSTATE_RLSB, "CRA7" },
	{ &CHRBanksA[7], 2 | FCEUSTATE_RLSB, "CRA8" },

	{ &CHRBanksB[0], 2 | FCEUSTATE_RLSB, "CRB1" },
	{ &CHRBanksB[1], 2 | FCEUSTATE_RLSB, "CRB2" },
	{ &CHRBanksB[2], 2 | FCEUSTATE_RLSB, "CRB3" },
	{ &CHRBanksB[3], 2 | FCEUSTATE_RLSB, "CRB4" },

	{ &WRAMPage, 1, "WRMP" },
	{ &WRAMMaskEnable[0], 1, "WRM1" },
	{ &WRAMMaskEnable[1], 1, "WRM2" },
	{ &mmc5ABMode, 1, "ABMD" },
	{ &IRQScanline, 1, "IRQS" },
	{ &IRQEnable, 1, "IRQE" },
	{ &CHRMode, 1, "CHRM" },
	{ &NTAMirroring, 1, "NTAM" },
	{ &NTFill, 1, "NTFL" },
	{ &ATFill, 1, "ATFL" },

	/* zero 17-apr-2013 - added */
	{ &MMC5IRQR, 1, "IRQR" },
	{ &MMC5LineCounter, 1, "LCTR" },
	{ &mmc5psize, 1, "PSIZ" },
	{ &mmc5vsize, 1, "VSIZ" },

	{ &mul[0], 1, "MUL1" },
	{ &mul[1], 1, "MUL2" },

	{ &MMC5ROMWrProtect[0], 1, "WRP1" },
	{ &MMC5ROMWrProtect[1], 1, "WRP2" },
	{ &MMC5ROMWrProtect[2], 1, "WRP3" },
	{ &MMC5ROMWrProtect[3], 1, "WRP4" },

	{ &MMC5MemIn[0], 1, "MMI1" },
	{ &MMC5MemIn[1], 1, "MMI2" },
	{ &MMC5MemIn[2], 1, "MMI3" },
	{ &MMC5MemIn[3], 1, "MMI4" },
	{ &MMC5MemIn[4], 1, "MMI5" },

	{ 0 }
};

static void GenMMC5_Init(CartInfo *info, int wsize, int battery) {
	if (wsize) {
		WRAM = (uint8_t*)FCEU_gmalloc(wsize * 1024);
		SetupCartPRGMapping(0x10, WRAM, wsize * 1024, 1);
		AddExState(WRAM, wsize * 1024, 0, "WRAM");
	}

	MMC5fill = (uint8_t*)FCEU_gmalloc(1024);
	ExRAM = (uint8_t*)FCEU_gmalloc(1024);

	AddExState(ExRAM, 1024, 0, "ERAM");
	AddExState(&MMC5HackSPMode, 1, 0, "SPLM");
	AddExState(&MMC5HackSPScroll, 1, 0, "SPLV"); /* in lines; SPLS had it in tiles */
	AddExState(&MMC5HackSPPage, 1, 0, "SPLP");
	AddExState(&MMC50x5130, 1, 0, "5130");
	AddExState(MMC5_StateRegs, ~0, 0, 0);
	AddExState(MMC5_SoundRegs, ~0, 0, 0);

	MMC5WRAMsize = wsize ? (wsize / 8) : 0;
	BuildWRAMSizeTable();
	GameStateRestore = MMC5_StateRestore;
	info->Power = GenMMC5Reset;
	info->Close = GenMMC5_Close;

	if (battery) {
		info->SaveGame[0] = WRAM;
		if (info->iNES2 && info->PRGRamSaveSize)
			/* NES 2.0 declares the battery-backed size explicitly; honor it
			 * (clamped to the allocation) so larger homebrew configurations
			 * such as the 64K PRG-RAM used by Risa Tracker persist fully
			 * instead of being truncated to the commercial 8K/32K sizes. */
			info->SaveGameLen[0] = ((uint32_t)info->PRGRamSaveSize < (uint32_t)wsize * 1024)
			                       ? (uint32_t)info->PRGRamSaveSize
			                       : (uint32_t)wsize * 1024;
		else if (wsize <= 16)
			info->SaveGameLen[0] = 8192;
		else
			info->SaveGameLen[0] = 32768;
	}

	MMC5HackVROMMask = CHRmask4[0];
	MMC5HackExNTARAMPtr = ExRAM;
	MMC5Hack = 1;
	MMC5HackVROMPTR = CHRptr[0];
	MMC5HackCHRMode = 0;
	MMC5HackSPMode = MMC5HackSPScroll = MMC5HackSPPage = 0;
	Mapper5_ESI();
}

void Mapper5_Init(CartInfo *info) {
	WRAMSIZE = 64;
	if (info->iNES2) {
		WRAMSIZE = (info->PRGRamSize + info->PRGRamSaveSize) / 1024;
		if (WRAMSIZE && WRAMSIZE < 8) WRAMSIZE = 8;
		else if (WRAMSIZE > 64) WRAMSIZE = 64;
	}
	GenMMC5_Init(info, WRAMSIZE, info->battery);
}

/* ELROM seems to have 0KB of WRAM
 * EKROM seems to have 8KB of WRAM, battery-backed
 * ETROM seems to have 16KB of WRAM, battery-backed
 * EWROM seems to have 32KB of WRAM, battery-backed
 */

void ELROM_Init(CartInfo *info) {
	GenMMC5_Init(info, 0, 0);
}

void EKROM_Init(CartInfo *info) {
	GenMMC5_Init(info, 8, info->battery);
}

void ETROM_Init(CartInfo *info) {
	GenMMC5_Init(info, 16, info->battery);
}

void EWROM_Init(CartInfo *info) {
	GenMMC5_Init(info, 32, info->battery);
}
