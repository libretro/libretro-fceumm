/* HD frame composer: C port of Mesen's HdNesPack renderer, with the
 * template scale parameter replaced by a runtime value.  Consumes the
 * per-pixel screen info recorded by hdpack_ppu.c and produces a
 * (256*scale) x (240*scale) XRGB8888 frame. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fceu-types.h"
#include "../fceu.h"
#include "../driver.h"

#include "hdpack.h"
#include "hdpack_data.h"

static uint32_t *hd_frame_buf = NULL;
static uint32_t hd_frame_pixels = 0;
static uint32_t hd_palette[64];
static uint32_t hd_user_palette[64];   /* fed from FCEUD_SetPalette */

/* per-frame background layer state */
typedef struct hd_bg_cfg
{
   int32_t bg_index;             /* index into hd.bgs[prio], -1 unused */
   int32_t priority;
   int32_t scroll_x;
   int32_t scroll_y;
   int32_t min_x;
   int32_t max_x;
   /* Per-line cache, filled by hd_on_line_start so the per-pixel draw
    * avoids re-deriving the bitmap, blend mode and brightness. */
   const uint32_t *row;          /* first source pixel for this line, at
                                  * bitmap column (left - scroll_x)*scale */
   uint32_t        bmp_width;
   uint8_t         blend_mode;
   uint8_t         brightness;
   uint8_t         simple_copy;  /* scale==1, ALPHA blend, brightness 255 */
   /* Screen-x range (inclusive) over which this line's source bitmap
    * row has any non-transparent pixel, derived from the bitmap's
    * per-row extent. The span blit intersects [min_x,max_x] with this
    * to skip fully-transparent leading/trailing runs. If the source
    * bitmap lacks precomputed extents, opaque_lo/opaque_hi cover the
    * whole width so behaviour is unchanged. */
   int32_t         opaque_lo;
   int32_t         opaque_hi;
} hd_bg_cfg;

static hd_bg_cfg hd_bg_cfgs[HD_BG_LAYER_COUNT];
static uint8_t hd_active_bg_count[4];

/* Per-line scratch used by the span-based compositor (HDNes_ComposeFrame):
 *   hd_line_has_bg[x]  - nonzero if a custom background covered pixel x
 *                        during BG groups 0 or 1 (drives the SD tile
 *                        fallback, matching the old per-pixel
 *                        has_background accumulation).
 *   hd_line_low_bg_spr[x] - the lowest behind-background sprite index that
 *                        drew an opaque pixel at x (999 if none), recorded
 *                        in the behind-sprite pass and read in the front-
 *                        sprite pass, exactly as the old per-pixel
 *                        lowest_bg_sprite local did. */
static uint8_t  hd_line_has_bg[HD_SCREEN_WIDTH];
static int16_t  hd_line_low_bg_spr[HD_SCREEN_WIDTH];

static int32_t hd_scroll_x_line;
static hd_pack_tile *hd_cached_tile;
static int hd_use_cached_tile;
static int hd_cache_enabled;

/* Results of the conditions this frame, -1 where not evaluated yet. */
static int8_t *hd_cond_results;

/* From a tile with conditions, the first tile of its chain that can match
 * this frame: many tiles can share a key, and most are ruled out for the
 * whole frame by a memory or frame condition. One per tile for the key
 * chains, then one per tile for the default chains. */
typedef struct hd_live_tile
{
   uint32_t frame;               /* hd_live_frame when valid */
   uint32_t tile;                /* (index + 1) * 2, + 1 if a tile on the way
                                  * rules out hd_cached_tile */
} hd_live_tile;

static hd_live_tile *hd_live_tiles;
static uint32_t hd_live_frame;

/* What a tile looks like from one pixel, lent by its line's records. */
typedef struct hd_tile_view
{
   const hd_tile_rec *rec;
   const hd_tile_key *key;
   int32_t tile_index;           /* the key's, or its fallback tile */
   uint8_t offset_x;
   uint8_t replaced;             /* a fallback tile was found for it */
} hd_tile_view;

/* ---- additional-sprite match cache ------------------------------------- */

typedef struct hd_add_node
{
   uint16_t addition_idx;
   int32_t next;
} hd_add_node;

typedef struct hd_add_entry
{
   hd_tile_key key;
   int32_t first;                /* -1 = no matches; index into node pool */
   uint32_t gen;                 /* live when equal to hd_add_gen */
} hd_add_entry;

/* The match cache is a memo of hd_add_cache_build, made at its full size
 * when the pack loads. Lookups use only the first hd_add_map_cap entries,
 * starting small so a game with few keys keeps a cache-hot table; when
 * those are half full the window doubles, up to HD_ADD_MAP_CAP. Growing,
 * or running out of nodes, resets the memo by generation, without
 * clearing or rehashing. CHR RAM games can make unbounded unique keys. */
#define HD_ADD_MAP_CAP   8192u
#define HD_ADD_MAP_MIN    256u
#define HD_ADD_NODE_MIN 16384u

static hd_add_entry *hd_add_map = NULL;
static uint32_t hd_add_map_cap = HD_ADD_MAP_MIN;
static uint32_t hd_add_map_count = 0;
static uint32_t hd_add_gen = 1;
static hd_add_node *hd_add_nodes = NULL;
static uint32_t hd_add_node_count = 0;
static uint32_t hd_add_node_cap = 0;

static void hd_add_cache_free(void)
{
   free(hd_add_map);
   hd_add_map = NULL;
   free(hd_add_nodes);
   hd_add_nodes = NULL;
   hd_add_map_count = 0;
   hd_add_node_count = 0;
   hd_add_node_cap = 0;
   hd_add_map_cap = HD_ADD_MAP_MIN;
   hd_add_gen = 1;
}

static int hd_add_cache_init(void)
{
   hd_add_cache_free();
   if (!hd.addition_count)
      return 1;
   hd_add_node_cap = hd.addition_count > HD_ADD_NODE_MIN ?
         hd.addition_count : HD_ADD_NODE_MIN;
   hd_add_map   = (hd_add_entry*)calloc(HD_ADD_MAP_CAP, sizeof(hd_add_entry));
   hd_add_nodes = (hd_add_node*)malloc(hd_add_node_cap * sizeof(hd_add_node));
   if (!hd_add_map || !hd_add_nodes)
   {
      hd_add_cache_free();
      return 0;
   }
   return 1;
}

static void hd_add_cache_reset(void)
{
   if (!++hd_add_gen)
   {
      memset(hd_add_map, 0, HD_ADD_MAP_CAP * sizeof(hd_add_entry));
      hd_add_gen = 1;
   }
   hd_add_map_count = 0;
   hd_add_node_count = 0;
}

/* Memory and frame conditions do not depend on when they are evaluated.
 * Put them first, unless the list has one that looks at a place on the
 * picture: drawing can replace the tile there by its fallback. */
static void hd_sort_conditions(hd_pack_tile *t)
{
   uint16_t i, n = 0;
   for (i = 0; i < t->cond_count; i++)
   {
      uint8_t type = hd.conds[t->cond_idx[i]].type;
      if (type == HD_COND_TILE_AT_POS || type == HD_COND_SPRITE_AT_POS)
         break;
   }
   if (i == t->cond_count)
   {
      for (i = 0; i < t->cond_count; i++)
      {
         uint16_t idx = t->cond_idx[i];
         if (hd.conds[idx].use_cache)
         {
            uint16_t k;
            for (k = i; k > n; k--)
               t->cond_idx[k] = t->cond_idx[k - 1];
            t->cond_idx[n++] = idx;
         }
      }
   }
   for (n = 0; n < t->cond_count; n++)
      if (!hd.conds[t->cond_idx[n]].use_cache)
         break;
   t->frame_conds = n;
}

