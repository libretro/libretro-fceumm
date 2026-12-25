/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2025 NewRisingSun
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
#include "cartram.h"

/* The work RAM and, right after it, the CHR RAM: a battery may keep both,
 * and the frontend takes one block. */
static uint8_t *CartRAMData = NULL;
uint32_t CHRRAMSize = 0;
uint32_t WRAMSize = 0;

static void CartRAM_close (void) {
	if (CartRAMData)
		FCEU_gfree(CartRAMData);
	CartRAMData = NULL;
}

void CartRAM_init (CartInfo *info, uint8_t defaultWRAMSizeKiB, uint8_t defaultCHRRAMSizeKiB) {
	uint8_t *CHRRAMData;

	WRAMSize = CartInfo_PRGRAM_bytes(info, (uint32_t)defaultWRAMSizeKiB * 1024);
	CHRRAMSize = CartInfo_CHRRAM_bytes(info, (uint32_t)defaultCHRRAMSizeKiB * 1024);
	if (ROM_size == 0) CHRRAMSize = 0; /* If there is no CHR-ROM, then any CHR-RAM will not be "extra" and therefore will be handled by ines.c, not here. */
	if (!WRAMSize && !CHRRAMSize)
		return;

	CartRAMData = (uint8_t*)FCEU_gmalloc(WRAMSize + CHRRAMSize);
	CHRRAMData = CartRAMData + WRAMSize;
	info->Close = CartRAM_close;
	if (WRAMSize) {
		SetupCartPRGMapping(0x10, CartRAMData, WRAMSize, 1);
		AddExState(CartRAMData, WRAMSize, 0, "WRAM");
		if (info->battery && (info->PRGRamSaveSize || !info->iNES2)) {
			info->SaveGame[0] = CartRAMData;
			info->SaveGameLen[0] = info->iNES2? (uint32_t)info->PRGRamSaveSize: WRAMSize;
		}
	}
	if (CHRRAMSize) {
		SetupCartCHRMapping(0x10, CHRRAMData, CHRRAMSize, 1);
		AddExState(CHRRAMData, CHRRAMSize, 0, "CRAM");
		if (info->battery && (info->CHRRamSaveSize || !info->iNES2)) {
			uint32_t size = info->iNES2? (uint32_t)info->CHRRamSaveSize: CHRRAMSize;
			if (info->SaveGameLen[0])
				info->SaveGameLen[0] = WRAMSize + size;
			else {
				info->SaveGame[0] = CHRRAMData;
				info->SaveGameLen[0] = size;
			}
		}
	}
}

void CHRRAM_init (CartInfo *info, uint8_t defaultCHRRAMSizeKiB) {
	CartRAM_init(info, 0, defaultCHRRAMSizeKiB);
}

void WRAM_init (CartInfo *info, uint8_t defaultWRAMSizeKiB) {
	CartRAM_init(info, defaultWRAMSizeKiB, 0);
}
