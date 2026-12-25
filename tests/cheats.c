/* Cheat codes, the memory map and disk sides, with generated images (no
 * external ROMs).
 *
 * The image copies what it reads from ROM and RAM to zero page, where
 * each case looks for what its codes should give: codes joined in one
 * string, several on one address for different banks, switched off ones,
 * and codes on a board that sets its read handlers as it plays and when
 * a state is loaded. The next game must start with none of them, and
 * with no memory of the last one in its map.
 *
 * The disk case writes its own disksys.rom to the current directory, and
 * is skipped if there already is one.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/cheats.c -o cheats -ldl
 *   ./cheats ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/cheats.c -o cheats.exe
 *   ./cheats.exe ./fceumm_libretro.dll */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "libretro.h"

#ifdef _WIN32
#include <windows.h>
#define LIB_OPEN(p)    ((void *)LoadLibraryA(p))
#else
#include <dlfcn.h>
#define LIB_OPEN(p)    dlopen((p), RTLD_NOW | RTLD_LOCAL)
#endif

#define ROM_NAME     "cheats_test.nes"
#define DISK_NAME    "cheats_test.fds"
#define BIOS_NAME    "disksys.rom"

/* ---- frontend ---- */

static int failed;
static int button = -1;
static int wram_mapped;
static char message[256];

