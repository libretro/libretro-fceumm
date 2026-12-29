/* The FM synthesis of Konami's VRC7

How the chip works is as in emu2413 1.7.1, of which tables are taken too:

Copyright (c) 2001-2019 Mitsutaka Okazaki

Permission is hereby granted, free of charge, to any person obtaining a copy of this
software and associated documentation files (the "Software"), to deal in the Software
without restriction, including without limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE. */

#include <string.h>

#include "vrc7_fm.h"
#include "vrc7_fm_tables.h"

/* Read from the chip by Nuke.YKT. Those for number 0 are registers 0 to 7. */
static const uint8_t fm_patches [15] [8] =
{
	{ 0x03, 0x21, 0x05, 0x06, 0xE8, 0x81, 0x42, 0x27 },
	{ 0x13, 0x41, 0x14, 0x0D, 0xD8, 0xF6, 0x23, 0x12 },
	{ 0x11, 0x11, 0x08, 0x08, 0xFA, 0xB2, 0x20, 0x12 },
	{ 0x31, 0x61, 0x0C, 0x07, 0xA8, 0x64, 0x61, 0x27 },
	{ 0x32, 0x21, 0x1E, 0x06, 0xE1, 0x76, 0x01, 0x28 },
	{ 0x02, 0x01, 0x06, 0x00, 0xA3, 0xE2, 0xF4, 0xF4 },
	{ 0x21, 0x61, 0x1D, 0x07, 0x82, 0x81, 0x11, 0x07 },
	{ 0x23, 0x21, 0x22, 0x17, 0xA2, 0x72, 0x01, 0x17 },
	{ 0x35, 0x11, 0x25, 0x00, 0x40, 0x73, 0x72, 0x01 },
	{ 0xB5, 0x01, 0x0F, 0x0F, 0xA8, 0xA5, 0x51, 0x02 },
	{ 0x17, 0xC1, 0x24, 0x07, 0xF8, 0xF8, 0x22, 0x12 },
	{ 0x71, 0x23, 0x11, 0x06, 0x65, 0x74, 0x18, 0x16 },
	{ 0x01, 0x02, 0xD3, 0x05, 0xC9, 0x95, 0x03, 0x02 },
	{ 0x61, 0x63, 0x0C, 0x00, 0x94, 0xC0, 0x33, 0xF6 },
	{ 0x21, 0x72, 0x0D, 0x00, 0xC1, 0xD5, 0x56, 0x06 }
};

/* Twice what the frequency is multiplied by */
static const uint8_t fm_multiples [16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };

/* By the upper four bits of the frequency, in steps of 0.375 dB */
static const uint8_t fm_scale_levels [16] =
{
	0, 48, 64, 74, 80, 86, 90, 94, 96, 100, 102, 104, 106, 108, 110, 112
};

static const uint8_t fm_steps [4] [8] =
{
	{ 0, 1, 0, 1, 0, 1, 0, 1 },
	{ 0, 1, 0, 1, 1, 1, 0, 1 },
	{ 0, 1, 1, 1, 0, 1, 1, 1 },
	{ 0, 1, 1, 1, 1, 1, 1, 1 }
};

enum { fm_release, fm_damp, fm_attack, fm_decay, fm_hold };

enum { level_none = 127, level_silent = 124 }; /* from the latter on nothing is heard */
enum { damp_rate = 12 };                       /* that a note ends with when one begins */
enum { tremolo_length = 210 * 64 };
enum { phase_mask = 0x7FFFF };
enum { no_event = 0x7FFFFFFF };

enum { test_level = 1, test_lfo_stop = 2, test_phase = 4, test_lfo_fast = 8 };

