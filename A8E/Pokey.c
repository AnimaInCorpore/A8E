/********************************************************************
*
*
*
* POKEY
*
* (c) 2004 Sascha Springer
*
*
*
*
********************************************************************/

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>

#include <SDL2/SDL.h>

/* Window handle defined in A8E.c; used to update the title bar. */
extern SDL_Window *g_pSdlWindow;

#include "6502.h"
#include "AtariIo.h"
#include "Pokey.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

typedef struct
{
	u16 sMagic;
	u16 sNumberOfParagraphs;
	u16 sSectorSize;
	u16 sNumberOfParagraphsHigh;
	u8 aUnused[8];
} AtrHeader_t;

typedef struct
{
	u8 audf;
	u8 audc;

	u32 counter;
	u8 output;

	u32 clk_div_cycles;
	u32 clk_acc_cycles;
} PokeyAudioChannel_t;

typedef struct
{
	u32 sample_rate_hz;
	u32 cpu_hz;

	u64 last_cycle;

	/* 32.32 fixed-point audio sample time in CPU cycles. */
	u64 cycles_per_sample_fp;

	/* POKEY polynomial counters clocked at ~1.77MHz (PAL). */
	u32 lfsr17;
	u16 lfsr9;
	u8 lfsr5;
	u8 lfsr4;

	/* High-pass filter latches (AUDCTL bit2/bit1). */
	u8 hp1_latch;
	u8 hp2_latch;
	SDL_AudioSpec have;
	int audio_subsystem_started;
	int audio_opened;

	/* Sample phase (32.32 fixed-point CPU cycles since last output sample). */
	u64 sample_phase_fp;
	int64_t sample_accum;

	/* Last emitted sample (for underrun hold). */
	int16_t last_sample;

	int16_t *ring;
	u32 ring_size; /* in samples */
	u32 ring_mask; /* ring_size-1 if power-of-two, else 0 */
	u32 ring_read;
	u32 ring_write;
	u32 ring_count;

	/* Dynamic sample rate adjustment for audio/emulation sync. */
	u64 cycles_per_sample_fp_base; /* nominal rate */
	u32 target_buffer_samples; /* ideal fill level */

	u8 audctl;
	u8 skctl;
	PokeyAudioChannel_t aChannels[4];

	/* DC block (AC coupling): removes low-frequency bias from unipolar mixer output. */
	float dc_block_r;
	float dc_block_x1;
	float dc_block_y1;
} PokeyState_t;

static u64 PokeyMasterReferenceCycle(_6502_Context_t *pContext)
{
	(void)pContext;
	return pContext->llCycleCounter;
}

static u32 PokeyAudio_ClampU32(u32 v, u32 lo, u32 hi)
{
	if(hi < lo)
	{
		hi = lo;
	}
	if(v < lo)
	{
		return lo;
	}
	if(v > hi)
	{
		return hi;
	}
	return v;
}

static u32 Pokey_CpuHz(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	return pIoData->eVideoStandard == ATARI_VIDEO_NTSC ? ATARI_CPU_HZ_NTSC : ATARI_CPU_HZ_PAL;
}

static u32 PokeyAudio_RingWrap(u32 idx, u32 ring_size, u32 ring_mask)
{
	if(ring_mask != 0)
	{
		return idx & ring_mask;
	}
	return (ring_size != 0) ? (idx % ring_size) : 0;
}

static void PokeyAudio_RingWrite(PokeyState_t *pPokey, const int16_t *pSamples, u32 count)
{
	if(!pPokey || !pPokey->ring || pPokey->ring_size == 0)
	{
		return;
	}

	/* If asked to write more than the whole ring, keep only the newest samples. */
	if(count >= pPokey->ring_size)
	{
		u32 keep = pPokey->ring_size;
		pSamples += (count - keep);
		count = keep;
	}

	/* Protect against the SDL audio callback thread. */
	if(pPokey->audio_opened)
	{
		SDL_LockAudio();
	}

	{
		u32 ring_size = pPokey->ring_size;
		u32 ring_mask = pPokey->ring_mask;
		u32 free_space = ring_size - pPokey->ring_count;
		u32 drop = (count > free_space) ? (count - free_space) : 0;

		if(drop)
		{
			pPokey->ring_read = PokeyAudio_RingWrap(pPokey->ring_read + drop, ring_size, ring_mask);
			pPokey->ring_count -= drop;
		}

		{
			u32 first = count;
			u32 to_end = ring_size - pPokey->ring_write;
			if(first > to_end)
			{
				first = to_end;
			}

			memcpy(&pPokey->ring[pPokey->ring_write], pSamples, (size_t)first * sizeof(int16_t));

			{
				u32 second = count - first;
				if(second)
				{
					memcpy(&pPokey->ring[0], &pSamples[first], (size_t)second * sizeof(int16_t));
				}
			}

			pPokey->ring_write = PokeyAudio_RingWrap(pPokey->ring_write + count, ring_size, ring_mask);
			pPokey->ring_count += count;
		}
	}

	if(pPokey->audio_opened)
	{
		SDL_UnlockAudio();
	}
}

static u32 PokeyAudio_RingRead(PokeyState_t *pPokey, int16_t *pSamples, u32 count)
{
	if(!pPokey || !pPokey->ring || pPokey->ring_size == 0)
	{
		return 0;
	}

	/* Called from the SDL audio callback; do not SDL_LockAudio() here. */
	{
		u32 ring_size = pPokey->ring_size;
		u32 ring_mask = pPokey->ring_mask;
		u32 avail = pPokey->ring_count;
		u32 to_read = (count < avail) ? count : avail;
		u32 first = to_read;
		u32 to_end = ring_size - pPokey->ring_read;

		if(first > to_end)
		{
			first = to_end;
		}

		memcpy(pSamples, &pPokey->ring[pPokey->ring_read], (size_t)first * sizeof(int16_t));

		{
			u32 second = to_read - first;
			if(second)
			{
				memcpy(&pSamples[first], &pPokey->ring[0], (size_t)second * sizeof(int16_t));
			}
		}

		pPokey->ring_read = PokeyAudio_RingWrap(pPokey->ring_read + to_read, ring_size, ring_mask);
		pPokey->ring_count -= to_read;
		return to_read;
	}
}

static void PokeyAudio_Callback(void *userdata, Uint8 *stream, int len)
{
	PokeyState_t *pPokey = (PokeyState_t *)userdata;
	int16_t *pOut = (int16_t *)stream;
	u32 samplesRequested = (u32)(len / (int)sizeof(int16_t));
	u32 samplesRead = PokeyAudio_RingRead(pPokey, pOut, samplesRequested);
	int16_t hold = (pPokey != NULL) ? pPokey->last_sample : 0;
	u32 i;

	if(samplesRead > 0)
	{
		hold = pOut[samplesRead - 1];
	}

	for(i = samplesRead; i < samplesRequested; i++)
	{
		pOut[i] = hold;
	}

	if(pPokey)
	{
		pPokey->last_sample = hold;
	}
}

/* Channel DAC output in 0.01 V steps: the volume bits weigh 0.12, 0.26, 0.56
   and 1.12 V (AHRM E.2). */
static const int32_t g_pokey_chan_level[16] = {
	0, 12, 26, 38, 56, 68, 82, 94,
	112, 124, 138, 150, 168, 180, 194, 206};

#define POKEY_MIX_LEVEL_MAX (206 * 4)
#define POKEY_MIX_OUTPUT_MAX 26000

/* The summed DAC output saturates (AHRM E.2): linear up to 14% of the
   four-channel maximum, then exponential. Maps the level sum to the output. */
static int32_t g_pokey_mix_output[POKEY_MIX_LEVEL_MAX + 1];

static void PokeyAudio_InitMixTable(void)
{
	u32 i;

	for(i = 0; i <= POKEY_MIX_LEVEL_MAX; i++)
	{
		double x = (double)i / POKEY_MIX_LEVEL_MAX;
		double y = x <= 0.14
			? 2.171 * x
			: 2.171 * (0.14 + (1.0 - exp(-2.85 * (x - 0.14))) / 2.85);

		g_pokey_mix_output[i] = (int32_t)(y * POKEY_MIX_OUTPUT_MAX + 0.5);
	}
}

static void PokeyAudio_RecomputeClocks(PokeyAudioChannel_t *pChannels, u8 audctl)
{
	u32 base = (audctl & 0x01) ? (u32)CYCLES_PER_LINE : 28u;

	/* Channel 1 (AUDF1/AUDC1). */
	pChannels[0].clk_div_cycles = (audctl & 0x40) ? 1u : base;
	/* Channel 2: in 16-bit mode (AUDCTL bit4), it is clocked by channel 1. */
	pChannels[1].clk_div_cycles = base;
	/* Channel 3 (AUDF3/AUDC3). */
	pChannels[2].clk_div_cycles = (audctl & 0x20) ? 1u : base;
	/* Channel 4: in 16-bit mode (AUDCTL bit3), it is clocked by channel 3. */
	pChannels[3].clk_div_cycles = base;
}

/* Polynomials clocked by the ~1.79MHz (PAL) master clock.
   The exact stepping matters for the perceived noise/buzz; these taps
   match widely used reference implementations. */

