/* HD pack behaviour next to the console's own state, with generated NROM and
 * mapper 19 images and packs (no external ROMs). Each case is one image
 * with a pack:
 *
 *   frames     a frameRange condition shows the same pictures when every
 *              frame is run ahead (run, save, run, load) as in plain play
 *   watch      a pack that watches a mapper register ($4800 of mapper
 *              19, which steps an address when read) leaves the game's
 *              state as it is with a pack that does not
 *   line0      sprites below the picture do not show on its top line
 *   limit      disableSpriteLimit draws all sprites of a line, though
 *              the core option says to keep the limit
 *   reset      after a reset the pack shows what the PPU does: nothing
 *   column     a background tile is replaced in all of the picture, on
 *              every line of every frame
 *   nobg       with CHR RAM, a background that is switched off is gone
 *   blend      translucent, added and subtracted images give the colours
 *              worked out here, on any byte order
 *   order      of two tiles for the same key the first one is drawn
 *   fallback   automaticFallbackTiles draws a tile the pack defines for
 *              one that looks the same, and <fallback> goes before it
 *   names      of two conditions with one name the first one counts
 *   chain      of many tiles for one key the first one whose conditions
 *              hold is drawn, whichever kind of condition rules out others
 *   sprites    a sprite behind the background, and one with its tile in
 *              the CHR RAM of a board that has CHR ROM too, show as they
 *              are where the pack replaces nothing
 *   lent       a buffer the frontend lends gets the picture that goes to
 *              the core's own one without, with lines cropped too, and
 *              one that is slow to read is not used
 *   png        a PNG image shows the colours it stores, whatever gamma it
 *              names
 *   webp       a WebP image does too, whatever profile it carries
 *   wav        a WAV file plays at its level, on any byte order, with other
 *              chunks before its samples too, as far as the file goes, and
 *              one with a header that makes no sense does no harm
 *   malformed  packs with numbers far out of range, or missing, load and
 *              run, and what they place outside the picture stays there
 *
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/hdpack_state.c -o hdpack_state -ldl
 *   ./hdpack_state ./fceumm_libretro.so
 * MSYS2 MINGW64:
 *   cc -std=c89 -pedantic -Wall -O1 \
 *      -Isrc/drivers/libretro/libretro-common/include \
 *      tests/hdpack_state.c -o hdpack_state.exe
 *   ./hdpack_state.exe ./fceumm_libretro.dll */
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

#define ROM_NAME   "hdpack_state_test.nes"
#define PACK_DIR   "HdPacks"
#define PACK_GAME  PACK_DIR "/hdpack_state_test"
#define PACK_FILE  PACK_GAME "/hires.txt"
#define PACK_IMAGE PACK_GAME "/a.dds"
#define PACK_PNG   PACK_GAME "/a.png"
#define PACK_WEBP  PACK_GAME "/a.webp"
#define PACK_WAV   PACK_GAME "/a.wav"

#define WIDTH      256
#define HEIGHT     240
#define WARM       30
#define FRAMES     100
#define IMAGE      0x0032C864UL   /* the one colour of a.dds */

/* ---- frontend ---- */

static unsigned long picture[HEIGHT * WIDTH];
static int pixel_bytes = 2;
static unsigned int lent[HEIGHT][WIDTH + 8];
static int lend;              /* 1 lends it, 2 lends it as slow to read */
static const void *shown;     /* where the picture was */
static const char *crop = "0";
static short last_sound[2];

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned x, y;
   memset(picture, 0, sizeof(picture));
   shown = data;
   if (!data || pixel_bytes != 4)
      return;
   for (y = 0; y < h && y < HEIGHT; y++)
   {
      const unsigned int *row = (const unsigned int *)
            ((const char *)data + y * pitch);
      for (x = 0; x < w && x < WIDTH; x++)
         picture[y * WIDTH + x] = row[x] & 0xFFFFFFUL;
   }
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n)
{
   if (n)
   {
      last_sound[0] = d[n * 2 - 2];
      last_sound[1] = d[n * 2 - 1];
   }
   return n;
}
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
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;
         if (!strcmp(var->key, "fceumm_overscan_v_top"))
         {
            var->value = crop;
            return true;
         }
         if (strcmp(var->key, "fceumm_nospritelimit"))
            return false;
         var->value = "disabled";
         return true;
      }
      case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
      {
         struct retro_framebuffer *fb = (struct retro_framebuffer *)data;
         if (!lend || fb->width != WIDTH || fb->height > HEIGHT)
            return false;
         fb->data         = lent[0];
         fb->pitch        = sizeof(lent[0]);
         fb->format       = RETRO_PIXEL_FORMAT_XRGB8888;
         fb->memory_flags = lend == 1 ? RETRO_MEMORY_TYPE_CACHED : 0;
         return true;
      }
      default:
         return false;
   }
}

/* ---- generated content ---- */

static unsigned char prg[0x8000];
static unsigned at;

static void op(const unsigned char *p, unsigned n)
{
   memcpy(prg + at, p, n);
   at += n;
}