/* What the envelope does from now on */
static void fm_new_rate( fm_slot_t* s, int carrier )
{
	uint8_t const* const p = s->patch + carrier;
	int const hold = p [0] & 0x20;
	int rate = 0;
	
	if ( carrier || s->key )
	{
		switch ( s->state )
		{
		case fm_attack: rate = p [4] >> 4;              break;
		case fm_decay:  rate = p [4] & 0x0F;            break;
		case fm_hold:   rate = hold ? 0 : p [6] & 0x0F; break;
		case fm_damp:   rate = damp_rate;               break;
		default:        rate = s->sustain ? 5 : hold ? p [6] & 0x0F : 7;
		}
	}
	
	s->rate      = 0;
	s->rate_part = 0;
	s->shift     = 0;
	if ( rate )
	{
		rate += s->scale >> 2;
		if ( rate > 15 )
			rate = 15;
		s->rate      = (uint8_t) rate;
		s->rate_part = s->scale & 3;
		s->shift     = (uint8_t) (rate < (s->state == fm_attack ? 12 : 13) ? 13 - rate : 0);
	}
}

/* What follows from registers */
static void fm_new_regs( vrc7_fm_t* fm, int ch )
{
	int const low  = fm->regs [0x10 + ch];
	int const high = fm->regs [0x20 + ch];
	int const inst = fm->regs [0x30 + ch];
	uint8_t const* const p = (inst >> 4) ? fm_patches [(inst >> 4) - 1] : fm->regs;
	int carrier;
	
	for ( carrier = 0; carrier < 2; carrier++ )
	{
		fm_slot_t* const s = &fm->slots [ch * 2 + carrier];
		int const how = p [carrier];
		int const scaling = p [2 + carrier] >> 6;
		int level;
		
		s->patch    = p;
		s->fnum     = (high & 1) << 8 | low;
		s->block    = high >> 1 & 7;
		s->tremolo  = (uint8_t) (how >> 7);
		s->vibrato  = (uint8_t) (how >> 6 & 1);
		s->scale    = (uint8_t) ((how & 0x10) ? high & 0x0F : s->block >> 1);
		s->multiple = fm_multiples [how & 0x0F];
		s->wave     = fm_waves + ((p [3] >> (3 + carrier) & 1) << 10);
		s->feedback = (uint8_t) (carrier ? 0 : p [3] & 7);
		s->sustain  = (uint8_t) (carrier ? high >> 5 & 1 : 0);
		
		level = 0;
		if ( scaling )
		{
			level = fm_scale_levels [s->fnum >> 5] - 16 * (7 - s->block);
			level = level > 0 ? level >> (3 - scaling) : 0;
		}
		s->base = level + (carrier ? (inst & 0x0F) * 8 : (p [2] & 0x3F) * 2);
		fm_new_rate( s, carrier );
	}
}

static void fm_clear( vrc7_fm_t* fm )
{
	int i;
	fm->clock   = 0;
	fm->tremolo = 0;
	memset( fm->regs, 0, sizeof fm->regs );
	for ( i = 0; i < fm_slot_count; i++ )
	{
		fm_slot_t* const s = &fm->slots [i];
		s->state   = fm_release;
		s->level   = level_none;
		s->key     = 0;
		s->phase   = 0;
		s->out [0] = 0;
		s->out [1] = 0;
	}
	for ( i = 0; i < fm_channel_count; i++ )
		fm_new_regs( fm, i );
}

void vrc7_fm_init( vrc7_fm_t* fm )
{
	fm->vibrato = 0;
	fm_clear( fm );
}

void vrc7_fm_reset( vrc7_fm_t* fm )
{
	fm_clear( fm );
}

void vrc7_fm_write( vrc7_fm_t* fm, int reg, int data )
{
	int ch;
	
	reg &= fm_reg_count - 1;
	if ( reg >= 0x10 && (reg & 0x0F) >= 9 )
		reg -= 9; /* these are there twice */
	ch = reg & 0x0F;
	
	if ( reg < 8 )
	{
		fm->regs [reg] = (uint8_t) data;
		for ( ch = 0; ch < fm_channel_count; ch++ )
			if ( !(fm->regs [0x30 + ch] >> 4) )
				fm_new_regs( fm, ch );
	}
	else if ( reg == 0x0F )
	{
		fm->regs [reg] = (uint8_t) data;
	}
	else if ( reg >= 0x10 && ch < fm_channel_count )
	{
		fm->regs [reg] = (uint8_t) data;
		if ( (reg >> 4) == 2 )
		{
			fm_slot_t* const s = &fm->slots [ch * 2];
			int const key = data >> 4 & 1;
			if ( key != s [1].key )
			{
				s [0].key = s [1].key = (uint8_t) key;
				if ( key )
					s [0].state = s [1].state = fm_damp;
				else
					s [1].state = fm_release;
			}
		}
		fm_new_regs( fm, ch );
	}
}

