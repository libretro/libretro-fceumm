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

#include <string.h>

#include "fceu.h"
#include "fceu-types.h"
#include "x6502.h"
#include "fceu.h"
#include "sound.h"
#include "cart.h"

X6502 X;

uint32_t timestamp;
/* X.count == x6502_count_base - timestamp * 48 and
 * X.tcount == timestamp - run_op_ts hold at all times, and
 * sound_timestamp is timestamp less the cycles run overclocked, so a
 * cycle only advances timestamp. X.count and X.tcount are filled in for
 * savestates only. */
uint32_t x6502_sound_lag;
uint32_t x6502_sound_ts_state;
int32_t x6502_count_base;
void FP_FASTAPASS(1) (*MapIRQHook)(int a);
static void FP_FASTAPASS(1) (*ahead_hook)(int a);
static int32_t (*hook_ahead)(void);

void X6502_SetMapIRQAhead(void FP_FASTAPASS(1) (*hook)(int a), int32_t (*ahead)(void)) {
	ahead_hook = hook;
	hook_ahead = ahead;
}

int X6502_HookIsWatching(void) {
	return MapIRQHook && MapIRQHook != ahead_hook;
}

int32_t X6502_ScanlinesAhead(int32_t dots, int32_t steps) {
	/* Not what a counter can hold, unless it comes from a bad savestate. */
	if (steps < 1 || steps > 0x100 || dots < 1 || dots > 341)
		return 1;
	return (dots + (steps - 1) * 341 + 2) / 3;
}

#define _IRQlow    X.IRQlow
#define _jammed    X.jammed

uint8_t encryptOpcodes = 0;
uint8_t encryptOpcodesConfig = 0;

/* OneBus opcode scrambling (submappers 10-14). */
static uint8_t DecryptOpcode(uint8_t b1) {
	switch (encryptOpcodes) {
	case 10:
		return (b1 & ~0x36) | ((b1 >> 1) & 0x12) | ((b1 << 1) & 0x24);
	case 11:
		if (encryptOpcodesConfig & 0x02)
			b1 = (b1 & ~0x30) | ((b1 >> 1) & 0x10) | ((b1 << 1) & 0x20);
		if (encryptOpcodesConfig & 0x40)
			b1 = (b1 & ~0xC6) | ((b1 >> 1) & 0x42) | ((b1 << 1) & 0x84);
		return b1;
	case 12:
		return (b1 & ~0xC6) | ((b1 >> 1) & 0x42) | ((b1 << 1) & 0x84);
	case 13:
		return (b1 & ~0x12) | ((b1 >> 3) & 0x02) | ((b1 << 3) & 0x10);
	case 14:
		return (b1 & ~0xC0) | ((b1 >> 1) & 0x40) | ((b1 << 1) & 0x80);
	case 15:
		return (b1 & ~0x60) | ((b1 >> 1) & 0x20) | ((b1 << 1) & 0x40);
	default:
		return b1;
	}
}

/* Memory a 2 KiB page is read from or written to without its handlers, less
 * the page's address; NULL if they have to be called. The table of handlers
 * is only looked at when a page is first used after a change to it. PC is
 * let run past $FFFF, into a page that is always left to ReadHandler. */
#define PAGE_HANDLERS 0
#define PAGE_RAM      1
#define PAGE_CART     2
#define PAGE_CART_OB  3
#define PAGE_UNKNOWN  4
static uint8_t *rpage[33], *wpage[32];
static uint8_t rkind[32], wkind[32];
static uint8_t pages_changed;

static void MapReadPage(int p) {
	rpage[p] = 0;
	if (rkind[p] == PAGE_RAM)
		rpage[p] = RAM - (p << 11);
	else if (rkind[p] == PAGE_CART || (rkind[p] == PAGE_CART_OB && !CartPageUnmapped(p)))
		rpage[p] = Page[p];
}

static void MapWritePage(int p) {
	wpage[p] = 0;
	if (wkind[p] == PAGE_RAM)
		wpage[p] = RAM - (p << 11);
	else if (wkind[p] == PAGE_CART && CartPageIsRAM(p))
		wpage[p] = Page[p];
}

static void LookUpReadPage(int p) {
	const readfunc *f = &ARead[p << 11];
	int x = 0;

	while (x < 0x800 && f[x] == f[0])
		x++;
	rkind[p] = PAGE_HANDLERS;
	if (x == 0x800) {
		if (f[0] == CartBR)
			rkind[p] = PAGE_CART;
		else if (f[0] == CartBROB)
			rkind[p] = PAGE_CART_OB;
		else if (FCEU_IsRAMRead(f[0], p))
			rkind[p] = PAGE_RAM;
	}
	MapReadPage(p);
}