static void store(unsigned v, unsigned addr)
{
   unsigned char b[5];
   b[0] = 0xA9;                      /* lda #v    */
   b[1] = (unsigned char)v;
   b[2] = 0x8D;                      /* sta addr  */
   b[3] = (unsigned char)addr;
   b[4] = (unsigned char)(addr >> 8);
   op(b, 5);
}

/* CHR RAM, all zero, and the background off from frame 32 on. */
static int chr_ram;

/* Loops track 1 at full volume, and keeps the emphasis bits on. */
static int music;

/* `count` solid sprites side by side with their tops at `y`, moving right
 * a pixel a frame. The code is in every 8 KiB bank,
 * so it runs whichever bank the board has at $C000. */
static int behind;           /* put sprites behind the background */

static int write_rom(int mapper, unsigned y, unsigned count)
{
   static const unsigned char start[] = {
      0x78, 0xD8, 0xA2, 0xFF, 0x9A,  /* sei cld ldx #$FF txs     */
      0xA2, 0x00, 0xA9, 0xF8,        /* ldx #0 lda #$F8          */
      0x9D, 0x00, 0x02, 0xE8,        /* sta $0200,x  inx         */
      0xD0, 0xFA };                  /* bne -6                   */
   static const unsigned char nmi[] = {
      0xE6, 0x10, 0xA5, 0x10,        /* inc $10  lda $10         */
      0x8D, 0x00, 0x48,              /* sta $4800                */
      0xEE, 0x03, 0x02,              /* inc $0203                */
      0xA9, 0x00, 0x8D, 0x03, 0x20,  /* lda #0  sta $2003        */
      0xA9, 0x02, 0x8D, 0x14, 0x40,  /* lda #2  sta $4014        */
      0x40 };                        /* rti                      */
   static const unsigned char nmi_off[] = {
      0xA5, 0x10, 0x29, 0x20,        /* lda $10  and #$20        */
      0xF0, 0x05,                    /* beq +5                   */
      0xA9, 0x10, 0x8D, 0x01, 0x20,  /* lda #$10  sta $2001      */
      0x40 };                        /* rti                      */
   static unsigned char chr[0x2000];
   unsigned char hdr[16];
   unsigned i, idle, nmi_at;
   FILE *f;

   memset(prg, 0, sizeof(prg));
   at = 0;
   op(start, sizeof(start));
   if (mapper == 19)
      store(0x80, 0xF800);           /* sound RAM 0, step on access */
   store(0x3F, 0x2006);
   store(0x00, 0x2006);
   for (i = 0; i < 32; i++)
      store(i < 16 || !(i & 3) ? 0x00 : 0x16, 0x2007);
   for (i = 0; i < count; i++)
   {
      store(y, 0x200 + i * 4);
      store(1, 0x201 + i * 4);
      store(behind ? 0x20 : 0, 0x202 + i * 4);
      store(8 + i * 16, 0x203 + i * 4);
   }
   if (mapper == 119)                /* tiles 0 and 1 in its CHR RAM */
   {
      store(0x00, 0x8000);
      store(0x40, 0x8001);
      store(0x00, 0x2006);
      store(0x00, 0x2006);
      for (i = 0; i < 32; i++)
         store(i < 16 ? 0x00 : 0xFF, 0x2007);
   }
   store(0x00, 0x2005);
   store(0x00, 0x2005);
   if (music)
   {
      store(0x01, 0x4100);
      store(0xFF, 0x4102);
      store(0x01, 0x4105);
   }
   store(music ? 0xBE : 0x1E, 0x2001);
   store(0x80, 0x2000);
   idle          = 0xC000 + at;
   prg[at]       = 0x4C;             /* jmp self */
   prg[at + 1]   = (unsigned char)idle;
   prg[at + 2]   = (unsigned char)(idle >> 8);
   at           += 3;
   nmi_at        = 0xC000 + at;
   op(nmi, sizeof(nmi) - (chr_ram ? 1 : 0));
   if (chr_ram)
      op(nmi_off, sizeof(nmi_off));
   for (i = 1; i < 4; i++)
      memcpy(prg + i * 0x2000, prg, 0x400);
   prg[0x7FFA] = (unsigned char)nmi_at;
   prg[0x7FFB] = (unsigned char)(nmi_at >> 8);
   prg[0x7FFC] = 0x00;
   prg[0x7FFD] = 0xC0;
   prg[0x7FFE] = (unsigned char)idle;
   prg[0x7FFF] = (unsigned char)(idle >> 8);

   memset(chr, 0, sizeof(chr));
   memset(chr + 16, 0xFF, 3 * 16);    /* tiles 1 to 3 look the same */
   memset(hdr, 0, sizeof(hdr));
   memcpy(hdr, "NES\x1A", 4);
   hdr[4] = 2;
   hdr[5] = (unsigned char)(chr_ram ? 0 : 1);
   hdr[6] = (unsigned char)((mapper & 15) << 4);
   hdr[7] = (unsigned char)(mapper & 0xF0);

   f = fopen(ROM_NAME, "wb");
   if (!f)
      return 0;
   fwrite(hdr, 1, sizeof(hdr), f);
   fwrite(prg, 1, sizeof(prg), f);
   if (!chr_ram)
      fwrite(chr, 1, sizeof(chr), f);
   return fclose(f) == 0;
}