/* Has an envelope do what it does at a sample, and gives after how many it will do
something again. begun is set if a note begins. */
static int fm_envelope( fm_slot_t* s, int carrier, uint32_t clock, int* begun )
{
	uint32_t const mask = ((uint32_t) 1 << s->shift) - 1;
	uint8_t const* const steps = fm_steps [s->rate_part];
	int const due = s->rate && !(clock & mask);
	
	if ( s->state == fm_attack )
	{
		if ( s->level && s->rate && !(clock & mask & ~(uint32_t) 3) )
		{
			int n = 0;
			if ( s->rate >= 12 )
				n = s->rate < 15 ? 16 - s->rate - steps [(clock & 0x0C) >> 1] : 0;
			else if ( steps [clock >> s->shift & 7] )
				n = 4;
			if ( n )
			{
				int const level = s->level - (s->level >> n) - 1;
				s->level = (uint8_t) (level > 0 ? level : 0);
			}
		}
		if ( !s->level )
		{
			s->state = fm_decay;
			fm_new_rate( s, carrier );
			return 1;
		}
		if ( !s->rate )
			return no_event;
		if ( !((clock + 1) & mask & ~(uint32_t) 3) )
			return 1;
		return (int) (mask + 1 - (clock & mask));
	}
	
	/* others get quieter, decay up to a level */
	if ( due && s->level < level_none && !(s->state == fm_decay && (s->level >> 3) == (s->patch [6 + carrier] >> 4)) )
	{
		int level = s->level;
		if ( s->rate < 13 )
			level += steps [clock >> s->shift & 7];
		else if ( s->rate == 13 )
			level += steps [(clock & 0x0C) >> 1 | (clock & 1)];
		else if ( s->rate == 14 )
			level += steps [(clock & 0x0C) >> 1] + 1;
		else
			level += 2;
		s->level = (uint8_t) (level < level_none ? level : level_none);
	}
	
	if ( s->state == fm_damp )
	{
		if ( s->level >= level_silent - 1 && !(clock & mask) )
		{
			s->state = fm_attack;
			if ( (s->patch [4 + carrier] >> 4) + (s->scale >> 2) >= 15 )
			{
				s->state = fm_decay;
				s->level = 0;
			}
			fm_new_rate( s, carrier );
			*begun = 1;
			return 1;
		}
	}
	else if ( s->state == fm_decay )
	{
		if ( (s->level >> 3) == (s->patch [6 + carrier] >> 4) )
		{
			s->state = fm_hold;
			fm_new_rate( s, carrier );
			return 1;
		}
	}
	else if ( s->level >= level_none )
	{
		return no_event;
	}
	
	return s->rate ? (int) (mask + 1 - (clock & mask)) : no_event;
}

/* What is added to the phase each sample */
static uint32_t fm_increment( fm_slot_t const* s, uint32_t vibrato )
{
	int fnum = s->fnum * 2;
	if ( s->vibrato )
	{
		int const depth = s->fnum >> 6;
		int const at    = vibrato >> 10 & 7;
		int const add   = (at & 3) == 0 ? 0 : (at & 3) == 2 ? depth : depth >> 1;
		fnum += at < 4 ? add : -add;
	}
	return ((uint32_t) (fnum * s->multiple) << s->block) >> 2;
}

static int fm_attenuation( fm_slot_t const* s, int tremolo, int test )
{
	int level = s->level + s->base + (s->tremolo ? tremolo : 0);
	if ( test & test_level )
		return 0;
	return (level < level_none ? level : level_none) << 4;
}

