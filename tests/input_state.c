/* Savestates and options with every controller, on a generated image (no
 * external ROMs).
 *
 * The image strobes the ports with pseudo-random values and reads them
 * back all through the frame, so a state often falls in the middle of a
 * read. Each controller plays a stretch of frames with scripted input,
 * and then the same frames from a saved state the way run-ahead does:
 * each is run, saved, followed by one more frame, and loaded. Picture,
 * sound and RAM must be the same, and states full of values out of range
 * must then load without a crash.
 *
 * Further cases check that the mouse moves the light gun's sight up and
 * down, that the NTSC filter's fields alternate under run-ahead as they
 * do in plain play, and that a game can be loaded after overclocking was
 * turned on during another. An address sanitizer build shows the last
 * best.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/input_state.c -o input_state -ldl
 *   ./input_state ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/input_state.c -o input_state.exe
 *   ./input_state.exe ./fceumm_libretro.dll */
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

#define ROM_NAME     "input_state_test.nes"
#define WARM_FRAMES  20
#define PLAY_FRAMES  40

/* ---- frontend ---- */

static unsigned long picture_hash, sound_hash;
static unsigned pixel_bytes = 2;
static unsigned long now;       /* the frame the input is for */
static int only_down;           /* the mouse moves down, nothing else */
static int options_changed;
static const char *zapper_mode, *arkanoid_mode, *overclock, *ntsc;

static unsigned long hash_bytes(unsigned long h, const void *data, size_t n)
{
   const unsigned char *p = (const unsigned char *)data;
   size_t i;
   for (i = 0; i < n; i++)
      h = ((h ^ p[i]) * 16777619UL) & 0xFFFFFFFFUL;
   return h;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned y;
   if (!data)
      return;
   for (y = 0; y < h; y++)
      picture_hash = hash_bytes(picture_hash,
            (const unsigned char *)data + y * pitch, (size_t)w * pixel_bytes);
}

static void audio_cb(int16_t l, int16_t r)
{
   (void)l; (void)r;
}

static size_t audio_batch_cb(const int16_t *d, size_t frames)
{
   sound_hash = hash_bytes(sound_hash, d, frames * 2 * sizeof(*d));
   return frames;
}

static void input_poll_cb(void) { }

static int16_t input_state_cb(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   unsigned long r = 2166136261UL;
   unsigned long key[4];

   (void)idx;
   dev &= RETRO_DEVICE_MASK;
   if (only_down)
      return dev == RETRO_DEVICE_MOUSE && id == RETRO_DEVICE_ID_MOUSE_Y ? 3 : 0;

   key[0] = now / 3;
   key[1] = port;
   key[2] = dev;
   key[3] = id;
   for (id = 0; id < 4; id++)
      r = ((r ^ key[id]) * 16777619UL) & 0xFFFFFFFFUL;
   r = (r ^ r >> 15) & 0xFFFF;

   switch (dev)
   {
      case RETRO_DEVICE_JOYPAD:
         /* Only the pad's own buttons, and the turbo ones. */
         return key[3] < 10 ? (int16_t)(r & 1) : 0;
      case RETRO_DEVICE_MOUSE:
         return key[3] <= RETRO_DEVICE_ID_MOUSE_Y
            ? (int16_t)((int)(r % 41) - 20) : (int16_t)(r & 1);
      case RETRO_DEVICE_LIGHTGUN:
         if (key[3] == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X
               || key[3] == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y)
            return (int16_t)((long)r - 0x8000L);
         return (int16_t)(r % 5 == 0);
      case RETRO_DEVICE_POINTER:
         if (key[3] == RETRO_DEVICE_ID_POINTER_PRESSED)
            return (int16_t)(r & 1);
         /* fall through */
      case RETRO_DEVICE_ANALOG:
         return (int16_t)((long)r - 0x8000L);
      default:
         return (int16_t)(r % 3 == 0);
   }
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
         pixel_bytes = (*(const enum retro_pixel_format *)data
               == RETRO_PIXEL_FORMAT_XRGB8888) ? 4 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         if (!strcmp(var->key, "fceumm_zapper_mode"))
            var->value = zapper_mode;
         else if (!strcmp(var->key, "fceumm_arkanoid_mode"))
            var->value = arkanoid_mode;
         else if (!strcmp(var->key, "fceumm_overclocking"))
            var->value = overclock;
         else if (!strcmp(var->key, "fceumm_ntsc_filter"))
            var->value = ntsc;
         else if (!strcmp(var->key, "fceumm_show_crosshair"))
            var->value = "enabled";
         else if (!strcmp(var->key, "fceumm_mouse_sensitivity"))
            var->value = "100";
         else
            return false;
         return var->value != NULL;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data   = options_changed != 0;
         options_changed = 0;
         return true;
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      default:
         return false;
   }
}