static void LookUpWritePage(int p) {
	const writefunc *f = &BWrite[p << 11];
	int x = 0;

	while (x < 0x800 && f[x] == f[0])
		x++;
	wkind[p] = PAGE_HANDLERS;
	if (x == 0x800) {
		if (f[0] == CartBW)
			wkind[p] = PAGE_CART;
		else if (FCEU_IsRAMWrite(f[0], p))
			wkind[p] = PAGE_RAM;
	}
	MapWritePage(p);
}

void X6502_HandlersChanged(int32_t start, int32_t end) {
	int p;

	pages_changed = 1;
	for (p = start >> 11; p <= end >> 11; p++) {
		rkind[p] = wkind[p] = PAGE_UNKNOWN;
		rpage[p] = wpage[p] = 0;
	}
}

void X6502_PageChanged(int p) {
	pages_changed = 1;
	MapReadPage(p);
	MapWritePage(p);
}

uint8_t FASTAPASS(1) X6502_DMR(uint32_t A) {
	timestamp++;
	if (overclocked)
		x6502_sound_lag++;
	return(X.DB = ARead[A](A));
}

void X6502_Wait(int32_t cycles) {
	timestamp += cycles;
	if (overclocked)
		x6502_sound_lag += cycles;
}

void FASTAPASS(2) X6502_DMW(uint32_t A, uint8_t V) {
	timestamp++;
	if (overclocked)
		x6502_sound_lag++;
	BWrite[A](A, V);
}

/* The CPU keeps its registers and clock in locals while it runs. Handlers
 * and hooks get the clock, the data bus, and the sound's cycles; the run
 * then goes on from what they left. */
static int32_t run_end;     /* timestamp the run ends at, or its next step is due */
static int32_t run_far;     /* ... up to which that and later ones can wait */
static int32_t run_event;   /* ... it has something to do before the next opcode */
static int32_t run_hook;    /* ... or after its cycles are added */
static int32_t run_limit;   /* the first of these two */
static int32_t run_due;     /* ... or after that, for more than the mapper's hook */
/* These are not among the locals, to leave the host's registers to those. */
static uint32_t run_op_ts;  /* timestamp at the last opcode fetch */
static uint32_t run_vectored; /* timestamp BRK or an IRQ last ended at */
static uint8_t run_db;      /* the data bus between opcodes */
int32_t x6502_op_cycles;    /* for the sound's hook: those of the opcode it is run for */
int32_t x6502_dma_cycles;   /* ... and those the CPU was halted for before it */
static uint8_t run_old_i;   /* the I flag polled is that from before the last opcode */
static uint32_t loop_pc, loop_regs, loop_nz, loop_ts; /* for LOOPED */
static uint8_t loop_p;
static uint32_t run_map_ts; /* timestamp MapIRQHook has had all cycles to */
static uint32_t run_sound;  /* timestamp FCEU_SoundCycles counts from */
static unsigned run_overclocked;
static int32_t (*run_step)(void);
static int32_t (*run_ahead)(void);

#define NEVER  X6502_NEVER
#define ALWAYS (-NEVER - 1)

/* A run is counted in 48ths of a cycle, of which a dot is 16, or 15 with
 * PAL. END_AT is the first timestamp that is not before a count of them. */
#define DOT_UNITS (PAL ? 15 : 16)
#define END_AT(units) ((units) > 0 ? ((units) - 1) / 48 + 1 : 0)

static void ExtendRun(int32_t cycles) {
	x6502_count_base = (int32_t)((uint32_t)x6502_count_base + (uint32_t)(cycles * DOT_UNITS));
	run_end = END_AT(x6502_count_base);
	run_overclocked = overclocked;
}

/* start is when the opcode started: steps due by then are ones that waited. */
static void LeaveRun(uint32_t now, uint8_t db, uint32_t start) {
	if (run_overclocked)
		x6502_sound_lag += now - timestamp;
	else
		FCEU_SoundCycles = (int32_t)(run_op_ts - run_sound);
	timestamp = now;
	X.DB = db;
	if (run_map_ts != run_op_ts) {
		if (MapIRQHook)
			MapIRQHook((int32_t)(run_op_ts - run_map_ts));
		run_map_ts = run_op_ts;
	}
	if (run_far != run_end)
		while ((int32_t)start >= run_end)
			ExtendRun(run_step());
}

