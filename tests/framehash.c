/* Headless libretro frontend: loads a core, runs a ROM for a fixed number
 * of frames with scripted input, and prints hashes of every video frame,
 * every audio batch and the serialized state.  Two builds of the core
 * that print the same line behave identically on that ROM.
 *
 * usage: framehash <core> <rom> [frames] [key=value ...]
 *   state=N    serialize every N frames and hash the result
 *   rt=N       serialize + unserialize every N frames
 *   reset=N    soft reset every N frames
 *   bench=N    repeat the run N times and report the best time; nothing is
 *              hashed, so that only the core is timed
 *   noav=F     GET_AUDIO_VIDEO_ENABLE flags to report
 *   persist=1  offer the ROM as persistent data (GET_GAME_INFO_EXT)
 *   reload=N   unload and load the game again after frame N
 *   peek=A:N   print N bytes of system RAM from address A after the run
 *   cheat=CODE turn a cheat on after loading; can be given more than once
 *   cheatoff=N turn all cheats off after frame N
 *   sram=FILE  load the save memory from FILE before the first frame, if it
 *              exists, and write it back after the last
 *   dump=FILE  write the last serialized state to FILE
 *   fuzz=N     with rt=, also unserialize N damaged copies of each state
 *              (flipped bytes, truncation) before the good one; the run
 *              only has to survive it
 * any other key=value pair is handed to the core as a core option. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#define DL_OPEN(p)   ((void*)LoadLibraryA(p))
#define DL_SYM(h, s) ((void*)GetProcAddress((HMODULE)(h), s))
#else
#include <dlfcn.h>
#define DL_OPEN(p)   dlopen(p, RTLD_NOW)
#define DL_SYM(h, s) dlsym(h, s)
#endif

#include "libretro.h"

#define MAX_OPTS 32

static const char *opt_key[MAX_OPTS];
static const char *opt_val[MAX_OPTS];
static int         opt_count;
static int         av_flags = -1;
static int         persist;
static int         no_hash;
static unsigned long fuzz_lcg = 0x2545F491UL;

static unsigned long fuzz_rand(void)
{
   fuzz_lcg = (fuzz_lcg * 1664525UL + 1013904223UL) & 0xFFFFFFFFUL;
   return fuzz_lcg >> 8;
}
static struct retro_game_info_ext info_ext;
static unsigned long video_hash;
static unsigned long audio_hash;
static unsigned long state_hash;
static unsigned long input_lcg;
static unsigned long audio_frames;
static int16_t     pad_state[2];

static unsigned long fnv(unsigned long h, const void *data, size_t len)
{
   const unsigned char *p = (const unsigned char*)data;
   size_t i;
   for (i = 0; i < len; i++)
      h = ((h ^ p[i]) * 16777619UL) & 0xFFFFFFFFUL;
   return h;
}

/* Numbers are hashed low byte first, whatever the host's byte order and
 * word size, so that a hash means the same on every platform. */
static unsigned long fnv_num(unsigned long h, unsigned long v, int bytes)
{
   while (bytes--)
   {
      h   = ((h ^ (v & 0xFF)) * 16777619UL) & 0xFFFFFFFFUL;
      v >>= 8;
   }
   return h;
}

static unsigned long fnv16(unsigned long h, const uint16_t *p, size_t n)
{
   for (; n; n--, p++)
   {
      h = ((h ^ (*p & 0xFF)) * 16777619UL) & 0xFFFFFFFFUL;
      h = ((h ^ (*p >> 8))   * 16777619UL) & 0xFFFFFFFFUL;
   }
   return h;
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable*)data;
         int i;
         var->value = NULL;
         for (i = 0; i < opt_count; i++)
         {
            if (!strcmp(opt_key[i], var->key))
            {
               var->value = opt_val[i];
               return true;
            }
         }
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         if (av_flags < 0)
            return false;
         *(int*)data = av_flags;
         return true;
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
         return true;
      case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
         return persist != 0;
      case RETRO_ENVIRONMENT_GET_GAME_INFO_EXT:
         if (!persist)
            return false;
         *(const struct retro_game_info_ext**)data = &info_ext;
         return true;
      default:
         break;
   }
   return false;
}

