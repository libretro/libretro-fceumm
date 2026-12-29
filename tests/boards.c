/* Which banks multicarts and boards with an MMC3 select, with generated images (no
 * external ROMs).
 *
 * The image makes the writes of a case, then keeps reading which 8 KiB PRG
 * banks and 1 KiB CHR banks it sees, and mirroring. Every bank holds its
 * number. Besides the registers of the boards this covers a state that is
 * loaded into another game, what boards show, say and save in ways of their
 * own, and the interrupts of a game played after one with an MMC3A, on which
 * a latch of 0 gives none.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/boards.c -o boards -ldl
 *   ./boards ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/boards.c -o boards.exe
 *   ./boards.exe ./fceumm_libretro.dll */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"

#ifdef _WIN32
#include <windows.h>
#define LIB_OPEN(p)    ((void *)LoadLibraryA(p))
#else
#include <dlfcn.h>
#define LIB_OPEN(p)    dlopen((p), RTLD_NOW | RTLD_LOCAL)
#endif

#define ROM_NAME  "boards_test.nes"
#define PRG_BANK  0x2000
#define CHR_BANK  0x0400
#define PROGRAM   0x1000   /* where in every PRG bank it is stored */
#define CODE      0x0300   /* where in RAM it runs */
#define CODE_SIZE 0x0300
#define RESULT    0x0200   /* PRG numbers, then CHR numbers of two bytes */
#define IRQ_SEEN  0x0040
#define NAMETABLE 0x0220   /* what $2000-$2C00 have after 1 to 4 went there */
#define NUMBER    0x1FF0

#define VERTICAL   0x3434
#define HORIZONTAL 0x2244
#define LAST_ALONE 0x3334

#define X     (-1)         /* any */
#define RAM   0xEE         /* what is written to CHR RAM */

/* ---- cases ---- */

typedef struct
{
   unsigned addr;          /* below $2000 it is a PPU address */
   unsigned data;
} write_t;

typedef struct
{
   const char *name;
   unsigned mapper;
   int submapper;          /* -1 for an iNES header */
   unsigned prg, chr;      /* banks of 16 KiB and 8 KiB */
   write_t writes[24];
   int prg_banks[4];
   int chr_banks[8];
   int mirroring;          /* a digit for each nametable, or 0 for any */
} case_t;

