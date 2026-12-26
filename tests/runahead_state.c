/* Savestates under run-ahead, with generated images (no external ROMs).
 *
 * Each case builds an image that keeps changing one piece of state from
 * frame to frame. From a saved state the core plays a stretch of frames,
 * hashing each frame's picture and sound. It then loads that state and
 * plays the same frames again the way run-ahead does: each frame is run,
 * saved, followed by one more frame, and loaded. Every frame must hash
 * the same as in the first run, so a value the state leaves out fails
 * the case that exercises it. A case marked flat also needs every
 * picture to be one colour, and one marked steady no sudden steps in
 * its sound. Each case then loads states whose positions and periods
 * are far out of range, and one saved at another sound quality, which
 * must neither crash nor hang.
 * A change of sound quality must leave the state's size as it was, a
 * change between the high ones must not sound a bang, and
 * the program must leave $11, its error flag, clear.
 * All of it runs at low and at high sound quality.
 *
 * The disk case writes its own disksys.rom to the current directory, and
 * is skipped if there already is one.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/runahead_state.c -o runahead_state -ldl
 *   ./runahead_state ./fceumm_libretro.so [case ...]
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/runahead_state.c -o runahead_state.exe
 *   ./runahead_state.exe ./fceumm_libretro.dll [case ...]
 *
 * With no case named, all of them run.
 *
 * "boards [first [last]]" runs every mapper instead: a program writes
 * pseudo-random values to the board's registers, and run-ahead must give
 * the pictures, sound and RAM that plain play does, as must the same
 * image when it is loaded again. A reset must do the same each time the
 * state before it is loaded. States with a field of the board's out of
 * range must then load without a crash, which an address sanitizer build
 * shows best. The number of the board is printed before it runs, so a
 * crash names it. It takes about a minute for all of them. "submappers
 * [first [last]]" does the same for submappers 1 to 15, passing over
 * those that play like submapper 0, and "unif src/unif.c [name ...]" for
 * the UNIF boards that file lists.
 *
 * "after [orders]" looks for what one game leaves behind for the next:
 * every mapper, with PRG RAM, without, and with CHR RAM, plays in a core
 * loaded for it alone, then after others in one session, in 8 or that
 * many shuffled orders. Both must give the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "libretro.h"

#ifdef _WIN32
#include <windows.h>
#define LIB_OPEN(p)    ((void *)LoadLibraryA(p))
#define LIB_CLOSE(l)   FreeLibrary((HMODULE)(l))
#else
#include <dlfcn.h>
#define LIB_OPEN(p)    dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define LIB_CLOSE(l)   dlclose(l)
#endif

#define ROM_NAME     "runahead_state_test.nes"
#define BIOS_NAME    "disksys.rom"
#define WARM_FRAMES  60
#define PLAY_FRAMES  120

/* ---- frontend ---- */

static unsigned long frame_hash;
static unsigned pixel_bytes = 2;
static int frame_flat;
static const char *quality;
static int quality_changed;
static int peak; /* largest sample step */
static int last_sample;

static void hash_bytes(const unsigned char *p, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      frame_hash = ((frame_hash ^ p[i]) * 16777619UL) & 0xFFFFFFFFUL;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *first = (const unsigned char *)data;
   unsigned x, y;
   if (!data)
      return;
   for (y = 0; y < h; y++)
   {
      const unsigned char *row = first + y * pitch;
      hash_bytes(row, (size_t)w * pixel_bytes);
      for (x = 0; x < w; x++)
         if (memcmp(row + x * pixel_bytes, first, pixel_bytes))
            frame_flat = 0;
   }
}

static void audio_cb(int16_t l, int16_t r)
{
   hash_bytes((const unsigned char *)&l, sizeof(l));
   hash_bytes((const unsigned char *)&r, sizeof(r));
}

static size_t audio_batch_cb(const int16_t *d, size_t frames)
{
   size_t i;
   for (i = 0; i < frames; i++)
   {
      int step = d[i * 2] - last_sample;
      if (step < 0)
         step = -step;
      if (step > peak)
         peak = step;
      last_sample = d[i * 2];
   }
   hash_bytes((const unsigned char *)d, frames * 2 * sizeof(*d));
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
         pixel_bytes = (*(const enum retro_pixel_format *)data
               == RETRO_PIXEL_FORMAT_XRGB8888) ? 4 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         if (strcmp(((struct retro_variable *)data)->key, "fceumm_sndquality"))
            return false;
         ((struct retro_variable *)data)->value = quality;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data   = quality_changed != 0;
         quality_changed = 0;
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      default:
         return false;
   }
}

/* ---- generated content ---- */

/* 32 KiB PRG and 8 KiB CHR. Code starts at $E000, in the last 8 KiB,
 * which every board used here maps there at power. CHR tile 1 is solid
 * colour 3; every other tile is blank. Zero page $10, cleared at reset,
 * is the frame counter of the cases that count frames. */
static unsigned char image[16 + 0x8000 + 0x2000];
static unsigned char *const prg = image + 16;
static unsigned char *const chr = image + 16 + 0x8000;
static unsigned pc;

static void emit(unsigned b)
{
   prg[pc - 0x8000] = (unsigned char)b;
   pc++;
}

static void op1(unsigned op, unsigned v)
{
   emit(op);
   emit(v & 0xFF);
}

static void op2(unsigned op, unsigned a)
{
   emit(op);
   emit(a & 0xFF);
   emit(a >> 8);
}

/* A branch back to an address already emitted. */
static void branch(unsigned op, unsigned to)
{
   emit(op);
   emit((to - (pc + 1)) & 0xFF);
}

/* A branch forward: emit it, then land() it where it goes. */
static unsigned branch_fwd(unsigned op)
{
   emit(op);
   emit(0);
   return pc - 1;
}

static void land(unsigned at)
{
   prg[at - 0x8000] = (unsigned char)(pc - (at + 1));
}

#define LDA_I(v)  op1(0xA9, v)
#define LDX_I(v)  op1(0xA2, v)
#define LDY_I(v)  op1(0xA0, v)
#define AND_I(v)  op1(0x29, v)
#define ORA_I(v)  op1(0x09, v)
#define EOR_I(v)  op1(0x49, v)
#define LDA(a)    op2(0xAD, a)
#define ORA(a)    op2(0x0D, a)
#define STA(a)    op2(0x8D, a)
#define STA_X(a)  op2(0x9D, a)
#define STX(a)    op2(0x8E, a)
#define INC(a)    op2(0xEE, a)
#define JMP(a)    op2(0x4C, a)
#define BNE(t)    branch(0xD0, t)
#define BPL(t)    branch(0x10, t)
#define TAX()     emit(0xAA)
#define INX()     emit(0xE8)
#define DEX()     emit(0xCA)
#define DEY()     emit(0x88)
#define PHA()     emit(0x48)
#define PLA()     emit(0x68)
#define SEI()     emit(0x78)
#define CLI()     emit(0x58)
#define CLD()     emit(0xD8)
#define TXS()     emit(0x9A)
#define RTI()     emit(0x40)

