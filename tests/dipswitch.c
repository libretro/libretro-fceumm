/* DIP switch options when one game follows another. The core knows arcade
 * games by their checksums, which no generated image can match, so this
 * builds the option code itself and hands it the games.
 *
 *   cc -std=c89 -O1 -Isrc/drivers/libretro/libretro-common/include \
 *      tests/dipswitch.c -o dipswitch && ./dipswitch
 * MSYS2 MINGW64: the same command, running ./dipswitch.exe. */
#include "../src/drivers/libretro/libretro_dipswitch.c"

static FCEUGI game;
static int asked;

FCEUGI *GameInfo = &game;
CartInfo iNESCart;
uint8_t vsdip;
retro_environment_t environ_cb;

uint8_t FCEUI_VSUniGetDIPs(void)
{
   return vsdip;
}

void FCEU_printf(const char *format, ...)
{
   (void)format;
}

size_t strlcpy(char *dest, const char *source, size_t size)
{
   size_t len = strlen(source);
   if (size)
   {
      size_t n = len < size ? len : size - 1;
      memcpy(dest, source, n);
      dest[n] = '\0';
   }
   return len;
}

size_t strlcat(char *dest, const char *source, size_t size)
{
   size_t len = strlen(dest);
   return len + strlcpy(dest + len, source, size > len ? size - len : 0);
}

/* Answers every option with its second value. */
static bool env_cb(unsigned cmd, void *data)
{
   struct retro_variable *var = (struct retro_variable *)data;
   unsigned i;

   if (cmd != RETRO_ENVIRONMENT_GET_VARIABLE)
      return false;
   asked++;
   for (i = 0; i < numCoreOptions; i++)
      if (!strcmp(var->key, vscoreopt[i].key))
         var->value = vscoreopt[i].values[1].value;
   return var->value != NULL;
}

/* The switches the options give, or -1 if an option is not right. */
static int start(int type, int id)
{
   static struct retro_core_option_v2_definition options[64];
   unsigned i, j;

   memset(options, 0, sizeof(options));
   game.type   = type;
   game.gameid = id;
   vsdip       = 0;
   asked       = 0;
   set_dipswitch_variables(0, options);
   for (i = 0; options[i].key; i++)
      for (j = 0; j < RETRO_NUM_CORE_OPTION_VALUES_MAX - 1; j++)
         if (options[i].values[j].value
               ? j >= MAX_VALUES || options[i].values[j].value
                  != vsgame->core_options[i].settings[j].name
               : j < MAX_VALUES && vsgame->core_options[i].settings[j].name != NULL)
            return -1;
   update_dipswitch();
   return vsdip;
}

int main(void)
{
   static const int ids[] = { VS_CASTLEVANIA, VS_PINBALL, VS_SMB, VS_DRMARIO, VS_TOPGUN };
   int alone[5];
   int i, j, fail = 0;

   environ_cb = env_cb;
   for (i = 0; i < 5; i++)
   {
      memset(numValues, 0, sizeof(numValues));
      alone[i] = start(GIT_VSUNI, ids[i]);
      DPSW_Cleanup();
      if (alone[i] <= 0)
         fail = 1;
   }
   for (i = 0; i < 5; i++)
      for (j = 0; j < 5; j++)
      {
         start(GIT_VSUNI, ids[i]);
         DPSW_Cleanup();
         if (start(GIT_VSUNI, ids[j]) != alone[j])
            fail = 1;
         DPSW_Cleanup();
      }

   /* One without options, and one for the console. */
   if (start(GIT_VSUNI, 0) || asked || start(GIT_CART, 0) || asked)
      fail = 1;

   printf("dipswitch %s\n", fail ? "FAIL" : "PASS");
   return fail;
}
