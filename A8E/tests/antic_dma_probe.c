#include <stdio.h>
#include <string.h>

#include <SDL2/SDL.h>

#include "6502.h"
#include "Antic.h"
#include "AtariIo.h"

SDL_Window *g_pSdlWindow = NULL;

typedef struct
{
	_6502_Context_t *pContext;
	IoData_t *pIoData;
} ProbeMachine_t;

#define REQUIRE(condition, format, ...)                                  \
	do                                                                   \
	{                                                                    \
		if(!(condition))                                                 \
		{                                                                \
			fprintf(stderr, "%s: " format "\n", __func__, ##__VA_ARGS__); \
			return 0;                                                    \
		}                                                                \
	} while(0)

static ProbeMachine_t ProbeMachine_Open(void)
{
	ProbeMachine_t tMachine;

	memset(&tMachine, 0, sizeof(tMachine));

	tMachine.pContext = _6502_Open();
	if(tMachine.pContext == NULL)
	{
		fprintf(stderr, "ProbeMachine_Open: _6502_Open failed\n");
		return tMachine;
	}

	AtariIoOpen(tMachine.pContext, 0, NULL);
	tMachine.pIoData = (IoData_t *)tMachine.pContext->pIoData;

	return tMachine;
}

static void ProbeMachine_Close(ProbeMachine_t *pMachine)
{
	if(pMachine->pContext)
	{
		AtariIoClose(pMachine->pContext);
		_6502_Close(pMachine->pContext);
	}

	memset(pMachine, 0, sizeof(*pMachine));
}

static void ProbeMachine_ResetTiming(ProbeMachine_t *pMachine)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;

	pContext->llCycleCounter = 0;
	pContext->ePending = CPU_PENDING_NONE;
	pContext->llHaltEndCycle = 0;
	pContext->cNmiPendingFlag = 0;
	pContext->cIrqPendingFlag = 0;

	pIoData->llCycle = 0;
	pIoData->llDisplayListFetchCycle = CYCLE_NEVER;
	pIoData->llDliCycle = CYCLE_NEVER;
	pIoData->llVbiCycle = CYCLE_NEVER;
	pIoData->llSerialOutputNeedDataCycle = CYCLE_NEVER;
	pIoData->llSerialOutputTransmissionDoneCycle = CYCLE_NEVER;
	pIoData->llSerialInputDataReadyCycle = CYCLE_NEVER;
	pIoData->llPokeyTimerCycle = CYCLE_NEVER;
	pIoData->bInDrawLine = 0;
	pIoData->cCurrentDisplayListCommand = 0;
	pIoData->lNextDisplayListLine = 8;
	pIoData->sDisplayListAddress = 0;
	pIoData->sDisplayMemoryAddress = 0;
	pIoData->bFirstRowScanline = 0;

	pIoData->tVideoData.lCurrentDisplayLine = 0;
	pIoData->cModeLineRowCounter = 0;
	pIoData->cModeLineEndRow = 0;
	pIoData->bModeLineScrollExit = 0;
	pIoData->bModeLineExitDli = 0;
	pIoData->bModeLineEndsThisLine = 0;

	memset(&pIoData->tDrawLineData, 0, sizeof(pIoData->tDrawLineData));

	memset(pContext->pMemory, 0, _6502_MEMORY_SIZE);
	memset(pContext->pShadowMemory, 0, _6502_MEMORY_SIZE);

	pContext->tCpu.a = 0;
	pContext->tCpu.x = 0;
	pContext->tCpu.y = 0;
	pContext->tCpu.sp = 0xff;
	pContext->tCpu.pc = 0;
	memset(&pContext->tCpu.ps, 0, sizeof(pContext->tCpu.ps));

	pContext->AccessFunction = NULL;
	pContext->sAccessAddress = 0;
	pContext->cPageCrossed = 0;
	pContext->llIoCycleTimedEventCycle = CYCLE_NEVER;
	pContext->llIoMasterTimedEventCycle = CYCLE_NEVER;
	pContext->llIoBeamTimedEventCycle = CYCLE_NEVER;

	AtariIoCycleTimedEventUpdate(pContext);
}

/* Keeps the CPU off the bus: its next instruction starts in the far future, so
 * only DMA moves the cycle counter. */
static void ParkCpu(_6502_Context_t *pContext)
{
	pContext->ePending = CPU_PENDING_NONE;
	pContext->llCycleCounter = 10 * CYCLES_PER_LINE;
}