static void wait_vblank(void)
{
   unsigned l = pc;
   LDA(0x2002);
   BPL(l);
}

/* About 1286 CPU cycles per count. */
static void delay(unsigned count)
{
   unsigned outer, inner;
   LDY_I(count);
   outer = pc;
   LDX_I(0);
   inner = pc;
   DEX();
   BNE(inner);
   DEY();
   BNE(outer);
}

static void vram_fill(unsigned addr, unsigned value, unsigned pages)
{
   unsigned outer, inner;
   LDA_I(addr >> 8);
   STA(0x2006);
   LDA_I(addr & 0xFF);
   STA(0x2006);
   LDA_I(value);
   LDY_I(pages);
   outer = pc;
   LDX_I(0);
   inner = pc;
   STA(0x2007);
   DEX();
   BNE(inner);
   DEY();
   BNE(outer);
}

/* Black backdrop, colour 3 of every palette white. */
static void palette_init(void)
{
   unsigned l;
   LDA_I(0x3F);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   LDY_I(8);
   l = pc;
   LDA_I(0x0F);
   STA(0x2007);
   LDA_I(0x30);
   STA(0x2007);
   STA(0x2007);
   STA(0x2007);
   DEY();
   BNE(l);
}

static void idle(void)
{
   JMP(pc);
}

/* DMC: a looping 4081-byte sample of varied bytes at the highest rate.
 * The byte fetched ahead of the shift register changes all the time. */
static unsigned build_dmc(unsigned *nmi, unsigned *irq)
{
   unsigned i, seed = 1;

   for (i = 0; i < 0xFF1; i++)
   {
      seed = (seed * 1103515245UL + 12345UL) & 0x7FFFFFFFUL;
      prg[0x4000 + i] = (unsigned char)(seed >> 16);
   }
   LDA_I(0x4F);            /* loop, rate 15 */
   STA(0x4010);
   LDA_I(0x40);
   STA(0x4011);
   LDA_I(0x00);            /* sample at $C000 */
   STA(0x4012);
   LDA_I(0xFF);            /* 4081 bytes */
   STA(0x4013);
   LDA_I(0x10);
   STA(0x4015);
   idle();
   *nmi = *irq = pc;
   RTI();
   return 0;
}

/* DMC: a looping sample of alternating bits, which keeps the level where
 * it is. The clock falls at every point of a frame in turn. */
static unsigned build_level(unsigned *nmi, unsigned *irq)
{
   unsigned handler, l;

   build_dmc(nmi, irq);
   memset(prg + 0x4000, 0x55, 0xFF1);
   /* Wait in a branch across a page: the two cycles it takes on top can
    * be left over at the end of a frame. */
   handler = pc;
   pc      = *nmi - 3;
   JMP(0xEFF9);
   pc      = 0xEFF9;
   LDA_I(0x80);            /* NMI on */
   STA(0x2000);
   BNE(0xEFFE);
   pc      = handler;
   INC(0x0012);            /* takes a different time every frame */
   LDA(0x0012);
   TAX();
   l = pc;
   DEX();
   BNE(l);
   RTI();
   return 0;
}

/* The lowest notes: square periods over $400 and the longest period of
 * the noise, whose counters run from their highest values. */
static unsigned build_low(unsigned *nmi, unsigned *irq)
{
   (void)irq;
   LDA_I(0x40);            /* no frame IRQ */
   STA(0x4017);
   LDA_I(0x0B);
   STA(0x4015);
   LDA_I(0xBF);            /* duty 2, halt, constant volume 15 */
   STA(0x4000);
   STA(0x4004);
   STA(0x400C);
   LDA_I(0x08);            /* no sweep, and none that would mute */
   STA(0x4001);
   STA(0x4005);
   LDA_I(0xF3);            /* periods $7F3 and $5F3 */
   STA(0x4002);
   STA(0x4006);
   LDA_I(0x07);
   STA(0x4003);
   LDA_I(0x05);
   STA(0x4007);
   LDA_I(0x0F);
   STA(0x400E);
   STA(0x400F);
   idle();
   *nmi = pc;
   RTI();
   return 0;
}

/* Pulse 1 with a sweep whose divider, reloaded as it should be, never
 * runs out. Every other frame the NMI handler writes $4001 and resets
 * the frame sequencer, whose half-frame clock takes that reload, then
 * writes $4001 again after the frame's last half-frame clock: this
 * reload is still pending when the frame ends, and the next frame's
 * first half-frame clock takes it. Without it the divider runs out and
 * the sweep changes the period. */
static unsigned build_sweep(unsigned *nmi, unsigned *irq)
{
   unsigned odd;

   LDA_I(0x40);            /* no frame IRQ */
   STA(0x4017);
   LDA_I(0x01);
   STA(0x4015);
   LDA_I(0xBF);            /* duty 2, halt, constant volume 15 */
   STA(0x4000);
   LDA_I(0x00);            /* period $200 */
   STA(0x4002);
   LDA_I(0x02);
   STA(0x4003);
   wait_vblank();
   wait_vblank();
   LDA_I(0x80);
   STA(0x2000);
   idle();

   *nmi = pc;
   LDA(0x0010);
   EOR_I(0x01);
   STA(0x0010);
   odd = branch_fwd(0xF0); /* beq */
   LDA_I(0xA9);            /* sweep on, divider period 2, negate, shift 1 */
   STA(0x4001);
   LDA_I(0x80);            /* 5-step: half-frame clock now */
   STA(0x4017);
   delay(13);
   LDA_I(0xA9);
   STA(0x4001);
   land(odd);
   *irq = pc;
   RTI();
   return 0;
}

/* Pulse 1 with a decaying envelope. Every other frame the NMI handler
 * writes $4003 after the frame's last quarter-frame clock: the envelope
 * restart is still pending when the frame ends. */
static unsigned build_envelope(unsigned *nmi, unsigned *irq)
{
   unsigned odd;

   LDA_I(0x40);            /* no frame IRQ */
   STA(0x4017);
   LDA_I(0x01);
   STA(0x4015);
   LDA_I(0xA3);            /* duty 2, halt, decay period 4 */
   STA(0x4000);
   LDA_I(0x00);            /* period $200 */
   STA(0x4002);
   LDA_I(0x02);
   STA(0x4003);
   wait_vblank();
   wait_vblank();
   LDA_I(0x80);
   STA(0x2000);
   idle();

   *nmi = pc;
   LDA(0x0010);
   EOR_I(0x01);
   STA(0x0010);
   odd = branch_fwd(0xF0); /* beq */
   LDA_I(0x80);            /* 5-step: quarter-frame clock now */
   STA(0x4017);
   delay(19);
   LDA_I(0x02);
   STA(0x4003);
   land(odd);
   *irq = pc;
   RTI();
   return 0;
}

/* Palette entry $3F04, which the picture never shows: each NMI copies
 * it to the backdrop, then stores the frame count in it. */