/* ---- generated content ---- */

/* $20-$21 is a shift register, $23 counts writes, $24 sums what is read.
 * The bits a write may set change every 16 writes, so that keyboards are
 * stepped through as well as reset. The upper half of the picture is
 * white and the lower half black, for the light guns. */
static int write_rom(void)
{
   static unsigned char rom[16 + 0x8000 + 0x2000];
   static const unsigned char code[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A,             /* sei; cld; stack */
      0x2C, 0x02, 0x20, 0x10, 0xFB,             /* wait for vblank */
      0x2C, 0x02, 0x20, 0x10, 0xFB,             /* twice */
      0xA9, 0x3F, 0x8D, 0x06, 0x20,             /* palette */
      0xA9, 0x00, 0x8D, 0x06, 0x20,
      0xA9, 0x0F, 0x8D, 0x07, 0x20,
      0xA9, 0x30, 0xA2, 0x03,
      0x8D, 0x07, 0x20, 0xCA, 0xD0, 0xFA,
      0xA9, 0x20, 0x8D, 0x06, 0x20,             /* tile 1, 512 times */
      0xA9, 0x00, 0x8D, 0x06, 0x20,
      0xA9, 0x01, 0xAA, 0xCA,
      0x8D, 0x07, 0x20, 0x8D, 0x07, 0x20,
      0xE8, 0xD0, 0xF7,
      0xA9, 0x00, 0xA2, 0x00,                   /* tile 0, 512 times */
      0x8D, 0x07, 0x20, 0x8D, 0x07, 0x20,
      0xE8, 0xD0, 0xF7,
      0x8D, 0x05, 0x20, 0x8D, 0x05, 0x20,       /* no scroll */
      0x8D, 0x00, 0x20,
      0x85, 0x23, 0x85, 0x24,
      0xA9, 0x5A, 0x85, 0x20, 0x85, 0x21,
      0xA9, 0x0A, 0x8D, 0x01, 0x20,             /* background on */
      0x4C, 0x00, 0xE1 };
   static const unsigned char loop[] = {
      0xA5, 0x20, 0x0A, 0x26, 0x21,             /* step the register */
      0x90, 0x02, 0x49, 0x2D, 0x85, 0x20,
      0xE6, 0x23, 0xA5, 0x23,                   /* the bits to use */
      0x4A, 0x4A, 0x4A, 0x4A, 0x29, 0x03, 0xAA,
      0xA5, 0x21, 0x3D, 0x00, 0xE2,
      0x1D, 0x04, 0xE2,
      0x8D, 0x16, 0x40,
      0xA2, 0x03,                               /* read three times */
      0xAD, 0x16, 0x40, 0x18, 0x65, 0x24, 0x2A, 0x85, 0x24,
      0xAD, 0x17, 0x40, 0x18, 0x65, 0x24, 0x69, 0x05, 0x85, 0x24,
      0x86, 0x26, 0xA2, 0x60, 0xCA, 0xD0, 0xFD, /* a wait between them */
      0xA6, 0x26,
      0xCA, 0xD0, 0xE1,
      0xA5, 0x24, 0x8D, 0x11, 0x40,             /* and to the sound */
      0x4C, 0x00, 0xE1 };
   static const unsigned char bits[8] = { 7, 2, 4, 6,  0, 4, 0, 0 };
   unsigned char *p = rom + 16;
   FILE *f;
   int ok;

   memset(rom, 0, sizeof(rom));
   memcpy(rom, "NES\x1A\x02\x01", 6);
   memcpy(p + 0x6000, code, sizeof(code));
   memcpy(p + 0x6100, loop, sizeof(loop));
   memcpy(p + 0x6200, bits, sizeof(bits));
   p[0x7FFB] = p[0x7FFD] = p[0x7FFF] = 0xE0;
   memset(p + 0x8000 + 16, 0xFF, 16);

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
   void (*set_controller_port_device)(unsigned, unsigned);
   void (*init)(void);
   void (*deinit)(void);
   bool (*load_game)(const struct retro_game_info *);
   void (*unload_game)(void);
   void (*run)(void);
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

static int load_core(void *lib)
{
   return load_sym(lib, "retro_set_environment", &c.set_environment)
         && load_sym(lib, "retro_set_video_refresh", &c.set_video_refresh)
         && load_sym(lib, "retro_set_audio_sample", &c.set_audio_sample)
         && load_sym(lib, "retro_set_audio_sample_batch", &c.set_audio_sample_batch)
         && load_sym(lib, "retro_set_input_poll", &c.set_input_poll)
         && load_sym(lib, "retro_set_input_state", &c.set_input_state)
         && load_sym(lib, "retro_set_controller_port_device", &c.set_controller_port_device)
         && load_sym(lib, "retro_init", &c.init)
         && load_sym(lib, "retro_deinit", &c.deinit)
         && load_sym(lib, "retro_load_game", &c.load_game)
         && load_sym(lib, "retro_unload_game", &c.unload_game)
         && load_sym(lib, "retro_run", &c.run)
         && load_sym(lib, "retro_get_memory_data", &c.get_memory_data)
         && load_sym(lib, "retro_serialize_size", &c.serialize_size)
         && load_sym(lib, "retro_serialize", &c.serialize)
         && load_sym(lib, "retro_unserialize", &c.unserialize);
}

static void run_frame(unsigned long frame)
{
   now          = frame;
   picture_hash = 2166136261UL;
   sound_hash   = 2166136261UL;
   c.run();
}

/* Picture, sound and RAM of one frame. */
static unsigned long play_frame(unsigned long frame)
{
   run_frame(frame);
   return hash_bytes(picture_hash ^ sound_hash * 31,
         c.get_memory_data(RETRO_MEMORY_SYSTEM_RAM), 0x800);
}

static int load_rom(unsigned port, unsigned device)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   if (!c.load_game(&gi))
      return 0;
   c.set_controller_port_device(port, device);
   return 1;
}