static void hd_cond_cache_free(void)
{
   free(hd_cond_results);
   free(hd_live_tiles);
   hd_cond_results = NULL;
   hd_live_tiles   = NULL;
}

static int hd_cond_cache_init(void)
{
   uint32_t i;
   hd_cond_cache_free();
   hd_live_frame   = 0;
   hd_cond_results = (int8_t*)malloc(hd.cond_count ? hd.cond_count : 1);
   hd_live_tiles   = (hd_live_tile*)calloc(hd.tile_count ? hd.tile_count : 1,
         2 * sizeof(hd_live_tile));
   if (!hd_cond_results || !hd_live_tiles)
   {
      hd_cond_cache_free();
      return 0;
   }
   for (i = 0; i < hd.tile_count; i++)
      hd_sort_conditions(&hd.tiles[i]);
   return 1;
}

static void hd_cond_cache_reset(void)
{
   memset(hd_cond_results, -1, hd.cond_count);
   if (!++hd_live_frame)
   {
      memset(hd_live_tiles, 0,
            (size_t)hd.tile_count * 2 * sizeof(hd_live_tile));
      hd_live_frame = 1;
   }
}

int hd_render_init(void)
{
   uint32_t pixels = (HD_SCREEN_WIDTH * hd.scale) *
         (HD_SCREEN_HEIGHT * hd.scale);
   if (hd_frame_buf && hd_frame_pixels != pixels)
   {
      free(hd_frame_buf);
      hd_frame_buf = NULL;
   }
   if (!hd_frame_buf)
   {
      hd_frame_buf = (uint32_t*)malloc(pixels * sizeof(uint32_t));
      if (!hd_frame_buf)
         return 0;
      hd_frame_pixels = pixels;
   }
   memset(hd_frame_buf, 0, pixels * sizeof(uint32_t));
   return hd_cond_cache_init() && hd_add_cache_init();
}

void hd_render_free(void)
{
   if (hd_frame_buf)
      free(hd_frame_buf);
   hd_frame_buf = NULL;
   hd_frame_pixels = 0;
   hd_cond_cache_free();
   hd_add_cache_free();
}

