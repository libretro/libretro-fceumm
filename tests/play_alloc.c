/* Allocation-free play and savestate round trip, with a generated
 * NROM image (no external ROMs).
 *
 * Loads the core, runs a short warm-up, then counts every heap call the
 * process makes while it calls retro_serialize_size, and for each frame
 * retro_serialize, retro_unserialize and retro_run, the way run-ahead
 * does. Any allocation fails the test. It then saves a state, runs
 * frames, loads the state and runs them again: both runs must produce
 * the same pictures and audio.
 *
 * Core options are given as key=value arguments after the core path;
 * --hdpack also writes a small HD pack for the image, with pictures and
 * sound that first appear after the warm-up, and plays with it.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 -rdynamic \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/play_alloc.c -o play_alloc -ldl
 *   ./play_alloc ./fceumm_libretro.so
 *   ./play_alloc ./fceumm_libretro.so fceumm_sndstereodelay=15_ms_delay
 *   ./play_alloc ./fceumm_libretro.so --hdpack
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/play_alloc.c -o play_alloc.exe
 *   ./play_alloc.exe ./fceumm_libretro.dll
 *
 * Counting needs glibc, where the executable's malloc interposes the
 * core's; elsewhere the count is reported as skipped and only the
 * round trip is checked. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "libretro.h"

#ifdef _WIN32
#include <windows.h>
#define LIB_OPEN(p)    ((void *)LoadLibraryA(p))
#define LIB_SYM(h, s)  ((void *)GetProcAddress((HMODULE)(h), (s)))
#else
#include <dlfcn.h>
#include <unistd.h>
#define LIB_OPEN(p)    dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define LIB_SYM(h, s)  dlsym((h), (s))
#endif

#define ROM_NAME     "play_alloc_test.nes"
#define WARM_FRAMES  60
#define PLAY_FRAMES  240
#define TRIP_FRAMES  120
#define MAX_OPTIONS  16

/* ---- heap call counting (glibc) ---- */

static unsigned long heap_calls;
static int heap_counting;

#if defined(__GLIBC__)
#define HAVE_HEAP_COUNT 1
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void  __libc_free(void *);

void *malloc(size_t n)
{
   if (heap_counting)
      heap_calls++;
   return __libc_malloc(n);
}

void *calloc(size_t n, size_t s)
{
   if (heap_counting)
      heap_calls++;
   return __libc_calloc(n, s);
}

void *realloc(void *p, size_t n)
{
   if (heap_counting)
      heap_calls++;
   return __libc_realloc(p, n);
}

void free(void *p)
{
   if (heap_counting && p)
      heap_calls++;
   __libc_free(p);
}
#else
#define HAVE_HEAP_COUNT 0
#endif

/* ---- frontend ---- */

static struct retro_variable options[MAX_OPTIONS];
static unsigned num_options;
static unsigned long frame_hash;
static unsigned pixel_bytes = 2;

static void hash_bytes(const unsigned char *p, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      frame_hash = ((frame_hash ^ p[i]) * 16777619UL) & 0xFFFFFFFFUL;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned y;
   if (!data)
      return;
   for (y = 0; y < h; y++)
      hash_bytes((const unsigned char *)data + y * pitch, (size_t)w * pixel_bytes);
}

static void audio_cb(int16_t l, int16_t r)
{
   hash_bytes((const unsigned char *)&l, sizeof(l));
   hash_bytes((const unsigned char *)&r, sizeof(r));
}

static size_t audio_batch_cb(const int16_t *d, size_t frames)
{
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
   unsigned i;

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
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;
         for (i = 0; i < num_options; i++)
            if (!strcmp(var->key, options[i].key))
            {
               var->value = options[i].value;
               return true;
            }
         return false;
      }
      default:
         return false;
   }
}

/* ---- generated content ---- */

/* NROM-128: a square wave on pulse 1, rendering and NMI on, then an
 * idle loop. Each NMI moves sprite 0 to the next tile and copies OAM
 * from $0200, so every frame draws a sprite tile it has not drawn
 * lately. It also writes the HD audio registers, which nothing answers
 * without a pack: BGM 1 when the tile reaches 100, SFX 1 every 32
 * frames. Everything else in PRG and CHR is zero. */