static void defaults(void)
{
   zapper_mode   = "clightgun";
   arkanoid_mode = "abs_mouse";
   overclock     = "disabled";
   ntsc          = "disabled";
}

/* Every byte of the controllers' chunk and of the board's, which also
 * holds the core's own, set to all ones. */
static void bad_state(unsigned char *state, size_t size)
{
   size_t at = 16;
   while (at + 5 <= size)
   {
      size_t field = at + 5;
      size_t end   = field + ((size_t)state[at + 1]
            | (size_t)state[at + 2] << 8 | (size_t)state[at + 3] << 16);
      if (end > size)
         break;
      if (state[at] == 4 || state[at] == 16)
         while (field + 8 <= end)
         {
            size_t len = (size_t)state[field + 4]
               | (size_t)state[field + 5] << 8 | (size_t)state[field + 6] << 16;
            if (len > end - field - 8)
               break;
            memset(state + field + 8, 0xFF, len);
            field += 8 + len;
         }
      at = end;
   }
}

static int run_device(const char *name, unsigned port, unsigned device)
{
   unsigned long plain[PLAY_FRAMES];
   unsigned char *start, *ahead;
   size_t size;
   int i, diff = -1;

   if (!load_rom(port, device))
   {
      printf("%s FAIL: load\n", name);
      return 1;
   }
   for (i = 0; i < WARM_FRAMES; i++)
      run_frame(i);
   size  = c.serialize_size();
   start = (unsigned char *)malloc(size);
   ahead = (unsigned char *)malloc(size);
   if (start && ahead && c.serialize(start, size))
   {
      for (i = 0; i < PLAY_FRAMES; i++)
         plain[i] = play_frame(WARM_FRAMES + i);
      c.unserialize(start, size);
      for (i = 0; i < PLAY_FRAMES && diff < 0; i++)
      {
         if (play_frame(WARM_FRAMES + i) != plain[i])
            diff = i;
         c.serialize(ahead, size);
         run_frame(WARM_FRAMES + i);
         c.unserialize(ahead, size);
      }
      bad_state(start, size);
      c.unserialize(start, size);
      for (i = 0; i < 4; i++)
         run_frame(i);
   }
   else
      diff = 0;
   c.unload_game();
   free(start);
   free(ahead);
   if (diff >= 0)
      printf("%s FAIL: frame %d differs\n", name, diff);
   else
      printf("%s ok\n", name);
   return diff >= 0;
}