/* Draws one line and records which cycles ANTIC takes. */
static void RecordDma(ProbeMachine_t *pMachine, u8 *pDma)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;
	u32 lCycle;

	pIoData->bInDrawLine = 1;
	pIoData->llDisplayListFetchCycle = 0;
	pIoData->llCycle = 0;
	ParkCpu(pContext);
	AtariIoCycleTimedEventUpdate(pContext);
	for(lCycle = 0; lCycle < CYCLES_PER_LINE; lCycle++)
	{
		u64 llBefore = pContext->llCycleCounter;

		AtariIoTimingProbeStepClock(pContext);
		pDma[lCycle] = (u8)(pContext->llCycleCounter - llBefore);
	}
}

/* Prepares a mode line on line 10; bFirstRow selects its first scan line. */
static void PrepareModeLine(ProbeMachine_t *pMachine, u8 cInstruction, u8 cDmactl, u8 cHscrol, u8 bFirstRow)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;

	ProbeMachine_ResetTiming(pMachine);
	pContext->pShadowMemory[IO_DMACTL] = cDmactl;
	pContext->pShadowMemory[IO_HSCROL] = cHscrol;
	pIoData->tVideoData.lCurrentDisplayLine = 10;
	pIoData->lNextDisplayListLine = 12;
	pIoData->cCurrentDisplayListCommand = cInstruction;
	pIoData->sDisplayMemoryAddress = 0x2000;
	pIoData->bFirstRowScanline = bFirstRow;
	if(!bFirstRow)
	{
		pIoData->cModeLineRowCounter = 1;
	}
}

static int IsRefreshSlot(u32 lCycle)
{
	return lCycle >= 25 && lCycle <= 57 && (lCycle - 25) % 4 == 0;
}