static unsigned build_palette(unsigned *nmi, unsigned *irq)
{
   wait_vblank();
   wait_vblank();
   LDA_I(0x0A);            /* background on, nothing but backdrop */
   STA(0x2001);
   LDA_I(0x80);
   STA(0x2000);
   idle();

   *nmi = pc;
   LDA_I(0x3F);
   STA(0x2006);
   LDA_I(0x04);
   STA(0x2006);
   LDA(0x2007);
   TAX();
   LDA_I(0x3F);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   STX(0x2007);
   LDA_I(0x3F);
   STA(0x2006);
   LDA_I(0x04);
   STA(0x2006);
   INC(0x0010);
   LDA(0x0010);
   AND_I(0x3F);
   STA(0x2007);
   LDA_I(0x00);
   STA(0x2006);
   STA(0x2006);
   STA(0x2005);
   STA(0x2005);
   *irq = pc;
   RTI();
   return 0;
}

/* Mapper 99 is always four-screen, whatever the header says. Each NMI
 * copies a byte of name table 2 to the backdrop, then stores the frame
 * count in it. */
static unsigned build_four_screen(unsigned *nmi, unsigned *irq)
{
   wait_vblank();
   wait_vblank();
   LDA_I(0x0A);            /* background on, nothing but backdrop */
   STA(0x2001);
   LDA_I(0x80);
   STA(0x2000);
   idle();

   *nmi = pc;
   LDA_I(0x28);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   LDA(0x2007);            /* fills the read buffer */
   LDA(0x2007);
   TAX();
   LDA_I(0x3F);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   STX(0x2007);
   LDA_I(0x28);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   INC(0x0010);
   LDA(0x0010);
   AND_I(0x3F);
   STA(0x2007);
   LDA_I(0x00);
   STA(0x2006);
   STA(0x2006);
   STA(0x2005);
   STA(0x2005);
   *irq = pc;
   RTI();
   return 99;
}

/* VRC6 (mapper 24): the saw at its longest period, which holds each
 * level for thousands of CPU cycles. */
static unsigned build_vrc6(unsigned *nmi, unsigned *irq)
{
   LDA_I(0x00);
   STA(0x9003);
   LDA_I(0x2A);            /* accumulator rate */
   STA(0xB000);
   LDA_I(0xFF);
   STA(0xB001);
   LDA_I(0x8F);            /* enable, period $FFF */
   STA(0xB002);
   idle();
   *nmi = *irq = pc;
   RTI();
   return 24;
}

/* MMC5 (mapper 5): both pulses and the DAC. */
static unsigned build_mmc5(unsigned *nmi, unsigned *irq)
{
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      LDA_I(0x9F);
      STA(0x5000 + i * 4);
      LDA_I(0x35 + i * 0x20);
      STA(0x5002 + i * 4);
      LDA_I(0x02);
      STA(0x5003 + i * 4);
   }
   LDA_I(0x00);
   STA(0x5010);
   LDA_I(0x40);
   STA(0x5011);
   idle();
   *nmi = *irq = pc;
   RTI();
   return 5;
}

static void s5b_reg(unsigned reg, unsigned v)
{
   LDA_I(reg);
   STA(0xC000);
   LDA_I(v);
   STA(0xE000);
}

/* Sunsoft 5B (mapper 69): three tones, the second and third with the
 * period registers full of ones. */
static unsigned build_s5b(unsigned *nmi, unsigned *irq)
{
   s5b_reg(7, 0x38);
   s5b_reg(0, 0x55);
   s5b_reg(1, 0x01);
   s5b_reg(2, 0xFF);
   s5b_reg(3, 0x0F);
   s5b_reg(4, 0xFF);
   s5b_reg(5, 0x0F);
   s5b_reg(8, 0x0F);
   s5b_reg(9, 0x0F);
   s5b_reg(10, 0x0A);
   idle();
   *nmi = *irq = pc;
   RTI();
   return 69;
}

/* Namco 163 (mapper 19): one channel over a 32-step ramp. */
static unsigned build_n163(unsigned *nmi, unsigned *irq)
{
   static const unsigned char ch[8] = { 0x00, 0, 0x40, 0, 0xE1, 0, 0, 0x0F };
   unsigned i;

   LDA_I(0x80);            /* address 0, incrementing */
   STA(0xF800);
   for (i = 0; i < 16; i++)
   {
      LDA_I((i << 4) | i);
      STA(0x4800);
   }
   LDA_I(0xF8);            /* channel 8's registers */
   STA(0xF800);
   for (i = 0; i < 8; i++)
   {
      LDA_I(ch[i]);
      STA(0x4800);
   }
   idle();
   *nmi = *irq = pc;
   RTI();
   return 19;
}

/* Mapper 594: an ADPCM chip fed from a FIFO, kept half full. */
static unsigned build_adpcm(unsigned *nmi, unsigned *irq)
{
   unsigned l;

   LDA_I(0xC0);            /* fastest rate */
   STA(0x5001);
   l = pc;
   LDA(0x5000);
   AND_I(0x40);            /* clear once half full */
   branch(0xF0, l);
   LDA(0x0010);
   op1(0x69, 0x35);        /* adc */
   STA(0x0010);
   STA(0x5000);
   JMP(l);
   *nmi = *irq = pc;
   RTI();
   return 594;
}

#define DISK_MAPPER 20
#define DISK_SIDE   65500

static void disk_block(void)
{
   LDA_I(0x25);            /* motor, read */
   STA(0x4025);
   LDA_I(0x65);            /* and start the next block */
   STA(0x4025);
}

static void disk_skip(unsigned count)
{
   unsigned l;
   LDX_I(count);
   l = pc;
   LDA(0x4031);
   DEX();
   BNE(l);
}

/* Disk system: a modulated wave, and a file whose length runs past the
 * end of the side. The bytes past the end must read as 0. */
static unsigned build_disk(unsigned *nmi, unsigned *irq)
{
   unsigned l, m;

   LDA_I(0x80);            /* wave RAM writable */
   STA(0x4089);
   LDX_I(0x3F);
   l = pc;
   emit(0x8A);             /* txa */
   STA_X(0x4040);
   DEX();
   BPL(l);
   LDA_I(0x00);
   STA(0x4089);
   LDA_I(0x80);            /* modulator halted, table writable */
   STA(0x4087);
   LDX_I(0x20);
   l = pc;
   emit(0x8A);
   AND_I(0x07);
   STA(0x4088);
   DEX();
   BNE(l);
   LDA_I(0x43);            /* rising modulator envelope, full volume */
   STA(0x4084);
   LDA_I(0xA0);
   STA(0x4080);
   LDA_I(0x20);
   STA(0x408A);
   LDA_I(0x55);
   STA(0x4086);
   LDA_I(0x01);
   STA(0x4087);
   LDA_I(0x37);
   STA(0x4082);
   LDA_I(0x02);
   STA(0x4083);

   LDA_I(0x27);            /* back to the start of the side */
   STA(0x4025);
   disk_block();           /* volume */
   disk_skip(0x38);
   disk_block();           /* file count */
   disk_skip(0x02);
   disk_block();           /* file header */
   disk_skip(0x10);
   disk_block();           /* file data: $FFFF bytes from $4A */
   LDY_I(0xFF);
   l = pc;
   LDX_I(0x00);
   m = pc;
   LDA(0x4031);
   DEX();
   BNE(m);
   DEY();
   BNE(l);
   disk_skip(0x92);        /* up to the end of the side */
   LDX_I(0x6D);
   l = pc;
   LDA(0x4031);
   ORA(0x0011);
   STA(0x0011);
   DEX();
   BNE(l);
   idle();
   *nmi = *irq = pc;
   RTI();
   return DISK_MAPPER;
}