void HDNes_SetPaletteColor(unsigned index, uint8_t r, uint8_t g, uint8_t b)
{
   if (index < 64)
      hd_user_palette[index] = 0xFF000000u |
            ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* ---- condition evaluation ------------------------------------------------ */

/* The background tile of a pixel; 0 when there is none. */
static INLINE int hd_view_background(const hd_line *l, unsigned x,
      hd_tile_view *v)
{
   unsigned pos;
   if (x < l->bg_start)
      return 0;
   pos    = x + l->group_x[x >> 3];
   v->rec = &l->bg[pos >> 3];
   if (v->rec->key.tile_index == HD_NO_TILE)
      return 0;
   v->key        = &v->rec->key;
   v->tile_index = v->key->tile_index;
   if ((l->bg_replaced[x >> 3] >> (x & 7)) & 1)
      v->tile_index = HD_FALLBACK_TILE(v->tile_index);
   v->offset_x   = (uint8_t)(pos & 7);
   v->replaced   = 0;
   return 1;
}

static INLINE void hd_view_sprite(const hd_sprite_ref *r, hd_tile_view *v)
{
   const hd_line *l = &hd_screen.lines[r->line];
   v->rec        = (r->rec & HD_REF_BG) ?
         &l->bg[r->rec & ~HD_REF_BG] : &l->sprites[r->rec];
   v->key        = r->addition ?
         &hd.additions[r->addition - 1].additional : &v->rec->key;
   v->tile_index = v->key->tile_index;
   if (r->flags & HD_REF_REPLACED)
      v->tile_index = HD_FALLBACK_TILE(v->tile_index);
   v->offset_x   = r->offset_x;
   v->replaced   = 0;
}

static int hd_cond_check(uint16_t idx, int x, int y,
      const hd_tile_view *tile);

static int hd_tile_matches_cond(const hd_condition *c,
      const hd_tile_view *target)
{
   const hd_tile_key *key = target->key;
   if (key->palette_colors != c->palette_colors && !c->ignore_palette)
      return 0;
   if (c->tile_index >= 0)
      return target->tile_index == c->tile_index ||
            HD_FALLBACK_TILE(target->tile_index) == c->tile_index;
   return memcmp(key->tile_data, c->tile_data, 16) == 0;
}

/* Whether the background tile, or a sprite, of a pixel is the one a
 * condition asks for. */
static int hd_background_matches_cond(const hd_condition *c, int pixel)
{
   hd_tile_view v;
   return hd_view_background(&hd_screen.lines[pixel >> 8],
            (unsigned)pixel & 0xFF, &v) && hd_tile_matches_cond(c, &v);
}

static int hd_sprite_matches_cond(const hd_condition *c, int pixel)
{
   const hd_line *l = &hd_screen.lines[pixel >> 8];
   int x = pixel & 0xFF;
   int i;
   for (i = 0; i < l->ref_count[x]; i++)
   {
      hd_tile_view v;
      hd_view_sprite(&l->refs[x][i], &v);
      if (hd_tile_matches_cond(c, &v))
         return 1;
   }
   return 0;
}

static int hd_cond_check_internal(const hd_condition *c, int x, int y,
      const hd_tile_view *tile)
{
   switch (c->type)
   {
      case HD_COND_HMIRROR:
         return tile && tile->rec->hmirror;
      case HD_COND_VMIRROR:
         return tile && tile->rec->vmirror;
      case HD_COND_BGPRIORITY:
         return tile && tile->rec->bg_priority;
      case HD_COND_SPRITE_PALETTE:
         return tile && tile->rec->palette_offset ==
               (uint8_t)(0x10 + (c->operand_a << 2));

      case HD_COND_FRAME_RANGE:
         if (c->operand_a == 0)
            return 0;
         return (hd_screen.frame_number % c->operand_a) >= c->operand_b;

      case HD_COND_MEMORY_CHECK:
      case HD_COND_MEMORY_CHECK_CONST:
      {
         uint8_t a = 0;
         uint8_t b;
         if (c->watch_slot_a >= 0)
            a = hd_screen.watch_values[c->watch_slot_a] & c->mask;
         if (c->type == HD_COND_MEMORY_CHECK)
         {
            b = 0;
            if (c->watch_slot_b >= 0)
               b = hd_screen.watch_values[c->watch_slot_b] & c->mask;
         }
         else
            b = (uint8_t)c->operand_b;
         switch (c->op)
         {
            case HD_OP_EQ: return a == b;
            case HD_OP_NE: return a != b;
            case HD_OP_GT: return a > b;
            case HD_OP_LT: return a < b;
            case HD_OP_LE: return a <= b;
            case HD_OP_GE: return a >= b;
         }
         return 0;
      }

      case HD_COND_POS_CHECK_X:
      case HD_COND_POS_CHECK_Y:
      case HD_COND_ORIGIN_POS_CHECK_X:
      case HD_COND_ORIGIN_POS_CHECK_Y:
      {
         uint32_t val;
         switch (c->type)
         {
            case HD_COND_POS_CHECK_Y:
               val = (uint32_t)y;
               break;
            case HD_COND_ORIGIN_POS_CHECK_X:
               val = tile->rec->hmirror
                     ? (uint32_t)(x - (7 - tile->offset_x))
                     : (uint32_t)(x - tile->offset_x);
               break;
            case HD_COND_ORIGIN_POS_CHECK_Y:
               val = tile->rec->vmirror
                     ? (uint32_t)(y - (7 - tile->rec->offset_y))
                     : (uint32_t)(y - tile->rec->offset_y);
               break;
            case HD_COND_POS_CHECK_X:
            default:
               val = (uint32_t)x;
               break;
         }
         switch (c->op)
         {
            case HD_OP_EQ: return val == c->operand_b;
            case HD_OP_NE: return val != c->operand_b;
            case HD_OP_GT: return val > c->operand_b;
            case HD_OP_LT: return val < c->operand_b;
            case HD_OP_LE: return val <= c->operand_b;
            case HD_OP_GE: return val >= c->operand_b;
         }
         return 0;
      }

      case HD_COND_TILE_AT_POS:
      {
         if (c->pixel_offset < 0)
            return 0;
         return hd_background_matches_cond(c, c->pixel_offset);
      }

      case HD_COND_TILE_NEARBY:
      {
         int pixel_index = c->pixel_offset + (y * 256) + x;
         if (pixel_index < 0 || pixel_index >= HD_PIXEL_COUNT)
            return 0;
         return hd_background_matches_cond(c, pixel_index);
      }

      case HD_COND_SPRITE_AT_POS:
         if (c->pixel_offset < 0)
            return 0;
         return hd_sprite_matches_cond(c, c->pixel_offset);

      case HD_COND_SPRITE_NEARBY:
      {
         int x_sign = (tile && tile->rec->hmirror) ? -1 : 1;
         int y_sign = (tile && tile->rec->vmirror) ? -1 : 1;
         int pixel_index = ((y + c->tile_y * y_sign) * 256) + x +
               (c->tile_x * x_sign);
         if (pixel_index < 0 || pixel_index >= HD_PIXEL_COUNT)
            return 0;
         return hd_sprite_matches_cond(c, pixel_index);
      }
   }
   return 0;
}

static int hd_cond_check(uint16_t idx, int x, int y,
      const hd_tile_view *tile)
{
   const hd_condition *c;
   int result = hd_cond_results[idx];
   if (result >= 0)
      return result;
   c = &hd.conds[idx];
   result = hd_cond_check_internal(c, x, y, tile);
   if (c->negate)
      result = !result;
   if (c->use_cache)
      hd_cond_results[idx] = (int8_t)(result ? 1 : 0);
   return result;
}

/* Whether conditions `from` up to `to` of a tile all hold. */
static INLINE int hd_tile_matches_conditions(const hd_pack_tile *t,
      uint16_t from, uint16_t to, int x, int y, const hd_tile_view *tile)
{
   uint16_t i;
   for (i = from; i < to; i++)
   {
      if (!hd_cond_check(t->cond_idx[i], x, y, tile))
         return 0;
   }
   return 1;
}

/* ---- images ------------------------------------------------------------- */

static void hd_tile_update_flags(hd_pack_tile *t)
{
   size_t count = (size_t)t->width * t->height;
   size_t i;
   t->blank = 1;
   t->has_transparent = 0;
   t->fully_transparent = 1;
   for (i = 0; i < count; i++)
   {
      if (t->hd_data[i] != t->hd_data[0])
         t->blank = 0;
      if ((t->hd_data[i] & 0xFF000000u) != 0xFF000000u)
         t->has_transparent = 1;
      if (t->hd_data[i] & 0xFF000000u)
         t->fully_transparent = 0;
   }
}

/* Tiles by sheet, then by where they are cut from it. */
static int hd_tile_rect_cmp(const void *a, const void *b)
{
   const hd_pack_tile *ta = *(const hd_pack_tile * const *)a;
   const hd_pack_tile *tb = *(const hd_pack_tile * const *)b;
   if (ta->bitmap_index != tb->bitmap_index)
      return ta->bitmap_index < tb->bitmap_index ? -1 : 1;
   if (ta->y != tb->y)
      return ta->y < tb->y ? -1 : 1;
   if (ta->x != tb->x)
      return ta->x < tb->x ? -1 : 1;
   if (ta->height != tb->height)
      return ta->height < tb->height ? -1 : 1;
   if (ta->width != tb->width)
      return ta->width < tb->width ? -1 : 1;
   return 0;
}

static int hd_tile_fits(const hd_pack_tile *t, const hd_bitmap *bmp)
{
   size_t total = (size_t)bmp->width * bmp->height;
   size_t offset, span;
   if (!t->width || !t->height || t->y >= bmp->height ||
         t->height > bmp->height || t->x >= total || t->width > total)
      return 0;
   offset = (size_t)t->y * bmp->width + t->x;
   span   = (size_t)(t->height - 1) * bmp->width + t->width;
   return span <= total && offset <= total - span;
}

/* Replace a decoded sheet by the `count` sorted tiles cut from it, one
 * after another. Drawing a pixel reads a few rows of one tile; packed,
 * those rows are neighbours in the cache, while in the sheet they are a
 * sheet's width apart. Tiles cut from the same place share one copy. */
static void hd_sheet_cut(hd_bitmap *bmp, hd_pack_tile **tiles,
      uint32_t count)
{
   uint32_t *block = NULL;
   uint32_t *out;
   size_t pixels = 0;
   uint32_t i;
   const hd_pack_tile *last = NULL;

   for (i = 0; i < count; i++)
   {
      if (!hd_tile_fits(tiles[i], bmp))
         continue;
      if (!last || hd_tile_rect_cmp(&last, &tiles[i]))
         pixels += (size_t)tiles[i]->width * tiles[i]->height;
      last = tiles[i];
   }
   if (pixels && pixels <= (size_t)-1 / sizeof(uint32_t))
   {
      block = (uint32_t*)malloc(pixels * sizeof(uint32_t));
      if (!block)
         hd_log("Out of memory for the tiles of %s", bmp->name);
   }

   out  = block;
   last = NULL;
   for (i = 0; block && i < count; i++)
   {
      hd_pack_tile *t = tiles[i];
      if (!hd_tile_fits(t, bmp))
         continue;
      if (last && !hd_tile_rect_cmp(&last, &t))
         t->hd_data = last->hd_data;
      else
      {
         const uint32_t *in = bmp->pixels + (size_t)t->y * bmp->width + t->x;
         uint32_t y;
         t->hd_data = out;
         for (y = 0; y < t->height; y++)
         {
            memcpy(out, in, t->width * sizeof(uint32_t));
            out += t->width;
            in  += bmp->width;
         }
      }
      hd_tile_update_flags(t);
      last = t;
   }

   free(bmp->pixels);
   bmp->pixels = block;
}

/* Decode every image the pack draws from, while the game loads: nothing
 * may be decoded or allocated once it runs. Sheets are decoded one at a
 * time, so only one is ever held whole. */
int hd_render_load_images(void)
{
   hd_pack_tile **order;
   uint32_t i, n;

   if (hd.tile_count)
   {
      order = (hd_pack_tile**)malloc(hd.tile_count * sizeof(*order));
      if (!order)
         return 0;
      for (i = 0; i < hd.tile_count; i++)
      {
         hd_pack_tile *t      = &hd.tiles[i];
         t->hd_data           = NULL;
         t->blank             = 1;
         t->has_transparent   = 1;
         t->fully_transparent = 1;
         order[i]             = t;
      }
      qsort(order, hd.tile_count, sizeof(*order), hd_tile_rect_cmp);
      for (i = 0; i < hd.tile_count; i += n)
      {
         uint32_t index = order[i]->bitmap_index;
         for (n = 1; i + n < hd.tile_count; n++)
            if (order[i + n]->bitmap_index != index)
               break;
         if (index < hd.bitmap_count && hd_bitmap_decode(&hd.bitmaps[index]))
            hd_sheet_cut(&hd.bitmaps[index], &order[i], n);
      }
      free(order);
   }
   for (i = 0; i < hd.bg_bitmap_count; i++)
   {
      if (hd_bitmap_decode(&hd.bg_bitmaps[i]) && hd.scale == 1)
         hd_bitmap_find_extents(&hd.bg_bitmaps[i]);
   }
   /* A sheet no tile is cut from still holds its file. */
   for (i = 0; i < hd.bitmap_count; i++)
   {
      if (hd.bitmaps[i].file_data)
         free(hd.bitmaps[i].file_data);
      hd.bitmaps[i].file_data = NULL;
      hd.bitmaps[i].file_size = 0;
   }
   return 1;
}

/* ---- colour helpers ------------------------------------------------------ */

static INLINE void hd_blend_alpha(uint8_t *output, const uint8_t *input)
{
   unsigned inverted_alpha = 256 - input[3];
   output[0] = (uint8_t)(input[0] + ((inverted_alpha * output[0]) >> 8));
   output[1] = (uint8_t)(input[1] + ((inverted_alpha * output[1]) >> 8));
   output[2] = (uint8_t)(input[2] + ((inverted_alpha * output[2]) >> 8));
   output[3] = 0xFF;
}

static INLINE void hd_blend_add(uint8_t *output, const uint8_t *input)
{
   int v;
   v = (int)input[0] + output[0]; output[0] = (uint8_t)(v > 255 ? 255 : v);
   v = (int)input[1] + output[1]; output[1] = (uint8_t)(v > 255 ? 255 : v);
   v = (int)input[2] + output[2]; output[2] = (uint8_t)(v > 255 ? 255 : v);
   output[3] = 0xFF;
}

static INLINE void hd_blend_subtract(uint8_t *output, const uint8_t *input)
{
   int v;
   v = (int)output[0] - input[0]; output[0] = (uint8_t)(v < 0 ? 0 : v);
   v = (int)output[1] - input[1]; output[1] = (uint8_t)(v < 0 ? 0 : v);
   v = (int)output[2] - input[2]; output[2] = (uint8_t)(v < 0 ? 0 : v);
   output[3] = 0xFF;
}

static INLINE uint32_t hd_adjust_brightness(const uint8_t *input,
      int brightness)
{
   int r = (brightness * ((int)input[0] + 1)) >> 8;
   int g = (brightness * ((int)input[1] + 1)) >> 8;
   int b = (brightness * ((int)input[2] + 1)) >> 8;
   if (r > 255) r = 255;
   if (g > 255) g = 255;
   if (b > 255) b = 255;
   return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) |
         ((uint32_t)input[3] << 24);
}

