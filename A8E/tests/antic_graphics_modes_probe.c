#include <stdio.h>
#include <string.h>

#include <SDL2/SDL.h>

#include "6502.h"
#include "Antic.h"
#include "Gtia.h"
#include "AtariIo.h"

SDL_Window *g_pSdlWindow = NULL;

void AtariIoDrawLine(_6502_Context_t *pContext);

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

static void ProbeMachine_ResetVideo(ProbeMachine_t *pMachine)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;

	pContext->llCycleCounter = 100000;
	pContext->ePending = CPU_PENDING_NONE;
	pContext->cNmiPendingFlag = 0;
	pContext->cIrqPendingFlag = 0;
	pContext->AccessFunction = NULL;
	pContext->sAccessAddress = 0;
	pContext->llIoCycleTimedEventCycle = CYCLE_NEVER;
	pContext->llIoMasterTimedEventCycle = CYCLE_NEVER;
	pContext->llIoBeamTimedEventCycle = CYCLE_NEVER;

	memset(pContext->pMemory, 0, _6502_MEMORY_SIZE);
	memset(pContext->pShadowMemory, 0, _6502_MEMORY_SIZE);
	memset(pIoData->tVideoData.pSdlAtariSurface->pixels, 0, PIXELS_PER_LINE * LINES_PER_SCREEN_PAL);
	memset(&pIoData->tDrawLineData, 0, sizeof(pIoData->tDrawLineData));

	pIoData->llCycle = 0;
	pIoData->llDisplayListFetchCycle = 0;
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
	pIoData->sDisplayMemoryAddress = 0x2000;
	pIoData->bFirstRowScanline = 0;
	pIoData->tVideoData.lCurrentDisplayLine = 8;
	pIoData->cModeLineRowCounter = 0;
	pIoData->cModeLineEndRow = 0;
	pIoData->bModeLineScrollExit = 0;
	pIoData->bModeLineExitDli = 0;
	pIoData->bModeLineEndsThisLine = 0;
}

static void ProbeMachine_PrepareModeLine(
	ProbeMachine_t *pMachine,
	u8 cMode,
	u32 lCurrentLine,
	u32 lNextLine,
	u8 bFirstRowScanline)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;

	pIoData->llCycle = 0;
	pIoData->llDisplayListFetchCycle = 0;
	pIoData->cCurrentDisplayListCommand = cMode;
	pIoData->lNextDisplayListLine = lNextLine;
	pIoData->sDisplayMemoryAddress = 0x2000;
	pIoData->bFirstRowScanline = bFirstRowScanline;
	pIoData->tVideoData.lCurrentDisplayLine = lCurrentLine;
	pIoData->cModeLineRowCounter = 0;
	pIoData->bModeLineScrollExit = 0;
	pIoData->bModeLineExitDli = 0;
	pIoData->bModeLineEndsThisLine = 0;

	SRAM[IO_DMACTL] = 0x22;
	SRAM[IO_HSCROL] = 0x00;
	SRAM[IO_COLBK] = 0x00;
	SRAM[IO_COLPF0] = 0x22;
	SRAM[IO_COLPF1] = 0x0b;
	SRAM[IO_COLPF2] = 0xa0;
	SRAM[IO_COLPF3] = 0x44;
	SRAM[IO_PRIOR] = 0x00;
}

static u8 ProbeMachine_PixelAt(ProbeMachine_t *pMachine, u32 lLine, u32 lX)
{
	u8 *pPixels = (u8 *)pMachine->pIoData->tVideoData.pSdlAtariSurface->pixels;
	return pPixels[lLine * PIXELS_PER_LINE + lX];
}

static int TestCharacterModeOriginsUseGtiaClock30(void)
{
	static const struct
	{
		u8 cMode;
		u32 lModeLines;
		u8 cGlyphData;
		u8 cExpectedColor;
	} aCases[] =
		{
			{0x02, 8, 0xff, 0xab},
			{0x03, 10, 0xff, 0xab},
			{0x04, 8, 0xc0, 0xa0},
			{0x05, 16, 0xc0, 0xa0},
			{0x06, 8, 0x80, 0x22},
			{0x07, 16, 0x80, 0x22},
	};
	u32 i;

	for(i = 0; i < sizeof(aCases) / sizeof(aCases[0]); i++)
	{
		ProbeMachine_t tMachine = ProbeMachine_Open();
		_6502_Context_t *pContext = tMachine.pContext;
		IoData_t *pIoData = tMachine.pIoData;

		REQUIRE(pContext != NULL, "machine open failed");

		ProbeMachine_ResetVideo(&tMachine);
		ProbeMachine_PrepareModeLine(
			&tMachine,
			aCases[i].cMode,
			8,
			8 + aCases[i].lModeLines,
			0);

		SRAM[IO_CHACTL] = 0x00;
		SRAM[IO_CHBASE] = 0x20;
		pIoData->tDrawLineData.aPlayfieldLineBuffer[0] = 0x00;
		RAM[0x2000] = aCases[i].cGlyphData;

		AtariIoDrawLine(pContext);

		REQUIRE(
			ProbeMachine_PixelAt(&tMachine, 8, 95) == SRAM[IO_COLBK],
			"mode %X drew before GTIA clock $30; x95 was $%02X",
			aCases[i].cMode,
			ProbeMachine_PixelAt(&tMachine, 8, 95));
		REQUIRE(
			ProbeMachine_PixelAt(&tMachine, 8, 96) == aCases[i].cExpectedColor,
			"mode %X started at $%02X instead of expected $%02X at x96",
			aCases[i].cMode,
			ProbeMachine_PixelAt(&tMachine, 8, 96),
			aCases[i].cExpectedColor);

		ProbeMachine_Close(&tMachine);
	}

	return 1;
}