static void put32(unsigned char *p, unsigned long v)
{
   p[0] = (unsigned char)v;
   p[1] = (unsigned char)(v >> 8);
   p[2] = (unsigned char)(v >> 16);
   p[3] = (unsigned char)(v >> 24);
}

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

/* A pack of one 256x240 picture in one colour, with the given lines. */
static unsigned long image_argb = 0xFF000000UL | IMAGE;

static int write_pack(const char *lines)
{
   unsigned char hdr[128];
   unsigned char px[4];
   long i;
   FILE *f;

   if (!make_dir(PACK_DIR) || !make_dir(PACK_GAME))
      return 0;
   f = fopen(PACK_IMAGE, "wb");
   if (!f)
      return 0;
   memset(hdr, 0, sizeof(hdr));
   memcpy(hdr, "DDS ", 4);
   put32(hdr + 4, 124);
   put32(hdr + 8, 0x100F);
   put32(hdr + 12, HEIGHT);
   put32(hdr + 16, WIDTH);
   put32(hdr + 20, WIDTH * 4);
   put32(hdr + 76, 32);
   put32(hdr + 80, 0x41);
   put32(hdr + 88, 32);
   put32(hdr + 92, 0x00FF0000UL);
   put32(hdr + 96, 0x0000FF00UL);
   put32(hdr + 100, 0x000000FFUL);
   put32(hdr + 104, 0xFF000000UL);
   put32(hdr + 108, 0x1000);
   fwrite(hdr, 1, sizeof(hdr), f);
   put32(px, image_argb);
   for (i = 0; i < (long)WIDTH * HEIGHT; i++)
      fwrite(px, 1, sizeof(px), f);
   if (fclose(f))
      return 0;

   f = fopen(PACK_FILE, "w");
   if (!f)
      return 0;
   fprintf(f, "<ver>108\n<scale>1\n%s", lines);
   return fclose(f) == 0;
}

static void remove_files(void)
{
   remove(ROM_NAME);
   remove(PACK_FILE);
   remove(PACK_IMAGE);
   remove(PACK_PNG);
   remove(PACK_WEBP);
   remove(PACK_WAV);
#ifdef _WIN32
   RemoveDirectoryA(PACK_GAME);
   RemoveDirectoryA(PACK_DIR);
#else
   remove(PACK_GAME);
   remove(PACK_DIR);
#endif
}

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
   void (*reset)(void);
   void (*run)(void);
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
} core_t;

static core_t c;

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

static int start_game(void)
{
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_NAME;
   c.set_environment(env_cb);
   c.init();
   c.set_video_refresh(video_cb);
   c.set_audio_sample(audio_cb);
   c.set_audio_sample_batch(audio_batch_cb);
   c.set_input_poll(input_poll_cb);
   c.set_input_state(input_state_cb);
   if (c.load_game(&gi))
      return 1;
   printf("FAIL: load\n");
   c.deinit();
   return 0;
}

static void stop_game(void)
{
   c.unload_game();
   c.deinit();
}

static void run_frames(int n)
{
   while (n-- > 0)
      c.run();
}

static unsigned long hash_picture(void)
{
   unsigned long h = 2166136261UL;
   long i;
   for (i = 0; i < (long)WIDTH * HEIGHT; i++)
      h = ((h ^ picture[i]) * 16777619UL) & 0xFFFFFFFFUL;
   return h;
}

/* Pixels of one line, or of the whole picture for -1, in the image's
 * colour. */
static unsigned count_image(int line)
{
   unsigned n = 0;
   long i   = line < 0 ? 0 : (long)line * WIDTH;
   long end = line < 0 ? (long)WIDTH * HEIGHT : i + WIDTH;
   for (; i < end; i++)
      if (picture[i] == IMAGE)
         n++;
   return n;
}

/* ---- cases ---- */

static int test_frames(void)
{
   static unsigned long plain[FRAMES];
   unsigned char *first, *state;
   size_t size;
   int i, shown = 0, bad = 0;

   if (!write_rom(0, 100, 1) || !write_pack(
            "<condition>f,frameRange,32,16\n[f]<background>a.dds,1\n")
         || !start_game())
      return 1;
   run_frames(WARM);
   size  = c.serialize_size();
   first = (unsigned char *)malloc(size);
   state = (unsigned char *)malloc(size);
   if (!first || !state || !c.serialize(first, size))
      bad = 1;
   for (i = 0; i < FRAMES && !bad; i++)
   {
      c.run();
      plain[i] = hash_picture();
      if (count_image(-1))
         shown++;
   }
   if (!bad && (!shown || shown == FRAMES))
   {
      printf("FAIL: frames: shown in %d of %d frames\n", shown, FRAMES);
      bad = 1;
   }
   else if (!bad)
   {
      c.unserialize(first, size);
      for (i = 0; i < FRAMES; i++)
      {
         c.run();
         if (hash_picture() != plain[i])
            bad++;
         c.serialize(state, size);
         c.run();
         c.unserialize(state, size);
      }
      if (bad)
         printf("FAIL: frames: %d of %d differ under run-ahead\n", bad, FRAMES);
   }
   free(first);
   free(state);
   stop_game();
   return bad != 0;
}