static int TestPlayfieldDmaSlots(void)
{
	/* AHRM 4.11, 4.14: first fetch, distance and number of the playfield
	 * fetches. HSCROL widens the fetch by one level and delays it by one cycle
	 * for every two color clocks. */
	static const struct
	{
		u8 cInstruction;
		u8 cDmactl;
		u8 cHscrol;
		u8 bFirstRow;
		u32 lFirst;
		u32 lStep;
		u32 lCount;
	} aCases[] = {
		{0x0e, 0x22, 0, 1, 20, 2, 40},
		{0x0a, 0x22, 0, 1, 20, 4, 20},
		{0x08, 0x22, 0, 1, 20, 8, 10},
		{0x0e, 0x21, 0, 1, 28, 2, 32},
		{0x0f, 0x23, 0, 1, 12, 2, 47}, /* the 48th fetch on cycle 106 is virtual */
		{0x1e, 0x21, 0, 1, 20, 2, 40},
		{0x1e, 0x21, 5, 1, 22, 2, 40},
		{0x1e, 0x22, 0, 1, 12, 2, 47},
		{0x1e, 0x23, 4, 1, 14, 2, 46},
		{0x0e, 0x22, 0, 0, 0, 1, 0}, /* later lines come from the line buffer */
		{0x04, 0x22, 0, 0, 21, 2, 40}, /* character data is always fetched */
		{0x05, 0x22, 0, 0, 21, 2, 40},
		{0x07, 0x22, 0, 0, 21, 4, 20},
		{0x02, 0x21, 0, 0, 29, 2, 32},
		{0x02, 0x23, 0, 0, 13, 2, 47},
	};
	ProbeMachine_t tMachine = ProbeMachine_Open();
	u32 lIndex;

	REQUIRE(tMachine.pContext != NULL, "machine open failed");

	for(lIndex = 0; lIndex < sizeof(aCases) / sizeof(aCases[0]); lIndex++)
	{
		u8 aExpected[CYCLES_PER_LINE] = {0};
		u8 aDma[CYCLES_PER_LINE];
		u32 lCycle;
		u32 lPending = 0;
		u32 i;

		for(i = 0; i < aCases[lIndex].lCount; i++)
		{
			aExpected[aCases[lIndex].lFirst + i * aCases[lIndex].lStep] = 1;
		}
		/* One refresh cycle can wait for a free cycle. */
		for(lCycle = 0; lCycle < CYCLES_PER_LINE; lCycle++)
		{
			lPending |= IsRefreshSlot(lCycle);
			if(lPending && !aExpected[lCycle])
			{
				aExpected[lCycle] = 1;
				lPending = 0;
			}
		}

		PrepareModeLine(&tMachine, aCases[lIndex].cInstruction, aCases[lIndex].cDmactl,
						aCases[lIndex].cHscrol, aCases[lIndex].bFirstRow);
		RecordDma(&tMachine, aDma);
		for(lCycle = 0; lCycle < CYCLES_PER_LINE; lCycle++)
		{
			REQUIRE(aDma[lCycle] == aExpected[lCycle],
					"case %lu, mode $%02X: %u DMA cycles on cycle %lu instead of %u",
					lIndex, aCases[lIndex].cInstruction, aDma[lCycle], lCycle, aExpected[lCycle]);
		}
	}

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestMemoryScanCounterAdvance(void)
{
	/* AHRM 4.11: the counter moves by the fetch width, also when a mid-line
	 * DMACTL write turns the DMA off, but only if the playfield started. */
	static const struct
	{
		u8 cDmactl;
		u32 lChangeCycle; /* 0: no change */
		u8 cNewDmactl;
		u32 lBytes;
	} aCases[] = {
		{0x22, 0, 0, 40},
		{0x21, 0, 0, 32},
		{0x23, 0, 0, 48},
		{0x22, 60, 0x20, 44}, /* the wide stop ends it */
		{0x22, 10, 0x20, 0},
		{0x21, 60, 0x22, 36},
		{0x22, 16, 0x21, 32}, /* start moved to the narrow position in time */
		{0x22, 17, 0x21, 36}, /* one cycle later it has already started */
		{0x21, 17, 0x22, 0},  /* the new start position has passed */
	};
	ProbeMachine_t tMachine = ProbeMachine_Open();
	u32 lIndex;

	REQUIRE(tMachine.pContext != NULL, "machine open failed");

	for(lIndex = 0; lIndex < sizeof(aCases) / sizeof(aCases[0]); lIndex++)
	{
		_6502_Context_t *pContext = tMachine.pContext;
		IoData_t *pIoData = tMachine.pIoData;
		u32 lCycle;

		PrepareModeLine(&tMachine, 0x0e, aCases[lIndex].cDmactl, 0, 1);
		pIoData->bInDrawLine = 1;
		pIoData->llDisplayListFetchCycle = 0;
		ParkCpu(pContext);
		for(lCycle = 0; lCycle < CYCLES_PER_LINE; lCycle++)
		{
			AtariIoTimingProbeStepClock(pContext);
			if(aCases[lIndex].lChangeCycle && lCycle == aCases[lIndex].lChangeCycle)
			{
				pContext->pShadowMemory[IO_DMACTL] = aCases[lIndex].cNewDmactl;
			}
		}
		REQUIRE(pIoData->sDisplayMemoryAddress - 0x2000 == (int)aCases[lIndex].lBytes,
				"DMACTL $%02X to $%02X on cycle %lu advanced the counter by %d instead of %lu",
				aCases[lIndex].cDmactl, aCases[lIndex].cNewDmactl, aCases[lIndex].lChangeCycle,
				pIoData->sDisplayMemoryAddress - 0x2000, aCases[lIndex].lBytes);
	}

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestAbnormalDmaFromHscrolChange(void)
{
	/* AHRM 4.12: moving HSCROL from 0 to 4 in a mode 8 line makes the stop miss
	 * the running slot, so the DMA clock reaches the next line. A blank line
	 * clears it. */
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u32 lCycle;

	REQUIRE(pContext != NULL, "machine open failed");

	PrepareModeLine(&tMachine, 0x18, 0x21, 0, 1);
	pIoData->bInDrawLine = 1;
	pIoData->llDisplayListFetchCycle = 0;
	ParkCpu(pContext);
	for(lCycle = 0; lCycle < CYCLES_PER_LINE; lCycle++)
	{
		AtariIoTimingProbeStepClock(pContext);
		if(lCycle == 60)
		{
			pContext->pShadowMemory[IO_HSCROL] = 4;
		}
	}
	REQUIRE(pIoData->tDrawLineData.cDmaClock != 0, "the DMA clock stopped although the stop position moved");

	pIoData->llDisplayListFetchCycle += CYCLES_PER_LINE;
	pIoData->cCurrentDisplayListCommand = 0x00;
	AtariIoTimingProbeStepClock(pContext);
	REQUIRE(pIoData->tDrawLineData.cDmaClock == 0, "a blank line left the DMA clock running");

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestVirtualPlayfieldFetchUsesCpuBus(void)
{
	/* AHRM 4.14: a fetch after cycle 105 takes no bus cycle and loads the bus
	 * activity, or $FF while a refresh cycle holds the bus. */
	u32 bRefresh;

	for(bRefresh = 0; bRefresh < 2; bRefresh++)
	{
		ProbeMachine_t tMachine = ProbeMachine_Open();
		_6502_Context_t *pContext = tMachine.pContext;
		IoData_t *pIoData = tMachine.pIoData;
		u8 cExpected = bRefresh ? 0xff : 0x5a;
		u64 llBefore;

		REQUIRE(pContext != NULL, "machine open failed");

		PrepareModeLine(&tMachine, 0x0e, 0x23, 0, 1);
		pContext->tCpu.pc = 0x4321;
		pContext->pMemory[0x4321] = 0x5a;
		memset(&pContext->pMemory[0x2000], 0xa5, 48);
		pIoData->bInDrawLine = 1;
		pIoData->llDisplayListFetchCycle = 0;
		ParkCpu(pContext);
		while(pIoData->llCycle < 106)
		{
			AtariIoTimingProbeStepClock(pContext);
		}
		pIoData->tDrawLineData.cRefreshDmaPending = (u8)bRefresh;
		llBefore = pContext->llCycleCounter;
		AtariIoTimingProbeStepClock(pContext);
		REQUIRE(pContext->llCycleCounter - llBefore == bRefresh,
				"the virtual fetch on cycle 106 took %llu bus cycles instead of %lu",
				pContext->llCycleCounter - llBefore, bRefresh);
		REQUIRE(pIoData->tDrawLineData.aPlayfieldLineBuffer[46] == 0xa5,
				"the fetch on cycle 104 loaded $%02X instead of $A5",
				pIoData->tDrawLineData.aPlayfieldLineBuffer[46]);
		REQUIRE(pIoData->tDrawLineData.aPlayfieldLineBuffer[47] == cExpected,
				"the fetch on cycle 106 loaded $%02X instead of $%02X",
				pIoData->tDrawLineData.aPlayfieldLineBuffer[47], cExpected);

		ProbeMachine_Close(&tMachine);
	}

	return 1;
}

static int TestDisplayListDmaOffRepeatsInstruction(void)
{
	/* AHRM 4.6: without DMACTL bit 5 the last instruction repeats; the list
	 * pointer stays and an LMS is not executed again. */
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u8 aDma[CYCLES_PER_LINE];

	REQUIRE(pContext != NULL, "machine open failed");

	PrepareModeLine(&tMachine, 0x4e, 0x02, 0, 0);
	pIoData->lNextDisplayListLine = 10;
	pIoData->sDisplayListAddress = 0x0600;
	pContext->pMemory[0x0600] = 0x70;
	RecordDma(&tMachine, aDma);
	REQUIRE(pIoData->cCurrentDisplayListCommand == 0x4e && pIoData->sDisplayListAddress == 0x0600,
			"IR is $%02X and the list pointer $%04X", pIoData->cCurrentDisplayListCommand, pIoData->sDisplayListAddress);
	REQUIRE(pIoData->lNextDisplayListLine == 11, "the repeated line ends at %lu", pIoData->lNextDisplayListLine);
	REQUIRE(aDma[1] == 0 && aDma[6] == 0 && aDma[7] == 0, "display list DMA ran with DMACTL bit 5 off");
	REQUIRE(aDma[20] == 1 && pIoData->sDisplayMemoryAddress == 0x2028,
			"the repeated line did not fetch its playfield (counter $%04X)", pIoData->sDisplayMemoryAddress);

	/* DMACTL written on cycle 0 is too late for the instruction on cycle 1. */
	PrepareModeLine(&tMachine, 0x0e, 0x02, 0, 0);
	pIoData->lNextDisplayListLine = 10;
	pIoData->sDisplayListAddress = 0x0600;
	pContext->pMemory[0x0600] = 0x70;
	pIoData->llDisplayListFetchCycle = 0;
	AtariIoTimingProbeStepClock(pContext);
	pContext->pShadowMemory[IO_DMACTL] = 0x22;
	AtariIoTimingProbeStepClock(pContext);
	REQUIRE(pIoData->cCurrentDisplayListCommand == 0x0e, "DMACTL written on cycle 0 still fetched an instruction");

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestExtendedJumpFetchesTargetPerLine(void)
{
	/* AHRM 4.6, 4.7: a jump stretched by a scrolled region loads a new target
	 * on every scan line. */
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u8 aDma[CYCLES_PER_LINE];

	REQUIRE(pContext != NULL, "machine open failed");

	PrepareModeLine(&tMachine, 0x01, 0x22, 0, 0);
	pIoData->sDisplayListAddress = 0x0700; /* target of the first line */
	pContext->pMemory[0x0700] = 0x34;
	pContext->pMemory[0x0701] = 0x12;
	RecordDma(&tMachine, aDma);
	REQUIRE(pIoData->sDisplayListAddress == 0x1234, "the list pointer is $%04X instead of $1234", pIoData->sDisplayListAddress);
	REQUIRE(aDma[1] == 0 && aDma[6] == 1 && aDma[7] == 1, "wrong DMA cycles for the repeated address");

	ProbeMachine_Close(&tMachine);
	return 1;
}

#define STA_ABS 0x8d
#define INC_ABS 0xee
#define NOP 0xea

/* Prepares "cOpcode WSYNC" at $2000 followed by a NOP, with the last write of
 * the first instruction landing on cycle lWriteCycle of a line without DMA. */
static void PrepareWsync(ProbeMachine_t *pMachine, u8 cOpcode, u32 lWriteCycle)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;
	u64 llStartCycle = lWriteCycle - (cOpcode == INC_ABS ? 5 : 3);

	ProbeMachine_ResetTiming(pMachine);
	pContext->pShadowMemory[IO_DMACTL] = 0;
	pContext->pMemory[0x2000] = cOpcode;
	pContext->pMemory[0x2001] = IO_WSYNC & 0xff;
	pContext->pMemory[0x2002] = IO_WSYNC >> 8;
	pContext->pMemory[0x2003] = NOP;
	pContext->pMemory[0x2004] = NOP;
	pContext->tCpu.pc = 0x2000;
	pContext->tCpu.sp = 0xff;

	pIoData->bInDrawLine = 1;
	pIoData->llDisplayListFetchCycle = 0;
	pIoData->llCycle = llStartCycle;
	pContext->llCycleCounter = llStartCycle;
	AtariIoCycleTimedEventUpdate(pContext);
}

/* Steps the beam until PC reaches sPc and returns the cycle after that. */
static u64 RunUntilPc(ProbeMachine_t *pMachine, u16 sPc)
{
	while(pMachine->pContext->tCpu.pc != sPc && pMachine->pIoData->llCycle < 400)
	{
		AtariIoTimingProbeStepClock(pMachine->pContext);
	}

	return pMachine->pContext->tCpu.pc == sPc ? pMachine->pContext->llCycleCounter : 0;
}

static int TestWsyncRestartCycle(void)
{
	/* AHRM 4.9: the NOP after the write finishes two cycles after the cycle
	 * on which it appears to start. */
	static const struct
	{
		u8 cOpcode;
		u32 lWriteCycle;
		u32 lStolenCycle; /* 0: none */
		u32 lNopStart;
	} aCases[] = {
		{STA_ABS, 50, 0, 104},
		{STA_ABS, 102, 0, 104},
		{STA_ABS, 103, 0, 104},
		{STA_ABS, 104, 0, CYCLES_PER_LINE + 104}, /* too late for this line */
		{STA_ABS, 90, 91, 105},                   /* no cycle for the opcode fetch */
		{STA_ABS, 90, 105, 105},                  /* DMA on cycle 105 */
		{INC_ABS, 90, 91, 105},
		{INC_ABS, 103, 0, 105},                   /* writes on 102 and 103 */
		{INC_ABS, 104, 0, CYCLES_PER_LINE + 104}, /* writes on 103 and 104 */
		{INC_ABS, 105, 0, CYCLES_PER_LINE + 105},
	};
	ProbeMachine_t tMachine = ProbeMachine_Open();
	u32 lIndex;

	REQUIRE(tMachine.pContext != NULL, "machine open failed");

	for(lIndex = 0; lIndex < sizeof(aCases) / sizeof(aCases[0]); lIndex++)
	{
		u64 llDone;

		PrepareWsync(&tMachine, aCases[lIndex].cOpcode, aCases[lIndex].lWriteCycle);
		if(aCases[lIndex].lStolenCycle)
		{
			/* A waiting refresh cycle takes the bus on that cycle. */
			while(tMachine.pIoData->llCycle < aCases[lIndex].lStolenCycle)
			{
				AtariIoTimingProbeStepClock(tMachine.pContext);
			}
			tMachine.pIoData->tDrawLineData.cRefreshDmaPending = 1;
		}
		llDone = RunUntilPc(&tMachine, 0x2004);
		REQUIRE(llDone == aCases[lIndex].lNopStart + 2,
				"$%02X WSYNC writing on %lu (DMA %lu): NOP done at %llu instead of %lu",
				aCases[lIndex].cOpcode, aCases[lIndex].lWriteCycle, aCases[lIndex].lStolenCycle,
				llDone, aCases[lIndex].lNopStart + 2);
	}

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestWsyncRestartDelaysForCycle106RefreshDma(void)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	u64 llDone;

	REQUIRE(tMachine.pContext != NULL, "machine open failed");

	/* AHRM 4.9/4.14: a cycle taken on 105 and the refresh behind it on 106
	 * are a two-cycle delay. */
	PrepareWsync(&tMachine, STA_ABS, 103);
	while(tMachine.pIoData->llCycle < 105)
	{
		AtariIoTimingProbeStepClock(tMachine.pContext);
	}
	tMachine.pIoData->tDrawLineData.cRefreshDmaPending = 1;
	AtariIoTimingProbeStepClock(tMachine.pContext);
	tMachine.pIoData->tDrawLineData.cRefreshDmaPending = 1;
	llDone = RunUntilPc(&tMachine, 0x2004);
	REQUIRE(llDone == 108, "NOP after cycle-106 refresh DMA completed at %llu instead of 108", llDone);
	REQUIRE(tMachine.pIoData->tDrawLineData.cRefreshDmaPending == 0,
			"cycle-106 refresh DMA was not consumed");

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestWsyncNextInstructionRunsBeforeDli(void)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u64 llDone;

	REQUIRE(pContext != NULL, "machine open failed");

	/* AHRM 4.9: the instruction after the WSYNC write has already been
	 * fetched when the CPU halts, so it completes before a DLI that arrives
	 * during the wait is taken, and the DLI follows it at once. */
	PrepareWsync(&tMachine, STA_ABS, 104);
	pContext->pMemory[0xfffa] = 0x34;
	pContext->pMemory[0xfffb] = 0x12;
	pContext->pShadowMemory[IO_NMIEN] = NMI_DLI;
	pIoData->cNmienEnabledByCycle7 = NMI_DLI;
	pIoData->cNmienEnabledByCycle8 = NMI_DLI;
	pIoData->llDliCycle = CYCLES_PER_LINE + 7;
	AtariIoCycleTimedEventUpdate(pContext);

	llDone = RunUntilPc(&tMachine, 0x2004);
	REQUIRE(llDone == CYCLES_PER_LINE + 106,
			"NOP after WSYNC completed at %llu instead of %d",
			llDone, CYCLES_PER_LINE + 106);

	llDone = RunUntilPc(&tMachine, 0x1234);
	REQUIRE(llDone == CYCLES_PER_LINE + 113,
			"NMI entry after WSYNC completed at %llu instead of %d",
			llDone, CYCLES_PER_LINE + 113);
	REQUIRE(pContext->tCpu.sp == 0xfc,
			"NMI stack push after WSYNC left SP at $%02X instead of $FC",
			pContext->tCpu.sp);

	ProbeMachine_Close(&tMachine);
	return 1;
}

int main(int argc, char *argv[])
{
	int lPassed = 1;

	SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);

	_6502_Init();

	lPassed &= TestPlayfieldDmaSlots();
	lPassed &= TestMemoryScanCounterAdvance();
	lPassed &= TestAbnormalDmaFromHscrolChange();
	lPassed &= TestVirtualPlayfieldFetchUsesCpuBus();
	lPassed &= TestDisplayListDmaOffRepeatsInstruction();
	lPassed &= TestExtendedJumpFetchesTargetPerLine();
	lPassed &= TestWsyncRestartCycle();
	lPassed &= TestWsyncRestartDelaysForCycle106RefreshDma();
	lPassed &= TestWsyncNextInstructionRunsBeforeDli();

	SDL_Quit();

	if(!lPassed)
	{
		return 1;
	}

	printf("antic_dma_probe passed\n");
	return 0;
}