/* poly4/poly5: shift left, new bit in bit0. */
static u8 PokeyAudio_Poly4Step(u8 l4)
{
	u32 new4 = (u32)(~(((l4 >> 2) ^ (l4 >> 3)) & 1u) & 1u);
	return (u8)((((u32)l4 << 1) | new4) & 0x0fu);
}

static u8 PokeyAudio_Poly5Step(u8 l5)
{
	u32 new5 = (u32)(~(((l5 >> 2) ^ (l5 >> 4)) & 1u) & 1u);
	return (u8)((((u32)l5 << 1) | new5) & 0x1fu);
}

/* poly9: 9-bit LFSR (BIT0 ^ BIT5). */
static u16 PokeyAudio_Poly9Step(u16 l9)
{
	u32 in9 = ((l9 >> 0) ^ (l9 >> 5)) & 1u;
	return (u16)((((u32)l9 >> 1) | (in9 << 8)) & 0x1ffu);
}

/* poly17: POKEY-specific 17-bit polynomial. */
static u32 PokeyAudio_Poly17Step(u32 l17)
{
	u32 in8 = ((l17 >> 8) ^ (l17 >> 13)) & 1u;
	u32 in0 = l17 & 1u;
	l17 >>= 1;
	l17 = (l17 & 0xff7fu) | (in8 << 7);
	l17 = (l17 & 0xffffu) | (in0 << 16);
	return l17 & 0x1ffffu;
}

static void PokeyAudio_PolyStep(PokeyState_t *pPokey)
{
	pPokey->lfsr4 = PokeyAudio_Poly4Step(pPokey->lfsr4);
	pPokey->lfsr5 = PokeyAudio_Poly5Step(pPokey->lfsr5);
	pPokey->lfsr9 = PokeyAudio_Poly9Step(pPokey->lfsr9);
	pPokey->lfsr17 = PokeyAudio_Poly17Step(pPokey->lfsr17);
}

/* Advance the polynomial counters by many machine cycles at once. An N-bit
   counter repeats every 2^N - 1 steps (AHRM 5.5). */
static void PokeyAudio_PolyAdvance(PokeyState_t *pPokey, u64 llCycles)
{
	u32 n;

	for(n = (u32)(llCycles % 15u); n > 0; n--)
	{
		pPokey->lfsr4 = PokeyAudio_Poly4Step(pPokey->lfsr4);
	}
	for(n = (u32)(llCycles % 31u); n > 0; n--)
	{
		pPokey->lfsr5 = PokeyAudio_Poly5Step(pPokey->lfsr5);
	}
	for(n = (u32)(llCycles % 511u); n > 0; n--)
	{
		pPokey->lfsr9 = PokeyAudio_Poly9Step(pPokey->lfsr9);
	}
	for(n = (u32)(llCycles % 131071u); n > 0; n--)
	{
		pPokey->lfsr17 = PokeyAudio_Poly17Step(pPokey->lfsr17);
	}
}

static u8 PokeyAudio_Poly17Bit(PokeyState_t *pPokey, u8 audctl)
{
	if(!pPokey)
	{
		return 0;
	}
	return (u8)(((audctl & 0x80) ? pPokey->lfsr9 : pPokey->lfsr17) & 1u);
}

static void PokeyAudio_ChannelClockOut(PokeyState_t *pPokey, PokeyAudioChannel_t *pCh, u8 audctl)
{
	/* AUDC bits:
	   - bit4: volume only (forces DAC input high; bypasses noise control)
	   - bits7..5: distortion selector (3 bits) */
	u8 audc;
	u8 dist;
	u8 vol_only;
	u8 poly5;

	if(!pPokey || !pCh)
	{
		return;
	}

	audc = pCh->audc;
	vol_only = (u8)((audc & 0x10) != 0);
	if(vol_only)
	{
		pCh->output = 1;
		return;
	}

	dist = (u8)((audc >> 5) & 0x07);

	/* poly5 gates the flip-flop clock for distortions 0..3. */
	if(dist <= 3)
	{
		poly5 = (u8)(pPokey->lfsr5 & 1u);
		if(!poly5)
		{
			return;
		}
	}

	switch(dist)
	{
	/* 0: 5-bit/17-bit poly noise (poly5 gated, latch poly17/9). */
	/* 4: 17-bit poly noise (latch poly17/9). */
	case 0:
	case 4:
		pCh->output = PokeyAudio_Poly17Bit(pPokey, audctl);
		break;

	/* 2: 5-bit/4-bit poly noise (poly5 gated, latch poly4). */
	/* 6: 4-bit poly noise (latch poly4). */
	case 2:
	case 6:
		pCh->output = (u8)(pPokey->lfsr4 & 1u);
		break;

	/* 1/3: square buzz (poly5 gated toggle). */
	/* 5/7: pure tone (toggle). */
	default:
		pCh->output ^= 1u;
		break;
	}
}

static u8 PokeyAudio_ChannelTick(PokeyState_t *pPokey, PokeyAudioChannel_t *pCh, u8 audctl)
{
	u32 reload;

	if(pCh->counter > 0)
	{
		pCh->counter--;
	}

	if(pCh->counter != 0)
	{
		return 0;
	}

	/* Divider reload: For 15/64kHz clocks N = AUDF + 1.
	   For the ~1.77/1.79MHz clocks the hardware uses a modified formula:
	   - 8-bit:  N = AUDF + 4
	   - 16-bit: N = AUDF + 7 (handled in PokeyAudio_PairTick). */
	reload = (u32)pCh->audf + 1u;
	if(pCh == &pPokey->aChannels[0] && (audctl & 0x40))
	{
		reload = (u32)pCh->audf + 4u;
	}
	if(pCh == &pPokey->aChannels[2] && (audctl & 0x20))
	{
		reload = (u32)pCh->audf + 4u;
	}
	pCh->counter = reload ? reload : 1u;

	PokeyAudio_ChannelClockOut(pPokey, pCh, audctl);
	return 1;
}

static u8 PokeyAudio_PairTick(
	PokeyState_t *pPokey,
	PokeyAudioChannel_t *pChLow,
	PokeyAudioChannel_t *pChHigh,
	u8 audctl)
{
	u32 period = (((u32)pChHigh->audf) << 8) | (u32)pChLow->audf;
	u32 reload;

	if(pChHigh->counter > 0)
	{
		pChHigh->counter--;
	}

	if(pChHigh->counter != 0)
	{
		return 0;
	}

	reload = period + 1u;
	if(pChLow == &pPokey->aChannels[0] && (audctl & 0x40))
	{
		reload = period + 7u;
	}
	if(pChLow == &pPokey->aChannels[2] && (audctl & 0x20))
	{
		reload = period + 7u;
	}
	pChHigh->counter = reload ? reload : 1u;

	PokeyAudio_ChannelClockOut(pPokey, pChHigh, audctl);
	return 1;
}

static void PokeyAudio_StepCpuCycle(
	PokeyState_t *pPokey,
	PokeyAudioChannel_t *pChannels,
	u8 audctl)
{
	u8 pair12 = (u8)((audctl & 0x10) != 0);
	u8 pair34 = (u8)((audctl & 0x08) != 0);
	u8 pulse2 = 0;
	u8 pulse3 = 0;
	u32 i;
	/* Initialization mode (SKCTL bits 0-1 = 0) holds the polynomial counters
	   and the 15/64 kHz clocks in reset; channels clocked at 1.79 MHz keep
	   counting (AHRM 5.2). */
	u8 init = (u8)((pPokey->skctl & 0x03) == 0);

	/* Master clock tick: advance polynomial counters. */
	if(!init)
	{
		PokeyAudio_PolyStep(pPokey);
	}

	if(pair12)
	{
		if(pChannels[0].clk_div_cycles == 1)
		{
			(void)PokeyAudio_PairTick(pPokey, &pChannels[0], &pChannels[1], audctl);
		}
		else if(!init)
		{
			pChannels[0].clk_acc_cycles++;
			if(pChannels[0].clk_acc_cycles >= pChannels[0].clk_div_cycles)
			{
				pChannels[0].clk_acc_cycles -= pChannels[0].clk_div_cycles;
				(void)PokeyAudio_PairTick(pPokey, &pChannels[0], &pChannels[1], audctl);
			}
		}
	}
	else
	{
		for(i = 0; i < 2; i++)
		{
			if(pChannels[i].clk_div_cycles == 1)
			{
				(void)PokeyAudio_ChannelTick(pPokey, &pChannels[i], audctl);
				continue;
			}
			if(init)
			{
				continue;
			}

			pChannels[i].clk_acc_cycles++;
			if(pChannels[i].clk_acc_cycles >= pChannels[i].clk_div_cycles)
			{
				pChannels[i].clk_acc_cycles -= pChannels[i].clk_div_cycles;
				(void)PokeyAudio_ChannelTick(pPokey, &pChannels[i], audctl);
			}
		}
	}

	if(pair34)
	{
		/* In 16-bit pair mode ch3 is a prescaler; only ch4 (chHigh) independently
		   underflows.  pulse2 (ch3 clock used for HP filter on ch1) stays 0. */
		if(pChannels[2].clk_div_cycles == 1)
		{
			pulse3 = PokeyAudio_PairTick(pPokey, &pChannels[2], &pChannels[3], audctl);
		}
		else if(!init)
		{
			pChannels[2].clk_acc_cycles++;
			if(pChannels[2].clk_acc_cycles >= pChannels[2].clk_div_cycles)
			{
				pChannels[2].clk_acc_cycles -= pChannels[2].clk_div_cycles;
				pulse3 = PokeyAudio_PairTick(pPokey, &pChannels[2], &pChannels[3], audctl);
			}
		}
	}
	else
	{
		for(i = 2; i < 4; i++)
		{
			if(pChannels[i].clk_div_cycles == 1)
			{
				u8 pulse = PokeyAudio_ChannelTick(pPokey, &pChannels[i], audctl);
				if(i == 2)
				{
					pulse2 = pulse;
				}
				else
					pulse3 = pulse;
				continue;
			}
			if(init)
			{
				continue;
			}

			pChannels[i].clk_acc_cycles++;
			if(pChannels[i].clk_acc_cycles >= pChannels[i].clk_div_cycles)
			{
				pChannels[i].clk_acc_cycles -= pChannels[i].clk_div_cycles;
				{
					u8 pulse = PokeyAudio_ChannelTick(pPokey, &pChannels[i], audctl);
					if(i == 2)
					{
						pulse2 = pulse;
					}
					else
						pulse3 = pulse;
				}
			}
		}
	}

	/* Update high-pass latches after divider pulses of ch3/ch4. */
	if(pulse2 && (audctl & 0x04))
	{
		pPokey->hp1_latch = pChannels[0].output;
	}
	if(pulse3 && (audctl & 0x02))
	{
		pPokey->hp2_latch = pChannels[1].output;
	}
}

