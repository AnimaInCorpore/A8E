/********************************************************************
*
*
*
* Atari I/O
*
* (c) 2004 Sascha Springer
*
*
*
********************************************************************/

#ifndef _ATARIIO_H_
#define _ATARIIO_H_

#include <SDL2/SDL.h>

#include "6502.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

#define ENABLE_VERBOSE_DEBUGGING

//#define VERBOSE_NMI
//#define VERBOSE_IRQ
//#define VERBOSE_SIO
//#define VERBOSE_ROM_SWITCH
//#define VERBOSE_REGISTER
//#define VERBOSE_DL

//#define DISABLE_COLLISIONS

/*******************************************************************/

#ifndef A8E_BUILD_VERSION
#define A8E_BUILD_VERSION "dev"
#endif

#define APPLICATION_CAPTION "A8E " A8E_BUILD_VERSION " (c) Sascha Springer"

#define PIXELS_PER_LINE 456
#define LINES_PER_SCREEN_NTSC 262
#define LINES_PER_SCREEN_PAL 312
#define LINES_PER_SCREEN_MAX LINES_PER_SCREEN_PAL
#define COLOR_CLOCKS_PER_LINE (PIXELS_PER_LINE / 2)
#define CYCLES_PER_LINE (COLOR_CLOCKS_PER_LINE / 2)

#define ATARI_CPU_HZ_NTSC 1789773u
#define ATARI_CPU_HZ_PAL 1773447u

typedef enum
{
	ATARI_VIDEO_PAL,
	ATARI_VIDEO_NTSC
} AtariVideoStandard_t;

/* Extended memory configurations from AHRM 2.7, Table 1. */
typedef enum
{
	ATARI_MEMORY_64K,
	ATARI_MEMORY_130XE,
	ATARI_MEMORY_RAMBO_192K,
	ATARI_MEMORY_RAMBO_320K,
	ATARI_MEMORY_COMPY_320K,
	ATARI_MEMORY_RAMBO_576K,
	ATARI_MEMORY_COMPY_576K,
	ATARI_MEMORY_RAMBO_1088K
} AtariMemoryExpansion_t;

#define CYCLE_NEVER 0xffffffffffffffffLL

#define CONSOL_HACK

#define SERIAL_OUTPUT_DATA_NEEDED_CYCLES 900
#define SERIAL_INPUT_FIRST_DATA_READY_CYCLES 3000
#define SERIAL_INPUT_DATA_READY_CYCLES 900

#define IRQ_TIMER_1 0x01
#define IRQ_TIMER_2 0x02
#define IRQ_TIMER_4 0x04
#define IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE 0x08
#define IRQ_SERIAL_OUTPUT_DATA_NEEDED 0x10
#define IRQ_SERIAL_INPUT_DATA_READY 0x20
#define IRQ_OTHER_KEY_PRESSED 0x40
#define IRQ_BREAK_KEY_PRESSED 0x80

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

typedef struct
{
	u32 lCurrentDisplayLine;

	SDL_Surface *pSdlAtariSurface;
	u8 *pPriorityData;
} VideoData_t;

typedef struct
{
	u8 *pDestination;
	u8 *pPriorityData;
	u16 sDisplayMemoryAddress;
	u32 lBytesPerLine;
	u8 cPlayfieldDmaStealCount;
	u8 cRefreshDmaPending;
	u8 cDisplayListInstructionDmaPending;
	u8 cDisplayListAddressDmaRemaining;
	u8 cPmgFirstVisibleSpan;
	u8 aPlayerPmgShift[4];
	u8 aPlayerPmgState[4];
	u8 aMissilePmgShift[4];
	u8 aMissilePmgState[4];
	u8 aPlayfieldLineBuffer[48];
	u8 aScheduledPlayfieldDma[CYCLES_PER_LINE];
	/* GTIA modes 9/11: raw 4-bit pixel per color clock of this line */
	u8 aGtiaPixels[PIXELS_PER_LINE / 2 + 1];
} DrawLineData_t;

