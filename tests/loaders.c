/* What the loaders make of files, all generated here:
 *  - malformed files are refused or run, but never crash;
 *  - a file that is refused leaves nothing for the next one;
 *  - a ROM smaller than a bank repeats in it;
 *  - a file the frontend has in memory plays as the one on disk does;
 *  - a file's name tells its region, and the folder's does not;
 *  - a game does not start with the last one's save;
 *  - an NSF plays the same under run-ahead and when it is loaded again,
 *    with each of the sound chips.
 * An address sanitizer build shows the most.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/loaders.c -o loaders -ldl
 *   ./loaders ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/loaders.c -o loaders.exe
 *   ./loaders.exe ./fceumm_libretro.dll */
#define main runahead_main
#include "runahead_state.c"
#undef main

static unsigned char file[0x80000];
static size_t file_size;
static int failed;

static void check(int ok, const char *what)
{
   printf("%-44s %s\n", what, ok ? "PASS" : "FAIL");
   fflush(stdout);
   if (!ok)
      failed = 1;
}

static int load_file(void)
{
   struct retro_game_info gi;
   if (!write_file(ROM_NAME, file, file_size))
      return 0;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   return c.load_game(&gi);
}

/* Loads it, runs it for a while if it is accepted, and unloads it. */
static int try_file(void)
{
   int i;
   if (!load_file())
      return 0;
   for (i = 0; i < 4; i++)
      run_frame();
   c.unload_game();
   return 1;
}

static unsigned char ram(unsigned addr)
{
   return ((const unsigned char *)c.get_memory_data(RETRO_MEMORY_SYSTEM_RAM))[addr];
}

static void put(const void *data, size_t size)
{
   memmove(file + file_size, data, size);
   file_size += size;
}

static void chunk(const char *id, const void *data, unsigned long size)
{
   unsigned char head[8];
   memcpy(head, id, 4);
   head[4] = (unsigned char)size;
   head[5] = (unsigned char)(size >> 8);
   head[6] = (unsigned char)(size >> 16);
   head[7] = 0;
   put(head, 8);
   put(data, size);
}

static void unif_start(void)
{
   memset(file, 0, 32);
   memcpy(file, "UNIF\x07", 5);
   file_size = 32;
}

/* An endless loop at $F800 that copies $7000 to $20, counts in $21 and
 * copies the first byte of the second pattern table to $22. */
static void small_program(unsigned char *bank, size_t size)
{
   static const unsigned char code[] = {
      0xAD, 0x00, 0x70, 0x85, 0x20, 0xE6, 0x21,
      0xA9, 0x10, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20,
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x22,
      0x4C, 0x00, 0xF8
   };
   memset(bank, 0xEA, size);
   memcpy(bank + size - 0x800, code, sizeof(code));
   bank[size - 3] = 0xF8;
   bank[size - 4] = 0x00;
}

static void test_unif(void)
{
   static unsigned char bank[0x4000];
   int i;

   small_program(bank, sizeof(bank));
   unif_start();
   chunk("MAPR", "NES-NROM-128", 13);
   chunk("PRG0", bank, sizeof(bank));
   check(try_file(), "UNIF: a board");

   unif_start();
   chunk("PRG0", bank, sizeof(bank));
   check(!try_file(), "UNIF: no board name, after one that had");

   unif_start();
   chunk("MAPR", "NES-NROM-128", 13);
   for (i = 0; i < 40; i++)
      chunk("PRG0", bank + sizeof(bank) - 0x800, 0x800);
   for (i = 0; i < 40; i++)
      chunk("CHR0", bank, 0x400);
   check(load_file(), "UNIF: the same chip many times");
   for (i = 0; i < 4; i++)
      run_frame();
   check(ram(0x21) != 0, "UNIF: a 2 KiB chip repeats");
   check(ram(0x22) == bank[0], "UNIF: and one of 1 KiB of CHR");
   c.unload_game();

   unif_start();
   chunk("MAPR", "NES-NROM-128", 13);
   chunk("PRG0", bank, sizeof(bank));
   file_size -= 0x100;
   check(!try_file(), "UNIF: a chip that is cut off");
}

