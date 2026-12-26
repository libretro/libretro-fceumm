/* Sound options changed during play, with a generated image (no external
 * ROMs).
 *
 * The image holds the sample channel at its highest level, which the
 * output filters turn into silence. Any volume must keep it silent, also
 * after a state saved at another one is loaded, and so must the low-pass
 * filter. Volumes must scale the sound of a second image, that plays a
 * tone, and a third one that has the sound of a disk system must play at
 * the right pitch. No option may change the size of a state, since
 * run-ahead, rewind and netplay ask for it once, and a state saved after
 * the change must play on as the game does.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/sound_options.c -o sound_options -ldl
 *   ./sound_options ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/sound_options.c -o sound_options.exe
 *   ./sound_options.exe ./fceumm_libretro.dll */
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

#define ROM_NAME     "sound_options_test.nes"
#define MAX_SOUND    0x10000

/* ---- frontend ---- */

static int failed;
static int options_changed;
static const char *quality, *volume, *lowpass, *stereo;
static int16_t sound[MAX_SOUND];
static size_t sound_len;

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
   if (sound_len + frames * 2 <= MAX_SOUND)
   {
      memcpy(sound + sound_len, d, frames * 2 * sizeof(*d));
      sound_len += frames * 2;
   }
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
   struct retro_variable *var = (struct retro_variable *)data;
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
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         if (!strcmp(var->key, "fceumm_sndquality"))
            var->value = quality;
         else if (!strcmp(var->key, "fceumm_sndvolume"))
            var->value = volume;
         else if (!strcmp(var->key, "fceumm_sndlowpass"))
            var->value = lowpass;
         else if (!strcmp(var->key, "fceumm_sndstereodelay"))
            var->value = stereo;
         else
            return false;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data   = options_changed != 0;
         options_changed = 0;
         return true;
      default:
         return false;
   }
}

/* ---- generated content ---- */

static int write_rom(int tone)
{
   static unsigned char rom[16 + 0x4000 + 0x2000];
   static const unsigned char level[] = {
      0x78, 0xD8,                               /* sei; cld */
      0xA9, 0x7F, 0x8D, 0x11, 0x40,             /* the highest level */
      0x4C, 0x07, 0xC0 };
   static const unsigned char square[] = {
      0x78, 0xD8,
      0xA9, 0x01, 0x8D, 0x15, 0x40,             /* square 1 on */
      0xA9, 0xBF, 0x8D, 0x00, 0x40,             /* steady, loudest */
      0xA9, 0x08, 0x8D, 0x01, 0x40,
      0xA9, 0x80, 0x8D, 0x02, 0x40,
      0xA9, 0x00, 0x8D, 0x03, 0x40,
      0x4C, 0x1B, 0xC0 };
   static const unsigned char disk[] = {         /* a mapper with the sound of a disk system */
      0x78, 0xD8,
      0xA9, 0x80, 0x8D, 0x89, 0x40,             /* the wave: half of it high */
      0xA2, 0x1F, 0xA9, 0x3F,
      0x9D, 0x60, 0x40, 0xCA, 0x10, 0xFA,
      0xA9, 0x00, 0x8D, 0x89, 0x40,
      0xA9, 0xA0, 0x8D, 0x80, 0x40,             /* the loudest */
      0xA9, 0x90, 0x8D, 0x84, 0x40,             /* a gain of 16 */
      0xA9, 0x80, 0x8D, 0x87, 0x40,             /* the table is halted */
      0xA9, 0x20, 0x8D, 0x85, 0x40,             /* 32: that is, up by a half */
      0xA9, 0x00, 0x8D, 0x82, 0x40,
      0xA9, 0x04, 0x8D, 0x83, 0x40,             /* 437 Hz without */
      0x4C, 0x34, 0xC0 };
   FILE *f;
   int ok;

   memset(rom, 0, sizeof(rom));
   memcpy(rom, "NES\x1A\x01\x01", 6);
   if (tone == 2)
   {
      rom[6] = 0xA0;                            /* 42 */
      rom[7] = 0x20;
      memcpy(rom + 16, disk, sizeof(disk));
   }
   else if (tone)
      memcpy(rom + 16, square, sizeof(square));
   else
      memcpy(rom + 16, level, sizeof(level));
   rom[16 + 0x3FFD] = 0xC0;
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
         && load_sym(lib, "retro_serialize_size", &c.serialize_size)
         && load_sym(lib, "retro_serialize", &c.serialize)
         && load_sym(lib, "retro_unserialize", &c.unserialize);
}