static int TestMode2BlankAndInvertProducesInvertedSpace(void)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;

	REQUIRE(pContext != NULL, "machine open failed");

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x02, 8, 16, 0);

	SRAM[IO_CHACTL] = 0x03;
	SRAM[IO_CHBASE] = 0x20;
	pIoData->tDrawLineData.aPlayfieldLineBuffer[0] = 0x80;
	RAM[0x2000] = 0xff;

	AtariIoDrawLine(pContext);

	REQUIRE(
		ProbeMachine_PixelAt(&tMachine, 8, 96) == 0xab,
		"mode 2 CHACTL blank+invert pixel was $%02X instead of inverted-space $AB",
		ProbeMachine_PixelAt(&tMachine, 8, 96));

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestMode2MidScanlineChbaseLatchSwitchesCharacterSet(void)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;

	REQUIRE(pContext != NULL, "machine open failed");

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x02, 8, 16, 0);

	SRAM[IO_CHACTL] = 0x00;
	SRAM[IO_CHBASE] = 0x24;
	RAM[0x2000] = 0xff; /* old charset: char 0 row 0 solid */
	RAM[0x2400] = 0x00; /* new charset: char 0 row 0 empty */

	/* Prime a pending CHBASE switch ($20 -> $24) that matures on cycle 61,
	 * where the data of character cell 20 is fetched (the first one comes
	 * from cycle 21, then one every two cycles).
	 */
	pIoData->bChbaseTimingInitialized = 1;
	pIoData->cChbaseRawValue = 0x24;
	pIoData->cChbaseActiveValue = 0x20;
	pIoData->cChbasePendingValue = 0x24;
	pIoData->llChbasePendingCycle = 61;

	AtariIoDrawLine(pContext);

	REQUIRE(
		ProbeMachine_PixelAt(&tMachine, 8, 248) == 0xab,
		"character 19 used the pending CHBASE too early; x248 was $%02X",
		ProbeMachine_PixelAt(&tMachine, 8, 248));
	REQUIRE(
		ProbeMachine_PixelAt(&tMachine, 8, 256) == SRAM[IO_COLPF2],
		"character 20 kept the stale CHBASE; x256 was $%02X instead of $%02X",
		ProbeMachine_PixelAt(&tMachine, 8, 256),
		SRAM[IO_COLPF2]);
	REQUIRE(
		pIoData->cChbaseActiveValue == 0x24,
		"pending CHBASE value $24 was not latched (active is $%02X)",
		pIoData->cChbaseActiveValue);
	REQUIRE(
		pIoData->llChbasePendingCycle == CYCLE_NEVER,
		"CHBASE pending cycle was not cleared after latching");

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestMode5UsesOneKilobyteChbaseAlignment(void)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;

	REQUIRE(pContext != NULL, "machine open failed");

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x05, 8, 24, 0);

	SRAM[IO_CHBASE] = 0xff;
	pIoData->tDrawLineData.aPlayfieldLineBuffer[0] = 0x00;
	RAM[0xfc00] = 0xc0;
	RAM[0xfe00] = 0x00;

	AtariIoDrawLine(pContext);

	REQUIRE(
		ProbeMachine_PixelAt(&tMachine, 8, 96) == SRAM[IO_COLPF2],
		"mode 5 read $%02X; expected 1K CHBASE-aligned PF2 color $%02X",
		ProbeMachine_PixelAt(&tMachine, 8, 96),
		SRAM[IO_COLPF2]);

	ProbeMachine_Close(&tMachine);
	return 1;
}

/* Draws one scanline with the given playfield byte under objects at HPOS $30
   (x=96) and returns the color of the first color clock. */
