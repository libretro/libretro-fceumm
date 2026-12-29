/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2012 CaH4e3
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

#include "mapinc.h"
#include "vrc7_fm.h"

static uint8_t playing;
static uint8_t soundoff;	/* it's held in reset */
static vrc7_fm_t fm;
static vrc7_fm_state_t fmstate;	/* its state at the end of a frame, for states */
static uint8_t vrc7idx, preg[3], creg[8], mirr;
static uint8_t IRQLatch, IRQa, IRQd;
static int32_t IRQCount, CycleCount;
static uint8_t *WRAM = NULL;
static uint32_t WRAMSIZE;

static SFORMAT StateRegs[] =
{
	{ &vrc7idx, 1, "VRCI" },
	{ preg, 3, "PREG" },
	{ creg, 8, "CREG" },
	{ &mirr, 1, "MIRR" },
	{ &IRQa, 1, "IRQA" },
	{ &IRQd, 1, "IRQD" },
	{ &IRQLatch, 1, "IRQL" },
	{ &IRQCount, 4 | FCEUSTATE_RLSB, "IRQC" },
	{ &CycleCount, 4 | FCEUSTATE_RLSB, "CYCC" },
	{ 0 }
};

/* VRC7 Sound */

#define SAMPLE 36		/* cycles */
#define LEVEL 1196

static int32_t fmcount;		/* cycles until the next sample */
static int32_t fmlast;		/* the one that is heard */

/* Where the sound has got to, in cycles and in what is written: cycles too, or
 * sixteenths of samples in low quality */
static int32_t fmtime;
static int32_t fmpos;

static int32_t VRC7Pos(int32_t time) {
	if (FSettings.soundq >= 1)
		return time;
	return ((uint32_t)time << 16) / soundtsinc;
}

static void VRC7Add(int32_t pos, int32_t end, int32_t sample) {
	int32_t amp;

	if (!sample || pos >= end)
		return;
	/* 11 dB above a square of the APU, as was measured */
	amp = GetExpOutput(SND_VRC7, sample * LEVEL / 1024);
	if (FSettings.soundq >= 1) {
		for (; pos < end; pos++)
			WaveHi[pos] += amp;
	} else {
		int32_t last = end >> 4;
		int32_t i = pos >> 4;

		amp /= 16;
		if (i == last) {
			Wave[i] += amp * (end - pos);
			return;
		}
		Wave[i] += amp * (16 - (pos & 15));
		while (++i < last)
			Wave[i] += amp * 16;
		if (end & 15)
			Wave[i] += amp * (end & 15);
	}
}

static void VRC7Run(void) {
	int32_t mix[256];
	int32_t end = SOUNDTS;
	int32_t time = fmtime + fmcount;
	int32_t left, to;
	int i, n;

	if (!FSettings.SndRate || end <= fmtime)
		return;

	left = (time < end) ? ((end - time + SAMPLE - 1) / SAMPLE) : 0;
	while (left > 0) {
		n = (left < 256) ? left : 256;
		memset(mix, 0, n * sizeof(mix[0]));
		vrc7_fm_run(&fm, mix, n, 0x3F);
		for (i = 0; i < n; i++) {
			to = VRC7Pos(time);
			VRC7Add(fmpos, to, fmlast);
			fmpos = to;
			fmlast = mix[i];
			time += SAMPLE;
		}
		left -= n;
	}
	to = VRC7Pos(end);
	VRC7Add(fmpos, to, fmlast);
	fmpos = to;
	fmcount = time - end;
	fmtime = end;
}

/* Also when states are loaded, in low quality as well */
static void VRC7HiSync(int32_t pos) {
	fmpos = pos;
	fmtime = (FSettings.soundq >= 1) ? pos : (int32_t)((soundtsinc * (uint32_t)pos) >> 16);
}

static void VRC7Fill(int Count) {
	VRC7Run();
	VRC7HiSync(Count);
	vrc7_fm_save_state(&fm, &fmstate);
}

static void VRC7HiFill(void) {
	VRC7Run();
	vrc7_fm_save_state(&fm, &fmstate);
}

/* The chip is silent until it is first written to. */
static void VRC7Start(int start) {
	playing = start;
	GameExpSound.Fill = start ? VRC7Fill : NULL;
	GameExpSound.HiFill = start ? VRC7HiFill : NULL;
}

static void VRC7SC(void) {
	GameExpSound.RChange = VRC7SC;
	GameExpSound.HiSync = VRC7HiSync;
	fmtime = fmpos = 0;
}

static void VRC7_ESI(void) {
	VRC7SC();
	VRC7Start(0);
	vrc7_fm_init(&fm);
	vrc7_fm_save_state(&fm, &fmstate);
	fmcount = SAMPLE;
	fmlast = 0;
	soundoff = 0;
}

