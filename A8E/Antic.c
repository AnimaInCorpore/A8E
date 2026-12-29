/********************************************************************
*
*
*
* ANTIC
*
* (c) 2004 Sascha Springer
*
*
*
*
********************************************************************/

#include <SDL2/SDL.h>

#include "6502.h"
#include "AtariIo.h"
#include "Antic.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

/********************************************************************
*
*
* Funktionen
*
*
********************************************************************/

/***********************************************/
/* $D400 - $D5FF (ANTIC) */
/***********************************************/

/* $D400 DMACTL */
u8 *Antic_DMACTL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		/* Bits 7-6 are unused on real hardware. */
		SRAM[IO_DMACTL] = (*pValue & 0x3f);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" DMACTL: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_DMACTL];
}

/* $D401 CHACTL */
u8 *Antic_CHACTL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_CHACTL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" CHACTL: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_CHACTL];
}

/* $D402 DLISTL */
u8 *Antic_DLISTL(_6502_Context_t *pContext, u8 *pValue)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(pValue)
	{
		SRAM[IO_DLISTL] = *pValue;
		pIoData->sDisplayListAddress = (pIoData->sDisplayListAddress & 0xff00) | *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" DLISTL: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_DLISTL];
}

/* $D403 DLISTH */
u8 *Antic_DLISTH(_6502_Context_t *pContext, u8 *pValue)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(pValue)
	{
		SRAM[IO_DLISTH] = *pValue;
		pIoData->sDisplayListAddress = (pIoData->sDisplayListAddress & 0x00ff) | (*pValue << 8);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" DLISTH: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_DLISTH];
}

/* $D404 HSCROLL */
u8 *Antic_HSCROL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HSCROL] = (*pValue & 0x0f);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HSCROL: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HSCROL];
}

/* $D405 VSCROL */
u8 *Antic_VSCROL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_VSCROL] = (*pValue & 0x0f);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" VSCROL: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_VSCROL];
}

/* $D407 PMBASE */
u8 *Antic_PMBASE(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_PMBASE] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" PMBASE: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_PMBASE];
}

/* $D409 CHBASE */
u8 *Antic_CHBASE(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		IoData_t *pIoData = (IoData_t *)pContext->pIoData;

		SRAM[IO_CHBASE] = *pValue;

		/* AHRM 4.4: a CHBASE change takes effect two cycles after the write. */
		pIoData->bChbaseTimingInitialized = 1;
		pIoData->cChbaseRawValue = *pValue;
		pIoData->cChbasePendingValue = *pValue;
		pIoData->llChbasePendingCycle = pIoData->llCycle + 2;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" CHBASE: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_CHBASE];
}

/* AHRM 4.9: a write up to cycle 103 halts the CPU until cycle 105 of this
 * line, a later write until cycle 105 of the next line. */
static u64 Antic_WsyncEndCycle(const IoData_t *pIoData, u64 llWriteCycle)
{
	u64 llEndCycle = pIoData->llDisplayListFetchCycle + 105u;

	return llWriteCycle + 1 < llEndCycle ? llEndCycle : llEndCycle + CYCLES_PER_LINE;
}

/* $D40A WSYNC */
u8 *Antic_WSYNC(_6502_Context_t *pContext, u8 *pValue)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(pValue)
	{
		u64 llWriteCycle = pIoData->llCycle;

		/* RDY goes low one cycle after the write, so the next instruction
		 * fetches its opcode before the CPU stops, unless DMA takes that
		 * cycle. */
		pContext->llHaltStartCycle = llWriteCycle + 2;
		pContext->llHaltEndCycle = Antic_WsyncEndCycle(pIoData, llWriteCycle);

		/* A read-modify-write instruction already wrote WSYNC one cycle
		 * earlier, and its second write ignores RDY. If only that write met
		 * the deadline, its halt is over before it would take effect. */
		if(pIoData->llWsyncReadMark == llWriteCycle + 1 &&
		   Antic_WsyncEndCycle(pIoData, llWriteCycle - 1) == pContext->llHaltEndCycle)
		{
			pContext->llHaltStartCycle--;
		}
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" WSYNC: %02X\n", *pValue);
#endif
	}

	else
	{
		pIoData->llWsyncReadMark = pIoData->llCycle + 1;
	}

	return &RAM[IO_WSYNC];
}