static int write_rom(const char *path)
{
   static const unsigned char reset[] = {
      0x78,                   /* sei            */
      0xD8,                   /* cld            */
      0xA2, 0xFF,             /* ldx #$FF       */
      0x9A,                   /* txs            */
      0xA9, 0x40,             /* lda #$40       */
      0x8D, 0x00, 0x02,       /* sta $0200 (Y)  */
      0x8D, 0x03, 0x02,       /* sta $0203 (X)  */
      0xA9, 0x01,             /* lda #$01       */
      0x8D, 0x15, 0x40,       /* sta $4015      */
      0xA9, 0xBF,             /* lda #$BF       */
      0x8D, 0x00, 0x40,       /* sta $4000      */
      0xA9, 0xFD,             /* lda #$FD       */
      0x8D, 0x02, 0x40,       /* sta $4002      */
      0xA9, 0x00,             /* lda #$00       */
      0x8D, 0x03, 0x40,       /* sta $4003      */
      0xA9, 0x1E,             /* lda #$1E       */
      0x8D, 0x01, 0x20,       /* sta $2001      */
      0xA9, 0x80,             /* lda #$80       */
      0x8D, 0x00, 0x20,       /* sta $2000      */
      0x4C, 0x00, 0x00        /* jmp idle (self)*/
   };
   static const unsigned char nmi[] = {
      0xEE, 0x01, 0x02,       /* inc $0201      */
      0xAD, 0x01, 0x02,       /* lda $0201      */
      0xC9, 0x64,             /* cmp #100       */
      0xD0, 0x08,             /* bne +8         */
      0xA9, 0x01,             /* lda #$01       */
      0x8D, 0x00, 0x41,       /* sta $4100      */
      0x8D, 0x05, 0x41,       /* sta $4105      */
      0xAD, 0x01, 0x02,       /* lda $0201      */
      0x29, 0x1F,             /* and #$1F       */
      0xC9, 0x05,             /* cmp #5         */
      0xD0, 0x05,             /* bne +5         */
      0xA9, 0x01,             /* lda #$01       */
      0x8D, 0x06, 0x41,       /* sta $4106      */
      0xA9, 0x00,             /* lda #$00       */
      0x8D, 0x03, 0x20,       /* sta $2003      */
      0xA9, 0x02,             /* lda #$02       */
      0x8D, 0x14, 0x40,       /* sta $4014      */
      0x40                    /* rti            */
   };
   static unsigned char rom[16 + 0x4000 + 0x2000];
   unsigned idle    = 0xC000 + sizeof(reset) - 3;
   unsigned nmi_at  = 0xC000 + sizeof(reset);
   FILE *f;

   memset(rom, 0, sizeof(rom));
   memcpy(rom, "NES\x1A", 4);
   rom[4] = 1; /* 16 KiB PRG */
   rom[5] = 1; /* 8 KiB CHR */
   memcpy(rom + 16, reset, sizeof(reset));
   rom[16 + sizeof(reset) - 2] = (unsigned char)(idle & 0xFF);
   rom[16 + sizeof(reset) - 1] = (unsigned char)(idle >> 8);
   memcpy(rom + 16 + sizeof(reset), nmi, sizeof(nmi));
   /* NMI, RESET, IRQ vectors */
   rom[16 + 0x3FFA] = (unsigned char)(nmi_at & 0xFF);
   rom[16 + 0x3FFB] = (unsigned char)(nmi_at >> 8);
   rom[16 + 0x3FFC] = 0x00;
   rom[16 + 0x3FFD] = 0xC0;
   rom[16 + 0x3FFE] = (unsigned char)(idle & 0xFF);
   rom[16 + 0x3FFF] = (unsigned char)(idle >> 8);

   f = fopen(path, "wb");
   if (!f)
      return 0;
   if (fwrite(rom, 1, sizeof(rom), f) != sizeof(rom))
   {
      fclose(f);
      return 0;
   }
   return fclose(f) == 0;
}

/* An HD pack for the image above, found by the core under the system
 * directory. A sprite addition runs the HD renderer and its addition
 * cache over every sprite tile drawn. The sheet, the background and the
 * BGM are first used at tile 100, well after the warm-up, so a pack that
 * loads them on first use does it while calls are counted. */