static int test_watch(void)
{
   unsigned char *state[2];
   size_t size[2];
   int i, bad = 0;

   for (i = 0; i < 2; i++)
   {
      state[i] = NULL;
      size[i]  = 0;
      if (!write_rom(19, 100, 1) || !write_pack(i
               ? "<condition>m,memoryCheckConstant,4800,==,5\n"
                 "[m]<background>a.dds,1\n"
               : "<condition>m,memoryCheckConstant,0010,==,5\n"
                 "[m]<background>a.dds,1\n")
            || !start_game())
         return 1;
      run_frames(WARM);
      size[i]  = c.serialize_size();
      state[i] = (unsigned char *)malloc(size[i]);
      if (!state[i] || !c.serialize(state[i], size[i]))
         bad = 1;
      stop_game();
   }
   if (bad || size[0] != size[1] || memcmp(state[0], state[1], size[0]))
   {
      printf("FAIL: watch: watching a register changes the game\n");
      bad = 1;
   }
   free(state[0]);
   free(state[1]);
   return bad;
}

static int test_line0(void)
{
   unsigned n = 0;
   int i;
   if (!write_rom(0, 236, 1) || !write_pack(
            "<img>a.dds\n<tile>0,1,00000000,0,0,1,Y\n") || !start_game())
      return 1;
   for (i = 0; i < WARM * 2; i++)
   {
      c.run();
      n += count_image(0);
   }
   if (n)
      printf("FAIL: line0: %u sprite pixels on the top line\n", n);
   else if (count_image(HEIGHT - 1) != 8)
   {
      printf("FAIL: line0: the sprite is not on the bottom line\n");
      n = 1;
   }
   stop_game();
   return n != 0;
}

static int test_limit(void)
{
   unsigned n;
   if (!write_rom(0, 100, 12) || !write_pack("<options>disableSpriteLimit\n"
            "<img>a.dds\n<tile>0,1,00000000,0,0,1,Y\n") || !start_game())
      return 1;
   run_frames(4);
   n = count_image(104);
   if (n != 96)
      printf("FAIL: limit: %u of 96 sprite pixels on the line\n", n);
   stop_game();
   return n != 96;
}

static int test_reset(void)
{
   unsigned n;
   long i;
   int bad = 0;
   if (!write_rom(0, 100, 1) || !write_pack("<img>a.dds\n"
            "<tile>0,1,00000000,0,0,1,Y\n") || !start_game())
      return 1;
   run_frames(WARM);
   n = count_image(-1);
   c.reset();
   c.run();
   for (i = 1; i < (long)WIDTH * HEIGHT; i++)
      if (picture[i] != picture[0])
         bad = 1;
   if (n != 64 || bad)
   {
      printf("FAIL: reset: the frame before the reset is still shown\n");
      bad = 1;
   }
   stop_game();
   return bad;
}

typedef struct
{
   const char *lines;
   unsigned pixels;     /* in the image's colour, after a few frames */
} pack_case;

static int test_packs(const char *name, const pack_case *list, int count)
{
   int i, bad = 0;
   for (i = 0; i < count; i++)
   {
      unsigned n;
      /* A core that crashes leaves this as the last thing printed. */
      printf("%s %d\n", name, i);
      fflush(stdout);
      if (!write_rom(0, 100, 1) || !write_pack(list[i].lines)
            || !start_game())
         return 1;
      run_frames(6);
      n = count_image(-1);
      if (n != list[i].pixels)
      {
         printf("FAIL: %s %d: %u pixels, not %u\n", name, i, n,
               list[i].pixels);
         bad = 1;
      }
      stop_game();
   }
   return bad;
}

static int test_column(void)
{
   int i, bad = 0;
   if (!write_rom(0, 100, 1) || !write_pack("<img>a.dds\n"
            "<tile>0,0,00000000,0,0,1,Y\n") || !start_game())
      return 1;
   run_frames(4);
   for (i = 0; i < FRAMES; i++)
   {
      c.run();
      if (count_image(-1) != 256 * 240 - 64)     /* all but the sprite */
         bad++;
   }
   if (bad)
      printf("FAIL: column: tiles missing in %d of %d frames\n", bad, FRAMES);
   stop_game();
   return bad != 0;
}

static int test_nobg(void)
{
   unsigned on, off;
   int ok;
   chr_ram = 1;
   ok = write_rom(0, 100, 1) && write_pack("<img>a.dds\n"
         "<tile>0,00000000000000000000000000000000,00000000,0,0,1,Y\n")
      && start_game();
   chr_ram = 0;
   if (!ok)
      return 1;
   run_frames(20);
   on = count_image(-1);
   run_frames(30);
   off = count_image(-1);
   stop_game();
   if (on == 256 * 240 && off == 64)             /* the sprite stays */
      return 0;
   printf("FAIL: nobg: %u pixels with the background, %u without\n", on, off);
   return 1;
}

