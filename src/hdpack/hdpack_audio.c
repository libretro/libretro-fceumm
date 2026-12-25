/* HD pack audio: Mesen's HdAudioDevice register interface plus an
 * OGG/WAV mixer built on libretro-common's rvorbis and rwav decoders.
 *
 * Register map (normal range $4100-$4106, or with the
 * "alternateRegisterRange" option writes at $3002+N*$10 and reads at
 * $4018/$4019):
 *   +0 Playback options (bit0: loop BGM)
 *   +1 Playback control (bit0: toggle pause, bit1: stop BGM, bit2: stop SFX)
 *   +2 BGM volume (0-255)
 *   +3 SFX volume (0-255)
 *   +4 Album number
 *   +5 Play BGM track
 *   +6 Play SFX
 * Reads: +0 status (bit0 bgm playing, bit1 sfx playing, bit2 last track
 * flag), +1 revision, +2..+4 'N','E','A' signature.
 *
 * Mixing happens at the libretro output rate: each stream is decoded at
 * its native rate and resampled with the same 4-point Hermite curve
 * Mesen's HermiteResampler uses. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rvorbis.h>
#include <formats/rwav.h>
#include <streams/file_stream.h>

#include "../fceu-types.h"
#include "../fceu.h"
#include "../driver.h"

#include "hdpack.h"
#include "hdpack_data.h"

#define HD_MAX_SFX 16

/* The one layout rwav reads. */
#define HD_WAV_HEADER 44

/* One audio file, loaded before play and shared by every track that
 * names it. WAV files, and any file played as SFX, are held as PCM that
 * the voices read in place; a file played only as BGM keeps its
 * compressed bytes and one decoder, since one BGM plays at a time. */
typedef struct hd_source
{
   const char *path;             /* owned by the track list */
   void *owned;                  /* PCM, or the bytes the decoder reads */
   const int16_t *pcm;           /* NULL when streamed from vorb */
   rvorbis *vorb;
   uint32_t frames;              /* 0 if a stream does not say */
   uint32_t cursor;              /* frame vorb decodes next */
   unsigned rate;
   unsigned channels;            /* 1 or 2 */
} hd_source;

/* Everything a voice does next follows from these fields, which is what
 * a state holds. */
typedef struct hd_voice
{
   const hd_track *track;        /* NULL when stopped */
   hd_source *src;
   double frac;                  /* resampler phase, 4-point Hermite */
   uint32_t pos;                 /* next source frame */
   int16_t hist_l[4];
   int16_t hist_r[4];
   int primed;
   int done;
} hd_voice;

static hd_source *hd_sources;
static uint32_t hd_source_count;
static hd_voice hd_bgm;
static hd_voice hd_sfx[HD_MAX_SFX];
static int hd_audio_installed = 0;

/* register state (serialized) */
hdnes_audio_state hdnes_audio_ss;
uint8_t hdnes_audio_voices[HDNES_VOICES_BYTES];
static uint8_t hd_track_error = 0;
static int hd_bgm_paused = 0;

static void hd_put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16);
   p[3] = (uint8_t)(v >> 24);
}

static uint32_t hd_get32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- loading ---------------------------------------------------------------- */

/* Through libretro-common's filestream so the frontend's VFS is used
 * when available. */
static int hd_load_whole_file(const char *path, uint8_t **data,
      size_t *size)
{
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   int64_t len;
   uint8_t *buf;
   if (!f)
      return 0;
   len = filestream_get_size(f);
   if (len <= 0)
   {
      filestream_close(f);
      return 0;
   }
   buf = (uint8_t*)malloc((size_t)len);
   if (!buf || filestream_read(f, buf, len) != len)
   {
      if (buf)
         free(buf);
      filestream_close(f);
      return 0;
   }
   filestream_close(f);
   *data = buf;
   *size = (size_t)len;
   return 1;
}

static int hd_str_iends(const char *s, const char *suffix)
{
   size_t sl = strlen(s);
   size_t xl = strlen(suffix);
   size_t i;
   if (xl > sl)
      return 0;
   s += sl - xl;
   for (i = 0; i < xl; i++)
   {
      char a = s[i], b = suffix[i];
      if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
      if (a != b)
         return 0;
   }
   return 1;
}