static u8 DrawPriorityCase(
	u8 cMode,
	u8 cPlayfieldData,
	u8 cPrior,
	u8 cGrafP0,
	u8 cGrafP2,
	u8 cGrafM,
	u8 *pcRightPixel)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u8 cColor;

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, cMode, 8, cMode == 0x02 ? 16 : 9, 0);

	SRAM[IO_COLBK] = 0x00;
	SRAM[IO_COLPF0] = 0x22;
	SRAM[IO_COLPF1] = 0x0a;
	SRAM[IO_COLPF2] = 0x94;
	SRAM[IO_COLPF3] = 0x44;
	SRAM[IO_COLPM0_TRIG2] = 0x21;
	SRAM[IO_COLPM1_TRIG3] = 0x42;
	SRAM[IO_COLPM2_PAL] = 0x46;
	SRAM[IO_COLPM3] = 0x88;
	SRAM[IO_PRIOR] = cPrior;
	SRAM[IO_CHACTL] = 0x00;
	SRAM[IO_CHBASE] = 0x20;
	SRAM[IO_GRAFP0_P1PL] = cGrafP0;
	SRAM[IO_GRAFP2_P3PL] = cGrafP2;
	SRAM[IO_GRAFM_TRIG1] = cGrafM;
	SRAM[IO_HPOSP0_M0PF] = 0x30;
	SRAM[IO_HPOSP2_M2PF] = 0x30;
	SRAM[IO_HPOSM0_P0PF] = 0x30;
	SRAM[IO_HPOSM1_P1PF] = 0x30;
	if(cMode == 0x02)
	{
		/* Character 0 everywhere; its row 0 holds the pixel pattern. */
		memset(pIoData->tDrawLineData.aPlayfieldLineBuffer, 0x00, sizeof(pIoData->tDrawLineData.aPlayfieldLineBuffer));
		RAM[0x2000] = cPlayfieldData;
	}
	else
	{
		memset(pIoData->tDrawLineData.aPlayfieldLineBuffer, cPlayfieldData, sizeof(pIoData->tDrawLineData.aPlayfieldLineBuffer));
	}

	pIoData->bInDrawLine = 1; /* players and missiles are drawn per clock inside a line */
	AtariIoDrawLine(pContext);

	cColor = ProbeMachine_PixelAt(&tMachine, 8, 96);
	if(pcRightPixel)
	{
		*pcRightPixel = ProbeMachine_PixelAt(&tMachine, 8, 97);
	}

	ProbeMachine_Close(&tMachine);
	return cColor;
}

static int TestGtiaPriorityEquations(void)
{
	/* Mode E bytes: $FF = PF2, $55 = PF0, $00 = background. */
	static const struct
	{
		const char *pName;
		u8 cData;
		u8 cPrior;
		u8 cGrafP0;
		u8 cGrafP2;
		u8 cGrafM;
		u8 cExpected;
	} aCases[] =
		{
			/* AHRM 6.7 mode 0: PF2/PF3 mix with P2/P3 ($46 | $94). */
			{"PRIOR=0 P2 over PF2 mixes", 0xff, 0x00, 0x00, 0xff, 0x00, 0xd6},
			/* Mode 0: PF0/PF1 mix with P0/P1 ($21 | $22). */
			{"PRIOR=0 P0 over PF0 mixes", 0x55, 0x00, 0xff, 0x00, 0x00, 0x23},
			/* Mode 0: PF0/PF1 still win over P2/P3. */
			{"PRIOR=0 PF0 hides P2", 0x55, 0x00, 0x00, 0xff, 0x00, 0x22},
			/* Table 16: PRIOR[3:0]=0110 with PF01+P01 gives black. */
			{"PRIOR=6 PF0 and P0 give black", 0x55, 0x06, 0xff, 0x00, 0x00, 0x00},
			{"PRIOR=1 P0 over PF0", 0x55, 0x01, 0xff, 0x00, 0x00, 0x21},
			{"PRIOR=4 PF0 over P0", 0x55, 0x04, 0xff, 0x00, 0x00, 0x22},
			/* Multicolor players blend M0 and M1 too ($21 | $42). */
			{"PRIOR=$20 M0+M1 blend", 0x00, 0x20, 0x00, 0x00, 0x0f, 0x63},
			{"PRIOR=0 M0 hides M1", 0x00, 0x00, 0x00, 0x00, 0x0f, 0x21},
			/* The fifth player shows COLPF3 and beats the other playfields. */
			{"PRIOR=$11 fifth player over PF0", 0x55, 0x11, 0x00, 0x00, 0x03, 0x44},
	};
	u32 i;

	for(i = 0; i < sizeof(aCases) / sizeof(aCases[0]); i++)
	{
		u8 cColor = DrawPriorityCase(0x0e, aCases[i].cData, aCases[i].cPrior, aCases[i].cGrafP0,
									 aCases[i].cGrafP2, aCases[i].cGrafM, NULL);

		REQUIRE(cColor == aCases[i].cExpected, "%s: got $%02X instead of $%02X", aCases[i].pName, cColor,
				aCases[i].cExpected);
	}

	return 1;
}

