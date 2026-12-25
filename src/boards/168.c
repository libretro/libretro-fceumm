/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2009 CaH4e3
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
 *
 * RacerMate Challenge II
 *
 */

#include "mapinc.h"

static uint8_t reg;
static uint8_t held;	/* the interrupt, and its counter at 0 */
static int32_t counter;
static uint8_t *CHRRAM = NULL;
static uint32_t CHRRAMSIZE;

static SFORMAT StateRegs[] =
{
	{ &reg, 1, "REGS" },
	{ &held, 1, "HELD" },
	{ &counter, 4 | FCEUSTATE_RLSB, "CNTR" },
	{ 0 }
};

static void Sync(void) {
	setchr4r(0x10, 0x0000, 0);
	setchr4r(0x10, 0x1000, reg & 0x0f);
	setprg16(0x8000, reg >> 6);
	setprg16(0xc000, ~0);
}

static DECLFW(M168Write) {
	reg = V;
	Sync();
}

/* The high bit of a counter of 2048 cycles is the interrupt. */
static DECLFW(M168WriteIRQ) {
	held = (V >> 2) & 1;
	if (held) {
		counter = 0;
		X6502_IRQEnd(FCEU_IQEXT);
	}
}

static void FP_FASTAPASS(1) M168IRQHook(int a) {
	if (held)
		return;
	counter = (counter + a) & 0x7FF;
	if (counter & 0x400)
		X6502_IRQBegin(FCEU_IQEXT);
	else
		X6502_IRQEnd(FCEU_IQEXT);
}

static DECLFW(M168Dummy) {
}

static void M168Power(void) {
	reg = 0;
	held = 0;
	counter = 0;
	Sync();
	SetWriteHandler(0x4020, 0x7fff, M168Dummy);
	SetWriteHandler(0x8000, 0xBFFF, M168Write);
	SetWriteHandler(0xC000, 0xFFFF, M168WriteIRQ);
	SetReadHandler(0x8000, 0xFFFF, CartBR);
}

static void M168Close(void) {
	if (CHRRAM)
		FCEU_gfree(CHRRAM);
	CHRRAM = NULL;
}

static void StateRestore(int version) {
	Sync();
}

void Mapper168_Init(CartInfo *info) {
	info->Power = M168Power;
	info->Close = M168Close;
	GameStateRestore = StateRestore;
	MapIRQHook = M168IRQHook;
	AddExState(&StateRegs, ~0, 0, 0);

	CHRRAMSIZE = 8192 * 8;
	CHRRAM = (uint8_t*)FCEU_gmalloc(CHRRAMSIZE);
	SetupCartCHRMapping(0x10, CHRRAM, CHRRAMSIZE, 1);
	AddExState(CHRRAM, CHRRAMSIZE, 0, "CRAM");
	if (info->battery) { /* it is for the second half */
		info->SaveGame[0] = CHRRAM + CHRRAMSIZE / 2;
		info->SaveGameLen[0] = CHRRAMSIZE / 2;
	}
}