static int test_sprites(void)
{
   static const int mappers[] = { 0, 119 };
   int i, ok, bad = 0;
   for (i = 0; i < 2; i++)
   {
      long at;
      unsigned n = 0;
      behind = !i;
      ok     = write_rom(mappers[i], 100, 1) && write_pack("") && start_game();
      behind = 0;
      if (!ok)
         return 1;
      run_frames(WARM);
      for (at = 1; at < (long)WIDTH * HEIGHT; at++)
         if (picture[at] != picture[0])
            n++;
      stop_game();
      if (n != 64)
      {
         printf("FAIL: sprites: mapper %d shows %u of 64 pixels\n",
               mappers[i], n);
         bad = 1;
      }
   }
   return bad;
}

/* One colour channel of a pixel after an image went over it. */
static unsigned long blended(unsigned long under, unsigned long argb,
      const char *mode, int shift)
{
   long a = (long)(argb >> 24);
   long o = (long)((under >> shift) & 0xFF);
   long c = (((long)((argb >> shift) & 0xFF)) * (a + 1)) >> 8;
   if (!strcmp(mode, "Add"))
      c = o + c;
   else if (!strcmp(mode, "Subtract"))
      c = o - c;
   else
      c = c + ((o * (256 - a)) >> 8);
   if (c > 255)
      c = 255;
   if (c < 0)
      c = 0;
   return (unsigned long)c << shift;
}

static int test_blend(void)
{
   static const char *const modes[] = { "Alpha", "Add", "Subtract" };
   static const unsigned long images[] = {
      0x80C86414UL, 0xFE10F0A0UL, 0x01FFFFFFUL, 0x40103050UL };
   unsigned long under = 0;
   int i, m, bad = 0;

   for (i = -1; i < 4; i++)
      for (m = 0; m < 3; m++)
      {
         char lines[64];
         unsigned long want;
         sprintf(lines, "<background>a.dds,1,0,0,10,0,0,%s\n", modes[m]);
         image_argb = i < 0 ? 0 : images[i];
         if (!write_rom(0, 100, 1) || !write_pack(lines) || !start_game())
            return 1;
         run_frames(6);
         stop_game();
         if (i < 0)
         {
            under = picture[0];
            continue;
         }
         want = blended(under, images[i], modes[m], 16)
            | blended(under, images[i], modes[m], 8)
            | blended(under, images[i], modes[m], 0);
         if (picture[0] != want)
         {
            printf("FAIL: blend: %s %08lx over %06lx is %06lx, not %06lx\n",
                  modes[m], images[i], under, picture[0], want);
            bad = 1;
         }
      }
   image_argb = 0xFF000000UL | IMAGE;
   return bad;
}

static int test_order(void)
{
   /* The tile at 9999,9999 is not on the image and draws nothing. */
   static const pack_case list[] = {
      { "<img>a.dds\n<tile>0,1,00000000,0,0,1,Y\n"
        "<tile>0,1,00000000,9999,9999,1,Y\n", 64 },
      { "<img>a.dds\n<tile>0,1,00000000,9999,9999,1,Y\n"
        "<tile>0,1,00000000,0,0,1,Y\n", 0 }
   };
   return test_packs("order", list, 2);
}

static int test_fallback(void)
{
   /* The sprite is tile 1. */
#define AUTO "<options>automaticFallbackTiles\n<img>a.dds\n"
   static const pack_case list[] = {
      { "<img>a.dds\n<tile>0,2,00000000,0,0,1,Y\n", 0 },
      { AUTO "<tile>0,2,00000000,0,0,1,Y\n", 64 },
      { AUTO "<tile>0,4,00000000,0,0,1,Y\n", 0 },
      { AUTO "<tile>0,3,00000000,9999,9999,1,Y\n"
             "<tile>0,2,00000000,0,0,1,Y\n", 0 },
      { AUTO "<fallback>1,2\n<tile>0,3,00000000,9999,9999,1,Y\n"
             "<tile>0,2,00000000,0,0,1,Y\n", 64 },
      { "<img>a.dds\n<fallback>1,3\n<fallback>1,4\n"
        "<tile>0,4,00000000,0,0,1,Y\n", 64 }
   };
#undef AUTO
   return test_packs("fallback", list, (int)(sizeof(list) / sizeof(list[0])));
}

static int test_names(void)
{
   static const pack_case list[] = {
      { "<condition>c,frameRange,9,0\n<condition>c,frameRange,9,9\n"
        "<img>a.dds\n[c]<tile>0,1,00000000,0,0,1,Y\n", 64 },
      { "<condition>c,frameRange,9,9\n<condition>c,frameRange,9,0\n"
        "<img>a.dds\n[c]<tile>0,1,00000000,0,0,1,Y\n", 0 }
   };
   return test_packs("names", list, 2);
}

