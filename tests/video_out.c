/* The picture as it reaches the frontend, with a generated image (no
 * external ROMs).
 *
 * Each frame of the image has tiles, colours and emphasis that differ
 * from row to row. From one saved state the core draws it with several
 * overscan crops, with and without the NTSC filter, into its own buffer
 * and into one the frontend lends. A cropped picture must be that part
 * of the whole one, and a lent buffer must be the one that comes back.
 * No picture may be larger than the frontend was told, also when several
 * options change at once. Files called nes.pal that are too short or too
 * long must not harm the core.
 *
 * Linux (build the core with `make -f Makefile.libretro WANT_32BPP=0`
 * to test the RGB565 path):
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/video_out.c -o video_out -ldl
 *   ./video_out ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/video_out.c -o video_out.exe
 *   ./video_out.exe ./fceumm_libretro.dll */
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

#define ROM_NAME     "video_out_test.nes"
#define PAL_NAME     "nes.pal"
#define MAX_W        640
#define MAX_H        240

typedef struct
{
   unsigned w, h;
   unsigned char px[MAX_H][MAX_W * 4];
} picture_t;

/* ---- frontend ---- */

static int failed;
static enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;
static unsigned pixel_bytes = 2;
static unsigned max_w, max_h;    /* what the frontend was told */
static int too_large;
static int lend;                 /* lend a buffer ... */
static int lent_back;            /* ... and whether it came back */
static unsigned char lent[MAX_H][(MAX_W + 8) * 4];
static picture_t shown;
static int options_changed;
static const char *left, *right, *top, *bottom, *ntsc, *palette;