#define HDPACK_DIR  "HdPacks"
#define HDPACK_GAME HDPACK_DIR "/play_alloc_test"
#define HDPACK_FILE HDPACK_GAME "/hires.txt"
#define HDPACK_TILE HDPACK_GAME "/tile.dds"
#define HDPACK_BACK HDPACK_GAME "/back.dds"
#define HDPACK_BGM  HDPACK_GAME "/bgm.wav"
#define HDPACK_SFX  HDPACK_GAME "/sfx.wav"

static int make_dir(const char *path)
{
#ifdef _WIN32
   return CreateDirectoryA(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
#else
   char cmd[256];
   sprintf(cmd, "mkdir -p %s", path);
   return system(cmd) == 0;
#endif
}

static void put32(unsigned char *p, unsigned long v)
{
   p[0] = (unsigned char)v;
   p[1] = (unsigned char)(v >> 8);
   p[2] = (unsigned char)(v >> 16);
   p[3] = (unsigned char)(v >> 24);
}

/* Uncompressed 32-bit DDS: opaque, no two neighbours alike. */
static int write_dds(const char *path, unsigned w, unsigned h)
{
   unsigned char hdr[128];
   unsigned char px[4];
   unsigned x, y;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 0;
   memset(hdr, 0, sizeof(hdr));
   memcpy(hdr, "DDS ", 4);
   put32(hdr + 4, 124);
   put32(hdr + 8, 0x100F);
   put32(hdr + 12, h);
   put32(hdr + 16, w);
   put32(hdr + 20, w * 4);
   put32(hdr + 76, 32);
   put32(hdr + 80, 0x41);
   put32(hdr + 88, 32);
   put32(hdr + 92, 0x00FF0000UL);
   put32(hdr + 96, 0x0000FF00UL);
   put32(hdr + 100, 0x000000FFUL);
   put32(hdr + 104, 0xFF000000UL);
   put32(hdr + 108, 0x1000);
   fwrite(hdr, 1, sizeof(hdr), f);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         px[0] = (unsigned char)(x * 7 + 1);
         px[1] = (unsigned char)(y * 5 + 1);
         px[2] = (unsigned char)(x ^ y);
         px[3] = 0xFF;
         fwrite(px, 1, sizeof(px), f);
      }
   return fclose(f) == 0;
}

/* 16-bit mono WAV: a triangle whose period is no whole number of output
 * samples, so a voice resumed a sample or a fraction off is heard. */
static int write_wav(const char *path, unsigned rate, unsigned frames,
      unsigned period)
{
   unsigned char hdr[44];
   unsigned i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 0;
   memset(hdr, 0, sizeof(hdr));
   memcpy(hdr, "RIFF", 4);
   put32(hdr + 4, 36 + frames * 2UL);
   memcpy(hdr + 8, "WAVEfmt ", 8);
   put32(hdr + 16, 16);
   hdr[20] = 1;
   hdr[22] = 1;
   put32(hdr + 24, rate);
   put32(hdr + 28, rate * 2UL);
   hdr[32] = 2;
   hdr[34] = 16;
   memcpy(hdr + 36, "data", 4);
   put32(hdr + 40, frames * 2UL);
   fwrite(hdr, 1, sizeof(hdr), f);
   for (i = 0; i < frames; i++)
   {
      long ph = (long)(i % period) * 2 - (long)period;
      long v  = (ph < 0 ? -ph : ph) * 16000 / (long)period - 8000;
      fputc((int)(v & 0xFF), f);
      fputc((int)((v >> 8) & 0xFF), f);
   }
   return fclose(f) == 0;
}