/* Normalize unipolar mixer output (0..28000), apply 0.75 gain, DC block, and
   scale to int16. Max-vol-all-ch soft-clipped ~= 26000, so 28000 headroom. */
static int16_t PokeyAudio_FinalizeSample(PokeyState_t *pPokey, int32_t raw)
{
	float sample = (float)raw * (0.75f / 28000.0f);
	float out = sample - pPokey->dc_block_x1 + pPokey->dc_block_r * pPokey->dc_block_y1;
	pPokey->dc_block_x1 = sample;
	pPokey->dc_block_y1 = out;
	out *= 32767.0f;
	if(out > 32767.0f)
	{
		out = 32767.0f;
	}
	else if(out < -32768.0f)
	{
		out = -32768.0f;
	}
	return (int16_t)out;
}

static int32_t PokeyAudio_MixCycleLevel(PokeyState_t *pPokey, PokeyAudioChannel_t *pChannels, u8 audctl)
{
	u32 i;
	int32_t sum = 0;
	u8 pair12 = (u8)((audctl & 0x10) != 0);
	u8 pair34 = (u8)((audctl & 0x08) != 0);
	u8 two_tone = (u8)((pPokey->skctl & 0x08) != 0);

	if(!pPokey)
	{
		return 0;
	}

	for(i = 0; i < 4; i++)
	{
		if(i == 0 && pair12)
		{
			continue;
		}
		if(i == 2 && pair34)
		{
			continue;
		}

		u8 audc = pChannels[i].audc;
		u8 vol = (u8)(audc & 0x0f);
		u8 vol_only = (u8)((audc & 0x10) != 0);
		u8 bit;

		if(vol == 0)
		{
			continue;
		}

		/* Unipolar volume gate: 0 -> silence, 1 -> full channel volume. */
		bit = vol_only ? 1u : (u8)(pChannels[i].output & 1u);

		/* Two-tone mode (SKCTL bit 3): ch1 output ANDed with ch2 flip-flop. */
		if(i == 0 && two_tone)
		{
			bit &= (u8)(pChannels[1].output & 1u);
		}

		/* Optional POKEY digital high-pass filters (bypassed in volume-only mode). */
		if(!vol_only)
		{
			if(i == 0 && (audctl & 0x04))
			{
				bit ^= (u8)(pPokey->hp1_latch & 1u);
			}
			if(i == 1 && (audctl & 0x02))
			{
				bit ^= (u8)(pPokey->hp2_latch & 1u);
			}
		}

		sum += g_pokey_chan_level[vol] * (int32_t)bit;
	}

	return g_pokey_mix_output[sum];
}

static PokeyState_t *Pokey_GetState(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(!pIoData)
	{
		return NULL;
	}

	return (PokeyState_t *)pIoData->pPokey;
}

/* Timer periods follow AHRM 5.3: AUDF = N is a divisor of N + 1, so $00 is
   the shortest period. A 1.79 MHz timer takes N + 4 cycles (N + 7 linked);
   a 15/64 kHz timer takes N + 1 clock ticks, with N = AUDF(low) +
   256 * AUDF(high) for a linked pair. */
u64 Pokey_TimerPeriodCpuCycles(_6502_Context_t *pContext, u8 timer)
{
	u8 audctl;
	u8 linked;
	u8 fast;
	u64 n;

	if(!pContext)
	{
		return 0;
	}

	audctl = SRAM[IO_AUDCTL_ALLPOT];

	switch(timer)
	{
	case 1:
		/* In 16-bit mode (ch1+ch2), timer1 has no independent divider output. */
		if(audctl & 0x10)
		{
			return 0;
		}
		linked = 0;
		fast = (u8)((audctl & 0x40) != 0);
		n = SRAM[IO_AUDF1_POT0];
		break;

	case 2:
		linked = (u8)((audctl & 0x10) != 0);
		fast = (u8)(linked && (audctl & 0x40));
		n = linked ? (((u64)SRAM[IO_AUDF2_POT2] << 8) | SRAM[IO_AUDF1_POT0]) : SRAM[IO_AUDF2_POT2];
		break;

	case 4:
		linked = (u8)((audctl & 0x08) != 0);
		fast = (u8)(linked && (audctl & 0x20));
		n = linked ? (((u64)SRAM[IO_AUDF4_POT6] << 8) | SRAM[IO_AUDF3_POT4]) : SRAM[IO_AUDF4_POT6];
		break;

	default:
		return 0;
	}

	if(fast)
	{
		return n + (linked ? 7ull : 4ull);
	}

	/* Initialization mode stops the 15/64 kHz clocks (AHRM 5.2). */
	if((SRAM[IO_SKCTL_SKSTAT] & 0x03) == 0)
	{
		return 0;
	}

	return (n + 1ull) * ((audctl & 0x01) ? (u64)CYCLES_PER_LINE : 28ull);
}

/* POKEY counters always run (AHRM 5.3), but a timer whose period was 0 when
   STIMER was written (AUDF=0, a linked low channel or initialization mode) is
   parked at CYCLE_NEVER. Start such timers once AUDF, AUDCTL or SKCTL gives
   them a period, without touching the phase of timers that are running. */
static void Pokey_ArmInactiveTimers(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llNow = PokeyMasterReferenceCycle(pContext);
	u64 period;
	int bChanged = 0;

	period = Pokey_TimerPeriodCpuCycles(pContext, 1);
	if(pIoData->llTimer1Cycle == CYCLE_NEVER && period)
	{
		pIoData->llTimer1Cycle = llNow + period;
		bChanged = 1;
	}

	period = Pokey_TimerPeriodCpuCycles(pContext, 2);
	if(pIoData->llTimer2Cycle == CYCLE_NEVER && period)
	{
		pIoData->llTimer2Cycle = llNow + period;
		bChanged = 1;
	}

	period = Pokey_TimerPeriodCpuCycles(pContext, 4);
	if(pIoData->llTimer4Cycle == CYCLE_NEVER && period)
	{
		pIoData->llTimer4Cycle = llNow + period;
		bChanged = 1;
	}

	if(bChanged)
	{
		AtariIoCycleTimedEventUpdate(pContext);
	}
}