/* RAMBO-1 (mapper 64): the IRQ counter clocked every 4 CPU cycles.
 * The main loop counts; each IRQ writes the count to the DAC, so an
 * IRQ moved by a cycle can change the sound. */
static unsigned build_rambo1(unsigned *nmi, unsigned *irq)
{
   unsigned l;

   LDA_I(0x40);            /* no frame IRQ */
   STA(0x4017);
   LDA_I(0x3F);
   STA(0xC000);            /* latch */
   STA(0xC001);            /* reload, CPU cycle mode */
   STA(0xE001);            /* enable */
   CLI();
   l = pc;
   INC(0x0010);
   JMP(l);

   *irq = pc;
   PHA();
   LDA(0x0010);
   AND_I(0x7F);
   STA(0x4011);
   STA(0xE000);            /* acknowledge */
   STA(0xE001);
   PLA();
   *nmi = pc;
   RTI();
   return 64;
}

/* Mappers 95 and 207 take the mirroring from the CHR bank of each
 * pattern fetch: here banks 0-3 select nametable A, which is blank,
 * and bank 4 (sprites at $1000) nametable B, whose upper half is
 * filled with tile 1. The NMI handler moves the sprite pattern table between
 * $0000 and $1000 every frame. A frame with sprites at $1000 ends on a
 * bank 4 fetch; the next one fetches from bank 0 only, and goes back
 * to nametable A only if it knows the last fetch selected B. */
static void mirror_test(unsigned mapper)
{
   unsigned l;

   wait_vblank();
   wait_vblank();
   if (mapper == 207)
   {
      LDA_I(0x80);         /* $0000 2 KiB bank 0, nametable B */
      STA(0x7EF0);
   }
   else
   {
      LDA_I(0x00);
      STA(0x8000);
      LDA_I(0x20);         /* $0000 2 KiB bank 0, nametable B */
      STA(0x8001);
   }
   vram_fill(0x2000, 0x01, 2);
   if (mapper == 207)
   {
      LDA_I(0x00);         /* nametable A */
      STA(0x7EF0);
      LDA_I(0x02);         /* $0800 2 KiB bank 1, nametable A */
      STA(0x7EF1);
      LDA_I(0x84);         /* $1000 1 KiB bank 4, nametable B */
      STA(0x7EF2);
   }
   else
   {
      LDA_I(0x00);         /* nametable A */
      STA(0x8001);
      LDA_I(0x01);
      STA(0x8000);
      LDA_I(0x02);         /* $0800 2 KiB bank 1, nametable A */
      STA(0x8001);
      LDA_I(0x02);
      STA(0x8000);
      LDA_I(0x24);         /* $1000 1 KiB bank 4, nametable B */
      STA(0x8001);
   }
   vram_fill(0x2000, 0x00, 4);
   palette_init();
   LDA_I(0xFF);            /* every sprite below the picture */
   LDX_I(0x00);
   l = pc;
   STA_X(0x0200);
   INX();
   BNE(l);
   LDA_I(0x00);
   STA(0x2003);
   LDA_I(0x02);
   STA(0x4014);
   LDA_I(0x00);
   STA(0x2005);
   STA(0x2005);
   LDA_I(0x1E);
   STA(0x2001);
   LDA_I(0x80);
   STA(0x2000);
   idle();
}

static unsigned build_m95(unsigned *nmi, unsigned *irq)
{
   mirror_test(95);
   *nmi = pc;
   LDA(0x0010);
   EOR_I(0x08);
   STA(0x0010);
   ORA_I(0x80);
   STA(0x2000);
   *irq = pc;
   RTI();
   return 95;
}

/* Each NMI selects nametable A for bank 4, points the PPU address at
 * that bank, then selects nametable B for it. The picture fetches from
 * bank 0 only, so it shows nametable A, which is blank. */
static unsigned build_m95_write(unsigned *nmi, unsigned *irq)
{
   mirror_test(95);
   *nmi = pc;
   LDA_I(0x02);
   STA(0x8000);
   LDA_I(0x04);
   STA(0x8001);
   LDA_I(0x10);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   LDA_I(0x24);
   STA(0x8001);
   LDA_I(0x00);
   STA(0x2006);
   STA(0x2006);
   STA(0x2005);
   STA(0x2005);
   *irq = pc;
   RTI();
   return 95;
}

static unsigned build_m207(unsigned *nmi, unsigned *irq)
{
   mirror_test(207);
   *nmi = pc;
   LDA(0x0010);
   EOR_I(0x08);
   STA(0x0010);
   ORA_I(0x80);
   STA(0x2000);
   *irq = pc;
   RTI();
   return 207;
}

/* Mapper 30 with a battery: each NMI programs a byte of the flash chip
 * and copies the next one, still erased, to the backdrop. */
static void flash_write(unsigned bank, unsigned addr, unsigned v)
{
   LDA_I(bank);
   STA(0xC000);
   LDA_I(v);
   STA(addr);
}

static unsigned build_flash(unsigned *nmi, unsigned *irq)
{
   wait_vblank();
   wait_vblank();
   LDA_I(0x00);            /* rendering off: the backdrop */
   STA(0x2001);
   LDA_I(0x80);
   STA(0x2000);
   idle();

   *nmi = pc;
   INC(0x0010);
   flash_write(1, 0x9555, 0xAA);
   flash_write(0, 0xAAAA, 0x55);
   flash_write(1, 0x9555, 0xA0);
   LDA_I(0x00);
   STA(0xC000);
   LDA(0x0010);
   TAX();
   emit(0x4A);             /* lsr */
   op2(0x9D, 0x9000);      /* sta $9000,x */
   LDA_I(0x3F);
   STA(0x2006);
   LDA_I(0x00);
   STA(0x2006);
   INX();
   op2(0xBD, 0x9000);      /* lda $9000,x: not programmed yet */
   STA(0x2007);
   LDA_I(0x00);
   STA(0x2006);
   STA(0x2006);
   STA(0x2005);
   STA(0x2005);
   *irq = pc;
   RTI();
   return 30;
}

typedef unsigned (*build_t)(unsigned *nmi, unsigned *irq);