static const case_t cases[] = {
   { "57: CHR bits from one register", 57, -1, 8, 16, { { 0x8000, 0x02 }, { 0x8800, 0x01 } },
      { X, X, X, X }, { 0x10, 0x11, X, X, X, X, X, X } },
   { "57: or from the other", 57, -1, 8, 16, { { 0x8000, 0xC2 }, { 0x8800, 0x05 } },
      { X, X, X, X }, { 0x68, 0x69, X, X, X, X, X, X } },
   { "137: one CHR register for all", 137, -1, 4, 8,
      { { 0x4100, 0 }, { 0x4101, 3 }, { 0x4100, 1 }, { 0x4101, 5 }, { 0x4100, 7 }, { 0x4101, 1 } },
      { X, X, X, X }, { 3, 3, X, X, X, X, X, X }, HORIZONTAL },
   { "144: the ROM wins at $8000 too", 144, -1, 8, 16, { { 0x9FF1, 0xFF }, { 0x8000, 0xFF } },
      { 0, 1, 2, 3 }, { 0, 1, X, X, X, X, X, X } },
   { "150: L-shaped mirroring", 150, -1, 4, 8,
      { { 0x4100, 2 }, { 0x4101, 1 }, { 0x4100, 7 }, { 0x4101, 0 } },
      { 0, 1, 2, 3 }, { X, X, X, X, X, X, X, X }, LAST_ALONE },
   { "188: no expansion ROM", 188, -1, 8, 0, { { 0x8000, 0x22 } },
      { 0x0E, 0x0F, 0x0E, 0x0F }, { X, X, X, X, X, X, X, X }, HORIZONTAL },
   { "188: with one", 188, -1, 16, 0, { { 0x8000, 0x02 } },
      { 0x14, 0x15, 0x0E, 0x0F }, { X, X, X, X, X, X, X, X }, VERTICAL },
   { "221: UNROM needs both bits", 221, -1, 16, 0, { { 0x8100, 0 }, { 0xC002, 0 } },
      { 4, 5, 4, 5 }, { X, X, X, X, X, X, X, X } },
   { "221: CHR RAM is protected at once", 221, -1, 16, 0,
      { { 0x1000, RAM }, { 0xC008, 0 }, { 0x1000, 0 } },
      { X, X, X, X }, { X, X, X, X, RAM, X, X, X } },
   { "233: L-shaped mirroring", 233, -1, 64, 0, { { 0x8000, 0x02 } },
      { 4, 5, 6, 7 }, { X, X, X, X, X, X, X, X }, LAST_ALONE },
   { "121: A12 selects the half of CHR", 121, -1, 16, 64,
      { { 0x8000, 0 }, { 0x8001, 8 }, { 0x8000, 2 }, { 0x8001, 5 } },
      { X, X, X, X }, { 8, 9, X, X, 0x105, X, X, X } },
   { "121: and with CHR inverted", 121, -1, 16, 64,
      { { 0x8000, 0x80 }, { 0x8001, 8 }, { 0x8000, 0x82 }, { 0x8001, 5 } },
      { X, X, X, X }, { 5, X, X, X, 0x108, 0x109, X, X } },
   { "121: $8002 is $8000", 121, -1, 16, 32,
      { { 0x8002, 2 }, { 0x8001, 5 } },
      { X, X, X, X }, { X, X, X, X, 5, X, X, X } },
   { "182: an index has the modes too", 182, -1, 32, 32,
      { { 0xA000, 0xC2 }, { 0xC000, 5 }, { 0xA000, 0xC6 }, { 0xC000, 9 } }, /* R1, R2 */
      { 0x0E, X, X, 0x0F }, { 9, X, X, X, X, X, 4, 5 } },
   { "187: A12 selects the half of CHR", 187, -1, 16, 64,
      { { 0x8000, 0 }, { 0x8001, 8 }, { 0x8000, 2 }, { 0x8001, 5 } },
      { X, X, X, X }, { 8, 9, X, X, 0x105, X, X, X } },
   { "187: 16 KiB of PRG twice", 187, -1, 16, 32,
      { { 0x5000, 0xCA } },
      { 10, 11, 10, 11 }, { X, X, X, X, X, X, X, X } },
   { "208: the register sets mirroring", 208, -1, 8, 32,
      { { 0x4800, 0x20 } },
      { 0, 1, 2, 3 }, { X, X, X, X, X, X, X, X }, HORIZONTAL },
   { "208: and clears it", 208, -1, 8, 32,
      { { 0x4800, 0x20 }, { 0x4800, 0x00 } },
      { 0, 1, 2, 3 }, { X, X, X, X, X, X, X, X }, VERTICAL },
   { "208: another CHR mode keeps mirroring", 208, 1, 8, 32,
      { { 0xA000, 1 }, { 0x8000, 0x80 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, HORIZONTAL },
   { "44: block 7 is block 6", 44, -1, 64, 128,
      { { 0xA001, 0x87 }, { 0x8000, 0 }, { 0x8001, 0x04 }, { 0x8000, 6 }, { 0x8001, 0x15 } },
      { 0x75, X, 0x7E, 0x7F }, { 0x304, 0x305, X, X, X, X, X, X } },
   { "44: block 5", 44, -1, 64, 128,
      { { 0xA001, 0x85 }, { 0x8000, 0 }, { 0x8001, 0x84 }, { 0x8000, 6 }, { 0x8001, 0x15 } },
      { 0x55, X, 0x5E, 0x5F }, { 0x284, 0x285, X, X, X, X, X, X } },
   { "114: two banks after one select", 114, 0, 16, 64,
      { { 0xA000, 6 }, { 0xC000, 8 }, { 0xC000, 9 } },     /* index 6 is R2 */
      { X, X, X, X }, { X, X, X, X, 9, X, X, X } },
   { "114: the CHR register works at once", 114, 0, 16, 64,
      { { 0xA000, 6 }, { 0xC000, 9 }, { 0x6001, 1 } },
      { X, X, X, X }, { X, X, X, X, 0x109, X, X, X } },
   { "191: a register for 256 KiB of CHR", 191, -1, 16, 32,
      { { 0x90AA, 1 }, { 0x8000, 2 }, { 0x8001, 5 } },
      { X, X, 0x1A, 0x1B }, { X, X, X, X, 0x85, X, X, X } },
   { "191: and at its mirrors", 191, -1, 16, 32,
      { { 0x9FAA, 2 }, { 0x8000, 2 }, { 0x8001, 5 } },
      { X, X, 0x1C, 0x1D }, { X, X, X, X, 0x85, X, X, X } },
   { "191: at power-on it selects 0", 191, -1, 16, 32,
      { { 0x8000, 2 }, { 0x8001, 5 } },
      { X, X, 0x18, 0x19 }, { X, X, X, X, 0x85, X, X, X } },
   { "191: none for 128 KiB of CHR", 191, -1, 16, 16,
      { { 0x90AA, 1 }, { 0x8000, 2 }, { 0x8001, 5 } },
      { X, X, 0x1E, 0x1F }, { X, X, X, X, 5, X, X, X } },
   { "195: RAM at $0A after $C8", 195, -1, 32, 32,
      { { 0x8000, 2 }, { 0x8001, 0xC8 }, { 0x1000, 0 }, { 0x8000, 3 }, { 0x8001, 0x0A },
        { 0x1400, RAM }, { 0x8000, 4 }, { 0x8001, 0x04 } },
      { X, X, X, X }, { X, X, X, X, 0xC8, RAM, 4, X } },
   { "197: 128 KiB blocks if bit 3 says so", 197, 3, 16, 64,
      { { 0xA001, 0x80 }, { 0x6000, 0x09 }, { 0x8000, 6 }, { 0x8001, 2 } },
      { 0x12, X, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } },
   { "197: and all 256 KiB if not", 197, 3, 16, 64,
      { { 0xA001, 0x80 }, { 0x6000, 0x01 }, { 0x8000, 6 }, { 0x8001, 2 } },
      { 2, X, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } },
   { "197: the register has RAM's protection", 197, 3, 16, 64,
      { { 0xA001, 0xC0 }, { 0x6000, 0x09 }, { 0x8000, 6 }, { 0x8001, 2 } },
      { 2, X, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } },
   { "198: bit 6 selects the chip", 198, -1, 40, 0,
      { { 0x8000, 6 }, { 0x8001, 0xA5 }, { 0x8000, 7 }, { 0x8001, 0x73 } },
      { 0x25, 0x43, 0x4E, 0x4F }, { X, X, X, X, X, X, X, X } },
   { "205: block 1", 205, -1, 32, 64,
      { { 0xA001, 0x80 }, { 0x6000, 1 }, { 0x8000, 2 }, { 0x8001, 5 }, { 0x8000, 6 }, { 0x8001, 2 } },
      { 0x12, X, 0x1E, 0x1F }, { X, X, X, X, 0x85, X, X, X } },
   { "205: block 3", 205, -1, 32, 64,
      { { 0xA001, 0x80 }, { 0x6000, 3 }, { 0x8000, 2 }, { 0x8001, 5 }, { 0x8000, 6 }, { 0x8001, 2 } },
      { 0x32, X, 0x3E, 0x3F }, { X, X, X, X, 0x185, X, X, X } },
   { "245: the bank at $0000 selects the half", 245, -1, 64, 0,
      { { 0x8000, 0 }, { 0x8001, 2 }, { 0x8000, 5 }, { 0x8001, 0 }, { 0x8000, 6 }, { 0x8001, 3 } },
      { 0x43, X, 0x7E, 0x7F }, { X, X, X, X, X, X, X, X } },
   { "245: and with CHR inverted", 245, -1, 64, 0,
      { { 0x8000, 2 }, { 0x8001, 2 }, { 0x8000, 0 }, { 0x8001, 0 }, { 0x8000, 6 }, { 0x8001, 3 },
        { 0x8000, 0xC6 } },
      { 0x7E, X, 0x43, 0x7F }, { X, X, X, X, X, X, X, X } },
   { "249: pattern 1", 249, -1, 16, 32,
      { { 0x5000, 1 }, { 0x8000, 2 }, { 0x8001, 0x04 }, { 0x8000, 6 }, { 0x8001, 0x02 } },
      { 0x04, X, 0x1E, 0x1F }, { X, X, X, X, 0x80, X, X, X } },
   { "249: pattern 2", 249, -1, 16, 32,
      { { 0x5000, 2 }, { 0x8000, 2 }, { 0x8001, 0x04 }, { 0x8000, 6 }, { 0x8001, 0x02 } },
      { 0x08, X, 0x1E, 0x1F }, { X, X, X, X, 0x20, X, X, X } },
   { "249: pattern 7, at another address", 249, -1, 16, 32,
      { { 0x5ABC, 7 }, { 0x8000, 2 }, { 0x8001, 0x04 }, { 0x8000, 6 }, { 0x8001, 0x02 } },
      { 0x10, X, 0x1E, 0x1F }, { X, X, X, X, 0x20, X, X, X } },
   { "56: all four banks have a high bit", 56, -1, 16, 16,
      { { 0xE000, 0x1 }, { 0xF003, 0x5 }, { 0xF000, 0x0 }, { 0xE000, 0x2 }, { 0xF001, 0x16 }, { 0xE000, 0x0 } },
      { 0, 0x16, 0x10, 0xF }, { X, X, X, X, X, X, X, X }, 0 },
   { "91: the address selects mirroring", 91, 1, 16, 64,
      { { 0x6004, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, HORIZONTAL },
   { "91: no outer banks on one variant", 91, 1, 16, 64,
      { { 0x7000, 0x2 }, { 0x8003, 0x0 } },
      { 2, 0, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X }, 0 },
   { "209: nametables in RAM can be written after ones in ROM", 209, -1, 32, 128,
      { { 0xD000, 0x60 }, { 0xB001, 1 }, { 0xB003, 1 }, { 0xD001, 8 }, { 0xD000, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, VERTICAL },
   { "90: CHR ROM is never written", 90, -1, 32, 64, { { 0xD002, 0x40 }, { 0x1000, RAM } },
      { X, X, X, X }, { X, X, X, X, 4, X, X, X }, 0 },
   { "117: mirroring changes at once", 117, -1, 16, 32,
      { { 0xD000, 0x1 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, HORIZONTAL },
   { "108: selects PRG and CHR from $E000", 108, 2, 8, 4, { { 0xE000, 2 }, { 0xDFFF, 1 } },
      { 12, 13, 14, 15 }, { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 }, 0 },
   { "108: selects CHR alone", 108, 4, 8, 2, { { 0x9000, 1 } },
      { 12, 13, 14, 15 }, { 8, 9, 10, 11, 12, 13, 14, 15 }, 0 },
   { "108: CHR ROM tells it from others", 108, -1, 8, 4, { { 0xFFFF, 3 } },
      { X, X, X, X }, { 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F }, 0 },
   { "168: banks of PRG and CHR RAM", 168, -1, 4, 0,
      { { 0x8000, 3 }, { 0x1000, 0x34 }, { 0x8000, 15 }, { 0x1000, 0x12 }, { 0xBFFF, 0x83 } },
      { 4, 5, 6, 7 }, { X, X, X, X, 0x34, X, X, X }, 0 },
   { "322: 32 KiB of PRG", 322, 0, 64, 32, { { 0xA001, 0x80 }, { 0x6056, 0 } },
      { 0x6C, 0x6D, 0x6E, 0x6F }, { X, X, X, X, X, X, X, X } },
   { "450: a latch, though the last game had RAM", 450, 0, 32, 64,
      { { 0x6000, 1 }, { 0x8000, 3 }, { 0xB000, 5 } },
      { 0x13, 0x10, 0x1E, 0x1F }, { 0x85, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87 } },
   { "350: games after the first 512 KiB", 350, 0, 64, 1, { { 0x8000, 0x60 }, { 0xC000, 1 } },
      { 0x42, 0x43, 0x4E, 0x4F }, { X, X, X, X, X, X, X, X } },
   { "556: a VRC4 with nothing of the last game", 556, 0, 64, 128,
      { { 0x5000, 0 }, { 0x5000, 0x10 }, { 0x5000, 0x9F }, { 0x5000, 0x30 }, { 0x8000, 5 }, { 0xB00A, 3 } },
      { 0x15, 0x10, 0x1E, 0x1F }, { 0x100, 0x103, 0x102, 0x103, 0x104, 0x105, 0x106, 0x107 } },
   { "342: PRG at $C000 of mapper 83", 342, 0, 64, 0,
      { { 0x5001, 8 }, { 0x5002, 0x70 }, { 0x5003, 0 }, { 0x5004, 0 }, { 0x5006, 3 }, { 0x5007, 0xC3 },
        { 0x8100, 0x10 }, { 0x8300, 3 }, { 0x8301, 4 }, { 0x8302, 5 } },
      { 0x13, 0x14, 0x15, 0x1F }, { X, X, X, X, X, X, X, X } },
   { "345: one nametable alone", 345, 0, 32, 0, { { 0x6000, 0x30 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0x4444 },
   { "218: tiles are in the RAM of the nametables", 218, -1, 2, 0, { { 0x8000, 0 } },
      { 0, 1, 2, 3 }, { 2, 2, 4, 4, 2, 2, 4, 4 }, HORIZONTAL }
};

/* The CHR register is not written by the game the state is loaded into. */
static const case_t saved = { "114: a state has both registers", 114, 0, 16, 64,
   { { 0x6001, 1 }, { 0xA000, 6 }, { 0xC000, 9 } },
   { X, X, X, X }, { X, X, X, X, 0x109, X, X, X } };
static const case_t other = { "", 114, 0, 16, 64, { { 0x6001, 0 } },
   { X, X, X, X }, { X, X, X, X, X, X, X, X } };

/* An UNROM-512, then a mode that has no mapper */
static const case_t saved468 = { "468: a state has the mapper from before", 468, 0, 32, 0,
   { { 0x5701, 0 }, { 0x5700, 0xB0 }, { 0x8000, 2 }, { 0x5700, 0x30 } },
   { 4, 5, 0x3E, 0x3F }, { X, X, X, X, X, X, X, X } };
static const case_t other468 = { "", 468, 0, 32, 0, { { 0x6001, 0 } },
   { X, X, X, X }, { X, X, X, X, X, X, X, X } };

/* $E001 with a latch of 0 */
static const case_t mmc3a = { "", 12, 0, 16, 32,
   { { 0xC000, 0 }, { 0xC001, 0 }, { 0xE001, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X } };
static const case_t mmc3  = { "", 4, -1, 16, 32,
   { { 0xC000, 0 }, { 0xC001, 0 }, { 0xE001, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X } };

static const case_t m91 = { "91: an interrupt after a count", 91, 1, 16, 64,
      { { 0x6007, 0x20 }, { 0x7006, 0 }, { 0x7007, 0 }, { 0x7002, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };

/* An FME-7, whose counter can run without giving interrupts */
static const case_t fme7 = { "342: an interrupt of an FME-7", 342, 0, 16, 0,
   { { 0x5003, 0x80 }, { 0x5006, 0x19 }, { 0x5007, 0x80 }, { 0x8000, 14 }, { 0xA000, 0 }, { 0x8000, 15 },
     { 0xA000, 8 }, { 0x8000, 13 }, { 0xA000, 0x81 } },
   { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
static const case_t fme7_off = { "342: and none if only its counter is on", 342, 0, 16, 0,
   { { 0x5003, 0x80 }, { 0x5006, 0x19 }, { 0x5007, 0x80 }, { 0x8000, 14 }, { 0xA000, 0 }, { 0x8000, 15 },
     { 0xA000, 8 }, { 0x8000, 13 }, { 0xA000, 0x80 } },
   { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };

/* ---- frontend ---- */

static int failed;

static void check(int ok, const char *what)
{
   printf("%-46s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      failed = 1;
}

/* Two tiles next to each other, in the upper and in the lower half, then a
 * sprite in each */
static const unsigned char spots[6][2] = {
   { 100, 40 }, { 108, 40 }, { 100, 200 }, { 108, 200 }, { 44, 64 }, { 44, 184 } };
static unsigned long pixels[6];
static size_t pixel_size = 2;
static int quietest, loudest;

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned i;
   (void)w;
   for (i = 0; data && i < 6 && h > 200; i++)
   {
      const unsigned char *line = (const unsigned char *)data + spots[i][1] * pitch;
      const unsigned char *pixel = line + spots[i][0] * pixel_size;
      size_t n;
      pixels[i] = 0;
      for (n = 0; n < pixel_size; n++)
         pixels[i] = pixels[i] << 8 | pixel[n];
   }
}

/* How loud channels are next to a square of the APU at 15 */
static double sound_sum;  /* of how far from 0 samples are */
static double sound_count;
static double sound_turns;  /* how often they went from one side to the other */
static int sound_side;

static void audio_cb(int16_t l, int16_t r)
{
   sound_sum += (l < 0) ? -(double)l : l;
   if (l && (l < 0) != sound_side)
   {
      sound_side = l < 0;
      sound_turns++;
   }
   sound_count++;
   (void)r;
   if (l < quietest)
      quietest = l;
   if (l > loudest)
      loudest = l;
}

static size_t audio_batch_cb(const int16_t *d, size_t frames)
{
   size_t i;
   for (i = 0; i < frames; i++)
      audio_cb(d[i * 2], d[i * 2 + 1]);
   return frames;
}

static void input_poll_cb(void) { }

static int16_t input_state_cb(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   (void)port; (void)dev; (void)idx; (void)id;
   return 0;
}

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   (void)level; (void)fmt;
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pixel_size = (*(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888) ? 4 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      default:
         return false;
   }
}

/* ---- generated content ---- */

static int write_file(const char *path, const unsigned char *data, size_t size)
{
   FILE *f = fopen(path, "wb");
   int ok;
   if (!f)
      return 0;
   ok = fwrite(data, 1, size, f) == size;
   return fclose(f) == 0 && ok;
}

static unsigned char code[CODE_SIZE];
static unsigned pc;
static int battery;
static unsigned char console_region; /* byte 12 of a NES 2.0 header */
static void (*own_code)(void); /* if set, what the image does after the writes */
static unsigned nmi_vector, irq_vector; /* in place of the usual, if set */

static void op(unsigned o, unsigned v)
{
   code[pc++] = (unsigned char)o;
   code[pc++] = (unsigned char)v;
}

static void op_abs(unsigned o, unsigned a)
{
   op(o, a & 0xFF);
   code[pc++] = (unsigned char)(a >> 8);
}

static void store(unsigned addr, unsigned data)
{
   op(0xA9, data);
   op_abs(0x8D, addr);
}

static void ppu_addr(unsigned addr)
{
   store(0x2006, addr >> 8);
   store(0x2006, addr & 0xFF);
}

static int write_program(const case_t *t)
{
   unsigned i, loop;

   memset(code, 0xEA, sizeof(code));
   pc = 0;
   for (i = 0; t->writes[i].addr; i++)
   {
      if (t->writes[i].addr >= 0x2000)
         store(t->writes[i].addr, t->writes[i].data);
      else
      {
         ppu_addr(t->writes[i].addr);
         store(0x2007, t->writes[i].data);
      }
   }
   if (own_code)
   {
      own_code();
      return pc <= sizeof(code);
   }
   loop = CODE + pc;
   for (i = 0; i < 4; i++)
   {
      op_abs(0xAD, 0x8000 + i * PRG_BANK + NUMBER);
      op_abs(0x8D, RESULT + i);
   }
   for (i = 0; i < 4; i++)
   {
      ppu_addr(0x2000 + i * 0x400);
      store(0x2007, i + 1);
   }
   for (i = 0; i < 4; i++)
   {
      ppu_addr(0x2000 + i * 0x400);
      op_abs(0xAD, 0x2007);
      op_abs(0xAD, 0x2007);
      op_abs(0x8D, NAMETABLE + i);
   }
   for (i = 0; i < 8; i++)
   {
      ppu_addr(i * CHR_BANK);
      op_abs(0xAD, 0x2007);
      op_abs(0xAD, 0x2007);
      op_abs(0x8D, RESULT + 4 + i * 2);
      op_abs(0xAD, 0x2007);
      op_abs(0x8D, RESULT + 5 + i * 2);
   }
   if (t == &m91 || t == &fme7 || t == &fme7_off || t->writes[0].addr == 0xC000) /* wait for an interrupt */
   {
      store(0x2000, 0x08);
      store(0x2001, 0x18);
      op(0x58, 0xEA);                           /* cli */
      loop = CODE + pc;
   }
   op_abs(0x4C, loop);
   return pc <= sizeof(code);
}

static unsigned console;       /* if not 0, for this kind of console on a chip */
static unsigned swapped;       /* bits of its opcodes that change places, */
static unsigned swapped_by;    /* with those so many above */

/* Swaps bits of the opcodes in a program, as some consoles do, up to where it
 * turns that off. */
static void scramble(unsigned char *p, unsigned size, unsigned bits, unsigned shift)
{
   unsigned i = 0;

   while (i < size)
   {
      unsigned const o = p[i];
      unsigned const low = o & 0x1F;
      unsigned length = 2;

      if (o == 0x20 || (low >= 0x0C && low != 0x10) || low == 0x19)
         length = 3;
      if ((low & 0x0F) == 0x08 || (o & 0x0F) == 0x0A || o == 0x40 || o == 0x60 || !o)
         length = 1;
      if (low >= 0x10 && low <= 0x17)
         length = 2;
      p[i] = (unsigned char)((o & ~(bits | bits << shift)) | (o >> shift & bits) | (o & bits) << shift);
      if (length == 3 && o == 0x8D && p[i + 1] == 0x1C && p[i + 2] == 0x41)
         return;
      i += length;
   }
}

static int write_rom(const case_t *t)
{
   static const unsigned char boot[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A,             /* sei; cld; stack */
      0xA9, 0x00, 0x8D, 0x00, 0x20, 0x8D, 0x01, 0x20, 0x85, IRQ_SEEN,
      0xA9, 0x40, 0x8D, 0x17, 0x40,
      0x2C, 0x02, 0x20, 0x10, 0xFB,             /* two vertical blanks */
      0x2C, 0x02, 0x20, 0x10, 0xFB,
      0xA2, 0x00,
      0xBD, 0x00, 0xF0, 0x9D, 0x00, 0x03,       /* copy to $0300-$05FF */
      0xBD, 0x00, 0xF1, 0x9D, 0x00, 0x04,
      0xBD, 0x00, 0xF2, 0x9D, 0x00, 0x05,
      0xE8, 0xD0, 0xEB,
      0x4C, 0x00, 0x03 };
   static const unsigned char irq[] = {
      0xA9, 0x01, 0x85, IRQ_SEEN, 0x8D, 0x00, 0xE0, 0x40 };
   size_t prg          = (size_t)t->prg * 0x4000;
   size_t chr          = (size_t)t->chr * 0x2000;
   unsigned char *rom  = (unsigned char *)calloc(1, 16 + prg + chr);
   unsigned bank;
   int ok;

   if (!rom || !write_program(t))
   {
      free(rom);
      return 0;
   }
   memcpy(rom, "NES\x1A", 4);
   rom[4] = (unsigned char)t->prg;
   rom[5] = (unsigned char)t->chr;
   rom[6] = (unsigned char)(t->mapper << 4);
   rom[7] = (unsigned char)(t->mapper & 0xF0);
   if (battery)
      rom[6] |= 0x02;
   if (t->submapper >= 0)
   {
      rom[7] |= 0x08;
      rom[8]  = (unsigned char)(t->submapper << 4 | t->mapper >> 8);
      rom[12] = console_region;
      if (console)
      {
         rom[7] |= 0x03;
         rom[13] = (unsigned char)console;
      }
      rom[10] = (battery > 1) ? battery << 4 : 7; /* 8 KiB of PRG RAM, or what is saved */
   }
   for (bank = 0; bank < prg / PRG_BANK; bank++)
   {
      unsigned char *p = rom + 16 + bank * PRG_BANK;
      memcpy(p + PROGRAM, code, sizeof(code));
      memcpy(p + 0x1F00, boot, sizeof(boot));
      memcpy(p + 0x1F80, irq, sizeof(irq));
      p[NUMBER] = (unsigned char)bank;
      if (swapped)
      {
         scramble(p + PROGRAM, pc, swapped, swapped_by);
         scramble(p + 0x1F00, sizeof(boot), swapped, swapped_by);
         scramble(p + 0x1F80, sizeof(irq), swapped, swapped_by);
      }
      p[0x1FFC] = 0x00;
      p[0x1FFE] = 0x80;
      p[0x1FFB] = p[0x1FFD] = p[0x1FFF] = 0xFF;
      if (nmi_vector)
      {
         p[0x1FFA] = (unsigned char)nmi_vector;
         p[0x1FFB] = (unsigned char)(nmi_vector >> 8);
         p[0x1FFE] = (unsigned char)irq_vector;
         p[0x1FFF] = (unsigned char)(irq_vector >> 8);
      }
   }
   for (bank = 0; bank < chr / CHR_BANK; bank++)
   {
      unsigned char *p = rom + 16 + prg + bank * CHR_BANK;
      p[0] = (unsigned char)bank;
      p[1] = (unsigned char)(bank >> 8);
   }
   ok = write_file(ROM_NAME, rom, 16 + prg + chr);
   free(rom);
   return ok;
}

/* ---- test ---- */

typedef struct
{
   void (*set_environment)(retro_environment_t);
   void (*set_video_refresh)(retro_video_refresh_t);
   void (*set_audio_sample)(retro_audio_sample_t);
   void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
   void (*init)(void);
   void (*deinit)(void);
   bool (*load_game)(const struct retro_game_info *);
   void (*unload_game)(void);
   void (*run)(void);
   void (*get_system_av_info)(struct retro_system_av_info *);
   void *(*get_memory_data)(unsigned);
   size_t (*get_memory_size)(unsigned);
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
} core_t;

static core_t c;

/* The symbol is copied out as the type the loader returns: casting a
 * function pointer to void * is not C89. */
static int load_sym(void *lib, const char *name, void *dst)
{
#ifdef _WIN32
   FARPROC p = GetProcAddress((HMODULE)lib, name);
#else
   void *p = dlsym(lib, name);
#endif
   if (!p)
   {
      fprintf(stderr, "missing %s\n", name);
      return 0;
   }
   memcpy(dst, &p, sizeof(p));
   return 1;
}

static int load_core(void *lib)
{
   return load_sym(lib, "retro_set_environment", &c.set_environment)
         && load_sym(lib, "retro_set_video_refresh", &c.set_video_refresh)
         && load_sym(lib, "retro_set_audio_sample", &c.set_audio_sample)
         && load_sym(lib, "retro_set_audio_sample_batch", &c.set_audio_sample_batch)
         && load_sym(lib, "retro_set_input_poll", &c.set_input_poll)
         && load_sym(lib, "retro_set_input_state", &c.set_input_state)
         && load_sym(lib, "retro_init", &c.init)
         && load_sym(lib, "retro_deinit", &c.deinit)
         && load_sym(lib, "retro_load_game", &c.load_game)
         && load_sym(lib, "retro_unload_game", &c.unload_game)
         && load_sym(lib, "retro_run", &c.run)
         && load_sym(lib, "retro_get_system_av_info", &c.get_system_av_info)
         && load_sym(lib, "retro_get_memory_data", &c.get_memory_data)
         && load_sym(lib, "retro_get_memory_size", &c.get_memory_size)
         && load_sym(lib, "retro_serialize_size", &c.serialize_size)
         && load_sym(lib, "retro_serialize", &c.serialize)
         && load_sym(lib, "retro_unserialize", &c.unserialize);
}

static int load_game(const char *path)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = path;
   return c.load_game(&gi);
}

static unsigned ram(unsigned addr)
{
   return ((const unsigned char *)c.get_memory_data(RETRO_MEMORY_SYSTEM_RAM))[addr];
}

/* Leaves the game running. */
static int play(const case_t *t)
{
   int frames;

   if (!write_rom(t) || !load_game(ROM_NAME))
      return 0;
   for (frames = 0; frames < 10; frames++)
      c.run();
   return 1;
}

static int as_expected(const case_t *t)
{
   int i;
   int ok = 1;

   for (i = 0; i < 4; i++)
   {
      int got = (int)ram(RESULT + i);
      if (t->prg_banks[i] != X && t->prg_banks[i] != got)
      {
         printf("  PRG at $%04x is bank $%x, not $%x\n", 0x8000 + i * PRG_BANK, got,
               t->prg_banks[i]);
         ok = 0;
      }
   }
   for (i = 0; i < 8; i++)
   {
      int got = (int)ram(RESULT + 4 + i * 2);
      if (t->chr_banks[i] != RAM)
         got |= (int)ram(RESULT + 5 + i * 2) << 8;
      if (t->chr_banks[i] != X && t->chr_banks[i] != got)
      {
         printf("  CHR at $%04x is bank $%x, not $%x\n", i * CHR_BANK, got, t->chr_banks[i]);
         ok = 0;
      }
   }
   if (t->mirroring)
   {
      int got = 0;
      for (i = 0; i < 4; i++)
         got = got << 4 | (int)(ram(NAMETABLE + i) & 0x0F);
      if (got != t->mirroring)
      {
         printf("  mirroring is %04x, not %04x\n", (unsigned)got, (unsigned)t->mirroring);
         ok = 0;
      }
   }
   return ok;
}

static void test_state(const case_t *had, const case_t *next)
{
   size_t size;
   void *state;
   int i;
   int ok = 0;

   if (!play(had))
   {
      check(0, had->name);
      return;
   }
   size  = c.serialize_size();
   state = malloc(size);
   if (state && c.serialize(state, size))
   {
      c.unload_game();
      ok = play(next) && c.unserialize(state, size);
      for (i = 0; i < 3; i++)
         c.run();
      ok = ok && as_expected(had);
   }
   free(state);
   c.unload_game();
   check(ok, had->name);
}

static void fill(unsigned addr, unsigned count, unsigned data)
{
   unsigned loop;
   ppu_addr(addr);
   op(0xA2, count & 0xFF);
   op(0xA9, data);
   loop = pc;
   op_abs(0x8D, 0x2007);
   op(0xCA, 0xD0);
   code[pc] = (unsigned char)(loop - pc - 1);
   pc++;
}

/* Shows tile 0 everywhere, and sprites of it. In the first pattern table it
 * has the first plane only, in the other one the second. */
static unsigned mode;    /* for $5000 */
static unsigned control; /* for $2000 */

static void picture_code(void)
{
   static const unsigned char colors[] = { 0x0F, 0x16, 0x2A, 0x12 };
   unsigned i, loop;
   for (i = 0; i < 4; i++)
   {
      fill((i >> 1) * 0x1000 + (i & 1) * 8, 8, (i == 0 || i == 3) ? 0xFF : 0);
      fill(0x2000 + i * 0x100, 0x100, 0);
   }
   for (i = 0; i < 8; i++)
   {
      ppu_addr(0x3F00 + (i & 3) + (i >> 2) * 0x10);
      store(0x2007, colors[i & 3]);
   }
   op(0xA9, 0xFF);                              /* no sprites */
   op(0xA2, 0x00);
   loop = pc;
   op_abs(0x9D, 0x0700);
   op(0xE8, 0xD0);
   code[pc] = (unsigned char)(loop - pc - 1);
   pc++;
   for (i = 0; i < 8; i++)                      /* but 16 by 16 pixels in each half */
   {
      store(0x0700 + i * 4, ((i & 4) ? 180 : 60) + (i & 2) * 4);
      store(0x0701 + i * 4, 0);
      store(0x0702 + i * 4, 0);
      store(0x0703 + i * 4, 40 + (i & 1) * 8);
   }
   store(0x5000, mode);
   loop = CODE + pc;
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x4014, 0x07);
   store(0x2005, 0x00);
   store(0x2005, 0x00);
   store(0x2000, control);
   store(0x2001, 0x1E);
   op_abs(0x4C, loop);
}

/* Which half of the CHR RAM is shown goes by the half of the screen, whatever
 * $2000 has, or tiles are of one plane, the second in odd columns. */
static void test_pictures(void)
{
   static const case_t halves[] = {
      { "162: each half of the screen has its tiles", 162, -1, 16, 0, { { 0x5300, 7 } },
         { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 },
      { "163: each half of the screen has its tiles", 163, -1, 16, 0, { { 0x5300, 4 } },
         { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 } };
   static const case_t planes = { "164: tiles of one plane", 164, -1, 16, 0, { { 0x5300, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   unsigned i;
   int ok;

   own_code = picture_code;
   for (i = 0; i < 2; i++)
   {
      unsigned long plain;
      control = 0;
      mode    = 0;
      ok      = play(&halves[i]) && pixels[0] == pixels[2] && pixels[4] == pixels[5];
      plain   = pixels[0];
      c.unload_game();
      mode    = 0x80;
      for (; control < 0x20; control += 8)
      {
         ok = ok && play(&halves[i]) && pixels[0] == plain && pixels[1] == plain
               && pixels[2] != plain && pixels[3] == pixels[2]
               && pixels[4] == plain && pixels[5] == pixels[2];
         c.unload_game();
      }
      check(ok, halves[i].name);
   }

   control = 0;
   mode    = 0x80;
   ok      = play(&planes) && pixels[0] != pixels[1] && pixels[0] == pixels[3]
         && pixels[1] == pixels[2] && pixels[4] == pixels[5];
   c.unload_game();
   own_code = NULL;
   check(ok, planes.name);
}

/* Tile 3 is solid in the first pattern table, and all is blank in the second. With
 * 'mode' in $5200 the MMC5 has a nametable of its own for some columns, of whose rows
 * the first 16 have the tile; else that is everywhere, and the banks that are written
 * last are those for the background with large sprites. */
static void mmc5_picture_code(void)
{
   unsigned i, loop;
   store(0x5101, 0x01);
   store(0x5123, 0x00);
   store(0x5127, 0x01);
   for (i = 0; i < 2; i++)
      fill(i * 0x1000, 0x100, 0);
   fill(0x0030, 0x10, 0xFF);
   store(0x5104, 0x02);
   store(0x5105, 0x00);
   for (i = 0; i < 4; i++)
      fill(0x2000 + i * 0x100, 0x100, mode ? 0 : 3);
   op(0xA2, 0x00);
   loop = pc;
   for (i = 0; i < 4; i++)
   {
      op(0xA9, i < 2 ? 3 : 0);
      op_abs(0x9D, 0x5C00 + i * 0x100);
   }
   op(0xE8, 0xD0);
   code[pc] = (unsigned char)(loop - pc - 1);
   pc++;
   ppu_addr(0x3F00);
   for (i = 0; i < 16; i++)
      store(0x2007, 0x0F + (i & 3) * 0x11);
   if (!mode)
      store(0x512B, 0x01);
   store(0x5104, mode ? 0x01 : 0x00);
   store(0x5200, mode);
   store(0x5202, 0x00);
   loop = CODE + pc;
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x5201, 120);
   store(0x2000, 0x00);
   store(0x2005, 0x00);
   store(0x2005, 0x00);
   store(0x2001, 0x0A);
   op_abs(0x4C, loop);
}

/* Samples are what is read from $8000-$BFFF, with $5010 at 'mode'. With $100 it only
 * waits for the interrupt that a 0 gives. */
static void mmc5_sample_code(void)
{
   unsigned loop, i;
   store(0x5102, 0x02);
   store(0x5103, 0x01);
   store(0x5100, 0x03);
   store(0x5113, 0x00);                         /* the same RAM at $6000 and at $8000 */
   store(0x5114, 0x00);
   store(0x6000, 0x10);
   store(0x6001, 0xF0);
   store(0x6002, 0x00);
   store(0x5010, mode & 0xFF);
   if (mode & 0x100)                            /* the handler doesn't stop it */
   {
      op(0x58, 0xEA);
      op_abs(0xAD, 0x8002);
      op_abs(0x4C, CODE + pc);
      return;
   }
   op_abs(0xAD, 0x8001);
   op_abs(0xAD, 0x5010);
   op(0x85, 0x41);
   op_abs(0xAD, 0x8002);                        /* 0 is for an interrupt */
   op_abs(0xAD, 0x5010);
   op(0x85, 0x42);
   op_abs(0xAD, 0x5010);
   op(0x85, 0x43);
   op_abs(0xAD, 0x8002);
   op_abs(0xAD, 0x8001);
   op_abs(0xAD, 0x5010);
   op(0x85, 0x44);
   loop = CODE + pc;
   for (i = 0; i < 2; i++)
   {
      op(0xA2, i);
      op_abs(0xBD, 0x8000);
      op(0x85, 0x45 + i);
      op(0xA2, 0xFF);
      op(0xCA, 0xD0);
      code[pc++] = 0xFD;
   }
   op_abs(0x4C, loop);
}

/* The first square, which sounds for 6 steps of 240 Hz if 'mode' is 0; else for good,
 * and with 2 it fades again and again. $41 has if it sounds. */
static void mmc5_square_code(void)
{
   unsigned loop;
   store(0x5015, 0x01);
   store(0x5000, mode == 2 ? 0xAF : mode ? 0xBF : 0x9F);
   store(0x5002, 0xFD);
   store(0x5003, 0x38);
   loop = CODE + pc;
   op_abs(0xAD, 0x5015);
   op(0x85, 0x41);
   op_abs(0x4C, loop);
}

static void test_mmc5(void)
{
#define MMC5(name) { name, 5, -1, 8, 0, { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
   static const case_t split = MMC5("5: a split, with banks for each tile beside it");
   static const case_t small = MMC5("5: one set of banks with small sprites");
   static const case_t samples = MMC5("5: samples from what is read");
   static const case_t squares = MMC5("5: its squares end and fade");
   static const case_t fading  = MMC5("5: which go on in a state");
#undef MMC5
   int swing[3];
   size_t size;
   void *state;
   unsigned long first[6];
   unsigned i, k;
   int ok;

   own_code = mmc5_picture_code;
   mode     = 0x80 | 13;                        /* spots 0 and 2 are left of it */
   ok       = play(&split) && pixels[2] != pixels[3] && pixels[0] == pixels[3] && pixels[1] == pixels[3];
   memcpy(first, pixels, sizeof(first));
   c.unload_game();
   mode    |= 0x40;
   ok       = play(&split) && ok && pixels[3] == first[2] && pixels[2] == first[3] && pixels[1] == first[1];
   c.unload_game();
   check(ok, split.name);
   mode     = 0;
   ok       = play(&small) && pixels[0] == first[2] && pixels[3] == first[2];
   c.unload_game();
   check(ok, small.name);

   own_code = mmc5_sample_code;
   for (i = 0; i < 2; i++)
   {
      unsigned const tripped = i ? 0x80 : 0;
      mode     = 0x80 | i;
      ok       = play(&samples) && (!i || ok);
      for (k = 0; k < 30; k++)
      {
         if (k == 20)
            quietest = loudest = 0;
         c.run();
      }
      ok = ok && ram(0x41) == 0 && ram(0x42) == tripped && ram(0x43) == 0 && ram(0x44) == 0
            && ram(0x45) == 0x10 && ram(0x46) == 0xF0 && (loudest - quietest > 0x400) == (i != 0);
      c.unload_game();
   }
   for (i = 0; i < 2; i++)
   {
      mode = 0x101 | i << 7;
      ok   = play(&samples) && ok && !ram(IRQ_SEEN) == !i;
      c.unload_game();
   }
   check(ok, samples.name);

   own_code = mmc5_square_code;
   ok       = 1;
   for (mode = 0; mode < 3; mode++)
   {
      ok = play(&squares) && ok;
      for (i = 0; i < 3; i++)                   /* it fades in 64 frames */
      {
         for (k = 0; k < 20; k++)
         {
            if (k == 16)
               quietest = loudest = 0;
            c.run();
         }
         swing[i] = loudest - quietest;
      }
      ok = ok && ram(0x41) == (mode != 0) && (swing[0] > 0x100) == (mode != 0)
            && (mode != 1 || swing[2] * 10 > swing[0] * 9) && (mode != 2 || (swing[1] * 3 < swing[0] * 2 && swing[2] > swing[0]));
      if (mode < 2)
         c.unload_game();
   }
   check(ok, squares.name);
   size  = c.serialize_size();
   state = malloc(size);
   ok    = state && c.serialize(state, size);
   for (k = 0; k < 10; k++)
   {
      if (k == 6)
         quietest = loudest = 0;
      c.run();
   }
   swing[0] = loudest - quietest;
   c.unload_game();
   own_code = mmc5_picture_code;                /* never writes to the squares */
   mode     = 0;
   ok       = ok && play(&small) && c.unserialize(state, size);
   for (k = 0; k < 10; k++)
   {
      if (k == 6)
         quietest = loudest = 0;
      c.run();
   }
   swing[1] = loudest - quietest;
   c.unload_game();
   free(state);
   check(ok && swing[0] > 0x40 && abs(swing[1] - swing[0]) * 8 < swing[0], fading.name);
   own_code = NULL;
}

/* What is clocked into the EEPROM, a bit at a time; and after every clock what
 * it put out is stored at $0600. */
static unsigned char lines[256];
static unsigned line_count;

static void clock_bits(unsigned value, unsigned count)
{
   while (count--)
   {
      unsigned data = value >> count & 1;
      lines[line_count++] = (unsigned char)(0x10 | data);
      lines[line_count++] = (unsigned char)(0x14 | data);
   }
}

/* and end it */
static void deselect(void)
{
   lines[line_count++] = 0x00;
}

static void eeprom_code(void)
{
   unsigned i, loop;
   unsigned const table = CODE + pc + 25;
   op(0xA2, 0x00);
   loop = CODE + pc;
   op_abs(0xBD, table);
   op_abs(0x8D, 0x5200);
   op_abs(0xAD, 0x5400);
   op_abs(0x9D, 0x0600);
   op(0xE8, 0xE0);
   code[pc++] = (unsigned char)line_count;
   op(0xF0, 0x03);
   op_abs(0x4C, loop);
   op_abs(0x4C, CODE + pc);
   for (i = 0; i < line_count; i++)
      code[pc++] = lines[i];
}

/* The byte whose last bit was clocked before entry 'end' */
static unsigned read_out(unsigned end)
{
   unsigned value = 0;
   unsigned i;
   for (i = end - 16; i < end; i += 2)
      value = value << 1 | !(ram(0x0600 + i + 1) & 4);
   return value;
}

static void test_eeprom(void)
{
   static const case_t t = { "164: the EEPROM keeps what is written once allowed", 164, -1, 16, 0,
      { { 0x5000, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   const unsigned char *save;
   unsigned at[2];
   int ok;

   line_count = 0;
   clock_bits(5 << 9 | 0x121, 12);              /* write, not yet allowed */
   clock_bits(0x77, 8);
   deselect();
   clock_bits(4 << 9 | 0x180, 12);              /* allow */
   deselect();
   clock_bits(5 << 9 | 0x122, 12);
   clock_bits(0xA5, 8);
   deselect();
   clock_bits(6 << 9 | 0x121, 12);              /* read, and the next as well */
   clock_bits(0, 16);
   at[1] = line_count;
   at[0] = line_count - 16;
   deselect();

   own_code = eeprom_code;
   ok       = play(&t) && c.get_memory_size(RETRO_MEMORY_SAVE_RAM) == 0x200;
   own_code = NULL;
   save     = ok ? (const unsigned char *)c.get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
   ok       = save && save[0x122] == 0xA5 && save[0x121] != 0x77
         && read_out(at[0]) == save[0x121] && read_out(at[1]) == 0xA5;
   c.unload_game();
   check(ok, t.name);
}

/* Codes that are nearly silence, each once the last was played */
static void speech_code(void)
{
   unsigned i, loop;
   loop = CODE + pc;
   for (i = 0; i < 2; i++)
   {
      store(0x5800, i ? 0x10 : 0x18);
      op(0xE6, 0x41);
      op_abs(0x2C, 0x5800);
      op(0x50, 0xFB);
   }
   op_abs(0x4C, loop);
}

static void test_speech(void)
{
   static const case_t t = { "178: speech, 29 codes a frame", 178, -1, 16, 0, { { 0x4800, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   unsigned count;
   int frames;
   int ok;

   own_code = speech_code;
   ok       = play(&t);
   own_code = NULL;
   for (frames = 0; ok && frames < 60; frames++)
      c.run();
   quietest = 0x7FFF;
   loudest  = -0x7FFF;
   count    = ok ? ram(0x0041) : 0;
   for (frames = 0; ok && frames < 6; frames++)
      c.run();
   count = ok ? (ram(0x0041) - count) & 0xFF : 0;
   ok    = ok && count >= 27 * 6 && count <= 30 * 6 && loudest - quietest < 0x200;
   c.unload_game();
   check(ok, t.name);
}

/* Reading some tiles selects the other bank of their half of CHR, not of both. */
static void latch_code(void)
{
   unsigned i;
   ppu_addr(0x0FE8);
   op_abs(0xAD, 0x2007);
   for (i = 0; i < 2; i++)
   {
      ppu_addr(i * 0x1000);
      op_abs(0xAD, 0x2007);
      op_abs(0xAD, 0x2007);
      op_abs(0x8D, 0x0041 + i);
   }
   op_abs(0x4C, CODE + pc);
}

static void test_latch(void)
{
   static const case_t t = { "165: a tile selects a bank of its half", 165, -1, 16, 16,
      { { 0x8000, 0 }, { 0x8001, 0x14 }, { 0x8000, 1 }, { 0x8001, 0x18 },
        { 0x8000, 2 }, { 0x8001, 0x20 }, { 0x8000, 4 }, { 0x8001, 0x24 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   int ok;

   own_code = latch_code;
   ok       = play(&t) && ram(0x0041) == 0x18 && ram(0x0042) == 0x20;
   own_code = NULL;
   c.unload_game();
   check(ok, t.name);
}

/* What is at $6000 */
static void low_code(void)
{
   op_abs(0xAD, 0x6000 + NUMBER);
   op_abs(0x8D, RESULT);
   op_abs(0x4C, CODE + pc);
}

static void test_low(void)
{
   static const case_t t[] = {
      { "108: selects PRG from $F000", 108, 1, 8, 0, { { 0xF000, 5 }, { 0xEFFF, 3 } },
         { 5, X, X, X }, { X, X, X, X, X, X, X, X }, 0 },
      { "108: selects PRG from $E000", 108, 2, 8, 4, { { 0xE000, 2 }, { 0xDFFF, 1 } },
         { 2, X, X, X }, { X, X, X, X, X, X, X, X }, 0 },
      { "108: selects PRG from $8000", 108, 3, 8, 0, { { 0x9000, 6 } },
         { 6, X, X, X }, { X, X, X, X, X, X, X, X }, 0 },
      { "108: selects CHR alone", 108, 4, 8, 2, { { 0x9000, 1 } },
         { 15, X, X, X }, { X, X, X, X, X, X, X, X }, 0 },
      { "125: a register from $6000 to $7FFF", 125, -1, 8, 0, { { 0x7FFF, 5 } },
         { 5, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
   };
   unsigned i;

   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      int ok;
      own_code = low_code;
      ok       = play(&t[i]) && as_expected(&t[i]);
      own_code = NULL;
      c.unload_game();
      check(ok, t[i].name);
   }
}

static void test_168(void)
{
   static const case_t saved_chr = { "168: a battery keeps half of CHR RAM", 168, -1, 4, 0,
      { { 0x8000, 9 }, { 0x1000, 0x77 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t irq  = { "168: an interrupt after 1024 cycles", 168, -1, 4, 0,
      { { 0xC000, 0xFF }, { 0xC000, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t none = { "168: none while held back", 168, -1, 4, 0,
      { { 0xC000, 0xFF } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   const unsigned char *save;
   int ok;

   battery = 1;
   ok      = play(&saved_chr) && c.get_memory_size(RETRO_MEMORY_SAVE_RAM) == 0x8000;
   battery = 0;
   save    = ok ? (const unsigned char *)c.get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
   ok      = save && save[0x1000] == 0x77;
   c.unload_game();
   check(ok, saved_chr.name);

   ok = play(&irq) && ram(IRQ_SEEN);
   c.unload_game();
   check(ok, irq.name);
   ok = play(&none) && !ram(IRQ_SEEN);
   c.unload_game();
   check(ok, none.name);
}

/* Counts until there is an interrupt. */
static void count_code(void)
{
   unsigned loop;
   op(0xA9, 0x00);
   op(0x85, 0x42);
   op(0x85, 0x43);
   op(0x58, 0xEA);                              /* cli */
   loop = CODE + pc;
   op(0xE6, 0x42);
   op(0xD0, 0x02);
   op(0xE6, 0x43);
   op_abs(0x4C, loop);
}

/* These can count cycles instead of scanlines. */
static void test_cycle_counters(void)
{
   static const case_t t[] = {
      { "24: counts cycles", 24, -1, 8, 8, { { 0xF000, 0 }, { 0xF001, 6 } },
         { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 },
      { "85: counts cycles", 85, -1, 8, 8, { { 0xE010, 0 }, { 0xF000, 6 } },
         { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 } };
   unsigned i;

   own_code = count_code;
   for (i = 0; i < 2; i++)
   {
      int const ok = play(&t[i]) && ram(IRQ_SEEN) && !ram(0x43) && ram(0x42) > 10 && ram(0x42) < 40;
      c.unload_game();
      check(ok, t[i].name);
   }
   own_code = NULL;
}

static void test_scrambled(void)
{
   static const struct { case_t t; unsigned bits, by; } own[] = {
      { { "256: opcodes with bits 4 and 5 swapped", 256, 11, 16, 16, { { 0x4107, 4 } },
         { 4, 0, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } }, 0x10, 1 },
      { { "256: with 1 and 2, and 6 and 7", 256, 12, 16, 16, { { 0x4107, 4 } },
         { 4, 0, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } }, 0x42, 1 },
      { { "256: with 1 and 4", 256, 13, 16, 16, { { 0x4107, 4 } },
         { 4, 0, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } }, 0x02, 3 },
      { { "256: with 6 and 7", 256, 14, 16, 16, { { 0x4107, 4 } },
         { 4, 0, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } }, 0x40, 1 },
      { { "256: with 5 and 6", 256, 15, 16, 16, { { 0x4107, 4 } },
         { 4, 0, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } }, 0x20, 1 },
      { { "256: until a game turns that off", 256, 12, 16, 16, { { 0x4107, 4 }, { 0x411C, 0 }, { 0x4108, 5 } },
         { 4, 5, 0x1E, 0x1F }, { X, X, X, X, X, X, X, X } }, 0x42, 1 } };
   unsigned i;

   for (i = 0; i < sizeof(own) / sizeof(own[0]); i++)
   {
      int ok;
      swapped    = own[i].bits;
      swapped_by = own[i].by;
      ok         = play(&own[i].t) && as_expected(&own[i].t);
      swapped    = 0;
      c.unload_game();
      check(ok, own[i].t.name);
   }
}

static void late_console_code(void)
{
   unsigned loop;
   store(0x0910, 0x5A);
   store(0x0110, 0x11);
   store(0x2046, 0x21);                         /* $2006 if there are mirrors */
   ppu_addr(0x2105);
   store(0x2007, 0x77);
   ppu_addr(0x2105);
   op_abs(0xAD, 0x2007);
   op_abs(0xAD, 0x2007);
   op(0x85, 0x43);
   store(0x414C, 0x1F);
   op_abs(0xAD, 0x414C);
   op(0x85, 0x44);
   loop = CODE + pc;
   op_abs(0xAD, 0x0910);
   op(0x85, 0x41);
   op_abs(0xAD, 0x1910);
   op(0x85, 0x42);
   op_abs(0x4C, loop);
}

static void test_late_consoles(void)
{
#define CONSOLE(name) { name, 256, 0, 16, 16, { { 0x4107, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
   static const case_t vt369 = CONSOLE("256: a VT369 has no mirrors of the PPU, and more RAM");
   static const case_t vt09  = CONSOLE("256: a VT09 has more RAM");
   static const case_t vt03  = CONSOLE("256: a VT03 has not");
#undef CONSOLE
   int ok;

   own_code = late_console_code;
   console  = 10;
   ok       = play(&vt369) && ram(0x41) == 0x5A && ram(0x43) == 0x77 && ram(0x44) == 0x1F;
   c.unload_game();
   check(ok, vt369.name);
   console  = 8;
   ok       = play(&vt09) && ram(0x41) == 0x5A && ram(0x42) == 0x5A;
   c.unload_game();
   check(ok, vt09.name);
   console  = 7;
   ok       = play(&vt03) && ram(0x41) == 0x11 && ram(0x42) == 0x11;
   c.unload_game();
   check(ok, vt03.name);
   console  = 0;
   own_code = NULL;
}

static int is_other;       /* another game on that board */

/* Has two bytes in CHR RAM, and then reads them, and changes one of them */
static void chr_ram_code(void)
{
   unsigned loop;
   ppu_addr(0x0010);
   store(0x2007, 0x11);
   ppu_addr(0x0410);
   store(0x2007, is_other ? 0x33 : 0x22);
   if (mode == 15 && !is_other)
      store(0x8003, 0x00);                      /* it is protected from here */
   store(0x0042, 0x00);
   loop = CODE + pc;
   ppu_addr(0x0410);
   op_abs(0xAD, 0x2007);
   op_abs(0xAD, 0x2007);
   op(0x85, 0x41);
   if (mode == 15)
   {
      ppu_addr(0x0410);
      op_abs(0xEE, 0x0042);
      op_abs(0xAD, 0x0042);
      op_abs(0x8D, 0x2007);
   }
   op_abs(0x4C, loop);
}

/* A state goes on after another game */
static void test_states_of_chr(void)
{
#define CHR_CASE(name, mapper, chr, writes) \
   { name, mapper, mapper > 255 ? 0 : -1, 8, chr, writes, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
#define NONE { { 0x0043, 0 } }
#define SELECT { { 0x4100, 0x40 } }
   static const case_t t[] = {
      CHR_CASE("15: a state has CHR RAM protected", 15, 0, NONE),
      CHR_CASE("157: a state has one bank of CHR", 157, 0, NONE),
      CHR_CASE("262: a state has CHR RAM", 262, 32, SELECT) };
#undef CHR_CASE
#undef NONE
#undef SELECT
   unsigned i, k;

   own_code = chr_ram_code;
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      void *state;
      size_t size;
      int ok;
      mode  = t[i].mapper;
      ok    = play(&t[i]) && ram(0x41) == 0x22;
      size  = c.serialize_size();
      state = malloc(size);
      ok    = ok && state && c.serialize(state, size);
      c.unload_game();
      is_other = 1;
      ok       = play(&t[i]) && ok && c.unserialize(state, size);
      is_other = 0;
      for (k = 0; k < 5; k++)
         c.run();
      ok = ok && ram(0x41) == 0x22;
      c.unload_game();
      free(state);
      check(ok, t[i].name);
   }
   mode     = 0;
   own_code = NULL;
}

static void test_irq(void)
{
   int ok = play(&m91) && ram(IRQ_SEEN);

   c.unload_game();
   check(ok, m91.name);
   ok = play(&mmc3a) && !ram(IRQ_SEEN);

   c.unload_game();
   check(ok, "12: no interrupts with a latch of 0");
   ok = play(&mmc3) && ram(IRQ_SEEN);
   c.unload_game();
   check(ok, "4: interrupts, after a game without");
   ok = play(&fme7) && ram(IRQ_SEEN);
   c.unload_game();
   check(ok, fme7.name);
   ok = play(&fme7_off) && !ram(IRQ_SEEN);
   c.unload_game();
   check(ok, fme7_off.name);
}

/* What $8123 and $8022 have, which flash can change */
static void flash_code(void)
{
   unsigned const loop = CODE + pc;
   op_abs(0xAD, 0x8123);
   op_abs(0x8D, NAMETABLE + 8);
   op_abs(0xAD, 0x8022);
   op_abs(0x8D, NAMETABLE + 9);
   op_abs(0x4C, loop);
}

/* The menu of 342 keeps what games save in a flash chip. In the save, that
 * comes after 32 KiB of RAM. */
static void test_flash(void)
{
#define LAST_32K  { 0x5000, 0xFF }, { 0x5001, 0xFE }
#define UNLOCK(n) { 0x8AAA, 0xAA }, { 0x8555, 0x55 }, { 0x8AAA, n }
#define NOTHING   { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0
   static const case_t program = { "342: writes to its flash", 342, 0, 16, 0,
      { LAST_32K, { 0x5007, 0x0C }, UNLOCK(0xA0), { 0x8123, 0x5A }, UNLOCK(0xA0), { 0x8123, 0xF3 } }, NOTHING };
   static const case_t rom = { "342: PRG can't be written", 342, 0, 16, 0,
      { { 0x5007, 0x0C }, UNLOCK(0xA0), { 0x9FF0, 0x55 }, UNLOCK(0x80), { 0x8AAA, 0xAA }, { 0x8555, 0x55 },
        { 0x8000, 0x30 } }, NOTHING };
   static const case_t id = { "342: the flash says what it is", 342, 0, 16, 0,
      { { 0x5007, 0x0C }, { 0x8AAA, 0x98 } }, NOTHING };
#undef LAST_32K
#undef UNLOCK
#undef NOTHING
   enum { size = 0x808000 };
   unsigned char *save;
   void *state;
   size_t state_size;
   unsigned i;
   int ok;

   battery  = 9;                                /* 32 KiB, as on the board */
   own_code = flash_code;
   ok       = play(&program) && c.get_memory_size(RETRO_MEMORY_SAVE_RAM) == size;
   save     = ok ? (unsigned char *)c.get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
   ok       = save && save[size - 0x8000 + 0x123] == 0x52 && ram(NAMETABLE + 8) == 0x52;
   c.unload_game();
   check(ok, program.name);

   ok   = write_rom(&rom) && load_game(ROM_NAME) && c.get_memory_size(RETRO_MEMORY_SAVE_RAM) == size;
   save = ok ? (unsigned char *)c.get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
   if (save)
   {
      memset(save, 0x77, size);
      for (i = 0; i < 10; i++)
         c.run();
      ok = save[0x8000] == 0x77 && save[0x8000 + 0x1FF0] == 0x77;
   }
   c.unload_game();
   check(ok && save, rom.name);

   ok         = play(&id) && ram(NAMETABLE + 9) == 'R';
   check(ok, id.name);
   state_size = c.serialize_size();
   state      = malloc(state_size);
   ok         = state && c.serialize(state, state_size);
   c.unload_game();
   ok         = ok && play(&program) && ram(NAMETABLE + 9) != 'R' && c.unserialize(state, state_size);
   for (i = 0; i < 3; i++)
      c.run();
   ok         = ok && ram(NAMETABLE + 9) == 'R';
   free(state);
   c.unload_game();
   check(ok, "342: a state has all of it");
   own_code = NULL;
   battery  = 0;
}

/* Does nothing for exactly n cycles, of which there have to be 50 or more */
static void wait_cycles(unsigned n)
{
   unsigned turns, last;
   while ((CODE + pc) % 0x100 > 0xE0)
   {
      code[pc++] = 0xEA;                        /* branches are not to cross a page */
      n -= 2;
   }
   turns = (n - 30) / 1281;
   n    -= turns * 1281;
   if (turns)
   {
      op(0xA0, turns);                          /* ldy; ldx #255; dex; bne; dey; bne */
      op(0xA2, 0xFF);
      op(0xCA, 0xD0);
      op(0xFD, 0x88);
      op(0xD0, 0xF8);
      n -= 1;
   }
   if (n & 1)
   {
      op(0xA5, 0x00);
      n -= 3;
   }
   last = n > 1286 ? 255 : (n - 11) / 5;
   last -= !(last & 1);                         /* an even number of cycles */
   op(0xA2, last);
   op(0xCA, 0xD0);
   code[pc++] = 0xFD;
   for (n -= last * 5 + 1; n; n -= 2)
      code[pc++] = 0xEA;
}

/* Reads the flag of the frame counter twice, a cycle later each time. The sprite DMA
 * before makes the counter start on the same half of the divider by two. */
static void frame_flag_code(void)
{
   unsigned i;
   for (i = 0; i < 8; i++)
   {
      store(0x4014, 0x02);
      store(0x4017, 0x40);
      store(0x4017, 0x00);
      wait_cycles(29823 + i);
      op_abs(0xAD, 0x4015);
      op_abs(0xAE, 0x4015);
      op(0x85, 0x50 + i);
      op(0x86, 0x58 + i);
   }
   op_abs(0x4C, CODE + pc);
}

/* Waits until a read sees the flag of the blanking just as it is set, then reads it
 * twice near its start, a pixel later each frame */
static void blank_start_code(void)
{
   unsigned loop, i;
   store(0x2000, 0x00);
   store(0x2001, 0x00);
   loop = pc;
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   wait_cycles(29771);
   op_abs(0x2C, 0x2002);
   op(0x30, 0x02);
   op(0xEA, 0xEA);
   while ((CODE + pc) % 0x100 > 0xD0)
      code[pc++] = 0xEA;
   for (i = 0; i < 12; i++)
      code[pc++] = 0xEA;
   loop = pc;
   for (i = 0; i < 8; i++)
      code[pc++] = 0xEA;
   op_abs(0x2C, 0x2002);
   op_abs(0x2C, 0x2002);
   op(0x10, 0x00);
   code[pc - 1] = (unsigned char)(loop - pc);
   wait_cycles(29781 - 8);
   for (i = 0; i < 9; i++)
   {
      op_abs(0xAD, 0x2002);
      op_abs(0xAE, 0x2002);
      op(0x85, 0x50 + i);
      op(0x86, 0x60 + i);
      if (i < 8)
         wait_cycles(29781 - 14);
   }
   op_abs(0x4C, CODE + pc);
}

/* Reads sprite memory after writes from an address other than 0; an MMC3 counts when
 * $2006 lets A12 go up; and some opcodes nobody was to use */
static void cpu_ppu_code(void)
{
   unsigned i;
   store(0x2001, 0x00);
   store(0x2003, 0x86);
   for (i = 0; i < 4; i++)
      store(0x2004, 0xF1 + i);
   for (i = 0; i < 4; i++)
   {
      store(0x2003, 0x86 + i);
      op_abs(0xAD, 0x2004);
      op(0x85, 0x50 + i);
   }
   op(0xA9, 0x12);
   op(0xAB, 0x5A);                              /* a and x are the operand */
   op(0x86, 0x54);
   op(0xA0, 0xFF);                              /* ldy; ldx; shy $0580,x */
   op(0xA2, 0x90);
   op_abs(0x9C, 0x0580);                        /* to $0610, as 6 is what it stores */
   op_abs(0xAD, 0x0610);
   op(0x85, 0x55);
   store(0xC000, 0x03);
   store(0xC001, 0x00);
   store(0xE000, 0x00);
   store(0xE001, 0x00);
   op(0x58, 0xEA);
   for (i = 0; i < 4; i++)
   {
      op(0xA5, IRQ_SEEN);
      op(0x85, 0x56 + i);
      ppu_addr(0x0000);
      ppu_addr(0x1000);
   }
   op_abs(0x4C, CODE + pc);
}

/* 53 times the DMA of the sprites while the DMC reads a byte every 432 cycles, then what
 * is left until the frame counter sets its flag, in laps of nine cycles */
static void both_dma_code(void)
{
   unsigned i;
   store(0x4014, 0x02);
   store(0x4017, 0x40);
   store(0x4017, 0x00);
   store(0x4010, 0x4F);
   store(0x4012, 0x00);
   store(0x4013, 0x00);
   store(0x4015, 0x10);
   for (i = 0; i < 53; i++)
      store(0x4014, 0x02);
   while ((CODE + pc) % 0x100 > 0xE0)
      code[pc++] = 0xEA;
   op(0xA2, 0x00);                              /* ldx; inx; bit $4015; bvc */
   code[pc++] = 0xE8;
   op_abs(0x2C, 0x4015);
   op(0x50, 0xFA);
   op(0x86, 0x50);
   store(0x4015, 0x00);
   op_abs(0x4C, CODE + pc);
}

/* What the PPU's bus keeps: with a color, and after about 20 and 45 frames */
static void ppu_bus_code(void)
{
   ppu_addr(0x3F00);
   store(0x2007, 0x15);
   ppu_addr(0x3F00);
   store(0x2002, 0xFF);
   op_abs(0xAD, 0x2007);
   op(0x85, 0x50);
   store(0x2002, 0xFF);
   wait_cycles(300000);
   wait_cycles(290000);
   op_abs(0xAD, 0x2000);
   op(0x85, 0x51);
   wait_cycles(300000);
   wait_cycles(300000);
   wait_cycles(150000);
   op_abs(0xAD, 0x2000);
   op(0x85, 0x52);
   op(0xA9, 0x01);
   op(0x85, 0x53);
   op_abs(0x4C, CODE + pc);
}

/* Handlers for both kinds, which put how they came to run in $41 and count BRKs in $42 */
static void own_handlers(void)
{
   static const unsigned char nmi[] = {
      0x85, 0x40, 0x68, 0x48, 0x85, 0x41,       /* sta; pla; pha; sta: the flags */
      0xA5, 0x40, 0x40 };
   static const unsigned char irq[] = { 0x38, 0xE6, 0x42, 0x40 };   /* sec; inc; rti */
   op_abs(0x4C, CODE + pc + 3 + sizeof(nmi) + sizeof(irq));
   nmi_vector = CODE + pc;
   memcpy(code + pc, nmi, sizeof(nmi));
   pc        += sizeof(nmi);
   irq_vector = CODE + pc;
   memcpy(code + pc, irq, sizeof(irq));
   pc        += sizeof(irq);
}

/* BRK 40 times, each a cycle later against the blanking, from before its NMI to after */
static void nmi_and_brk_code(void)
{
   unsigned loop, i;
   own_handlers();
   op(0x58, 0xEA);
   op(0xA9, 0x00);
   op(0x85, 0x43);
   op(0x85, 0x41);
   store(0x2000, 0x80);
   op(0xA5, 0x41);                              /* until there is one */
   op(0xF0, 0xFC);
   wait_cycles(29781 - 70);
   loop = CODE + pc;
   op(0xA9, 0x00);
   op(0x85, 0x41);
   op(0x85, 0x42);
   op(0x18, 0x00);                              /* clc; brk, which skips a byte */
   for (i = 0; i < 20; i++)
      code[pc++] = 0xEA;
   op(0xA5, 0x42);                              /* as long, whether BRK got its handler */
   op(0xD0, 0x0B);
   for (i = 0; i < 9; i++)
      code[pc++] = 0xEA;
   op(0xA5, 0x42);
   op(0xA6, 0x43);
   op(0xA5, 0x41);
   op(0x95, 0x50);
   op(0xE6, 0x43);
   /* three frames and a cycle in all, with the two NMIs that nothing meets */
   wait_cycles(89342 + 1 - 186);
   op(0xA5, 0x43);
   op(0xC9, 40);
   op(0xF0, 0x03);
   op_abs(0x4C, loop);
   store(0x2000, 0x00);
   op_abs(0x4C, CODE + pc);
}

/* The interrupt of the frame counter during a branch to another page, a cycle earlier
 * each time: the lower byte of where it came goes to $50 and on */
static void branch_irq_code(void)
{
   static const unsigned char irq[] = {
      0x85, 0x40, 0x68, 0x85, 0x44, 0x68,       /* sta; pla; sta; pla */
      0xA6, 0x43, 0x95, 0x50, 0xE6, 0x43,       /* ldx; sta $50,x; inc */
      0x48, 0xA5, 0x44, 0x48,                   /* pha; lda; pha */
      0xAD, 0x15, 0x40, 0xA5, 0x40, 0x40 };
   unsigned branch, i;
   op_abs(0x4C, CODE + pc + 3 + sizeof(irq));
   nmi_vector = irq_vector = CODE + pc;
   memcpy(code + pc, irq, sizeof(irq));
   pc        += sizeof(irq);
   branch     = (CODE + pc) | 0xFF;
   if (branch - (CODE + pc) < 16)
      branch += 0x100;
   branch    -= 5;
   op_abs(0x4C, branch + 16);
   pc         = branch - CODE;
   op(0x18, 0x90);                              /* clc; bcc */
   op(0x03, 0xEA);
   op(0xEA, 0xEA);
   for (i = 0; i < 9; i++)
      code[pc++] = 0xEA;
   code[pc++] = 0x60;
   op(0xA9, 0x00);
   op(0x85, 0x43);
   op(0x58, 0xEA);
   for (i = 0; i < 8; i++)
   {
      store(0x4014, 0x02);
      store(0x4017, 0x40);
      store(0x4017, 0x00);
      wait_cycles(29818 + i);
      op_abs(0x20, branch);
   }
   op_abs(0x4C, CODE + pc);
}

/* Turning the interrupts of samples off takes one that waits as well */
static void sample_irq_code(void)
{
   store(0x4010, 0x8F);
   store(0x4013, 0x00);
   store(0x4015, 0x10);
   wait_cycles(2000);
   op_abs(0xAD, 0x4015);
   op(0x85, 0x50);
   store(0x4010, 0x0F);
   op(0x58, 0xEA);
   op_abs(0x4C, CODE + pc);
}

/* The counter of the MMC3 goes to 0 when it's set to, when it was already, and when
 * it's set to again: what interrupted goes to $50-$52 */
static void mmc3_revision_code(void)
{
   unsigned i;
   store(0x4017, 0x40);
   op(0x58, 0xEA);
   store(0xC000, 0x00);
   for (i = 0; i < 3; i++)
   {
      op(0xA9, 0x00);
      op(0x85, IRQ_SEEN);
      if (i != 1)
         store(0xC001, 0x00);
      store(0xE001, 0x00);
      ppu_addr(0x0000);
      ppu_addr(0x1000);
      wait_cycles(30);
      op(0xA5, IRQ_SEEN);
      op(0x85, 0x50 + i);
   }
   op_abs(0x4C, CODE + pc);
}

/* Where the MMC3 interrupts for the second line, by fetches of sprites and then of
 * tiles: the lower byte of where that came goes to $50 and $51 */
static void mmc3_line_code(void)
{
   static const unsigned char irq[] = {
      0x85, 0x40, 0x68, 0x85, 0x44, 0x68,       /* sta; pla; sta; pla */
      0xA6, 0x43, 0x95, 0x50, 0xE6, 0x43,       /* ldx; sta $50,x; inc */
      0x48, 0xA5, 0x44, 0x48,                   /* pha; lda; pha */
      0x8D, 0x00, 0xE0, 0xA5, 0x40, 0x40 };
   unsigned slide, i;
   op_abs(0x4C, CODE + pc + 3 + sizeof(irq));
   nmi_vector = irq_vector = CODE + pc;
   memcpy(code + pc, irq, sizeof(irq));
   pc        += sizeof(irq);
   slide      = (CODE + pc + 0xFF) & ~0xFFu;
   op_abs(0x4C, slide + 100);
   pc         = slide - CODE;
   for (i = 0; i < 99; i++)
      code[pc++] = 0xEA;
   code[pc++] = 0x60;
   store(0x4017, 0x40);
   op(0xA9, 0x00);
   op(0x85, 0x43);
   op(0x58, 0xEA);
   store(0xC000, 0x01);
   for (i = 0; i < 2; i++)
   {
      store(0x2001, 0x00);
      op_abs(0x2C, 0x2002);
      op_abs(0x2C, 0x2002);
      op(0x10, 0xFB);
      store(0x2000, i ? 0x10 : 0x08);
      store(0x2001, 0x18);
      store(0xC001, 0x00);
      store(0xE000, 0x00);
      store(0xE001, 0x00);
      wait_cycles(2300);
      op_abs(0x20, slide);
   }
   op_abs(0x4C, CODE + pc);
}

/* An RTS in $2001, which reads $2002 as well: so what is written to $2006 after it is
 * the first half of an address again */
static void ppu_opcode_code(void)
{
   ppu_addr(0x2400);
   store(0x2007, 0x55);
   ppu_addr(0x2411);
   store(0x2007, 0xAA);
   ppu_addr(0x2400);
   store(0x2006, 0x24);
   store(0x2003, 0x60);
   op_abs(0x20, 0x2001);
   store(0x2006, 0x11);
   op_abs(0xAD, 0x2007);
   op_abs(0xAD, 0x2007);
   op(0x85, 0x50);
   store(0x2007, 0x5A);                         /* and what is written there is on the bus */
   op_abs(0xAD, 0x2000);
   op(0x85, 0x51);
   op_abs(0x4C, CODE + pc);
}

/* Sprite 0 has a pixel at its top left, over an empty tile with opaque ones below: $50
 * counts hits and $51 frames */
static void no_hit_code(void)
{
   static const unsigned char tiles[] = { 0x80, 0xFF };
   unsigned loop, i, n;
   store(0x2000, 0x00);
   store(0x2001, 0x00);
   ppu_addr(0x0000);
   for (i = 0; i < 3; i++)                      /* empty, one pixel, opaque */
      for (n = 0; n < 2; n++)
      {
         store(0x2007, i ? tiles[i - 1] : 0x00);
         op(0xA2, 0x07);
         op(0xA9, i == 2 ? 0xFF : 0x00);
         op_abs(0x8D, 0x2007);
         code[pc++] = 0xCA;
         op(0xD0, 0xFA);
      }
   ppu_addr(0x2000);
   for (i = 0; i < 4; i++)
   {
      op(0xA9, i < 2 ? 0x00 : 0x02);
      op(0xA2, i == 2 ? 0x20 : 0x00);
      if (i < 2)
         op(0xA2, i ? 0x20 : 0x00);
      op_abs(0x8D, 0x2007);
      op_abs(0x8D, 0x2007);
      code[pc++] = 0xCA;
      op(0xD0, 0xF7);
   }
   store(0x0200, 0x7F);
   store(0x0201, 0x01);
   store(0x0202, 0x00);
   store(0x0203, 0x80);
   store(0x0050, 0x00);
   store(0x0051, 0x00);
   loop = CODE + pc;
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x2003, 0x00);
   store(0x4014, 0x02);
   store(0x2005, 0x00);
   store(0x2005, 0x00);
   store(0x2001, 0x1E);
   wait_cycles(2500);
   op(0xE6, 0x51);
   op_abs(0x2C, 0x2002);
   op(0x70, 0x05);
   op(0x10, 0xF9);
   op_abs(0x4C, loop);
   op(0xE6, 0x50);
   op_abs(0x4C, loop);
}

/* Two colors, $2001 and an address, with nothing on the screen */
static unsigned blank_colors[4];

static void blank_color_code(void)
{
   store(0x2000, 0x00);
   store(0x2001, 0x00);
   ppu_addr(0x3F00);
   store(0x2007, blank_colors[0]);
   store(0x2007, blank_colors[1]);
   store(0x2001, blank_colors[2]);
   ppu_addr(blank_colors[3]);
   op_abs(0x4C, CODE + pc);
}

/* The lines are counted if there are only sprites as well */
static void sprites_only_code(void)
{
   store(0x4017, 0x40);
   store(0xC000, 0x01);
   store(0xC001, 0x00);
   store(0xE001, 0x00);
   op(0x58, 0xEA);
   store(0x2000, 0x08);
   store(0x2001, 0x10);
   op_abs(0x4C, CODE + pc);
}

/* Where in the second line the MMC5 interrupts: the lower byte of where that came
 * goes to $50 */
static void mmc5_line_code(void)
{
   static const unsigned char irq[] = {
      0x85, 0x40, 0x68, 0x85, 0x44, 0x68,       /* sta; pla; sta; pla */
      0xA6, 0x43, 0x95, 0x50, 0xE6, 0x43,       /* ldx; sta $50,x; inc */
      0x48, 0xA5, 0x44, 0x48,                   /* pha; lda; pha */
      0xAD, 0x04, 0x52, 0xA5, 0x40, 0x40 };
   unsigned slide, i;
   op_abs(0x4C, CODE + pc + 3 + sizeof(irq));
   nmi_vector = irq_vector = CODE + pc;
   memcpy(code + pc, irq, sizeof(irq));
   pc        += sizeof(irq);
   slide      = (CODE + pc + 0xFF) & ~0xFFu;
   op_abs(0x4C, slide + 100);
   pc         = slide - CODE;
   for (i = 0; i < 99; i++)
      code[pc++] = 0xEA;
   code[pc++] = 0x60;
   store(0x4017, 0x40);
   op(0xA9, 0x00);
   op(0x85, 0x43);
   op(0x58, 0xEA);
   store(0x2001, 0x00);
   store(0x5203, 0x01);
   store(0x5204, 0x80);
   op_abs(0x2C, 0x2002);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x2001, 0x18);
   wait_cycles(2370);
   op_abs(0x20, slide);
   op_abs(0x4C, CODE + pc);
}

/* $2004 is read 16 times during a line, all sprites being at $AA: they go to $50 on */
static void sprites_bus_code(void)
{
   unsigned i;
   op(0xA2, 0x00);
   op(0xA9, 0xAA);
   op_abs(0x9D, 0x0200);
   op(0xE8, 0xD0);
   code[pc++] = 0xFA;
   store(0x2000, 0x00);
   store(0x2001, 0x00);
   op_abs(0x2C, 0x2002);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x2003, 0x00);
   store(0x4014, 0x02);
   store(0x2001, 0x1E);
   wait_cycles(3000);
   for (i = 0; i < 16; i++)
   {
      op_abs(0xAD, 0x2004);
      op(0x85, 0x50 + i);
   }
   store(0x2001, 0x00);
   op_abs(0x4C, CODE + pc);
}

static unsigned sprite_left, sprite_line;

/* $2002 is read 16 times during line 80, for which there are eight sprites, one that
 * isn't, and one with a second byte like an Y there: they go to $50 on. The first of
 * them is at the left edge, where only the background is shown.
 * $60 and $61 are from below in this frame and in the next one. */
static void sprite_flags_code(void)
{
   unsigned i;
   op(0xA2, 0x00);
   op(0xA9, 0xFF);
   op_abs(0x9D, 0x0200);
   op(0xE8, 0xD0);
   code[pc++] = 0xFA;
   for (i = 0; i < 8; i++)
      store(0x0200 + i * 4, 80);
   store(0x0200, sprite_line);
   store(0x0201, 0x00);
   store(0x0202, 0x00);
   store(0x0203, sprite_left);
   store(0x0225, 80);
   store(0x2000, 0x00);
   store(0x2001, 0x00);
   ppu_addr(0x0000);
   op(0xA9, 0xFF);                              /* tile 0 is opaque, and it's everywhere */
   op(0xA2, 0x10);
   op_abs(0x8D, 0x2007);
   code[pc++] = 0xCA;
   op(0xD0, 0xFA);
   ppu_addr(0x2000);
   op(0xA9, 0x00);
   op(0xA0, 0x04);
   op_abs(0x8D, 0x2007);                        /* sta; inx; bne; dey; bne */
   op(0xE8, 0xD0);
   op(0xFA, 0x88);
   op(0xD0, 0xF7);
   ppu_addr(0x0000);
   op_abs(0x2C, 0x2002);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x2003, 0x00);
   store(0x4014, 0x02);
   store(0x2001, 0x1A);
   wait_cycles(1841 + 80 * 341 / 3);
   for (i = 0; i < 16; i++)
   {
      op_abs(0xAD, 0x2002);
      op(0x85, 0x50 + i);
   }
   wait_cycles(1000);
   op_abs(0xAD, 0x2002);
   op(0x85, 0x60);
   wait_cycles(29781);
   op_abs(0xAD, 0x2002);
   op(0x85, 0x61);
   op_abs(0x4C, CODE + pc);
}

/* The length counter is loaded with 2 where it counts from 6, a cycle later each time;
 * how many are left then goes to $50 on. The sprite DMA makes it an even cycle. */
static void length_load_code(void)
{
   unsigned i, loop;
   store(0x4000, 0x10);
   store(0x4015, 0x01);
   for (i = 0; i < 8; i++)
   {
      store(0x4014, 0x02);
      store(0x4003, 0x38);
      store(0x4017, 0x40);
      wait_cycles((console_region == 1 ? 16619 : 14905) + i);
      store(0x4003, 0x18);
      op(0xA2, 0x00);
      loop = CODE + pc;
      code[pc++] = 0xE8;                        /* inx; count; is it 0? */
      store(0x4017, 0xC0);
      op(0xA5, 0x00);
      op(0xA5, 0x00);
      op_abs(0xAD, 0x4015);
      op(0x29, 0x01);
      op(0xF0, 0x03);
      op_abs(0x4C, loop);
      op(0x86, 0x50 + i);
   }
   op(0xA9, 0x01);
   op(0x85, 0x58);
   op_abs(0x4C, CODE + pc);
}

/* A frame with only the background leaves $2003 at 0 as well */
static void oam_address_code(void)
{
   op(0xA2, 0x00);
   op(0x8A, 0x9D);                              /* txa; sta $0200,x; inx; bne */
   code[pc++] = 0x00;
   code[pc++] = 0x02;
   op(0xE8, 0xD0);
   code[pc++] = 0xF9;
   store(0x2001, 0x00);
   store(0x2003, 0x00);
   store(0x4014, 0x02);
   op_abs(0x2C, 0x2002);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x2003, 0x04);
   store(0x2001, 0x08);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   op_abs(0xAD, 0x2004);
   op(0x85, 0x50);
   op(0xA9, 0x01);
   op(0x85, 0x51);
   op_abs(0x4C, CODE + pc);
}

static void test_timing(void)
{
#define REVISION(name, sub) \
   { name, 4, sub, 2, 1, { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
#define TIMING(name, mapper) \
   { name, mapper, -1, 2, 1, { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
   static const case_t flag = TIMING("0: the frame counter sets its flag for three cycles", 0);
   static const case_t blank = TIMING("0: a read that keeps the flag of the blanking off", 0);
   static const case_t cpu  = TIMING("4: what the CPU does to sprites and to A12", 4);
   static const case_t both = TIMING("0: samples are read during sprite DMA", 0);
   static const case_t bus  = TIMING("0: the bus of the PPU fades", 0);
   static const case_t brk  = TIMING("0: an NMI during BRK", 0);
   static const case_t page = TIMING("0: an IRQ during a branch to another page", 0);
   static const case_t revision[] = {
      REVISION("4: every reload with 0 interrupts", -1),
      REVISION("4: ... of Sharp's", 0),
      REVISION("4: only one asked for does on the MMC6", 1),
      REVISION("4: ... and on NEC's", 4)
   };
   static const case_t rows = TIMING("4: where in a line it interrupts", 4);
   static const case_t taken = TIMING("0: the IRQ of a sample is taken back", 0);
   static const case_t ppu  = TIMING("0: an opcode from the registers of the PPU", 0);
   static const case_t blank_color = { "0: a color that an address selects, and gray ones", 0, -1, 2, 1,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t only  = { "4: lines are counted with only sprites", 4, -1, 2, 1,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const unsigned colors[5][4] = {
      { 0x0F, 0x11, 0x00, 0x0000 }, { 0x0F, 0x11, 0x00, 0x3F01 }, { 0x11, 0x0F, 0x00, 0x0000 },
      { 0x11, 0x0F, 0x01, 0x0000 }, { 0x10, 0x0F, 0x00, 0x0000 }
   };
   unsigned long got[5];
   static const case_t line5 = { "5: where in a line it interrupts", 5, -1, 2, 1,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t look  = { "0: $2004 while a line is drawn", 0, -1, 2, 1,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   unsigned cleared = 0, looked = 0;
   static const case_t ninth = { "0: where in a line there are too many sprites", 0, -1, 2, 0,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t left  = { "0: sprite 0 doesn't hit where it's clipped", 0, -1, 2, 0,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t below = { "0: sprite 0 below the picture hits nothing", 0, -1, 2, 0,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t load  = { "0: a length isn't loaded where it counts", 0, -1, 2, 1,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   static const case_t reset = { "0: $2003 after a frame with only the background", 0, -1, 2, 1,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   unsigned hits[2], over = 0;
   static const case_t miss  = { "0: sprite 0 misses what is below it", 0, -1, 2, 0,
      { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
#undef TIMING
   unsigned i, first = 0, second = 0, hit = 0, early = 0, later = 0;
   int ok;

   own_code = frame_flag_code;
   ok       = play(&flag);
   for (i = 0; i < 20; i++)
      c.run();
   for (i = 0; i < 8; i++)
   {
      first  = first  << 1 | (ram(0x50 + i) >> 6 & 1);
      second = second << 1 | (ram(0x58 + i) >> 6 & 1);
   }
   c.unload_game();
   check(ok && first == 0x0F && second == 0xFC, flag.name);

   own_code = blank_start_code;
   ok       = play(&blank);
   for (i = 0; i < 1200; i++)
      c.run();
   for (first = second = i = 0; i < 9; i++)
   {
      first  = first  << 1 | ram(0x50 + i) >> 7;
      second = second << 1 | ram(0x60 + i) >> 7;
   }
   c.unload_game();
   /* one frame has it in neither read */
   check(ok && first == 0x00F && second == 0x1E0, blank.name);

   own_code = cpu_ppu_code;
   ok       = play(&cpu);
   for (i = 0; i < 4; i++)
      ok = ok && ram(0x50 + i) == ((0x86 + i) % 4 == 2 ? (0xF1 + i) & 0xE3 : 0xF1 + i);
   ok = ok && ram(0x54) == 0x5A && ram(0x55) == 0x06 && !ram(0x58) && ram(IRQ_SEEN);
   c.unload_game();
   check(ok, cpu.name);

   own_code = both_dma_code;
   ok       = play(&both);
   ok       = ok && ram(0x50) == 234;       /* 220 if each took four */
   c.unload_game();
   check(ok, both.name);

   own_code = ppu_bus_code;
   ok       = play(&bus);
   for (i = 0; i < 50; i++)
      c.run();
   ok       = ok && ram(0x50) == 0xD5 && ram(0x51) == 0xFF && !ram(0x52) && ram(0x53) == 1;
   c.unload_game();
   check(ok, bus.name);

   own_code = nmi_and_brk_code;
   ok       = play(&brk);
   for (i = 0; i < 130; i++)
      c.run();
   for (i = 0; i < 40; i++)
   {
      unsigned const flags = ram(0x50 + i);
      hit    += (flags & 0x10) != 0;            /* those that BRK put on the stack */
      early  += (flags & 0x15) == 0x04;         /* before the first opcode of its handler */
      later  += (flags & 0x15) == 0x05;
   }
   ok         = ok && ram(0x43) == 40 && hit == 5 && !early && later == 9;
   nmi_vector = irq_vector = 0;
   c.unload_game();
   check(ok, brk.name);

   own_code = branch_irq_code;
   ok       = play(&page);
   for (i = 0; i < 12; i++)
      c.run();
   for (i = 0; i < 8; i++)                      /* it lasts four cycles */
      ok = ok && (ram(0x50 + i) & 0xFF) == (i < 2 ? 0x01u : i < 6 ? 0x00u : 0xFBu);
   nmi_vector = irq_vector = 0;
   c.unload_game();
   check(ok, page.name);

   own_code = sample_irq_code;
   ok       = play(&taken) && (ram(0x50) & 0x80) && !ram(IRQ_SEEN);
   c.unload_game();
   check(ok, taken.name);

   own_code = ppu_opcode_code;
   ok       = play(&ppu) && ram(0x50) == 0x55 && ram(0x51) == 0x5A;
   c.unload_game();
   check(ok, ppu.name);

   own_code = no_hit_code;
   ok       = play(&miss) && ram(0x51) > 1 && !ram(0x50);
   c.unload_game();
   check(ok, miss.name);

   own_code = blank_color_code;
   ok       = 1;
   for (i = 0; i < 5; i++)
   {
      memcpy(blank_colors, colors[i], sizeof(blank_colors));
      ok     = play(&blank_color) && ok;
      got[i] = pixels[0];
      c.unload_game();
   }
   ok = ok && got[0] != got[1] && got[1] == got[2] && got[2] != got[3] && got[3] == got[4];
   check(ok, blank_color.name);

   own_code = sprites_only_code;
   ok       = play(&only) && ram(IRQ_SEEN);
   c.unload_game();
   check(ok, only.name);

   own_code = mmc5_line_code;
   ok       = play(&line5);
   ok       = ok && ram(0x50) >= 57 && ram(0x50) <= 59;
   nmi_vector = irq_vector = 0;
   c.unload_game();
   check(ok, line5.name);

   own_code = sprites_bus_code;
   ok       = play(&look);
   for (i = 0; i < 16; i++)
   {
      cleared += ram(0x50 + i) == 0xFF;
      looked  += ram(0x50 + i) == 0xAA;
   }
   ok = ok && cleared + looked == 16 && cleared > 3 && looked > 6;
   c.unload_game();
   check(ok, look.name);

   own_code    = sprite_flags_code;
   sprite_line = 80;
   for (sprite_left = 0; sprite_left < 2; sprite_left++)
   {
      ok = play(&ninth);
      for (over = i = 0; i < 16; i++)
         over += !(ram(0x50 + i) & 0x20);
      hits[sprite_left] = ram(0x60) & 0x40;
      c.unload_game();
   }
   check(ok && over > 4 && over < 9, ninth.name);
   check(ok && !hits[0] && hits[1], left.name);
   sprite_line = 239;
   sprite_left = 80;
   ok          = play(&below) && !(ram(0x60) & 0x40) && !(ram(0x61) & 0x40);
   c.unload_game();
   check(ok, below.name);

   own_code = oam_address_code;
   ok       = play(&reset) && ram(0x51) == 1 && !ram(0x50);
   c.unload_game();
   check(ok, reset.name);

   own_code = length_load_code;
   ok       = play(&load);
   for (i = 0; i < 12; i++)
      c.run();
   for (first = i = 0; i < 8; i++)
      first = first * 10 + ram(0x50 + i);
   c.unload_game();
   check(ok && first == 11115222, load.name);

   own_code = mmc3_revision_code;
   for (i = 0; i < 4; i++)
   {
      ok = play(&revision[i]) && ram(0x50) && !ram(0x51) == (i > 1) && ram(0x52);
      c.unload_game();
      check(ok, revision[i].name);
   }

   own_code = mmc3_line_code;
   /* that of the tiles is 277 dots before the other: they come on two lines more */
   ok       = play(&rows) && ram(0x50) == 67 && ram(0x51) == 22;
   nmi_vector = irq_vector = 0;
   c.unload_game();
   check(ok, rows.name);
   own_code = NULL;
}

/* Counts turns of 15 cycles while a flag of $2002 is as the branch says: $60 has them */
static void count_turns(unsigned branch)
{
   op(0xE6, 0x60);
   op(0xD0, 0x02);
   op(0xE6, 0x61);
   op_abs(0x2C, 0x2002);
   op(branch, 0xF5);
}

static void start_turns(void)
{
   store(0x0060, 0x00);
   store(0x0061, 0x00);
}

static void keep_turns(unsigned to)
{
   op(0xA5, 0x60);
   op(0x85, to);
   op(0xA5, 0x61);
   op(0x85, to + 1);
}

/* How long a frame takes goes to $50; to $52 when in it sprite 0 is hit in line 101,
 * and to $54 when an MMC3 interrupts at the end of line 100 */
static void region_code(void)
{
   static const unsigned char irq[] = { 0x48, 0xA9, 0x01, 0x85, 0x62, 0x8D, 0x00, 0xE0, 0x68, 0x40 };
   op_abs(0x4C, CODE + pc + 3 + sizeof(irq));
   nmi_vector = irq_vector = CODE + pc;
   memcpy(code + pc, irq, sizeof(irq));
   pc += sizeof(irq);
   store(0x4017, 0x40);
   op(0xA2, 0x00);
   op(0xA9, 0xFF);
   op_abs(0x9D, 0x0200);
   op(0xE8, 0xD0);
   code[pc++] = 0xFA;
   store(0x0200, 100);
   store(0x0201, 0x00);
   store(0x0202, 0x00);
   store(0x0203, 0x40);
   store(0x0062, 0x00);
   store(0x2000, 0x00);
   store(0x2001, 0x00);
   store(0x8000, 0x02);                         /* sprites have a pattern table of their own */
   store(0x8001, 0x00);
   ppu_addr(0x0000);
   op(0xA9, 0xFF);                              /* tile 0 is opaque, and it's everywhere */
   op(0xA2, 0x10);
   op_abs(0x8D, 0x2007);
   code[pc++] = 0xCA;
   op(0xD0, 0xFA);
   ppu_addr(0x2000);
   op(0xA9, 0x00);
   op(0xA0, 0x04);
   op_abs(0x8D, 0x2007);                        /* sta; inx; bne; dey; bne */
   op(0xE8, 0xD0);
   op(0xFA, 0x88);
   op(0xD0, 0xF7);
   ppu_addr(0x0000);
   op_abs(0x2C, 0x2002);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0x2003, 0x00);
   store(0x4014, 0x02);
   store(0x2000, 0x08);
   store(0x2001, 0x1E);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   start_turns();
   count_turns(0x10);
   keep_turns(0x50);
   start_turns();
   count_turns(0x70);
   count_turns(0x50);
   keep_turns(0x52);
   op_abs(0x2C, 0x2002);
   op(0x10, 0xFB);
   store(0xC000, 100);
   store(0xC001, 0x00);
   store(0xE000, 0x00);
   store(0xE001, 0x00);
   op(0x58, 0xEA);
   start_turns();
   op(0xE6, 0x60);                              /* inc; bne; inc; lda; nop; beq */
   op(0xD0, 0x02);
   op(0xE6, 0x61);
   op(0xA5, 0x62);
   op(0xF0, 0xF6);
   keep_turns(0x54);
   op(0xA9, 0x01);
   op(0x85, 0x63);
   op_abs(0x4C, CODE + pc);
}

static void test_regions(void)
{
   static const char *const names[4] = {
      "4: an NTSC console", "4: a PAL console", "4: one for both", "4: a Dendy"
   };
   /* turns of 15 cycles, and for the last one of 14 */
   static const unsigned lines[4]    = { 262, 312, 262, 312 };
   static const unsigned before[4]   = { 21, 71, 21, 21 };      /* the picture */
   static const case_t base = { NULL, 4, 0, 2, 0, { { 0x0040, 0 } }, { X, X, X, X },
      { X, X, X, X, X, X, X, X }, 0 };
   static const case_t length = { "0: where a PAL console counts lengths", 0, 0, 2, 1, { { 0x0040, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   unsigned region, i;
   int ok;
   for (region = 0; region < 4; region++)
   {
      struct retro_system_av_info info;
      case_t t        = base;
      double const of = region == 1 ? 341 / 3.2 : 341 / 3.0; /* cycles in a line */
      double got[3];
      t.name         = names[region];
      console_region = (unsigned char)region;
      own_code       = region_code;
      ok             = play(&t);
      for (i = 0; i < 6; i++)
         c.run();
      ok = ok && ram(0x63) == 1;
      for (i = 0; i < 3; i++)
         got[i] = (ram(0x50 + i * 2) + ram(0x51 + i * 2) * 256.0) * (i == 2 ? 14 : 15) / of;
      c.get_system_av_info(&info);
      ok = ok && got[0] > lines[region] - 0.8 && got[0] < lines[region] + 0.5;
      ok = ok && got[1] > before[region] + 100.7 && got[1] < before[region] + 101.7;
      ok = ok && got[2] > before[region] + 99.0 && got[2] < before[region] + 101.2;
      ok = ok && (info.timing.fps < 55) == (lines[region] == 312);
      c.unload_game();
      check(ok, names[region]);
   }
   nmi_vector = irq_vector = 0;

   console_region = 1;
   own_code       = length_load_code;
   ok             = play(&length);
   for (i = 0; i < 12; i++)
      c.run();
   for (region = i = 0; i < 8; i++)
      region = region * 10 + ram(0x50 + i);
   c.unload_game();
   check(ok && region == 11115222, length.name);
   console_region = 0;
   own_code       = NULL;
}

static int level_kind;

static void vrc7(unsigned reg, unsigned data)
{
   store(0x9010, reg);
   wait_cycles(40);
   store(0x9030, data);
   wait_cycles(60);
}

static void levels_code(void)
{
   unsigned loop, i;
   store(0x4017, 0x40);
   store(0x4001, 0x08);
   store(0x4005, 0x08);
   store(0x4000, level_kind == 2 ? 0xB1 : 0xBF);
   store(0x4004, 0xBF);
   store(0x4002, 0x6F);
   store(0x4006, 0x6F);
   store(0x4015, level_kind > 3 ? 0x00 : level_kind == 1 ? 0x03 : level_kind == 3 ? 0x00 : 0x01);
   store(0x4003, 0x00);
   store(0x4007, 0x00);
   switch (level_kind)
   {
      case 3:                                   /* the DMC goes from 0 to 127 and back */
         loop = CODE + pc;
         store(0x4011, 0x7F);
         wait_cycles(890);
         store(0x4011, 0x00);
         wait_cycles(887);
         op_abs(0x4C, loop);
         return;
      case 4:                                   /* MMC5 */
         store(0x5015, 0x01);
         store(0x5000, 0xBF);
         store(0x5002, 0x6F);
         store(0x5003, 0x00);
         break;
      case 5:                                   /* VRC6 */
         store(0x9003, 0x00);
         store(0x9000, 0x7F);
         store(0x9001, 0x6F);
         store(0x9002, 0x80);
         break;
      case 6:                                   /* Sunsoft's at 12 and at 15 */
      case 7:
         store(0xC000, 0x07);
         store(0xE000, 0x3E);
         store(0xC000, 0x00);
         store(0xE000, 0x38);
         store(0xC000, 0x01);
         store(0xE000, 0x00);
         store(0xC000, 0x08);
         store(0xE000, level_kind == 6 ? 12 : 15);
         break;
      case 8:                                   /* one channel of Namco's, on each board */
      case 9:
      case 10:
      case 11:                                  /* and with three more that are silent */
      case 12:                                  /* and with a wave of 240 */
      case 13:                                  /* and turned off */
         store(0xE000, level_kind == 13 ? 0x40 : 0x00);
         store(0xF800, 0x80);
         op(0xA2, 0x80);
         op(0xA9, 0x00);
         op_abs(0x8D, 0x4800);
         code[pc++] = 0xCA;
         op(0xD0, 0xFA);
         for (loop = 0; loop < 128; loop++)
            if (loop < 4 || (level_kind == 12 && loop < 60))
            {
               store(0xF800, loop);
               store(0x4800, 0xFF);
            }
         store(0xF800, 0x7A);
         store(0x4800, level_kind == 12 ? 0xFF : 0x20);
         store(0xF800, 0x7C);
         store(0x4800, level_kind == 12 ? 0x10 : 0xF0);
         store(0xF800, 0x7F);
         store(0x4800, level_kind == 11 ? 0x3F : 0x0F);
         break;
      case 14:                                  /* VRC7, with an instrument like a square */
         store(0xE000, 0x40);
         store(0xE000, 0x00);
         vrc7(0x00, 0x22);
         vrc7(0x01, 0x21);
         vrc7(0x02, 0x20);
         vrc7(0x03, 0x07);
         vrc7(0x04, 0xF0);
         vrc7(0x05, 0xF0);
         vrc7(0x06, 0x0F);
         vrc7(0x07, 0x0F);
         vrc7(0x30, 0x00);
         vrc7(0x10, 0x22);
         vrc7(0x20, 0x19);
         break;
   }
   if (level_kind == 24)                        /* all three go to 15 and back */
   {
      store(0xC000, 0x07);
      store(0xE000, 0x3F);
      loop = CODE + pc;
      for (i = 0; i < 6; i++)
      {
         store(0xC000, 0x08 + i % 3);
         store(0xE000, i < 3 ? 0x0F : 0x00);
         if (i % 3 == 2)
            wait_cycles(850);
      }
      op_abs(0x4C, loop);
      return;
   }
   if (level_kind > 24)                         /* the VRC7's reset, test register and instruments */
   {
      static const unsigned char notes[6][3] = {
         { 0x22, 0x18, 0xC0 }, { 0x22, 0x18, 0xC0 }, { 0x22, 0x18, 0xCF }, { 0x43, 0x16, 0x70 },
         { 0x43, 0x16, 0xB0 }, { 0x43, 0x16, 0x20 } };
      const unsigned char *note = notes[level_kind - 25];
      store(0xE000, 0x40);
      store(0xE000, 0x00);
      if (level_kind == 26)
         store(0xE000, 0x40);
      if (level_kind == 27)
         vrc7(0x0F, 0x01);
      vrc7(0x30, note[2]);
      vrc7(0x10, note[0]);
      vrc7(0x20, note[1]);
      if (level_kind == 25)
         store(0xE000, 0x40);
      if (level_kind == 26)
         store(0xE000, 0x00);
      op_abs(0x4C, CODE + pc);
      return;
   }
   if (level_kind > 14)                         /* Sunsoft's noise and envelopes */
   {
      static const unsigned char regs[9][6] = { /* $00, $06, $07, $08, $0B, $0D */
         { 0x38, 0x08, 0x37, 0x0C, 0x00, 0x00 },
         { 0x38, 0x08, 0x36, 0x0C, 0x00, 0x00 },
         { 0x38, 0x00, 0x3F, 0x10, 0x04, 0x08 },
         { 0x38, 0x00, 0x3F, 0x10, 0x02, 0x0E },
         { 0x38, 0x00, 0x3E, 0x10, 0x04, 0x04 },
         { 0x38, 0x00, 0x3E, 0x10, 0x04, 0x0D },
         { 0x38, 0x00, 0x3E, 0x10, 0x04, 0x0F },
         { 0x38, 0x00, 0x3F, 0x0F, 0x04, 0x00 },
         { 0x38, 0x00, 0x3E, 0x0C, 0x00, 0x00 }
      };
      static const unsigned char numbers[6] = { 0x00, 0x06, 0x07, 0x08, 0x0B, 0x0D };
      for (loop = 0; loop < 14; loop++)
      {
         store(0xC000, loop);
         store(0xE000, 0x00);
      }
      for (loop = 0; loop < 6; loop++)
      {
         store(0xC000, numbers[loop]);
         store(0xE000, regs[level_kind - 15][loop]);
      }
      if (level_kind == 23)
      {
         store(0xC000, 0x18);
         store(0xE000, 0x0F);
      }
   }
   op_abs(0x4C, CODE + pc);
}

static void test_levels(void)
{
#define LEVEL(name, mapper, submapper) { name, mapper, submapper, 2, 1, { { 0x0040, 0 } }, { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 }
   static const case_t cases[31] = {
      LEVEL("levels: a square at 15", 0, -1),
      LEVEL("levels: two of them", 0, -1),
      LEVEL("levels: a square at 1", 0, -1),
      LEVEL("levels: the DMC", 0, -1),
      LEVEL("levels: a square of the MMC5", 5, -1),
      LEVEL("levels: a square of the VRC6", 24, -1),
      LEVEL("levels: Sunsoft's at 12", 69, -1),
      LEVEL("levels: Sunsoft's at 15", 69, -1),
      LEVEL("levels: Namco's on the first kind of board", 19, 3),
      LEVEL("levels: Namco's on an unknown board", 19, -1),
      LEVEL("levels: Namco's on the last kind of board", 19, 5),
      LEVEL("levels: Namco's with four channels", 19, -1),
      LEVEL("levels: Namco's with a long wave", 19, -1),
      LEVEL("levels: Namco's turned off", 19, -1),
      LEVEL("levels: a loud channel of the VRC7", 85, -1),
      LEVEL("levels: Sunsoft's noise", 69, -1),
      LEVEL("levels: Sunsoft's noise and tone at once", 69, -1),
      LEVEL("levels: Sunsoft's envelope as a saw", 69, -1),
      LEVEL("levels: Sunsoft's envelope as a triangle", 69, -1),
      LEVEL("levels: Sunsoft's envelope that ends", 69, -1),
      LEVEL("levels: Sunsoft's envelope that holds high", 69, -1),
      LEVEL("levels: Sunsoft's envelope that holds low", 69, -1),
      LEVEL("levels: Sunsoft's with neither tone nor noise", 69, -1),
      LEVEL("levels: Sunsoft's register that isn't there", 69, -1),
      LEVEL("levels: Sunsoft's amplifier with all it can get", 69, -1),
      LEVEL("levels: the VRC7 while it's reset", 85, -1),
      LEVEL("levels: the VRC7 written to while it's reset", 85, -1),
      LEVEL("levels: the VRC7 with its test register", 85, -1),
      LEVEL("levels: the VRC7's instrument 7 at a low note", 85, -1),
      LEVEL("levels: the VRC7's instrument 11 at a low note", 85, -1),
      LEVEL("levels: the VRC7's instrument 2 at a low note", 85, -1)
   };
#undef LEVEL
   /* by the formulas of the DACs, and then as they were measured */
   static const double expected[31] = {
      1.0, 1.732, 0.078, 2.905, 1.05, 0.96, 0.86, 2.10, 4.27, 6.84, 8.5, 1.71, 6.84, 0.0, 3.5,
      0.83, 0.64, 0.87, 0.89, 0.0, 2.10, 0.0, 0.0, 0.86, 3.02,
      0.0, 0.0, 2.29, 1.64, 0.66, 0.83
   };
   double first = 1.0, turns = 0;
   unsigned i;
   own_code = levels_code;
   for (level_kind = 0; level_kind < 31; level_kind++)
   {
      double level, margin;
      int ok = play(&cases[level_kind]);
      for (i = 0; i < 40; i++)
         c.run();
      sound_sum = sound_count = sound_turns = 0;
      for (i = 0; i < 40; i++)
         c.run();
      c.unload_game();
      level = sound_count ? sound_sum / sound_count : 0;
      if (!level_kind)
      {
         first = level;
         turns = sound_turns;
      }
      level /= first;
      margin = expected[level_kind] * 0.07 + 0.003;
      check(ok && level > expected[level_kind] - margin && level < expected[level_kind] + margin,
            cases[level_kind].name);
      /* these are as high as the APU's, or in the envelopes' case 56 / 64 of it */
      if (level_kind == 17 || level_kind == 18)
         sound_turns = sound_turns * 64 / 56;
      if (level_kind == 6 || level_kind == 7 || level_kind == 17 || level_kind == 18 || level_kind == 20)
         check(sound_turns > turns - 6 && sound_turns < turns + 6, cases[level_kind].name);
   }
   own_code = NULL;
}

/* Namco's sound RAM: $4800 at an address, and what is there to $00xx */
static void n163(unsigned addr, unsigned data)
{
   store(0xF800, addr);
   store(0x4800, data);
}

static void n163_read(unsigned addr, unsigned to)
{
   store(0xF800, addr);
   op_abs(0xAD, 0x4800);
   op(0x85, to);
}

static void n163_code(void)
{
   static const unsigned char regs[8] = { 0x00, 0x00, 0x00, 0x00, 0xF0, 0x00, 0x00, 0x05 };
   unsigned i;
   store(0xE000, 0x40);
   n163(0x00, 0x5A);
   store(0xF800, 0xFD);                         /* three more than there are */
   for (i = 0; i < 6; i++)
      store(0x4800, 0x11 + i);
   n163_read(0x7F, 0x50);
   n163_read(0x00, 0x51);
   for (i = 0; i < 8; i++)
      n163(0x78 + i, regs[i]);
   store(0xE000, 0x00);
   n163(0x7A, 0x10);                            /* a sample of 16 lasts 16 turns of 15 cycles */
   wait_cycles(2000);
   n163(0x7A, 0x00);
   n163_read(0x7D, 0x52);
   wait_cycles(2000);
   n163_read(0x7D, 0x53);
   n163(0x7B, 0x00);
   n163(0x7D, 0x0C);
   n163(0x7A, 0x10);
   wait_cycles(400);
   n163_read(0x7D, 0x54);
   op_abs(0x4C, CODE + pc);
}

static void test_n163(void)
{
   static const case_t t = { "19: the sound RAM's address and phases", 19, -1, 2, 1, { { 0x0040, 0 } },
      { X, X, X, X }, { X, X, X, X, X, X, X, X }, 0 };
   int ok;
   own_code = n163_code;
   ok       = play(&t);
   check(ok && ram(0x50) == 0x16 && ram(0x51) == 0x5A, "19: the sound RAM's address ends at $7F");
   check(ok && ram(0x52) == 8 && ram(0x53) == 8 && ram(0x54) == 0x0D, "19: phases are in the sound RAM");
   if (ok)
      c.unload_game();
   own_code = NULL;
}

int main(int argc, char **argv)
{
   void *lib = LIB_OPEN(argc > 1 ? argv[1] : "./fceumm_libretro.so");
   unsigned i;

   if (!lib || !load_core(lib))
   {
      fprintf(stderr, "could not load the core\n");
      return 1;
   }
   c.set_environment(env_cb);
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);
   c.init();

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      int ok = play(&cases[i]);
      check(ok && as_expected(&cases[i]), cases[i].name);
      if (ok)
         c.unload_game();
   }
   test_state(&saved, &other);
   test_state(&saved468, &other468);
   test_pictures();
   test_mmc5();
   test_eeprom();
   test_speech();
   test_latch();
   test_low();
   test_168();
   test_cycle_counters();
   test_scrambled();
   test_late_consoles();
   test_states_of_chr();
   test_flash();
   test_irq();
   test_timing();
   test_regions();
   test_levels();
   test_n163();

   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", failed ? "FAIL" : "PASS");
   return failed;
}