static int TestHiresPriorityUsesPf2AndPf1Luminance(void)
{
	u8 cRight;
	u8 cColor;

	/* AHRM 6.8: the priority logic sees PF2 in hires modes, and the PF1
	   luminance lands on the 1-bits afterwards. A text pixel in front of a
	   player (PRIOR=4) keeps the PF2 hue ... */
	cColor = DrawPriorityCase(0x02, 0xff, 0x04, 0xff, 0x00, 0x00, &cRight);
	REQUIRE(cColor == 0x9a, "PRIOR=4 text over P0 was $%02X instead of $9A", cColor);

	/* ... while a player in front lends its hue to the text luminance. */
	cColor = DrawPriorityCase(0x02, 0xff, 0x01, 0xff, 0x00, 0x00, &cRight);
	REQUIRE(cColor == 0x2a, "PRIOR=1 P0 over text was $%02X instead of $2A", cColor);

	/* Background hires pixels under a player take the player color (mode 0: P0 wins over PF2). */
	cColor = DrawPriorityCase(0x02, 0x00, 0x00, 0xff, 0x00, 0x00, &cRight);
	REQUIRE(cColor == 0x21, "PRIOR=0 P0 over hires background was $%02X instead of $21", cColor);

	return 1;
}

static int TestGtiaMode9And11FifthPlayerMixesWithPixel(void)
{
	/* AHRM 6.9: the fifth player mixes with GTIA mode 9/11 pixels as if PF3
	 * replaced COLBK (PF3 $44). */
	u8 cColor = DrawPriorityCase(0x0f, 0x55, 0x50, 0x00, 0x00, 0x03, NULL);
	REQUIRE(cColor == 0x45, "mode 9 fifth player was $%02X instead of $45", cColor);

	cColor = DrawPriorityCase(0x0f, 0x33, 0xd0, 0x00, 0x00, 0x03, NULL);
	REQUIRE(cColor == 0x74, "mode 11 fifth player was $%02X instead of $74", cColor);

	cColor = DrawPriorityCase(0x0f, 0x00, 0xd0, 0x00, 0x00, 0x03, NULL);
	REQUIRE(cColor == 0x40, "mode 11 pixel 0 fifth player was $%02X instead of $40", cColor);

	return 1;
}

/* Steps the beam through one clock at cycle lCycle of line lLine and returns
 * the CPU cycles that ANTIC took for DMA. */
static u64 StepPmgDmaCycle(ProbeMachine_t *pMachine, u32 lLine, u32 lCycle)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;
	u64 llBefore = pContext->llCycleCounter;

	pIoData->tVideoData.lCurrentDisplayLine = lLine;
	pIoData->llDisplayListFetchCycle = 0;
	pIoData->llCycle = lCycle;
	pIoData->bInDrawLine = 0;
	AtariIoTimingProbeStepClock(pContext);
	return pContext->llCycleCounter - llBefore;
}