static const struct
{
   const char *name;
   build_t build;
   int flat;
   int steady;             /* largest step between two samples, if not 0 */
} cases[] = {
   { "dmc",     build_dmc,         0, 0 },
   { "level",   build_level,       0, 1024 },
   { "sweep",   build_sweep,       0, 0 },
   { "low",     build_low,         0, 0 },
   { "envelope", build_envelope,   0, 0 },
   { "palette", build_palette,     0, 0 },
   { "4screen", build_four_screen, 0, 0 },
   { "vrc6",    build_vrc6,        0, 0 },
   { "mmc5",    build_mmc5,        0, 0 },
   { "s5b",     build_s5b,         0, 0 },
   { "n163",    build_n163,        0, 0 },
   { "adpcm",   build_adpcm,       0, 0 },
   { "disk",    build_disk,        0, 0 },
   { "flash",   build_flash,       0, 0 },
   { "rambo1",  build_rambo1,      0, 0 },
   { "m95",     build_m95,         0, 0 },
   { "m95wr",   build_m95_write,   1, 0 },
   { "m207",    build_m207,        0, 0 }
};

#define NUM_CASES (sizeof(cases) / sizeof(cases[0]))

static int write_file(const char *path, const unsigned char *data, size_t size)
{
   size_t n;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 0;
   n = fwrite(data, 1, size, f);
   return fclose(f) == 0 && n == size;
}