static int load_rom(int tone)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   volume  = "10";
   lowpass = "disabled";
   stereo  = "disabled";
   return write_rom(tone) && c.load_game(&gi);
}

static void run(int frames)
{
   sound_len = 0;
   while (frames--)
      c.run();
}

/* The largest sample. */
static int peak(void)
{
   int most = 0;
   size_t i;
   for (i = 0; i < sound_len; i++)
   {
      int v = sound[i] < 0 ? -sound[i] : sound[i];
      if (v > most)
         most = v;
   }
   return most;
}

static void test_level(void)
{
   static const char *const volumes[] = { "5", "0", "10", "1", "7" };
   char what[80];
   void *state;
   size_t size;
   int i, most = 0;

   if (!load_rom(0))
   {
      check(0, "load");
      return;
   }
   run(90);
   for (i = 0; i < 5; i++)
   {
      volume          = volumes[i];
      options_changed = 1;
      run(3);
      if (peak() > most)
         most = peak();
   }
   sprintf(what, "%s: a change of volume is silent", quality);
   check(most <= 2, what);

   size  = c.serialize_size();
   state = malloc(size);
   if (state && c.serialize(state, size))
   {
      volume          = "10";
      options_changed = 1;
      run(60);
      c.unserialize(state, size);
      run(3);
      sprintf(what, "%s: and a state from another", quality);
      check(peak() <= 2, what);
   }
   else
      check(0, "state");
   free(state);

   lowpass         = "enabled";
   options_changed = 1;
   run(3);
   sprintf(what, "%s: and the low-pass filter", quality);
   check(peak() <= 2, what);
   c.unload_game();
}

static void test_tone(void)
{
   char what[80];
   int full, half, none;

   if (!load_rom(1))
   {
      check(0, "load");
      return;
   }
   run(60);
   run(5);
   full            = peak();
   volume          = "5";
   options_changed = 1;
   run(5);
   half            = peak();
   volume          = "0";
   options_changed = 1;
   run(5);
   none            = peak();
   sprintf(what, "%s: volumes scale a tone", quality);
   check(full > 500 && half * 2 > full - full / 16
         && half * 2 < full + full / 16 && !none, what);
   c.unload_game();
}

/* The modulator of a disk system bends the pitch also while its table is
 * halted. */
static void test_bend(void)
{
   char what[80];
   int middle, rises = 0;
   size_t i;

   if (!load_rom(2))
   {
      check(0, "load");
      return;
   }
   run(30);
   run(30);
   middle = peak() / 2;
   for (i = 2; i < sound_len; i += 2)
      rises += sound[i] > middle && sound[i - 2] <= middle;
   sprintf(what, "%s: a bent tone of a disk system", quality);
   check(middle > 250 && rises >= 322 && rises <= 332, what);
   c.unload_game();
}

static void test_size(void)
{
   static const char *const qualities[] = { "Low", "High", "Very High" };
   static const char *const delays[]    = { "disabled", "01_ms_delay", "32_ms_delay" };
   static int16_t plain[MAX_SOUND];
   const char *start = quality;
   char what[80];
   void *state;
   size_t size, len;
   int i, same = 1, plays = 1;

   if (!load_rom(1))
   {
      check(0, "load");
      return;
   }
   run(10);
   size  = c.serialize_size();
   state = malloc(size);
   for (i = 0; state && i < 9; i++)
   {
      quality         = qualities[i / 3];
      stereo          = delays[i % 3];
      options_changed = 1;
      run(4);
      if (c.serialize_size() != size)
         same = 0;
      if (!c.serialize(state, size))
      {
         same = 0;
         continue;
      }
      run(4);
      len = sound_len;
      memcpy(plain, sound, len * sizeof(*sound));
      run(3);
      c.unserialize(state, size);
      run(4);
      if (sound_len != len || memcmp(plain, sound, len * sizeof(*sound)))
         plays = 0;
   }
   quality = start;
   free(state);
   c.unload_game();
   sprintf(what, "%s: states keep their size", quality);
   check(same, what);
   sprintf(what, "%s: and play on as the game does", quality);
   check(plays, what);
}

int main(int argc, char **argv)
{
   static const char *const qualities[] = { "Low", "High", "Very High" };
   void *lib;
   int i;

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
   quality = qualities[0];
   volume  = "10";
   lowpass = "disabled";
   stereo  = "disabled";
   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);

   for (i = 0; i < 3; i++)
   {
      quality = qualities[i];
      test_level();
      test_tone();
      test_bend();
      test_size();
   }

   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", failed ? "FAIL" : "PASS");
   return failed;
}