/* Takes the file over: its samples are played where they are. */
static int hd_source_load_wav(hd_source *src, uint8_t *data,
      size_t size)
{
   /* Only the header is parsed, with one frame of samples. */
   uint8_t head[HD_WAV_HEADER + 4];
   rwav_t wav;
   uint32_t bytes;

   memset(&wav, 0, sizeof(wav));
   if (size >= sizeof(head))
      memcpy(head, data, sizeof(head));
   else
      memset(head, 0, sizeof(head));
   bytes = hd_get32(head + HD_WAV_HEADER - 4);
   hd_put32(head + HD_WAV_HEADER - 4, 4);
   if ((!head[22] && !head[23]) || bytes > size - HD_WAV_HEADER ||
         rwav_load(&wav, head, sizeof(head)) != RWAV_ITERATE_DONE)
   {
      hd_log("Invalid WAV file: %s", src->path);
      return 0;
   }
   rwav_free(&wav);
   if (wav.bitspersample == 16)
      bytes /= 2 * wav.numchannels;
   if (wav.bitspersample != 16 || wav.numchannels > 2 || !wav.samplerate ||
         !bytes)
   {
      hd_log("Unsupported WAV format (need 16-bit mono/stereo): %s",
            src->path);
      return 0;
   }
#ifdef MSB_FIRST
   {
      uint8_t *raw = data + HD_WAV_HEADER;
      size_t n     = (size_t)bytes * 2 * wav.numchannels;
      size_t k;
      for (k = 0; k < n; k += 2)
      {
         uint8_t tmp = raw[k];
         raw[k]      = raw[k + 1];
         raw[k + 1]  = tmp;
      }
   }
#endif
   src->owned    = data;
   src->pcm      = (const int16_t*)(data + HD_WAV_HEADER);
   src->frames   = bytes;
   src->rate     = wav.samplerate;
   src->channels = wav.numchannels;
   return 1;
}

/* Decode a whole stream. The length in the file is not trusted with an
 * allocation: the buffer grows with what was really decoded. */
static int hd_source_decode(hd_source *src)
{
   int16_t *pcm   = NULL;
   size_t frame   = src->channels * sizeof(int16_t);
   uint32_t cap   = 0;
   uint32_t count = 0;

   for (;;)
   {
      int got;
      if (count == cap)
      {
         uint32_t want = cap ? cap * 2 : 16384;
         int16_t *np   = NULL;
         if (want < 0x10000000u)
            np = (int16_t*)realloc(pcm, want * frame);
         if (!np)
         {
            free(pcm);
            hd_log("Out of memory decoding audio file: %s", src->path);
            return 0;
         }
         pcm = np;
         cap = want;
      }
      got = rvorbis_get_samples_s16_interleaved(src->vorb,
            (int)src->channels, pcm + (size_t)count * src->channels,
            (int)((cap - count > 4096 ? 4096 : cap - count)
               * src->channels));
      if (got <= 0)
         break;
      count += (uint32_t)got;
   }
   if (!count)
   {
      free(pcm);
      hd_log("Empty OGG file: %s", src->path);
      return 0;
   }
   if (count < cap)
   {
      int16_t *np = (int16_t*)realloc(pcm, count * frame);
      if (np)
         pcm = np;
   }
   rvorbis_close(src->vorb);
   free(src->owned);
   src->vorb   = NULL;
   src->owned  = pcm;
   src->pcm    = pcm;
   src->frames = count;
   return 1;
}

static void hd_source_free(hd_source *src)
{
   if (src->vorb)
      rvorbis_close(src->vorb);
   if (src->owned)
      free(src->owned);
   memset(src, 0, sizeof(*src));
}

static int hd_source_load(hd_source *src, const char *path, int as_pcm)
{
   uint8_t *data = NULL;
   size_t size   = 0;
   int error     = 0;
   rvorbis_info info;

   memset(src, 0, sizeof(*src));
   src->path = path;

   if (!path || !hd_load_whole_file(path, &data, &size))
   {
      hd_log("Could not open audio file: %s", path ? path : "?");
      return 0;
   }

   if (hd_str_iends(path, ".wav") ||
         (size >= 12 && memcmp(data, "RIFF", 4) == 0 &&
          memcmp(data + 8, "WAVE", 4) == 0))
   {
      if (hd_source_load_wav(src, data, size))
         return 1;
      free(data);
      return 0;
   }

   src->vorb = rvorbis_open_memory(data, (int)size, &error, NULL);
   if (!src->vorb)
   {
      hd_log("Invalid OGG file: %s (error %d)", path, error);
      free(data);
      return 0;
   }
   info          = rvorbis_get_info(src->vorb);
   src->owned    = data;
   src->rate     = info.sample_rate;
   src->channels = (unsigned)(info.channels < 2 ? 1 : 2);
   if (as_pcm)
   {
      if (hd_source_decode(src))
         return 1;
      hd_source_free(src);
      return 0;
   }
   src->frames   = rvorbis_stream_length_in_samples(src->vorb);
   return 1;
}

