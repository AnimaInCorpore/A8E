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
#include "Gtia.h"
#include "Pia.h"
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

/* One audio channel with its countdown timer (AHRM 5.3). */
typedef struct
{
	u64 fire; /* cycle of the next underflow as IRQST shows it, or CYCLE_NEVER */
	u64 reload; /* cycle of the last forced reload (STIMER, two-tone resync) */
	u32 count; /* clock pulses until the underflow, as of the last (re)start; 0 once it is certain */
	u8 output; /* noise/tone flip-flop */
} PokeyChannel_t;

typedef struct
{
	u64 last_cycle; /* timers and audio are up to date to this cycle */
	u64 clock_start; /* SKCTL write that left initialization mode, or CYCLE_NEVER in it */
	PokeyChannel_t aChannels[4];
	u8 aHighPass[2]; /* high-pass flip-flops of channels 1 and 2 */
	u8 receiving; /* the serial input is shifting in a byte */

	u32 sample_rate_hz;
	SDL_AudioSpec have;
	int audio_subsystem_started;
	int audio_opened;

	/* The sample being built: its length in cycles, the cycles covered so far
	   and the levels summed over them. */
	double cycles_per_sample; /* follows the ring fill level */
	double cycles_per_sample_base; /* nominal rate */
	double sample_cycles;
	double sample_pokey;
	double sample_speaker;

	/* AC coupling of the two amplifier stages (AHRM E.3, E.5). */
	double stage1_rate;
	double stage1_level;
	double stage2_rate;
	double stage2_level;

	int16_t aSamples[128]; /* finished samples on their way to the ring */
	u32 sample_count;

	/* Last emitted sample (for underrun hold). */
	int16_t last_sample;

	int16_t *ring;
	u32 ring_size; /* in samples */
	u32 ring_mask; /* ring_size-1 if power-of-two, else 0 */
	u32 ring_read;
	u32 ring_write;
	u32 ring_count;
	u32 target_buffer_samples; /* ideal fill level */
} PokeyState_t;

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

	/* Keep the ring near its target level: up to 2% more or fewer samples. */
	{
		double delta = ((double)pPokey->ring_count - pPokey->target_buffer_samples) / pPokey->target_buffer_samples;

		delta = delta > 1.0 ? 1.0 : delta;
		pPokey->cycles_per_sample = pPokey->cycles_per_sample_base * (1.0 + 0.02 * delta);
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

static PokeyState_t *Pokey_GetState(_6502_Context_t *pContext)
{
	return (PokeyState_t *)((IoData_t *)pContext->pIoData)->pPokey;
}

/********************************************************************
*
*
* Clocks, timers and noise generators
*
*
********************************************************************/

/* Cycles from the clock pulse that makes a timer underflow until IRQST shows
   it. The counter is reloaded one cycle earlier (AHRM 5.2, 5.3). */
#define TIMER_FIRE_DELAY 5

/* A linked high timer underflows three cycles after its low timer. */
#define TIMER_LINK_DELAY 3

/* STIMER reloads the counters three cycles after the write. */
#define STIMER_RELOAD_DELAY 3

/* The polynomial counters shift once per cycle, so their outputs only depend
   on the time since initialization mode ended (AHRM 5.5). RANDOM shows eight
   bits of the 9- or 17-bit counter; the audio circuits see its inverted
   bit 0. */
#define POLY9_PERIOD 511u
#define POLY17_PERIOD 131071u

static u8 m_aRandom9[POLY9_PERIOD];
static u8 m_aRandom17[POLY17_PERIOD];

static const u8 m_aPoly4[15] = {0, 0, 0, 0, 1, 1, 1, 0, 1, 1, 0, 0, 1, 0, 1};

/* The 5-bit pattern of AHRM 5.5 inverted: the audio circuits see a constant 1
   in initialization mode. */
static const u8 m_aPoly5[31] = {
	1, 1, 1, 1, 1, 0, 0, 0, 1, 1, 0, 1, 1, 1, 0, 1,
	0, 1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 0};

static void Pokey_InitRandomTables(void)
{
	u32 l9 = 0x1ff;
	u32 l17 = 0x1ffff;
	u32 i;

	for(i = 0; i < POLY17_PERIOD; i++)
	{
		if(i < POLY9_PERIOD)
		{
			m_aRandom9[i] = (u8)(l9 >> 1);
			l9 = (l9 >> 1) | (((l9 ^ (l9 >> 5)) & 1u) << 8);
		}
		m_aRandom17[i] = (u8)l17;
		l17 = ((l17 >> 1) & 0xff7fu) | ((((l17 >> 8) ^ (l17 >> 13)) & 1u) << 7) | ((l17 & 1u) << 16);
	}
}

/* Shifts of the polynomial counters up to a cycle. The first one shows two
   cycles after the write that ends initialization mode: STA SKCTL + LDA
   RANDOM reads $1F (AHRM 5.5). */
static u64 Pokey_PolyShifts(PokeyState_t *pPokey, u64 llCycle)
{
	if(pPokey->clock_start == CYCLE_NEVER || llCycle <= pPokey->clock_start)
	{
		return 0;
	}

	return llCycle - pPokey->clock_start - 1;
}

static u8 Pokey_Random(_6502_Context_t *pContext, u64 llShifts)
{
	return (SRAM[IO_AUDCTL_ALLPOT] & 0x80)
		? m_aRandom9[llShifts % POLY9_PERIOD]
		: m_aRandom17[llShifts % POLY17_PERIOD];
}

/* AUDCTL bits 4 and 3 link channels 1+2 and 3+4 (index 1 and 3 is high). */
static u8 Pokey_IsLinkedHigh(_6502_Context_t *pContext, u32 lChannel)
{
	u8 cAudctl = SRAM[IO_AUDCTL_ALLPOT];

	return (u8)((lChannel == 1 && (cAudctl & 0x10)) || (lChannel == 3 && (cAudctl & 0x08)));
}

/* Cycles between two pulses of a channel's clock: AUDCTL bits 6 and 5 give
   channels 1 and 3 the machine clock, bit 0 selects 15 or 64 kHz (AHRM 5.4). */
static u32 Pokey_ClockPeriod(_6502_Context_t *pContext, u32 lChannel)
{
	u8 cAudctl = SRAM[IO_AUDCTL_ALLPOT];

	if((lChannel == 0 && (cAudctl & 0x40)) || (lChannel == 2 && (cAudctl & 0x20)))
	{
		return 1;
	}

	return (cAudctl & 0x01) ? CYCLES_PER_LINE : 28;
}

/* First pulse of a clock at or after llCycle. The 64 and 15 kHz clocks are
   free-running: only initialization mode stops and resets them, and they pulse
   19 and 78 cycles after it ends (AHRM 5.2). */
static u64 Pokey_NextClockPulse(PokeyState_t *pPokey, u32 lPeriod, u64 llCycle)
{
	u64 llFirst;

	if(lPeriod == 1)
	{
		return llCycle;
	}
	if(pPokey->clock_start == CYCLE_NEVER)
	{
		return CYCLE_NEVER;
	}

	llFirst = pPokey->clock_start + (lPeriod == 28 ? 19 : 78);
	if(llCycle <= llFirst)
	{
		return llFirst;
	}

	return llFirst + (llCycle - llFirst + lPeriod - 1) / lPeriod * lPeriod;
}

/* Asynchronous receive mode (SKCTL bit 4) holds timers 3 and 4 in reset until
   a start bit arrives (AHRM 5.6). */
static u8 Pokey_IsHeldInReset(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel)
{
	return (u8)(lChannel >= 2 && (SRAM[IO_SKCTL_SKSTAT] & 0x10) && !pPokey->receiving);
}

/* Let a counter run on from llCycle with its `count` pulses to go. A linked
   high timer has no clock of its own: its low timer counts it down. */
static void Pokey_StartTimer(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel, u64 llCycle)
{
	PokeyChannel_t *pChannel = &pPokey->aChannels[lChannel];
	u32 lPeriod = Pokey_ClockPeriod(pContext, lChannel);
	u64 llPulse = Pokey_NextClockPulse(pPokey, lPeriod, llCycle);

	if(llPulse == CYCLE_NEVER || Pokey_IsLinkedHigh(pContext, lChannel) ||
	   Pokey_IsHeldInReset(pContext, pPokey, lChannel))
	{
		pChannel->fire = CYCLE_NEVER;
		return;
	}

	pChannel->fire = llPulse + (u64)(pChannel->count - 1) * lPeriod + TIMER_FIRE_DELAY;
}

/* AUDF = N counts N + 1 pulses; it is read only here (AHRM 5.3). */
static void Pokey_ReloadTimer(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel, u64 llCycle)
{
	pPokey->aChannels[lChannel].count = SRAM[IO_AUDF1_POT0 + 2 * lChannel] + 1u;
	Pokey_StartTimer(pContext, pPokey, lChannel, llCycle);
}

/* STIMER and the two-tone resync reload a counter without firing it, but come
   too late for an underflow that shows by the reload cycle (AHRM 5.3, 5.6). */
static void Pokey_ForceReload(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel, u64 llCycle)
{
	PokeyChannel_t *pChannel = &pPokey->aChannels[lChannel];

	pChannel->reload = llCycle;
	if(pChannel->fire == CYCLE_NEVER || pChannel->fire > llCycle)
	{
		Pokey_ReloadTimer(pContext, pPokey, lChannel, llCycle);
	}
}

/* AUDCTL and SKCTL switch the clocks under the running counters. Take the
   pulses still to go before the change... */
static void Pokey_StopTimers(_6502_Context_t *pContext, PokeyState_t *pPokey, u64 llCycle)
{
	u32 i;

	for(i = 0; i < 4; i++)
	{
		PokeyChannel_t *pChannel = &pPokey->aChannels[i];
		u32 lPeriod = Pokey_ClockPeriod(pContext, i);
		u64 llLastPulse = pChannel->fire - TIMER_FIRE_DELAY;

		if(pChannel->fire == CYCLE_NEVER || pChannel->count == 0)
		{
			continue;
		}

		pChannel->count = llLastPulse > llCycle
			? (u32)((llLastPulse - Pokey_NextClockPulse(pPokey, lPeriod, llCycle + 1)) / lPeriod) + 1
			: 0;
	}
}

/* ...and count them with the new clock after it. */
static void Pokey_RestartTimers(_6502_Context_t *pContext, PokeyState_t *pPokey, u64 llCycle)
{
	u32 i;

	for(i = 0; i < 4; i++)
	{
		if(pPokey->aChannels[i].count != 0)
		{
			Pokey_StartTimer(pContext, pPokey, i, llCycle + 1);
		}
	}
}

/* A timer pulse clocks the noise/tone flip-flop (AHRM 5.3, Table 8). It does
   so in volume-only mode as well, where the output just is not used. The noise
   reaches channels 1 to 4 one clock apart (AHRM 5.5). */
static void Pokey_ClockOutput(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel, u64 llCycle)
{
	PokeyChannel_t *pChannel = &pPokey->aChannels[lChannel];
	u8 cAudc = SRAM[IO_AUDC1_POT1 + 2 * lChannel];
	u64 llShifts = Pokey_PolyShifts(pPokey, llCycle);

	llShifts = llShifts > lChannel ? llShifts - lChannel : 0;

	if((cAudc & 0x80) || m_aPoly5[llShifts % 31])
	{
		if(cAudc & 0x20)
		{
			pChannel->output ^= 1;
		}
		else if(cAudc & 0x40)
		{
			pChannel->output = m_aPoly4[llShifts % 15];
		}
		else
			pChannel->output = (u8)(~Pokey_Random(pContext, llShifts) & 1);
	}

	/* Channels 3 and 4 clock the high-pass flip-flops of 1 and 2. */
	if((lChannel == 2 && (SRAM[IO_AUDCTL_ALLPOT] & 0x04)) || (lChannel == 3 && (SRAM[IO_AUDCTL_ALLPOT] & 0x02)))
	{
		pPokey->aHighPass[lChannel - 2] = pPokey->aChannels[lChannel - 2].output;
	}
}

static void Pokey_FireTimer(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel, u64 llCycle)
{
	static const u8 aIrqs[4] = {IRQ_TIMER_1, IRQ_TIMER_2, 0, IRQ_TIMER_4};
	PokeyChannel_t *pChannel = &pPokey->aChannels[lChannel];
	u8 cSkctl = SRAM[IO_SKCTL_SKSTAT];
	u8 bForced = (u8)(pChannel->reload >= llCycle);
	u64 llReload = bForced ? pChannel->reload : llCycle - 1;

	if(!bForced && lChannel < 3 && Pokey_IsLinkedHigh(pContext, lChannel + 1))
	{
		/* A linked low timer is not reloaded; it wraps around and counts the
		   high timer down, which then reloads both (AHRM 5.3). */
		pChannel->count = 256;
		Pokey_StartTimer(pContext, pPokey, lChannel, llCycle - TIMER_FIRE_DELAY + 1);
		if(pChannel[1].count != 0 && --pChannel[1].count == 0)
		{
			pChannel[1].fire = llCycle + TIMER_LINK_DELAY;
		}
	}
	else
		Pokey_ReloadTimer(pContext, pPokey, lChannel, llReload);

	if(Pokey_IsLinkedHigh(pContext, lChannel))
	{
		Pokey_ReloadTimer(pContext, pPokey, lChannel - 1, llReload);
	}

	Pokey_ClockOutput(pContext, pPokey, lChannel, llCycle);

	if(aIrqs[lChannel])
	{
		Pokey_RaiseIrq(pContext, aIrqs[lChannel]);
	}

	/* Two-tone mode (SKCTL bit 3) resyncs timers 1 and 2 two cycles after a
	   reload of timer 2, or of timer 1 while the serial output sends a 1. The
	   data bits of a cassette transfer are not modeled; the output idles at 1
	   unless the force break bit is set (AHRM 5.6). */
	if((cSkctl & 0x08) && (lChannel == 1 || (lChannel == 0 && !(cSkctl & 0x80))))
	{
		Pokey_ForceReload(pContext, pPokey, 0, llCycle + 1);
		Pokey_ForceReload(pContext, pPokey, 1, llCycle + 1);
	}
}

/* Schedule the next timer underflow that can raise an enabled IRQ. Linking and
   two-tone mode tie the two timers of a pair together, so watch both. */
static void Pokey_UpdateTimerEvent(_6502_Context_t *pContext, PokeyState_t *pPokey)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cIrqen = SRAM[IO_IRQEN_IRQST];
	u64 llNext = CYCLE_NEVER;

	if(cIrqen & (IRQ_TIMER_1 | IRQ_TIMER_2))
	{
		llNext = MIN(pPokey->aChannels[0].fire, pPokey->aChannels[1].fire);
	}
	if(cIrqen & IRQ_TIMER_4)
	{
		llNext = MIN(llNext, pPokey->aChannels[2].fire);
		llNext = MIN(llNext, pPokey->aChannels[3].fire);
	}

	pIoData->llPokeyTimerCycle = llNext;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* The period of timer 2 or 4, the serial output clocks, or 0 while its clock
   is stopped (AHRM 5.3). */
static u64 Pokey_SerialTimerPeriod(_6502_Context_t *pContext, PokeyState_t *pPokey, u32 lChannel)
{
	u32 lDivisor = SRAM[IO_AUDF1_POT0 + 2 * lChannel] + 1u;
	u32 lPeriod = Pokey_ClockPeriod(pContext, lChannel);

	if(Pokey_IsLinkedHigh(pContext, lChannel))
	{
		lDivisor = (lDivisor - 1u) * 256u + SRAM[IO_AUDF1_POT0 + 2 * (lChannel - 1)] + 1u;
		lPeriod = Pokey_ClockPeriod(pContext, lChannel - 1);
		if(lPeriod == 1)
		{
			return lDivisor + 6ull;
		}
	}

	return pPokey->clock_start == CYCLE_NEVER ? 0 : (u64)lDivisor * lPeriod;
}

/********************************************************************
*
*
* Audio output
*
*
********************************************************************/

/* Channel DAC output in 0.01 V steps: the volume bits weigh 0.12, 0.26, 0.56
   and 1.12 V (AHRM E.2). */
static const u16 m_aChannelLevel[16] = {
	0, 12, 26, 38, 56, 68, 82, 94,
	112, 124, 138, 150, 168, 180, 194, 206};

#define MIX_LEVEL_MAX (206 * 4)

/* The summed DAC output saturates (AHRM E.2): linear up to 14% of the
   four-channel maximum, then exponential. Maps the level sum to 0..1. */
static double m_aMixOutput[MIX_LEVEL_MAX + 1];

/* CONSOL bit 3 against the POKEY output, about one channel at volume 8. The
   AHRM gives no figure (E.4). */
#define SPEAKER_LEVEL 0.3

#define OUTPUT_GAIN 0.75

static void PokeyAudio_InitMixTable(void)
{
	u32 i;

	for(i = 0; i <= MIX_LEVEL_MAX; i++)
	{
		double x = (double)i / MIX_LEVEL_MAX;

		m_aMixOutput[i] = x <= 0.14
			? 2.171 * x
			: 2.171 * (0.14 + (1.0 - exp(-2.85 * (x - 0.14))) / 2.85);
	}
}

static double PokeyAudio_Level(_6502_Context_t *pContext, PokeyState_t *pPokey)
{
	u32 lSum = 0;
	u32 i;

	for(i = 0; i < 4; i++)
	{
		u8 cAudc = SRAM[IO_AUDC1_POT1 + 2 * i];
		u8 bOutput = pPokey->aChannels[i].output;

		/* The high-pass flip-flop is 1 while its filter is off, which
		   inverts channels 1 and 2 (AHRM 5.3). */
		if(i < 2)
		{
			bOutput ^= pPokey->aHighPass[i];
		}
		if(bOutput || (cAudc & 0x10))
		{
			lSum += m_aChannelLevel[cAudc & 0x0f];
		}
	}

	return m_aMixOutput[lSum];
}

static void PokeyAudio_EmitSample(PokeyState_t *pPokey, double pokey, double speaker)
{
	double signal;

	/* The first amplifier stage couples POKEY with a time constant of 2.6 ms,
	   the second one POKEY and the speaker line with 24.7 ms, and that one
	   clips its input (AHRM E.3-E.5). */
	pPokey->stage1_level += (pokey - pPokey->stage1_level) * pPokey->stage1_rate;
	signal = pokey - pPokey->stage1_level + speaker;
	pPokey->stage2_level += (signal - pPokey->stage2_level) * pPokey->stage2_rate;
	signal -= pPokey->stage2_level;
	signal = signal < -0.5 ? -0.5 : signal > 0.65 ? 0.65 : signal;

	pPokey->aSamples[pPokey->sample_count++] = (int16_t)(signal * OUTPUT_GAIN * 32767.0);
	if(pPokey->sample_count == sizeof(pPokey->aSamples) / sizeof(pPokey->aSamples[0]))
	{
		PokeyAudio_RingWrite(pPokey, pPokey->aSamples, pPokey->sample_count);
		pPokey->sample_count = 0;
	}
}

/* Everything that shapes the output is constant up to llCycle. */
static void PokeyAudio_Render(_6502_Context_t *pContext, PokeyState_t *pPokey, u64 llCycle)
{
	double cycles = (double)(llCycle - pPokey->last_cycle);
	double pokey;
	double speaker;

	pPokey->last_cycle = llCycle;
	if(!pPokey->audio_opened || !pPokey->ring)
	{
		return;
	}

	pokey = PokeyAudio_Level(pContext, pPokey);
	speaker = (SRAM[IO_CONSOL] & 0x08) ? 0.0 : SPEAKER_LEVEL;

	while(pPokey->sample_cycles + cycles >= pPokey->cycles_per_sample)
	{
		double part = pPokey->cycles_per_sample - pPokey->sample_cycles;

		PokeyAudio_EmitSample(pPokey,
							  (pPokey->sample_pokey + pokey * part) / pPokey->cycles_per_sample,
							  (pPokey->sample_speaker + speaker * part) / pPokey->cycles_per_sample);
		cycles -= part;
		pPokey->sample_cycles = 0.0;
		pPokey->sample_pokey = 0.0;
		pPokey->sample_speaker = 0.0;
	}

	pPokey->sample_cycles += cycles;
	pPokey->sample_pokey += pokey * cycles;
	pPokey->sample_speaker += speaker * cycles;
}

static void PokeyAudio_SetSampleRate(_6502_Context_t *pContext, PokeyState_t *pPokey)
{
	pPokey->cycles_per_sample_base = (double)Pokey_CpuHz(pContext) / pPokey->sample_rate_hz;
	pPokey->cycles_per_sample = pPokey->cycles_per_sample_base;
	pPokey->stage1_rate = 1.0 - exp(-1.0 / (0.0026 * pPokey->sample_rate_hz));
	pPokey->stage2_rate = 1.0 - exp(-1.0 / (0.0247 * pPokey->sample_rate_hz));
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
	Pokey_InitRandomTables();
	PokeyAudio_InitMixTable();

	/* Prefer 48kHz to avoid common host-side resampling. */
	pPokey->sample_rate_hz = 48000;
	PokeyAudio_SetSampleRate(pContext, pPokey);

	pPokey->last_cycle = AtariIoCurrentCycle(pContext);
	pPokey->clock_start = CYCLE_NEVER;
	pPokey->aHighPass[0] = pPokey->aHighPass[1] = 1;
	for(i = 0; i < 4; i++)
	{
		Pokey_ReloadTimer(pContext, pPokey, i, pPokey->last_cycle);
	}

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

	for(i = 0; i < 8; i++)
	{
		pIoData->aPotValues[i] = 229;
	}
	pIoData->llPotScanLastCycle = AtariIoCurrentCycle(pContext);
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
	PokeyAudio_SetSampleRate(pContext, pPokey);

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

/* Bring the timers and the audio output up to llCycle. Call it before a
   register write changes what they do from there on. */
void Pokey_Sync(_6502_Context_t *pContext, u64 llCycle)
{
	PokeyState_t *pPokey = Pokey_GetState(pContext);

	if(!pPokey || llCycle <= pPokey->last_cycle)
	{
		return;
	}

	for(;;)
	{
		u32 lNext = 0;
		u32 i;

		for(i = 1; i < 4; i++)
		{
			if(pPokey->aChannels[i].fire < pPokey->aChannels[lNext].fire)
			{
				lNext = i;
			}
		}
		if(pPokey->aChannels[lNext].fire > llCycle)
		{
			break;
		}

		PokeyAudio_Render(pContext, pPokey, pPokey->aChannels[lNext].fire);
		Pokey_FireTimer(pContext, pPokey, lNext, pPokey->aChannels[lNext].fire);
	}

	PokeyAudio_Render(pContext, pPokey, llCycle);
	Pokey_UpdateTimerEvent(pContext, pPokey);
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

/* The slow scan counts on the 15 kHz clock, 81 + 114n cycles after
   initialization mode ended; the fast scan counts every cycle (AHRM 5.9). Set
   the cycle to count from when a scan starts or SKCTL changes. */
static void Pokey_PotAlignScan(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	PokeyState_t *pPokey = Pokey_GetState(pContext);
	u64 llNow = AtariIoCurrentCycle(pContext);

	pIoData->llPotScanLastCycle = llNow;
	if(pPokey && pPokey->clock_start != CYCLE_NEVER && !Pokey_PotScanFastEnabled(pContext))
	{
		pIoData->llPotScanLastCycle = Pokey_NextClockPulse(pPokey, CYCLES_PER_LINE, llNow - 2) + 3 - CYCLES_PER_LINE;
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
	Pokey_PotAlignScan(pContext);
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

	llNow = AtariIoCurrentCycle(pContext);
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

/* AUDF and AUDC writes only have to reach the timers and the audio output in
   time; both read the registers from the shadow memory. */
static u8 *Pokey_AudioRegister(_6502_Context_t *pContext, u8 *pValue, u16 sAddress)
{
	if(pValue)
	{
		Pokey_Sync(pContext, AtariIoCurrentCycle(pContext));
		SRAM[sAddress] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" %s%u: %02X\n", (sAddress & 1) ? "AUDC" : "AUDF", ((sAddress & 7) >> 1) + 1, *pValue);
#endif
	}
	else
	{
		Pokey_PotUpdate(pContext);
	}

	return &RAM[sAddress];
}

/* $D200 AUDF1/POT0 */
u8 *Pokey_AUDF1_POT0(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDF1_POT0);
}

/* $D201 AUDC1/POT1 */
u8 *Pokey_AUDC1_POT1(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDC1_POT1);
}

/* $D202 AUDF2/POT2 */
u8 *Pokey_AUDF2_POT2(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDF2_POT2);
}

/* $D203 AUDC2/POT3 */
u8 *Pokey_AUDC2_POT3(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDC2_POT3);
}