void Pokey_Init(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	PokeyState_t *pPokey;
	SDL_AudioSpec want;
	u32 i;

	if(!pIoData)
	{
		return;
	}

	pPokey = (PokeyState_t *)malloc(sizeof(PokeyState_t));
	if(!pPokey)
	{
		return;
	}
	memset(pPokey, 0, sizeof(PokeyState_t));
	PokeyAudio_InitMixTable();

	/* Prefer 48kHz to avoid common host-side resampling. */
	pPokey->sample_rate_hz = 48000;
	pPokey->cpu_hz = Pokey_CpuHz(pContext);
	pPokey->cycles_per_sample_fp =
		(((u64)pPokey->cpu_hz) << 32) / (u64)pPokey->sample_rate_hz;
	pPokey->cycles_per_sample_fp_base = pPokey->cycles_per_sample_fp;
	pPokey->last_cycle = pContext->llCycleCounter;
	pPokey->sample_phase_fp = 0;

	pPokey->lfsr17 = 0x1ffffu;
	pPokey->lfsr9 = 0x01ffu;
	pPokey->lfsr5 = 0x00u;
	pPokey->lfsr4 = 0x00u;
	pPokey->hp1_latch = 0;
	pPokey->hp2_latch = 0;
	pPokey->dc_block_r = (float)exp(-2.0 * 3.14159265358979 * 20.0 / (double)pPokey->sample_rate_hz);
	pPokey->dc_block_x1 = 0.0f;
	pPokey->dc_block_y1 = 0.0f;
	/* Ring buffer to absorb timing variations between emulation and audio output. */
	pPokey->ring_size = 8192;
	pPokey->ring_mask = ((pPokey->ring_size & (pPokey->ring_size - 1u)) == 0) ? (pPokey->ring_size - 1u) : 0;
	pPokey->ring = (int16_t *)malloc(sizeof(int16_t) * pPokey->ring_size);
	if(pPokey->ring)
	{
		memset(pPokey->ring, 0, sizeof(int16_t) * pPokey->ring_size);
	}

	pPokey->ring_write = 0;
	pPokey->ring_read = 0;
	pPokey->ring_count = 0;

	/* Default target: 1/4 ring for low latency. This gets refined after SDL_OpenAudio. */
	pPokey->target_buffer_samples = PokeyAudio_ClampU32(pPokey->ring_size / 4u, 256u, (pPokey->ring_size > 0) ? (pPokey->ring_size - 1u) : 0u);

	pPokey->audctl = SRAM[IO_AUDCTL_ALLPOT];
	pPokey->skctl = SRAM[IO_SKCTL_SKSTAT];
	for(i = 0; i < 4; i++)
	{
		pPokey->aChannels[i].audf = 0;
		pPokey->aChannels[i].audc = 0;
		pPokey->aChannels[i].counter = 1;
		pPokey->aChannels[i].output = 0;
		pPokey->aChannels[i].clk_div_cycles = 28;
		pPokey->aChannels[i].clk_acc_cycles = 0;
	}
	PokeyAudio_RecomputeClocks(pPokey->aChannels, pPokey->audctl);

	for(i = 0; i < 8; i++)
	{
		pIoData->aPotValues[i] = 229;
	}
	pIoData->llPotScanLastCycle = pContext->llCycleCounter;
	pIoData->llPotScanTerminalCycle = CYCLE_NEVER;
	pIoData->cPotScanCounter = 0;

	memset(&want, 0, sizeof(want));
	want.freq = (int)pPokey->sample_rate_hz;
	want.format = AUDIO_S16SYS;
	want.channels = 1;
	want.samples = 1024; /* Smaller buffer for lower latency and better sync */
	want.callback = PokeyAudio_Callback;
	want.userdata = pPokey;

	if(!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO))
	{
		if(SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
		{
			/* Keep emulator running without audio. */
			pIoData->pPokey = pPokey;
			return;
		}

		pPokey->audio_subsystem_started = 1;
	}

	/* Without an obtained spec SDL converts the mono 16-bit stream to whatever
	   the device uses (WASAPI typically wants 32-bit float stereo). */
	if(SDL_OpenAudio(&want, NULL) < 0)
	{
		fprintf(stderr, "A8E audio: SDL_OpenAudio failed: %s\n", SDL_GetError());
		if(pPokey->audio_subsystem_started)
		{
			SDL_QuitSubSystem(SDL_INIT_AUDIO);
			pPokey->audio_subsystem_started = 0;
		}
		pIoData->pPokey = pPokey;
		return;
	}
	pPokey->have = want;

	pPokey->sample_rate_hz = (u32)pPokey->have.freq;
	pPokey->cycles_per_sample_fp =
		(((u64)pPokey->cpu_hz) << 32) / (u64)pPokey->sample_rate_hz;
	pPokey->cycles_per_sample_fp_base = pPokey->cycles_per_sample_fp;
	pPokey->sample_phase_fp = 0;

	/* Prefer ~2 SDL device buffers as the steady-state fill (keeps playback smooth without huge latency). */
	if(pPokey->have.samples > 0)
	{
		u32 target = (u32)pPokey->have.samples * 2u;
		u32 max_target = (pPokey->ring_size * 3u) / 4u; /* leave headroom for throttling */
		if(max_target == 0)
		{
			max_target = (pPokey->ring_size > 0) ? (pPokey->ring_size - 1u) : 0u;
		}
		pPokey->target_buffer_samples = PokeyAudio_ClampU32(target, 256u, max_target);
	}

	pPokey->audio_opened = 1;
	SDL_PauseAudio(0);

	pIoData->pPokey = pPokey;
}

void Pokey_Close(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	PokeyState_t *pPokey;

	if(!pIoData)
	{
		return;
	}

	pPokey = (PokeyState_t *)pIoData->pPokey;
	if(!pPokey)
	{
		return;
	}

	if(pPokey->audio_opened)
	{
		SDL_LockAudio();
		pPokey->audio_opened = 0;
		SDL_UnlockAudio();
		SDL_CloseAudio();
	}
	if(pPokey->audio_subsystem_started)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}

	free(pPokey->ring);
	free(pPokey);
	pIoData->pPokey = NULL;
}

void Pokey_Sync(_6502_Context_t *pContext, u64 llCycleCounter)
{
	PokeyState_t *pPokey;
	int16_t tmp[512];
	u32 tmpCount = 0;

	u64 cur;

	pPokey = Pokey_GetState(pContext);
	if(!pPokey || llCycleCounter <= pPokey->last_cycle)
	{
		return;
	}

	/* Read latest control regs; callers sync before writes for cycle correctness. */
	{
		u8 skctl = SRAM[IO_SKCTL_SKSTAT];
		if(pPokey->skctl != skctl)
		{
			u32 i;
			pPokey->skctl = skctl;
			if((skctl & 0x03) == 0)
			{
				/* Hold RNG/audio in reset: restart polynomials and prescalers. */
				pPokey->lfsr17 = 0x1ffffu;
				pPokey->lfsr9 = 0x01ffu;
				pPokey->lfsr5 = 0x00u;
				pPokey->lfsr4 = 0x00u;
				for(i = 0; i < 4; i++)
				{
					pPokey->aChannels[i].clk_acc_cycles = 0;
				}
				pPokey->hp1_latch = 0;
				pPokey->hp2_latch = 0;
			}
		}
	}

	/* Without audio output only the polynomial counters are observable,
	   through RANDOM; they shift every machine cycle (AHRM 5.5). */
	if(!pPokey->audio_opened || !pPokey->ring)
	{
		if(pPokey->skctl & 0x03)
		{
			PokeyAudio_PolyAdvance(pPokey, llCycleCounter - pPokey->last_cycle);
		}
		pPokey->last_cycle = llCycleCounter;
		return;
	}

	if(pPokey->audctl != SRAM[IO_AUDCTL_ALLPOT])
	{
		pPokey->audctl = SRAM[IO_AUDCTL_ALLPOT];
		PokeyAudio_RecomputeClocks(pPokey->aChannels, pPokey->audctl);
	}
	pPokey->aChannels[0].audf = SRAM[IO_AUDF1_POT0];
	pPokey->aChannels[0].audc = SRAM[IO_AUDC1_POT1];
	pPokey->aChannels[1].audf = SRAM[IO_AUDF2_POT2];
	pPokey->aChannels[1].audc = SRAM[IO_AUDC2_POT3];
	pPokey->aChannels[2].audf = SRAM[IO_AUDF3_POT4];
	pPokey->aChannels[2].audc = SRAM[IO_AUDC3_POT5];
	pPokey->aChannels[3].audf = SRAM[IO_AUDF4_POT6];
	pPokey->aChannels[3].audc = SRAM[IO_AUDC4_POT7];

	{
		u64 adjusted_cps;
		u32 fill_level;
		int32_t fill_delta;
		u32 target;

		/* Dynamic rate adjustment: speed up sample generation when buffer is low,
		   slow down when buffer is filling up. This keeps audio in sync. */
		if(pPokey->audio_opened)
		{
			SDL_LockAudio();
		}
		fill_level = pPokey->ring_count;
		if(pPokey->audio_opened)
		{
			SDL_UnlockAudio();
		}

		target = pPokey->target_buffer_samples;
		if(target == 0)
		{
			target = 1;
		}

		fill_delta = (int32_t)fill_level - (int32_t)target;

		/* Clamp control error so we never apply a runaway correction. */
		if(fill_delta > (int32_t)target)
		{
			fill_delta = (int32_t)target;
		}
		else if(fill_delta < -(int32_t)target)
		{
			fill_delta = -(int32_t)target;
		}

		/* Adjust by up to +/- 2% based on buffer fill level.
		   Positive fill_delta means buffer is fuller than target -> slow down (increase cycles_per_sample).
		   Negative fill_delta means buffer is emptier -> speed up (decrease cycles_per_sample). */
		{
			int64_t base = (int64_t)pPokey->cycles_per_sample_fp_base;
			int64_t max_adjust = base / 50; /* 2% */
			int64_t adjustment = ((int64_t)fill_delta * max_adjust) / (int64_t)target;
			int64_t adjusted = base + adjustment;

			if(adjusted < (base - max_adjust))
			{
				adjusted = base - max_adjust;
			}
			else if(adjusted > (base + max_adjust))
			{
				adjusted = base + max_adjust;
			}
			if(adjusted < 1)
			{
				adjusted = 1;
			}

			adjusted_cps = (u64)adjusted;
		}

		cur = pPokey->last_cycle;

		while(cur < llCycleCounter)
		{
			int32_t level = PokeyAudio_MixCycleLevel(pPokey, pPokey->aChannels, pPokey->audctl);
			u64 cycles_needed_fp;
			u64 batch_fp = (1ull << 32);

			/* adjusted_cps can decrease between sync calls due adaptive rate control.
			   Keep phase/accum consistent so subtraction below cannot underflow. */
			if(pPokey->sample_phase_fp >= adjusted_cps)
			{
				int64_t avg_level = 0;
				if(pPokey->sample_phase_fp != 0)
				{
					avg_level = pPokey->sample_accum / (int64_t)pPokey->sample_phase_fp;
				}
				pPokey->sample_accum = avg_level * (int64_t)adjusted_cps;
				pPokey->sample_phase_fp = adjusted_cps;
			}

			cycles_needed_fp = adjusted_cps - pPokey->sample_phase_fp;

			if(batch_fp < cycles_needed_fp)
			{
				pPokey->sample_accum += (int64_t)level * (int64_t)batch_fp;
				pPokey->sample_phase_fp += batch_fp;
			}
			else
			{
				pPokey->sample_accum += (int64_t)level * (int64_t)cycles_needed_fp;
				tmp[tmpCount++] = PokeyAudio_FinalizeSample(pPokey,
															(int32_t)(pPokey->sample_accum / (int64_t)adjusted_cps));

				if(tmpCount == (sizeof(tmp) / sizeof(tmp[0])))
				{
					PokeyAudio_RingWrite(pPokey, tmp, tmpCount);
					tmpCount = 0;
				}

				batch_fp -= cycles_needed_fp;
				while(batch_fp >= adjusted_cps)
				{
					tmp[tmpCount++] = PokeyAudio_FinalizeSample(pPokey, level);

					if(tmpCount == (sizeof(tmp) / sizeof(tmp[0])))
					{
						PokeyAudio_RingWrite(pPokey, tmp, tmpCount);
						tmpCount = 0;
					}
					batch_fp -= adjusted_cps;
				}

				pPokey->sample_accum = (int64_t)level * (int64_t)batch_fp;
				pPokey->sample_phase_fp = batch_fp;
			}

			PokeyAudio_StepCpuCycle(pPokey, pPokey->aChannels, pPokey->audctl);
			cur++;
		}

		if(tmpCount)
		{
			PokeyAudio_RingWrite(pPokey, tmp, tmpCount);
		}
	}

	pPokey->last_cycle = llCycleCounter;
}