/* Point each track at its file, loading a file the first time it is
 * named. SFX go first, so a file used both ways is PCM. */
static void hd_audio_load_tracks(hd_track *list, uint32_t count,
      int as_pcm)
{
   uint32_t i, j;
   for (i = 0; i < count; i++)
   {
      hd_track *t = &list[i];
      t->source   = -1;
      for (j = 0; j < i; j++)
         if (list[j].path && t->path && !strcmp(list[j].path, t->path))
            break;
      if (j < i)
      {
         t->source = list[j].source;
         continue;
      }
      for (j = 0; j < hd_source_count; j++)
         if (t->path && !strcmp(hd_sources[j].path, t->path))
            break;
      if (j == hd_source_count)
      {
         if (!hd_source_load(&hd_sources[j], t->path, as_pcm))
            continue;
         hd_source_count++;
      }
      t->source = (int32_t)j;
   }
}

/* ---- voices ----------------------------------------------------------------- */

static void hd_voice_start(hd_voice *v, const hd_track *track)
{
   memset(v, 0, sizeof(*v));
   if (track && track->source >= 0)
   {
      v->track = track;
      v->src   = &hd_sources[track->source];
   }
}

static INLINE int hd_voice_playing(const hd_voice *v)
{
   return v->src && !v->done;
}

/* Read one source frame (L/R). The decoder is moved only when the voice
 * is not where it left off: after a loop, a new track or a state load.
 * Returns 0 at end. */
static int hd_voice_pull(hd_voice *v, int loop, int16_t *l, int16_t *r)
{
   hd_source *src = v->src;
   int looped     = 0;

   for (;;)
   {
      if (src->pcm)
      {
         if (v->pos < src->frames)
         {
            const int16_t *p = src->pcm + (size_t)v->pos * src->channels;
            *l = p[0];
            *r = p[src->channels - 1];
            v->pos++;
            return 1;
         }
      }
      else if (!src->frames || v->pos < src->frames)
      {
         int16_t buf[2];
         if (src->cursor != v->pos)
         {
            if (!v->pos)
               rvorbis_seek_start(src->vorb);
            else
               rvorbis_seek(src->vorb, v->pos);
            src->cursor = v->pos;
         }
         if (rvorbis_get_samples_s16_interleaved(src->vorb,
               (int)src->channels, buf, (int)src->channels) > 0)
         {
            *l = buf[0];
            *r = buf[src->channels - 1];
            src->cursor = ++v->pos;
            return 1;
         }
         /* Ended short of its stated length: seek before reading on. */
         src->cursor = 0xFFFFFFFFu;
      }

      /* end of stream; a loop with nothing in it ends too */
      if (!loop || looped)
      {
         v->done = 1;
         return 0;
      }
      looped = 1;
      v->pos = v->track->loop_position;
      if (src->frames && v->pos >= src->frames)
         v->pos = src->pcm ? 0 : src->frames - 1;
   }
}

/* 4-point Hermite interpolation (same curve as Mesen's
 * HermiteResampler::HermiteInterpolate). */
static INLINE double hd_hermite(const int16_t *h, double mu)
{
   double m0 = ((double)h[2] - h[0]) * 0.5;
   double m1 = ((double)h[3] - h[1]) * 0.5;
   double mu2 = mu * mu;
   double mu3 = mu2 * mu;
   double a0 = 2 * mu3 - 3 * mu2 + 1;
   double a1 = mu3 - 2 * mu2 + mu;
   double a2 = mu3 - mu2;
   double a3 = -2 * mu3 + 3 * mu2;
   return a0 * h[1] + a1 * m0 + a2 * m1 + a3 * h[2];
}

static INLINE void hd_hist_push(hd_voice *v, int16_t l, int16_t r)
{
   v->hist_l[0] = v->hist_l[1]; v->hist_l[1] = v->hist_l[2];
   v->hist_l[2] = v->hist_l[3]; v->hist_l[3] = l;
   v->hist_r[0] = v->hist_r[1]; v->hist_r[1] = v->hist_r[2];
   v->hist_r[2] = v->hist_r[3]; v->hist_r[3] = r;
}

/* Produce one output frame at out_rate; returns 0 when the stream is
 * finished. */