/* $D204 AUDF3/POT4 */
u8 *Pokey_AUDF3_POT4(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDF3_POT4);
}

/* $D205 AUDC3/POT5 */
u8 *Pokey_AUDC3_POT5(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDC3_POT5);
}

/* $D206 AUDF4/POT6 */
u8 *Pokey_AUDF4_POT6(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDF4_POT6);
}

/* $D207 AUDC4/POT7 */
u8 *Pokey_AUDC4_POT7(_6502_Context_t *pContext, u8 *pValue)
{
	return Pokey_AudioRegister(pContext, pValue, IO_AUDC4_POT7);
}

/* $D208 AUDCTL/ALLPOT */
u8 *Pokey_AUDCTL_ALLPOT(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		PokeyState_t *pPokey = Pokey_GetState(pContext);
		u64 llNow = AtariIoCurrentCycle(pContext);

		Pokey_Sync(pContext, llNow);
		if(pPokey)
		{
			Pokey_StopTimers(pContext, pPokey, llNow);
		}
		SRAM[IO_AUDCTL_ALLPOT] = *pValue;
		if(pPokey)
		{
			/* A disabled high-pass filter holds its flip-flop at 1. */
			if(!(*pValue & 0x04))
			{
				pPokey->aHighPass[0] = 1;
			}
			if(!(*pValue & 0x02))
			{
				pPokey->aHighPass[1] = 1;
			}
			Pokey_RestartTimers(pContext, pPokey, llNow);
			Pokey_UpdateTimerEvent(pContext, pPokey);
		}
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
		PokeyState_t *pPokey = Pokey_GetState(pContext);
		u64 llNow = AtariIoCurrentCycle(pContext);
		u32 i;

		Pokey_Sync(pContext, llNow);
		SRAM[IO_STIMER_KBCODE] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" STIMER: %02X\n", *pValue);
