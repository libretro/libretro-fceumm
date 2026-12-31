/* A state that was loaded must be the state that was saved, with
 * generated images (no external ROMs).
 *
 * Netplay compares checksums of the state on both sides. The side that
 * has gone back and played some frames again must have the same state as
 * the side that has not. Each case writes a few of its board's registers
 * once and then waits. A state is saved and 30 frames are played, then it
 * is loaded and the same frames are played again. The states at the end
 * must be the same, and so must one saved right after the load.
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/state_again.c -o state_again -ldl
 *   ./state_again ./fceumm_libretro.so [first [last]]
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/state_again.c -o state_again.exe
 *   ./state_again.exe ./fceumm_libretro.dll [first [last]]
 *
 * With no number named, it runs the MMC1 and the boards built on it.
 * Others can be named. 5, 19, 69, 85 and 210 are reported too, as their
 * sound takes up its position anew on a load, and so is 157, where a
 * load sets the end of the barcode. */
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

#define PRG_SIZE    0x20000
#define CHR_SIZE    0x8000
#define WARM_FRAMES 60
#define PLAY_FRAMES 30

static void *lib;
static unsigned char image[16 + PRG_SIZE + CHR_SIZE];

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd & 0xFFFF)
   {
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      default:
         return false;
   }
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch) { }
static void audio_cb(int16_t l, int16_t r) { }
static size_t batch_cb(const int16_t *data, size_t frames) { return frames; }
static void poll_cb(void) { }
static int16_t input_cb(unsigned p, unsigned d, unsigned i, unsigned id) { return 0; }

static void *sym(const char *name)
{
   void *p;
#ifdef _WIN32
   FARPROC f = GetProcAddress((HMODULE)lib, name);
   memcpy(&p, &f, sizeof(p));
#else
   p = dlsym(lib, name);
#endif
   if (!p)
   {
      fprintf(stderr, "no symbol %s\n", name);
      exit(2);
   }
   return p;
}

#define GET(fn) { void *p_ = sym(#fn); memcpy(&p_##fn, &p_, sizeof(p_)); }