static int hd_voice_next(hd_voice *v, int loop, unsigned out_rate,
      int32_t *out_l, int32_t *out_r)
{
   int16_t l, r;
   double y, ratio;

   if (!hd_voice_playing(v))
      return 0;

   ratio = (double)v->src->rate / (double)out_rate;

   if (!v->primed)
   {
      int i;
      for (i = 0; i < 4; i++)
      {
         if (!hd_voice_pull(v, loop, &l, &r))
            return 0;
         hd_hist_push(v, l, r);
      }
      v->primed = 1;
      v->frac = 0.0;
   }

   y = hd_hermite(v->hist_l, v->frac);
   *out_l = (int32_t)y;
   y = hd_hermite(v->hist_r, v->frac);
   *out_r = (int32_t)y;

   v->frac += ratio;
   while (v->frac >= 1.0)
   {
      if (!hd_voice_pull(v, loop, &l, &r))
      {
         /* flush the tail of the history window */
         hd_hist_push(v, 0, 0);
         if (v->hist_l[1] == 0 && v->hist_l[2] == 0 &&
               v->hist_r[1] == 0 && v->hist_r[2] == 0)
         {
            v->done = 1;
            break;
         }
      }
      else
         hd_hist_push(v, l, r);
      v->frac -= 1.0;
   }

   return 1;
}

/* ---- device logic ----------------------------------------------------------- */

static int hd_find_track(const hd_track *list, uint32_t count, int32_t id)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      if (list[i].id == id)
         return (int)i;
   }
   return -1;
}

/* A track that is not in the pack, or whose file did not load, plays
 * nothing. */
static int hd_play_bgm_track(int32_t track_id)
{
   int idx = hd_find_track(hd.bgm, hd.bgm_count, track_id);
   if (idx < 0)
      return 0;
   hd_voice_start(&hd_bgm, &hd.bgm[idx]);
   if (!hd_bgm.src)
      return 0;
   hdnes_audio_ss.last_bgm_track = track_id;
   return 1;
}

static int hd_play_sfx(uint8_t sfx_number)
{
   int32_t id = (int32_t)hdnes_audio_ss.album * 256 + sfx_number;
   int idx = hd_find_track(hd.sfx, hd.sfx_count, id);
   int i;
   if (idx < 0)
      return 0;
   for (i = 0; i < HD_MAX_SFX; i++)
   {
      if (!hd_voice_playing(&hd_sfx[i]))
      {
         /* Mesen's PlaySfx returns !Play(...) (an error flag). */
         hd_voice_start(&hd_sfx[i], &hd.sfx[idx]);
         return !hd_sfx[i].src;
      }
   }
   return 0; /* all voices busy; drop silently */
}

static void hd_process_control_flags(uint8_t flags)
{
   if (flags & 0x01)
      hd_bgm_paused = !hd_bgm_paused;
   if (flags & 0x02)
      memset(&hd_bgm, 0, sizeof(hd_bgm));
   if (flags & 0x04)
      memset(hd_sfx, 0, sizeof(hd_sfx));
}

static void hd_audio_reg_write(int reg, uint8_t value)
{
   switch (reg)
   {
      case 0:
         hdnes_audio_ss.playback_options = value;
         break;
      case 1:
         hd_process_control_flags(value);
         break;
      case 2:
         hdnes_audio_ss.bgm_volume = value;
         break;
      case 3:
         hdnes_audio_ss.sfx_volume = value;
         break;
      case 4:
         hdnes_audio_ss.album = value;
         break;
      case 5:
         /* Mesen quirk kept as-is: the BGM path assigns the *success*
          * flag to _trackError, while the SFX path assigns an actual
          * error flag.  Homebrew written against Mesen expects this. */
         hd_track_error = (uint8_t)hd_play_bgm_track(
               (int32_t)hdnes_audio_ss.album * 256 + value);
         break;
      case 6:
         hd_track_error = (uint8_t)hd_play_sfx(value);
         break;
   }
}

static uint8_t hd_audio_reg_read(uint32_t addr)
{
   int sfx_playing = 0;
   int i;
   switch (addr & 0x7)
   {
      case 0:
         for (i = 0; i < HD_MAX_SFX; i++)
         {
            if (hd_voice_playing(&hd_sfx[i]))
            {
               sfx_playing = 1;
               break;
            }
         }
         return (uint8_t)(
               (hd_voice_playing(&hd_bgm) ? 1 : 0) |
               (sfx_playing ? 2 : 0) |
               (hd_track_error ? 4 : 0));
      case 1: return 1;   /* revision */
      case 2: return 'N';
      case 3: return 'E';
      case 4: return 'A';
   }
   return 0;
}