#endif

		/* All timers reload without firing and the output flip-flops go to 1.
		   The 15 and 64 kHz clocks keep their phase (AHRM 5.3). */
		if(pPokey)
		{
			for(i = 0; i < 4; i++)
			{
				pPokey->aChannels[i].output = 1;
				Pokey_ForceReload(pContext, pPokey, i, llNow + STIMER_RELOAD_DELAY);
			}
			Pokey_UpdateTimerEvent(pContext, pPokey);
		}
	}

	return &RAM[IO_STIMER_KBCODE];
}

/* $D20A SKREST/RANDOM */
u8 *Pokey_SKREST_RANDOM(_6502_Context_t *pContext, u8 *pValue)
{
	PokeyState_t *pPokey = Pokey_GetState(pContext);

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
		RAM[IO_SKREST_RANDOM] = Pokey_Random(pContext, Pokey_PolyShifts(pPokey, AtariIoCurrentCycle(pContext)));
	}

	return &RAM[IO_SKREST_RANDOM];
}

/* $D20B POTGO */
u8 *Pokey_POTGO(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, AtariIoCurrentCycle(pContext));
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
static u16 sSioOutIndex = 0; /* bytes of the command or data frame so far */
static u16 sSioInIndex = 0;
static u16 sSioInSize = 0;
static u8 bSioInShifting = 0; /* between start and stop bit */
static u64 llSioInNextCycle = CYCLE_NEVER; /* next start or stop bit */