static void EnterRun(void) {
	run_far = run_end;
	if (run_ahead) {
		int32_t cycles = run_ahead();
		if (cycles)
			run_far = END_AT(x6502_count_base + cycles * DOT_UNITS);
	}
	run_event = _IRQlow ? ALWAYS : run_far;
	run_sound = run_op_ts - (uint32_t)FCEU_SoundCycles;
	run_map_ts = run_op_ts;
	run_due = run_overclocked ? NEVER : (int32_t)(run_sound + (uint32_t)FCEU_SoundNext);
	if (encryptOpcodes || (MapIRQHook && run_overclocked))
		run_due = ALWAYS;
	run_hook = run_due;
	if (MapIRQHook) {
		if (MapIRQHook != ahead_hook)
			run_hook = ALWAYS;
		else {
			int32_t cycles = hook_ahead();
			if (cycles < 0x100000 && (int32_t)(run_op_ts + cycles) < run_due)
				run_hook = run_due = run_op_ts + cycles;
		}
	}
	run_limit = run_event < run_hook ? run_event : run_hook;
}

static NOINLINE uint8_t ReadHandler(uint32_t A, uint32_t now, uint8_t db, uint32_t start) {
	int p;
	uint8_t ret;

	A &= 0xFFFF;
	p = A >> 11;
	LeaveRun(now, db, start);
	if (rkind[p] == PAGE_UNKNOWN) {
		LookUpReadPage(p);
		if (rpage[p]) {
			EnterRun();
			return rpage[p][A];
		}
	}
	ret = ARead[A](A);
	EnterRun();
	return ret;
}

/* An opcode from where there's no memory. The CPU reads the byte after it as well,
 * if it needs one or not, which the PPU's registers notice. */
static NOINLINE uint8_t FetchHandler(uint32_t A, uint32_t now, uint8_t db) {
	uint8_t const opcode = ReadHandler(A, now, db, now);

	if ((A & 0xE000) == 0x2000 && ((opcode & 0x0D) == 0x08 || (opcode & 0x9F) == 0x00) && opcode != 0x20)
		ReadHandler(A + 1, timestamp, opcode, timestamp);
	return opcode;
}

static NOINLINE uint8_t WriteHandler(uint32_t A, uint8_t V, uint32_t now, uint8_t db, uint32_t start) {
	int p = A >> 11;

	if (wkind[p] == PAGE_UNKNOWN)
		LookUpWritePage(p);
	LeaveRun(now, db, start);
	BWrite[A](A, V);
	EnterRun();
	return X.DB;
}

/* The mapper's and the sound's share of an opcode's cycles; before is when
 * the opcode before it was fetched. */
static NOINLINE uint8_t RunHooks(uint32_t now, uint32_t before, uint8_t db, uint32_t start) {
	run_op_ts = before;
	LeaveRun(now, db, start);
	run_op_ts = run_map_ts = now;
	if (MapIRQHook)
		MapIRQHook((int32_t)(now - before));
	if (!run_overclocked) {
		FCEU_SoundCycles += (int32_t)(now - before);
		if (FCEU_SoundCycles >= FCEU_SoundNext) {
			int32_t cycles = FCEU_SoundCycles;
			FCEU_SoundCycles = 0;
			x6502_op_cycles = (int32_t)(now - start);
			x6502_dma_cycles = (int32_t)(start - before);
			FCEU_SoundCPUHook(cycles);
		}
	}
	EnterRun();
	return X.DB;
}

#define RdMem(A) (_DB = RdPage(A))
/* This is only worked out for a handler. */
#define OP_START (run_op_ts - CycTable[b1])
#define WrMem(A, V) {									\
	uint32_t WA = A;									\
	uint8_t WV = V;										\
	uint8_t *wp = wpage[WA >> 11];						\
	loop_pc = NO_LOOP;									\
	if (wp)												\
		wp[WA] = WV;									\
	else {												\
		_DB = WriteHandler(WA, WV, now, _DB, OP_START);	\
		now = timestamp;								\
	}													\
}
#define RdRAM(A) (_DB = ram[(uint16_t)(A)])
#define WrRAM(A, V) (loop_pc = NO_LOOP, ram[(uint16_t)(A)] = V)

/* Follows every jump backwards. If the last one went to the same place, with
 * the same registers, and since then nothing was written and no handler or
 * hook called, then the CPU is waiting for an interrupt: each lap is like
 * the last until something happens, so all of them that end before that are
 * taken at once. */
