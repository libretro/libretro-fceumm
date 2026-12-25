/* FCEUmm - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 * Copyright (C) 2020
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 */

#include "mapinc.h"

static uint8_t line;	/* of the PPU's A10 to A13, which selects a half of the RAM */

static void M218Power(void) {
	int i;
	for (i = 0; i < 8; i++)
		setchr1(i * 0x400, (i >> line) & 1);
	setprg32(0x8000, 0);
	SetReadHandler(0x8000, 0xFFFF, CartBR);
}

void Mapper218_Init(CartInfo* info) {
	line = (head.ROM_type & 0x08) ? 2 + (head.ROM_type & 0x01) : (~head.ROM_type & 0x01);
	if (head.ROM_type & 0x08)
		SetupCartMirroring(MI_0 + (head.ROM_type & 0x01), 1,  NULL);
	SetupCartCHRMapping(0, NTARAM, 2048, 1);
	info->Power = M218Power;
}