/* SIO data phase state (for WRITE/PUT/VERIFY commands) */
#define SIO_DATA_OFFSET 32
static u8 bSioDataPhase = 0;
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

/* The serial input shift register is busy from the start bit to the stop bit
   (SKSTAT bit 1). In asynchronous receive mode timers 3 and 4 run just that
   long, which gives the sound of a disk load (AHRM 5.6). */
static void Pokey_SetReceiving(_6502_Context_t *pContext, u8 bReceiving)
{
	PokeyState_t *pPokey = Pokey_GetState(pContext);

	if(bReceiving)
	{
		RAM[IO_SKCTL_SKSTAT] &= (u8)~0x02;
	}
	else
		RAM[IO_SKCTL_SKSTAT] |= 0x02;

	if(!pPokey || pPokey->receiving == bReceiving)
	{
		return;
	}

	Pokey_Sync(pContext, AtariIoCurrentCycle(pContext));
	pPokey->receiving = bReceiving;
	if(SRAM[IO_SKCTL_SKSTAT] & 0x10)
	{
		Pokey_ReloadTimer(pContext, pPokey, 2, pPokey->last_cycle);
		Pokey_ReloadTimer(pContext, pPokey, 3, pPokey->last_cycle);
		Pokey_UpdateTimerEvent(pContext, pPokey);
	}
}