#define NO_LOOP 0xFFFFFFFFu
#define LOOPED() {										\
	uint32_t regs = _A | (_X << 8) | (_Y << 16) | ((uint32_t)_S << 24);	\
	if (_PC == loop_pc && regs == loop_regs && _P == loop_p && _NZ == loop_nz) {	\
		int32_t left = run_limit - 1 - (int32_t)now;	\
		uint32_t lap = now - loop_ts;					\
		if (left > 0 && run_limit != ALWAYS && (uint32_t)left >= lap) {	\
			lap *= (uint32_t)left / lap;				\
			now += lap;									\
			run_op_ts += lap;							\
		}												\
	} else {											\
		loop_pc = _PC;									\
		loop_regs = regs;								\
		loop_p = _P;									\
		loop_nz = _NZ;									\
	}													\
	loop_ts = now;										\
}
#define ADDCYC(x) now += (x)

#define PUSH(V) {									\
	uint8_t VTMP = V;								\
	WrRAM(0x100 + _S, VTMP);						\
	_S--;											\
}

#define POP() RdRAM(0x100 + (++_S))

/* The Z and N flags are kept as the last result: Z is whether its low byte
 * is 0, and N is its bit 7 or 15. They are not in _P. */
#define X_ZN(zort)  _NZ = (zort)
#define X_ZNT(zort) _NZ = (zort)
#define Z_SET (!(_NZ & 0xFF))
#define N_SET (_NZ & 0x8080)
#define FULL_P() (uint8_t)(_P | (N_SET ? N_FLAG : 0) | (Z_SET ? Z_FLAG : 0))
#define SET_P(v) {									\
	uint8_t PTMP = v;								\
	_P = PTMP & ~(Z_FLAG | N_FLAG);					\
	_NZ = ((PTMP & N_FLAG) << 8) | (~PTMP & Z_FLAG);	\
}

/* The next poll for interrupts sees the I flag from before a change. */
#define POLL_OLD_I run_event = run_limit = ALWAYS

/* The byte at PC. page is where the opcode came from, if its operands are
 * there as well and need no handler. */
#define OPERAND() (page ? (_DB = page[_PC]) : RdMem(_PC))

/* The CPU looks for interrupts a cycle before the end of an opcode, or before the
 * third cycle of a branch if that is its last. So what comes during a longer one has
 * to be known by its end. It has no write, whichever opcode the sound is told. */
#define LATE_CYCLES() {								\
	if ((int32_t)now >= run_due) {					\
		RunHooks(now, run_op_ts, 0x10, now);		\
		now = timestamp;							\
		loop_pc = NO_LOOP;							\
	}												\
}

#define JR(cond) {									\
	if (cond)										\
	{												\
		uint32_t tmp;									\
		int32_t disp;									\
		disp = (int8_t)OPERAND();					\
		_PC++;										\
		ADDCYC(1);									\
		tmp = _PC;									\
		_PC = (_PC + disp) & 0xFFFF;				\
		if ((tmp ^ _PC) & 0x100) {					\
			ADDCYC(1);								\
			LATE_CYCLES();							\
		}											\
		if (disp < 0)								\
			LOOPED();								\
	} else _PC++;									\
}

#define LDA     _A = x; X_ZN(_A)
#define LDX     _X = x; X_ZN(_X)
#define LDY     _Y = x; X_ZN(_Y)

/* All of the freaky arithmetic operations. */
#define AND     _A &= x; X_ZN(_A)
#define BIT     _P = (_P & ~V_FLAG) | (x & V_FLAG); _NZ = ((x & N_FLAG) << 8) | (x & _A)
#define EOR     _A ^= x; X_ZN(_A)
#define ORA     _A |= x; X_ZN(_A)

#define ADC {										\
	uint32_t l = _A + x + (_P & 1);					\
	_P &= ~(C_FLAG | V_FLAG);						\
	_P |= ((((_A ^ x) & 0x80) ^ 0x80) & ((_A ^ l) & 0x80)) >> 1;  \
	_P |= (l >> 8) & C_FLAG;						\
	_A = l;											\
	X_ZNT(_A);										\
}

#define SBC {										\
	uint32_t l = _A - x - ((_P & 1) ^ 1);				\
	_P &= ~(C_FLAG | V_FLAG);						\
	_P |= ((_A ^ l) & (_A ^ x) & 0x80) >> 1;		\
	_P |= ((l >> 8) & C_FLAG) ^ C_FLAG;				\
	_A = l;											\
	X_ZNT(_A);										\
}

#define CMPL(a1, a2) {								\
	uint32_t t = a1 - a2;								\
	X_ZN(t & 0xFF);									\
	_P &= ~C_FLAG;									\
	_P |= ((t >> 8) & C_FLAG) ^ C_FLAG;				\
}