/* Sets out to a sample of a wave */
#define FM_SAMPLE( out, wave, at, attenuation ) {\
	int const w_ = (wave) [(at) & 0x3FF];\
	int const sign_ = -(w_ >> 15);\
	(out) = (fm_linear [(w_ & 0x7FFF) + (attenuation)] ^ sign_) + sign_; }

static void fm_run_channel( vrc7_fm_t* fm, int ch, int32_t* out, int count )
{
	fm_slot_t* const m = &fm->slots [ch * 2];
	fm_slot_t* const c = m + 1;
	int const test = fm->regs [0x0F];
	uint32_t clock   = fm->clock;
	uint32_t vibrato = fm->vibrato;
	uint32_t tremolo = fm->tremolo;
	
	while ( count > 0 )
	{
		int run, n, am, begun = 0, m_begun = 0;
		int m_att, c_att;
		uint32_t m_inc, c_inc, m_phase, c_phase;
		int32_t out0, out1, m_heard, c_heard;
		
		/* Nothing goes on in a channel that has become silent until the next note, which
		begins its phases anew */
		if ( c->state == fm_release && c->level >= level_silent && !(test & test_level) )
			return;
		
		clock++;
		if ( test & test_lfo_stop )
		{
			vibrato = 0;
			tremolo = 0;
		}
		else
		{
			vibrato += (test & test_lfo_fast) ? 1024 : 1;
			tremolo += (test & test_lfo_fast) ? 64 : 1;
			if ( tremolo >= tremolo_length )
				tremolo -= tremolo_length;
		}
		
		/* Until any of these changes all is the same for each sample */
		run = fm_envelope( m, 0, clock, &m_begun );
		n   = fm_envelope( c, 1, clock, &begun );
		if ( run > n )
			run = n;
		if ( (test & (test_lfo_stop | test_lfo_fast)) || (c->state == fm_release && c->level >= level_silent) )
			run = 1;
		if ( c->tremolo | m->tremolo )
		{
			n = 64 - (int) (tremolo & 63);
			if ( run > n )
				run = n;
		}
		if ( c->vibrato | m->vibrato )
		{
			n = 1024 - (int) (vibrato & 1023);
			if ( run > n )
				run = n;
		}
		if ( run > count )
			run = count;
		
		/* 0 to 13 and back, each for 512 samples but for the turns */
		am = (int) (tremolo >> 6);
		am = (am < 107 ? am : 210 - am) >> 3;
		m_att = fm_attenuation( m, am, test );
		c_att = fm_attenuation( c, am, test );
		m_inc = fm_increment( m, vibrato );
		c_inc = fm_increment( c, vibrato );
		m_phase = m->phase + m_inc;
		c_phase = c->phase + c_inc;
		if ( begun )
			c_phase = c_inc;
		if ( test & test_phase )
			m_phase = c_phase = m_inc = c_inc = 0;
		
		clock   += (uint32_t) (run - 1);
		count   -= run;
		if ( !(test & test_lfo_stop) )
		{
			vibrato += (uint32_t) (run - 1);
			tremolo += (uint32_t) (run - 1);
			if ( tremolo >= tremolo_length )
				tremolo -= tremolo_length;
		}
		
		out0 = m->out [0];
		out1 = m->out [1];
		m_heard = (m->level < level_silent || (test & test_level)) ? -1 : 0;
		c_heard = (c->level < level_silent || (test & test_level)) ? -1 : 0;
		if ( m->feedback )
		{
			int const shift = 9 - m->feedback;
			do
			{
				int const fb = (out0 + out1) >> shift;
				int sample;
				out1 = out0;
				FM_SAMPLE( out0, m->wave, (m_phase >> 9) + (uint32_t) fb, m_att )
				out0 &= m_heard;
				FM_SAMPLE( sample, c->wave, (c_phase >> 9) + (uint32_t) out0, c_att )
				*out++ += sample & c_heard;
				m_phase += m_inc;
				c_phase += c_inc;
			}
			while ( --run );
		}
		else
		{
			do
			{
				int sample;
				out1 = out0;
				FM_SAMPLE( out0, m->wave, m_phase >> 9, m_att )
				out0 &= m_heard;
				FM_SAMPLE( sample, c->wave, (c_phase >> 9) + (uint32_t) out0, c_att )
				*out++ += sample & c_heard;
				m_phase += m_inc;
				c_phase += c_inc;
			}
			while ( --run );
		}
		m->out [0] = out0;
		m->out [1] = out1;
		m->phase = begun ? 0 : (m_phase - m_inc) & phase_mask; /* a sample later */
		c->phase = (c_phase - c_inc) & phase_mask;
	}
}

