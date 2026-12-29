/* States that load on any machine, with generated images (no external
 * ROMs):
 *
 *   latch     a 16-bit register is stored low byte first (mapper 81)
 *   slots     the FM sound's state is in entries of one size with their low
 *             bytes first, whatever the machine (mapper 85)
 *   oldslots  a state that has the FM sound's slots as 64-bit builds saved
 *             them before, or as 32-bit ones did before version 9901, goes on
 *             with their notes
 *   smallchr  2 KiB of memory used as pattern tables repeats in them
 *             (mapper 218, which uses the nametables)
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/state_portable.c -o state_portable -ldl
 *   ./state_portable ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/state_portable.c -o state_portable.exe
 *   ./state_portable.exe ./fceumm_libretro.dll
 *
 * A big-endian build is checked the same way, with the core and this built
 * by, for example, "powerpc-linux-gnu-gcc" and run by qemu-ppc-static.
 * No -DMSB_FIRST: the core finds the byte order itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"

#ifdef _WIN32
#include <windows.h>
#define LIB_OPEN(p)    ((void *)LoadLibraryA(p))
#define LIB_SYM(h, s)  ((void *)GetProcAddress((HMODULE)(h), (s)))
#else
#include <dlfcn.h>
#define LIB_OPEN(p)    dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define LIB_SYM(h, s)  dlsym((h), (s))
#endif

#define ROM_NAME    "state_portable_test.nes"
#define SLOTS       12
#define OLD_WORDS_64 34
#define OLD_WORDS_32 31

/* ---- frontend ---- */

static unsigned long picture[240][256];
static int sound_peak;
static int pixel_bytes = 2;

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned x, y;
   if (!data)
      return;
   for (y = 0; y < h && y < 240; y++)
      for (x = 0; x < w && x < 256; x++)
      {
         const char *p = (const char *)data + y * pitch + x * pixel_bytes;
         picture[y][x] = pixel_bytes == 4 ? *(const unsigned int *)p
               : *(const unsigned short *)p;
      }
}

static size_t audio_batch_cb(const int16_t *d, size_t frames)
{
   size_t i;
   for (i = 2; i < frames * 2; i++)
      if (abs(d[i] - d[i - 2]) > sound_peak)
         sound_peak = abs(d[i] - d[i - 2]);
   return frames;
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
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
      default:
         return false;
   }
}

/* ---- generated content ---- */

/* 32 KiB PRG, 8 KiB CHR. The code runs at $E000, in the last 8 KiB. */
static unsigned char prg[0x8000];
static unsigned at;

static void op1(unsigned a)             { prg[at++] = (unsigned char)a; }
static void op2(unsigned a, unsigned b) { op1(a); op1(b); }
static void op3(unsigned a, unsigned w) { op1(a); op2(w & 0xFF, w >> 8); }
static void store(unsigned v, unsigned addr) { op2(0xA9, v); op3(0x8D, addr); }

static void begin_code(void)
{
   memset(prg, 0, sizeof(prg));
   at = 0x6000;
   op2(0x78, 0xD8);                     /* sei cld       */
   op3(0xA2, 0x9AFF);                   /* ldx #$FF txs  */
}

static int write_rom(int mapper)
{
   static unsigned char chr[0x2000];
   unsigned char hdr[16];
   FILE *f;
   prg[0x7FFA] = 0xF0;                  /* NMI, IRQ: rti at $FFF0 */
   prg[0x7FFB] = 0xFF;
   prg[0x7FFC] = 0x00;
   prg[0x7FFD] = 0xE0;
   prg[0x7FFE] = 0xF0;
   prg[0x7FFF] = 0xFF;
   prg[0x7FF0] = 0x40;
   memset(hdr, 0, sizeof(hdr));
   memcpy(hdr, "NES\x1A", 4);
   hdr[4] = 2;
   hdr[5] = 1;
   hdr[6] = (unsigned char)((mapper & 15) << 4 | 1);
   hdr[7] = (unsigned char)(mapper & 0xF0);
   f = fopen(ROM_NAME, "wb");
   if (!f)
      return 0;
   fwrite(hdr, 1, sizeof(hdr), f);
   fwrite(prg, 1, sizeof(prg), f);
   fwrite(chr, 1, sizeof(chr), f);
   return fclose(f) == 0;
}

static void halt(void) { op3(0x4C, 0x8000 + at); }

/* ---- core ---- */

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
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
} core_t;

static core_t c;
static unsigned char *state;
static size_t state_size;