static int write_hdpack(void)
{
   FILE *f;

   if (!make_dir(HDPACK_DIR) || !make_dir(HDPACK_GAME))
      return 0;
   if (!write_dds(HDPACK_TILE, 32, 16) || !write_dds(HDPACK_BACK, 256, 240)
         || !write_wav(HDPACK_BGM, 32000, 20000, 77)
         || !write_wav(HDPACK_SFX, 22050, 9000, 51))
      return 0;
   f = fopen(HDPACK_FILE, "w");
   if (!f)
      return 0;
   fputs("<ver>108\n<scale>1\n"
         "<addition>1,00000000,8,0,2,00000000,Y\n"
         "<img>tile.dds\n"
         "<tile>0,65,00000000,9,3,1,Y\n"
         "<condition>late,memoryCheckConstant,0201,>,64\n"
         "[late]<background>back.dds,1\n"
         "<bgm>0,1,bgm.wav,300\n"
         "<sfx>0,1,sfx.wav\n", f);
   return fclose(f) == 0;
}

static void remove_hdpack(void)
{
   remove(HDPACK_FILE);
   remove(HDPACK_TILE);
   remove(HDPACK_BACK);
   remove(HDPACK_BGM);
   remove(HDPACK_SFX);
#ifdef _WIN32
   RemoveDirectoryA(HDPACK_GAME);
   RemoveDirectoryA(HDPACK_DIR);
#else
   rmdir(HDPACK_GAME);
   rmdir(HDPACK_DIR);
#endif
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

int main(int argc, char **argv)
{
   core_t c;
   void *lib;
   struct retro_game_info gi;
   unsigned char *state;
   size_t size;
   unsigned long hash_a, hash_b, calls;
   int i, fail = 0, hdpack = 0;

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s core [key=value ...]\n", argv[0]);
      return 2;
   }
   for (i = 2; i < argc && num_options < MAX_OPTIONS; i++)
   {
      char *eq = strchr(argv[i], '=');
      if (!strcmp(argv[i], "--hdpack"))
      {
         hdpack = 1;
         continue;
      }
      if (!eq)
         continue;
      *eq = '\0';
      options[num_options].key   = argv[i];
      options[num_options].value = eq + 1;
      num_options++;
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

   if (!write_rom(ROM_NAME) || (hdpack && !write_hdpack()))
   {
      fprintf(stderr, "cannot write the test content\n");
      return 1;
   }

   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   if (!c.load_game(&gi))
   {
      fprintf(stderr, "load failed\n");
      remove(ROM_NAME);
      if (hdpack)
         remove_hdpack();
      return 1;
   }

   for (i = 0; i < WARM_FRAMES; i++)
      c.run();

   /* The state buffer is the frontend's; it is made before play. */
   heap_counting = 1;
   size = c.serialize_size();
   heap_counting = 0;
   state = (unsigned char *)malloc(size);
   if (!size || !state)
   {
      fprintf(stderr, "FAIL: serialize size %lu\n", (unsigned long)size);
      return 1;
   }

   heap_counting = 1;
   for (i = 0; i < PLAY_FRAMES; i++)
   {
      if (!c.serialize(state, size) || !c.unserialize(state, size))
      {
         heap_counting = 0;
         fprintf(stderr, "FAIL: savestate round trip at frame %d\n", i);
         fail = 1;
         break;
      }
      c.run();
   }
   heap_counting = 0;
   calls = heap_calls;

   if (!HAVE_HEAP_COUNT)
      printf("heap calls during play: not counted on this platform\n");
   else if (calls)
   {
      printf("FAIL: %lu heap calls during play\n", calls);
      fail = 1;
   }
   else
      printf("heap calls during play: 0\n");

   /* Same frames after loading the state they were run from. */
   if (!c.serialize(state, size))
      fail = 1;
   frame_hash = 2166136261UL;
   for (i = 0; i < TRIP_FRAMES; i++)
      c.run();
   hash_a = frame_hash;
   if (!c.unserialize(state, size))
      fail = 1;
   frame_hash = 2166136261UL;
   for (i = 0; i < TRIP_FRAMES; i++)
      c.run();
   hash_b = frame_hash;
   if (hash_a != hash_b)
   {
      printf("FAIL: frames after loading differ (%08lx vs %08lx)\n", hash_a, hash_b);
      fail = 1;
   }
   else
      printf("savestate round trip: same %d frames\n", TRIP_FRAMES);

   c.unload_game();
   c.deinit();
   free(state);
   remove(ROM_NAME);
   if (hdpack)
      remove_hdpack();
   printf("%s\n", fail ? "FAIL" : "PASS");
   return fail;
}
