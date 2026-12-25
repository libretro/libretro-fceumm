/* What a battery keeps, and the memory map, with generated images (no
 * external ROMs).
 *
 * The image reads a byte of the work RAM at $6000 and one of the N163
 * sound chip's own RAM, notes them, and writes new ones. The save memory
 * the frontend gets must hold them, and once it is put back the next
 * start must read them. Work RAM must also be in the memory map, on
 * boards with more of it than fits at $6000 as well, and what is in the
 * map must be memory. An address sanitizer build shows the last best.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/save_memory.c -o save_memory -ldl
 *   ./save_memory ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/save_memory.c -o save_memory.exe
 *   ./save_memory.exe ./fceumm_libretro.dll */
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

#define ROM_NAME     "save_memory_test.nes"
#define MAX_REGIONS  80

/* ---- frontend ---- */

static int failed;
static struct retro_memory_descriptor map[MAX_REGIONS];
static unsigned map_len;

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
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
      {
         const struct retro_memory_map *m = (const struct retro_memory_map *)data;
         map_len = m->num_descriptors < MAX_REGIONS ? m->num_descriptors : MAX_REGIONS;
         memcpy(map, m->descriptors, map_len * sizeof(*map));
         return true;
      }
      default:
         return false;
   }
}

/* ---- generated content ---- */

/* 32 KiB of PRG in four banks that are all the same, so that any bank
 * switching will do. $6000 is noted at $10 and the sound chip's byte 5
 * at $11, before $5A and $A5 are written there. */
static int write_rom(unsigned mapper, unsigned ram, unsigned chr_ram)
{
   static unsigned char rom[16 + 0x8000 + 0x2000];
   static const unsigned char code[] = {
      0x78, 0xD8,                               /* sei; cld */
      0xAD, 0x00, 0x60, 0x85, 0x10,             /* $6000 */
      0xA9, 0x05, 0x8D, 0x00, 0xF8,             /* the chip's address */
      0xAD, 0x00, 0x48, 0x85, 0x11,             /* and data */
      0xA9, 0x5A, 0x8D, 0x00, 0x60,
      0xA9, 0x05, 0x8D, 0x00, 0xF8,
      0xA9, 0xA5, 0x8D, 0x00, 0x48,
      0x4C, 0x20, 0xE0 };
   FILE *f;
   int ok, bank;

   memset(rom, 0, sizeof(rom));
   memcpy(rom, "NES\x1A\x02\x01", 6);
   rom[6]  = (unsigned char)(mapper << 4 | 2);  /* with a battery */
   rom[7]  = (unsigned char)((mapper & 0xF0) | 0x08);
   rom[8]  = (unsigned char)(mapper >> 8);
   rom[10] = (unsigned char)(ram << 4);         /* 64 << ram bytes of it */
   rom[11] = (unsigned char)(chr_ram << 4);
   for (bank = 0; bank < 4; bank++)
   {
      unsigned char *p = rom + 16 + bank * 0x2000;
      memcpy(p, code, sizeof(code));
      p[0x1FFB] = p[0x1FFD] = p[0x1FFF] = 0xE0;
   }
   f = fopen(ROM_NAME, "wb");
   if (!f)
      return 0;
   ok = fwrite(rom, 1, sizeof(rom), f) == sizeof(rom);
   return fclose(f) == 0 && ok;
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
   void *(*get_memory_data)(unsigned);
   size_t (*get_memory_size)(unsigned);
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
         && load_sym(lib, "retro_get_memory_data", &c.get_memory_data)
         && load_sym(lib, "retro_get_memory_size", &c.get_memory_size);
}

static int load_game(void)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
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

static void test_save(const char *what, unsigned mapper, int work, int chip)
{
   void *data, *save = NULL;
   size_t size = 0;

   if (!write_rom(mapper, 7, 0) || !load_game())
   {
      check(0, what);
      return;
   }
   run(5);
   data = c.get_memory_data(RETRO_MEMORY_SAVE_RAM);
   if (data)
      size = c.get_memory_size(RETRO_MEMORY_SAVE_RAM);
   if (size && (save = malloc(size)) != NULL)
      memcpy(save, data, size);
   c.unload_game();

   if (save && load_game())
   {
      data = c.get_memory_data(RETRO_MEMORY_SAVE_RAM);
      if (data && c.get_memory_size(RETRO_MEMORY_SAVE_RAM) == size)
         memcpy(data, save, size);
      run(5);
      check((!work || ram(0x10) == 0x5A) && (!chip || ram(0x11) == 0xA5), what);
      c.unload_game();
   }
   else
      check(0, what);
   free(save);
}

/* 8 KiB of work RAM and 8 KiB of CHR RAM, both kept. */
static void test_both(const char *what, unsigned mapper)
{
   unsigned char *data;

   if (!write_rom(mapper, 7, 7) || !load_game())
   {
      check(0, what);
      return;
   }
   run(5);
   data = (unsigned char *)c.get_memory_data(RETRO_MEMORY_SAVE_RAM);
   check(data && c.get_memory_size(RETRO_MEMORY_SAVE_RAM) == 0x4000
         && data[0] == 0x5A, what);
   if (data)
      memset(data, 0, c.get_memory_size(RETRO_MEMORY_SAVE_RAM));
   c.unload_game();
}

static void test_map(const char *what, unsigned mapper, unsigned ram_shift)
{
   unsigned i, sum = 0, found = 0, above = 0;
   size_t k;

   if (!write_rom(mapper, ram_shift, 0) || !load_game())
   {
      check(0, what);
      return;
   }
   run(5);
   for (i = 0; i < map_len; i++)
   {
      const unsigned char *p = (const unsigned char *)map[i].ptr;
      if (!p)
         continue;
      for (k = 0; k < map[i].len; k++)
         sum += p[map[i].offset + k];
      if (map[i].addrspace)
         continue;
      if (map[i].start == 0x6000 && p[map[i].offset] == 0x5A)
         found = 1;
      if (map[i].start >= 0x8000)
         above = 1;
   }
   check(found && !above && sum, what);
   c.unload_game();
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

   test_save("a battery on MMC1", 1, 1, 0);
   test_save("on the N163: work RAM and the chip's own", 19, 1, 1);
   test_save("on the N175 and N340", 210, 1, 0);
   test_save("on a board that has no use for one", 32, 1, 0);
   test_save("on another", 106, 1, 0);
   test_both("of work RAM and CHR RAM", 518);

   test_map("work RAM in the map: MMC1", 1, 7);
   test_map("on boards that do not report it", 106, 7);
   test_map("with more than fits", 186, 9);
   test_map("with much more than fits", 329, 9);

   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", failed ? "FAIL" : "PASS");
   return failed;
}