/* Special undocumented operation.  Very similar to CMP. */
#define AXS {										\
	uint32_t t = (_A & _X) - x;						\
	X_ZN(t & 0xFF);									\
	_P &= ~C_FLAG;									\
	_P |= ((t >> 8) & C_FLAG) ^ C_FLAG;				\
	_X = t;											\
}

#define CMP     CMPL(_A, x)
#define CPX     CMPL(_X, x)
#define CPY     CMPL(_Y, x)

/* The following operations modify the byte being worked on. */
#define DEC     x--; X_ZN(x)
#define INC     x++; X_ZN(x)

#define ASL     _P &= ~C_FLAG; _P |= x >> 7; x <<= 1; X_ZN(x)
#define LSR     _P &= ~C_FLAG; _P |= x & 1; x >>= 1; X_ZNT(x)

/* For undocumented instructions, maybe for other things later... */
#define LSRA    _P &= ~C_FLAG; _P |= _A & 1; _A >>= 1; X_ZNT(_A)

#define ROL {										\
	uint8_t l = x >> 7;								\
	x <<= 1;										\
	x |= _P & C_FLAG;								\
	_P &= ~C_FLAG;				\
	_P |= l;										\
	X_ZNT(x);										\
}

#define ROR {										\
	uint8_t l = x & 1;								\
	x >>= 1;										\
	x |= (_P & C_FLAG) << 7;						\
	_P &= ~C_FLAG;				\
	_P |= l;										\
	X_ZNT(x);										\
}

/* Icky icky thing for some undocumented instructions.  Can easily be
 * broken if names of local variables are changed.
 */

#ifdef MSB_FIRST
#define READ_LE16(p) (uint32_t)((p)[0] | ((p)[1] << 8))
#else
static INLINE uint32_t READ_LE16(const uint8_t *p) {
	uint16_t v;
	memcpy(&v, p, 2);
	return v;
}
#endif

/* Absolute */
#define GetAB(target) {								\
	if (page) {										\
		target = READ_LE16(page + _PC);				\
		_DB = target >> 8;							\
	} else {										\
		target = RdMem(_PC);						\
		target |= RdMem(_PC + 1) << 8;				\
	}												\
	_PC += 2;										\
}

/* Absolute Indexed(for reads) */
#define GetABIRD(target, i) {						\
	uint32_t tmp;										\
	GetAB(tmp);										\
	target = tmp;									\
	target += i;									\
	if ((target ^ tmp) & 0x100) {					\
		target &= 0xFFFF;							\
		RdMem((target - 0x100) & 0xFFFF);			\
		ADDCYC(1);									\
	}												\
}

/* Absolute Indexed(for writes and rmws) */
#define GetABIWR(target, i) {						\
	uint32_t rt;										\
	GetAB(rt);										\
	target = rt;									\
	target += i;									\
	target &= 0xFFFF;								\
	RdMem((target & 0x00FF) | (rt & 0xFF00));		\
}

/* Zero Page */
#define GetZP(target) {								\
	target = OPERAND();							\
	_PC++;											\
}

/* Zero Page Indexed */
#define GetZPI(target, i) {							\
	target = i + OPERAND();						\
	_PC++;											\
}

/* Indexed Indirect */
#define GetIX(target) {								\
	uint8_t tmp;										\
	tmp = OPERAND();								\
	_PC++;											\
	tmp += _X;										\
	target = RdRAM(tmp);							\
	tmp++;											\
	target |= RdRAM(tmp) << 8;						\
}

/* Indirect Indexed(for reads) */
#define GetIYRD(target) {							\
	uint32_t rt;										\
	uint8_t tmp;										\
	tmp = OPERAND();								\
	_PC++;											\
	rt = RdRAM(tmp);								\
	tmp++;											\
	rt |= RdRAM(tmp) << 8;							\
	target = rt;									\
	target += _Y;									\
	if ((target ^ rt) & 0x100) {					\
		target &= 0xFFFF;							\
		RdMem((target - 0x100) & 0xFFFF);			\
		ADDCYC(1);									\
	}												\
}

/* Indirect Indexed(for writes and rmws) */
#define GetIYWR(target) {							\
	uint32_t rt;										\
	uint8_t tmp;										\
	tmp = OPERAND();								\
	_PC++;											\
	rt = RdRAM(tmp);								\
	tmp++;											\
	rt |= RdRAM(tmp) << 8;							\
	target = rt;									\
	target += _Y;									\
	target &= 0xFFFF;								\
	RdMem((target & 0x00FF) | (rt & 0xFF00));		\
}

