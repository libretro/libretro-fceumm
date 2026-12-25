/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2007 CaH4e3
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
 * FDS Conversion
 *
 * Meikyuu Jin Dababa
 * Bubble Bobble Kaiser
 *
 */

#include "mapinc.h"

static uint8_t reg;

/* There are four: 1 and 3 have CHR RAM, 2 and 4 bank ROM; 4 only that. */
static uint8_t type;

static SFORMAT StateRegs[] =
{
	{ &reg, 1, "REG" },
	{ 0 }
};

static void Sync(void) {
	setprg8(0x6000, type == 4 ? ~0 : reg);
	setprg32(0x8000, ~0);
	setchr8(type & 1 ? 0 : reg);
}

static DECLFW(M108Write) {
	reg = V;
	Sync();
}

static void M108Power(void) {
	Sync();
	SetReadHandler(0x6000, 0x7FFF, CartBR);
	SetReadHandler(0x8000, 0xFFFF, CartBR);
	SetWriteHandler(type == 1 ? 0xF000 : type == 2 ? 0xE000 : 0x8000, 0xFFFF, M108Write);
}

static void StateRestore(int version) {
	Sync();
}

void Mapper108_Init(CartInfo *info) {
	type = info->submapper;
	if (type < 1 || type > 4) { /* an iNES header leaves it to be told by these */
		if (info->CHRRomSize)
			type = info->CHRRomSize > 16384 ? 2 : 4;
		else
			type = (info->mirror & 1) ? 3 : 1;
	}
	info->Power = M108Power;
	GameStateRestore = StateRestore;
	AddExState(&StateRegs, ~0, 0, 0);
}