/* $D40B VCOUNT */
u8 *Antic_VCOUNT(_6502_Context_t *pContext, u8 *pValue)
{
	(void)pValue;
	return &RAM[IO_VCOUNT];
}

/* $D40C PENH */
u8 *Antic_PENH(_6502_Context_t *pContext, u8 *pValue)
{
	(void)pValue;
	return &RAM[IO_PENH];
}

/* $D40D PENV */
u8 *Antic_PENV(_6502_Context_t *pContext, u8 *pValue)
{
	(void)pValue;
	return &RAM[IO_PENV];
}

/* $D40E NMIEN */
u8 *Antic_NMIEN(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		IoData_t *pIoData = (IoData_t *)pContext->pIoData;
		u8 cMaskedValue = (*pValue & 0xe0);

#ifdef VERBOSE_NMI
		printf("$%04X: NMIEN ", pContext->tCpu.pc);

		if((cMaskedValue & 0x80) != (SRAM[IO_NMIEN] & 0x80))
		{
			if(cMaskedValue & 0x80)
			{
				printf("(DLI enabled) ");
			}
			else
				printf("(DLI disabled) ");
		}

		if((cMaskedValue & 0x40) != (SRAM[IO_NMIEN] & 0x40))
		{
			if(cMaskedValue & 0x40)
			{
				printf("(VBI enabled) ");
			}
			else
				printf("(VBI disabled) ");
		}

		if((cMaskedValue & 0x20) != (SRAM[IO_NMIEN] & 0x20))
		{
			if(cMaskedValue & 0x20)
			{
				printf("(RESET enabled)");
			}
			else
				printf("(RESET disabled)");
		}

		printf("\n");
#endif
		if(pIoData->bInDrawLine &&
		   pIoData->llCycle >= pIoData->llDisplayListFetchCycle)
		{
			u32 lCycleInLine =
				(u32)(pIoData->llCycle - pIoData->llDisplayListFetchCycle);

			if(lCycleInLine < 7u)
			{
				pIoData->cNmienEnabledByCycle7 = cMaskedValue;
				pIoData->cNmienEnabledByCycle8 = cMaskedValue;
				pIoData->cNmienEnabledOnCycle7Mask = 0;
			}
			else if(lCycleInLine == 7u)
			{
				pIoData->cNmienEnabledOnCycle7Mask =
					(pIoData->cNmienEnabledOnCycle7Mask &
					 (u8)~(NMI_DLI | NMI_VBI | NMI_RESET)) |
					((u8)~pIoData->cNmienEnabledByCycle7 & cMaskedValue &
					 (NMI_DLI | NMI_VBI | NMI_RESET));
				pIoData->cNmienEnabledByCycle7 = cMaskedValue;
				pIoData->cNmienEnabledByCycle8 = cMaskedValue;
			}
			else if(lCycleInLine == 8u)
			{
				/* Disabling still works on the cycle that raises the NMI. */
				if(SRAM[IO_NMIEN] & ~cMaskedValue & RAM[IO_NMIRES_NMIST])
				{
					pContext->cNmiPendingFlag = 0;
				}
				pIoData->cNmienEnabledByCycle8 = cMaskedValue;
			}
		}

		/* Only bits 7-5 are used (DLI/VBI/RESET). */
		SRAM[IO_NMIEN] = cMaskedValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" NMIEN: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_NMIEN];
}

/* $D40F NMIRES/NMIST */
u8 *Antic_NMIRES_NMIST(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		RAM[IO_NMIRES_NMIST] = 0x1f; /* clears DLI/VBI/RESET; bits 4-0 always read 1 */
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" NMIRES: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_NMIRES_NMIST];
}