static int test_chain(void)
{
   /* $0010 counts frames from 1. Tiles at 9999,9999 draw nothing. */
#define CONDS "<condition>no,memoryCheckConstant,0010,==,F0\n" \
              "<condition>yes,memoryCheckConstant,0010,>,0\n" \
              "<condition>left,positionCheckX,<,128\n" \
              "<condition>right,positionCheckX,>=,128\n<img>a.dds\n"
   static const pack_case list[] = {
      { CONDS "[no]<tile>0,1,00000000,9999,9999,1,Y\n"
              "[right&yes]<tile>0,1,00000000,9999,9999,1,Y\n"
              "[no&left]<tile>0,1,00000000,9999,9999,1,Y\n"
              "[left&yes]<tile>0,1,00000000,0,0,1,Y\n"
              "<tile>0,1,00000000,9999,9999,1,Y\n", 64 },
      { CONDS "[no]<tile>0,1,00000000,0,0,1,Y\n"
              "[yes&left]<tile>0,1,00000000,9999,9999,1,Y\n"
              "[yes]<tile>0,1,00000000,0,0,1,Y\n", 0 },
      { CONDS "[no]<tile>0,1,00000000,0,0,1,Y\n"
              "[no&left]<tile>0,1,00000000,0,0,1,Y\n", 0 }
   };
#undef CONDS
   return test_packs("chain", list, (int)(sizeof(list) / sizeof(list[0])));
}

static int test_lent(void)
{
   static const char *const crops[] = { "0", "8" };
   static unsigned long own[WIDTH * HEIGHT];
   int i, k, bad = 0;

   if (!write_pack("<img>a.dds\n<tile>0,1,00000000,0,0,1,Y\n"))
      return 1;
   for (i = 0; i < 2; i++)
   {
      for (k = 0; k < 3; k++)
      {
         music = 1;                  /* for its emphasis bits */
         crop  = crops[i];
         lend  = k;
         if (!write_rom(0, 100, 1) || !start_game())
            return 1;
         run_frames(10);
         if (!k)
            memcpy(own, picture, sizeof(own));
         if ((shown == lent[0]) != (k == 1))
         {
            printf("FAIL: lent: crop %s, the buffer was %sused\n", crop,
                  k == 1 ? "not " : "");
            bad = 1;
         }
         if (memcmp(own, picture, sizeof(own)))
         {
            printf("FAIL: lent: crop %s, another picture\n", crop);
            bad = 1;
         }
         stop_game();
      }
   }
   crop  = "0";
   lend  = 0;
   music = 0;
   return bad;
}

static void put32_be(unsigned char *p, unsigned long v)
{
   p[0] = (unsigned char)(v >> 24);
   p[1] = (unsigned char)(v >> 16);
   p[2] = (unsigned char)(v >> 8);
   p[3] = (unsigned char)v;
}

static void write_chunk(FILE *f, const char *name, unsigned char *data,
      unsigned size)
{
   unsigned char word[4];
   unsigned long crc = 0xFFFFFFFFUL;
   unsigned i, k;

   for (i = 0; i < size + 4; i++)
   {
      crc ^= i < 4 ? (unsigned char)name[i] : data[i - 4];
      for (k = 0; k < 8; k++)
         crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320UL : 0);
   }
   put32_be(word, size);
   fwrite(word, 1, 4, f);
   fwrite(name, 1, 4, f);
   fwrite(data, 1, size, f);
   put32_be(word, crc ^ 0xFFFFFFFFUL);
   fwrite(word, 1, 4, f);
}

/* 256x240, one bit per pixel, all of it colour 0 of the palette. */
static int write_png(unsigned long gamma)
{
   static unsigned char idat[7 + HEIGHT * (1 + WIDTH / 8) + 4];
   unsigned char data[13];
   unsigned size = HEIGHT * (1 + WIDTH / 8);
   FILE *f       = fopen(PACK_PNG, "wb");

   if (!f)
      return 0;
   fwrite("\x89PNG\r\n\x1A\n", 1, 8, f);
   memset(data, 0, sizeof(data));
   put32_be(data, WIDTH);
   put32_be(data + 4, HEIGHT);
   data[8] = 1;
   data[9] = 3;
   write_chunk(f, "IHDR", data, 13);
   if (gamma)
   {
      put32_be(data, gamma);
      write_chunk(f, "gAMA", data, 4);
   }
   data[0] = (unsigned char)(IMAGE >> 16);
   data[1] = (unsigned char)(IMAGE >> 8);
   data[2] = (unsigned char)IMAGE;
   write_chunk(f, "PLTE", data, 3);
   memset(idat, 0, sizeof(idat));     /* one stored block of zeros */
   idat[0] = 0x78;
   idat[1] = 0x01;
   idat[2] = 0x01;
   idat[3] = (unsigned char)size;
   idat[4] = (unsigned char)(size >> 8);
   idat[5] = (unsigned char)~idat[3];
   idat[6] = (unsigned char)~idat[4];
   put32_be(idat + 7 + size, ((unsigned long)size << 16) | 1);
   write_chunk(f, "IDAT", idat, sizeof(idat));
   write_chunk(f, "IEND", data, 0);
   return fclose(f) == 0;
}

static int test_png(void)
{
   static const unsigned long gammas[] = { 0, 45455UL, 100000UL };
   unsigned i;
   int bad = 0;

   for (i = 0; i < sizeof(gammas) / sizeof(gammas[0]); i++)
   {
      if (!write_rom(0, 100, 1) || !write_pack("<background>a.png,1\n")
            || !write_png(gammas[i]) || !start_game())
         return 1;
      run_frames(6);
      stop_game();
      if (picture[0] != IMAGE)
      {
         printf("FAIL: png: gamma %lu shows %06lx, not %06lx\n", gammas[i],
               picture[0], IMAGE);
         bad = 1;
      }
   }
   return bad;
}