static int TestPmgDmaLinesAndVdelay(void)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u64 llSteal;

	ProbeMachine_ResetVideo(&tMachine);
	SRAM[IO_DMACTL] = 0x0c;
	SRAM[IO_GRACTL] = 0x03;
	SRAM[IO_PMBASE] = 0x20;

	/* AHRM 4.13: P/M DMA only runs on scan lines 8-247. */
	REQUIRE(StepPmgDmaCycle(&tMachine, 7, 0) == 0, "missile DMA ran on line 7");
	REQUIRE(StepPmgDmaCycle(&tMachine, 248, 2) == 0, "player DMA ran on line 248");

	/* AHRM 6.5/14.3: VDELAY masks only GTIA's load on even lines, per
	 * object; ANTIC still takes the cycle. Missile 1 keeps its bits. */
	SRAM[IO_VDELAY] = 0x12;
	SRAM[IO_GRAFM_TRIG1] = 0x0c;
	SRAM[IO_GRAFP0_P1PL] = 0x5a;
	RAM[0x2185] = 0xf3;
	RAM[0x2205] = 0x81;
	llSteal = StepPmgDmaCycle(&tMachine, 10, 0);
	REQUIRE(llSteal == 1, "VDELAY-masked missile fetch stole %llu cycles", (unsigned long long)llSteal);
	REQUIRE(SRAM[IO_GRAFM_TRIG1] == 0xff, "GRAFM loaded $%02X instead of $FF", SRAM[IO_GRAFM_TRIG1]);
	llSteal = StepPmgDmaCycle(&tMachine, 10, 2);
	REQUIRE(llSteal == 1, "VDELAY-masked player fetch stole %llu cycles", (unsigned long long)llSteal);
	REQUIRE(SRAM[IO_GRAFP0_P1PL] == 0x5a, "VDELAY did not hold GRAFP0 ($%02X)", SRAM[IO_GRAFP0_P1PL]);
	StepPmgDmaCycle(&tMachine, 11, 2);
	REQUIRE(SRAM[IO_GRAFP0_P1PL] == 0x81, "odd line did not load GRAFP0 ($%02X)", SRAM[IO_GRAFP0_P1PL]);

	/* AHRM 6.5: with missile but no player DMA, GTIA loads what the CPU has on
	 * the bus, here the opcode of the next instruction. */
	SRAM[IO_DMACTL] = 0x04;
	pIoData->tDrawLineData.cPmgDmactl = 0x04;
	pContext->tCpu.pc = 0x5000;
	RAM[0x5000] = 0xea;
	StepPmgDmaCycle(&tMachine, 11, 2);
	REQUIRE(SRAM[IO_GRAFP0_P1PL] == 0xea, "GRAFP0 took $%02X from the idle bus", SRAM[IO_GRAFP0_P1PL]);

	ProbeMachine_Close(&tMachine);
	return 1;
}

/* Draws P0 and P1 at the same position on a blank line and returns P0PL. */
static u8 DrawPlayerOverlap(u32 lLine, u8 cHpos)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u8 cCollision;

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x00, lLine, lLine + 1, 0);
	SRAM[IO_GRAFP0_P1PL] = 0x80;
	SRAM[IO_GRAFP1_P2PL] = 0x80;
	SRAM[IO_HPOSP0_M0PF] = cHpos;
	SRAM[IO_HPOSP1_M1PF] = cHpos;
	pIoData->bInDrawLine = 1;
	AtariIoDrawLine(pContext);
	cCollision = RAM[IO_SIZEM_P0PL] & 0x0f;

	ProbeMachine_Close(&tMachine);
	return cCollision;
}

static int TestCollisionsOnlyInsideVisibleWindow(void)
{
	/* AHRM 6.6: collisions register at color clocks $22-$DD, lines 8-247. */
	REQUIRE(DrawPlayerOverlap(8, 0x21) == 0, "collision left of $22");
	REQUIRE(DrawPlayerOverlap(8, 0x22) == 0x02, "no P0P1 collision at $22");
	REQUIRE(DrawPlayerOverlap(8, 0xdd) == 0x02, "no P0P1 collision at $DD");
	REQUIRE(DrawPlayerOverlap(8, 0xde) == 0, "collision right of $DD");
	REQUIRE(DrawPlayerOverlap(7, 0x80) == 0, "collision on line 7");
	return 1;
}

static int TestBlankingAndBorder(void)
{
	/* AHRM 6.2: GTIA shows color clocks $22-$DD, two pixels each. */
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x00, 8, 9, 0);
	SRAM[IO_COLBK] = 0x34;
	pIoData->bInDrawLine = 1;
	AtariIoDrawLine(pContext);
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 0x22 * 2 - 1) == 0x00, "the line starts before $22");
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 0x22 * 2) == 0x34, "color clock $22 is not drawn");
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 0xdd * 2 + 1) == 0x34, "color clock $DD is not drawn");
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 0xde * 2) == 0x00, "the line ends after $DD");

	ProbeMachine_Close(&tMachine);
	return 1;
}

/* Draws one mode line on line 8. The registers in pWrite (address, value,
 * cycle) change where a CPU write on that cycle would put them. */
typedef struct
{
	u16 sAddress;
	u8 cValue;
	u32 lCycle;
} RegisterWrite_t;

static void DrawWithWrite(ProbeMachine_t *pMachine, const RegisterWrite_t *pWrite)
{
	_6502_Context_t *pContext = pMachine->pContext;
	IoData_t *pIoData = pMachine->pIoData;
	static u8 aOpcodes[4] = {0x8d, 0, 0, 0xea}; /* STA abs, NOP */

	/* STA writes on its fourth cycle; NOPs before and after it. */
	aOpcodes[1] = (u8)pWrite->sAddress;
	aOpcodes[2] = (u8)(pWrite->sAddress >> 8);
	memset(&RAM[0x5000], 0xea, 0x100);
	memcpy(&RAM[0x5000], aOpcodes, sizeof(aOpcodes));
	pContext->tCpu.pc = 0x5000;
	pContext->tCpu.a = pWrite->cValue;
	pContext->llHaltStartCycle = 0;
	pContext->llHaltEndCycle = pWrite->lCycle - 3;
	pContext->llCycleCounter = 0;
	pIoData->bInDrawLine = 1;
	AtariIoDrawLine(pContext);
}

