/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2012 CaH4e3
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

#include "mapinc.h"

static uint8_t cmdreg, preg[4], creg[8], mirr;
static uint8_t IRQa;
static int32_t IRQCount;
static uint8_t *WRAM = NULL;
static uint32_t WRAMSIZE;

static SFORMAT StateRegs[] =
{
	{ &cmdreg, 1, "CMDR" },
	{ preg, 4, "PREG" },
	{ creg, 8, "CREG" },
	{ &mirr, 1, "MIRR" },
	{ &IRQa, 1, "IRQA" },
	{ &IRQCount, 4 | FCEUSTATE_RLSB, "IRQC" },
	{ 0 }
};

static void Sync(void) {
	uint8_t i;
	if ((preg[3] & 0xC0) == 0xC0)
		setprg8r(0x10, 0x6000, preg[3] & 0x3F);
	else
		setprg8(0x6000, preg[3] & 0x3F);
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

static DECLFW(M69WRAMWrite) {
	if ((preg[3] & 0xC0) == 0xC0)
		CartBW(A, V);
}

static DECLFR(M69WRAMRead) {
	if ((preg[3] & 0xC0) == 0x40)
		return X.DB;
	else
		return CartBR(A);
}

static DECLFW(M69Write0) {
	cmdreg = V & 0xF;
}

static DECLFW(M69Write1) {
	switch (cmdreg) {
	case 0x0: creg[0] = V; Sync(); break;
	case 0x1: creg[1] = V; Sync(); break;
	case 0x2: creg[2] = V; Sync(); break;
	case 0x3: creg[3] = V; Sync(); break;
	case 0x4: creg[4] = V; Sync(); break;
	case 0x5: creg[5] = V; Sync(); break;
	case 0x6: creg[6] = V; Sync(); break;
	case 0x7: creg[7] = V; Sync(); break;
	case 0x8: preg[3] = V; Sync(); break;
	case 0x9: preg[0] = V; Sync(); break;
	case 0xA: preg[1] = V; Sync(); break;
	case 0xB: preg[2] = V; Sync(); break;
	case 0xC: mirr = V & 3; Sync();break;
	case 0xD: IRQa = V; X6502_IRQEnd(FCEU_IQEXT); break;
	case 0xE: IRQCount &= 0xFF00; IRQCount |= V; break;
	case 0xF: IRQCount &= 0x00FF; IRQCount |= V << 8; break;
	}
}

/* SUNSOFT-5/FME-7 Sound */

static uint8_t sndcmd, sreg[14];
static int32_t vcount[3];	/* cycles that are left of a half period */
static int32_t dcount[3];	/* the tone's level, in bit 0 */
static uint32_t noise;		/* shift register of 17 bits */
static int32_t noisecount;
static int32_t envcount;
static uint8_t envpos;		/* steps since the shape was written, of 64 at most */
static int32_t middle;		/* that the amplifier has found of steady levels, << 12 */

/* Where the sound has got to, in cycles and in what is written: cycles too, or
 * sixteenths of samples in low quality. It's one for all, kept thrice for the
 * states' sake. */
static int32_t aytime;
static int32_t CAYBC[3];

static SFORMAT SStateRegs[] =
{
	{ &sndcmd, 1, "SCMD" },
	{ sreg, 14, "SREG" },

/* These were excluded on Wii/GC (GEKKO) after 2018 reports of states
 * failing to load on big-endian hosts. The failures traced back to the
 * since-fixed FlipByteOrder over-iteration no-op and ReadStateChunk's
 * unchecked skip-seek, not to these entries: they are plain 4-byte
 * scalars with FCEUSTATE_RLSB, which the state layer byte-swaps
 * correctly on MSB_FIRST hosts. Register them everywhere so big-endian
 * builds save and restore the full expansion-audio state. */
	{ &dcount[0], 4 | FCEUSTATE_RLSB, "DCT0" },
	{ &dcount[1], 4 | FCEUSTATE_RLSB, "DCT1" },
	{ &dcount[2], 4 | FCEUSTATE_RLSB, "DCT2" },
	{ &vcount[0], 4 | FCEUSTATE_RLSB, "VCT0" },
	{ &vcount[1], 4 | FCEUSTATE_RLSB, "VCT1" },
	{ &vcount[2], 4 | FCEUSTATE_RLSB, "VCT2" },
	{ &CAYBC[0], 4 | FCEUSTATE_RLSB, "BC00" },
	{ &CAYBC[1], 4 | FCEUSTATE_RLSB, "BC01" },
	{ &CAYBC[2], 4 | FCEUSTATE_RLSB, "BC02" },
	{ &noise, 4 | FCEUSTATE_RLSB, "NOIS" },
	{ &noisecount, 4 | FCEUSTATE_RLSB, "NCNT" },
	{ &envcount, 4 | FCEUSTATE_RLSB, "ECNT" },
	{ &envpos, 1, "EPOS" },
	{ &middle, 4 | FCEUSTATE_RLSB, "MIDL" },

	{ 0 }
};

/* Levels as the envelope has them, 1.5 dB apart; a volume v is as 2 * v + 1. At a
 * volume of 12 it's 1.3 dB below a square of the APU, as was measured. A sixteenth
 * of these is for low quality. */
static const uint16_t levels[32] = {
	   0,    0,   39,   46,   55,   65,   78,   92,
	 110,  131,  156,  185,  220,  262,  311,  370,
	 440,  523,  622,  740,  880, 1047, 1245, 1480,
	1760, 2093, 2489, 2960, 3520, 4186, 4978, 5920
};

/* The amplifier after the three is linear up to a swing as of volume 13 and gives
 * ever less above. By measurements of 27 mixes at 1.1 kHz, which this fits within
 * 0.6 dB, and within 0.4 from volume 11 up. Entries are what half a swing loses, for
 * swings from BEND_FROM in steps of 1024. */
#define BEND_FROM	2960
#define BEND_COUNT	26
static const int16_t bends[BEND_COUNT] = {
	    0,    63,   211,   454,   768,  1127,  1515,  1921,  2339,  2765,
	 3198,  3636,  4079,  4525,  4974,  5427,  5881,  6338,  6797,  7258,
	 7720,  8185,  8650,  9117,  9585, 10054
};

#define BY_ENVELOPE	0x10
#define ENV_RAMP	32

/* These are in cycles. 0 is as 1. */
static int32_t TonePeriod(int x) {
	int32_t n = sreg[x << 1] | ((sreg[(x << 1) + 1] & 15) << 8);
	return (n ? n : 1) << 4;
}

static int32_t NoisePeriod(void) {
	int32_t n = sreg[6] & 31;
	return (n ? n : 1) << 5;
}

static int32_t EnvPeriod(void) {
	int32_t n = sreg[0xB] | (sreg[0xC] << 8);
	return (n ? n : 1) << 4;
}

/* Of the shape's bits, 8 is that it goes on after the first ramp, 4 that this goes
 * up, 2 that every other one goes the other way, and 1 that it holds. */
static int EnvLevel(int pos) {
	int shape = sreg[0xD];
	int up = shape & 4;

	if (pos & ENV_RAMP) {
		if (!(shape & 8))
			return 0;
		if (shape & 1)
			return (!up == !(shape & 2)) ? 0 : (ENV_RAMP - 1);
		if (shape & 2)
			up = !up;
	}
	pos &= ENV_RAMP - 1;
	return up ? pos : (ENV_RAMP - 1 - pos);
}

static int EnvNext(int pos, int32_t steps) {
	if ((sreg[0xD] & 9) != 8)	/* holds */
		return (pos + steps < ENV_RAMP) ? (pos + steps) : ENV_RAMP;
	return (pos + steps) & (ENV_RAMP * 2 - 1);
}

#define NOISE_STEP(n) ((n) >> 1 | (((n) ^ (n) >> 3) & 1) << 16)

/* From cycles to where they are written */
static int32_t AYPos(int32_t time) {
	if (FSettings.soundq >= 1)
		return time;
	return ((uint32_t)time << 16) / soundtsinc;
}

static void AYFill(int32_t pos, int32_t end, int32_t amp) {
	if (FSettings.soundq >= 1) {
		amp = GetExpOutput(SND_S5B, amp);
		for (; pos < end; pos++)
			WaveHi[pos] += amp;
	} else if (pos < end) {
		int32_t last = end >> 4;
		int32_t i = pos >> 4;

		amp = GetExpOutput(SND_S5B, (amp + 8) >> 4);
		if (i == last) {
			Wave[i] += amp * (end - pos);
			return;
		}
		Wave[i] += amp * (16 - (pos & 15));
		while (++i < last)
			Wave[i] += amp << 4;
		if (end & 15)
			Wave[i] += amp * (end & 15);
	}
}

static void AYChannel(int x, int32_t end) {
	int32_t tone = aytime + vcount[x];
	int32_t noise_time = aytime + noisecount;
	int32_t env_time = aytime + envcount;
	int32_t pos = CAYBC[0];
	int32_t period = TonePeriod(x);
	uint32_t bits = noise;
	int env = envpos;
	int by_env = sreg[8 + x] & BY_ENVELOPE;
	int tone_off = (sreg[7] >> x) & 1;
	int noise_off = (sreg[7] >> (3 + x)) & 1;
	int phase = dcount[x] & 1;
	int level = by_env ? EnvLevel(env) : (((sreg[8 + x] & 15) << 1) + 1);
	int now, last;

	if (!(sreg[8 + x] & 31) || (tone_off && noise_off && !by_env)) {
		/* nothing changes but the phase */
		int32_t count = 0;

		if (tone < end)
			count = (end - tone + period - 1) / period;
		if (level > 1)
			AYFill(pos, AYPos(end), levels[level]);
		dcount[x] = phase ^ (count & 1);
		vcount[x] = tone + count * period - end;
		return;
	}

	last = ((phase | tone_off) & (bits | noise_off) & 1) ? level : 0;
	for (;;) {
		int32_t time = tone;

		if (!noise_off && noise_time < time)
			time = noise_time;
		if (by_env && env_time < time)
			time = env_time;
		if (time >= end)
			break;
		if (time == tone) {
			phase ^= 1;
			tone += period;
		}
		if (time == noise_time) {
			bits = NOISE_STEP(bits);
			noise_time += NoisePeriod();
		}
		if (time == env_time) {
			env = EnvNext(env, 1);
			env_time += EnvPeriod();
			if (by_env)
				level = EnvLevel(env);
		}
		now = ((phase | tone_off) & (bits | noise_off) & 1) ? level : 0;
		if (now != last) {
			int32_t to = AYPos(time);

			if (last > 1)
				AYFill(pos, to, levels[last]);
			pos = to;
			last = now;
		}
	}
	if (last > 1)
		AYFill(pos, AYPos(end), levels[last]);
	dcount[x] = phase;
	vcount[x] = tone - end;
}

/* What the amplifier adds at x, which is how far the mix is from its middle */
static int32_t AYBend(int32_t x) {
	int32_t swing = (x < 0 ? -x : x) * 2 - BEND_FROM;
	int32_t i, y;

	if (swing <= 0)
		return 0;
	i = swing >> 10;
	if (i > BEND_COUNT - 2) {
		i = BEND_COUNT - 2;
		swing = (BEND_COUNT - 1) << 10;
	}
	y = bends[i] + (((bends[i + 1] - bends[i]) * (swing - (i << 10))) >> 10);
	return x < 0 ? y : -y;
}

/* If the envelope goes on, and not just holds */
static int EnvMoves(void) {
	return (sreg[0xD] & 9) == 8 || envpos < ENV_RAMP;
}

/* If a channel has neither tone, noise nor an envelope that moves */
static int AYIsSteady(int x) {
	return ((sreg[7] >> x) & 9) == 9 && (!(sreg[8 + x] & BY_ENVELOPE) || !EnvMoves());
}

/* Of all that are so */
static int32_t SteadyLevel(void) {
	int32_t sum = 0;
	int x;

	for (x = 0; x < 3; x++)
		if (AYIsSteady(x))
			sum += levels[(sreg[8 + x] & BY_ENVELOPE) ? EnvLevel(envpos) : (((sreg[8 + x] & 15) << 1) + 1)];
	return sum;
}

/* If together they can go to where the amplifier isn't linear. off is how far steady
 * channels are from their middle. */
static int AYIsLoud(int32_t off) {
	int32_t swing = (off < 0 ? -off : off) * 2;
	int x;

	for (x = 0; x < 3; x++) {
		if (AYIsSteady(x))
			continue;
		if (sreg[8 + x] & BY_ENVELOPE)
			swing += levels[EnvMoves() ? (ENV_RAMP - 1) : EnvLevel(envpos)];
		else
			swing += levels[((sreg[8 + x] & 15) << 1) + 1];
	}
	return swing > BEND_FROM;
}

/* All channels at once, through the amplifier. A square is around 0 for it. */
static void AYLoud(int32_t end, int32_t off) {
	int32_t tones[3], periods[3];
	int32_t noise_time = aytime + noisecount;
	int32_t env_time = aytime + envcount;
	int32_t env_middle = EnvMoves() ? (levels[ENV_RAMP - 1] / 5) : 0;
	int32_t pos = CAYBC[0];
	uint32_t bits = noise;
	int env = envpos;
	int with_noise = 0, with_env = 0;
	int x;

	for (x = 0; x < 3; x++) {
		tones[x] = aytime + vcount[x];
		periods[x] = TonePeriod(x);
		if (sreg[8 + x] & 31) {
			with_noise |= !((sreg[7] >> (3 + x)) & 1);
			with_env |= sreg[8 + x] & BY_ENVELOPE;
		}
	}

	for (;;) {
		int32_t mid = off, sum = 0, time, to;

		for (x = 0; x < 3; x++) {
			int vol = sreg[8 + x];
			int tone_off = (sreg[7] >> x) & 1;
			int noise_off = (sreg[7] >> (3 + x)) & 1;
			int32_t level = levels[(vol & BY_ENVELOPE) ? EnvLevel(env) : (((vol & 15) << 1) + 1)];
			int32_t amp = ((dcount[x] | tone_off) & (bits | noise_off) & 1) ? level : 0;

			if (!(tone_off & noise_off))
				mid += amp - (level >> (2 - tone_off - noise_off));
			else if ((vol & BY_ENVELOPE) && env_middle)
				mid += amp - env_middle;
			sum += amp;
		}
		sum += AYBend(mid);

		time = (tones[0] < tones[1]) ? tones[0] : tones[1];
		if (tones[2] < time)
			time = tones[2];
		if (with_noise && noise_time < time)
			time = noise_time;
		if (with_env && env_time < time)
			time = env_time;

		to = AYPos((time < end) ? time : end);
		if (sum)
			AYFill(pos, to, sum);
		pos = to;
		if (time >= end)
			break;

		for (x = 0; x < 3; x++)
			if (time == tones[x]) {
				dcount[x] ^= 1;
				tones[x] += periods[x];
			}
		if (time == noise_time) {
			bits = NOISE_STEP(bits);
			noise_time += NoisePeriod();
		}
		if (time == env_time) {
			env = EnvNext(env, 1);
			env_time += EnvPeriod();
		}
	}

	for (x = 0; x < 3; x++)
		vcount[x] = tones[x] - end;
}

static int NoiseHeard(void) {
	int x;

	for (x = 0; x < 3; x++)
		if (!((sreg[7] >> (3 + x)) & 1) && (sreg[8 + x] & 31))
			return 1;
	return 0;
}

static void AYRun(void) {
	int32_t end = SOUNDTS;
	int32_t length = end - aytime;
	int32_t steady, off;
	int x;

	if (!FSettings.SndRate || length <= 0)
		return;

	/* What gets to the amplifier has no DC: levels that are written to a steady
	 * channel are around where they were in the last 8 ms. */
	steady = SteadyLevel();
	off = steady - (middle >> 12);
	middle += ((steady << 12) - middle) / (length + 14240) * length;

	if (AYIsLoud(off))
		AYLoud(end, off);
	else
		for (x = 0; x < 3; x++)
			AYChannel(x, end);

	envcount -= length;
	if (envcount < 0) {
		int32_t period = EnvPeriod();
		int32_t count = (period - 1 - envcount) / period;

		envpos = EnvNext(envpos, count);
		envcount += count * period;
	}
	noisecount -= length;
	if (noisecount < 0) {
		int32_t period = NoisePeriod();

		if (!NoiseHeard())	/* nobody can tell which bits were left out */
			noisecount += (period - 1 - noisecount) / period * period;
		else
			for (; noisecount < 0; noisecount += period)
				noise = NOISE_STEP(noise);
	}
	aytime = end;
	CAYBC[0] = CAYBC[1] = CAYBC[2] = AYPos(end);
}

/* Also when states are loaded, in low quality as well */
static void AYHiSync(int32_t pos) {
	CAYBC[0] = CAYBC[1] = CAYBC[2] = pos;
	aytime = (FSettings.soundq >= 1) ? pos : (int32_t)((soundtsinc * (uint32_t)pos) >> 16);
}

static void AYSound(int Count) {
	AYRun();
	AYHiSync(Count);
}

static void AYFillOn(void) {
	GameExpSound.Fill = AYSound;
	GameExpSound.HiFill = AYRun;
}

/* A period that is changed counts from where the last one began. */
static void AYNewCount(int32_t *count, int32_t from, int32_t to) {
	*count += to - from;
	if (*count < 0)
		*count = 0;
}

static DECLFW(M69SWrite0) {
	sndcmd = V;
}

static DECLFW(M69SWrite1) {
	int32_t from;

	if (sndcmd >= 14)
		return;
	AYFillOn();
	AYRun();
	switch (sndcmd) {
	case 0: case 1: case 2: case 3: case 4: case 5:
		from = TonePeriod(sndcmd >> 1);
		sreg[sndcmd] = V;
		AYNewCount(&vcount[sndcmd >> 1], from, TonePeriod(sndcmd >> 1));
		break;
	case 6:
		from = NoisePeriod();
		sreg[6] = V;
		AYNewCount(&noisecount, from, NoisePeriod());
		break;
	case 0xB: case 0xC:
		from = EnvPeriod();
		sreg[sndcmd] = V;
		AYNewCount(&envcount, from, EnvPeriod());
		break;
	case 0xD:
		sreg[0xD] = V;
		envpos = 0;
		envcount = EnvPeriod();
		break;
	default:
		sreg[sndcmd] = V;
		break;
	}
}

static void Mapper69_ESI(void) {
	GameExpSound.RChange = Mapper69_ESI;
	GameExpSound.HiSync = AYHiSync;
	memset(CAYBC, 0, sizeof(CAYBC));
	aytime = 0;
}

static void AYPower(void) {
	sndcmd = 0;
	memset(sreg, 0, sizeof(sreg));
	memset(dcount, 0, sizeof(dcount));
	memset(vcount, 0, sizeof(vcount));
	noise = 1;
	noisecount = envcount = 0;
	envpos = 0;
	middle = 0;
}

/* SUNSOFT-5/FME-7 Sound */

static void M69Power(void) {
	cmdreg = mirr = 0;
	memset(preg, 0, sizeof(preg));
	memset(creg, 0, sizeof(creg));
	AYPower();
	IRQCount = 0xFFFF;
	IRQa = 0;
	Sync();
	SetReadHandler(0x6000, 0x7FFF, M69WRAMRead);
	SetWriteHandler(0x6000, 0x7FFF, M69WRAMWrite);
	SetReadHandler(0x8000, 0xFFFF, CartBR);
	SetWriteHandler(0x8000, 0x9FFF, M69Write0);
	SetWriteHandler(0xA000, 0xBFFF, M69Write1);
	SetWriteHandler(0xC000, 0xDFFF, M69SWrite0);
	SetWriteHandler(0xE000, 0xFFFF, M69SWrite1);
	FCEU_CheatAddRAM(WRAMSIZE >> 10, 0x6000, WRAM);
}

static void M69Close(void) {
	if (WRAM)
		FCEU_gfree(WRAM);
	WRAM = NULL;
}

static void M69IRQHook(int a) {
	if (IRQa) {
		IRQCount -= a;
		if (IRQCount <= 0) {
			X6502_IRQBegin(FCEU_IQEXT); IRQa = 0; IRQCount = 0xFFFF;
		}
	}
}

static int32_t M69IRQAhead(void) {
	return IRQa ? IRQCount : X6502_NEVER;
}

static void SoundRestore(int version) {
	int x;

	for (x = 0; x < 3; x++) {
		dcount[x] &= 1;
		/* Low quality once counted in finer steps. */
		if (vcount[x] < 0 || vcount[x] > TonePeriod(x))
			vcount[x] = 0;
	}
	noise &= 0x1FFFF;
	if (!noise)
		noise = 1;
	if (noisecount < 0 || noisecount > NoisePeriod())
		noisecount = 0;
	if (envcount < 0 || envcount > EnvPeriod())
		envcount = 0;
	envpos &= ENV_RAMP * 2 - 1;
	if (middle < 0 || middle > (5920 * 3) << 12)
		middle = 0;

	x = CAYBC[0];
	if (x < 0 || x > (FSettings.soundq >= 1 ? 0xFFFF : 15))
		x = 0;
	AYHiSync(x);
	if (sreg[8] | sreg[9] | sreg[10])
		AYFillOn();
}

static void StateRestore(int version) {
	SoundRestore(version);
	Sync();
}

void Mapper69_Init(CartInfo *info) {
	info->Power = M69Power;
	info->Close = M69Close;
	MapIRQHook = M69IRQHook;
	X6502_SetMapIRQAhead(M69IRQHook, M69IRQAhead);
	WRAMSIZE = 8192;
	WRAM = (uint8_t*)FCEU_gmalloc(WRAMSIZE);
	SetupCartPRGMapping(0x10, WRAM, WRAMSIZE, 1);
	AddExState(WRAM, WRAMSIZE, 0, "WRAM");
	if (info->battery) {
		info->SaveGame[0] = WRAM;
		info->SaveGameLen[0] = WRAMSIZE;
	}
	GameStateRestore = StateRestore;
	Mapper69_ESI();
	AddExState(&StateRegs, ~0, 0, 0);
	AddExState(&SStateRegs, ~0, 0, 0);
}

void NSFAY_Init(void) {
	AYPower();
	GameStateRestore = SoundRestore;
	SetWriteHandler(0xC000, 0xDFFF, M69SWrite0);
	SetWriteHandler(0xE000, 0xFFFF, M69SWrite1);
	Mapper69_ESI();
	AddExState(&SStateRegs, ~0, 0, 0);
}