/* sRGB's primaries with linear curves, so that a decoder that follows it
 * changes the colours. */
#define ICC_SIZE (132 + 6 * 12 + 3 * 20 + 16)

static void make_icc(unsigned char *p)
{
   static const char tags[6][5] =
   { "rXYZ", "gXYZ", "bXYZ", "rTRC", "gTRC", "bTRC" };
   static const unsigned long xyz[3][3] = {
      { 0x6FA2, 0x38F5, 0x0390 },
      { 0x6299, 0xB785, 0x18DA },
      { 0x24A0, 0x0F84, 0xB6CF }
   };
   unsigned i, k;

   memset(p, 0, ICC_SIZE);
   put32_be(p, ICC_SIZE);
   put32_be(p + 8, 0x02100000UL);
   memcpy(p + 12, "mntrRGB XYZ ", 12);
   memcpy(p + 36, "acsp", 4);
   put32_be(p + 68, 0xF6D6);
   put32_be(p + 72, 0x10000UL);
   put32_be(p + 76, 0xD32D);
   put32_be(p + 128, 6);
   for (i = 0; i < 6; i++)
   {
      unsigned char *t = p + 132 + i * 12;
      unsigned at      = 132 + 6 * 12 + (i < 3 ? i : 3) * 20;

      memcpy(t, tags[i], 4);
      put32_be(t + 4, at);
      put32_be(t + 8, i < 3 ? 20 : 14);
      if (i < 3)
      {
         memcpy(p + at, "XYZ ", 4);
         for (k = 0; k < 3; k++)
            put32_be(p + at + 8 + k * 4, xyz[i][k]);
      }
      else
      {
         memcpy(p + at, "curv", 4);
         put32_be(p + at + 8, 1);
         p[at + 12] = 1;               /* gamma 1.0 */
      }
   }
}

static unsigned put_bits(unsigned char *p, unsigned at, unsigned long v,
      unsigned count)
{
   for (; count; count--, at++, v >>= 1)
      p[at >> 3] |= (unsigned char)((v & 1) << (at & 7));
   return at;
}

/* 256x240, lossless, every code of one symbol: no pixel takes a bit. */
static int write_webp(int profile)
{
   unsigned char file[12 + 18 + 8 + ICC_SIZE + 8 + 32];
   unsigned char *p = file + 12;
   unsigned at      = 0;
   unsigned i;
   FILE *f;

   memset(file, 0, sizeof(file));
   memcpy(file, "RIFF", 4);
   memcpy(file + 8, "WEBP", 4);
   if (profile)
   {
      memcpy(p, "VP8X", 4);
      put32(p + 4, 10);
      p[8]  = 0x20;
      p[12] = WIDTH - 1;
      p[15] = HEIGHT - 1;
      p    += 18;
      memcpy(p, "ICCP", 4);
      put32(p + 4, ICC_SIZE);
      make_icc(p + 8);
      p    += 8 + ICC_SIZE;
   }
   memcpy(p, "VP8L", 4);
   put32(p + 4, 32);
   p   += 8;
   p[0] = 0x2F;
   at   = put_bits(p + 1, at, WIDTH - 1, 14);
   at   = put_bits(p + 1, at, HEIGHT - 1, 14);
   at   = put_bits(p + 1, at, 0, 4 + 3);  /* no transform, cache, groups */
   for (i = 0; i < 4; i++)                /* green, red, blue, alpha */
   {
      static const unsigned shift[4] = { 8, 16, 0, 24 };

      at = put_bits(p + 1, at, 5, 3);
      at = put_bits(p + 1, at,
            ((0xFF000000UL | IMAGE) >> shift[i]) & 0xFF, 8);
   }
   put_bits(p + 1, at, 1, 4);             /* distance */
   p += 32;
   put32(file + 4, (unsigned long)(p - file) - 8);

   f = fopen(PACK_WEBP, "wb");
   if (!f)
      return 0;
   fwrite(file, 1, (size_t)(p - file), f);
   return fclose(f) == 0;
}

static int test_webp(void)
{
   int profile;
   int bad = 0;

   for (profile = 0; profile < 2; profile++)
   {
      if (!write_rom(0, 100, 1) || !write_pack("<background>a.webp,1\n")
            || !write_webp(profile) || !start_game())
         return 1;
      run_frames(6);
      stop_game();
      if (picture[0] != IMAGE)
      {
         printf("FAIL: webp: %s a profile it shows %06lx, not %06lx\n",
               profile ? "with" : "without", picture[0], IMAGE);
         bad = 1;
      }
   }
   return bad;
}

/* A second of one level, 0x1234 to the left and -0x1234 to the right,
 * after a chunk of notes if list is set. */