static int run_sight(void)
{
   unsigned long before;
   int i, moved;

   if (!load_rom(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0)))
      return 1;
   only_down = 1;
   for (i = 0; i < WARM_FRAMES; i++)
      run_frame(i);
   before = picture_hash;
   for (i = 0; i < 5; i++)
      run_frame(i);
   moved     = picture_hash != before;
   only_down = 0;
   c.unload_game();
   printf("sight %s\n", moved ? "ok" : "FAIL: the mouse does not move it down");
   return !moved;
}

static int run_overclock(void)
{
   int i, ok;

   /* A core that gets this wrong may not come back. */
   fflush(stdout);
   if (!load_rom(0, RETRO_DEVICE_JOYPAD))
      return 1;
   run_frame(0);
   overclock       = "2x-Postrender";
   options_changed = 1;
   for (i = 0; i < 4; i++)
      run_frame(i);
   c.unload_game();
   ok = load_rom(0, RETRO_DEVICE_JOYPAD);
   if (ok)
   {
      run_frame(0);
      c.unload_game();
   }
   printf("overclock %s\n", ok ? "ok" : "FAIL: load");
   return !ok;
}

int main(int argc, char **argv)
{
   static const struct
   {
      const char *name;
      unsigned port;
      unsigned device;
      const char *zapper;
      const char *arkanoid;
   } devices[] = {
      { "gamepad",             0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 1),   NULL, NULL },
      { "zapper 1 gun",        0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0),    NULL, NULL },
      { "zapper 2 gun",        1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0),    NULL, NULL },
      { "zapper 2 mouse",      1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0),    "mouse", NULL },
      { "zapper 2 touch",      1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0),    "touchscreen", NULL },
      { "zapper 2 sequential", 1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0),    "stlightgun", NULL },
      { "arkanoid 1",          0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 1),    NULL, NULL },
      { "arkanoid 2 mouse",    1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 1),    NULL, "mouse" },
      { "arkanoid 2 analog",   1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 1),    NULL, "stelladaptor" },
      { "power pad A",         1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 0), NULL, NULL },
      { "power pad B",         1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 1), NULL, NULL },
      { "fc arkanoid",         4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 2),    NULL, "mouse" },
      { "fc oeka kids",        4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 3),    NULL, NULL },
      { "fc shadow",           4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 4),    NULL, NULL },
      { "fc four players",     4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 2),   NULL, NULL },
      { "fc hyper shot",       4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 3),   NULL, NULL },
      { "fc trainer A",        4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 2), NULL, NULL },
      { "fc trainer B",        4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 3), NULL, NULL },
      { "fc keyboard",         4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 4), NULL, NULL },
      { "fc subor keyboard",   4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 5), NULL, NULL },
      { "fc dongda keyboard",  4, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 6), NULL, NULL }
   };
   void *lib;
   unsigned n;
   int fail = 0;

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

   for (n = 0; n < sizeof(devices) / sizeof(devices[0]); n++)
   {
      defaults();
      if (devices[n].zapper)
         zapper_mode   = devices[n].zapper;
      if (devices[n].arkanoid)
         arkanoid_mode = devices[n].arkanoid;
      fail |= run_device(devices[n].name, devices[n].port, devices[n].device);
      c.set_controller_port_device(devices[n].port, RETRO_DEVICE_NONE);
   }

   defaults();
   zapper_mode = "mouse";
   fail |= run_sight();
   defaults();
   ntsc = "composite";
   fail |= run_device("ntsc filter", 0, RETRO_DEVICE_JOYPAD);
   defaults();
   fail |= run_overclock();

   c.deinit();
   remove(ROM_NAME);
   printf("%s\n", fail ? "FAIL" : "PASS");
   return fail;
}