/********************************************************************
*
*
* Playfield
*
* ANTIC runs the playfield with two shift rings (AHRM 4.12). A bit that
* the playfield start puts into the DMA clock requests the fetches of one
* byte as it moves along and is fed back every 2, 4 or 8 cycles until the
* playfield stop clears it. The fetched byte starts the shift clock, which
* moves its pixels out to GTIA.
*
*
********************************************************************/

/* DMA clock bit n is set n cycles after the start of a slot. */
#define DMA_CLOCK_START 0x01
#define DMA_CLOCK_NAME 0x02
#define DMA_CLOCK_BITMAP 0x08
#define DMA_CLOCK_CHARACTER 0x10
#define DMA_CLOCK_LOAD 0x80

#define CHARACTER_FETCH_DELAY 3 /* character name to character data */
#define CHARACTER_LOAD_DELAY 3  /* character data to shift register */
#define BITMAP_LOAD_DELAY 4     /* bitmap data to shift register */
#define PIPELINE_MASK 7

#define LAST_PLAYFIELD_DMA_CYCLE 105
#define LINE_BUFFER_ADDRESSES 63 /* period of the address counter (AHRM 4.12) */

/* ANx codes of the pixel values 0-3, one per nibble (AHRM 6.9, Table 17). */
#define CODES_HIRES 0x7654
#define CODES_HIRES_INVERTED 0x4567
#define CODES_FOUR_COLORS 0x6540
#define CODES_FIFTH_COLOR 0x7540 /* modes 4-5: the third color is PF3 */
#define CODES_TWO_COLORS 0x0040

const AnticModeInfo_t g_aAnticModeInfo[16] =
	{
		{1, 0, 0x0, 0, 0},
		{1, 0, 0x0, 0, 0},
		{8, 2, 0xf, 2, CODES_HIRES},
		{10, 2, 0xf, 2, CODES_HIRES},
		{8, 2, 0xf, 2, CODES_FOUR_COLORS},
		{16, 2, 0xf, 2, CODES_FOUR_COLORS},
		{8, 4, 0xf, 1, CODES_TWO_COLORS},
		{16, 4, 0xf, 1, CODES_TWO_COLORS},
		{8, 8, 0x1, 2, CODES_FOUR_COLORS},
		{4, 8, 0x5, 1, CODES_TWO_COLORS},
		{4, 4, 0x5, 2, CODES_FOUR_COLORS},
		{2, 4, 0xf, 1, CODES_TWO_COLORS},
		{1, 4, 0xf, 1, CODES_TWO_COLORS},
		{2, 2, 0xf, 2, CODES_FOUR_COLORS},
		{1, 2, 0xf, 2, CODES_FOUR_COLORS},
		{1, 2, 0xf, 2, CODES_HIRES},
};

u8 Antic_IsHiresMode(u8 cInstruction)
{
	return g_aAnticModeInfo[cInstruction & 0x0f].sCodes == CODES_HIRES;
}

/* ANTIC DMA read. With extended memory ANTIC may see other memory than the
   CPU at $4000-$7FFF (AHRM 2.7). */
u8 Antic_Read(_6502_Context_t *pContext, u16 sAddress)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(pIoData->pAnticWindow != NULL && (sAddress & 0xc000) == 0x4000)
	{
		return pIoData->pAnticWindow[sAddress & 0x3fff];
	}
	if((sAddress & 0xf800) == 0xd000)
	{
		return _6502_Read(pContext, sAddress); /* the chips answer ANTIC, too */
	}

	return RAM[sAddress];
}

/* What a fetch without a DMA cycle reads: the CPU's bus activity, or nothing
 * while a refresh cycle holds the bus (AHRM 4.14). */
u8 Antic_ReadIdleBus(_6502_Context_t *pContext, u32 lCycle)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(lCycle == LAST_PLAYFIELD_DMA_CYCLE + 1 && pIoData->tDrawLineData.cRefreshDmaPending)
	{
		return 0xff;
	}

	return _6502_BusByte(pContext, pIoData->llCycle);
}