static u32 FirstChange(ProbeMachine_t *pMachine, u8 cOldColor)
{
	u32 lClock;

	for(lClock = 0x40; lClock < 0xc0; lClock++)
	{
		if(ProbeMachine_PixelAt(pMachine, 8, 2 * lClock) != cOldColor)
		{
			return lClock;
		}
	}
	return 0;
}

static int TestRegisterWritePositions(void)
{
	/* AHRM 6.10, Table 18: a write on cycle 65 shows at $81 (colors), $82
	 * (priority), $83 (player graphics), $84 (GTIA mode) and $85 (position).
	 * The line has no DMA near cycle 65: mode E from the line buffer. */
	static const RegisterWrite_t aWrites[] = {
		{IO_COLPF0, 0x66, 65},
		{IO_PRIOR, 0x04, 65},
		{IO_PRIOR, 0x40, 65},
	};
	static const u8 aExpected[] = {0x81, 0x82, 0x84};
	u32 i;

	for(i = 0; i < sizeof(aExpected); i++)
	{
		ProbeMachine_t tMachine = ProbeMachine_Open();
		_6502_Context_t *pContext = tMachine.pContext;
		IoData_t *pIoData = tMachine.pIoData;
		u32 lClock;

		ProbeMachine_ResetVideo(&tMachine);
		ProbeMachine_PrepareModeLine(&tMachine, 0x0e, 8, 10, 0);
		SRAM[IO_DMACTL] = 0x22;
		memset(pIoData->tDrawLineData.aPlayfieldLineBuffer, 0x55, 48); /* PF0 */
		if(aWrites[i].cValue == 0x04)
		{
			/* A quad-width player across $82: PRIOR 1 to 4 hides it. */
			SRAM[IO_PRIOR] = 0x01;
			SRAM[IO_COLPM0_TRIG2] = 0x34;
			SRAM[IO_GRAFP0_P1PL] = 0xff;
			SRAM[IO_SIZEP0_M0PL] = 0x03;
			SRAM[IO_HPOSP0_M0PF] = 0x70;
			DrawWithWrite(&tMachine, &aWrites[i]);
			REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x81) == 0x34, "PRIOR write took effect before $82");
			REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x82) == 0x22, "PRIOR write had no effect at $82");
		}
		else
		{
			DrawWithWrite(&tMachine, &aWrites[i]);
			lClock = FirstChange(&tMachine, 0x22);
			REQUIRE(lClock == aExpected[i], "write %lu showed at $%02lX instead of $%02X", i, lClock, aExpected[i]);
		}
		ProbeMachine_Close(&tMachine);
	}

	return 1;
}

static u8 PlayerShown(u16 sAddress, u8 cValue, u8 cHpos, u8 cGraf, u32 lClock)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	RegisterWrite_t tWrite = {sAddress, cValue, 65};
	u8 cColor;

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x00, 8, 10, 0);
	SRAM[IO_COLPM0_TRIG2] = 0x34;
	SRAM[IO_GRAFP0_P1PL] = cGraf;
	SRAM[IO_HPOSP0_M0PF] = cHpos;
	DrawWithWrite(&tMachine, &tWrite);
	cColor = ProbeMachine_PixelAt(&tMachine, 8, 2 * lClock);
	ProbeMachine_Close(&tMachine);
	return cColor == 0x34;
}

static int TestPlayerWritePositions(void)
{
	/* GRAFP0 written on cycle 65 is used from $83 on, HPOSP0 from $85 on. */
	REQUIRE(!PlayerShown(IO_GRAFP0_P1PL, 0x80, 0x82, 0x00, 0x82), "GRAFP0 write was used at $82");
	REQUIRE(PlayerShown(IO_GRAFP0_P1PL, 0x80, 0x83, 0x00, 0x83), "GRAFP0 write was not used at $83");
	REQUIRE(PlayerShown(IO_HPOSP0_M0PF, 0x00, 0x84, 0x80, 0x84), "HPOSP0 write removed the player at $84");
	REQUIRE(!PlayerShown(IO_HPOSP0_M0PF, 0x00, 0x85, 0x80, 0x85), "HPOSP0 write left the player at $85");
	REQUIRE(PlayerShown(IO_HPOSP0_M0PF, 0x85, 0x00, 0x80, 0x85), "HPOSP0 write did not show the player at $85");
	REQUIRE(!PlayerShown(IO_HPOSP0_M0PF, 0x84, 0x00, 0x80, 0x84), "HPOSP0 write showed the player at $84");
	return 1;
}

