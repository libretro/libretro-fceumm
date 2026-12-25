/* PPU-side recording for HD pack rendering.
 *
 * fceumm's PPU is scanline based, so instead of Mesen's per-pixel
 * HdNesPpu::DrawPixel hook the data is gathered in three cheap stages:
 *
 *  1. pputile.h records each background tile FETCH (34 slots per line:
 *     CHR pointer, attribute palette, fine-y) and the fine-x scroll
 *     active for each emitted 8-pixel GROUP.  A pixel x then maps back
 *     to fetch slot ((x + fine_x) >> 3), reproducing the two-tile
 *     shift-register overlap of the real PPU.
 *
 *  2. FetchSpriteData records the (up to 64) sprites fetched for the
 *     next scanline: CHR pointer, pattern bytes, attributes, row.
 *
 *  3. DoLine calls HDNes_RecordLine right before CopySprites, when the
 *     line's XBuf still contains pure background pixels (including the
 *     0x40 transparency marker). The line's palettes are resolved, and
 *     each pixel gets references to the sprites covering it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fceu-types.h"
#include "../fceu.h"
#include "../ppu.h"
#include "../cart.h"
#include "../ines.h"

#include "hdpack.h"
#include "hdpack_data.h"

/* ppu.c globals that are external but not exported via ppu.h */
extern uint8_t PALRAM[0x20];
extern uint8_t UPALRAM[0x03];
extern uint8_t XOffset;
extern uint32_t TempAddr;

#define HD_ATR_VFLIP   0x80
#define HD_ATR_HFLIP   0x40
#define HD_ATR_SPBACK  0x20

static hd_line *hd_cur;          /* line whose background is fetched */
static int hd_sprite_line;       /* line the last sprites were fetched for */

int hd_ppu_init(void)
{
   int i;
   if (!hd_screen.lines)
   {
      hd_screen.lines = (hd_line*)malloc(
            (HD_SCREEN_HEIGHT + 1) * sizeof(hd_line));
      if (!hd_screen.lines)
         return 0;
   }
   memset(hd_screen.lines, 0, (HD_SCREEN_HEIGHT + 1) * sizeof(hd_line));
   for (i = 0; i <= HD_SCREEN_HEIGHT; i++)
   {
      hd_screen.lines[i].bg_start = HD_SCREEN_WIDTH;
      memset(hd_screen.lines[i].color, 0x40, HD_SCREEN_WIDTH);
   }
   hd_cur         = &hd_screen.lines[HD_SCREEN_HEIGHT];
   hd_sprite_line = HD_SCREEN_HEIGHT;
   hd_screen.frame_number = 0;
   return 1;
}

void hd_ppu_free(void)
{
   if (hd_screen.lines)
      free(hd_screen.lines);
   hd_screen.lines = NULL;
}

/* Resolve a CHR pointer to an absolute CHR ROM tile index. A tile in the
 * CHR RAM of a board that has both gets the index after the last, which no
 * pack replaces, and is drawn as it is. */
static int32_t hd_chr_index(const uint8_t *tile_base)
{
   size_t chr_bytes = (size_t)VROM_size * 8192;
   if (VROM && tile_base >= VROM && tile_base + 16 <= VROM + chr_bytes)
      return (int32_t)((tile_base - VROM) >> 4);
   return (int32_t)(chr_bytes >> 4);
}

/* For CHR RAM games the tile index is informational only (chr-ram tile
 * keys hash/compare on the tile data, not the index), but it must not
 * collide with the HD_NO_TILE marker (-1) which means "no background
 * tile on this pixel".  Mirror Mesen by deriving it from the CHR RAM
 * offset when possible. */
static int32_t hd_chr_ram_index(const uint8_t *tile_base)
{
   if (CHRptr[0] && CHRsize[0])
   {
      if (tile_base >= CHRptr[0] && tile_base + 16 <= CHRptr[0] + CHRsize[0])
         return (int32_t)((tile_base - CHRptr[0]) >> 4);
   }
   return 0;
}

void HDNes_LineStart(int line)
{
   if (line < 0 || line >= HD_SCREEN_HEIGHT)
      return;
   hd_screen.line_tmp_vram_addr[line] = (uint16_t)(TempAddr & 0x7FFF);
   hd_screen.line_x_scroll[line] = (uint8_t)(XOffset & 7);
}

void HDNes_LineFetchStart(int line)
{
   int i;
   if (line < 0 || line >= HD_SCREEN_HEIGHT)
      return;
   hd_cur = &hd_screen.lines[line];
   for (i = 0; i < HD_BG_FETCH_SLOTS; i++)
      hd_cur->bg[i].key.tile_index = HD_NO_TILE;
   memset(hd_cur->group_x, XOffset & 7, HD_BG_GROUPS);
}