/* AHRM 4.4: a CHBASE write takes effect two cycles later. Direct SRAM pokes
 * (test probes) are picked up with the same delay. */
static u8 Antic_CurrentChbase(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cRawValue = SRAM[IO_CHBASE];

	if(!pIoData->bChbaseTimingInitialized)
	{
		pIoData->bChbaseTimingInitialized = 1;
		pIoData->cChbaseRawValue = cRawValue;
		pIoData->cChbaseActiveValue = cRawValue;
		pIoData->cChbasePendingValue = cRawValue;
		pIoData->llChbasePendingCycle = CYCLE_NEVER;
	}
	else if(cRawValue != pIoData->cChbaseRawValue)
	{
		pIoData->cChbaseRawValue = cRawValue;
		pIoData->cChbasePendingValue = cRawValue;
		if(pIoData->llChbasePendingCycle == CYCLE_NEVER)
		{
			pIoData->llChbasePendingCycle = pIoData->llCycle + 2;
		}
	}

	if(pIoData->llCycle >= pIoData->llChbasePendingCycle)
	{
		pIoData->cChbaseActiveValue = pIoData->cChbasePendingValue;
		pIoData->llChbasePendingCycle = CYCLE_NEVER;
	}

	return pIoData->cChbaseActiveValue;
}

/* Moves the DMA clock on by one cycle and starts or stops the playfield.
 * DMACTL and HSCROL only move the start and stop positions, so a change in
 * mid-line can miss one of them (AHRM 4.11, 4.12). */
static void Antic_StepDmaClock(_6502_Context_t *pContext, u32 lCycle)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	DrawLineData_t *pLine = &pIoData->tDrawLineData;
	u8 cInstruction = pIoData->cCurrentDisplayListCommand;
	u8 cCyclesPerByte = g_aAnticModeInfo[cInstruction & 0x0f].cCyclesPerByte;
	u32 lFetchWidth = SRAM[IO_DMACTL] & 0x03;
	u32 lScrollDelay = 0;

	if(cCyclesPerByte == 0 ||
	   pIoData->tVideoData.lCurrentDisplayLine < FIRST_VISIBLE_LINE ||
	   pIoData->tVideoData.lCurrentDisplayLine > LAST_VISIBLE_LINE)
	{
		pLine->cDmaClock = 0;
		return;
	}

	pLine->cDmaClock =
		(u8)((pLine->cDmaClock << 1) | ((pLine->cDmaClock >> (cCyclesPerByte - 1)) & DMA_CLOCK_START));

	if(cInstruction & 0x10)
	{
		lScrollDelay = SRAM[IO_HSCROL] >> 1;
		if(lFetchWidth == 1 || lFetchWidth == 2)
		{
			lFetchWidth++;
		}
	}

	if(lFetchWidth != 0 && lCycle == 33 - 8 * lFetchWidth + lScrollDelay)
	{
		pLine->cDmaClock |= DMA_CLOCK_START;
		pLine->cLineBufferIndex = 0;
	}
	else if((lFetchWidth != 0 && lCycle == 81 + 8 * lFetchWidth + lScrollDelay) ||
			lCycle == 105 + lScrollDelay) /* the wide stop always works */
	{
		pLine->cDmaClock &= (u8)~DMA_CLOCK_START;
	}
}

static u16 Antic_CharacterAddress(_6502_Context_t *pContext, u8 cMode, u8 cName)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cRow = pIoData->cModeLineRowCounter;
	u16 sBase = (u16)(Antic_CurrentChbase(pContext) << 8);

	if(cMode == 5 || cMode == 7)
	{
		cRow >>= 1;
	}
	cRow &= 0x07;
	if(SRAM[IO_CHACTL] & 0x04)
	{
		cRow ^= 0x07;
	}

	if(cMode >= 6)
	{
		return (sBase & 0xfe00) | ((cName & 0x3f) << 3) | cRow;
	}
	return (sBase & 0xfc00) | ((cName & 0x7f) << 3) | cRow;
}