static INLINE void hd_draw_color(uint32_t color, uint32_t *out,
      uint32_t screen_width, uint32_t scale)
{
   uint32_t i, j;
   for (i = 0; i < scale; i++)
   {
      for (j = 0; j < scale; j++)
         out[j] = color;
      out += screen_width;
   }
}

/* ---- HD tile draw --------------------------------------------------------- */

static void hd_draw_tile(const hd_tile_view *view,
      const hd_pack_tile *hd_tile, uint32_t *out, uint32_t screen_width,
      uint32_t scale)
{
   const uint32_t *bitmap = hd_tile->hd_data;
   const hd_tile_rec *rec = view->rec;
   uint32_t tile_width = 8 * scale;
   uint8_t tile_offset_x = rec->hmirror
         ? (uint8_t)(7 - view->offset_x) : view->offset_x;
   int32_t bitmap_offset = (int32_t)((rec->offset_y * scale) *
         tile_width + tile_offset_x * scale);
   int32_t small_inc = 1;
   int32_t large_inc = (int32_t)(tile_width - scale);
   uint32_t x, y;

   if (hd_tile->fully_transparent)
      return;
   if (hd_tile->width != tile_width)
      return;

   if (rec->hmirror)
   {
      bitmap_offset += (int32_t)scale - 1;
      small_inc = -1;
      large_inc = (int32_t)(tile_width + scale);
   }
   if (rec->vmirror)
   {
      bitmap_offset += (int32_t)(tile_width * (scale - 1));
      large_inc = (rec->hmirror ? (int32_t)scale : -(int32_t)scale)
            - (int32_t)tile_width;
   }

   if (hd_tile->has_transparent || hd_tile->brightness != 255)
   {
      for (y = 0; y < scale; y++)
      {
         for (x = 0; x < scale; x++)
         {
            uint32_t rgb;
            uint32_t src = bitmap[bitmap_offset];
            if (hd_tile->brightness == 255)
               rgb = src;
            else
               rgb = hd_adjust_brightness(
                     (const uint8_t*)&bitmap[bitmap_offset],
                     hd_tile->brightness);

            if (!hd_tile->has_transparent ||
                  (src & 0xFF000000u) == 0xFF000000u)
               *out = rgb;
            else if (src & 0xFF000000u)
               hd_blend_alpha((uint8_t*)out, (const uint8_t*)&rgb);

            out++;
            bitmap_offset += small_inc;
         }
         bitmap_offset += large_inc;
         out += screen_width - scale;
      }
   }
   else
   {
      for (y = 0; y < scale; y++)
      {
         for (x = 0; x < scale; x++)
         {
            *out = bitmap[bitmap_offset];
            out++;
            bitmap_offset += small_inc;
         }
         bitmap_offset += large_inc;
         out += screen_width - scale;
      }
   }
}

/* ---- custom backgrounds ---------------------------------------------------- */

static void hd_draw_custom_background(const hd_background *bg,
      const uint32_t *png, uint32_t width, uint32_t *out,
      uint32_t screen_width, uint32_t scale)
{
   uint32_t i, j;

   for (i = 0; i < scale; i++)
   {
      for (j = 0; j < scale; j++)
      {
         uint32_t pixel = png[j];
         if (bg->brightness != 255)
            pixel = hd_adjust_brightness((const uint8_t*)&png[j],
                  bg->brightness);
         switch (bg->blend_mode)
         {
            case HD_BLEND_ALPHA:
               if (pixel >= 0xFF000000u)
                  out[j] = pixel;
               else if (pixel >= 0x01000000u)
                  hd_blend_alpha((uint8_t*)&out[j],
                        (const uint8_t*)&pixel);
               break;
            case HD_BLEND_ADD:
               hd_blend_add((uint8_t*)&out[j], (const uint8_t*)&pixel);
               break;
            case HD_BLEND_SUBTRACT:
               hd_blend_subtract((uint8_t*)&out[j],
                     (const uint8_t*)&pixel);
               break;
         }
      }
      out += screen_width;
      png += width;
   }
}