/* VRC7 Sound */

static void Sync(void) {
	uint8_t i;
	setprg8r(0x10, 0x6000, 0);
	setprg8(0x8000, preg[0]);
	setprg8(0xA000, preg[1]);
	setprg8(0xC000, preg[2]);
	setprg8(0xE000, ~0);
	for (i = 0; i < 8; i++)
		setchr1(i << 10, creg[i]);
	switch (mirr & 3) {
	case 0: setmirror(MI_V); break;
	case 1: setmirror(MI_H); break;
	case 2: setmirror(MI_0); break;
	case 3: setmirror(MI_1); break;
	}
}

static DECLFW(VRC7SW) {
	if (soundoff)
		return;
	if (!playing)
		VRC7Start(1);
	VRC7Run();
	vrc7_fm_write(&fm, vrc7idx, V);
}

static DECLFW(VRC7Write) {
	A |= (A & 8) << 1;	/* another two-in-oooone */
	if (A >= 0xA000 && A <= 0xDFFF) {
		A &= 0xF010;
		creg[((A >> 4) & 1) | ((A - 0xA000) >> 11)] = V;
		Sync();
	} else if (A == 0x9030) {
		VRC7SW(A, V);
	} else switch (A & 0xF010) {
		case 0x8000: preg[0] = V; Sync(); break;
		case 0x8010: preg[1] = V; Sync(); break;
		case 0x9000: preg[2] = V; Sync(); break;
		case 0x9010: vrc7idx = V; break;
		case 0xE000:
			mirr = V & 3;
			Sync();
			if (soundoff != ((V >> 6) & 1)) {
				if (playing)
					VRC7Run();
				soundoff = (V >> 6) & 1;
				if (soundoff)
					vrc7_fm_reset(&fm);
			}
			break;
		case 0xE010: IRQLatch = V; X6502_IRQEnd(FCEU_IQEXT); break;
		case 0xF000:
			/* bit 2 has it count cycles instead of scanlines */
			IRQa = (V & 2) ? V & 6 : 0;
			IRQd = V & 5;
			if (V & 2)
				IRQCount = IRQLatch;
			CycleCount = 0;
			X6502_IRQEnd(FCEU_IQEXT);
			break;
		case 0xF010:
			IRQa = (IRQd & 1) ? IRQd : 0;
			X6502_IRQEnd(FCEU_IQEXT);
			break;
		}
}

static void VRC7Power(void) {
	Sync();
	SetWriteHandler(0x6000, 0x7FFF, CartBW);
	SetReadHandler(0x6000, 0xFFFF, CartBR);
	SetWriteHandler(0x8000, 0xFFFF, VRC7Write);
	FCEU_CheatAddRAM(WRAMSIZE >> 10, 0x6000, WRAM);
}

static void VRC7Close(void) {
	if (WRAM)
		FCEU_gfree(WRAM);
	WRAM = NULL;
}

static void VRC7IRQHook(int a) {
	if (IRQa & 4) {
		IRQCount += a;
		while (IRQCount >= 0x100) {
			IRQCount += IRQLatch - 0x100;
			X6502_IRQBegin(FCEU_IQEXT);
		}
	} else if (IRQa) {
		CycleCount += a * 3;
		while (CycleCount >= 341) {
			CycleCount -= 341;
			IRQCount++;
			if (IRQCount == 0x100) {
				IRQCount = IRQLatch;
				X6502_IRQBegin(FCEU_IQEXT);
			}
		}
	}
}

static int32_t VRC7IRQAhead(void) {
	if (IRQa & 4)
		return (IRQCount < 0xFF) ? 0x100 - IRQCount : 1;
	return IRQa ? X6502_ScanlinesAhead(341 - CycleCount, 0x100 - IRQCount) : X6502_NEVER;
}

/* What of the operators was in states before, as a build with 64-bit pointers saved
 * it and as one with 32-bit pointers did */
#define OLD_WORDS_64 34
#define OLD_WORDS_32 31
#define NO_OLD_SLOTS 0xFFFFFFFFu	/* no slot begins with this */
static uint32_t oldSlots64[12][OLD_WORDS_64];
static uint32_t oldSlots32[12][OLD_WORDS_32];