/* Queues character data for the shift register. The name selects the colors
 * (AHRM 4.4), and rows without a glyph row are blank (AHRM 4.4, 4.7). */
static void Antic_QueueCharacter(_6502_Context_t *pContext, u8 cMode, u8 cName, u8 cData)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	DrawLineData_t *pLine = &pIoData->tDrawLineData;
	u32 lSlot = (u32)(pIoData->llCycle + CHARACTER_LOAD_DELAY) & PIPELINE_MASK;
	u16 sCodes = g_aAnticModeInfo[cMode].sCodes;

	if(cMode < 4)
	{
		u8 cRow = pIoData->cModeLineRowCounter & 0x0f;
		u8 bDescender = (cName & 0x7f) >= 0x60;

		if((!bDescender && (cRow == 8 || cRow == 9)) ||
		   (bDescender && cMode == 3 && cRow < 2) ||
		   ((cName & 0x80) && (SRAM[IO_CHACTL] & 0x01)))
		{
			cData = 0x00;
		}
		if((cName & 0x80) && (SRAM[IO_CHACTL] & 0x02))
		{
			sCodes = CODES_HIRES_INVERTED;
		}
	}
	else if(cMode < 6)
	{
		sCodes = (cName & 0x80) ? CODES_FIFTH_COLOR : CODES_FOUR_COLORS;
	}
	else
	{
		sCodes += (cName & 0xc0) >> 2; /* PF0-PF3 for a set bit */
	}

	pLine->aGraphics[lSlot] = cData;
	pLine->aCodes[lSlot] = sCodes;
}

/* Runs the playfield fetches of one cycle and returns 1 if they take the bus.
 * Names and bitmap data come from memory on the first scan line of a mode
 * line and from the line buffer afterwards; character data is always fetched.
 * Fetches without DMA still count and load what is on the bus (AHRM 4.11). */
u8 Antic_PlayfieldDma(_6502_Context_t *pContext, u32 lCycle)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	DrawLineData_t *pLine = &pIoData->tDrawLineData;
	u8 cMode = pIoData->cCurrentDisplayListCommand & 0x0f;
	u8 bCharacterMode = cMode < 8;
	u8 bBuffer;
	u8 bFill;
	u8 bCharacter;
	u8 bDmaEnabled = (SRAM[IO_DMACTL] & 0x03) != 0;
	u8 bBusFree = bDmaEnabled && lCycle <= LAST_PLAYFIELD_DMA_CYCLE;
	u8 cName = 0;
	u8 cValue = 0;
	u16 sAddress = 0xffff;

	Antic_StepDmaClock(pContext, lCycle);

	bBuffer = (pLine->cDmaClock & (bCharacterMode ? DMA_CLOCK_NAME : DMA_CLOCK_BITMAP)) != 0;
	bCharacter = bCharacterMode && (pLine->cDmaClock & DMA_CLOCK_CHARACTER);
	bFill = bBuffer && pIoData->bFirstRowScanline;

	/* Overlapping fetches AND their addresses and share the data (AHRM 4.12). */
	if(bCharacter)
	{
		cName = pLine->aNames[pIoData->llCycle & PIPELINE_MASK];
		sAddress &= Antic_CharacterAddress(pContext, cMode, cName);
	}
	if(bFill)
	{
		sAddress &= pIoData->sDisplayMemoryAddress;
		FIXED_ADD(pIoData->sDisplayMemoryAddress, 0x0fff, 1);
	}
	if(bFill || bCharacter)
	{
		cValue = bBusFree ? Antic_Read(pContext, sAddress) : Antic_ReadIdleBus(pContext, lCycle);
	}

	if(bCharacter)
	{
		Antic_QueueCharacter(pContext, cMode, cName, cValue);
	}
	if(bBuffer)
	{
		u8 cIndex = pLine->cLineBufferIndex;

		pLine->cLineBufferIndex = (u8)((cIndex + 1) % LINE_BUFFER_ADDRESSES);
		if(cIndex >= sizeof(pLine->aPlayfieldLineBuffer))
		{
			cValue = 0xff; /* no memory behind the last addresses */
		}
		else if(bFill)
		{
			pLine->aPlayfieldLineBuffer[cIndex] = cValue;
		}
		else
		{
			cValue = pLine->aPlayfieldLineBuffer[cIndex];
		}

		if(bCharacterMode)
		{
			/* Bit 7 keeps its last state while playfield DMA is off (AHRM 4.4). */
			if(bDmaEnabled)
			{
				pLine->cNameBit7 = cValue & 0x80;
			}
			pLine->aNames[(pIoData->llCycle + CHARACTER_FETCH_DELAY) & PIPELINE_MASK] =
				(cValue & 0x7f) | pLine->cNameBit7;
		}
		else
		{
			u32 lSlot = (u32)(pIoData->llCycle + BITMAP_LOAD_DELAY) & PIPELINE_MASK;

			pLine->aGraphics[lSlot] = cValue;
			pLine->aCodes[lSlot] = g_aAnticModeInfo[cMode].sCodes;
		}
	}

	return bBusFree && (bFill || bCharacter);
}