/* Now come the macros to wrap up all of the above stuff addressing mode functions
and operation macros.  Note that operation macros will always operate(redundant
redundant) on the variable "x".
*/

#define RMW_A(op)       { uint8_t x = _A; op; _A = x; break; }	/* Meh... */
#define RMW_AB(op)      { uint32_t A; uint8_t x; GetAB(A); x = RdMem(A); WrMem(A, x); op; WrMem(A, x); break; }
#define RMW_ABI(reg, op) { uint32_t A; uint8_t x; GetABIWR(A, reg); x = RdMem(A); WrMem(A, x); op; WrMem(A, x); break; }
#define RMW_ABX(op)     RMW_ABI(_X, op)
#define RMW_ABY(op)     RMW_ABI(_Y, op)
#define RMW_IX(op)      { uint32_t A; uint8_t x; GetIX(A); x = RdMem(A); WrMem(A, x); op; WrMem(A, x); break; }
#define RMW_IY(op)      { uint32_t A; uint8_t x; GetIYWR(A); x = RdMem(A); WrMem(A, x); op; WrMem(A, x); break; }
#define RMW_ZP(op)      { uint8_t A; uint8_t x; GetZP(A); x = RdRAM(A); op; WrRAM(A, x); break; }
#define RMW_ZPX(op)     { uint8_t A; uint8_t x; GetZPI(A, _X); x = RdRAM(A); op; WrRAM(A, x); break; }

#define LD_IM(op)       { uint8_t x; x = OPERAND(); _PC++; op; break; }
#define LD_ZP(op)       { uint8_t A; uint8_t x; GetZP(A); x = RdRAM(A); op; break; }
#define LD_ZPX(op)      { uint8_t A; uint8_t x; GetZPI(A, _X); x = RdRAM(A); op; break; }
#define LD_ZPY(op)      { uint8_t A; uint8_t x; GetZPI(A, _Y); x = RdRAM(A); op; break; }
#define LD_AB(op)       { uint32_t A; uint8_t x; GetAB(A); x = RdMem(A); op; break; }
#define LD_ABI(reg, op) { uint32_t A; uint8_t x; GetABIRD(A, reg); x = RdMem(A); op; break; }
#define LD_ABX(op)      LD_ABI(_X, op)
#define LD_ABY(op)      LD_ABI(_Y, op)
#define LD_IX(op)       { uint32_t A; uint8_t x; GetIX(A); x = RdMem(A); op; break; }
#define LD_IY(op)       { uint32_t A; uint8_t x; GetIYRD(A); x = RdMem(A); op; break; }

#define ST_ZP(r)        { uint8_t A; GetZP(A); WrRAM(A, r); break; }
#define ST_ZPX(r)       { uint8_t A; GetZPI(A, _X); WrRAM(A, r); break; }
#define ST_ZPY(r)       { uint8_t A; GetZPI(A, _Y); WrRAM(A, r); break; }
#define ST_AB(r)        { uint32_t A; GetAB(A); WrMem(A, r); break; }
#define ST_ABI(reg, r)  { uint32_t A; GetABIWR(A, reg); WrMem(A, r); break; }
#define ST_ABX(r)       ST_ABI(_X, r)
#define ST_ABY(r)       ST_ABI(_Y, r)
/* Only the bits are stored that one more than the high byte of the address before
 * the index has. If the index carries into that byte, it becomes what is stored. */
#define ST_HIGH(reg, r) {							\
	uint32_t A, base;								\
	uint8_t x;										\
	GetABIWR(A, reg);								\
	base = (A - (reg)) & 0xFFFF;					\
	x = (r) & ((base >> 8) + 1);					\
	if ((A ^ base) & 0x100)							\
		A = (uint32_t)x << 8 | (A & 0xFF);			\
	WrMem(A, x);									\
	break;											\
}
#define ST_IX(r)        { uint32_t A; GetIX(A); WrMem(A, r); break; }
#define ST_IY(r)        { uint32_t A; GetIYWR(A); WrMem(A, r); break; }