static int32_t hd_get_layer_index(uint8_t priority)
{
   uint32_t i;
   for (i = 0; i < hd.bg_count[priority]; i++)
   {
      const hd_background *bg = &hd.bgs[priority][i];
      uint16_t k;
      int is_match = 1;
      for (k = 0; k < bg->cond_count; k++)
      {
         if (!hd_cond_check(bg->cond_idx[k], 0, 0, NULL))
         {
            is_match = 0;
            break;
         }
      }
      if (is_match)
         return (int32_t)i;
   }
   return -1;
}

static void hd_on_line_start(int y)
{
   uint16_t t = hd_screen.line_tmp_vram_addr[y];
   uint8_t xscroll = hd_screen.line_x_scroll[y];
   int32_t scroll_y;
   int layer;
   int i;

   hd_scroll_x_line = ((t & 0x1F) << 3) | xscroll |
         ((t & 0x400) ? 0x100 : 0);
   hd_use_cached_tile = 0;

   scroll_y = (int32_t)((((t & 0x3E0) >> 2) | ((t & 0x7000) >> 12)) +
         ((t & 0x800) ? 240 : 0));

   for (layer = 0; layer < 4; layer++)
   {
      for (i = 0; i < hd_active_bg_count[layer]; i++)
      {
         hd_bg_cfg *cfg = &hd_bg_cfgs[layer * HD_PRIO_PER_LAYER + i];
         const hd_background *bg;
         hd_bitmap *bmp;
         if (cfg->bg_index < 0)
            continue;
         bg = &hd.bgs[cfg->priority][cfg->bg_index];
         bmp = &hd.bg_bitmaps[bg->bitmap_index];
         if (!bmp->pixels)
         {
            cfg->min_x = -1;
            cfg->max_x = -1;
            continue;
         }

         cfg->scroll_x = (int32_t)(hd_scroll_x_line * bg->h_scroll_ratio);
         cfg->scroll_y = (int32_t)(scroll_y * bg->v_scroll_ratio);
         if (y >= -cfg->scroll_y &&
               (uint32_t)((y + (int32_t)bg->top + cfg->scroll_y + 1) *
                  (int32_t)hd.scale) <= bmp->height)
         {
            uint32_t sc = hd.scale;
            cfg->min_x = -cfg->scroll_x;
            cfg->max_x = (int32_t)(bmp->width / sc) -
                  (int32_t)bg->left - cfg->scroll_x - 1;
            /* Cache the source row and draw parameters for the per-pixel
             * loop. The source column for screen x is
             * (bg->left + x + scroll_x)*scale; store the base at x==0 so
             * the draw can index by (x + scroll_x). */
            cfg->bmp_width  = bmp->width;
            cfg->row = bmp->pixels +
                  (size_t)((bg->top + y + cfg->scroll_y) * sc) *
                     bmp->width +
                  (size_t)((int32_t)bg->left) * sc;
            cfg->blend_mode = bg->blend_mode;
            cfg->brightness = bg->brightness;
            cfg->simple_copy = (uint8_t)(sc == 1 &&
                  bg->blend_mode == HD_BLEND_ALPHA &&
                  bg->brightness == 255);
            /* Translate the source row's non-transparent bitmap-column
             * extent into screen-x. srcrow[x] in the blit reads bitmap
             * column (bg->left + scroll_x + x), so a non-transparent
             * column c maps to screen x = c - bg->left - scroll_x.
             * Only meaningful for the scale-1 simple_copy path; other
             * paths leave the full-width default. */
            cfg->opaque_lo = 0;
            cfg->opaque_hi = (int32_t)(bmp->width / sc) - 1;
            if (sc == 1 && bmp->row_min && bmp->row_max)
            {
               int32_t srow_s = (int32_t)bg->top + y + cfg->scroll_y;
               uint32_t srow = (uint32_t)srow_s;
               if (srow_s < 0 || srow >= bmp->height)
               {
                  /* Out of the bitmap: leave full-width default so the
                   * existing in-range guard governs (should not happen
                   * given the guard above, but keep it safe). */
               }
               else if (bmp->row_min[srow] > bmp->row_max[srow])
               {
                  /* Fully transparent source row: nothing to draw. */
                  cfg->opaque_lo = 1;
                  cfg->opaque_hi = 0;
               }
               else
               {
                  cfg->opaque_lo = (int32_t)bmp->row_min[srow] -
                        (int32_t)bg->left - cfg->scroll_x;
                  cfg->opaque_hi = (int32_t)bmp->row_max[srow] -
                        (int32_t)bg->left - cfg->scroll_x;
               }
            }
         }
         else
         {
            cfg->min_x = -1;
            cfg->max_x = -1;
         }
      }
   }
}

static INLINE int hd_draw_background_layer(uint8_t cfg_index, uint32_t x,
      uint32_t *out, uint32_t screen_width)
{
   const hd_bg_cfg *cfg = &hd_bg_cfgs[cfg_index];
   const uint32_t *png;
   uint32_t pixel;

   if ((int32_t)x < cfg->min_x || (int32_t)x > cfg->max_x)
      return 0;

   /* Fast path: scale 1, ALPHA blend, no brightness adjust. Most
    * backgrounds (full-screen backdrops, HUD overlays) are exactly
    * this, so specialise it to a single load + opaque store/alpha
    * blend with no inner scale loops and no blend-mode switch. */
   png = cfg->row + (size_t)((int32_t)x + cfg->scroll_x) * hd.scale;
   if (cfg->simple_copy)
   {
      pixel = *png;
      if (pixel >= 0xFF000000u)
         *out = pixel;
      else if (pixel >= 0x01000000u)
         hd_blend_alpha((uint8_t*)out, (const uint8_t*)&pixel);
      return 1;
   }

   /* General path (scale > 1, non-alpha blend, or brightness). */
   {
      const hd_background *bg = &hd.bgs[cfg->priority][cfg->bg_index];
      hd_draw_custom_background(bg, png, cfg->bmp_width, out,
            screen_width, hd.scale);
   }
   return 1;
}

/* ---- tile lookup ------------------------------------------------------------ */

/* Fill in hd_live_tiles for the chain from `first` on. */
static uint32_t hd_find_live_tile(int32_t first, int is_default, int x,
      int y, const hd_tile_view *tile, hd_live_tile *live)
{
   uint32_t next = 0;
   do
   {
      const hd_pack_tile *t = &hd.tiles[first];
      next |= t->force_disable_cache;
      if (hd_tile_matches_conditions(t, 0, t->frame_conds, x, y, tile))
      {
         next |= ((uint32_t)first + 1) << 1;
         break;
      }
      first = is_default ? t->next_in_default : t->next_in_key;
   } while (first >= 0);
   live->frame = hd_live_frame;
   live->tile  = next;
   return next;
}

/* The first tile that matches in the chain from `first` on, which has
 * conditions. */
static hd_pack_tile *hd_match_chain(int32_t first, int is_default, int x,
      int y, const hd_tile_view *tile, int *disable_cache)
{
   hd_live_tile *lives = hd_live_tiles + (is_default ? hd.tile_count : 0);

   do
   {
      hd_live_tile *live = &lives[first];
      uint32_t next      = live->tile;
      hd_pack_tile *t;

      if (live->frame != hd_live_frame)
         next = hd_find_live_tile(first, is_default, x, y, tile, live);
      if (disable_cache && (next & 1))
         *disable_cache = 1;
      if (next < 2)
         break;
      t = &hd.tiles[(next >> 1) - 1];
      if (hd_tile_matches_conditions(t, t->frame_conds, t->cond_count, x, y,
               tile))
         return t;
      first = is_default ? t->next_in_default : t->next_in_key;
   } while (first >= 0);
   return NULL;
}

