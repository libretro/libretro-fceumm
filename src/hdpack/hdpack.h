/* FCE Ultra - NES/Famicom Emulator
 *
 * Mesen HD texture pack support for the libretro port.
 *
 * Implements the Mesen "hires.txt" HD pack format (versions <= 109):
 * replacement tiles (CHR ROM and CHR RAM), conditions, custom
 * backgrounds, additional sprites, fallback tiles, custom palettes and
 * the $4100-$4106 (or $3002-$3062/$4018-$4019 alternate range) HD audio
 * device with OGG/WAV BGM + SFX playback.
 *
 * As a libretro extension, tile sheets and backgrounds referenced by
 * <img>/<background> tags may be .png, .dds or .webp files (Mesen
 * itself only supports .png).  Image and audio decoding is provided by
 * libretro-common (rpng/rdds/rwebp, rvorbis/rwav).
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef _FCEU_HDPACK_H
#define _FCEU_HDPACK_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Nonzero while an HD pack is loaded and enabled.  All PPU-side hooks
 * are guarded on this flag so the hot paths pay a single predictable
 * branch when no pack is in use. */
extern int hdnes_active;

/* ---- lifecycle (libretro.c) ------------------------------------- */

/* Parse <system_dir>/HdPacks/<rom base name>/hires.txt.  Only file
 * parsing and raw image loads happen here, so it
 * is safe to call before FCEUI_LoadGame.  Returns 1 when a pack was
 * successfully loaded. */
int HDNes_LoadPack(const char *system_dir, const char *rom_path);

/* Nonzero between a successful HDNes_LoadPack and HDNes_Unload; used
 * by the loader to apply Mesen-parity initialisation (e.g. zeroed
 * CHR RAM) while a pack is in play. */
int HDNes_PackLoaded(void);

/* Must be called after FCEUI_LoadGame succeeded: resolves CHR ROM
 * information, fallback tiles, allocates the
 * screen-info buffers, decodes the images and loads the audio files:
 * a running game neither allocates nor reads a file. */
void HDNes_PostLoadInit(void);

void HDNes_Unload(void);

/* Applies the pack's <patch> IPS to a malloc'd copy of the ROM when
 * its SHA-1 matches a <patch> entry.  Returns 1 and fills
 * patched/patched_size on success; the caller owns the buffer.
 * Returns 0 (outputs untouched NULL/0) when the pack has no patches,
 * no entry matches, or the patch is unusable. */
int HDNes_PatchRom(const uint8_t *rom, size_t rom_size,
      uint8_t **patched, size_t *patched_size);

uint32_t HDNes_GetScale(void);
int HDNes_HasAudio(void);

/* The pack asks for more than 8 sprites a line, whatever the option. */
int HDNes_NoSpriteLimit(void);

/* Frames run since load, for frameRange conditions. Serialized, or
 * run-ahead counts each frame more than once. */
uint32_t *HDNes_FrameNumber(void);

/* ---- video (libretro.c) ------------------------------------------ */

/* Compose the HD frame from the recorded PPU data, in XRGB8888. The
 * `count` screen lines from `top` on go to `lent`, a buffer of 256*scale
 * by count*scale pixels that must be fast to read as well; without one,
 * to a buffer of the HD pack module. Returns the first of them. */
const uint32_t *HDNes_ComposeFrame(uint32_t *lent, size_t lent_stride,
      int top, int count);

/* Fed from FCEUD_SetPalette so HD output follows the user's palette
 * choice unless the pack ships its own palette.dat. */
void HDNes_SetPaletteColor(unsigned index, uint8_t r, uint8_t g, uint8_t b);

/* ---- audio (libretro.c) ------------------------------------------ */

/* (Re)install the HD audio register handlers; call after game load and
 * after every reset/power cycle so mapper handler reinstallation cannot
 * shadow them. */
void HDNes_InstallAudioHandlers(void);

/* Mix BGM/SFX into the core's post-stereo-filter sample buffer (int16
 * stereo pairs packed into int32 slots, `frames` pairs). */
void HDNes_MixAudio(int32_t *stereo_packed, size_t frames, unsigned out_rate);

/* Around the savestate calls: PreSave writes what the voices are doing
 * into the serialized blocks, PreLoad marks them unread and PostLoad puts
 * the voices where the loaded state had them. A state made before the
 * voice block existed resumes the BGM alone. */
void HDNes_AudioPreSave(void);
void HDNes_AudioPreLoad(void);
void HDNes_AudioPostLoad(int loaded);

/* Serialized HD audio register block, registered with AddExState from
 * libretro.c after game load. */
typedef struct hdnes_audio_state
{
   uint8_t album;
   uint8_t playback_options;
   uint8_t bgm_volume;
   uint8_t sfx_volume;
   int32_t last_bgm_track;
   int32_t bgm_offset;
} hdnes_audio_state;

extern hdnes_audio_state hdnes_audio_ss;

/* Every voice, packed little-endian: 4 bytes of flags, then BGM and the
 * 16 SFX voices. */
#define HDNES_VOICE_BYTES  36
#define HDNES_VOICES_BYTES (4 + 17 * HDNES_VOICE_BYTES)
extern uint8_t hdnes_audio_voices[HDNES_VOICES_BYTES];

/* ---- PPU hooks (ppu.c / pputile.h) -------------------------------- */

/* The background of a visible scanline is about to be fetched, which
 * starts before the scanline does. */
void HDNes_LineFetchStart(int line);

/* Start of a visible scanline: snapshots loopy-t / fine-x scroll. */
void HDNes_LineStart(int line);

/* Called from pputile.h for every background tile fetch.  `slot` is the
 * X1 fetch counter (0..33), `tile_base` points at the 16-byte CHR tile,
 * `attr_pal` is the 2-bit attribute palette, `fine_y` the row within
 * the tile. */
void HDNes_RecordBgFetch(int slot, uint8_t *tile_base, uint8_t attr_pal,
      uint8_t fine_y);

/* The PPU is still warming up and put out a blank frame. */
void HDNes_BlankFrame(void);

/* Called from pputile.h when an 8-pixel group is emitted; records the
 * fine-x scroll active for that group so pixels can be mapped back to
 * fetch slots. */
void HDNes_RecordBgGroup(int group, uint8_t xoffset);

/* The sprites recorded next are those of `line`. */
void HDNes_SpriteFetchStart(int line);

/* Called from FetchSpriteData for every sprite fetched for the next
 * scanline. */
void HDNes_RecordSprite(int slot, uint8_t sx, uint8_t atr,
      uint8_t *tile_base, uint8_t row, uint8_t ca0, uint8_t ca1);

/* Called from DoLine after background rendering, before CopySprites:
 * fills the per-pixel HD screen info for the line from the recorded
 * fetch data and the pre-sprite XBuf contents. */
void HDNes_RecordLine(int line, const uint8_t *xbuf_line, int rendis);

/* End of emulated frame: captures watched memory and advances the HD
 * frame counter. */
void HDNes_FrameEnd(void);

#ifdef __cplusplus
}
#endif

#endif /* _FCEU_HDPACK_H */