/* Draws a mode line filled with one byte and returns a color clock's color. */
static u8 GtiaModePixel(u8 cInstruction, u8 cData, u8 cPrior, u8 cHscrol, u32 lClock)
{
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;
	u8 cColor;

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, cInstruction, 8, 10, 0);
	SRAM[IO_HSCROL] = cHscrol;
	SRAM[IO_COLPM0_TRIG2] = 0x32;
	SRAM[IO_COLPM1_TRIG3] = 0x34;
	SRAM[IO_COLPM2_PAL] = 0x36;
	SRAM[IO_COLPM3] = 0x38;
	SRAM[IO_COLBK] = 0x50;
	SRAM[IO_PRIOR] = cPrior;
	memset(pIoData->tDrawLineData.aPlayfieldLineBuffer, cData, 48);
	pIoData->bInDrawLine = 1;
	AtariIoDrawLine(pContext);
	cColor = ProbeMachine_PixelAt(&tMachine, 8, 2 * lClock);
	ProbeMachine_Close(&tMachine);
	return cColor;
}

static int TestGtiaModes(void)
{
	static const struct
	{
		const char *pName;
		u8 cInstruction;
		u8 cData;
		u8 cPrior;
		u8 cHscrol;
		u32 lClock;
		u8 cExpected;
	} aCases[] = {
		{"mode 9 first pixel", 0x0f, 0x1f, 0x40, 0, 0x30, 0x51},
		{"mode 9 second pixel", 0x0f, 0x1f, 0x40, 0, 0x32, 0x5f},
		{"mode 9 border", 0x0f, 0x1f, 0x40, 0, 0x2f, 0x50},
		{"mode 11 pixel", 0x0f, 0x20, 0xc0, 0, 0x30, 0x70},
		/* AHRM 6.9: mode 10 lags by one color clock and has a P0 border. */
		{"mode 10 border", 0x0f, 0x11, 0x80, 0, 0x2f, 0x32},
		{"mode 10 delay", 0x0f, 0x11, 0x80, 0, 0x30, 0x32},
		{"mode 10 pixel", 0x0f, 0x11, 0x80, 0, 0x31, 0x34},
		{"mode 10 last pixel", 0x0f, 0x11, 0x80, 0, 0xd0, 0x34},
		{"mode 10 right border", 0x0f, 0x11, 0x80, 0, 0xd1, 0x32},
		{"mode 10 playfield color", 0x0f, 0x44, 0x80, 0, 0x31, 0x22},
		{"mode 10 background", 0x0f, 0x88, 0x80, 0, 0x31, 0x50},
		/* Mode E sends PF1 and background for %1000: background, not PF0. */
		{"mode 10 over mode E", 0x0e, 0x88, 0x80, 0, 0x31, 0x50},
		{"mode 10 over mode E, PF0", 0x0e, 0x99, 0x80, 0, 0x31, 0x22},
		/* Mode E codes: %11 becomes PF2, so the pixel is %1010. */
		{"mode 9 over mode E", 0x0e, 0xff, 0x40, 0, 0x30, 0x5a},
		/* An odd HSCROL mixes neighboring pixels: $1f1f shifted by two bits. */
		{"mode 9 odd HSCROL", 0x1f, 0x1f, 0x40, 1, 0x40, 0x5c},
		{"mode 9 even HSCROL", 0x1f, 0x1f, 0x40, 2, 0x40, 0x5f},
	};
	u32 i;

	for(i = 0; i < sizeof(aCases) / sizeof(aCases[0]); i++)
	{
		u8 cColor = GtiaModePixel(aCases[i].cInstruction, aCases[i].cData, aCases[i].cPrior,
								  aCases[i].cHscrol, aCases[i].lClock);

		REQUIRE(cColor == aCases[i].cExpected, "%s: $%02X instead of $%02X", aCases[i].pName, cColor,
				aCases[i].cExpected);
	}

	return 1;
}