/* ---- fceumm bus handlers ------------------------------------------------------ */

static DECLFW(hd_bus_write)
{
   int reg = (A > 0x4100) ? (int)(A & 0xF) : (int)((A & 0xF0) >> 4);
   hd_audio_reg_write(reg, V);
}

static DECLFR(hd_bus_read)
{
   return hd_audio_reg_read(A);
}

void HDNes_InstallAudioHandlers(void)
{
   int i;
   if (!hdnes_active || !HDNes_HasAudio())
      return;

   if (hd.option_flags & HD_OPT_ALT_REGISTER_RANGE)
   {
      for (i = 0; i < 7; i++)
         SetWriteHandler(0x3002 + i * 0x10, 0x3002 + i * 0x10,
               hd_bus_write);
      SetReadHandler(0x4018, 0x4019, hd_bus_read);
   }
   else
   {
      SetWriteHandler(0x4100, 0x4106, hd_bus_write);
      SetReadHandler(0x4100, 0x4106, hd_bus_read);
   }
   hd_audio_installed = 1;
}

/* ---- mixing / state ------------------------------------------------------------ */

void HDNes_MixAudio(int32_t *stereo_packed, size_t frames,
      unsigned out_rate)
{
   int16_t *samples = (int16_t*)stereo_packed;
   size_t f;
   int i;
   int loop = (hdnes_audio_ss.playback_options & 0x01) != 0;

   if (!hdnes_active || !hd_audio_installed || !out_rate)
      return;

   for (f = 0; f < frames; f++)
   {
      int32_t acc_l = samples[f * 2];
      int32_t acc_r = samples[f * 2 + 1];
      int32_t l, r;

      if (!hd_bgm_paused &&
            hd_voice_next(&hd_bgm, loop, out_rate, &l, &r))
      {
         acc_l += (l * (int32_t)hdnes_audio_ss.bgm_volume) >> 8;
         acc_r += (r * (int32_t)hdnes_audio_ss.bgm_volume) >> 8;
      }
      for (i = 0; i < HD_MAX_SFX; i++)
      {
         if (hd_voice_next(&hd_sfx[i], 0, out_rate, &l, &r))
         {
            acc_l += (l * (int32_t)hdnes_audio_ss.sfx_volume) >> 8;
            acc_r += (r * (int32_t)hdnes_audio_ss.sfx_volume) >> 8;
         }
      }

      if (acc_l > 32767) acc_l = 32767;
      if (acc_l < -32768) acc_l = -32768;
      if (acc_r > 32767) acc_r = 32767;
      if (acc_r < -32768) acc_r = -32768;
      samples[f * 2] = (int16_t)acc_l;
      samples[f * 2 + 1] = (int16_t)acc_r;
   }
}

/* Voice layout: flags (1 = in use, 2 = primed, 4 = done), track id,
 * position, phase, then the history as left/right pairs. */
static void hd_voice_put(uint8_t *p, const hd_voice *v)
{
   uint64_t frac;
   int i;
   if (!v->src)
      return;
   memcpy(&frac, &v->frac, sizeof(frac));
   hd_put32(p, 1 | (v->primed ? 2 : 0) | (v->done ? 4 : 0));
   hd_put32(p + 4, (uint32_t)v->track->id);
   hd_put32(p + 8, v->pos);
   hd_put32(p + 12, (uint32_t)frac);
   hd_put32(p + 16, (uint32_t)(frac >> 32));
   for (i = 0; i < 4; i++)
      hd_put32(p + 20 + i * 4, (uint32_t)(uint16_t)v->hist_l[i] |
            ((uint32_t)(uint16_t)v->hist_r[i] << 16));
}

static void hd_voice_get(const uint8_t *p, hd_voice *v,
      const hd_track *list, uint32_t count)
{
   uint32_t flags = hd_get32(p);
   uint64_t frac;
   int idx = -1;
   int i;

   if (flags & 1)
      idx = hd_find_track(list, count, (int32_t)hd_get32(p + 4));
   hd_voice_start(v, idx < 0 ? NULL : &list[idx]);
   if (!v->src)
      return;
   v->primed = (flags & 2) != 0;
   v->done   = (flags & 4) != 0;
   v->pos    = hd_get32(p + 8);
   frac      = (uint64_t)hd_get32(p + 12) |
         ((uint64_t)hd_get32(p + 16) << 32);
   memcpy(&v->frac, &frac, sizeof(frac));
   if (!(v->frac >= 0.0 && v->frac < 1.0))
      v->frac = 0.0;
   for (i = 0; i < 4; i++)
   {
      uint32_t h   = hd_get32(p + 20 + i * 4);
      v->hist_l[i] = (int16_t)(h & 0xFFFF);
      v->hist_r[i] = (int16_t)(h >> 16);
   }
}

