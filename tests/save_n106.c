/* N106 internal RAM through the Save API, with generated iNES and UNIF
 * images (no external ROMs).
 *
 * Stands in for the frontend, linked to the core. On a new save the
 * image's program writes a byte to internal RAM; on a restored one it
 * copies that byte into WRAM. A battery-backed iNES load must lend the
 * 128-byte internal RAM as one frontend-buffer item and see the guest's
 * write in it. UNIF loads of the same board then check that bytes the
 * frontend restores before the loaded callback reach the guest, for a
 * primary and a read-only instance, and that the guest sees cleared RAM,
 * not the previous load's, when nothing is restored: a secondary or
 * unknown instance, no path, or a refused GET or SET. Restoring an
 * active sound channel must make it audible with no guest write to the
 * sound registers. A battery-backed load of another board after them,
 * and a load without a battery, negotiate nothing. With "stock", for a
 * core built without the Save API, nothing is negotiated and the WRAM
 * save still works.
 *
 * Needs a libretro.h that declares the Save API, in $header_dir.
 * Linux:
 *   cc -std=c89 -pedantic -Wall -O1 -I"$header_dir" \
 *      tests/save_n106.c "$PWD/fceumm_libretro.so" -o save_n106
 *   ./save_n106 [stock]
 * MSYS2 MINGW64: link fceumm_libretro.dll and keep it beside
 * save_n106.exe. Run from a private working directory. */
/* The asserts are the checks: keep them in an NDEBUG build. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "libretro.h"

enum mode {
   PRIMARY, SECONDARY, READ_ONLY, UNKNOWN, NO_GET, REFUSE, OMIT, STOCK
};

static enum mode mode;
static unsigned get_count;
static unsigned set_count;
static struct retro_game_info_ext content;
static struct retro_save_segment segment;
static retro_save_loaded_t loaded;
static bool heard_audio;

static size_t RETRO_CALLCONV get_path(unsigned item, char *buf, size_t len)
{
   static const char path[] = "/fixture/n106.n163ram";
   size_t count;

   if (item || mode == SECONDARY || mode == UNKNOWN || mode == OMIT)
      return 0;
   if (len)
   {
      count = len < sizeof(path) ? len - 1 : sizeof(path) - 1;
      memcpy(buf, path, count);
      buf[count] = '\0';
   }
   return sizeof(path) - 1;
}

static bool RETRO_CALLCONV environment(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_GAME_INFO_EXT:
         *(const struct retro_game_info_ext **)data = &content;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE:
      {
         struct retro_save_frontend_interface *fi =
            (struct retro_save_frontend_interface *)data;
         get_count++;
         assert(fi->interface_version == RETRO_SAVE_INTERFACE_VERSION);
         assert(fi->storage_kinds ==
               RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_FRONTEND_BUFFER));
         if (mode == NO_GET)
            return false;
         fi->features &= RETRO_SAVE_FEATURE_LEGACY_LOAD;
         fi->get_path = get_path;
         if (mode == READ_ONLY)
            fi->instance = RETRO_SAVE_INSTANCE_READ_ONLY;
         else if (mode == SECONDARY)
            fi->instance = RETRO_SAVE_INSTANCE_SECONDARY;
         else if (mode == UNKNOWN)
            fi->instance = RETRO_SAVE_INSTANCE_DUMMY;
         else
            fi->instance = RETRO_SAVE_INSTANCE_PRIMARY;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_SAVE_INTERFACE:
      {
         const struct retro_save_interface *iface =
            (const struct retro_save_interface *)data;
         const struct retro_save_item *item = iface->items;
         set_count++;
         assert(iface->interface_version == RETRO_SAVE_INTERFACE_VERSION);
         assert(iface->num_items == 1 && iface->item_size == sizeof(*item));
         assert(strcmp(item->path, "n163ram") == 0);
         assert(item->storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER);
         assert(item->root == RETRO_SAVE_ROOT_FRONTEND);
         assert(item->legacy_memory == RETRO_SAVE_NO_LEGACY_MEMORY);
         assert(item->num_segments == 1 && item->segments[0].size == 128);
         if (mode == REFUSE)
            return false;
         segment = item->segments[0];
         loaded = iface->loaded;
         return true;
      }
      default:
         return false;
   }
}

static void RETRO_CALLCONV video(const void *data, unsigned width,
      unsigned height, size_t pitch)
{
   (void)data;
   (void)width;
   (void)height;
   (void)pitch;
}

static void RETRO_CALLCONV audio(int16_t left, int16_t right)
{
   (void)left;
   (void)right;
}

static size_t RETRO_CALLCONV batch(const int16_t *data, size_t frames)
{
   size_t sample;
   for (sample = 0; sample < frames * 2; sample++)
      if (data[sample])
         heard_audio = true;
   return frames;
}

static void RETRO_CALLCONV poll(void) {}

static int16_t RETRO_CALLCONV input(unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   (void)port;
   (void)device;
   (void)index;
   (void)id;
   return 0;
}

#define PRG_SIZE 32768
#define CHR_SIZE 8192

static uint8_t nes[16 + PRG_SIZE + CHR_SIZE];
static uint8_t unif[32 + 4 * 8 + 16 + PRG_SIZE + CHR_SIZE];

static uint8_t *chunk(uint8_t *out, const char *tag, const void *data,
      unsigned len)
{
   unsigned byte;
   memcpy(out, tag, 4);
   for (byte = 0; byte < 4; byte++)
      out[4 + byte] = (uint8_t)(len >> (byte * 8));
   memcpy(out + 8, data, len);
   return out + 8 + len;
}

static size_t make_roms(void)
{
   static const uint8_t code[] = {
      0x78, 0xD8,                         /* SEI; CLD */
      0xAD, 0x00, 0x60, 0xC9, 0x51,       /* Check for saved WRAM marker. */
      0xD0, 0x0E,                         /* New save: jump to writer. */
      0xA9, 0x05, 0x8D, 0x00, 0xF8,       /* Select IRAM byte 5. */
      0xAD, 0x00, 0x48, 0x8D, 0x01, 0x60, /* Copy it into WRAM byte 1. */
      0x4C, 0x26, 0xE0,
      0xA9, 0x51, 0x8D, 0x00, 0x60,       /* Set the WRAM marker. */
      0xA9, 0x05, 0x8D, 0x00, 0xF8,
      0xA9, 0xA7, 0x8D, 0x00, 0x48,       /* Write IRAM byte 5. */
      0x4C, 0x26, 0xE0                    /* Idle. */
   };
   static const uint8_t vectors[] = { 0, 0xE0, 0, 0xE0, 0, 0xE0 };
   static const char board[] = "CHINA_ER_SAN2";
   static const uint8_t battery = 1;
   uint8_t *next;

   memcpy(nes, "NES\x1a", 4);
   nes[4] = 2;
   nes[5] = 1;
   nes[6] = 0x32;
   nes[7] = 0x10;
   memcpy(nes + 16 + PRG_SIZE - 8192, code, sizeof(code));
   memcpy(nes + 16 + PRG_SIZE - sizeof(vectors), vectors, sizeof(vectors));

   memcpy(unif, "UNIF", 4);
   unif[4] = 1;
   next = chunk(unif + 32, "MAPR", board, sizeof(board));
   next = chunk(next, "BATR", &battery, sizeof(battery));
   next = chunk(next, "PRG0", nes + 16, PRG_SIZE);
   next = chunk(next, "CHR0", nes + 16 + PRG_SIZE, CHR_SIZE);
   return next - unif;
}