static void test_ines(void)
{
   memset(file, 0, 16);
   memcpy(file, "NES\x1A\x01\x01", 6);
   memset(file + 16, 0xA5, 512);
   small_program(file + 16 + 512, 0x4000);
   memset(file + 16 + 512 + 0x4000, 0, 0x2000);
   file_size = 16 + 512 + 0x4000 + 0x2000;
   file[6]   = 0xF4;       /* with a trainer, mapper 767 */
   file[7]   = 0xF8;
   file[8]   = 0x02;
   check(!try_file(), "iNES: an unknown mapper with a trainer");

   small_program(file + 16, 0x4000);
   memset(file + 6, 0, 10);
   file_size = 16 + 0x4000 + 0x2000;
   if (load_file())
   {
      run_frame();
      run_frame();
      run_frame();
      check(ram(0x20) != 0xA5 && ram(0x21), "iNES: that trainer is gone");
      c.unload_game();
   }
   else
      check(0, "iNES: that trainer is gone");

   /* 2^11 bytes of PRG, 2^10 of CHR */
   file[4] = 11 << 2;
   file[5] = 10 << 2;
   file[7] = 0x08;
   file[9] = 0xFF;
   small_program(file + 16, 0x800);
   file_size = 16 + 0x800 + 0x400;
   if (load_file())
   {
      run_frame();
      run_frame();
      run_frame();
      check(ram(0x21) != 0, "iNES: a 2 KiB ROM repeats");
      c.unload_game();
   }
   else
      check(0, "iNES: a 2 KiB ROM repeats");

   /* 80 KiB of PRG on an MMC1: only the last 16 have the program */
   memset(file + 4, 0, 12);
   file[4] = 5;
   file[5] = 1;
   file[6] = 0x10;
   memset(file + 16, 0, 5 * 0x4000);
   small_program(file + 16 + 4 * 0x4000, 0x4000);
   memset(file + 16 + 5 * 0x4000, 0, 0x2000);
   file_size = 16 + 5 * 0x4000 + 0x2000;
   if (load_file())
   {
      unsigned char count;
      run_frame();
      run_frame();
      count = ram(0x21);
      run_frame();
      check(ram(0x21) != count, "iNES: the last bank of 80 KiB is the last");
      c.unload_game();
   }
   else
      check(0, "iNES: the last bank of 80 KiB is the last");
}

/* The same frames from the disk and from memory. */
static void test_memory(const char *what)
{
   struct retro_game_info gi;
   unsigned long frames[2];
   int from, i;

   memset(&gi, 0, sizeof(gi));
   frames[0] = frames[1] = 0;
   for (from = 0; from < 2; from++)
   {
      if (from)
      {
         gi.path = "not there.nes";
         gi.data = file;
         gi.size = file_size;
      }
      if (from ? !c.load_game(&gi) : !load_file())
         break;
      for (i = 0; i < 10; i++)
      {
         run_frame();
         frames[from] = (frames[from] * 31 + frame_hash) & 0xFFFFFFFFUL;
      }
      c.unload_game();
   }
   check(from == 2 && frames[0] == frames[1], what);
}

static void test_names(void *lib)
{
   static const struct
   {
      const char *path;
      unsigned region;
   } names[] = {
      { "roms (USA)/a game (Europe).nes",    RETRO_REGION_PAL },
      { "roms (Europe)/a game (USA).nes",    RETRO_REGION_NTSC },
      { "roms (E)/games.zip#a game (U).nes", RETRO_REGION_NTSC }
   };
   struct retro_game_info gi;
   unsigned (*get_region)(void);
   unsigned i;

   if (!load_sym(lib, "retro_get_region", &get_region))
      return;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      int ok;
      memset(&gi, 0, sizeof(gi));
      gi.path = names[i].path;
      gi.data = file;
      gi.size = file_size;
      ok      = c.load_game(&gi);
      if (ok)
      {
         ok = get_region() == names[i].region;
         c.unload_game();
      }
      check(ok, names[i].path);
   }
}

static void test_files(void *lib)
{
   static unsigned char bank[0x4000];
   unsigned i;

   small_program(bank, sizeof(bank));
   memset(file, 0, 16);
   memcpy(file, "NES\x1A\x01\x01", 6);
   file_size = 16;
   put(bank, sizeof(bank));
   for (i = 0; i < 0x2000; i++)
      file[file_size++] = (unsigned char)(i * 7 + (i >> 5));
   test_memory("iNES: from memory as from the disk");
   test_names(lib);

   unif_start();
   chunk("MAPR", "NES-NROM-256", 13);
   chunk("CHR1", file + 0x1000, 0x1000);
   chunk("PRG1", bank, sizeof(bank));
   chunk("CHR0", file + 0x2000, 0x1000);
   chunk("PRG0", bank, sizeof(bank));
   test_memory("UNIF: from memory as from the disk");
}

static void test_saves(void *lib)
{
   static const unsigned mappers[] = {
      1, 4, 5, 16, 19, 80, 85, 157, 159, 164, 529, 558, 636
   };
   size_t (*memory_size)(unsigned);
   unsigned i;
   char what[64];

   if (!load_sym(lib, "retro_get_memory_size", &memory_size))
      return;
   build_boards();
   for (i = 0; i < sizeof(mappers) / sizeof(mappers[0]); i++)
   {
      size_t n, size = 0;
      int pass, clean = 1;
      write_ines(mappers[i], 0);
      board_rom[6] |= 0x02;   /* battery */
      board_rom[10] = 0x70;
      memcpy(file, board_rom, file_size = sizeof(board_rom));
      for (pass = 0; pass < 2; pass++)
      {
         unsigned char *save;
         if (!load_file())
         {
            clean = 0;
            break;
         }
         save = (unsigned char *)c.get_memory_data(RETRO_MEMORY_SAVE_RAM);
         size = save ? memory_size(RETRO_MEMORY_SAVE_RAM) : 0;
         for (n = 0; n < size; n++)
         {
            if (pass && save[n] == 0x5C)
               clean = 0;
            save[n] = 0x5C;
         }
         c.unload_game();
      }
      sprintf(what, "save: mapper %u starts without one", mappers[i]);
      check(clean, what);
   }
}