void HDNes_AudioPreSave(void)
{
   uint8_t *p = hdnes_audio_voices + 4;
   int i;

   if (!hdnes_active || !hd_audio_installed)
      return;
   hdnes_audio_ss.bgm_offset = hd_voice_playing(&hd_bgm)
         ? (int32_t)hd_bgm.pos : -1;
   memset(hdnes_audio_voices, 0, sizeof(hdnes_audio_voices));
   hdnes_audio_voices[0] = 1;    /* present */
   hdnes_audio_voices[1] = (uint8_t)(hd_bgm_paused != 0);
   hdnes_audio_voices[2] = hd_track_error;
   hd_voice_put(p, &hd_bgm);
   for (i = 0; i < HD_MAX_SFX; i++)
      hd_voice_put(p + (i + 1) * HDNES_VOICE_BYTES, &hd_sfx[i]);
}

void HDNes_AudioPreLoad(void)
{
   hdnes_audio_voices[0] = 0;
}

void HDNes_AudioPostLoad(int loaded)
{
   const uint8_t *p = hdnes_audio_voices + 4;
   int i;

   if (!loaded || !hdnes_active || !hd_audio_installed)
      return;

   if (hdnes_audio_voices[0])
   {
      hd_bgm_paused  = hdnes_audio_voices[1] != 0;
      hd_track_error = hdnes_audio_voices[2];
      hd_voice_get(p, &hd_bgm, hd.bgm, hd.bgm_count);
      for (i = 0; i < HD_MAX_SFX; i++)
         hd_voice_get(p + (i + 1) * HDNES_VOICE_BYTES, &hd_sfx[i],
               hd.sfx, hd.sfx_count);
      return;
   }

   /* An older state says only where the BGM was. */
   i = -1;
   if (hdnes_audio_ss.bgm_offset > 0)
      i = hd_find_track(hd.bgm, hd.bgm_count,
            hdnes_audio_ss.last_bgm_track);
   hd_voice_start(&hd_bgm, i < 0 ? NULL : &hd.bgm[i]);
   if (hd_bgm.src && (!hd_bgm.src->frames ||
         (uint32_t)hdnes_audio_ss.bgm_offset < hd_bgm.src->frames))
      hd_bgm.pos = (uint32_t)hdnes_audio_ss.bgm_offset;
}

static void hd_audio_reset(void)
{
   memset(&hd_bgm, 0, sizeof(hd_bgm));
   memset(hd_sfx, 0, sizeof(hd_sfx));
   hd_track_error = 0;
   hd_bgm_paused = 0;
   hd_audio_installed = 0;
}

/* Every file is read here, once, while the game loads. */
void hd_audio_init(void)
{
   uint32_t count = hd.bgm_count + hd.sfx_count;

   hd_audio_free();
   memset(&hdnes_audio_ss, 0, sizeof(hdnes_audio_ss));
   hdnes_audio_ss.bgm_volume = 128;
   hdnes_audio_ss.sfx_volume = 128;
   hdnes_audio_ss.last_bgm_track = -1;
   hdnes_audio_ss.bgm_offset = -1;
   if (!count)
      return;
   hd_sources = (hd_source*)calloc(count, sizeof(hd_source));
   if (!hd_sources)
   {
      uint32_t i;
      for (i = 0; i < hd.bgm_count; i++)
         hd.bgm[i].source = -1;
      for (i = 0; i < hd.sfx_count; i++)
         hd.sfx[i].source = -1;
      return;
   }
   hd_audio_load_tracks(hd.sfx, hd.sfx_count, 1);
   hd_audio_load_tracks(hd.bgm, hd.bgm_count, 0);
}

void hd_audio_free(void)
{
   uint32_t i;
   hd_audio_reset();
   for (i = 0; i < hd_source_count; i++)
      hd_source_free(&hd_sources[i]);
   if (hd_sources)
      free(hd_sources);
   hd_sources = NULL;
   hd_source_count = 0;
}