/* 0 fail, 1 cartridge, 2 disk, 3 disk with a BIOS already there. */
static int write_rom(const char *path, build_t build)
{
   static unsigned char side[DISK_SIDE];
   unsigned nmi, irq, mapper, i;
   FILE *f;

   memset(image, 0, sizeof(image));
   pc = 0xE000;
   SEI();
   CLD();
   LDX_I(0xFF);
   TXS();
   LDA_I(0x00);
   STA(0x0010);
   STA(0x0011);
   mapper = build(&nmi, &irq);

   memcpy(image, "NES\x1A", 4);
   image[4] = 2; /* 32 KiB PRG */
   image[5] = 1; /* 8 KiB CHR */
   image[6] = (unsigned char)((mapper & 0x0F) << 4);
   image[7] = (unsigned char)(mapper & 0xF0);
   if (mapper == 30)
   {
      image[5]  = 0;       /* CHR RAM */
      image[6] |= 0x02;    /* battery */
      memset(prg + 0x1000, 0xFF, 0x1000);
   }
   if (mapper > 255)
   {
      image[7] |= 0x08; /* NES 2.0 */
      image[8]  = (unsigned char)(mapper >> 8);
   }
   for (i = 0; i < 16; i++)
      chr[0x10 + i] = 0xFF;
   prg[0x7FFA] = (unsigned char)(nmi & 0xFF);
   prg[0x7FFB] = (unsigned char)(nmi >> 8);
   prg[0x7FFC] = 0x00;
   prg[0x7FFD] = 0xE0;
   prg[0x7FFE] = (unsigned char)(irq & 0xFF);
   prg[0x7FFF] = (unsigned char)(irq >> 8);

   if (mapper != DISK_MAPPER)
      return write_file(path, image, sizeof(image));

   f = fopen(BIOS_NAME, "rb");
   if (f)
   {
      fclose(f);
      return 3;
   }
   memset(side, 0xFF, sizeof(side));
   side[0] = 0x01;
   memcpy(side + 1, "*NINTENDO-HVC*", 14);
   side[0x3A + 13] = 0xFE; /* file length $FFFE */
   side[0x3A + 14] = 0xFF;
   if (!write_file(path, side, sizeof(side)))
      return 0;
   return write_file(BIOS_NAME, prg + 0x6000, 0x2000) ? 2 : 0;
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
   void (*reset)(void);
   void *(*get_memory_data)(unsigned);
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

static unsigned long run_frame(void)
{
   frame_hash = 2166136261UL;
   c.run();
   return frame_hash;
}

/* Loads the state with one chunk at a time overwritten. */
static void bad_states(const unsigned char *good, unsigned char *bad, size_t size)
{
   static const char *const chunks[] = {
      "BC00", "BC01", "BC02", "BC03",   /* expansion sound positions */
      "SNTS", "TSOF", "CBC1",           /* sound positions */
      "CRF1", "5SIZ", "5ACC", "FHCN",   /* sound counters */
      "ICou", "ICoa",                   /* processor cycles */
      "XOFF", "KOOK", "DEAD",           /* picture positions */
      "MSMS", "MSMC", "MSMR",           /* ADPCM step, phase and rate */
      "FCYC",                           /* disk sound phase */
      "SDW0",                           /* MMC5 pulse period */
      "LPPU"                            /* last CHR bank fetched */
   };
   size_t at, len, k;
   unsigned n, pattern;

   for (n = 0; n < sizeof(chunks) / sizeof(chunks[0]); n++)
      for (at = 0; at + 12 <= size; at++)
      {
         if (memcmp(good + at, chunks[n], 4))
            continue;
         len = good[at + 4]; /* little-endian, 2 or 4 */
         for (pattern = 0; pattern < 3; pattern++)
         {
            memcpy(bad, good, size);
            for (k = 0; k < len; k++)
               bad[at + 8 + k] = (unsigned char)(pattern ? 0 : 0xFF);
            if (pattern)
               bad[at + 7 + len] = (unsigned char)(pattern == 1 ? 0xC0 : 0x01);
            c.unserialize(bad, size);
            run_frame();
            run_frame();
         }
         break;
      }
}

/* 0 pass, 1 fail, 2 could not run. */
static int run_case(unsigned n)
{
   static unsigned long plain[PLAY_FRAMES];
   struct retro_game_info gi;
   unsigned char *start = NULL, *ahead = NULL;
   size_t size;
   const char *start_quality = quality;
   const unsigned char *ram;
   int flag, bang, unsteady, plain_peak;
   int i, written, grown, diff = -1, mixed = -1, ret = 2;

   written = write_rom(ROM_NAME, cases[n].build);
   if (written == 3)
   {
      printf("%-8s SKIP: %s exists\n", cases[n].name, BIOS_NAME);
      return 0;
   }
   if (!written)
   {
      fprintf(stderr, "cannot write %s\n", ROM_NAME);
      return 2;
   }
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   if (!c.load_game(&gi))
   {
      fprintf(stderr, "%s: load failed\n", cases[n].name);
      remove(ROM_NAME);
      if (written == 2)
         remove(BIOS_NAME);
      return 2;
   }

   for (i = 0; i < WARM_FRAMES; i++)
      run_frame();
   size  = c.serialize_size();
   start = (unsigned char *)malloc(size);
   ahead = (unsigned char *)malloc(size);
   if (!size || !start || !ahead || !c.serialize(start, size))
      goto done;
   peak = 0;
   for (i = 0; i < PLAY_FRAMES; i++)
   {
      frame_flat = 1;
      plain[i]   = run_frame();
      if (cases[n].flat && !frame_flat && mixed < 0)
         mixed = i;
   }

   plain_peak = peak;
   if (!c.unserialize(start, size))
      goto done;
   for (i = 0; i < PLAY_FRAMES; i++)
   {
      if (run_frame() != plain[i] && diff < 0)
         diff = i;
      if (!c.serialize(ahead, size))
         goto done;
      run_frame();
      if (!c.unserialize(ahead, size))
         goto done;
   }

   ram   = (const unsigned char *)c.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   flag  = ram[0x11];

   bad_states(start, ahead, size);

   c.unserialize(start, size);
   run_frame();
   run_frame();
   peak = 0;
   for (i = 0; i < 2; i++)
   {
      quality         = i ? start_quality : "High";
      quality_changed = 1;
      run_frame();
   }
   grown = c.serialize_size() != size;
   bang  = strcmp(quality, "Low") && peak > plain_peak * 2 + 4096;

   /* A state of another quality. */
   quality         = "High";
   quality_changed = 1;
   run_frame();
   c.unserialize(start, size);
   run_frame();
   run_frame();
   quality         = start_quality;
   quality_changed = 1;
   run_frame();

   if (diff >= 0)
      printf("%-8s FAIL: frame %d differs\n", cases[n].name, diff);
   if (mixed >= 0)
      printf("%-8s FAIL: frame %d is not one colour\n", cases[n].name, mixed);
   unsteady = cases[n].steady && plain_peak > cases[n].steady;
   if (unsteady)
      printf("%-8s FAIL: a level sound steps by %d\n", cases[n].name, plain_peak);
   if (flag)
      printf("%-8s FAIL: read data past the end\n", cases[n].name);
   if (bang)
      printf("%-8s FAIL: a change of quality steps by %d\n", cases[n].name, peak);
   if (grown)
      printf("%-8s FAIL: the state changed size\n", cases[n].name);
   ret = diff >= 0 || mixed >= 0 || flag || grown || bang || unsteady;
   if (!ret)
      printf("%-8s PASS\n", cases[n].name);

done:
   if (ret == 2)
      printf("%-8s FAIL: savestate call failed\n", cases[n].name);
   c.unload_game();
   free(start);
   free(ahead);
   remove(ROM_NAME);
   if (written == 2)
      remove(BIOS_NAME);
   return ret;
}

/* ---- every board ---- */

#define BOARD_PRG    0x40000
#define BOARD_CHR    0x20000
#define BOARD_FRAMES 20

static unsigned char board_rom[16 + BOARD_PRG + BOARD_CHR];

/* The program runs at $0300, where no bank switch can move it, and every
 * 8 KiB bank ends in the code that puts it there. $20-$21 is a shift
 * register, $23 counts writes, $24 sums what is read back. */
static void build_boards(void)
{
   /* High address bytes of the writes, and masks for the low ones. */
   static const unsigned char high[32] = {
      0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0,
      0x60, 0x70, 0x50, 0x51, 0x52, 0x41, 0x42, 0x48,
      0x58, 0x4E, 0x5F, 0x7E, 0x88, 0x98, 0xA8, 0xB8,
      0xC8, 0xD8, 0xE8, 0xF8, 0x82, 0x87, 0x8F, 0x93 };
   static const unsigned char mask[4] = { 0xFF, 0x07, 0x1F, 0x03 };
   static const unsigned char run[] = {
      0xE6, 0x12, 0x40,                    /* irq: inc $12; rti */
      0xA5, 0x20, 0x0A, 0x26, 0x21,        /* lda $20; asl; rol $21 */
      0x90, 0x02, 0x49, 0x2D, 0x85, 0x20,  /* bcc +2; eor #$2d; sta $20 */
      0x65, 0x21, 0x85, 0x22,              /* adc $21; sta $22 */
      0xE6, 0x23, 0xA5, 0x23,              /* inc $23; lda $23 */
      0x29, 0x3F, 0xAA,                    /* and #$3f; tax */
      0xBD, 0x00, 0x04, 0x85, 0x31,        /* lda high,x; sta $31 */
      0xA5, 0x21, 0x3D, 0x40, 0x04,        /* lda $21; and mask,x */
      0x85, 0x30, 0xA0, 0x00,              /* sta $30; ldy #0 */
      0xA5, 0x22, 0x91, 0x30,              /* lda $22; sta ($30),y */
      0x09, 0x60, 0x85, 0x33,              /* ora #$60; sta $33 */
      0xA5, 0x20, 0x85, 0x32,              /* lda $20; sta $32 */
      0xB1, 0x32, 0x18, 0x65, 0x24,        /* lda ($32),y; clc; adc $24 */
      0x65, 0x12, 0x85, 0x24,              /* adc $12; sta $24 */
      0x8D, 0x11, 0x40,                    /* sta $4011 */
      0xE6, 0x25, 0xD0, 0x03,              /* inc $25; bne +3 */
      0x58, 0xEA, 0x78,                    /* cli; nop; sei */
      0xA2, 0x20, 0xCA, 0xD0, 0xFD,        /* a short wait */
      0x4C, 0x03, 0x03 };                  /* jmp $0303 */
   static const unsigned char boot[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A, 0xA2, 0x00,
      0xBD, 0x00, 0xFD, 0x9D, 0x00, 0x03,
      0xBD, 0x00, 0xFE, 0x9D, 0x00, 0x04,
      0xE8, 0xD0, 0xF1,
      0xA9, 0x5A, 0x85, 0x20, 0x85, 0x21,
      0xA9, 0x00, 0x85, 0x23, 0x85, 0x24, 0x85, 0x25, 0x85, 0x12,
      0xA9, 0x1E, 0x8D, 0x01, 0x20,
      0xA9, 0x08, 0x8D, 0x00, 0x20,
      0x4C, 0x03, 0x03 };
   static const unsigned char vectors[6] = { 0x00, 0x03, 0x00, 0xFC, 0x00, 0x03 };
   unsigned long seed = 1;
   unsigned i, bank;

   for (i = 16; i < sizeof(board_rom); i++)
   {
      seed         = (seed * 1103515245UL + 12345UL) & 0x7FFFFFFFUL;
      board_rom[i] = (unsigned char)(seed >> 16);
   }
   for (bank = 0; bank < BOARD_PRG / 0x2000; bank++)
   {
      unsigned char *p = board_rom + 16 + bank * 0x2000;
      memcpy(p + 0x1C00, boot, sizeof(boot));
      memcpy(p + 0x1D00, run, sizeof(run));
      for (i = 0; i < 64; i++)
      {
         p[0x1E00 + i] = high[(i * 7 + i / 32) & 31];
         p[0x1E40 + i] = mask[i & 3];
      }
      memcpy(p + 0x1FFA, vectors, sizeof(vectors));
   }
}

static unsigned long board_frame(void)
{
   run_frame();
   hash_bytes((const unsigned char *)c.get_memory_data(RETRO_MEMORY_SYSTEM_RAM), 0x800);
   return frame_hash;
}

/* What the image has besides PRG */
enum { WITH_RAM, WITHOUT_RAM, WITH_CHR_RAM, NUM_KINDS };

static int write_ines_kind(unsigned mapper, unsigned submapper, int kind)
{
   size_t size = sizeof(board_rom);
   memset(board_rom, 0, 16);
   memcpy(board_rom, "NES\x1A", 4);
   board_rom[4]  = BOARD_PRG / 0x4000;
   board_rom[5]  = BOARD_CHR / 0x2000;
   board_rom[6]  = (unsigned char)((mapper & 0x0F) << 4 | 1);
   board_rom[7]  = (unsigned char)((mapper & 0xF0) | 0x08);
   board_rom[8]  = (unsigned char)(submapper << 4 | mapper >> 8);
   if (kind != WITHOUT_RAM)
      board_rom[10] = 0x07;   /* 8 KiB of PRG RAM */
   if (kind == WITH_CHR_RAM)
   {
      board_rom[5]  = 0;
      board_rom[11] = 0x07;   /* 8 KiB */
      size         -= BOARD_CHR;
   }
   return write_file(ROM_NAME, board_rom, size);
}

static int write_ines(unsigned mapper, unsigned submapper)
{
   return write_ines_kind(mapper, submapper, WITH_RAM);
}

static int unif_chunk(FILE *f, const char *id, const void *data, unsigned long size)
{
   unsigned char head[8];
   memcpy(head, id, 4);
   head[4] = (unsigned char)size;
   head[5] = (unsigned char)(size >> 8);
   head[6] = (unsigned char)(size >> 16);
   head[7] = (unsigned char)(size >> 24);
   return fwrite(head, 1, 8, f) == 8 && fwrite(data, 1, size, f) == size;
}

static int write_unif(const char *name)
{
   static const unsigned char head[32] = { 'U', 'N', 'I', 'F', 7 };
   static const unsigned char vertical = 1;
   char mapr[80];
   int ok;
   FILE *f = fopen(ROM_NAME, "wb");
   if (!f)
      return 0;
   sprintf(mapr, "UNL-%.70s", name);
   ok = fwrite(head, 1, sizeof(head), f) == sizeof(head)
      && unif_chunk(f, "MAPR", mapr, (unsigned long)strlen(mapr) + 1)
      && unif_chunk(f, "MIRR", &vertical, 1)
      && unif_chunk(f, "PRG0", board_rom + 16, BOARD_PRG)
      && unif_chunk(f, "CHR0", board_rom + 16 + BOARD_PRG, BOARD_CHR);
   return fclose(f) == 0 && ok;
}

static int load_board(void)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   return c.load_game(&gi);
}