void HDNes_RecordBgFetch(int slot, uint8_t *tile_base, uint8_t attr_pal,
      uint8_t fine_y)
{
   hd_tile_rec *f;
   if (slot < 0 || slot >= HD_BG_FETCH_SLOTS)
      return;
   f = &hd_cur->bg[slot];
   f->palette_offset = (uint8_t)((attr_pal & 3) << 2);
   f->offset_y = fine_y & 7;
   if (hd.is_chr_ram_game)
   {
      f->key.is_chr_ram = 1;
      f->key.tile_index = hd_chr_ram_index(tile_base);
      memcpy(f->key.tile_data, tile_base, 16);
   }
   else
      f->key.tile_index = hd_chr_index(tile_base);
}

/* The PPU shows nothing for its first frames after a power-on or reset,
 * and no line is recorded: drop what the last frame left behind. */
void HDNes_BlankFrame(void)
{
   int i;
   for (i = 0; i < HD_SCREEN_HEIGHT; i++)
   {
      hd_line *l  = &hd_screen.lines[i];
      l->bg_start = HD_SCREEN_WIDTH;
      l->backdrop = 0;
      memset(l->ref_count, 0, sizeof(l->ref_count));
      memset(l->color, 0x40, sizeof(l->color));
   }
   memset(hd_screen.line_tmp_vram_addr, 0,
         sizeof(hd_screen.line_tmp_vram_addr));
   memset(hd_screen.line_x_scroll, 0, sizeof(hd_screen.line_x_scroll));
   memset(hd_screen.line_grayscale, 0, sizeof(hd_screen.line_grayscale));
   memset(hd_screen.line_emphasis, 0, sizeof(hd_screen.line_emphasis));
}

void HDNes_RecordBgGroup(int group, uint8_t xoffset)
{
   if (group >= 0 && group < HD_BG_GROUPS)
      hd_cur->group_x[group] = xoffset & 7;
}

void HDNes_SpriteFetchStart(int line)
{
   if (line < 0 || line > HD_SCREEN_HEIGHT)
      line = HD_SCREEN_HEIGHT;
   hd_sprite_line = line;
   hd_screen.lines[line].sprite_count = 0;
}

void HDNes_RecordSprite(int slot, uint8_t sx, uint8_t atr,
      uint8_t *tile_base, uint8_t row, uint8_t ca0, uint8_t ca1)
{
   hd_line *l = &hd_screen.lines[hd_sprite_line];
   hd_tile_rec *s;
   if (slot < 0 || slot >= HD_MAX_LINE_SPRITES)
      return;
   s = &l->sprites[slot];
   s->x = sx;
   s->offset_y = row & 7;
   s->hmirror = (atr & HD_ATR_HFLIP) ? 1 : 0;
   s->vmirror = (atr & HD_ATR_VFLIP) ? 1 : 0;
   s->bg_priority = (atr & HD_ATR_SPBACK) ? 1 : 0;
   s->palette_offset = (uint8_t)(0x10 + ((atr & 3) << 2));
   s->ca0 = ca0;
   s->ca1 = ca1;
   if (hd.is_chr_ram_game)
   {
      s->key.is_chr_ram = 1;
      s->key.tile_index = hd_chr_ram_index(tile_base);
      memcpy(s->key.tile_data, tile_base, 16);
   }
   else
      s->key.tile_index = hd_chr_index(tile_base);
   l->sprite_count = (uint8_t)(slot + 1);
}

static uint8_t hd_read_palette_ram(uint32_t addr)
{
   addr &= 0x1F;
   if (addr & 3)
      return PALRAM[addr] & 0x3F;
   if (addr & 0xC)
      return UPALRAM[((addr & 0xC) >> 2) - 1] & 0x3F;
   return PALRAM[0] & 0x3F;
}

/* The palette as Mesen puts it in a tile key: colours 1 to 3, and what
 * colour 0 shows on top. */
static uint32_t hd_palette_key(unsigned base, uint32_t top)
{
   return (uint32_t)PALRAM[base + 3] |
         ((uint32_t)PALRAM[base + 2] << 8) |
         ((uint32_t)PALRAM[base + 1] << 16) |
         (hd.version >= 100 ? top << 24 : 0);
}