static int TestHiresOffAfterGtiaMode(void)
{
	/* AHRM 6.8: once a GTIA mode was on, the rest of a mode F line shows as
	 * lores with PF0-PF3 for the bit pairs. */
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	RegisterWrite_t tWrite = {IO_PRIOR, 0x00, 65};

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x0f, 8, 10, 0);
	SRAM[IO_PRIOR] = 0x40;
	memset(tMachine.pIoData->tDrawLineData.aPlayfieldLineBuffer, 0xff, 48);
	DrawWithWrite(&tMachine, &tWrite);
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x90) == 0x44, "%%11 pairs show $%02X instead of PF3",
			ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x90));

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestPlayerGraphicsRunThroughBlanking(void)
{
	/* AHRM 6.5: the shift registers keep running, so a stuck size state is
	 * still there on the next line, and a match reloads it. */
	ProbeMachine_t tMachine = ProbeMachine_Open();
	_6502_Context_t *pContext = tMachine.pContext;
	IoData_t *pIoData = tMachine.pIoData;

	ProbeMachine_ResetVideo(&tMachine);
	ProbeMachine_PrepareModeLine(&tMachine, 0x00, 8, 12, 0);
	SRAM[IO_COLPM0_TRIG2] = 0x34;
	SRAM[IO_SIZEP0_M0PL] = 0x02;
	SRAM[IO_HPOSP0_M0PF] = 0xf0; /* never matches */
	pIoData->tGtiaOutput.aPositionsAndSizes[0] = 0xf0;
	pIoData->tGtiaOutput.aPositionsAndSizes[8] = 0x02;
	pIoData->tGtiaOutput.aShift[0] = 0x80;
	pIoData->tGtiaOutput.aShiftState[0] = 0x02;
	pIoData->bInDrawLine = 1;
	AtariIoDrawLine(pContext);
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x40) == 0x34 && ProbeMachine_PixelAt(&tMachine, 8, 2 * 0xc0) == 0x34,
			"a locked shift register did not fill the line");

	/* A match restarts the state machine, even with empty graphics. */
	pIoData->llDisplayListFetchCycle = pIoData->llCycle;
	SRAM[IO_HPOSP0_M0PF] = 0x80;
	AtariIoDrawLine(pContext);
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x80) == 0x34, "the old bit is gone before it shifts out");
	REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x81) == 0x00, "the match did not release the shift register");

	ProbeMachine_Close(&tMachine);
	return 1;
}

static int TestMidLinePlayfieldWidth(void)
{
	/* AHRM 4.11: narrow to normal in mid-line extends the right side; turning
	 * the playfield off shows the background at once. */
	static const RegisterWrite_t aWrites[] = {{IO_DMACTL, 0x22, 65}, {IO_DMACTL, 0x20, 65}};
	static const u8 aAtB0[] = {0x22, 0x00};
	static const u8 aAtC8[] = {0x22, 0x00};
	u32 i;

	for(i = 0; i < 2; i++)
	{
		ProbeMachine_t tMachine = ProbeMachine_Open();
		_6502_Context_t *pContext = tMachine.pContext;

		ProbeMachine_ResetVideo(&tMachine);
		ProbeMachine_PrepareModeLine(&tMachine, 0x0e, 8, 10, 0);
		SRAM[IO_DMACTL] = 0x21;
		memset(tMachine.pIoData->tDrawLineData.aPlayfieldLineBuffer, 0x55, 48);
		DrawWithWrite(&tMachine, &aWrites[i]);
		REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x38) == 0x00, "narrow playfield starts too early");
		REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0x40) == 0x22, "narrow playfield starts too late");
		REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0xb0) == aAtB0[i], "case %lu: wrong color at $B0", i);
		REQUIRE(ProbeMachine_PixelAt(&tMachine, 8, 2 * 0xc8) == aAtC8[i], "case %lu: wrong color at $C8", i);
		ProbeMachine_Close(&tMachine);
	}

	return 1;
}

int main(int argc, char *argv[])
{
	int bOk = 1;

	(void)argc;
	(void)argv;

	SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
	_6502_Init();
	SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
	if(SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO) != 0)
	{
		fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
		return 1;
	}

	bOk &= TestCharacterModeOriginsUseGtiaClock30();
	bOk &= TestMode2BlankAndInvertProducesInvertedSpace();
	bOk &= TestMode2MidScanlineChbaseLatchSwitchesCharacterSet();
	bOk &= TestMode5UsesOneKilobyteChbaseAlignment();
	bOk &= TestGtiaPriorityEquations();
	bOk &= TestHiresPriorityUsesPf2AndPf1Luminance();
	bOk &= TestGtiaMode9And11FifthPlayerMixesWithPixel();
	bOk &= TestPmgDmaLinesAndVdelay();
	bOk &= TestCollisionsOnlyInsideVisibleWindow();
	bOk &= TestBlankingAndBorder();
	bOk &= TestRegisterWritePositions();
	bOk &= TestPlayerWritePositions();
	bOk &= TestGtiaModes();
	bOk &= TestHiresOffAfterGtiaMode();
	bOk &= TestPlayerGraphicsRunThroughBlanking();
	bOk &= TestMidLinePlayfieldWidth();

	SDL_Quit();

	if(!bOk)
	{
		return 1;
	}

	printf("antic_graphics_modes_probe passed\n");
	return 0;
}