static hd_pack_tile *hd_get_matching_tile(uint32_t x, uint32_t y,
      hd_tile_view *tile, int *disable_cache)
{
   hd_tile_key key;
   int32_t first;
   int32_t fallback;

   if (tile->tile_index == tile->key->tile_index)
   {
      first = hd_map_find(&hd.tile_map, tile->key);
      if (first >= 0)
         goto walk;
      key = *tile->key;
   }
   else
   {
      key            = *tile->key;
      key.tile_index = tile->tile_index;
      first          = hd_map_find(&hd.tile_map, &key);
      if (first >= 0)
         goto walk;
   }

   fallback = HD_FALLBACK_TILE(key.tile_index);
   if (fallback >= 0)
   {
      int32_t org    = key.tile_index;
      key.tile_index = fallback;
      first          = hd_map_find(&hd.tile_map, &key);
      if (first < 0)
      {
         hd_tile_key dk = key;
         dk.palette_colors = 0xFFFFFFFFu;
         first = hd_map_find(&hd.default_map, &dk);
         if (first >= 0)
         {
            tile->tile_index = fallback;
            tile->replaced   = 1;
            goto walk_default;
         }
         key.tile_index = org;
      }
      else
      {
         tile->tile_index = fallback;
         tile->replaced   = 1;
         goto walk;
      }
   }

   key.palette_colors = 0xFFFFFFFFu;
   first = hd_map_find(&hd.default_map, &key);
   if (first >= 0)
      goto walk_default;
   return NULL;

walk:
   if (!hd.tiles[first].cond_count)
      return &hd.tiles[first];
   return hd_match_chain(first, 0, (int)x, (int)y, tile, disable_cache);

walk_default:
   if (!hd.tiles[first].cond_count)
      return &hd.tiles[first];
   return hd_match_chain(first, 1, (int)x, (int)y, tile, disable_cache);
}

static hd_pack_tile *hd_get_cached_matching_tile(uint32_t x, uint32_t y,
      hd_tile_view *tile)
{
   hd_pack_tile *result;
   int disable_cache = 0;

   if (((hd_scroll_x_line + (int32_t)x) & 0x07) == 0)
      hd_use_cached_tile = 0;

   if (hd_use_cached_tile)
      return hd_cached_tile;

   result = hd_get_matching_tile(x, y, tile, &disable_cache);
   if (!disable_cache && hd_cache_enabled)
   {
      hd_cached_tile = result;
      hd_use_cached_tile = 1;
   }
   return result;
}

/* ---- additional sprites ------------------------------------------------------ */

static int32_t hd_add_cache_lookup(const hd_tile_key *key, int *found)
{
   uint32_t mask, idx;
   *found = 0;
   if (!hd_add_map)
      return -1;
   mask = hd_add_map_cap - 1;
   idx = hd_tile_key_hash(key) & mask;
   for (;;)
   {
      hd_add_entry *e = &hd_add_map[idx];
      if (e->gen != hd_add_gen)
         return -1;
      if (hd_tile_key_equal(&e->key, key))
      {
         *found = 1;
         return e->first;
      }
      idx = (idx + 1) & mask;
   }
}

static int32_t hd_add_cache_build(const hd_tile_key *key,
      int check_fallback)
{
   hd_tile_key def_key;
   int32_t first = -1;
   int32_t last = -1;
   uint32_t i;
   uint32_t mask, idx;

   if (!hd_add_map)
      return -1;
   if (hd_add_map_count * 2 >= hd_add_map_cap)
   {
      if (hd_add_map_cap < HD_ADD_MAP_CAP)
         hd_add_map_cap *= 2;
      hd_add_cache_reset();
   }

   def_key = *key;
   def_key.palette_colors = 0xFFFFFFFFu;

restart:
   for (i = 0; i < hd.addition_count; i++)
   {
      const hd_addition *a = &hd.additions[i];
      int match = 0;
      if (!a->ignore_palette && hd_tile_key_equal(key, &a->original))
         match = 1;
      else if (a->ignore_palette)
      {
         hd_tile_key ok = a->original;
         ok.palette_colors = 0xFFFFFFFFu;
         if (hd_tile_key_equal(&def_key, &ok))
            match = 1;
      }
      if (!match && check_fallback)
      {
         if (a->ignore_palette ||
               key->palette_colors == a->original.palette_colors)
         {
            if (HD_FALLBACK_TILE(key->tile_index) ==
                  a->original.tile_index)
               match = 1;
         }
      }
      if (match)
      {
         int32_t node;
         if (hd_add_node_count == hd_add_node_cap)
         {
            /* The pool holds any one key's matches, so the rebuild on
             * an empty cache fits. */
            hd_add_cache_reset();
            first = -1;
            last  = -1;
            goto restart;
         }
         node = (int32_t)hd_add_node_count++;
         hd_add_nodes[node].addition_idx = (uint16_t)i;
         hd_add_nodes[node].next = -1;
         if (last >= 0)
            hd_add_nodes[last].next = node;
         else
            first = node;
         last = node;
      }
   }

   mask = hd_add_map_cap - 1;
   idx = hd_tile_key_hash(key) & mask;
   while (hd_add_map[idx].gen == hd_add_gen)
      idx = (idx + 1) & mask;
   hd_add_map[idx].gen = hd_add_gen;
   hd_add_map[idx].key = *key;
   hd_add_map[idx].first = first;
   hd_add_map_count++;

   return first;
}

/* Reference the additional tiles of a tile seen at a pixel. `ref` is how
 * a pixel refers to that tile. Returns whether it has any. */
static int hd_reference_additional_tiles(int32_t x, int32_t y,
      const hd_sprite_ref *ref, int check_fallback)
{
   hd_tile_view v;
   int found = 0;
   int any = 0;
   int32_t node;

   hd_view_sprite(ref, &v);
   node = hd_add_cache_lookup(v.key, &found);
   if (!found)
      node = hd_add_cache_build(v.key, check_fallback);
   while (node >= 0)
   {
      uint16_t idx         = hd_add_nodes[node].addition_idx;
      const hd_addition *a = &hd.additions[idx];
      int32_t tx = x + (v.rec->hmirror ? -a->offset_x : a->offset_x);
      int32_t ty = y + (v.rec->vmirror ? -a->offset_y : a->offset_y);
      if (tx >= 0 && tx < HD_SCREEN_WIDTH && ty >= 0 && ty < HD_SCREEN_HEIGHT)
      {
         hd_line *l = &hd_screen.lines[ty];
         if (l->ref_count[tx] < HD_MAX_SPRITES_PIXEL)
         {
            hd_sprite_ref *r = &l->refs[tx][l->ref_count[tx]++];
            r->addition      = (uint16_t)(idx + 1);
            r->line          = ref->line;
            r->rec           = ref->rec;
            r->offset_x      = ref->offset_x;
            r->flags         = 0;
         }
      }
      any  = 1;
      node = hd_add_nodes[node].next;
   }
   return any;
}