static void check(int ok, const char *what)
{
   printf("%-52s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      failed = 1;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char *)data;
   unsigned y;

   if (!data)
      return;
   if (w > max_w || h > max_h || w > MAX_W || h > MAX_H)
   {
      too_large = 1;
      return;
   }
   lent_back = p == lent[0];
   shown.w   = w;
   shown.h   = h;
   for (y = 0; y < h; y++)
      memcpy(shown.px[y], p + y * pitch, w * pixel_bytes);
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
         pixel_format = *(const enum retro_pixel_format *)data;
         pixel_bytes  = pixel_format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;
         if (!strcmp(var->key, "fceumm_overscan_h_left"))
            var->value = left;
         else if (!strcmp(var->key, "fceumm_overscan_h_right"))
            var->value = right;
         else if (!strcmp(var->key, "fceumm_overscan_v_top"))
            var->value = top;
         else if (!strcmp(var->key, "fceumm_overscan_v_bottom"))
            var->value = bottom;
         else if (!strcmp(var->key, "fceumm_ntsc_filter"))
            var->value = ntsc;
         else if (!strcmp(var->key, "fceumm_palette"))
            var->value = palette;
         else
            return false;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data   = options_changed != 0;
         options_changed = 0;
         return true;
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      {
         const struct retro_system_av_info *av = (const struct retro_system_av_info *)data;
         max_w = av->geometry.max_width;
         max_h = av->geometry.max_height;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
         /* This one cannot change the largest size. */
         return true;
      case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
      {
         struct retro_framebuffer *fb = (struct retro_framebuffer *)data;
         if (!lend || fb->width > MAX_W || fb->height > MAX_H)
            return false;
         fb->data         = lent[0];
         fb->pitch        = sizeof(lent[0]);
         fb->format       = pixel_format;
         fb->memory_flags = 0;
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

/* Pseudo-random tiles and name table; the main loop steps the emphasis
 * bits all through the frame. */
static int write_rom(void)
{
   static unsigned char rom[16 + 0x4000 + 0x2000];
   static const unsigned char code[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A,             /* sei; cld; stack */
      0x2C, 0x02, 0x20, 0x10, 0xFB,             /* wait for vblank */
      0x2C, 0x02, 0x20, 0x10, 0xFB,             /* twice */
      0xA9, 0x3F, 0x8D, 0x06, 0x20,             /* palette */
      0xA2, 0x00, 0x8E, 0x06, 0x20,
      0xBD, 0x00, 0xD0, 0x8D, 0x07, 0x20,
      0xE8, 0xE0, 0x20, 0xD0, 0xF5,
      0xA9, 0x20, 0x8D, 0x06, 0x20,             /* 1 KiB of tiles */
      0xA2, 0x00, 0x8E, 0x06, 0x20,
      0xA0, 0x04,
      0xBD, 0x00, 0xD1, 0x8D, 0x07, 0x20,
      0xE8, 0xD0, 0xF7, 0x88, 0xD0, 0xF4,
      0x8E, 0x05, 0x20, 0x8E, 0x05, 0x20,       /* no scroll */
      0x8E, 0x00, 0x20,
      0x8A,                                     /* step the emphasis */
      0x29, 0xE0, 0x09, 0x0A, 0x8D, 0x01, 0x20,
      0xA0, 0x40, 0x88, 0xD0, 0xFD,
      0xE8, 0xE8, 0xE8, 0xE8, 0xE8,
      0x4C, 0x45, 0xC0 };
   unsigned long seed = 1;
   unsigned i;

   for (i = 16; i < sizeof(rom); i++)
   {
      seed   = (seed * 1103515245UL + 12345UL) & 0x7FFFFFFFUL;
      rom[i] = (unsigned char)(seed >> 16);
   }
   memset(rom, 0, 16);
   memcpy(rom, "NES\x1A\x01\x01", 6);
   memcpy(rom + 16, code, sizeof(code));
   rom[16 + 0x3FFC] = 0x00;
   rom[16 + 0x3FFD] = 0xC0;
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
   void (*get_system_av_info)(struct retro_system_av_info *);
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
         && load_sym(lib, "retro_serialize_size", &c.serialize_size)
         && load_sym(lib, "retro_serialize", &c.serialize)
         && load_sym(lib, "retro_unserialize", &c.unserialize);
}

static void defaults(void)
{
   left    = right = top = bottom = "0";
   ntsc    = "disabled";
   palette = "default";
   lend    = 0;
}

static int load_rom(void)
{
   struct retro_game_info gi;
   struct retro_system_av_info av;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   if (!c.load_game(&gi))
      return 0;
   c.get_system_av_info(&av);
   max_w     = av.geometry.max_width;
   max_h     = av.geometry.max_height;
   too_large = 0;
   return 1;
}

/* The third frame after a state. */
static void draw(const void *state, size_t size)
{
   int i;
   options_changed = 1;
   for (i = 0; i < 3; i++)
   {
      c.run();
      if (!i)
         c.unserialize(state, size);
   }
}

/* The filter makes seven pixels of three. */
static unsigned columns(unsigned w)
{
   return !w ? 0 : strcmp(ntsc, "disabled") ? ((w - 1) / 3 + 1) * 7 : w;
}

static void test_crops(const char *filter)
{
   static const char *const crops[][4] = {
      { "0",  "0",  "8",  "8"  }, { "0", "0", "4",  "0" },
      { "0",  "0",  "0",  "24" }, { "8", "8", "0",  "0" },
      { "4",  "0",  "20", "16" }, { "0", "12", "8", "0" },
      { "16", "16", "16", "16" }
   };
   static picture_t whole, first;
   char what[80];
   void *state;
   size_t size;
   unsigned n, y;
   int i;

   defaults();
   ntsc = filter;
   if (!load_rom())
   {
      check(0, "load");
      return;
   }
   for (i = 0; i < 10; i++)
      c.run();
   size  = c.serialize_size();
   state = malloc(size);
   if (!state || !c.serialize(state, size))
   {
      free(state);
      check(0, "state");
      return;
   }
   draw(state, size);
   whole = shown;
   sprintf(what, "%s: whole", filter);
   check(!too_large && whole.w == columns(256) && whole.h == 240, what);

   lend = 1;
   memset(lent, 0, sizeof(lent));
   draw(state, size);
   sprintf(what, "%s: whole, in a lent buffer", filter);
   check(lent_back && !memcmp(&shown, &whole, sizeof(whole)), what);

   for (n = 0; n < sizeof(crops) / sizeof(crops[0]); n++)
   {
      unsigned l = (unsigned)atoi(left  = crops[n][0]);
      unsigned r = (unsigned)atoi(right = crops[n][1]);
      unsigned t = (unsigned)atoi(top   = crops[n][2]);
      unsigned b = (unsigned)atoi(bottom = crops[n][3]);
      int same;

      lend = 0;
      draw(state, size);
      first = shown;
      same  = !too_large && first.w == columns(256 - l - r) && first.h == 240 - t - b;
      for (y = 0; same && y < first.h; y++)
         same = !memcmp(first.px[y], whole.px[y + t] + columns(l) * pixel_bytes,
               first.w * pixel_bytes);
      lend = 1;
      draw(state, size);
      for (y = 0; same && y < first.h; y++)
         same = !memcmp(first.px[y], shown.px[y], first.w * pixel_bytes);
      sprintf(what, "%s: cropped by %u %u %u %u", filter, l, r, t, b);
      check(same, what);
   }
   free(state);
   c.unload_game();
}

static void test_options(void)
{
   int i;
   defaults();
   if (!load_rom())
   {
      check(0, "load");
      return;
   }
   c.run();
   ntsc            = "composite";
   palette         = "rgb";
   top             = "8";
   options_changed = 1;
   for (i = 0; i < 3; i++)
      c.run();
   check(!too_large, "filter, palette and crop at once");
   c.unload_game();
}

static void test_palette_files(void)
{
   static unsigned char file[0x20000];
   static picture_t standard;
   int i;

   /* A core that gets this wrong may not come back. */
   fflush(stdout);
   defaults();
   remove(PAL_NAME);
   if (!load_rom())
   {
      check(0, "load");
      return;
   }
   memset(&shown, 0, sizeof(shown));
   for (i = 0; i < 10; i++)
      c.run();
   standard = shown;
   c.unload_game();

   palette = "custom";
   memset(file, 0x55, sizeof(file));
   for (i = 0; i < 3; i++)
   {
      static const size_t sizes[3]     = { 100, 192, sizeof(file) };
      static const char *const what[3] = {
         "a palette file that is too short", "one of 64 colours",
         "one that is too long" };
      int j, plain = 1;

      memset(&shown, 0, sizeof(shown));
      if (write_file(PAL_NAME, file, sizes[i]) && load_rom())
      {
         for (j = 0; j < 10; j++)
            c.run();
         for (j = 1; j < 256; j++)
            if (memcmp(shown.px[0], shown.px[0] + j * pixel_bytes, pixel_bytes))
               plain = 0;
         check(i ? plain : !memcmp(&shown, &standard, sizeof(shown)), what[i]);
         c.unload_game();
      }
      else
         check(0, what[i]);
      remove(PAL_NAME);
   }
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
   if (!lib || !load_core(lib) || !write_rom())
   {
      fprintf(stderr, "cannot set up %s\n", argv[1]);
      return 2;
   }
   defaults();
   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);

   test_crops("disabled");
   test_crops("composite");
   test_crops("monochrome");
   test_options();
   test_palette_files();

   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", failed ? "FAIL" : "PASS");
   return failed;
}
