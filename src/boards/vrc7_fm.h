/* The FM synthesis of Konami's VRC7: six channels of two operators each */

#ifndef VRC7_FM_H
#define VRC7_FM_H

#include <stdint.h>

enum { fm_channel_count = 6 };
enum { fm_slot_count    = fm_channel_count * 2 };
enum { fm_reg_count     = 0x40 };

/* One operator. In each channel the first modulates the second. */
typedef struct fm_slot
{
	/* from registers */
	uint8_t const* patch;
	uint16_t const* wave;
	int32_t base;      /* level by its volume and pitch */
	int fnum;
	int block;
	uint8_t multiple;
	uint8_t tremolo;
	uint8_t vibrato;
	uint8_t feedback;
	uint8_t scale;     /* of rates by pitch */
	uint8_t rate;      /* of what the envelope does now; 0 if nothing */
	uint8_t rate_part;
	uint8_t shift;     /* it does it once in 1 << shift samples */
	uint8_t key;
	uint8_t sustain;
	
	uint8_t state;
	uint8_t level;     /* 0 is loudest, 127 nothing, in steps of 0.375 dB */
	uint32_t phase;    /* 19 bits */
	int32_t out [2];   /* last, and the one before */
} fm_slot_t;

typedef struct vrc7_fm
{
	fm_slot_t slots [fm_slot_count];
	uint32_t clock;    /* samples, for envelopes */
	uint32_t vibrato;  /* 13 bits */
	uint32_t tremolo;  /* below 210 * 64 */
	uint8_t regs [fm_reg_count];
} vrc7_fm_t;

/* What there is besides registers */
typedef struct vrc7_fm_state
{
	uint32_t clock;
	uint32_t vibrato;
	uint32_t tremolo;
	uint32_t phases [fm_slot_count];
	int16_t outs [fm_slot_count] [2];
	uint8_t states [fm_slot_count];
	uint8_t levels [fm_slot_count];
	uint8_t test;
	uint8_t unused [3];
} vrc7_fm_state_t;

/* Clears registers and all else. The chip's own reset leaves the vibrato where it is. */
void vrc7_fm_init( vrc7_fm_t* );
void vrc7_fm_reset( vrc7_fm_t* );

void vrc7_fm_write( vrc7_fm_t*, int reg, int data );

/* Adds count samples to out, of channels whose bits are set. A sample is 72 clocks of the
chip and 36 of the CPU, and a channel gives up to 4095 to both sides of 0. */
void vrc7_fm_run( vrc7_fm_t*, int32_t* out, int count, unsigned channels );

/* Registers are to be written before a state is loaded */
void vrc7_fm_save_state( vrc7_fm_t const*, vrc7_fm_state_t* );
void vrc7_fm_load_state( vrc7_fm_t*, vrc7_fm_state_t const* );

/* From states of emu2413 0.60, which was here before */
void vrc7_fm_load_old_slot( vrc7_fm_t*, int slot, uint32_t phase, uint32_t mode, uint32_t level );

#endif