static void load(const char *name, const void *data, size_t size)
{
   struct retro_game_info info;
   bool ok;
   info.path = name;
   info.data = data;
   info.size = size;
   info.meta = NULL;
   content.full_path = name;
   content.data = data;
   content.size = size;
   get_count = set_count = 0;
   segment.data = NULL;
   loaded = NULL;
   ok = retro_load_game(&info);
   assert(ok);
}

static void run_frames(void)
{
   unsigned frame;
   for (frame = 0; frame < 12; frame++)
      retro_run();
}

int main(int argc, char **argv)
{
   static uint8_t saved[128];
   uint8_t *wram;
   enum mode trial;
   size_t unif_size = make_roms();

   retro_set_environment(environment);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio);
   retro_set_audio_sample_batch(batch);
   retro_set_input_poll(poll);
   retro_set_input_state(input);
   retro_init();

   mode = argc > 1 && strcmp(argv[1], "stock") == 0 ? STOCK : PRIMARY;
   load("n106.nes", nes, sizeof(nes));
   assert(retro_get_memory_size(RETRO_MEMORY_SAVE_RAM) == 8192);
   wram = (uint8_t *)retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   wram[0] = 0;
   run_frames();
   assert(wram[0] == 0x51);
   if (mode == STOCK)
      assert(!get_count && !set_count);
   else
   {
      assert(get_count == 1 && set_count == 1 && segment.data && loaded);
      assert(get_path(0, NULL, 0));
      memcpy(saved, segment.data, sizeof(saved));
      assert(saved[5] == 0xA7);
   }
   retro_unload_game();

   if (mode != STOCK)
   {
      for (trial = PRIMARY; trial <= OMIT; trial++)
      {
         uint8_t expected = 0;
         uint8_t *iram;
         mode = trial;
         load("n106.unif", unif, unif_size);
         assert(get_count == 1 && set_count == (mode == NO_GET ? 0 : 1));
         assert(retro_get_memory_size(RETRO_MEMORY_SAVE_RAM) == 8192);
         wram = (uint8_t *)retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
         wram[0] = 0x51;
         wram[1] = 0xff;
         if (segment.data && get_path(0, NULL, 0))
         {
            assert(mode == PRIMARY || mode == READ_ONLY);
            iram = (uint8_t *)segment.data;
            memcpy(iram, saved, sizeof(saved));
            if (mode == READ_ONLY)
            {
               /* Active channel 7, wave address 0, with no guest writes
                * to the sound registers after boot. */
               memset(iram, 0xff, 16);
               iram[5] = 0xa7;
               iram[0x7a] = 0xf0;
               iram[0x7c] = 0xe1;
               iram[0x7f] = 0x0f;
            }
            loaded(0);
            expected = 0xA7;
         }
         heard_audio = false;
         run_frames();
         assert(wram[1] == expected);
         assert(heard_audio == (mode == READ_ONLY));
         retro_unload_game();
      }
   }

   /* Mapper 0 with a battery, after a battery-backed N106. */
   nes[6] = 0x02;
   nes[7] = 0;
   load("nrom.nes", nes, sizeof(nes));
   assert(!get_count && !set_count);
   retro_unload_game();

   nes[6] = 0x30;
   nes[7] = 0x10;
   load("no-battery.nes", nes, sizeof(nes));
   assert(!get_count && !set_count);
   retro_unload_game();
   retro_deinit();
   puts("N106 save buffer and legacy WRAM checks passed");
   return 0;
}