static int load_sym(void *lib, const char *name, void *dst)
{
   void *p = LIB_SYM(lib, name);
   if (!p)
   {
      fprintf(stderr, "missing %s\n", name);
      return 0;
   }
   memcpy(dst, &p, sizeof(p));
   return 1;
}

static void run_frames(int n)
{
   while (n-- > 0)
      c.run();
}

/* Load the image, run it and save its state. */
static int start_game(int mapper, int frames)
{
   struct retro_game_info gi;
   if (!write_rom(mapper))
      return 0;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);
   if (!c.load_game(&gi))
   {
      printf("FAIL: load\n");
      c.deinit();
      return 0;
   }
   run_frames(frames);
   state_size = c.serialize_size();
   state      = (unsigned char *)malloc(state_size);
   return state && c.serialize(state, state_size);
}

static void stop_game(void)
{
   c.unload_game();
   c.deinit();
   free(state);
   state = NULL;
}

static unsigned long get32(const unsigned char *p)
{
   return (unsigned long)p[0] | (unsigned long)p[1] << 8
      | (unsigned long)p[2] << 16 | (unsigned long)p[3] << 24;
}

static void put32(unsigned char *p, unsigned long v)
{
   p[0] = (unsigned char)v;
   p[1] = (unsigned char)(v >> 8);
   p[2] = (unsigned char)(v >> 16);
   p[3] = (unsigned char)(v >> 24);
}

/* An entry of the board, by name and, unless 0, size. Returns where its
 * name is; `block` is where the block holding it has its size. */
static unsigned char *find_entry(const char *name, unsigned long size,
      unsigned char **block)
{
   size_t q = 16;
   while (q + 5 <= state_size)
   {
      size_t end = q + 5 + get32(state + q + 1);
      size_t p   = q + 5;
      if (state[q] == 0x10)
         for (; p + 8 <= end; p += 8 + get32(state + p + 4))
            if (!memcmp(state + p, name, 4) && (!size
                     || get32(state + p + 4) == size))
            {
               *block = state + q + 1;
               return state + p;
            }
      q = end;
   }
   return NULL;
}

/* ---- cases ---- */

static int test_latch(void)
{
   unsigned char *e, *block;
   int bad = 1;
   begin_code();
   op3(0x8D, 0xB9A5);
   halt();
   if (start_game(81, 10))
   {
      e   = find_entry("ADDR", 2, &block);
      bad = !e || e[8] != 0xA5 || e[9] != 0xB9;
      if (bad)
         printf("FAIL: latch: $B9A5 is not stored as A5 B9\n");
   }
   stop_game();
   return bad;
}

/* Two channels of FM sound with a slow attack and a long release. */
static void fm_code(void)
{
   static const unsigned char regs[][2] = {
      { 0x00, 0x21 }, { 0x01, 0x21 }, { 0x02, 0x08 }, { 0x03, 0x0F },
      { 0x04, 0x42 }, { 0x05, 0x31 }, { 0x06, 0x24 }, { 0x07, 0x13 },
      { 0x30, 0x02 }, { 0x31, 0x30 }, { 0x10, 0x80 }, { 0x11, 0x43 },
      { 0x20, 0x17 }, { 0x21, 0x19 } };
   unsigned i;
   begin_code();
   for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
   {
      store(regs[i][0], 0x9010);
      op2(0xEA, 0xEA);
      store(regs[i][1], 0x9030);
      op2(0xA0, 0x10);                  /* ldy #16       */
      op3(0x88, 0xFDD0);                /* dey  bne -3   */
   }
   halt();
}

static int test_slots(void)
{
   unsigned char *e, *block;
   int i, bad = 1;
   fm_code();
   if (start_game(85, 10))
   {
      e   = find_entry("FMPH", SLOTS * 4, &block);
      bad = !e || find_entry("SLOT", 0, &block);
      for (i = 0; i < SLOTS && !bad; i++)
         bad = get32(e + 8 + i * 4) >= 0x80000UL;
      for (i = 0; i < 4 && !bad; i++)   /* those of two channels go on */
         bad = !get32(e + 8 + i * 4);
      if (bad)
         printf("FAIL: slots: they depend on the machine\n");
   }
   stop_game();
   return bad;
}

/* How loud it goes on, by the largest step from one sample to the next. */
static int peak_after_load(size_t size)
{
   run_frames(25);
   if (!c.unserialize(state, size))
      return -1;
   sound_peak = 0;
   run_frames(30);
   return sound_peak;
}

/* Puts the slots of an old state, all in one mode and as loud as they can be, in the
 * place of what there is now. Those of the first two channels are at some phase.
 * Returns the size of the state. */