int Pokey_ShouldThrottle(_6502_Context_t *pContext)
{
	PokeyState_t *pPokey = Pokey_GetState(pContext);
	u32 fill_level;
	u32 high_water;

	if(!pPokey || !pPokey->audio_opened || !pPokey->ring || pPokey->ring_size == 0)
	{
		return 0;
	}

	/* If audio isn't actually playing, don't stall the emulator. */
	if(SDL_GetAudioStatus() != SDL_AUDIO_PLAYING)
	{
		return 0;
	}

	/* High water mark: if buffer is more than 75% full, throttle.
	   This provides audio-driven sync to prevent buffer overflow. */
	high_water = (pPokey->ring_size * 3) / 4;
	if(pPokey->have.samples > 0 && pPokey->target_buffer_samples > 0)
	{
		u32 extra = (u32)pPokey->have.samples * 2u;
		u32 candidate = pPokey->target_buffer_samples;
		if(candidate < (0xffffffffu - extra))
		{
			candidate += extra;
		}
		else
			candidate = 0xffffffffu;
		if(candidate < high_water)
		{
			high_water = candidate;
		}
	}

	SDL_LockAudio();
	fill_level = pPokey->ring_count;
	SDL_UnlockAudio();

	return (fill_level >= high_water) ? 1 : 0;
}

/********************************************************************
*
*
* Funktionen
*
*
********************************************************************/

/***********************************************/
/* $D200 - $D2FF (POKEY) */
/***********************************************/

/* Pot scanning constants */
#define POKEY_POT_SLOW_MAX 228
#define POKEY_POT_FAST_MAX 229
#define POKEY_POT_SLOW_CYCLES_PER_COUNT CYCLES_PER_LINE

static u8 Pokey_PotScanFastEnabled(_6502_Context_t *pContext)
{
	return (SRAM[IO_SKCTL_SKSTAT] & 0x04) ? 1 : 0;
}

static u64 Pokey_PotScanStepCycles(_6502_Context_t *pContext)
{
	if(Pokey_PotScanFastEnabled(pContext))
	{
		return 1ull;
	}

	return (SRAM[IO_SKCTL_SKSTAT] & 0x03) ? (u64)POKEY_POT_SLOW_CYCLES_PER_COUNT : 0ull;
}

static u8 Pokey_PotScanTerminalCount(_6502_Context_t *pContext)
{
	return Pokey_PotScanFastEnabled(pContext) ? POKEY_POT_FAST_MAX : POKEY_POT_SLOW_MAX;
}

static void Pokey_PotRefreshReadRegisters(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cTerminal;
	u8 cCount;
	u8 cAllPot;
	u32 i;

	if(!pIoData || !pIoData->cPotScanActive)
	{
		return;
	}

	cCount = pIoData->cPotScanCounter;
	cTerminal =
		(pIoData->llPotScanTerminalCycle != CYCLE_NEVER)
			? cCount
			: Pokey_PotScanTerminalCount(pContext);
	cAllPot = 0xff;

	for(i = 0; i < 8; i++)
	{
		u8 cRawTarget = pIoData->aPotValues[i];
		u8 cTarget = cRawTarget;
		u8 cSaturates;

		if(cTarget > cTerminal)
		{
			cTarget = cTerminal;
		}

		cSaturates = (cRawTarget >= cTerminal) ? 1 : 0;
		if(!pIoData->aPotLatched[i] && !cSaturates && cCount >= cTarget)
		{
			pIoData->aPotLatched[i] = 1;
		}

		if(pIoData->aPotLatched[i])
		{
			RAM[(IO_AUDF1_POT0 + i) & 0xffff] = cTarget;
			cAllPot &= (u8)~(1u << i);
		}
		else
		{
			RAM[(IO_AUDF1_POT0 + i) & 0xffff] = cCount;
		}
	}

	RAM[IO_AUDCTL_ALLPOT] = cAllPot;
}

static void Pokey_PotFinishScan(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cFinalValue;
	u32 i;

	if(!pIoData)
	{
		return;
	}

	cFinalValue = pIoData->cPotScanCounter;
	for(i = 0; i < 8; i++)
	{
		if(!pIoData->aPotLatched[i])
		{
			RAM[(IO_AUDF1_POT0 + i) & 0xffff] = cFinalValue;
		}
	}

	pIoData->cPotScanActive = 0;
	pIoData->llPotScanTerminalCycle = CYCLE_NEVER;
	RAM[IO_AUDCTL_ALLPOT] = 0x00;
}

static void Pokey_PotPrepareSkctlWrite(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(!pIoData || !pIoData->cPotScanActive)
	{
		return;
	}

	Pokey_PotUpdate(pContext);
	if(pIoData->cPotScanActive)
	{
		pIoData->llPotScanLastCycle = pContext->llCycleCounter;
	}
}

void Pokey_PotStartScan(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u32 i;

	if(!pIoData)
	{
		return;
	}

	pIoData->cPotScanActive = 1;
	pIoData->llPotScanLastCycle = pContext->llCycleCounter;
	pIoData->llPotScanTerminalCycle = CYCLE_NEVER;
	pIoData->cPotScanCounter = 0;
	memset(pIoData->aPotLatched, 0, sizeof(pIoData->aPotLatched));

	for(i = 0; i < 8; i++)
	{
		RAM[(IO_AUDF1_POT0 + i) & 0xffff] = 0x00;
	}
	RAM[IO_AUDCTL_ALLPOT] = 0xff;
}

void Pokey_PotUpdate(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llNow;

	if(!pIoData || !pIoData->cPotScanActive)
	{
		return;
	}

	llNow = pContext->llCycleCounter;
	if(llNow < pIoData->llPotScanLastCycle)
	{
		pIoData->llPotScanLastCycle = llNow;
	}

	if(pIoData->llPotScanTerminalCycle == CYCLE_NEVER)
	{
		u64 llStepCycles = Pokey_PotScanStepCycles(pContext);

		if(llStepCycles > 0)
		{
			u8 cTerminal = Pokey_PotScanTerminalCount(pContext);
			u64 llElapsed = llNow - pIoData->llPotScanLastCycle;
			u64 llSteps = llElapsed / llStepCycles;
			u32 lStepsToTerminal = (u32)cTerminal - (u32)pIoData->cPotScanCounter;

			if(llSteps > 0)
			{
				if(llSteps >= (u64)lStepsToTerminal)
				{
					pIoData->cPotScanCounter = cTerminal;
					pIoData->llPotScanLastCycle += (u64)lStepsToTerminal * llStepCycles;
					pIoData->llPotScanTerminalCycle = pIoData->llPotScanLastCycle;
				}
				else
				{
					pIoData->cPotScanCounter =
						(u8)((u32)pIoData->cPotScanCounter + (u32)llSteps);
					pIoData->llPotScanLastCycle += llSteps * llStepCycles;
				}
			}
		}
	}

	Pokey_PotRefreshReadRegisters(pContext);

	if(pIoData->llPotScanTerminalCycle != CYCLE_NEVER &&
	   llNow > pIoData->llPotScanTerminalCycle)
	{
		Pokey_PotFinishScan(pContext);
	}
}