static int write_wav(unsigned channels, unsigned long size, unsigned list)
{
   static unsigned char wav[44 + 32000];
   static const unsigned char notes[12] = "LIST\3\0\0\0abc";
   unsigned i;
   FILE *f;

   memset(wav, 0, 44);
   memcpy(wav, "RIFF", 4);
   memcpy(wav + 8, "WAVEfmt ", 8);
   put32(wav + 4, sizeof(wav) - 8);
   wav[16] = 16;
   wav[20] = 1;
   wav[22] = (unsigned char)channels;
   put32(wav + 24, 8000);
   put32(wav + 28, 32000);
   wav[32] = 4;
   wav[34] = 16;
   memcpy(wav + 36, "data", 4);
   put32(wav + 40, size);
   for (i = 44; i < sizeof(wav); i += 4)
   {
      wav[i]     = 0x34;
      wav[i + 1] = 0x12;
      wav[i + 2] = 0xCC;
      wav[i + 3] = 0xED;
   }
   f = fopen(PACK_WAV, "wb");
   if (!f)
      return 0;
   fwrite(wav, 1, 36, f);
   if (list)
      fwrite(notes, 1, sizeof(notes), f);
   fwrite(wav + 36, 1, sizeof(wav) - 36, f);
   return fclose(f) == 0;
}

static int test_wav(void)
{
   static const struct
   {
      unsigned channels;
      unsigned long size;
      unsigned list;
      int left, right;
   } list[] = {
      { 2, 32000,        0, 0x1234 * 255 / 256, -(0x1234 * 255 / 256) - 1 },
      { 2, 32000,        1, 0x1234 * 255 / 256, -(0x1234 * 255 / 256) - 1 },
      { 2, 31999,        0, 0x1234 * 255 / 256, -(0x1234 * 255 / 256) - 1 },
      { 2, 32001,        0, 0x1234 * 255 / 256, -(0x1234 * 255 / 256) - 1 },
      { 2, 0xFFFFFFFFUL, 0, 0x1234 * 255 / 256, -(0x1234 * 255 / 256) - 1 },
      { 2, 3,            0, 0, 0 },
      { 0, 32000,        0, 0, 0 },
      { 3, 32000,        0, 0, 0 }
   };
   unsigned i;
   int bad = 0;

   music = 1;
   for (i = 0; i < sizeof(list) / sizeof(list[0]); i++)
   {
      printf("wav %u\n", i);
      fflush(stdout);
      if (!write_rom(0, 100, 1) || !write_pack("<bgm>0,1,a.wav\n")
            || !write_wav(list[i].channels, list[i].size, list[i].list)
            || !start_game())
         return 1;
      run_frames(80);
      if (last_sound[0] != list[i].left || last_sound[1] != list[i].right)
      {
         printf("FAIL: wav %u: the sound is %d %d, not %d %d\n", i,
               last_sound[0], last_sound[1], list[i].left, list[i].right);
         bad = 1;
      }
      stop_game();
   }
   music = 0;
   return bad;
}

static int test_malformed(void)
{
   static const pack_case list[] = {
      { "<condition>c,tileAtPosition,30000,30000,1,00000000\n"
        "[c]<background>a.dds,1\n", 0 },
      { "<condition>c,spriteAtPosition,-30000,-30000,1,00000000\n"
        "[c]<background>a.dds,1\n", 0 },
      { "<condition>c,spriteNearby,2147483647,-2147483647,1,00000000\n"
        "<img>a.dds\n[c]<tile>0,1,00000000,0,0,1,Y\n", 0 },
      { "<scale>10\n<background>a.dds,1,0,0,0,0,429496729\n", 0 },
      { "<background>a.dds,1,1e30,1e30,0,2147483647,2147483647\n", 0 },
      /* All but the sprite in front of it. */
      { "<background>a.dds,1,nan,-inf,0\n", 256 * 240 - 64 },
      { "<img>a.dds\n<tile>0,1,00000000,2147483647,2147483647,1,Y\n", 0 },
      { "<ver>99\n<img>a.dds\n<tile>1,0,0,0,0,0,0\n", 0 },
      { "<options>automaticFallbackTiles\n<img>a.dds\n"
        "<tile>0,10000000,00000000,0,0,1,Y\n"
        "<tile>0,8000000,00000000,0,0,1,Y\n", 0 },
      { "<img>a.dds\n<addition>1,00000000,2147483647,-2147483647,2,00000000\n"
        "<tile>0,2,00000000,0,0,1,Y\n", 0 }
   };
   return test_packs("malformed", list, (int)(sizeof(list) / sizeof(list[0])));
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
         || !load_sym(lib, "retro_reset", &c.reset)
         || !load_sym(lib, "retro_run", &c.run)
         || !load_sym(lib, "retro_serialize_size", &c.serialize_size)
         || !load_sym(lib, "retro_serialize", &c.serialize)
         || !load_sym(lib, "retro_unserialize", &c.unserialize))
      return 1;

   fail += test_frames();
   fail += test_watch();
   fail += test_line0();
   fail += test_limit();
   fail += test_reset();
   fail += test_column();
   fail += test_nobg();
   fail += test_blend();
   fail += test_order();
   fail += test_fallback();
   fail += test_names();
   fail += test_chain();
   fail += test_sprites();
   fail += test_lent();
   fail += test_malformed();
   fail += test_png();
   fail += test_webp();
   fail += test_wav();
   remove_files();
   printf("%s\n", fail ? "FAIL" : "PASS");
   return fail != 0;
}