static void SoundRestore(int version) {
	uint8_t regs[0x40];
	int i;

	/* All follows from the registers and the state. */
	memcpy(regs, fm.regs, sizeof(regs));
	vrc7_fm_init(&fm);
	for (i = 0; i < 8; i++)
		vrc7_fm_write(&fm, i, regs[i]);
	for (i = 0x10; i < 0x40; i++)
		if ((i & 15) < 6)
			vrc7_fm_write(&fm, i, regs[i]);
	if (oldSlots64[0][0] == NO_OLD_SLOTS && oldSlots32[0][0] == NO_OLD_SLOTS)
		vrc7_fm_load_state(&fm, &fmstate);
	else {
		/* where phase, mode and level were */
		for (i = 0; i < 12; i++) {
			if (oldSlots64[0][0] != NO_OLD_SLOTS)
				vrc7_fm_load_old_slot(&fm, i, oldSlots64[i][20], oldSlots64[i][29], oldSlots64[i][30]);
			else
				vrc7_fm_load_old_slot(&fm, i, oldSlots32[i][18], oldSlots32[i][27], oldSlots32[i][28]);
		}
		vrc7_fm_save_state(&fm, &fmstate);
		fmlast = 0;
		soundoff = 0;
	}
	oldSlots64[0][0] = oldSlots32[0][0] = NO_OLD_SLOTS;

	if (fmcount < 0 || fmcount > SAMPLE)
		fmcount = SAMPLE;
	if (fmlast < -0x6000 || fmlast > 0x6000)
		fmlast = 0;
	soundoff &= 1;
	/* A state without it leaves this as it is. */
	VRC7Start(playing != 0);
}

static void SoundStateAdd(void) {
	AddExState(&playing, 1, 0, "PLAY");
	AddExState(&soundoff, 1, 0, "SOFF");
	AddExState(&fm.regs[0x10], 6, 0, "LFQ0");
	AddExState(&fm.regs[0x20], 6, 0, "HFQ0");
	AddExState(&fm.regs[0x30], 6, 0, "VOLI");
	AddExState(&fm.regs[0x00], 8, 0, "CUSI");
	AddExState(&fmcount, 4 | FCEUSTATE_RLSB, 0, "FMCN");
	AddExState(&fmlast, 4 | FCEUSTATE_RLSB, 0, "FMLA");
	AddExState(&fmpos, 4 | FCEUSTATE_RLSB, 0, "FMPO");
	AddExState(&fmstate.clock, 4 | FCEUSTATE_RLSB, 0, "FMCL");
	AddExState(&fmstate.vibrato, 4 | FCEUSTATE_RLSB, 0, "FMVI");
	AddExState(&fmstate.tremolo, 4 | FCEUSTATE_RLSB, 0, "FMTR");
	AddExState(fmstate.phases, sizeof(fmstate.phases) | FCEUSTATE_RLSB_ARRAY(4), 0, "FMPH");
	AddExState(fmstate.outs, sizeof(fmstate.outs) | FCEUSTATE_RLSB_ARRAY(2), 0, "FMOU");
	AddExState(fmstate.states, sizeof(fmstate.states), 0, "FMST");
	AddExState(fmstate.levels, sizeof(fmstate.levels), 0, "FMLE");
	AddExState(&fmstate.test, 1, 0, "FMTE");
#define OLD (FCEUSTATE_RLSB_ARRAY(4) | FCEUSTATE_WAS_RAW | FCEUSTATE_LOADONLY)
	oldSlots64[0][0] = oldSlots32[0][0] = NO_OLD_SLOTS;
	AddExState(oldSlots64, sizeof(oldSlots64) | OLD, 0, "SLOT");
	AddExState(oldSlots32, sizeof(oldSlots32) | OLD, 0, "SLOT");
#undef OLD
}

static void StateRestore(int version) {
	/* It is kept below a scanline's length. */
	if (CycleCount < 0 || CycleCount >= 341)
		CycleCount = 0;
	IRQCount &= 0xFF;
	Sync();
	SoundRestore(version);
}

void Mapper85_Init(CartInfo *info) {
	info->Power = VRC7Power;
	info->Close = VRC7Close;
	MapIRQHook = VRC7IRQHook;
	X6502_SetMapIRQAhead(VRC7IRQHook, VRC7IRQAhead);
	WRAMSIZE = 8192;
	WRAM = (uint8_t*)FCEU_gmalloc(WRAMSIZE);
	SetupCartPRGMapping(0x10, WRAM, WRAMSIZE, 1);
	AddExState(WRAM, WRAMSIZE, 0, "WRAM");
	if (info->battery) {
		info->SaveGame[0] = WRAM;
		info->SaveGameLen[0] = WRAMSIZE;
	}
	GameStateRestore = StateRestore;
	VRC7_ESI();
	AddExState(&StateRegs, ~0, 0, 0);

	SoundStateAdd();
}

void NSFVRC7_Init(void) {
	SetWriteHandler(0x9010, 0x901F, VRC7Write);
	SetWriteHandler(0x9030, 0x903F, VRC7Write);
	vrc7idx = 0;
	VRC7_ESI();
	GameStateRestore = SoundRestore;
	AddExState(&vrc7idx, 1, 0, "VRCI");
	SoundStateAdd();
}