/* $D200 AUDF1/POT0 */
u8 *Pokey_AUDF1_POT0(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDF1_POT0] = *pValue;
		{
			PokeyState_t *pPokey = Pokey_GetState(pContext);
			if(pPokey)
			{
				pPokey->aChannels[0].audf = *pValue;
			}
		}
		Pokey_ArmInactiveTimers(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDF1: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDF1_POT0];
}

/* $D201 AUDC1/POT1 */
u8 *Pokey_AUDC1_POT1(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDC1_POT1] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDC1: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDC1_POT1];
}

/* $D202 AUDF2/POT2 */
u8 *Pokey_AUDF2_POT2(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDF2_POT2] = *pValue;
		{
			PokeyState_t *pPokey = Pokey_GetState(pContext);
			if(pPokey)
			{
				pPokey->aChannels[1].audf = *pValue;
			}
		}
		Pokey_ArmInactiveTimers(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDF2: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDF2_POT2];
}

/* $D203 AUDC2/POT3 */
u8 *Pokey_AUDC2_POT3(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDC2_POT3] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDC2: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDC2_POT3];
}

/* $D204 AUDF3/POT4 */
u8 *Pokey_AUDF3_POT4(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDF3_POT4] = *pValue;
		{
			PokeyState_t *pPokey = Pokey_GetState(pContext);
			if(pPokey)
			{
				pPokey->aChannels[2].audf = *pValue;
			}
		}
		Pokey_ArmInactiveTimers(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDF3: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDF3_POT4];
}

/* $D205 AUDC3/POT5 */
u8 *Pokey_AUDC3_POT5(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDC3_POT5] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDC3: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDC3_POT5];
}

/* $D206 AUDF4/POT6 */
u8 *Pokey_AUDF4_POT6(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDF4_POT6] = *pValue;
		{
			PokeyState_t *pPokey = Pokey_GetState(pContext);
			if(pPokey)
			{
				pPokey->aChannels[3].audf = *pValue;
			}
		}
		Pokey_ArmInactiveTimers(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDF4: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDF4_POT6];
}

/* $D207 AUDC4/POT7 */
u8 *Pokey_AUDC4_POT7(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDC4_POT7] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDC4: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDC4_POT7];
}

/* $D208 AUDCTL/ALLPOT */
u8 *Pokey_AUDCTL_ALLPOT(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_AUDCTL_ALLPOT] = *pValue;
		{
			PokeyState_t *pPokey = Pokey_GetState(pContext);
			if(pPokey)
			{
				pPokey->audctl = *pValue;
				PokeyAudio_RecomputeClocks(pPokey->aChannels, pPokey->audctl);
			}
		}
		Pokey_ArmInactiveTimers(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" AUDCTL: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[IO_AUDCTL_ALLPOT];
}

/* $D209 STIMER/KBCODE */
u8 *Pokey_STIMER_KBCODE(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		IoData_t *pIoData = (IoData_t *)pContext->pIoData;
		u64 llNow;
		u64 period;

		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_STIMER_KBCODE] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" STIMER: %02X\n", *pValue);
#endif

		/* STIMER resets all audio channel dividers to their AUDF values. */
		{
			PokeyState_t *pPokey = Pokey_GetState(pContext);
			if(pPokey)
			{
				u32 i;
				for(i = 0; i < 4; i++)
				{
					pPokey->aChannels[i].clk_acc_cycles = 0;
				}

				if(pPokey->audctl & 0x10)
				{
					u32 p12 = (((u32)pPokey->aChannels[1].audf) << 8) | (u32)pPokey->aChannels[0].audf;
					pPokey->aChannels[1].counter = (pPokey->audctl & 0x40) ? (p12 + 7u) : (p12 + 1u);
				}
				else
				{
					pPokey->aChannels[0].counter = (pPokey->audctl & 0x40) ? ((u32)pPokey->aChannels[0].audf + 4u) : ((u32)pPokey->aChannels[0].audf + 1u);
					pPokey->aChannels[1].counter = (u32)pPokey->aChannels[1].audf + 1u;
				}
				if(pPokey->audctl & 0x08)
				{
					u32 p34 = (((u32)pPokey->aChannels[3].audf) << 8) | (u32)pPokey->aChannels[2].audf;
					pPokey->aChannels[3].counter = (pPokey->audctl & 0x20) ? (p34 + 7u) : (p34 + 1u);
				}
				else
				{
					pPokey->aChannels[2].counter = (pPokey->audctl & 0x20) ? ((u32)pPokey->aChannels[2].audf + 4u) : ((u32)pPokey->aChannels[2].audf + 1u);
					pPokey->aChannels[3].counter = (u32)pPokey->aChannels[3].audf + 1u;
				}
			}
		}

		llNow = PokeyMasterReferenceCycle(pContext);

		period = Pokey_TimerPeriodCpuCycles(pContext, 1);
		pIoData->llTimer1Cycle = period ? (llNow + period) : CYCLE_NEVER;

		period = Pokey_TimerPeriodCpuCycles(pContext, 2);
		pIoData->llTimer2Cycle = period ? (llNow + period) : CYCLE_NEVER;

		period = Pokey_TimerPeriodCpuCycles(pContext, 4);
		pIoData->llTimer4Cycle = period ? (llNow + period) : CYCLE_NEVER;

		AtariIoCycleTimedEventUpdate(pContext);
	}

	return &RAM[IO_STIMER_KBCODE];
}

/* $D20A SKREST/RANDOM */
u8 *Pokey_SKREST_RANDOM(_6502_Context_t *pContext, u8 *pValue)
{
	PokeyState_t *pPokey = Pokey_GetState(pContext);

	Pokey_Sync(pContext, pContext->llCycleCounter);

	if(pValue)
	{
		SRAM[IO_SKREST_RANDOM] = *pValue;
		/* SKRES resets the frame error and overrun bits of SKSTAT
		   (AHRM 14.4). */
		RAM[IO_SKCTL_SKSTAT] |= 0xe0;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SKREST: %02X\n", *pValue);
#endif
	}

	/* RANDOM shows eight bits of the 17-bit polynomial counter, or of the
	   9-bit one while AUDCTL bit 7 is set (AHRM 14.4). */
	if(pPokey)
	{
		RAM[IO_SKREST_RANDOM] = (SRAM[IO_AUDCTL_ALLPOT] & 0x80)
									? (u8)(pPokey->lfsr9 >> 1)
									: (u8)pPokey->lfsr17;
	}

	return &RAM[IO_SKREST_RANDOM];
}