/* The play routine counts, and writes the count to a chip's registers
 * and to the bank at $9000. */
static void build_nsf(unsigned chip)
{
   static const unsigned short regs[] = {
      0x4002, 0x4006, 0x400A, 0x9000, 0x9001, 0xA000, 0xB000, 0xB001,
      0x9010, 0x9030, 0x4040, 0x4082, 0x4086, 0x5002, 0x5011, 0xF800,
      0x4800, 0xC000, 0xE000, 0x5FF9, 0x6000
   };
   unsigned char *p = file + 0x80;
   unsigned i, n = 0;

   memset(file, 0, 0x80 + 0x8000);
   memcpy(file, "NESM\x1A\x01\x02\x01", 8);
   file[0x09] = 0x80;      /* load at $8000, init and play in $8000 */
   file[0x0B] = 0x80;
   file[0x0C] = 0x10;
   file[0x0D] = 0x80;
   for (i = 0; i < 8; i++)
      file[0x70 + i] = (unsigned char)i;
   file[0x7B] = (unsigned char)chip;
   for (i = 0x1000; i < 0x8000; i++)
      p[i] = (unsigned char)(i * 7 + (i >> 8));
   p[0x00] = 0xA9;         /* init: LDA #$0F, STA $4015, STA $4008, RTS */
   p[0x01] = 0x0F;
   p[0x02] = 0x8D;
   p[0x03] = 0x15;
   p[0x04] = 0x40;
   p[0x05] = 0x8D;
   p[0x06] = 0x08;
   p[0x07] = 0x40;
   p[0x08] = 0x60;
   n = 0x10;
   p[n++] = 0xE6;          /* play: INC $20, LDA $20, ADC $9123 */
   p[n++] = 0x20;
   p[n++] = 0xA5;
   p[n++] = 0x20;
   p[n++] = 0x6D;
   p[n++] = 0x23;
   p[n++] = 0x91;
   for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
   {
      p[n++] = 0x8D;
      p[n++] = (unsigned char)(regs[i] & 0xFF);
      p[n++] = (unsigned char)(regs[i] >> 8);
   }
   p[n++]    = 0x60;
   file_size = 0x80 + 0x8000;
}

static void test_nsf(unsigned chip, const char *name)
{
   unsigned long plain[40], again = 0;
   unsigned char *start = NULL, *ahead = NULL;
   char what[64];
   size_t size;
   int i, same = 1;

   build_nsf(chip);
   sprintf(what, "NSF: %s", name);
   if (!load_file())
   {
      check(0, what);
      return;
   }
   for (i = 0; i < 20; i++)
      run_frame();
   size  = c.serialize_size();
   start = (unsigned char *)malloc(size);
   ahead = (unsigned char *)malloc(size);
   same  = start && ahead && c.serialize(start, size);
   for (i = 0; i < 40; i++)
      plain[i] = run_frame();
   same = same && ram(0x20);
   c.unserialize(start, size);
   for (i = 0; i < 40 && same; i++)
   {
      same = run_frame() == plain[i] && c.serialize(ahead, size);
      run_frame();
      c.unserialize(ahead, size);
   }
   bad_board_states(start, ahead, size);
   c.unload_game();
   if (load_file())
   {
      for (i = 0; i < 20; i++)
         run_frame();
      again = run_frame();
      c.unload_game();
   }
   free(start);
   free(ahead);
   check(same && again == plain[0], what);
}

int main(int argc, char **argv)
{
   static const char *const chips[] = {
      "VRC6", "VRC7", "disk system", "MMC5", "N163", "5B"
   };
   void *lib;
   unsigned i, q;

   if (argc != 2 || !(lib = LIB_OPEN(argv[1])) || !load_core(lib))
   {
      fprintf(stderr, "usage: %s core\n", argv[0]);
      return 1;
   }
   for (q = 0; q < 2; q++)
   {
      quality = q ? "Very High" : "Low";
      printf("Sound quality: %s\n", quality);
      if (!q)
      {
         test_unif();
         test_ines();
         test_files(lib);
         test_saves(lib);
      }
      test_nsf(0, "no chip");
      for (i = 0; i < 6; i++)
         test_nsf(1u << i, chips[i]);
   }
   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", failed ? "FAIL" : "PASS");
   return failed;
}