static const uint8_t CycTable[256] =
{
/*0x00*/ 7, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6,
/*0x10*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
/*0x20*/ 6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6,
/*0x30*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
/*0x40*/ 6, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6,
/*0x50*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
/*0x60*/ 6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6,
/*0x70*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
/*0x80*/ 2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4,
/*0x90*/ 2, 6, 2, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5,
/*0xA0*/ 2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4,
/*0xB0*/ 2, 5, 2, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4,
/*0xC0*/ 2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6,
/*0xD0*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
/*0xE0*/ 2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6,
/*0xF0*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
};

void FASTAPASS(1) X6502_IRQBegin(int w) {
	_IRQlow |= w;
}

void FASTAPASS(1) X6502_IRQEnd(int w) {
	_IRQlow &= ~w;
}

/* The NMI comes when the run ends. If BRK or an IRQ took the last seven cycles of
 * it, one that came in the first five has its vector read in place of the other.
 * One that came later waits for an opcode, as those cycles don't end with a look
 * for interrupts. */
void TriggerNMI(void) {
	if (run_vectored != timestamp)
		_IRQlow |= FCEU_IQNMI;
	else if ((int32_t)timestamp - run_end < 2)
		_IRQlow |= FCEU_IQNMI2;
	else {
		X.PC  = ARead[0xFFFA](0xFFFA);
		X.PC |= ARead[0xFFFB](0xFFFB) << 8;
	}
}

void TriggerNMI2(void) {
	_IRQlow |= FCEU_IQNMI2;
}

void X6502_Reset(void) {
	_IRQlow = FCEU_IQRESET;
}

void X6502_Init(void) {
	memset((void*)&X, 0, sizeof(X));
	X6502_HandlersChanged(0, 0xFFFF);
}

void X6502_Power(void) {
	X.count = X.tcount = _IRQlow = X.PC = X.A = X.X = X.Y = X.P = X.mooPI = X.DB = _jammed = 0;
	X.S = 0;	/* the reset takes 3 off */
	timestamp = 0;
	x6502_sound_lag = 0;
	x6502_count_base = 0;
	run_op_ts = 0;
	X6502_Reset();
}

int32_t X6502_OpCycles(void) {
	return (int32_t)(timestamp - run_op_ts);
}

void X6502_Rebase(void) {
	x6502_count_base = (int32_t)((uint32_t)x6502_count_base - timestamp * 48);
	run_op_ts -= timestamp;
	run_vectored -= timestamp;
	timestamp = 0;
	x6502_sound_lag = 0;
}

void X6502_SaveState(void) {
	X.count = (int32_t)((uint32_t)x6502_count_base - timestamp * 48);
	X.tcount = (int32_t)(timestamp - run_op_ts);
	x6502_sound_ts_state = sound_timestamp;
}

void X6502_LoadState(void) {
	/* A frame ends at most a few long instructions late. Further off, the
	 * next one would run past what the sound buffers hold. */
	if (X.count < -48 * 2048 || X.count > 48 * 2048)
		X.count = 0;
	if (X.tcount < 0 || X.tcount > 2048)
		X.tcount = 0;
	x6502_count_base = (int32_t)(timestamp * 48 + (uint32_t)X.count);
	run_op_ts = timestamp - (uint32_t)X.tcount;
	run_vectored = timestamp - 1;
	x6502_sound_lag = timestamp - x6502_sound_ts_state;
}

#define _PC pc
#define _A  a
#define _X  x_
#define _Y  y
#define _S  sp
#define _P  p
#define _PI run_old_i
#define _NZ nz
#define _DB db

/* now is reloaded either way: a handler can take cycles for DMA. */
#define RdPage(A) (rpage[(uint32_t)(A) >> 11] ? rpage[(uint32_t)(A) >> 11][A] : \
		(slow = ReadHandler(A, now, _DB, OP_START), now = timestamp, loop_pc = NO_LOOP, slow))
/* Between opcodes. No step waits when an interrupt is taken. */
#define RdMemAt(start, A) (_DB = rpage[(uint32_t)(A) >> 11] ? rpage[(uint32_t)(A) >> 11][A] : \
		(slow = ReadHandler(A, now, _DB, start), now = timestamp, loop_pc = NO_LOOP, slow))

void X6502_Run(int32_t cycles) {
	X6502_RunSteps(cycles, 0, 0);
}