/* $D20B POTGO */
u8 *Pokey_POTGO(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		SRAM[IO_POTGO] = *pValue;
		Pokey_PotStartScan(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" POTGO: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_POTGO];
}

static u8 aSioBuffer[1024];
static u16 cSioOutIndex = 0;
static u16 sSioInIndex = 0;
static u16 sSioInSize = 0;
static u64 llSioInNextCycle = CYCLE_NEVER;

/* SIO data phase state (for WRITE/PUT/VERIFY commands) */
#define SIO_DATA_OFFSET 32
static u8 cSioOutPhase = 0;
static u16 sSioDataIndex = 0;
static u8 cSioPendingCmd = 0;
static u16 sSioPendingSector = 0;
static u16 sSioPendingBytes = 0;

/* The emulated drive answers as D1: while a disk image is loaded. */
#define SIO_DEVICE_D1 0x31

static u8 AtariIo_SioChecksum(u8 *pBuffer, u32 lSize)
{
	u8 cChecksum = 0;

	while(lSize--)
	{
		cChecksum += (((u16)cChecksum + (u16)*pBuffer) >> 8) + *pBuffer;

		pBuffer++;
	}

	return cChecksum;
}

static u8 Pokey_SioDiskPresent(IoData_t *pIoData)
{
	return (u8)(pIoData->pDisk1 != NULL && pIoData->lDiskSize > 16);
}

/* The drive sends the queued response bytes one by one; see
   Pokey_SerialInputSync(). */
static void Pokey_SioQueueSerinResponse(_6502_Context_t *pContext, u16 size)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	sSioInSize = size;
	sSioInIndex = 0;
	llSioInNextCycle = PokeyMasterReferenceCycle(pContext) + SERIAL_INPUT_FIRST_DATA_READY_CYCLES;
	pIoData->llSerialInputDataReadyCycle = llSioInNextCycle;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Shift in every response byte whose time has come. Each byte is copied into
   SERIN and raises the serial input IRQ; a byte that arrives while that IRQ is
   still pending sets the overrun bit, SKSTAT bit 5 (AHRM 5.6). The drive
   paces the bytes itself, independent of when the CPU reads SERIN. */
void Pokey_SerialInputSync(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llNow = PokeyMasterReferenceCycle(pContext);

	while(sSioInSize > 0 && llSioInNextCycle <= llNow)
	{
		if((SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_INPUT_DATA_READY) &&
		   !(RAM[IO_IRQEN_IRQST] & IRQ_SERIAL_INPUT_DATA_READY))
		{
			RAM[IO_SKCTL_SKSTAT] &= (u8)~0x20;
		}

		RAM[IO_SEROUT_SERIN] = aSioBuffer[sSioInIndex++];
		sSioInSize--;
#ifdef VERBOSE_SIO
		printf("             [%16llu] SERIN ", pContext->llCycleCounter);
		printf("(%02X, %d bytes left)!\n", RAM[IO_SEROUT_SERIN], sSioInSize);
#endif
		Pokey_RaiseIrq(pContext, IRQ_SERIAL_INPUT_DATA_READY);

		/* After the ACK the drive executes the command before it sends the
		   result byte, at least 250 us later (AHRM 9.1). */
		if(sSioInSize == 0)
		{
			llSioInNextCycle = CYCLE_NEVER;
		}
		else if(sSioInIndex == 1)
		{
			llSioInNextCycle += SERIAL_INPUT_FIRST_DATA_READY_CYCLES;
		}
		else
		{
			llSioInNextCycle += SERIAL_INPUT_DATA_READY_CYCLES;
		}
	}

	pIoData->llSerialInputDataReadyCycle = llSioInNextCycle;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Serial output bit time: the output clock toggles on each underflow of its
   timer, so one bit takes two timer periods (AHRM 5.6, Table 10). Without an
   internal clock, assume a 19200 baud byte. */
static u64 Pokey_SerialOutputBitCycles(_6502_Context_t *pContext)
{
	u8 cClockMode = (u8)((SRAM[IO_SKCTL_SKSTAT] >> 4) & 0x07);
	u64 llPeriod = 0;

	if(cClockMode >= 6)
	{
		llPeriod = Pokey_TimerPeriodCpuCycles(pContext, 2);
	}
	else if(cClockMode >= 2)
	{
		llPeriod = Pokey_TimerPeriodCpuCycles(pContext, 4);
	}

	return llPeriod ? 2 * llPeriod : SERIAL_OUTPUT_DATA_NEEDED_CYCLES / 10;
}

/* A SEROUT write queues a byte. The shift register loads it one bit cell
   later when idle, or when the byte being shifted out ends. The load raises
   serial output needed (IRQ bit 4), and ten bits later the output is idle
   (IRQST bit 3) unless another byte follows. A second write before the load
   replaces the queued byte (AHRM 5.6). */
static void Pokey_SerialOutputWrite(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llNow = PokeyMasterReferenceCycle(pContext);
	u64 llBit = Pokey_SerialOutputBitCycles(pContext);
	u64 llLoad;

	Pokey_SetSerialOutputIdle(pContext, 0);

	if(pIoData->llSerialOutputNeedDataCycle != CYCLE_NEVER)
	{
		return;
	}

	if(pIoData->llSerialOutputTransmissionDoneCycle != CYCLE_NEVER &&
	   pIoData->llSerialOutputTransmissionDoneCycle > llNow)
	{
		llLoad = pIoData->llSerialOutputTransmissionDoneCycle;
	}
	else
	{
		llLoad = llNow + llBit;
	}

	pIoData->llSerialOutputNeedDataCycle = llLoad;
	pIoData->llSerialOutputTransmissionDoneCycle = llLoad + 10 * llBit;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Initialization mode resets the serial port state machines and drops a
   queued SEROUT byte (AHRM 5.6); the emulated drive starts over as well. */
static void Pokey_SerialReset(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	cSioOutIndex = 0;
	cSioOutPhase = 0;
	sSioDataIndex = 0;
	sSioInSize = 0;
	sSioInIndex = 0;
	llSioInNextCycle = CYCLE_NEVER;

	pIoData->llSerialInputDataReadyCycle = CYCLE_NEVER;
	pIoData->llSerialOutputNeedDataCycle = CYCLE_NEVER;
	pIoData->llSerialOutputTransmissionDoneCycle = CYCLE_NEVER;
	Pokey_SetSerialOutputIdle(pContext, 1);
	AtariIoCycleTimedEventUpdate(pContext);
}

static void Pokey_SioSectorBytesAndOffset(u16 sSectorIndex, u16 sSectorSize,
										  u16 *pBytesToRead, u32 *pOffset)
{
	if(sSectorIndex < 4)
	{
		*pBytesToRead = 128;
		*pOffset = (u32)(sSectorIndex - 1) * 128;
	}
	else
	{
		*pBytesToRead = sSectorSize;
		*pOffset = (u32)(sSectorIndex - 4) * sSectorSize + 128 * 3;
	}
}

static void Pokey_SioNak(_6502_Context_t *pContext)
{
	aSioBuffer[0] = 'N';
	Pokey_SioQueueSerinResponse(pContext, 1);
}

/* Send ACK, Complete and a data frame of sSize bytes from aSioBuffer + 2. */
static void Pokey_SioAckData(_6502_Context_t *pContext, u16 sSize)
{
	aSioBuffer[0] = 'A';
	aSioBuffer[1] = 'C';
	aSioBuffer[sSize + 2] = AtariIo_SioChecksum(aSioBuffer + 2, sSize);
	Pokey_SioQueueSerinResponse(pContext, sSize + 3);
}

/* Execute a valid command frame for D1: from aSioBuffer. */
static void Pokey_SioDiskCommand(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u16 sSectorIndex = (u16)(aSioBuffer[2] + (aSioBuffer[3] << 8));
	u16 sSectorSize = ((AtrHeader_t *)pIoData->pDisk1)->sSectorSize;
	u16 sBytesToRead;
	u32 lOffset;
	char aCaption[100];

#ifdef VERBOSE_SIO
	{
		u32 lIndex;
		printf("SIO data send (checksum calculated: %02X): ",
			   AtariIo_SioChecksum(aSioBuffer, 4));

		for(lIndex = 0; lIndex < 5; lIndex++)
		{
			printf("%02X ", aSioBuffer[lIndex]);
		}

		printf("\n");
	}
#endif
	switch(aSioBuffer[1])
	{
	case 0x52: /* READ SECTOR */
		sprintf(aCaption, APPLICATION_CAPTION "  [%d]", sSectorIndex);
		SDL_SetWindowTitle(g_pSdlWindow, aCaption);
#ifdef VERBOSE_SIO
		printf("SIO read sector %d\n", sSectorIndex);
#endif
		if(sSectorIndex == 0)
		{
			Pokey_SioNak(pContext);
			break;
		}

		Pokey_SioSectorBytesAndOffset(sSectorIndex, sSectorSize, &sBytesToRead, &lOffset);
		if(lOffset + 16 >= pIoData->lDiskSize)
		{
#ifdef VERBOSE_SIO
			printf("Not accepted (sector %d, offset = %lu, disk size = %lu!\n",
				   sSectorIndex, lOffset, pIoData->lDiskSize);
#endif
			Pokey_SioNak(pContext);
			break;
		}

		memcpy(aSioBuffer + 2, pIoData->pDisk1 + 16 + lOffset, sBytesToRead);
		Pokey_SioAckData(pContext, sBytesToRead);
		break;

	case 0x53: /* STATUS */
		SDL_SetWindowTitle(g_pSdlWindow, APPLICATION_CAPTION "  [-]");
#ifdef VERBOSE_SIO
		printf("SIO get status\n");
#endif
		/* Drive status (motor running, density), inverted FDC status
		   ($FF = no error), format timeout and an unused byte
		   (AHRM 10.2, Table 44). */
		aSioBuffer[2] = 0x10;
		if(sSectorSize == 256)
		{
			aSioBuffer[2] |= 0x20;
		}
		else if((pIoData->lDiskSize - 16) / 128 == 1040)
		{
			aSioBuffer[2] |= 0x80;
		}
		aSioBuffer[3] = 0xff;
		aSioBuffer[4] = 0xe0;
		aSioBuffer[5] = 0x00;
		Pokey_SioAckData(pContext, 4);
		break;

	case 0x57: /* WRITE SECTOR */
	case 0x50: /* PUT SECTOR */
	case 0x56: /* VERIFY SECTOR */
#ifdef VERBOSE_SIO
		printf("SIO %s sector %d\n",
			   aSioBuffer[1] == 0x57 ? "write" : aSioBuffer[1] == 0x50 ? "put"
																	   : "verify",
			   sSectorIndex);
#endif
		if(sSectorIndex == 0)
		{
			Pokey_SioNak(pContext);
			break;
		}

		Pokey_SioSectorBytesAndOffset(sSectorIndex, sSectorSize, &sBytesToRead, &lOffset);
		if(lOffset + 16 >= pIoData->lDiskSize)
		{
			Pokey_SioNak(pContext);
			break;
		}

		/* Enter data phase: ACK command, wait for data frame */
		cSioOutPhase = 1;
		sSioDataIndex = 0;
		cSioPendingCmd = aSioBuffer[1];
		sSioPendingSector = sSectorIndex;
		sSioPendingBytes = sBytesToRead;

		aSioBuffer[0] = 'A';
		Pokey_SioQueueSerinResponse(pContext, 1);
		break;

	case 0x21: /* FORMAT */
#ifdef VERBOSE_SIO
		printf("SIO format\n");
#endif
		/* Format clears every sector and returns a sector-sized list of bad
		   sectors ended by $FFFF; here the list is empty (AHRM 10.2). */
		memset(pIoData->pDisk1 + 16, 0, pIoData->lDiskSize - 16);
		sBytesToRead = (sSectorSize == 256) ? 256 : 128;
		memset(aSioBuffer + 2, 0xff, sBytesToRead);
		Pokey_SioAckData(pContext, sBytesToRead);
		break;

	case 0x55: /* MOTOR ON */
#ifdef VERBOSE_SIO
		printf("SIO motor on\n");
#endif
		aSioBuffer[0] = 'A';
		aSioBuffer[1] = 'C';
		Pokey_SioQueueSerinResponse(pContext, 2);
		break;

	default:
		/* A drive NAKs commands it does not support (AHRM 9.1). */
		printf("Unsupported SIO command $%02X!\n", aSioBuffer[1]);
		Pokey_SioNak(pContext);
		break;
	}
}

/* $D20D SEROUT/SERIN */
u8 *Pokey_SEROUT_SERIN(_6502_Context_t *pContext, u8 *pValue)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	Pokey_Sync(pContext, pContext->llCycleCounter);

	/* Reading SERIN has no side effects (AHRM 5.6). */
	if(!pValue)
	{
		Pokey_SerialInputSync(pContext);
		return &RAM[IO_SEROUT_SERIN];
	}

#ifdef VERBOSE_SIO
	printf("             [%16llu] SEROUT ", pContext->llCycleCounter);
	printf("(%02X)!\n", *pValue);
#endif
	Pokey_SerialOutputWrite(pContext);

	/* --- Data phase (WRITE/PUT/VERIFY) --- */
	if(cSioOutPhase == 1)
	{
		u16 expected;

		aSioBuffer[SIO_DATA_OFFSET + sSioDataIndex] = *pValue;
		sSioDataIndex++;

		expected = sSioPendingBytes + 1; /* data + checksum */
		if(sSioDataIndex == expected)
		{
			u16 sSectorSize = ((AtrHeader_t *)pIoData->pDisk1)->sSectorSize;
			u16 sBytesToRead;
			u32 lOffset;
			u8 provided = aSioBuffer[SIO_DATA_OFFSET + sSioPendingBytes];
			u8 calculated = AtariIo_SioChecksum(&aSioBuffer[SIO_DATA_OFFSET], sSioPendingBytes);

			Pokey_SioSectorBytesAndOffset(sSioPendingSector, sSectorSize, &sBytesToRead, &lOffset);

			if(calculated != provided || !Pokey_SioDiskPresent(pIoData) ||
			   sSioPendingSector == 0 || lOffset + 16 >= pIoData->lDiskSize ||
			   sBytesToRead != sSioPendingBytes)
			{
				Pokey_SioNak(pContext);
			}
			else if(cSioPendingCmd == 0x56) /* VERIFY */
			{
				u32 vi;
				u8 ok = 1;

				for(vi = 0; vi < sBytesToRead; vi++)
				{
					if(pIoData->pDisk1[16 + lOffset + vi] != aSioBuffer[SIO_DATA_OFFSET + vi])
					{
						ok = 0;
						break;
					}
				}
				aSioBuffer[0] = 'A';
				aSioBuffer[1] = ok ? 'C' : 'E';
				Pokey_SioQueueSerinResponse(pContext, 2);
			}
			else /* WRITE / PUT */
			{
				memcpy(pIoData->pDisk1 + 16 + lOffset,
					   &aSioBuffer[SIO_DATA_OFFSET], sBytesToRead);
				aSioBuffer[0] = 'A';
				aSioBuffer[1] = 'C';
				Pokey_SioQueueSerinResponse(pContext, 2);
			}

			/* Reset data phase state */
			cSioOutPhase = 0;
			sSioDataIndex = 0;
			cSioPendingCmd = 0;
			sSioPendingSector = 0;
			sSioPendingBytes = 0;
			cSioOutIndex = 0;
		}

		return &RAM[IO_SEROUT_SERIN];
	}

	/* --- Command phase --- */
	if(cSioOutIndex == 0 && *pValue > 0 && *pValue < 255)
	{
		aSioBuffer[cSioOutIndex++] = *pValue;
	}
	else if(cSioOutIndex > 0)
	{
		aSioBuffer[cSioOutIndex++] = *pValue;

		if(cSioOutIndex == 5)
		{
			cSioOutIndex = 0;

			/* Devices ignore frames for other device IDs and frames with a
			   bad checksum; the OS then times out (AHRM 9.1). */
			if(aSioBuffer[0] == SIO_DEVICE_D1 && Pokey_SioDiskPresent(pIoData) &&
			   AtariIo_SioChecksum(aSioBuffer, 4) == aSioBuffer[4])
			{
				Pokey_SioDiskCommand(pContext);
			}
#ifdef VERBOSE_SIO
			else
			{
				u32 lIndex;

				printf("Ignored SIO frame (checksum expected %02X): ",
					   AtariIo_SioChecksum(aSioBuffer, 4));

				for(lIndex = 0; lIndex < 5; lIndex++)
				{
					printf("%02X ", aSioBuffer[lIndex]);
				}

				printf("\n");
			}
#endif
		}
	}

	return &RAM[IO_SEROUT_SERIN];
}

/* $D20E IRQEN/IRQST */
u8 *Pokey_IRQEN_IRQST(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
#ifdef VERBOSE_IRQ
		printf("$%04X: IRQEN [%16llu] ", pContext->tCpu.pc, pContext->llCycleCounter);

		if((SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE) !=
		   (*pValue & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE))
		{
			if(*pValue & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE)
			{
				printf("(SERIAL_OUTPUT_TRANSMISSION_DONE enabled) ");
			}
			else
				printf("(SERIAL_OUTPUT_TRANSMISSION_DONE disabled) ");
		}

		if((SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_OUTPUT_DATA_NEEDED) !=
		   (*pValue & IRQ_SERIAL_OUTPUT_DATA_NEEDED))
		{
			if(*pValue & IRQ_SERIAL_OUTPUT_DATA_NEEDED)
			{
				printf("(SERIAL_OUTPUT_DATA_NEEDED enabled) ");
			}
			else
				printf("(SERIAL_OUTPUT_DATA_NEEDED disabled) ");
		}

		if((SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_INPUT_DATA_READY) !=
		   (*pValue & IRQ_SERIAL_INPUT_DATA_READY))
		{
			if(*pValue & IRQ_SERIAL_INPUT_DATA_READY)
			{
				printf("(SERIAL_INPUT_DATA_READY enabled) ");
			}
			else
				printf("(SERIAL_INPUT_DATA_READY disabled) ");
		}

		if((SRAM[IO_IRQEN_IRQST] & IRQ_OTHER_KEY_PRESSED) !=
		   (*pValue & IRQ_OTHER_KEY_PRESSED))
		{
			if(*pValue & IRQ_OTHER_KEY_PRESSED)
			{
				printf("(OTHER_KEY_PRESSED enabled) ");
			}
			else
				printf("(OTHER_KEY_PRESSED disabled) ");
		}

		if((SRAM[IO_IRQEN_IRQST] & IRQ_BREAK_KEY_PRESSED) !=
		   (*pValue & IRQ_BREAK_KEY_PRESSED))
		{
			if(*pValue & IRQ_BREAK_KEY_PRESSED)
			{
				printf("(BREAK_KEY_PRESSED enabled) ");
			}
			else
				printf("(BREAK_KEY_PRESSED disabled) ");
		}

		printf("\n");
#endif
		/* Bytes that arrived before the write see the old IRQEN. */
		Pokey_SerialInputSync(pContext);

		/* Disabling a source resets its latched status bit; bit 3 is not
		   latched and ignores IRQEN (AHRM 14.4). */
		SRAM[IO_IRQEN_IRQST] = *pValue;
		RAM[IO_IRQEN_IRQST] |= (u8)~*pValue & (u8)~IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE;
		Pokey_UpdateIrqLine(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" IRQEN: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_IRQEN_IRQST];
}

/* $D20F SKCTL/SKSTAT */
u8 *Pokey_SKCTL_SKSTAT(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		Pokey_PotPrepareSkctlWrite(pContext);
		SRAM[IO_SKCTL_SKSTAT] = *pValue;
		if((*pValue & 0x03) == 0)
		{
			Pokey_SerialReset(pContext);
		}
		Pokey_ArmInactiveTimers(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SKCTL: %02X\n", *pValue);
#endif
	}
	else
	{
		Pokey_Sync(pContext, pContext->llCycleCounter);
		Pokey_SerialInputSync(pContext);
	}

	return &RAM[IO_SKCTL_SKSTAT];
}

void Pokey_UpdateIrqLine(_6502_Context_t *pContext)
{
	pContext->cIrqPendingFlag = ((u8)~RAM[IO_IRQEN_IRQST] & SRAM[IO_IRQEN_IRQST]) != 0;
}

/* Events of a disabled source are lost (AHRM 5.7). */
void Pokey_RaiseIrq(_6502_Context_t *pContext, u8 cMask)
{
	if(SRAM[IO_IRQEN_IRQST] & cMask)
	{
		RAM[IO_IRQEN_IRQST] &= (u8)~cMask;
	}

	Pokey_UpdateIrqLine(pContext);
}

/* IRQST bit 3 reads 0 while the serial output shift register is idle and
   requests an IRQ whenever IRQEN bit 3 is set (AHRM 14.4). */
void Pokey_SetSerialOutputIdle(_6502_Context_t *pContext, u8 bIdle)
{
	if(bIdle)
	{
		RAM[IO_IRQEN_IRQST] &= (u8)~IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE;
	}
	else
	{
		RAM[IO_IRQEN_IRQST] |= IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE;
	}

	Pokey_UpdateIrqLine(pContext);
}