static void video_cb(const void *data, unsigned width, unsigned height,
      size_t pitch)
{
   unsigned y;
   if (!data || no_hash)
      return;
   video_hash = fnv_num(video_hash, width, 4);
   video_hash = fnv_num(video_hash, height, 4);
   for (y = 0; y < height; y++)
      video_hash = fnv16(video_hash,
            (const uint16_t*)((const char*)data + y * pitch), width);
}

static void audio_sample_cb(int16_t l, int16_t r)
{
   int16_t s[2];
   s[0] = l;
   s[1] = r;
   audio_hash = fnv16(audio_hash, (const uint16_t*)s, 2);
   audio_frames++;
}

static size_t audio_batch_cb(const int16_t *data, size_t frames)
{
   audio_frames += (unsigned long)frames;
   if (!no_hash)
      audio_hash = fnv16(audio_hash, (const uint16_t*)data, frames * 2);
   return frames;
}

static void input_poll_cb(void)
{
   int p;
   for (p = 0; p < 2; p++)
   {
      input_lcg    = (input_lcg * 1103515245UL + 12345UL) & 0xFFFFFFFFUL;
      /* hold each pattern for a few frames so games react to it */
      if (!((input_lcg >> 28) & 3))
         pad_state[p] = (int16_t)((input_lcg >> 12) & 0x0FFF);
   }
}

static int16_t input_state_cb(unsigned port, unsigned device, unsigned index,
      unsigned id)
{
   (void)device;
   (void)index;
   if (port > 1)
      return 0;
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
      return pad_state[port];
   return (int16_t)((pad_state[port] >> id) & 1);
}