typedef struct
{
	AtariVideoStandard_t eVideoStandard;
	u32 lLinesPerScreen; /* scan lines per frame: 312 PAL, 262 NTSC (AHRM 4.2) */

	u64 llCycle;
	u64 llDisplayListFetchCycle;
	u64 llDliCycle;
	u64 llVbiCycle;
	u64 llSerialOutputNeedDataCycle;
	u64 llSerialOutputTransmissionDoneCycle;
	u64 llSerialInputDataReadyCycle;
	u64 llTimer1Cycle;
	u64 llTimer2Cycle;
	u64 llTimer4Cycle;
	u8 bInDrawLine;
	u8 cNmienEnabledByCycle7;
	u8 cNmienEnabledByCycle8;
	u8 cNmienEnabledOnCycle7Mask;

	/* CHBASE delayed latch (AHRM 4.4: effect 2 color clocks after write) */
	u8 bChbaseTimingInitialized;
	u8 cChbaseRawValue;
	u8 cChbaseActiveValue;
	u8 cChbasePendingValue;
	u64 llChbasePendingCycle;

	/* CPU cycle + 1 of the last WSYNC read; marks RMW writes (AHRM 4.9) */
	u64 llWsyncReadMark;

	void *pPokey;

	u8 cCurrentDisplayListCommand;
	u32 lNextDisplayListLine;
	u16 sDisplayListAddress;
	u16 sRowDisplayMemoryAddress;
	u16 sDisplayMemoryAddress;
	u8 bFirstRowScanline;

	/* AHRM 4.7: 4-bit mode-line row (delta) counter.  A mode line normally
	 * ends when the counter reaches its static end row; the first line after
	 * a vertically scrolled region instead ends when the counter matches the
	 * live VSCROL value (sampled at cycle 108 of each scanline; the DLI
	 * decision samples VSCROL at cycle 5).
	 */
	u8 cModeLineRowCounter;
	u8 cModeLineEndRow;
	u8 bModeLineScrollExit;
	u8 bModeLineExitDli;
	u8 bModeLineEndsThisLine;
	/* Trigger inputs (1 = released) and the GRACTL bit 2 latch (AHRM 6.11). */
	u8 aTrigPhysical[4];
	u8 aTrigLatched[4];
	u8 cValuePortA; /* DDRA */
	u8 cValuePortB; /* DDRB */
	u8 cOutputPortB; /* ORB; SRAM[IO_PORTB] holds the port B pin levels */

	/* Extended memory (AHRM 2.7). The CPU window's bank lives in RAM while
	   the window is on, and main memory $4000-$7FFF waits in pMainWindow. */
	u8 cBankMask; /* PORTB bits that select the bank, 0 without extended memory */
	u8 bSeparateAnticWindow; /* bit 5 enables the ANTIC window (130XE, COMPY) */
	u8 *pExtendedMemory;
	u8 *pMainWindow;
	u8 *pAnticWindow; /* what ANTIC reads at $4000-$7FFF when that is not the CPU view */
	u8 cReadValuePortA; /* PORTA input register as last read (AHRM 2.5) */

	VideoData_t tVideoData;
	DrawLineData_t tDrawLineData;

	u32 lKeyPressCounter;
	u8 cJoystickArrowMask;
	u8 cCursorKeyArrowMask; /* arrows held as Shift+arrow cursor keys */

	/* POKEY pot scan state */
	u8 cPotScanActive;
	u64 llPotScanLastCycle;
	u64 llPotScanTerminalCycle;
	u8 cPotScanCounter;
	u8 aPotValues[8]; /* target values per pot (set by input layer) */
	u8 aPotLatched[8]; /* 1 = latched at target */

	u8 *pDisk1;
	u32 lDiskSize;

	u8 *pBasicRom;
	u8 *pOsRom;
	u8 *pSelfTestRom;
	u8 *pFloatingPointRom;
} IoData_t;

void AtariIoOpen(_6502_Context_t *pContext, u32 lMode, char *pDiskFileName);
void AtariIoOpenMachine(
	_6502_Context_t *pContext,
	u32 lMode,
	char *pDiskFileName,
	AtariVideoStandard_t eVideoStandard,
	AtariMemoryExpansion_t eMemoryExpansion);
void AtariIoClose(_6502_Context_t *pContext);

void AtariIoCycleTimedEventUpdate(_6502_Context_t *pContext);
void AtariIoStatus(_6502_Context_t *pContext);

#ifdef A8E_ENABLE_TEST_PROBES
void AtariIoTimingProbeStepClock(_6502_Context_t *pContext);
u8 AtariIoTimingProbeFetchBufferedDisplayByte(
	_6502_Context_t *pContext,
	u8 cBufferIndex,
	u32 lCycleOffset);
u8 AtariIoTimingProbeFetchUnbufferedDisplayByte(
	_6502_Context_t *pContext,
	u16 sAddress,
	u32 lCycleOffset);
#endif

void AtariIoDrawScreen(
	_6502_Context_t *pContext,
	SDL_Surface *pSdlScreenSurface,
	u32 lScreenWidth,
	u32 lScreenHeight);

void AtariIoKeyboardEvent(_6502_Context_t *pContext, SDL_KeyboardEvent *pKeyboardEvent);
void AtariIoSetTrigger(_6502_Context_t *pContext, u8 cIndex, u8 bPressed);
void AtariIoSyncTriggers(_6502_Context_t *pContext, u8 bInitializeLatch);

#endif