/* Shifts out color clocks 2 * lCycle and 2 * lCycle + 1 as ANx codes. */
void Antic_ShiftPlayfield(_6502_Context_t *pContext, u32 lCycle)
{
	static const u8 aWindowStart[4] = {0, 64, 48, 44};
	static const u8 aWindowEnd[4] = {0, 192, 208, 222};
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	DrawLineData_t *pLine = &pIoData->tDrawLineData;
	const AnticModeInfo_t *pMode = &g_aAnticModeInfo[pIoData->cCurrentDisplayListCommand & 0x0f];
	u8 bDelay = (pIoData->cCurrentDisplayListCommand & 0x10) && (SRAM[IO_HSCROL] & 0x01);
	u8 cWidth = SRAM[IO_DMACTL] & 0x03;
	u32 i;

	pLine->aAnCodes[0] = pLine->aAnCodes[2];
	pLine->aAnCodes[1] = pLine->aAnCodes[3];

	if(lCycle < 8)
	{
		pLine->cShiftClock = 0;
		pLine->cShiftRegister = 0;
		pLine->sShiftCodes = pMode->sCodes;
	}

	for(i = 0; i < 2; i++)
	{
		u32 lClock = 2 * lCycle + i;
		u8 cCode;

		pLine->cShiftClock = (u8)(((pLine->cShiftClock << 1) | (pLine->cShiftClock >> 3)) & 0x0f);
		if(pLine->cShiftClock & pMode->cShiftTaps)
		{
			pLine->cShiftRegister = (u8)(pLine->cShiftRegister << pMode->cBitsPerPixel);
		}
		if(i == 0 && lCycle >= 8 && (pLine->cDmaClock & DMA_CLOCK_LOAD))
		{
			pLine->cShiftClock |= 0x01;
			pLine->cShiftRegister |= pLine->aGraphics[pIoData->llCycle & PIPELINE_MASK];
			pLine->sShiftCodes = pLine->aCodes[pIoData->llCycle & PIPELINE_MASK];
		}

		cCode = (pLine->sShiftCodes >> (4 * (pLine->cShiftRegister >> (8 - pMode->cBitsPerPixel)))) & 0x07;
		/* HSCROL bit 0 delays the pixels, not the window (AHRM 4.7). */
		pLine->aAnCodes[2 + i] = bDelay ? pLine->cDelayedCode : cCode;
		pLine->cDelayedCode = cCode;
		if(lClock < aWindowStart[cWidth] || lClock >= aWindowEnd[cWidth])
		{
			pLine->aAnCodes[2 + i] = 0;
		}
	}
}