/* The drive sends the queued response bytes one by one; see
   Pokey_SerialInputSync(). */
static void Pokey_SioQueueSerinResponse(_6502_Context_t *pContext, u16 size)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	sSioInSize = size;
	sSioInIndex = 0;
	bSioInShifting = 0;
	llSioInNextCycle = AtariIoCurrentCycle(pContext) + SERIAL_INPUT_FIRST_DATA_READY_CYCLES - SERIAL_INPUT_SHIFT_CYCLES;
	pIoData->llSerialInputDataReadyCycle = llSioInNextCycle;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Shift in every response byte whose time has come. After its stop bit a byte
   is copied into SERIN and raises the serial input IRQ; when that IRQ is still
   pending the overrun bit is set, SKSTAT bit 5 (AHRM 5.6). The drive paces the
   bytes itself, independent of when the CPU reads SERIN. */
void Pokey_SerialInputSync(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llNow = AtariIoCurrentCycle(pContext);

	while(sSioInSize > 0 && llSioInNextCycle <= llNow)
	{
		bSioInShifting ^= 1;
		Pokey_SetReceiving(pContext, bSioInShifting);
		if(bSioInShifting) /* start bit */
		{
			llSioInNextCycle += SERIAL_INPUT_SHIFT_CYCLES;
			continue;
		}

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
		else
			llSioInNextCycle += (sSioInIndex == 1 ? SERIAL_INPUT_FIRST_DATA_READY_CYCLES : SERIAL_INPUT_DATA_READY_CYCLES) - SERIAL_INPUT_SHIFT_CYCLES;
	}

	pIoData->llSerialInputDataReadyCycle = llSioInNextCycle;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Serial output bit time: the output clock toggles on each underflow of its
   timer, so one bit takes two timer periods (AHRM 5.6, Table 10). Without an
   internal clock, assume a 19200 baud byte. */
static u64 Pokey_SerialOutputBitCycles(_6502_Context_t *pContext)
{
	PokeyState_t *pPokey = Pokey_GetState(pContext);
	u8 cClockMode = (u8)((SRAM[IO_SKCTL_SKSTAT] >> 4) & 0x07);
	u64 llPeriod = 0;

	if(pPokey && cClockMode >= 2)
	{
		llPeriod = Pokey_SerialTimerPeriod(pContext, pPokey, cClockMode >= 6 ? 1 : 3);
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
	u64 llNow = AtariIoCurrentCycle(pContext);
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

/* The drive forgets a command in progress and stops sending. */
static void Pokey_SioReset(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	sSioOutIndex = 0;
	bSioDataPhase = 0;
	sSioInSize = 0;
	sSioInIndex = 0;
	bSioInShifting = 0;
	llSioInNextCycle = CYCLE_NEVER;
	pIoData->llSerialInputDataReadyCycle = CYCLE_NEVER;
	Pokey_SetReceiving(pContext, 0);
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Initialization mode resets the serial port state machines and drops a
   queued SEROUT byte (AHRM 5.6); the emulated drive starts over as well. */
static void Pokey_SerialReset(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	pIoData->llSerialOutputNeedDataCycle = CYCLE_NEVER;
	pIoData->llSerialOutputTransmissionDoneCycle = CYCLE_NEVER;
	Pokey_SetSerialOutputIdle(pContext, 1);
	Pokey_SioReset(pContext);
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
		bSioDataPhase = 1;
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

/* The SIO command line: PIA CB2 low while the computer sends a command frame.
   A falling edge makes the drive listen and drop what it was doing; it checks
   and executes the five bytes it got when the line rises (AHRM 9.1). */
void Pokey_SioCommandLine(_6502_Context_t *pContext, u8 bAsserted)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(bAsserted)
	{
		Pokey_SioReset(pContext);
		return;
	}

	/* Devices ignore frames for other device IDs and frames with a bad
	   checksum; the OS then times out (AHRM 9.1). */
	if(sSioOutIndex == 5 && aSioBuffer[0] == SIO_DEVICE_D1 && Pokey_SioDiskPresent(pIoData) &&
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

		for(lIndex = 0; lIndex < sSioOutIndex; lIndex++)
		{
			printf("%02X ", aSioBuffer[lIndex]);
		}

		printf("\n");
	}
#endif
	sSioOutIndex = 0;
}

/* Execute a WRITE, PUT or VERIFY whose data frame has arrived. */
static void Pokey_SioDataFrame(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 *pData = &aSioBuffer[SIO_DATA_OFFSET];
	u16 sBytes;
	u32 lOffset;

	Pokey_SioSectorBytesAndOffset(sSioPendingSector, ((AtrHeader_t *)pIoData->pDisk1)->sSectorSize,
								  &sBytes, &lOffset);

	if(AtariIo_SioChecksum(pData, sSioPendingBytes) != pData[sSioPendingBytes] ||
	   !Pokey_SioDiskPresent(pIoData) || lOffset + 16 >= pIoData->lDiskSize || sBytes != sSioPendingBytes)
	{
		Pokey_SioNak(pContext);
		return;
	}

	aSioBuffer[0] = 'A';
	aSioBuffer[1] = 'C';
	if(cSioPendingCmd == 0x56) /* VERIFY */
	{
		if(memcmp(pIoData->pDisk1 + 16 + lOffset, pData, sBytes) != 0)
		{
			aSioBuffer[1] = 'E';
		}
	}
	else
		memcpy(pIoData->pDisk1 + 16 + lOffset, pData, sBytes);
	Pokey_SioQueueSerinResponse(pContext, 2);
}

/* $D20D SEROUT/SERIN */
u8 *Pokey_SEROUT_SERIN(_6502_Context_t *pContext, u8 *pValue)
{
	Pokey_Sync(pContext, AtariIoCurrentCycle(pContext));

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

	if(PIA_SIO_COMMAND(SRAM[IO_PBCTL]))
	{
		/* A frame of any other length than five bytes is ignored. */
		if(sSioOutIndex < 5)
		{
			aSioBuffer[sSioOutIndex] = *pValue;
		}
		if(sSioOutIndex <= 5)
		{
			sSioOutIndex++;
		}
	}
	else if(bSioDataPhase)
	{
		aSioBuffer[SIO_DATA_OFFSET + sSioOutIndex++] = *pValue;
		if(sSioOutIndex == sSioPendingBytes + 1) /* data + checksum */
		{
			bSioDataPhase = 0;
			sSioOutIndex = 0;
			Pokey_SioDataFrame(pContext);
		}
	}

	return &RAM[IO_SEROUT_SERIN];
}

/* $D20E IRQEN/IRQST */
u8 *Pokey_IRQEN_IRQST(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		Pokey_Sync(pContext, AtariIoCurrentCycle(pContext));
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
		if(Pokey_GetState(pContext))
		{
			Pokey_UpdateTimerEvent(pContext, Pokey_GetState(pContext));
		}
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" IRQEN: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_IRQEN_IRQST];
}

/********************************************************************
*
*
* Keyboard
*
*
********************************************************************/

/* Scan the key matrix. A key registers only while it is the only one down,
   and it stays the pressed key until it is released (AHRM 5.8, debounce on).
   The scan runs at once instead of over many 15 kHz clocks. With SKCTL bit 1
   off it stops: no key counts as pressed and the Shift bit freezes. */
static void Pokey_ScanKeyboard(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cKey = KEY_NONE;
	u32 i;

	if(!(SRAM[IO_SKCTL_SKSTAT] & 0x02))
	{
		pIoData->cPressedKey = KEY_NONE;
		RAM[IO_SKCTL_SKSTAT] |= 0x04;
		return;
	}

	RAM[IO_SKCTL_SKSTAT] = (u8)((RAM[IO_SKCTL_SKSTAT] & ~0x08) | (pIoData->bShiftKeyDown ? 0 : 0x08));

	if(pIoData->cPressedKey != KEY_NONE && pIoData->aKeyMatrix[pIoData->cPressedKey])
	{
		return;
	}

	pIoData->cPressedKey = KEY_NONE;
	RAM[IO_SKCTL_SKSTAT] |= 0x04;
	for(i = 0; i < 64; i++)
	{
		if(pIoData->aKeyMatrix[i])
		{
			if(cKey != KEY_NONE)
			{
				return;
			}
			cKey = (u8)i;
		}
	}
	if(cKey == KEY_NONE)
	{
		return;
	}

	/* A new key while the keyboard IRQ is still pending is an overrun. */
	if(!(RAM[IO_IRQEN_IRQST] & IRQ_OTHER_KEY_PRESSED))
	{
		RAM[IO_SKCTL_SKSTAT] &= (u8)~0x40;
	}

	pIoData->cPressedKey = cKey;
	RAM[IO_STIMER_KBCODE] = (u8)((pIoData->aKeyMatrix[cKey] & 0xc0) | cKey);
	RAM[IO_SKCTL_SKSTAT] &= (u8)~0x04;
	Pokey_RaiseIrq(pContext, IRQ_OTHER_KEY_PRESSED);
}

void Pokey_KeyDown(_6502_Context_t *pContext, u8 cKeyCode)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	pIoData->aKeyMatrix[cKeyCode & 0x3f] = (u8)((cKeyCode & 0xc0) | 0x01);
	Pokey_ScanKeyboard(pContext);
}

void Pokey_KeyUp(_6502_Context_t *pContext, u8 cKeyCode)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	pIoData->aKeyMatrix[cKeyCode & 0x3f] = 0;
	Pokey_ScanKeyboard(pContext);
}

void Pokey_ShiftKey(_6502_Context_t *pContext, u8 bDown)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	pIoData->bShiftKeyDown = bDown;
	Pokey_ScanKeyboard(pContext);
}

void Pokey_BreakKey(_6502_Context_t *pContext)
{
	if(SRAM[IO_SKCTL_SKSTAT] & 0x02)
	{
		Pokey_RaiseIrq(pContext, IRQ_BREAK_KEY_PRESSED);
	}
}

/* $D20F SKCTL/SKSTAT */
u8 *Pokey_SKCTL_SKSTAT(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		PokeyState_t *pPokey = Pokey_GetState(pContext);
		u64 llNow = AtariIoCurrentCycle(pContext);
		u8 bWasHeld = (u8)(pPokey && Pokey_IsHeldInReset(pContext, pPokey, 3));

		Pokey_Sync(pContext, llNow);
		Pokey_PotUpdate(pContext);
		if(pPokey)
		{
			Pokey_StopTimers(pContext, pPokey, llNow);
		}
		SRAM[IO_SKCTL_SKSTAT] = *pValue;

		if((*pValue & 0x03) == 0)
		{
			Pokey_SerialReset(pContext);
		}
		if(pPokey)
		{
			/* Initialization mode holds the 15/64 kHz clocks and the
			   polynomial counters in reset (AHRM 5.2). */
			if((*pValue & 0x03) == 0)
			{
				pPokey->clock_start = CYCLE_NEVER;
			}
			else if(pPokey->clock_start == CYCLE_NEVER)
			{
				pPokey->clock_start = llNow;
			}

			Pokey_RestartTimers(pContext, pPokey, llNow);
			if(bWasHeld || Pokey_IsHeldInReset(pContext, pPokey, 3))
			{
				Pokey_ReloadTimer(pContext, pPokey, 2, llNow);
				Pokey_ReloadTimer(pContext, pPokey, 3, llNow);
			}
			Pokey_UpdateTimerEvent(pContext, pPokey);
		}
		Pokey_PotAlignScan(pContext);
		Pokey_ScanKeyboard(pContext);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SKCTL: %02X\n", *pValue);
#endif
	}
	else
	{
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