/* The same for the background tile of a pixel. */
static int hd_reference_background_additions(int32_t x, int32_t y,
      int check_fallback)
{
   const hd_line *l = &hd_screen.lines[y];
   hd_tile_view v;
   hd_sprite_ref ref;
   if (!hd_view_background(l, (unsigned)x, &v))
      return 0;
   ref.addition = 0;
   ref.line     = (uint8_t)y;
   ref.rec      = (uint8_t)(HD_REF_BG | (v.rec - l->bg));
   ref.offset_x = v.offset_x;
   ref.flags    = 0;
   return hd_reference_additional_tiles(x, y, &ref, check_fallback);
}

static void hd_process_additional_sprites(void)
{
   int check_fallback;
   uint32_t y_scroll;
   uint16_t tmp_vram;
   int process_bg_next_row = 1;
   int32_t x, y;

   if (!hd.addition_count)
      return;

   check_fallback = !hd.is_chr_ram_game && hd.fallback_map_count > 0;
   tmp_vram = hd_screen.line_tmp_vram_addr[0];
   y_scroll = (((tmp_vram & 0x3E0) >> 2) | ((tmp_vram & 0x7000) >> 12)) +
         ((tmp_vram & 0x800) ? 240 : 0);

   for (y = 0; y < HD_SCREEN_HEIGHT; y++)
   {
      uint16_t line_t = hd_screen.line_tmp_vram_addr[y];

      if (((y_scroll + y) & 0x07) == 0 || tmp_vram != line_t)
      {
         y_scroll = (((line_t & 0x3E0) >> 2) | ((line_t & 0x7000) >> 12)) +
               ((line_t & 0x800) ? 240 : 0);
         tmp_vram = line_t;
         process_bg_next_row = 1;
      }

      if (process_bg_next_row)
      {
         process_bg_next_row = 0;
         for (x = 0; x < HD_SCREEN_WIDTH; x++)
         {
            const hd_line *l = &hd_screen.lines[y];
            int i;
            int count = l->ref_count[x];
            for (i = 0; i < count; i++)
               hd_reference_additional_tiles(x, y, &l->refs[x][i],
                     check_fallback);
            process_bg_next_row |= hd_reference_background_additions(x,
                  y, check_fallback);
         }
      }
      else
      {
         for (x = 0; x < HD_SCREEN_WIDTH; x++)
         {
            const hd_line *l = &hd_screen.lines[y];
            int i;
            int count = l->ref_count[x];
            for (i = 0; i < count; i++)
               hd_reference_additional_tiles(x, y, &l->refs[x][i],
                     check_fallback);
         }
      }
   }
}

/* ---- per-pixel composition ------------------------------------------------- */

/* Blit one background-layer group across a scanline in tight per-layer
 * span loops instead of per-pixel-per-layer calls. For each active
 * layer in the group we walk only its in-range [min_x, max_x] and, for
 * the common simple_copy case (scale 1, ALPHA blend, full brightness),
 * do a single load + opaque store or alpha blend. The general path
 * (scale > 1, additive/subtractive blend, or brightness) defers to the
 * per-pixel hd_draw_background_layer so its exact semantics are
 * preserved. If hb is non-NULL, hb[x] is set to 1 for every pixel any
 * layer draws over (matching the old has_background accumulation).
 * line_out points at x==0 of the scanline. */
static void hd_blit_bg_group(int group, uint32_t *line_out,
      uint32_t screen_width, uint8_t *hb)
{
   uint32_t scale = hd.scale;
   int count = hd_active_bg_count[group];
   int i;

   for (i = 0; i < count; i++)
   {
      const hd_bg_cfg *cfg =
            &hd_bg_cfgs[group * HD_PRIO_PER_LAYER + i];
      int32_t lo = cfg->min_x;
      int32_t hi = cfg->max_x;
      int32_t x;

      if (lo < 0)
         lo = 0;
      if (hi > (int32_t)HD_SCREEN_WIDTH - 1)
         hi = (int32_t)HD_SCREEN_WIDTH - 1;
      if (lo > hi)
         continue;

      if (cfg->simple_copy)
      {
         const uint32_t *srcrow = cfg->row + cfg->scroll_x;
         /* Clip the actual draw to the source row's non-transparent
          * extent: pixels outside [opaque_lo, opaque_hi] are guaranteed
          * transparent (alpha 0) and would be a no-op, so skip the
          * load/compare entirely. has_background coverage (hb) still
          * spans the full in-range [lo, hi] because the old per-pixel
          * path returned "drawn" for any in-range pixel regardless of
          * transparency - output is therefore unchanged. */
         int32_t dlo = lo;
         int32_t dhi = hi;
         if (cfg->opaque_lo > dlo)
            dlo = cfg->opaque_lo;
         if (cfg->opaque_hi < dhi)
            dhi = cfg->opaque_hi;
         for (x = dlo; x <= dhi; x++)
         {
            uint32_t pixel = srcrow[x];
            if (pixel >= 0xFF000000u)
               line_out[x] = pixel;
            else if (pixel >= 0x01000000u)
               hd_blend_alpha((uint8_t*)&line_out[x],
                     (const uint8_t*)&pixel);
         }
         if (hb)
            for (x = lo; x <= hi; x++)
               hb[x] = 1;
      }
      else
      {
         for (x = lo; x <= hi; x++)
         {
            hd_draw_background_layer(
                  (uint8_t)(group * HD_PRIO_PER_LAYER + i),
                  (uint32_t)x,
                  line_out + (size_t)x * scale, screen_width);
            if (hb)
               hb[x] = 1;
         }
      }
   }
}

/* Span-based per-line compositor. Reproduces the exact painter's order
 * of the previous per-pixel hd_get_pixels (see the 8 numbered steps
 * below) but pulls each of the four background-layer groups out into a
 * tight per-line span loop instead of a per-pixel-per-layer call. The
 * couplings that made naive extraction unsafe are preserved with two
 * per-line scratch arrays:
 *   - hd_line_has_bg[x]: set while blitting BG groups 0 and 1 (steps 2
 *     and 4); read by the SD-tile fallback (step 5), exactly as the old
 *     has_background local was accumulated and read.
 *   - hd_line_low_bg_spr[x]: the lowest opaque behind-BG sprite index
 *     recorded in the behind-sprite pass (step 3) and read in the
 *     front-sprite pass (step 7), exactly as the old lowest_bg_sprite
 *     local carried between them.
 * The drawing primitives (hd_draw_color/tile/background_layer) are
 * unchanged, so per-pixel output is bit-for-bit identical; only the
 * loop nesting changes. line_out points at the first (x==0) output
 * pixel of scanline y. */
/* Draw the sprites of a pixel that are before (or behind) the background,
 * from the last to the first, down to but not including `low`. Returns
 * the first one that is not transparent, or 999. */
static int hd_draw_sprites(uint32_t x, uint32_t y, hd_line *l, int behind,
      int low, uint32_t *out, uint32_t screen_width, uint32_t scale)
{
   int first = 999;
   int k;
   for (k = l->ref_count[x] - 1; k >= 0; k--)
   {
      hd_sprite_ref *r = &l->refs[x][k];
      const hd_pack_tile *hd_sprite;
      hd_tile_view v;
      int color = r->flags & HD_REF_COLOR;

      hd_view_sprite(r, &v);
      if (v.rec->bg_priority != behind || k >= low)
         continue;
      if (color)
         first = k;
      hd_sprite = hd_get_matching_tile(x, y, &v, NULL);
      if (v.replaced)
         r->flags |= HD_REF_REPLACED;
      if (hd_sprite)
         hd_draw_tile(&v, hd_sprite, out, screen_width, scale);
      else if (color)
         hd_draw_color(hd_palette[v.rec->colors[color]], out,
               screen_width, scale);
   }
   return first;
}