void X6502_RunSteps(int32_t cycles, int32_t (*step)(void), int32_t (*ahead)(void))
{
	uint8_t *const ram = RAM;
	uint32_t now = timestamp;
	uint32_t nz;
	uint32_t pc = X.PC;
	uint8_t a = X.A, x_ = X.X, y = X.Y, sp = X.S;
	uint8_t p, slow;

	SET_P(X.P);
	run_old_i = X.mooPI;
	run_db    = X.DB;
	loop_pc   = NO_LOOP;

	run_step  = step;
	run_ahead = ahead;
	ExtendRun(cycles);
	EnterRun();
	/* The I flag polled is that from before the last opcode. */
	if ((_PI ^ _P) & I_FLAG)
		POLL_OLD_I;

	for (;;) {
		const uint8_t *page = rpage[_PC >> 11];
		uint32_t before;
		uint8_t b1, db;

		if (page && (_PC & 0x7FF) < 0x7FE) {
			b1     = page[_PC];
			before = now + CycTable[b1];
			if ((int32_t)before < run_limit) {
				_DB       = b1;
				now       = before;
				run_op_ts = before;
				goto execute;
			}
			if ((int32_t)now < run_event)
				goto fetched;
		}

		_DB = run_db;

		if ((int32_t)now >= run_event) {
			if ((int32_t)now >= run_end) {
 ended:
				if (!run_step) {
					run_db = _DB;
					break;
				}
				run_far = run_end;
				LeaveRun(now, _DB, 0);
				pages_changed = 0;
				do {
					cycles = run_step();
					if (!cycles)
						goto left;
					ExtendRun(cycles);
				} while ((int32_t)now >= run_end);
				EnterRun();
				if (pages_changed)
					loop_pc = NO_LOOP;
				_DB = X.DB;
			}
			run_event = run_far;
			if (_IRQlow) {
				loop_pc = NO_LOOP;
				if (_IRQlow & FCEU_IQRESET) {
					_PC = RdMemAt(0, 0xFFFC);
					_PC |= RdMemAt(0, 0xFFFD) << 8;
					_jammed = 0;
					_S -= 3;	/* as an interrupt, without writes */
					SET_P(FULL_P() | I_FLAG);
					_IRQlow &= ~FCEU_IQRESET;
				} else if (_IRQlow & FCEU_IQNMI2) {
					_IRQlow &= ~FCEU_IQNMI2;
					_IRQlow |= FCEU_IQNMI;
				} else if (_IRQlow & FCEU_IQNMI) {
					if (!_jammed) {
						ADDCYC(7);
						PUSH(_PC >> 8);
						PUSH(_PC);
						PUSH((FULL_P() & ~B_FLAG) | (U_FLAG));
						_P |= I_FLAG;
						_PC = RdMemAt(0, 0xFFFA);
						_PC |= RdMemAt(0, 0xFFFB) << 8;
						_IRQlow &= ~FCEU_IQNMI;
					}
				} else {
					if (!(_PI & I_FLAG) && !_jammed) {
						ADDCYC(7);
						PUSH(_PC >> 8);
						PUSH(_PC);
						PUSH((FULL_P() & ~B_FLAG) | (U_FLAG));
						_P |= I_FLAG;
						_PC = RdMemAt(0, 0xFFFE);
						_PC |= RdMemAt(0, 0xFFFF) << 8;
						run_vectored = now;
					}
				}
				_IRQlow &= ~(FCEU_IQTEMP);
				/* One that is masked can wait for the I flag to change. */
				if (_IRQlow && (_jammed || !(_P & I_FLAG) || (_IRQlow & (FCEU_IQRESET | FCEU_IQNMI | FCEU_IQNMI2))))
					run_event = ALWAYS;
				if ((int32_t)now >= run_end) {
					_PI = _P;
					goto ended;
				}	/* Should increase accuracy without a
					 * major speed hit.
					 */
			}
			run_limit = run_event < run_hook ? run_event : run_hook;
			_PI = _P;
		}

		_PC &= 0xFFFF;
		b1 = _DB = rpage[_PC >> 11] ? rpage[_PC >> 11][_PC] :
			(slow = FetchHandler(_PC, now, _DB), now = timestamp, loop_pc = NO_LOOP, slow);
 fetched:
		_DB = b1;
		ADDCYC(CycTable[b1]);

		before = run_op_ts;
		run_op_ts = now;
		if ((int32_t)now < run_due) {
			if (run_hook == ALWAYS && MapIRQHook) {
				timestamp = now;
				MapIRQHook((int32_t)(now - before));
				run_map_ts = now;
				if (_IRQlow)
					run_event = run_limit = ALWAYS;
				loop_pc = NO_LOOP;
			}
		} else {
			_DB = RunHooks(now, before, _DB, OP_START);
			loop_pc = NO_LOOP;
			now = timestamp;
			if (encryptOpcodes)
				b1 = DecryptOpcode(b1);
		}
		page = (_PC & 0x7FF) < 0x7FE ? rpage[_PC >> 11] : 0;
 execute:
		_PC++;
		switch (b1) {
			#include "ops.h"
		}
		run_db = _DB;
	}

	LeaveRun(now, run_db, 0);
 left:
	X.PC = _PC;
	X.A = _A;
	X.X = _X;
	X.Y = _Y;
	X.S = _S;
	X.P = FULL_P();
	X.mooPI = (X.P & ~I_FLAG) | (_PI & I_FLAG);
}
