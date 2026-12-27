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

#ifndef _X6502H
#define _X6502H

#include "x6502struct.h"

void X6502_Run(int32_t cycles);
/* The same as X6502_Run, step, and X6502_Run for as many as it returned, and
 * so on until that is 0. Steps that nothing but a handler could tell the
 * absence of can wait for the next one: ahead returns how many cycles past
 * the next step the first is that can't. */
void X6502_RunSteps(int32_t cycles, int32_t (*step)(void), int32_t (*ahead)(void));

extern uint32_t timestamp;
extern uint32_t x6502_sound_lag;
/* The APU's clock: CPU cycles not run overclocked. */
#define sound_timestamp ((uint32_t)(timestamp - x6502_sound_lag))
extern uint32_t x6502_sound_ts_state;
/* timestamp * 48 + X.count; constant while the CPU runs. */
extern int32_t x6502_count_base;
extern X6502 X;
extern uint8_t encryptOpcodes;
extern uint8_t encryptOpcodesConfig;

#define N_FLAG  0x80
#define V_FLAG  0x40
#define U_FLAG  0x20
#define B_FLAG  0x10
#define D_FLAG  0x08
#define I_FLAG  0x04
#define Z_FLAG  0x02
#define C_FLAG  0x01

/* Gets every instruction's cycles as it is fetched. */
extern void FP_FASTAPASS(1) (*MapIRQHook)(int a);
/* For a hook that only counts cycles until an interrupt: ahead returns how
 * many it takes at least from now to the next, or X6502_NEVER. The hook then
 * only runs for that instruction and before handlers, with all the cycles
 * since the last time. */
#define X6502_NEVER 0x7FFFFFFF
void X6502_SetMapIRQAhead(void FP_FASTAPASS(1) (*hook)(int a), int32_t (*ahead)(void));
/* Whether there is a hook that has to run for each */
int X6502_HookIsWatching(void);
/* ahead, for a counter of scanlines of 341 dots with 'dots' to the next step,
 * the 'steps'th of which interrupts */
int32_t X6502_ScanlinesAhead(int32_t dots, int32_t steps);

#define NTSC_CPU (dendy ? 1773447.467 : 1789772.7272727272727272)
#define PAL_CPU  1662607.125

#define FCEU_IQEXT      0x001
#define FCEU_IQEXT2     0x002
/* ... */
#define FCEU_IQRESET    0x020
#define FCEU_IQNMI2  0x040	/* Delayed NMI, gets converted to *_IQNMI */
#define FCEU_IQNMI  0x080
#define FCEU_IQDPCM     0x100
#define FCEU_IQFCOUNT   0x200
#define FCEU_IQTEMP     0x800

void X6502_Init(void);
/* To be called when these entries of the handler tables change, and when
 * the cart maps a 2 KiB page elsewhere. */
void X6502_HandlersChanged(int32_t start, int32_t end);
void X6502_PageChanged(int p);
void X6502_Reset(void);
void X6502_Power(void);
/* Moves the frame's cycles out of timestamp and sound_timestamp,
 * keeping the CPU's counters. */
void X6502_Rebase(void);

/* Cycles since the opcode that runs was fetched, for handlers. */
int32_t X6502_OpCycles(void);
extern int32_t x6502_op_cycles, x6502_dma_cycles;

/* The CPU does nothing for some cycles, for handlers. */
void X6502_Wait(int32_t cycles);
/* Fill in and take back X.count, X.tcount and x6502_sound_ts_state, the
 * counters as savestates store them. */
void X6502_SaveState(void);
void X6502_LoadState(void);

void TriggerNMI(void);
void TriggerNMI2(void);

uint8_t FASTAPASS(1) X6502_DMR(uint32_t A);
void FASTAPASS(2) X6502_DMW(uint32_t A, uint8_t V);

void FASTAPASS(1) X6502_IRQBegin(int w);
void FASTAPASS(1) X6502_IRQEnd(int w);

#endif