/* Reference sprite `n` from the pixels it covers. */
static void hd_reference_sprite(hd_line *l, int line, int n, int start)
{
   hd_tile_rec *s = &l->sprites[n];
   int x   = s->x < start ? start : s->x;
   int end = s->x + 8 > HD_SCREEN_WIDTH ? HD_SCREEN_WIDTH : s->x + 8;
   int i;

   s->key.palette_colors = hd_palette_key(s->palette_offset, 0xFF);
   for (i = 1; i < 4; i++)
      s->colors[i] = hd_read_palette_ram(s->palette_offset + i);
   for (; x < end; x++)
   {
      int shift = x - s->x;
      int bit   = s->hmirror ? shift : 7 - shift;
      hd_sprite_ref *r;
      if (l->ref_count[x] == HD_MAX_SPRITES_PIXEL)
         continue;
      r           = &l->refs[x][l->ref_count[x]++];
      r->addition = 0;
      r->line     = (uint8_t)line;
      r->rec      = (uint8_t)n;
      r->offset_x = (uint8_t)shift;
      r->flags    = (uint8_t)(((s->ca0 >> bit) & 1) |
            (((s->ca1 >> bit) & 1) << 1));
   }
}

void HDNes_RecordLine(int line, const uint8_t *xbuf_line, int rendis)
{
   hd_line *l;
   uint32_t bg_pal_colors[4];
   uint8_t ppu1 = PPU[1];
   int i;

   if (line < 0 || line >= HD_SCREEN_HEIGHT || !hd_screen.lines)
      return;

   l = &hd_screen.lines[line];
   hd_screen.line_grayscale[line] = ppu1 & 0x01;
   hd_screen.line_emphasis[line] = (uint8_t)(ppu1 >> 5);

   /* ---- background ---- */
   l->backdrop = PALRAM[0] & 0x3F;
   memcpy(l->color, xbuf_line, HD_SCREEN_WIDTH);
   memset(l->bg_replaced, 0, sizeof(l->bg_replaced));
   if (!(ppu1 & 0x08) || (rendis & 2))
      l->bg_start = HD_SCREEN_WIDTH;
   else
      l->bg_start = (ppu1 & 0x02) ? 0 : 8;
   for (i = 0; i < 4; i++)
      bg_pal_colors[i] = hd_palette_key((unsigned)i << 2, PALRAM[0]);
   for (i = 0; i < HD_BG_FETCH_SLOTS; i++)
      l->bg[i].key.palette_colors =
            bg_pal_colors[l->bg[i].palette_offset >> 2];

   /* ---- sprites ---- */
   memset(l->ref_count, 0, sizeof(l->ref_count));
   if (hd_sprite_line != line)
   {
      /* Rendering was off when this line's would have been fetched. */
      const hd_line *from = &hd_screen.lines[hd_sprite_line];
      l->sprite_count     = from->sprite_count;
      memcpy(l->sprites, from->sprites,
            from->sprite_count * sizeof(l->sprites[0]));
      hd_sprite_line      = line;
   }
   if ((ppu1 & 0x10) && !(rendis & 1))
      for (i = 0; i < l->sprite_count; i++)
         hd_reference_sprite(l, line, i, (ppu1 & 0x04) ? 0 : 8);

   hd_cur = &hd_screen.lines[HD_SCREEN_HEIGHT];
}

/* ---- watched memory --------------------------------------------------- */

/* What memory holds at a CPU address, as Mesen's DebugRead sees it. A
 * watch must not change the machine, so a register is never read: many
 * advance an address, acknowledge an IRQ or shift out a bit. */
static uint8_t hd_debug_cpu_read(uint32_t addr)
{
   readfunc f;
   addr &= 0xFFFF;
   if (addr < 0x2000)
      return RAM[addr & 0x7FF];
   if (addr < 0x4020)
      return 0;
   if (addr >= 0x8000)
      return Page[addr >> 11][addr];
   f = ARead[addr];
   if (!f)
      return 0;
   /* $6000-$7FFF is RAM a board may read its own way. Below it only
    * mapped pages and the MMC5's own RAM are memory. */
   if (addr >= 0x6000 || f == CartBR || f == CartBROB ||
         (MMC5Hack && addr >= 0x5C00))
      return f(addr);
   return (uint8_t)(addr >> 8);
}

static uint8_t hd_debug_ppu_read(uint32_t addr)
{
   addr &= 0x3FFF;
   if (addr >= 0x3F00)
      return hd_read_palette_ram(addr);
   if (addr >= 0x2000)
   {
      uint32_t a = addr & 0xFFF;
      if (vnapage[(a >> 10) & 3])
         return vnapage[(a >> 10) & 3][a & 0x3FF];
      return 0;
   }
   if (VPage[addr >> 10])
      return VPage[addr >> 10][addr];
   return 0;
}

void HDNes_FrameEnd(void)
{
   uint32_t i;
   if (!hdnes_active)
      return;
   hd_screen.frame_number++;
   for (i = 0; i < hd.watch_count; i++)
   {
      uint32_t addr = hd.watch_addrs[i];
      if (addr & HD_PPU_MEM_MARKER)
         hd_screen.watch_values[i] = hd_debug_ppu_read(addr & 0x3FFF);
      else
         hd_screen.watch_values[i] = hd_debug_cpu_read(addr);
   }
}