/* A hash of the image's first frames, 0 if there is no such board. */
static unsigned long board_start(void)
{
   unsigned long h = 1;
   int i;
   if (!load_board())
      return 0;
   for (i = 0; i < 8; i++)
      h = (h * 31 + board_frame()) & 0xFFFFFFFFUL;
   c.unload_game();
   return h | 1;
}

/* Loads the state with one small field of the board's at a time set to
 * all ones, then to zero with only the last byte all ones. */
static void bad_board_states(const unsigned char *good, unsigned char *bad, size_t size)
{
   size_t at = 16, end, field, len;

   while (at + 5 <= size)
   {
      end = at + 5 + ((size_t)good[at + 1] | (size_t)good[at + 2] << 8
            | (size_t)good[at + 3] << 16);
      if (end > size)
         break;
      /* Chunk 16 is the board's: a name, a length and the data. */
      for (field = at + 5; good[at] == 16 && field + 8 <= end; field += 8 + len)
      {
         len = (size_t)good[field + 4] | (size_t)good[field + 5] << 8
            | (size_t)good[field + 6] << 16;
         if (len > end - field - 8)
            break;
         if (len > 8)
            continue;
         memcpy(bad, good, size);
         memset(bad + field + 8, 0xFF, len);
         c.unserialize(bad, size);
         run_frame();
         if (len < 2)
            continue;
         memcpy(bad, good, size);
         memset(bad + field + 8, 0, len - 1);
         bad[field + 7 + len] = 0xFF;
         c.unserialize(bad, size);
         run_frame();
      }
      at = end;
   }
}

/* A hash of what a reset gives from a state. Menus of multi-game boards
 * count resets, or change switches at each. */
static unsigned long reset_from(const unsigned char *state, size_t size)
{
   unsigned long h = 1;
   int i;
   c.unserialize(state, size);
   c.reset();
   for (i = 0; i < 8; i++)
      h = (h * 31 + board_frame()) & 0xFFFFFFFFUL;
   return h;
}

/* Saves after 'warm' frames. */
static int run_board_from(const char *name, int warm)
{
   unsigned long plain[BOARD_FRAMES];
   unsigned char *start, *ahead;
   size_t size;
   unsigned long reset;
   int i, diff = -1, reset_ok = 1;

   if (!load_board())
      return 0;            /* no such board */

   for (i = 0; i < warm; i++)
      run_frame();
   size  = c.serialize_size();
   start = (unsigned char *)malloc(size);
   ahead = (unsigned char *)malloc(size);
   if (start && ahead && c.serialize(start, size))
   {
      for (i = 0; i < BOARD_FRAMES; i++)
         plain[i] = board_frame();
      c.unserialize(start, size);
      for (i = 0; i < BOARD_FRAMES && diff < 0; i++)
      {
         if (board_frame() != plain[i])
            diff = i;
         c.serialize(ahead, size);
         run_frame();
         c.unserialize(ahead, size);
      }
      reset    = reset_from(start, size);
      reset_ok = reset_from(start, size) == reset
         && reset_from(start, size) == reset;
      if (warm == BOARD_FRAMES)
         bad_board_states(start, ahead, size);
   }
   else
      diff = 0;
   c.unload_game();
   free(start);
   free(ahead);
   if (diff >= 0)
      printf("board %s FAIL: frame %d differs\n", name, diff);
   if (!reset_ok)
      printf("board %s FAIL: a reset does not follow the state\n", name);
   return diff >= 0 || !reset_ok;
}

static int run_board(const char *name)
{
   unsigned long first;
   int fail = 0;

   printf("board %s\n", name);
   fflush(stdout);
   first = board_start();
   if (!first)
      return 0;
   fail |= run_board_from(name, 5);
   fail |= run_board_from(name, BOARD_FRAMES);
   if (board_start() != first)
   {
      printf("board %s FAIL: plays differently when loaded again\n", name);
      fail = 1;
   }
   return fail;
}

static int run_boards(unsigned first, unsigned last, int submappers)
{
   char name[32];
   unsigned m, i;
   int fail = 0;

   for (m = first; m <= last; m++)
   {
      unsigned long base;
      if (m == DISK_MAPPER)
         continue;
      if (!submappers)
      {
         sprintf(name, "%u", m);
         if (!write_ines(m, 0) || run_board(name))
            fail = 1;
         continue;
      }
      printf("board %u\n", m);
      fflush(stdout);
      if (!write_ines(m, 0))
         return 1;
      base = board_start();
      for (i = 1; i < 16 && base; i++)
      {
         sprintf(name, "%u.%u", m, i);
         if (!write_ines(m, i))
            return 1;
         printf("board %s\n", name);
         fflush(stdout);
         if (board_start() != base && run_board(name))
            fail = 1;
      }
   }
   return fail;
}