static void hd_compose_line(uint32_t y, uint32_t *line_out,
      uint32_t screen_width)
{
   uint32_t scale = hd.scale;
   hd_line *l = &hd_screen.lines[y];
   uint32_t backdrop = hd_palette[l->backdrop];
   int render_original =
         (hd.option_flags & HD_OPT_NO_ORIGINAL_TILES) == 0;
   uint32_t x;

   /* Step 1: backdrop fill. Also clears the per-line has_background
    * coverage and initialises the behind-sprite record. */
   for (x = 0; x < screen_width * scale; x++)
      line_out[x] = backdrop;
   memset(hd_line_has_bg, 0, sizeof(hd_line_has_bg));
   for (x = 0; x < HD_SCREEN_WIDTH; x++)
      hd_line_low_bg_spr[x] = 999;

   /* Step 2: BG group 0, blitted per line, recording has_background. */
   hd_blit_bg_group(0, line_out, screen_width, hd_line_has_bg);

   /* Step 3: behind-background sprites, per pixel. Records the lowest
    * opaque behind-BG sprite index into hd_line_low_bg_spr[x]. */
   for (x = 0; x < HD_SCREEN_WIDTH; x++)
      if (l->ref_count[x])
         hd_line_low_bg_spr[x] = (int16_t)hd_draw_sprites(x, y, l, 1, 999,
               line_out + (size_t)x * scale, screen_width, scale);

   /* Step 4: BG group 1, blitted per line, updating has_background. */
   hd_blit_bg_group(1, line_out, screen_width, hd_line_has_bg);

   /* Step 5: HD tile, else SD fallback gated by has_background. The tile
    * match must use the same 8-pixel cache walk as before, so iterate x
    * ascending and reset the cache exactly as hd_get_cached_matching_tile
    * expects (it keys off hd_scroll_x_line + x). */
   for (x = 0; x < HD_SCREEN_WIDTH; x++)
   {
      uint32_t *out = line_out + (size_t)x * scale;
      hd_pack_tile *hd_tile = NULL;
      hd_tile_view v;

      if (hd_view_background(l, x, &v))
      {
         hd_tile = hd_get_cached_matching_tile(x, y, &v);
         if (v.replaced)
            l->bg_replaced[x >> 3] |= (uint8_t)(1 << (x & 7));
      }

      if (hd_tile)
         hd_draw_tile(&v, hd_tile, out, screen_width, scale);
      else if (render_original)
      {
         uint8_t color = l->color[x];
         if (!hd_line_has_bg[x] || !(color & 0x40))
            hd_draw_color(hd_palette[color & 0x3F], out,
                  screen_width, scale);
      }
   }

   /* Step 6: BG group 2, blitted per line. */
   hd_blit_bg_group(2, line_out, screen_width, NULL);

   /* Step 7: front (above-background) sprites, gated by the recorded
    * lowest_bg_sprite for this pixel. */
   for (x = 0; x < HD_SCREEN_WIDTH; x++)
      if (l->ref_count[x])
         hd_draw_sprites(x, y, l, 0, hd_line_low_bg_spr[x],
               line_out + (size_t)x * scale, screen_width, scale);

   /* Step 8: BG group 3, blitted per line. */
   hd_blit_bg_group(3, line_out, screen_width, NULL);
}

static void hd_process_grayscale_emphasis(int line, uint32_t *out,
      uint32_t hd_width)
{
   uint32_t scale = hd.scale;
   uint32_t x, y;

   if (hd_screen.line_grayscale[line])
   {
      uint32_t *p = out;
      for (y = 0; y < scale; y++)
      {
         for (x = 0; x < hd_width; x++)
         {
            uint32_t rgb = p[x];
            uint8_t average = (uint8_t)((((rgb >> 16) & 0xFF) +
                  ((rgb >> 8) & 0xFF) + (rgb & 0xFF)) / 3);
            p[x] = (rgb & 0xFF000000u) | ((uint32_t)average << 16) |
                  ((uint32_t)average << 8) | average;
         }
         p += hd_width;
      }
   }

   if (hd_screen.line_emphasis[line])
   {
      uint8_t emphasis = hd_screen.line_emphasis[line];
      double red = 1.0, green = 1.0, blue = 1.0;
      uint32_t *p = out;

      if (emphasis & 0x01)
      {
         red *= 1.1; green *= 0.9; blue *= 0.9;
      }
      if (emphasis & 0x02)
      {
         green *= 1.1; red *= 0.9; blue *= 0.9;
      }
      if (emphasis & 0x04)
      {
         blue *= 1.1; red *= 0.9; green *= 0.9;
      }

      for (y = 0; y < scale; y++)
      {
         for (x = 0; x < hd_width; x++)
         {
            uint32_t rgb = p[x];
            uint32_t r = (uint32_t)(((rgb >> 16) & 0xFF) * red);
            uint32_t g = (uint32_t)(((rgb >> 8) & 0xFF) * green);
            uint32_t b = (uint32_t)((rgb & 0xFF) * blue);
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            p[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
         }
         p += hd_width;
      }
   }
}

const uint32_t *HDNes_ComposeFrame(void)
{
   uint32_t screen_width = HD_SCREEN_WIDTH * hd.scale;
   int layer;
   int y;

   if (!hdnes_active || !hd_frame_buf || !hd_screen.lines)
      return NULL;

   /* per-frame condition cache reset */
   hd_cond_cache_reset();

   /* palette */
   if (hd.has_custom_palette)
      memcpy(hd_palette, hd.custom_palette, sizeof(hd_palette));
   else
      memcpy(hd_palette, hd_user_palette, sizeof(hd_palette));

   hd_cache_enabled = (hd.option_flags & HD_OPT_DISABLE_CACHE) == 0;
   hd_cached_tile = NULL;
   hd_use_cached_tile = 0;

   /* resolve active background layers */
   for (layer = 0; layer < 4; layer++)
   {
      uint32_t active = 0;
      int p;
      for (p = 0; p < HD_PRIO_PER_LAYER; p++)
      {
         uint8_t prio = (uint8_t)(layer * HD_PRIO_PER_LAYER + p);
         int32_t index = hd_get_layer_index(prio);
         if (index >= 0)
         {
            hd_bg_cfgs[layer * HD_PRIO_PER_LAYER + active].priority = prio;
            hd_bg_cfgs[layer * HD_PRIO_PER_LAYER + active].bg_index = index;
            active++;
         }
      }
      hd_active_bg_count[layer] = (uint8_t)active;
      for (; active < HD_PRIO_PER_LAYER; active++)
         hd_bg_cfgs[layer * HD_PRIO_PER_LAYER + active].bg_index = -1;
   }

   hd_process_additional_sprites();

   for (y = 0; y < HD_SCREEN_HEIGHT; y++)
   {
      uint32_t buffer_index = (uint32_t)y * screen_width * hd.scale;
      uint32_t line_start = buffer_index;

      hd_on_line_start(y);
      hd_compose_line((uint32_t)y, hd_frame_buf + line_start,
            screen_width);
      (void)buffer_index;

      hd_process_grayscale_emphasis(y, hd_frame_buf + line_start,
            screen_width);
   }

   return hd_frame_buf;
}