int main(int argc, char **argv)
{
   void *h;
   void (*c_set_environment)(retro_environment_t);
   void (*c_set_video_refresh)(retro_video_refresh_t);
   void (*c_set_audio_sample)(retro_audio_sample_t);
   void (*c_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*c_set_input_poll)(retro_input_poll_t);
   void (*c_set_input_state)(retro_input_state_t);
   void (*c_init)(void);
   void (*c_deinit)(void);
   bool (*c_load_game)(const struct retro_game_info*);
   void (*c_unload_game)(void);
   void (*c_run)(void);
   void (*c_reset)(void);
   size_t (*c_serialize_size)(void);
   bool (*c_serialize)(void*, size_t);
   bool (*c_unserialize)(const void*, size_t);
   void (*c_get_system_av_info)(struct retro_system_av_info*);
   struct retro_game_info info;
   struct retro_system_av_info av;
   FILE *f;
   long rom_size;
   void *rom;
   void *state     = NULL;
   size_t state_sz = 0;
   int frames      = 600;
   int state_every = 0;
   int rt_every    = 0;
   int reset_every = 0;
   int bench       = 0;
   int reload_at   = 0;
   int fuzz        = 0;
   int cheat_count = 0;
   int cheat_off   = 0;
   const char *cheats[16];
   void (*c_cheat_reset)(void);
   void (*c_cheat_set)(unsigned, bool, const char*);
   const char *dump_path = NULL;
   const char *sram_path = NULL;
   unsigned peek_addr = 0;
   unsigned peek_len  = 0;
   void *(*c_get_memory_data)(unsigned);
   size_t (*c_get_memory_size)(unsigned);
   void *damaged   = NULL;
   int rep, i;
   double best     = 1e30;

   if (argc < 3)
   {
      fprintf(stderr, "usage: %s <core> <rom> [frames] [key=value ...]\n",
            argv[0]);
      return 2;
   }

   for (i = 3; i < argc; i++)
   {
      char *eq = strchr(argv[i], '=');
      if (!eq)
         frames = atoi(argv[i]);
      else
      {
         *eq = '\0';
         if (!strcmp(argv[i], "state"))
            state_every = atoi(eq + 1);
         else if (!strcmp(argv[i], "rt"))
            rt_every = atoi(eq + 1);
         else if (!strcmp(argv[i], "reset"))
            reset_every = atoi(eq + 1);
         else if (!strcmp(argv[i], "bench"))
            no_hash = bench = atoi(eq + 1);
         else if (!strcmp(argv[i], "noav"))
            av_flags = atoi(eq + 1);
         else if (!strcmp(argv[i], "persist"))
            persist = atoi(eq + 1);
         else if (!strcmp(argv[i], "reload"))
            reload_at = atoi(eq + 1);
         else if (!strcmp(argv[i], "peek"))
            sscanf(eq + 1, "%u:%u", &peek_addr, &peek_len);
         else if (!strcmp(argv[i], "cheat") && cheat_count < 16)
            cheats[cheat_count++] = eq + 1;
         else if (!strcmp(argv[i], "cheatoff"))
            cheat_off = atoi(eq + 1);
         else if (!strcmp(argv[i], "dump"))
            dump_path = eq + 1;
         else if (!strcmp(argv[i], "sram"))
            sram_path = eq + 1;
         else if (!strcmp(argv[i], "fuzz"))
            fuzz = atoi(eq + 1);
         else if (opt_count < MAX_OPTS)
         {
            opt_key[opt_count]   = argv[i];
            opt_val[opt_count++] = eq + 1;
         }
      }
   }

   if (!(h = DL_OPEN(argv[1])))
   {
      fprintf(stderr, "cannot load core %s\n", argv[1]);
      return 2;
   }

#define SYM(var, name) \
   *(void**)&var = DL_SYM(h, name); \
   if (!var) { fprintf(stderr, "missing %s\n", name); return 2; }

   SYM(c_set_environment,        "retro_set_environment")
   SYM(c_set_video_refresh,      "retro_set_video_refresh")
   SYM(c_set_audio_sample,       "retro_set_audio_sample")
   SYM(c_set_audio_sample_batch, "retro_set_audio_sample_batch")
   SYM(c_set_input_poll,         "retro_set_input_poll")
   SYM(c_set_input_state,        "retro_set_input_state")
   SYM(c_init,                   "retro_init")
   SYM(c_deinit,                 "retro_deinit")
   SYM(c_load_game,              "retro_load_game")
   SYM(c_unload_game,            "retro_unload_game")
   SYM(c_run,                    "retro_run")
   SYM(c_reset,                  "retro_reset")
   SYM(c_serialize_size,         "retro_serialize_size")
   SYM(c_serialize,              "retro_serialize")
   SYM(c_unserialize,            "retro_unserialize")
   SYM(c_get_system_av_info,     "retro_get_system_av_info")
   SYM(c_get_memory_data,        "retro_get_memory_data")
   SYM(c_cheat_reset,            "retro_cheat_reset")
   SYM(c_cheat_set,              "retro_cheat_set")
   SYM(c_get_memory_size,        "retro_get_memory_size")

   if (!(f = fopen(argv[2], "rb")))
   {
      fprintf(stderr, "cannot open %s\n", argv[2]);
      return 2;
   }
   fseek(f, 0, SEEK_END);
   rom_size = ftell(f);
   fseek(f, 0, SEEK_SET);
   rom      = malloc((size_t)rom_size);
   if (!rom || fread(rom, 1, (size_t)rom_size, f) != (size_t)rom_size)
      return 2;
   fclose(f);

   c_set_environment(env_cb);
   c_set_video_refresh(video_cb);
   c_set_audio_sample(audio_sample_cb);
   c_set_audio_sample_batch(audio_batch_cb);
   c_set_input_poll(input_poll_cb);
   c_set_input_state(input_state_cb);

   for (rep = 0; rep < (bench ? bench : 1); rep++)
   {
      clock_t t0;
      double  t;

      video_hash   = 2166136261UL;
      audio_hash   = 2166136261UL;
      state_hash   = 2166136261UL;
      input_lcg    = 12345;
      audio_frames = 0;
      pad_state[0] = pad_state[1] = 0;

      c_init();
      memset(&info, 0, sizeof(info));
      info.path = argv[2];
      info.data = rom;
      info.size = (size_t)rom_size;
      memset(&info_ext, 0, sizeof(info_ext));
      info_ext.full_path       = argv[2];
      info_ext.ext             = "nes";
      info_ext.data            = rom;
      info_ext.size            = (size_t)rom_size;
      info_ext.persistent_data = true;
      if (!c_load_game(&info))
      {
         printf("LOADFAIL\n");
         c_deinit();
         return 1;
      }
      c_get_system_av_info(&av);
      if (cheat_count)
      {
         int n;
         c_cheat_reset();
         for (n = 0; n < cheat_count; n++)
            c_cheat_set((unsigned)n, true, cheats[n]);
      }

      if (state_every || rt_every)
      {
         state_sz = c_serialize_size();
         state    = realloc(state, state_sz ? state_sz : 1);
         state_hash = fnv_num(state_hash, (unsigned long)state_sz, 8);
      }

      if (sram_path && (f = fopen(sram_path, "rb")))
      {
         void *mem = c_get_memory_data(RETRO_MEMORY_SAVE_RAM);
         if (mem && !fread(mem, 1, c_get_memory_size(RETRO_MEMORY_SAVE_RAM), f))
            fprintf(stderr, "cannot read %s\n", sram_path);
         fclose(f);
      }

      t0 = clock();
      for (i = 1; i <= frames; i++)
      {
         c_run();
         if (state_every && !(i % state_every))
         {
            memset(state, 0, state_sz);
            if (!c_serialize(state, state_sz))
               state_hash ^= 0xBAD;
            state_hash = fnv(state_hash, state, state_sz);
         }
         if (rt_every && !(i % rt_every))
         {
            memset(state, 0, state_sz);
            if (!c_serialize(state, state_sz))
               state_hash ^= 0xBAD;
            state_hash = fnv(state_hash, state, state_sz);
            if (fuzz && state_sz)
            {
               int n;
               for (n = 0; n < fuzz; n++)
               {
                  size_t len   = state_sz;
                  int    flips = 1 + (int)(fuzz_rand() % 8);
                  /* an exact-size copy, so that a read past it is caught */
                  if (!(fuzz_rand() & 3))
                     len = fuzz_rand() % (state_sz + 1);
                  free(damaged);
                  damaged = malloc(len ? len : 1);
                  memcpy(damaged, state, len);
                  while (len && flips--)
                  {
                     unsigned char *p = (unsigned char*)damaged;
                     /* aim half of the damage at the block headers up front */
                     size_t at = (fuzz_rand() & 1) ? fuzz_rand() % len
                           : fuzz_rand() % (len < 256 ? len : 256);
                     p[at] = (unsigned char)((fuzz_rand() & 1)
                           ? fuzz_rand() : (unsigned long)p[at] ^ (1UL << (fuzz_rand() & 7)));
                  }
                  c_unserialize(damaged, len);
                  c_run();
               }
            }
            if (!c_unserialize(state, state_sz))
               state_hash ^= 0xBAD0;
         }
         if (reset_every && !(i % reset_every))
            c_reset();
         if (i == cheat_off)
            c_cheat_reset();
         if (i == reload_at)
         {
            c_unload_game();
            if (!c_load_game(&info))
            {
               printf("LOADFAIL\n");
               c_deinit();
               return 1;
            }
         }
      }
      t = (double)(clock() - t0) / CLOCKS_PER_SEC;
      if (t < best)
         best = t;

      if (peek_len && rep == 0)
      {
         const unsigned char *ram = (const unsigned char*)
               c_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
         size_t ram_size = c_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
         unsigned n;
         printf("ram=");
         for (n = 0; ram && n < peek_len && peek_addr + n < ram_size; n++)
            printf("%02x ", ram[peek_addr + n]);
      }

      if (sram_path && c_get_memory_size(RETRO_MEMORY_SAVE_RAM)
            && (f = fopen(sram_path, "wb")))
      {
         fwrite(c_get_memory_data(RETRO_MEMORY_SAVE_RAM), 1,
               c_get_memory_size(RETRO_MEMORY_SAVE_RAM), f);
         fclose(f);
      }

      c_unload_game();
      c_deinit();
   }

   printf("v=%08lx a=%08lx s=%08lx af=%lu sz=%lu",
         video_hash, audio_hash, state_hash, audio_frames,
         (unsigned long)state_sz);
   if (bench)
      printf(" best=%.1fms (%.0f fps)", best * 1000.0, frames / best);
   printf("\n");
   if (dump_path && state && (f = fopen(dump_path, "wb")))
   {
      fwrite(state, 1, state_sz, f);
      fclose(f);
   }
   free(state);
   free(damaged);
   free(rom);
   return 0;
}