/* The names are the first strings of the rows of unif.c's board table. */
static int run_unif(const char *source, int count, char **names)
{
   char line[256], name[64];
   int i, table = 0, fail = 0;
   FILE *f = fopen(source, "r");

   if (!f)
   {
      fprintf(stderr, "cannot read %s\n", source);
      return 1;
   }
   while (fgets(line, sizeof(line), f))
   {
      if (strstr(line, "bmap[] ="))
         table = 1;
      else if (strstr(line, "};"))
         table = 0;
      if (!table || sscanf(line, " { \"%63[^\"]\"", name) != 1)
         continue;
      for (i = 0; i < count; i++)
         if (!strcmp(names[i], name))
            break;
      if (count && i == count)
         continue;
      if (!write_unif(name) || run_board(name))
         fail = 1;
   }
   fclose(f);
   return fail;
}

/* Finds the core's functions and starts it. */
static int load_core(void *lib)
{
   if (!load_sym(lib, "retro_set_environment", &c.set_environment)
         || !load_sym(lib, "retro_set_video_refresh", &c.set_video_refresh)
         || !load_sym(lib, "retro_set_audio_sample", &c.set_audio_sample)
         || !load_sym(lib, "retro_set_audio_sample_batch", &c.set_audio_sample_batch)
         || !load_sym(lib, "retro_set_input_poll", &c.set_input_poll)
         || !load_sym(lib, "retro_set_input_state", &c.set_input_state)
         || !load_sym(lib, "retro_init", &c.init)
         || !load_sym(lib, "retro_deinit", &c.deinit)
         || !load_sym(lib, "retro_load_game", &c.load_game)
         || !load_sym(lib, "retro_unload_game", &c.unload_game)
         || !load_sym(lib, "retro_run", &c.run)
         || !load_sym(lib, "retro_reset", &c.reset)
         || !load_sym(lib, "retro_get_memory_data", &c.get_memory_data)
         || !load_sym(lib, "retro_serialize_size", &c.serialize_size)
         || !load_sym(lib, "retro_serialize", &c.serialize)
         || !load_sym(lib, "retro_unserialize", &c.unserialize))
      return 0;

   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);
   return 1;
}

/* Every mapper after others, against a core of its own. */
#define AFTER_MAPPERS 768
#define AFTER_GAMES   (AFTER_MAPPERS * NUM_KINDS)

static int run_after(const char *path, int orders)
{
   static const char *const kinds[NUM_KINDS] = {
      "with PRG RAM", "without PRG RAM", "with CHR RAM" };
   static unsigned long alone[AFTER_GAMES];
   static unsigned short list[AFTER_GAMES];
   static unsigned char failed[AFTER_GAMES];
   unsigned long seed = 1;
   unsigned g, n, count = 0;
   void *lib;
   int fail = 0;

   for (g = 0; g < AFTER_GAMES; g++)
   {
      if (g / NUM_KINDS == DISK_MAPPER)
         continue;
      if (!write_ines_kind(g / NUM_KINDS, 0, g % NUM_KINDS)
            || !(lib = LIB_OPEN(path)) || !load_core(lib))
         return 1;
      if ((alone[g] = board_start()))
         list[count++] = (unsigned short)g;
      c.deinit();
      LIB_CLOSE(lib);
   }
   if (!count || !(lib = LIB_OPEN(path)) || !load_core(lib))
      return 1;
   while (orders--)
   {
      int before = -1;
      for (n = count; n > 1; n--)
      {
         unsigned short swap = list[n - 1];
         seed        = (seed * 1103515245UL + 12345UL) & 0x7FFFFFFFUL;
         g           = (unsigned)((seed >> 8) % n);
         list[n - 1] = list[g];
         list[g]     = swap;
      }
      for (n = 0; n < count; n++)
      {
         g = list[n];
         if (!write_ines_kind(g / NUM_KINDS, 0, g % NUM_KINDS))
            return 1;
         if (board_start() != alone[g] && !failed[g])
         {
            printf("board %u %s FAIL: plays differently after board %d %s\n",
                  g / NUM_KINDS, kinds[g % NUM_KINDS], before / NUM_KINDS,
                  before < 0 ? "" : kinds[before % NUM_KINDS]);
            fflush(stdout);
            failed[g] = 1;
            fail      = 1;
         }
         before = (int)g;
      }
   }
   printf("after: %u games\n", count);
   c.deinit();
   return fail;
}

int main(int argc, char **argv)
{
   void *lib;
   unsigned n, q;
   int i, boards, fail = 0;

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s core [case ...]\n", argv[0]);
      return 2;
   }
   if (argc > 2 && !strcmp(argv[2], "after"))
   {
      quality = "Low";
      build_boards();
      fail = run_after(argv[1], argc > 3 ? atoi(argv[3]) : 8);
      remove(ROM_NAME);
      printf(fail ? "FAIL\n" : "PASS\n");
      return fail;
   }
   boards = argc > 2 && (!strcmp(argv[2], "boards")
         || !strcmp(argv[2], "submappers")
         || (argc > 3 && !strcmp(argv[2], "unif")));
   for (i = 2; i < argc && !boards; i++)
   {
      for (n = 0; n < NUM_CASES; n++)
         if (!strcmp(argv[i], cases[n].name))
            break;
      if (n == NUM_CASES)
      {
         fprintf(stderr, "unknown case %s\n", argv[i]);
         return 2;
      }
   }

   lib = LIB_OPEN(argv[1]);
   if (!lib)
   {
      fprintf(stderr, "cannot load %s\n", argv[1]);
      return 1;
   }
   if (!load_core(lib))
      return 1;

   if (boards)
   {
      quality = "Low";
      build_boards();
      if (argv[2][0] == 'u')
         fail = run_unif(argv[3], argc - 4, argv + 4);
      else
         fail = run_boards(argc > 3 ? (unsigned)atoi(argv[3]) : 0,
               argc > 4 ? (unsigned)atoi(argv[4]) :
               argc > 3 ? (unsigned)atoi(argv[3]) : 767, argv[2][0] == 's');
      remove(ROM_NAME);
   }
   for (q = 0; q < 2 && !boards; q++)
   {
      quality = q ? "Very High" : "Low";
      printf("Sound quality: %s\n", quality);
      for (n = 0; n < NUM_CASES; n++)
      {
         if (argc > 2)
         {
            for (i = 2; i < argc; i++)
               if (!strcmp(argv[i], cases[n].name))
                  break;
            if (i == argc)
               continue;
         }
         if (run_case(n))
            fail = 1;
      }
   }

   c.deinit();
   printf("%s\n", fail ? "FAIL" : "PASS");
   return fail;
}
