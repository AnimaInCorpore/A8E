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
#define FIRST_VISIBLE_LINE 8
#define LAST_VISIBLE_LINE 247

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

/* One byte is ten bits of 94 cycles at the 19200 baud of the SIO bus. A
   received byte is ready 19 half bits after its start bit (AHRM 5.6). */
#define SERIAL_OUTPUT_DATA_NEEDED_CYCLES 940
#define SERIAL_INPUT_FIRST_DATA_READY_CYCLES 3000
#define SERIAL_INPUT_DATA_READY_CYCLES 940
#define SERIAL_INPUT_SHIFT_CYCLES 895

#define IRQ_TIMER_1 0x01
#define IRQ_TIMER_2 0x02
#define IRQ_TIMER_4 0x04
#define IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE 0x08
#define IRQ_SERIAL_OUTPUT_DATA_NEEDED 0x10
#define IRQ_SERIAL_INPUT_DATA_READY 0x20
#define IRQ_OTHER_KEY_PRESSED 0x40
#define IRQ_BREAK_KEY_PRESSED 0x80

#define KEY_NONE 0xff

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* Adds within the low bits of an address, as ANTIC's split counters do. */
#define FIXED_ADD(address, bits, value) ((address) = ((address) & ~(bits)) | (((address) + (value)) & (bits)))

typedef struct
{
	u32 lCurrentDisplayLine;

	SDL_Surface *pSdlAtariSurface;
} VideoData_t;

/* ANTIC's state within a scan line (AHRM 4.11-4.14) */
typedef struct
{
	u8 cRefreshDmaPending;
	u8 cDisplayListInstructionDmaPending;
	u8 cDisplayListAddressDmaRemaining;
	u8 bDisplayListDma; /* DMACTL bit 5 as of the start of the line */
	u8 cPmgDmactl; /* DMACTL one cycle ago, for the P/M DMA */

	u8 cDmaClock; /* ring that times the playfield fetches */
	u8 cLineBufferIndex;
	u8 aPlayfieldLineBuffer[48];
	u8 cNameBit7;
	u8 aNames[8]; /* names waiting for their character data fetch */
	u8 aGraphics[8]; /* fetched bytes waiting for the shift register */
	u16 aCodes[8]; /* and the ANx codes of their pixel values */

	u8 cShiftClock; /* ring that times the pixels */
	u8 cShiftRegister;
	u16 sShiftCodes;
	u8 cDelayedCode; /* last ANx code, for HSCROL bit 0 */
	u8 aAnCodes[4]; /* ANx codes of the last four color clocks */
} DrawLineData_t;

/* GTIA's display pipeline (AHRM 6.5, 6.10) */
typedef struct
{
	u8 bHires;
	u8 aPriorHistory[2]; /* PRIOR one and two cycles ago */
	u8 aPositionsAndSizes[13]; /* HPOSP0 to SIZEM one cycle ago */
	u8 aShift[8]; /* P0-P3, then M0-M3 */
	u8 aShiftState[8];
	u8 aObjects[2]; /* objects on the next two color clocks */
} GtiaOutput_t;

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
	u64 llPokeyTimerCycle; /* next timer underflow with an enabled IRQ */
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
	u8 cReadValueConsol; /* CONSOL as last read (AHRM 6.11) */

	VideoData_t tVideoData;
	DrawLineData_t tDrawLineData;
	GtiaOutput_t tGtiaOutput;

	/* Key matrix (AHRM 5.8): 0 for a key that is up, else its Shift and
	   Control bits (6 and 7) and bit 0. */
	u8 aKeyMatrix[64];
	u8 cPressedKey; /* the key POKEY has registered, or KEY_NONE */
	u8 bShiftKeyDown;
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

u64 AtariIoCurrentCycle(_6502_Context_t *pContext);
void AtariIoCycleTimedEventUpdate(_6502_Context_t *pContext);
void AtariIoStatus(_6502_Context_t *pContext);

#ifdef A8E_ENABLE_TEST_PROBES
void AtariIoTimingProbeStepClock(_6502_Context_t *pContext);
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