static void (*p_retro_set_environment)(retro_environment_t);
static void (*p_retro_set_video_refresh)(retro_video_refresh_t);
static void (*p_retro_set_audio_sample)(retro_audio_sample_t);
static void (*p_retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
static void (*p_retro_set_input_poll)(retro_input_poll_t);
static void (*p_retro_set_input_state)(retro_input_state_t);
static void (*p_retro_init)(void);
static void (*p_retro_run)(void);
static bool (*p_retro_load_game)(const struct retro_game_info *);
static void (*p_retro_unload_game)(void);
static size_t (*p_retro_serialize_size)(void);
static bool (*p_retro_serialize)(void *, size_t);
static bool (*p_retro_unserialize)(const void *, size_t);

static void make_image(int mapper)
{
   /* INC writes the old value and then the new one, in two cycles. The
    * byte that it reads is $80, so a board like the MMC1 is reset. */
   static const unsigned char code[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A,             /* SEI CLD LDX #$FF TXS */
      0xEE, 0x00, 0x80,                         /* INC $8000 */
      0xA9, 0x01, 0x8D, 0x00, 0xA0,             /* LDA #1, STA $A000 */
      0x4C, 0x00, 0xFF                          /* JMP $FF00 */
   };
   unsigned char *prg = image + 16;
   size_t at;

   memset(image, 0, sizeof(image));
   memcpy(image, "NES\x1A", 4);
   image[4] = PRG_SIZE / 0x4000;
   image[5] = CHR_SIZE / 0x2000;
   image[6] = (unsigned char)((mapper & 0x0F) << 4);
   image[7] = (unsigned char)((mapper & 0xF0) | 0x08);   /* NES 2.0 */
   image[8] = (unsigned char)(mapper >> 8);
   image[10] = 7;                                        /* 8K PRG RAM */

   /* The same 8K in every bank: any of them may be the first one seen. */
   for (at = 0; at < PRG_SIZE; at += 0x2000)
   {
      prg[at] = 0x80;
      memcpy(prg + at + 0x1E00, code, sizeof(code));
      prg[at + 0x1F00] = 0x4C;                           /* JMP $FF00 */
      prg[at + 0x1F02] = 0xFF;
      prg[at + 0x1FFA] = 0x00; prg[at + 0x1FFB] = 0xFF;
      prg[at + 0x1FFC] = 0x00; prg[at + 0x1FFD] = 0xFE;
      prg[at + 0x1FFE] = 0x00; prg[at + 0x1FFF] = 0xFF;
   }
}

static void run(int frames)
{
   while (frames--)
      p_retro_run();
}

/* The first value of the state that differs: chunks of a type, a size
 * and entries of a name, a size and the data. */
static void name_difference(const unsigned char *a, const unsigned char *b, size_t size)
{
   size_t at = 16;
   while (at + 5 <= size)
   {
      size_t len = a[at + 1] | (a[at + 2] << 8) | ((size_t)a[at + 3] << 16) | ((size_t)a[at + 4] << 24);
      size_t p   = at + 5;
      size_t end = p + len;
      if (end > size || (!len && !a[at]))
         return;
      while (p + 8 <= end)
      {
         size_t n = a[p + 4] | (a[p + 5] << 8) | ((size_t)a[p + 6] << 16);
         if (p + 8 + n > end)
            break;
         if (memcmp(a + p + 8, b + p + 8, n))
            printf(" %.4s", (const char *)a + p);
         p += 8 + n;
      }
      at = end;
   }
}

/* 1 if the states differ, 0 if they do not, -1 if the image is not taken. */
static int check(int mapper)
{
   struct retro_game_info game;
   unsigned char *start, *again, *plain, *replay;
   size_t size;
   int bad = 0;

   make_image(mapper);
   memset(&game, 0, sizeof(game));
   game.path = "state_again.nes";
   game.data = image;
   game.size = sizeof(image);
   if (!p_retro_load_game(&game))
      return -1;

   run(WARM_FRAMES);
   size   = p_retro_serialize_size();
   start  = (unsigned char *)calloc(4, size);
   again  = start + size;
   plain  = again + size;
   replay = plain + size;

   p_retro_serialize(start, size);
   run(PLAY_FRAMES);
   p_retro_serialize(plain, size);

   p_retro_unserialize(start, size);
   p_retro_serialize(again, size);
   run(PLAY_FRAMES);
   p_retro_serialize(replay, size);

   if (memcmp(start, again, size) || memcmp(plain, replay, size))
   {
      bad = 1;
      printf("mapper %d: not the same after a load:", mapper);
      name_difference(plain, replay, size);
      printf(" |");
      name_difference(start, again, size);
      printf("\n");
   }
   free(start);
   p_retro_unload_game();
   return bad;
}

int main(int argc, char **argv)
{
   static const int mmc1[] = { 1, 105, 155, 323, 342, 374, 404 };
   int bad = 0, ran = 0, count, i;
   int first = argc > 2 ? atoi(argv[2]) : 0;
   int last  = argc > 3 ? atoi(argv[3]) : first;

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s core [first [last]]\n", argv[0]);
      return 2;
   }
   lib = LIB_OPEN(argv[1]);
   if (!lib)
   {
      fprintf(stderr, "cannot open %s\n", argv[1]);
      return 2;
   }
   GET(retro_set_environment);
   GET(retro_set_video_refresh);
   GET(retro_set_audio_sample);
   GET(retro_set_audio_sample_batch);
   GET(retro_set_input_poll);
   GET(retro_set_input_state);
   GET(retro_init);
   GET(retro_run);
   GET(retro_load_game);
   GET(retro_unload_game);
   GET(retro_serialize_size);
   GET(retro_serialize);
   GET(retro_unserialize);

   p_retro_set_environment(env_cb);
   p_retro_set_video_refresh(video_cb);
   p_retro_set_audio_sample(audio_cb);
   p_retro_set_audio_sample_batch(batch_cb);
   p_retro_set_input_poll(poll_cb);
   p_retro_set_input_state(input_cb);
   p_retro_init();

   count = argc > 2 ? last - first + 1 : (int)(sizeof(mmc1) / sizeof(mmc1[0]));
   for (i = 0; i < count; i++)
   {
      int r = check(argc > 2 ? first + i : mmc1[i]);
      if (r >= 0)
         ran++;
      if (r > 0)
         bad++;
   }
   printf("%d mappers, %d not the same after a load\n", ran, bad);
   return bad ? 1 : 0;
}