static void check(int ok, const char *what)
{
   printf("%-52s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      failed = 1;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   (void)data; (void)w; (void)h; (void)pitch;
}

static void audio_cb(int16_t l, int16_t r)
{
   (void)l; (void)r;
}

static size_t audio_batch_cb(const int16_t *d, size_t frames)
{
   (void)d;
   return frames;
}

static void input_poll_cb(void) { }

static int16_t input_state_cb(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   (void)idx;
   return port == 0 && dev == RETRO_DEVICE_JOYPAD && (int)id == button;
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
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_MESSAGE:
         strncpy(message, ((const struct retro_message *)data)->msg,
               sizeof(message) - 1);
         return true;
      case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
      {
         const struct retro_memory_map *map = (const struct retro_memory_map *)data;
         unsigned i;
         wram_mapped = 0;
         for (i = 0; i < map->num_descriptors; i++)
            if (map->descriptors[i].ptr && map->descriptors[i].start == 0x6000)
               wram_mapped = 1;
         return true;
      }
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

/* Two banks of 16 KiB. $8000 reads $40 in the first and $41 in the
 * second, and $C123 $55 in both. From RAM, where no bank switch can move
 * it, the program keeps copying the first to $10, the second to $11,
 * $C123 to $12 and $14 to $13. */
static int write_rom(unsigned mapper)
{
   static unsigned char rom[16 + 0x8000];
   static const unsigned char boot[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A,             /* sei; cld; stack */
      0xA9, 0x00, 0x85, 0x14, 0x85, 0x15,
      0xA2, 0x3F,
      0xBD, 0x80, 0xFF, 0x9D, 0x00, 0x03,       /* copy to $0300 */
      0xCA, 0x10, 0xF7,
      0x4C, 0x00, 0x03 };
   static const unsigned char loop[] = {
      0xA9, 0x00, 0x8D, 0x01, 0x81,             /* first bank */
      0xAD, 0x00, 0x80, 0x85, 0x10,
      0xA9, 0x01, 0x8D, 0x03, 0x81,             /* second bank */
      0xAD, 0x00, 0x80, 0x85, 0x11,
      0xAD, 0x23, 0xC1, 0x85, 0x12,
      0xA5, 0x14, 0x85, 0x13,
      0x4C, 0x00, 0x03 };
   unsigned bank;

   memset(rom, 0xFF, sizeof(rom));
   memset(rom, 0, 16);
   memcpy(rom, "NES\x1A\x02", 5);
   rom[6] = (unsigned char)(mapper << 4 | 1);
   rom[7] = (unsigned char)((mapper & 0xF0) | 0x08);
   rom[8] = (unsigned char)(mapper >> 8);
   if (mapper == 1)
      rom[10] = 0x07;                           /* 8 KiB of PRG RAM */
   rom[11] = 0x07;
   for (bank = 0; bank < 2; bank++)
   {
      unsigned char *p = rom + 16 + bank * 0x4000;
      p[0]      = (unsigned char)(0x40 + bank);
      p[0x0123] = 0x55;
      memcpy(p + 0x3F00, boot, sizeof(boot));
      memcpy(p + 0x3F80, loop, sizeof(loop));
      p[0x3FFA] = p[0x3FFC] = p[0x3FFE] = 0x00;
      p[0x3FFB] = p[0x3FFD] = p[0x3FFF] = 0xFF;
   }
   return write_file(ROM_NAME, rom, sizeof(rom));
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
   void (*cheat_reset)(void);
   void (*cheat_set)(unsigned, bool, const char *);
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
         && load_sym(lib, "retro_reset", &c.reset)
         && load_sym(lib, "retro_get_memory_data", &c.get_memory_data)
         && load_sym(lib, "retro_serialize_size", &c.serialize_size)
         && load_sym(lib, "retro_serialize", &c.serialize)
         && load_sym(lib, "retro_unserialize", &c.unserialize)
         && load_sym(lib, "retro_cheat_reset", &c.cheat_reset)
         && load_sym(lib, "retro_cheat_set", &c.cheat_set);
}

static int load_game(const char *path)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = path;
   return c.load_game(&gi);
}

static void run(int frames)
{
   while (frames--)
      c.run();
}

static unsigned ram(unsigned addr)
{
   return ((const unsigned char *)c.get_memory_data(RETRO_MEMORY_SYSTEM_RAM))[addr];
}

/* Applies one string to a running game, after which $10-$13 are read. */
static void apply(const char *codes)
{
   c.cheat_reset();
   c.cheat_set(0, true, codes);
   run(3);
}

static void test_codes(void)
{
   char many[2000];
   int i;

   if (!write_rom(2) || !load_game(ROM_NAME))
   {
      check(0, "load");
      return;
   }
   run(5);
   check(ram(0x10) == 0x40 && ram(0x11) == 0x41 && ram(0x12) == 0x55
         && ram(0x13) == 0, "no codes");
   apply("C123:99");
   check(ram(0x12) == 0x99, "one code");
   apply("0014:77+C123:99");
   check(ram(0x13) == 0x77 && ram(0x12) == 0x99, "a ROM code after a RAM code");
   apply("8000?40:AA+8000?41:BB");
   check(ram(0x10) == 0xAA && ram(0x11) == 0xBB, "one address in two banks");
   apply("8000?42:AA");
   check(ram(0x10) == 0x40 && ram(0x11) == 0x41, "a code for another bank");

   for (i = 0; i < 200; i++)
      memcpy(many + i * 8, "0015:01+", 8);
   strcpy(many + 200 * 8, "C123:99");
   apply(many);
   check(ram(0x12) == 0x99, "the last of 201 codes");
   apply("00C12399");
   check(ram(0x12) == 0x99, "a code of eight digits");
   apply("QQQQQQQQ;C12;12345678901234567890");
   check(ram(0x10) == 0x40 && ram(0x11) == 0x41 && ram(0x12) == 0x55, "no code at all");

   c.cheat_reset();
   c.cheat_set(0, false, "C123:99");
   run(3);
   check(ram(0x12) == 0x55, "a code that is off");

   apply("C123:99");
   c.reset();
   run(5);
   check(ram(0x12) == 0x99, "codes after a reset");
   c.unload_game();
   if (load_game(ROM_NAME))
   {
      run(5);
      check(ram(0x12) == 0x55, "no codes in the next game");
      c.unload_game();
   }

   if (load_game(ROM_NAME))
   {
      run(5);
      c.cheat_set(0, true, "0014?01:77");
      run(3);
      check(ram(0x13) == 0, "a RAM code for another value");
      c.unload_game();
   }
}

/* The board sets the handlers of $C000-$FFFF at every write, and when a
 * state is loaded. */
static void test_handlers(void)
{
   void *state;
   size_t size;

   if (!write_rom(414) || !load_game(ROM_NAME))
   {
      check(0, "load");
      return;
   }
   run(5);
   size  = c.serialize_size();
   state = malloc(size);
   if (state && c.serialize(state, size))
   {
      apply("C123:99");
      check(ram(0x12) == 0x99, "a board that sets its handlers");
      c.unserialize(state, size);
      run(1);
      check(ram(0x12) == 0x99, "after a state is loaded");
      c.cheat_reset();
      run(3);
      check(ram(0x12) == 0x55, "after the codes are taken away");
   }
   free(state);
   c.unload_game();
}

static void test_map(void)
{
   if (!write_rom(1) || !load_game(ROM_NAME))
   {
      check(0, "load");
      return;
   }
   check(wram_mapped, "work RAM is in the memory map");
   c.unload_game();
   if (!write_rom(414) || !load_game(ROM_NAME))
   {
      check(0, "load");
      return;
   }
   check(!wram_mapped, "and not in that of a game without it");
   c.unload_game();
}

static void press(int id)
{
   button = id;
   run(1);
   button = -1;
   run(1);
}

static void test_disk(void)
{
   static unsigned char bios[0x2000];
   static unsigned char sides[6][65500];
   FILE *f = fopen(BIOS_NAME, "rb");
   int i;

   if (f)
   {
      fclose(f);
      printf("disk skipped: there is a %s\n", BIOS_NAME);
      return;
   }
   bios[0]      = 0x4C;                         /* jmp $E000 */
   bios[2]      = 0xE0;
   bios[0x1FFB] = bios[0x1FFD] = bios[0x1FFF] = 0xE0;
   for (i = 0; i < 6; i++)
   {
      sides[i][0] = 0x01;
      memcpy(sides[i] + 1, "*NINTENDO-HVC*", 14);
   }
   if (write_file(BIOS_NAME, bios, sizeof(bios))
         && write_file(DISK_NAME, sides[0], sizeof(sides))
         && load_game(DISK_NAME))
   {
      run(2);
      press(RETRO_DEVICE_ID_JOYPAD_R);
      for (i = 0; i < 5; i++)
         press(RETRO_DEVICE_ID_JOYPAD_L);
      press(RETRO_DEVICE_ID_JOYPAD_R);
      check(!strcmp(message, "Disk 3 of 3 Side B Inserted"), "the last of six sides");
      c.unload_game();
   }
   else
      check(0, "load a disk");
   remove(BIOS_NAME);
   remove(DISK_NAME);
}

int main(int argc, char **argv)
{
   void *lib;

   if (argc != 2)
   {
      fprintf(stderr, "usage: %s core\n", argv[0]);
      return 2;
   }
   lib = LIB_OPEN(argv[1]);
   if (!lib || !load_core(lib))
   {
      fprintf(stderr, "cannot set up %s\n", argv[1]);
      return 2;
   }
   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);

   test_codes();
   test_handlers();
   test_map();
   test_disk();

   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", failed ? "FAIL" : "PASS");
   return failed;
}