static size_t make_old(unsigned words, unsigned long mode)
{
   static const char names[][5] = { "SOFF", "FMCN", "FMLA", "FMPO", "FMCL", "FMVI",
      "FMTR", "FMPH", "FMOU", "FMST", "FMLE", "FMTE" };
   unsigned const phase = words == OLD_WORDS_64 ? 20 : 18;
   size_t size = state_size;
   unsigned i;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      unsigned char *block, *e = find_entry(names[i], 0, &block);
      unsigned long old, now;
      if (!e)
         return 0;
      old = 8 + get32(e + 4);
      now = strcmp(names[i], "FMPH") ? 0 : 8 + SLOTS * 4 * (unsigned long)words;
      memmove(e + now, e + old, state + size - (e + old));
      put32(block, get32(block) + now - old);
      put32(state + 4, get32(state + 4) + now - old);
      size       = size + now - old;
      state_size = size;
      if (now)
      {
         unsigned k;
         memcpy(e, "SLOT", 4);
         put32(e + 4, now - 8);
         memset(e + 8, 0, now - 8);
         for (k = 0; k < SLOTS; k++)
         {
            unsigned char *slot = e + 8 + k * words * 4;
            put32(slot + phase * 4, 0x1000UL * (k + 1));
            put32(slot + (phase + 9) * 4, mode);
         }
      }
   }
   put32(state + 8, words == OLD_WORDS_64 ? 9901 : 9900);
   return size;
}

static int test_oldslots(void)
{
   static const unsigned words[2] = { OLD_WORDS_64, OLD_WORDS_32 };
   static const unsigned short one = 1;
   int i, bad = 0;
   /* Such builds stored words their own way, which is left to little-endian. */
   if (!*(const unsigned char *)&one)
      return 0;
   for (i = 0; i < 4 && !bad; i++)
   {
      int const held = !(i & 1);        /* or finished */
      int peak = -1;
      fm_code();
      bad = 1;
      if (start_game(85, 10))
      {
         unsigned char *larger = (unsigned char *)realloc(state, state_size + 4096);
         if (larger)
         {
            size_t size;
            state = larger;
            size  = make_old(words[i >> 1], held ? 3 : 6);
            if (size)
               peak = peak_after_load(size);
            bad = held ? peak < 20000 : peak < 0 || peak > 5000;
         }
      }
      stop_game();
   }
   if (bad)
      printf("FAIL: oldslots: the sound does not go on\n");
   return bad;
}

static int test_smallchr(void)
{
   unsigned i;
   int x, y, bad = 1, flat = 1;
   begin_code();
   store(0x3F, 0x2006);
   store(0x00, 0x2006);
   for (i = 0; i < 4; i++)
      store(0x0F + i * 0x11, 0x2007);
   store(0x21, 0x2006);                 /* tile $10 is at $2100 */
   store(0x00, 0x2006);
   for (i = 0; i < 16; i++)
      store(0x35 + i * 7, 0x2007);
   store(0x22, 0x2006);                 /* row 20, columns 4 and 5 */
   store(0x84, 0x2006);
   store(0x10, 0x2007);
   store(0x90, 0x2007);
   store(0x00, 0x2005);
   store(0x00, 0x2005);
   store(0x0A, 0x2001);
   halt();
   if (start_game(218, 10))
   {
      bad = 0;
      for (y = 160; y < 168; y++)
         for (x = 32; x < 40; x++)
         {
            if (picture[y][x] != picture[y][x + 8])
               bad = 1;
            if (picture[y][x] != picture[160][32])
               flat = 0;
         }
      bad |= flat;
   }
   if (bad)
      printf("FAIL: smallchr: tiles $10 and $90 differ\n");
   stop_game();
   return bad;
}

int main(int argc, char **argv)
{
   void *lib;
   int fail = 0;

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s core\n", argv[0]);
      return 2;
   }
   lib = LIB_OPEN(argv[1]);
   if (!lib)
   {
      fprintf(stderr, "cannot load %s\n", argv[1]);
      return 1;
   }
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
         || !load_sym(lib, "retro_serialize_size", &c.serialize_size)
         || !load_sym(lib, "retro_serialize", &c.serialize)
         || !load_sym(lib, "retro_unserialize", &c.unserialize))
      return 1;

   fail += test_latch();
   fail += test_slots();
   fail += test_oldslots();
   fail += test_smallchr();
   remove(ROM_NAME);
   printf("%s\n", fail ? "FAIL" : "PASS");
   return fail != 0;
}