void vrc7_fm_run( vrc7_fm_t* fm, int32_t* out, int count, unsigned channels )
{
	int const test = fm->regs [0x0F];
	int ch;
	for ( ch = 0; ch < fm_channel_count; ch++ )
		if ( channels >> ch & 1 )
			fm_run_channel( fm, ch, out, count );
	
	fm->clock += (uint32_t) count;
	if ( test & test_lfo_stop )
	{
		fm->vibrato = 0;
		fm->tremolo = 0;
	}
	else
	{
		int const fast = test & test_lfo_fast;
		fm->vibrato = (fm->vibrato + (uint32_t) count * (fast ? 1024 : 1)) & 0x1FFF;
		fm->tremolo = (fm->tremolo + (uint32_t) count * (fast ? 64 : 1)) % tremolo_length;
	}
}

void vrc7_fm_save_state( vrc7_fm_t const* fm, vrc7_fm_state_t* out )
{
	int i;
	memset( out, 0, sizeof *out );
	out->clock   = fm->clock;
	out->vibrato = fm->vibrato;
	out->tremolo = fm->tremolo;
	out->test    = fm->regs [0x0F];
	for ( i = 0; i < fm_slot_count; i++ )
	{
		fm_slot_t const* const s = &fm->slots [i];
		out->phases [i]   = s->phase;
		out->outs [i] [0] = (int16_t) s->out [0];
		out->outs [i] [1] = (int16_t) s->out [1];
		out->states [i]   = s->state;
		out->levels [i]   = s->level;
	}
}

void vrc7_fm_load_state( vrc7_fm_t* fm, vrc7_fm_state_t const* in )
{
	int i;
	fm->clock   = in->clock;
	fm->vibrato = in->vibrato & 0x1FFF;
	fm->tremolo = in->tremolo % tremolo_length;
	fm->regs [0x0F] = in->test;
	for ( i = 0; i < fm_slot_count; i++ )
	{
		fm_slot_t* const s = &fm->slots [i];
		s->phase   = in->phases [i] & phase_mask;
		s->out [0] = in->outs [i] [0];
		s->out [1] = in->outs [i] [1];
		s->state   = in->states [i] <= fm_hold ? in->states [i] : (uint8_t) fm_release;
		s->level   = in->levels [i] & level_none;
		s->key     = fm->regs [0x20 + (i >> 1)] >> 4 & 1;
		fm_new_rate( s, i & 1 );
	}
}

void vrc7_fm_load_old_slot( vrc7_fm_t* fm, int i, uint32_t phase, uint32_t mode, uint32_t level )
{
	/* settle, attack, decay, hold, going on from there, release, finished */
	static const uint8_t states [7] = { fm_release, fm_attack, fm_decay, fm_hold, fm_hold, fm_release, fm_release };
	fm_slot_t* const s = &fm->slots [i];
	int n = (int) (level >> 15 & 0xFF);
	if ( mode == 1 )
		n = level_none - n;
	if ( n > level_none || n < 0 || mode == 0 || mode >= 6 )
		n = level_none;
	s->phase = phase << 1 & phase_mask;
	s->state = states [mode < 7 ? mode : 0];
	s->level = (uint8_t) n;
	s->key   = fm->regs [0x20 + (i >> 1)] >> 4 & 1;
	fm_new_rate( s, i & 1 );
}
