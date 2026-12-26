/* No header of the core hides a system header from libretro-common.
 *
 * The directories that Makefile.common gives with -I come before the
 * system's, so a header of the core's in one of them is what <name.h>
 * finds. This reads the list from Makefile.common and looks every
 * <name.h> of libretro-common up in the core's own directories. It needs
 * no Windows compiler to catch a name that only Windows has.
 *
 *   cc -std=c89 -o system_headers tests/system_headers.c
 *   ./system_headers            (from the top directory)
 * MSYS2 MINGW64: the same commands, running ./system_headers.exe. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>

#define COMMON   "src/drivers/libretro/libretro-common"
#define MAX_DIRS 16
#define MAX_PATH_LEN 512

static char dirs[MAX_DIRS][MAX_PATH_LEN];
static int  num_dirs;
static int  num_includes;
static int  failures;

/* The core's own directories of the INCFLAGS list. */
static int read_dirs(void)
{
   char line[1024];
   int in_list = 0;
   FILE *f     = fopen("Makefile.common", "rb");

   if (!f)
      return 0;
   while (fgets(line, sizeof(line), f))
   {
      char *p = line;

      if (!strncmp(line, "INCFLAGS :=", 11))
         in_list = 1;
      if (!in_list)
         continue;
      while ((p = strstr(p, "-I$(CORE_DIR)")))
      {
         size_t len;

         p  += strlen("-I$(CORE_DIR)");
         len = strcspn(p, " \t\r\n\\");
         if (num_dirs == MAX_DIRS || len + 4 > MAX_PATH_LEN)
            return 0;
         memcpy(dirs[num_dirs], "src", 3);
         memcpy(dirs[num_dirs] + 3, p, len);
         dirs[num_dirs][3 + len] = '\0';
         num_dirs++;
      }
      if (!strchr(line, '\\'))
         break;
   }
   fclose(f);
   return num_dirs;
}

static void check_file(const char *path)
{
   char line[2048];
   FILE *f = fopen(path, "rb");

   if (!f)
   {
      printf("FAIL: cannot read %s\n", path);
      failures++;
      return;
   }
   while (fgets(line, sizeof(line), f))
   {
      int i;
      char *end;
      char *p = line + strspn(line, " \t");

      if (*p++ != '#')
         continue;
      p += strspn(p, " \t");
      if (strncmp(p, "include", 7))
         continue;
      p += 7;
      p += strspn(p, " \t");
      if (*p++ != '<' || !(end = strchr(p, '>')) || end - p > 200)
         continue;
      *end = '\0';
      num_includes++;
      for (i = 0; i < num_dirs; i++)
      {
         struct stat st;
         char hidden[MAX_PATH_LEN + 208];

         sprintf(hidden, "%.511s/%.200s", dirs[i], p);
         if (stat(hidden, &st))
            continue;
         printf("FAIL: <%s> in %s is %s\n", p, path, hidden);
         failures++;
      }
   }
   fclose(f);
}

static void walk(const char *path)
{
   struct dirent *e;
   DIR *d = opendir(path);

   if (!d)
      return;
   while ((e = readdir(d)))
   {
      struct stat st;
      size_t len = strlen(e->d_name);
      size_t dir = strlen(path);
      char sub[MAX_PATH_LEN];

      if (e->d_name[0] == '.' || dir + len + 2 > sizeof(sub))
         continue;
      memcpy(sub, path, dir);
      sub[dir] = '/';
      memcpy(sub + dir + 1, e->d_name, len + 1);
      if (stat(sub, &st))
         continue;
      if (S_ISDIR(st.st_mode))
         walk(sub);
      else if (len > 2 && (   !strcmp(e->d_name + len - 2, ".c")
                           || !strcmp(e->d_name + len - 2, ".h")))
         check_file(sub);
   }
   closedir(d);
}

int main(void)
{
   if (!read_dirs())
   {
      printf("FAIL: no include directories read from Makefile.common\n");
      return 1;
   }
   walk(COMMON);
   if (!num_includes)
   {
      printf("FAIL: no includes read from " COMMON "\n");
      return 1;
   }
   printf("%s: %d includes, %d directories\n",
         failures ? "FAIL" : "PASS", num_includes, num_dirs);
   return failures ? 1 : 0;
}
